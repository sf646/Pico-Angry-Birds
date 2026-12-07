/**
 * Slingshot game -- main (Pico 2 / RP2350)
 *
 * One hardcoded level of blocks and pigs. Aim + power + fire come from the wireless
 * slingshot, or sensors wired to this board, or serial commands (see input.c).
 *
 * SAME .uf2 ON BOTH Pico 2 W BOARDS. Each board picks its job at power-up:
 *   GP28 (pin 34) jumpered to GND -> SLINGSHOT board: sensors + motor, sends over Wi-Fi
 *                                    (slingshot/sling_board.c -- wiring is listed there)
 *   nothing on GP28               -> VGA board: makes the Wi-Fi network, runs the game (this file)
 *
 * VGA board:
 *   Core 0: serial commands, game rules, drawing (one frame per VGA frame, 60 fps),
 *           Wi-Fi in the background (interrupts)
 *   Core 1: physics (one world step per frame, running while core 0 draws)
 *   LED:    on = packets arriving from the slingshot
 *
 * VGA BOARD HARDWARE CONNECTIONS
 *  - GPIO 16 ---> VGA Hsync
 *  - GPIO 17 ---> VGA Vsync
 *  - GPIO 18 ---> 470 ohm resistor ---> VGA Green
 *  - GPIO 19 ---> 330 ohm resistor ---> VGA Green
 *  - GPIO 20 ---> 330 ohm resistor ---> VGA Blue
 *  - GPIO 21 ---> 330 ohm resistor ---> VGA Red
 *  - GND     ---> VGA GND
 *  - GPIO 0/1 (UART0 TX/RX) ---> USB-serial adapter, 115200 baud
 *  - GPIO 4/5/6/7 (SPI0 MISO/CS/SCK/MOSI) ---> MCP4822 DAC, channel A ---> speaker
 *  - GPIO 2/3   <--- HX711 #1 DAT/SCK,  GPIO 14/15 <--- HX711 #2 DAT/SCK  (load cells;
 *    optional -- without them, power comes from the serial `power` command)
 *  - GPIO 26/27 (I2C1 SDA/SCL) <---> MPU6050  (aim; optional -- without it,
 *    the angle comes from the serial `angle` command)
 *  - Leave GP28 unconnected. Don't use GP23, 24, 25, 29 (the Wi-Fi chip uses them).
 */

#include "VGA/vga16_graphics_v3.h"
#include <stdio.h>
#include <string.h>

#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "pico/sync.h"
#include "hardware/clocks.h"

// Protothreads header defines globals, so include it in exactly ONE .c file.
#include "pt_cornell_rp2040_v1_4.h"

#include "game.h"
#include "input.h"
#include "render.h"
#include "slingshot/loadcell.h"
#include "slingshot/imu.h"
#include "slingshot/link.h"
#include "wifi.h"
#include "audio.h"
#include "songs.h"

// The buffer the VGA library wants us to draw into this frame (it swaps every frame).
extern char *current_draw_buffer;

// ==================================================
// === core 0 <-> core 1 handshake
// ==================================================
static semaphore_t step_sem;            // core 0 releases it: "run one physics step"
static volatile bool step_done = true;  // core 1 sets it when the step has finished

// Timing, in microseconds (worst case since the last `stats` command)
static volatile uint32_t t_logic_max, t_draw_max, t_phys_max;
static volatile uint32_t frames_total, frames_late;

#define CORE1_STACK_WORDS 2048          // 8 kB: the physics solver needs more than the default 2 kB
static uint32_t core1_stack[CORE1_STACK_WORDS];

static void core1_main(void) {
    while (1) {
        sem_acquire_blocking(&step_sem);
        uint32_t t0 = time_us_32();
        game_physics();
        uint32_t dt = time_us_32() - t0;
        if (dt > t_phys_max) t_phys_max = dt;
        step_done = true;
    }
}

// ==================================================
// === serial command thread
// ==================================================
// Commands handled outside input.c. Printed after input.c's help text
// (a separate write, since one write is limited to pt_buffer_size).
static const char extra_help[] =
    "  stats               frame timing\r\n"
    "  force / watch       load cells: one reading / live on-off\r\n"
    "  tare                re-zero the load cells\r\n"
    "  imu / zero          aim angle reading / current tilt = 0 deg\r\n";
static const char audio_help[] =
    "  music [on|off]      background music\r\n"
    "  vol <0-100>         volume (music + effects)\r\n"
    "  sfx <0-7>           test a sound effect\r\n"
    "  link                wireless slingshot status\r\n";

static PT_THREAD (protothread_serial(struct pt *pt))
{
    PT_BEGIN(pt);
    PT_YIELD_usec(1000000);

    static char reply[pt_buffer_size];
    sprintf(pt_serial_out_buffer, "\r\nSlingshot game\r\n");
    serial_write;
    input_handle_line("help", reply, sizeof reply);
    strcpy(pt_serial_out_buffer, reply);
    serial_write;
    strcpy(pt_serial_out_buffer, extra_help);
    serial_write;
    strcpy(pt_serial_out_buffer, audio_help);
    serial_write;

    while (1) {
        sprintf(pt_serial_out_buffer, "> ");
        serial_write;
        serial_read;
        if (!strcmp(pt_serial_in_buffer, "tare")) wifi_rezero();   // also re-zero the wireless slingshot
        if (wifi_handle_line(pt_serial_in_buffer, reply, sizeof reply) ||
            loadcell_handle_line(pt_serial_in_buffer, reply, sizeof reply) ||
            imu_handle_line(pt_serial_in_buffer, reply, sizeof reply) ||
            audio_handle_line(pt_serial_in_buffer, reply, sizeof reply)) {
            strcpy(pt_serial_out_buffer, reply);
            serial_write;
            continue;
        }
        if (!strcmp(pt_serial_in_buffer, "stats")) {
            // worst-case times since the last time this was asked (a frame is 16667 us)
            snprintf(pt_serial_out_buffer, pt_buffer_size,
                     "worst case, us:  rules %lu   draw %lu   physics %lu   (frame = 16667)\r\n"
                     "frames %lu, of which %lu started late (physics not finished)\r\n",
                     (unsigned long)t_logic_max, (unsigned long)t_draw_max, (unsigned long)t_phys_max,
                     (unsigned long)frames_total, (unsigned long)frames_late);
            t_logic_max = t_draw_max = t_phys_max = 0;
            frames_total = frames_late = 0;
            serial_write;
            continue;
        }
        input_handle_line(pt_serial_in_buffer, reply, sizeof reply);
        if (reply[0]) {
            strcpy(pt_serial_out_buffer, reply);
            serial_write;
        }
        if (!strncmp(reply, "commands:", 9)) {     // it was the help command
            strcpy(pt_serial_out_buffer, extra_help);   // rest of the help list
            serial_write;
            strcpy(pt_serial_out_buffer, audio_help);
            serial_write;
        }
    }
    PT_END(pt);
}

// ==================================================
// === load cell thread (checks for a new HX711 reading every 1 ms)
// ==================================================
static PT_THREAD (protothread_loadcell(struct pt *pt))
{
    PT_BEGIN(pt);
    while (1) {
        loadcell_poll();
        PT_YIELD_usec(1000);
    }
    PT_END(pt);
}

// ==================================================
// === IMU thread (~200 Hz; each read is ~0.4 ms of I2C, so not faster)
// ==================================================
static PT_THREAD (protothread_imu(struct pt *pt))
{
    PT_BEGIN(pt);
    while (1) {
        imu_poll();
        PT_YIELD_usec(5000);
    }
    PT_END(pt);
}

// ==================================================
// === game + draw thread (one iteration per VGA frame, 60 fps)
// ==================================================
static PT_THREAD (protothread_game(struct pt *pt))
{
    PT_BEGIN(pt);
    static slingshot_input_t in;

    while (1) {
        // Wait until the buffer we draw into is no longer being displayed
        PT_YIELD_UNTIL(pt, draw_start_signal());
        char *fb = current_draw_buffer;     // the library changes this pointer every frame
        uint32_t t0 = time_us_32();
        frames_total++;

        if (step_done) {
            // Physics is idle: run the game rules, then start the next physics
            // step on core 1. It runs while we draw.
            input_poll(&in);
            game_begin_frame(&in);
            wifi_end_frame();               // vibration events -> slingshot
            step_done = false;
            sem_release(&step_sem);
        } else {
            // Physics is still busy with the last step (rare). Don't wait for it --
            // just redraw, and the game runs one frame slower.
            frames_late++;
        }
        uint32_t t1 = time_us_32();

        game_draw(fb);
        wifi_draw_overlay(fb);              // link status / warnings on top

        uint32_t t2 = time_us_32();
        if (t1 - t0 > t_logic_max) t_logic_max = t1 - t0;
        if (t2 - t1 > t_draw_max)  t_draw_max = t2 - t1;
    }
    PT_END(pt);
}

// ========================================
// === main
// ========================================
int main() {
    set_sys_clock_khz(150000, true);
    stdio_init_all();

    // Which board am I? (read before touching any VGA / audio hardware)
    gpio_init(ROLE_PIN);
    gpio_set_dir(ROLE_PIN, GPIO_IN);
    gpio_pull_up(ROLE_PIN);
    sleep_ms(1);
    if (gpio_get(ROLE_PIN) == 0) run_slingshot(core1_stack, sizeof core1_stack);   // never returns

    initVGA();
    wifi_init();       // MUST come after initVGA: VGA grabs fixed PIO state machines, Wi-Fi takes what's left
    input_init();
    loadcell_init();
    imu_init();
    audio_init();
    music_play(&song_happy);
    render_init();     // paints the scenery once (a fraction of a second)
    game_init();

    sem_init(&step_sem, 0, 1);
    multicore_reset_core1();
    multicore_launch_core1_with_stack(core1_main, core1_stack, sizeof core1_stack);

    pt_add_thread(protothread_serial);
    pt_add_thread(protothread_game);
    pt_add_thread(protothread_loadcell);
    pt_add_thread(protothread_imu);
    pt_schedule_start;
}

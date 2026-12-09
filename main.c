/**
 * Slingshot game -- main (Pico 2 / RP2350)
 *
 * One hardcoded level of blocks and pigs. Aim + power + fire come from the wireless
 * slingshot, or from serial commands (see input.c).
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

#define CORE1_STACK_WORDS 2048          // 8 kB: the physics solver needs more than the default 2 kB
static uint32_t core1_stack[CORE1_STACK_WORDS];

static void core1_main(void) {
    while (1) {
        sem_acquire_blocking(&step_sem);
        game_physics();
        step_done = true;
    }
}

// ==================================================
// === serial command thread (commands are in input.c)
// ==================================================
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

    while (1) {
        sprintf(pt_serial_out_buffer, "> ");
        serial_write;
        serial_read;
        input_handle_line(pt_serial_in_buffer, reply, sizeof reply);
        if (reply[0]) {
            strcpy(pt_serial_out_buffer, reply);
            serial_write;
        }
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

        if (step_done) {
            // Physics is idle: run the game rules, then start the next physics
            // step on core 1. It runs while we draw.
            input_poll(&in);
            game_begin_frame(&in);
            wifi_end_frame();               // vibration events -> slingshot
            step_done = false;
            sem_release(&step_sem);
        }
        // (if physics is still busy with the last step, just redraw: the game runs one frame slower)

        game_draw(fb);
        wifi_draw_overlay(fb);              // link status / warnings on top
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
    audio_init();
    music_play(&song_happy);
    render_init();     // paints the scenery once (a fraction of a second)
    game_init();

    sem_init(&step_sem, 0, 1);
    multicore_reset_core1();
    multicore_launch_core1_with_stxack(core1_main, core1_stack, sizeof core1_stack);

    pt_add_thread(protothread_serial);
    pt_add_thread(protothread_game);
    pt_schedule_start;
}

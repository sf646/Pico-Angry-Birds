// sling_board.c - the SLINGSHOT board (GP28 jumpered to GND): reads the sensors and sends them over Wi-Fi.
// This is the tested slingshot.c from the wireless prototype. The only changes: the HX711 and
// MPU6050 code now come from hx711.c / imu.c (shared with the wired version), and there's a
// buzz for popping a pig.
//
// WIRING
//   Load cell 1:  DAT -> GP2  (pin 4)    SCK -> GP3  (pin 5)
//   Load cell 2:  DAT -> GP14 (pin 19)   SCK -> GP15 (pin 20)
//   MPU6050:      SDA -> GP26 (pin 31)   SCL -> GP27 (pin 32)
//   Role jumper:  GP28 (pin 34) -> GND (pin 33)
//   All sensor boards VCC -> 3V3(OUT) (pin 36), GND -> GND
//   Vibration motor: GP12 (pin 16) -> 470 ohm -> 2N3904 base; emitter -> GND; collector -> motor blue;
//                    motor red -> VBUS (pin 40); 1N4001 across the motor, stripe toward 5V.
//                    NOTE: VBUS only has 5 V when USB is plugged in. On battery, take the motor's + from VSYS (pin 39).
//
// CORES
//   core 1: reads the sensors nonstop (IMU complementary filter at 1 kHz, HX711s whenever ready)
//   core 0: Wi-Fi - sends the latest readings to the VGA board 100x per second, prints them on USB serial
//
// AT POWER-UP: don't touch the slingshot for ~2 s. The load cells tare, and however you hold the IMU = 0 degrees.
//
// LED:    off = calibrating,  fast blink = looking for the VGA board,  slow blink = connected and sending
// MOTOR:  short tick = calibration done (you can touch it now), double tick = connected to the VGA board,
//         then whatever the game asks for (kick on launch, thud on the first hit, ...)
// SERIAL: this board's own USB port prints the readings 10x per second, even when the VGA board is off.

#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "pico/cyw43_arch.h"
#include "hardware/sync.h"
#include "hardware/pwm.h"
#include "lwip/udp.h"
#include "lwip/pbuf.h"
#include "link.h"
#include "hx711.h"
#include "imu.h"

#define SEND_PERIOD_US  10000    // 100 packets per second
#define TARE_SAMPLES    15       // ~1.5 s at 10 Hz
#define VIBE_PIN        12       // GP12 (physical pin 16) -> 470 ohm -> 2N3904 base
#define VIBE_TIMEOUT_US 300000   // no vibe packet for this long = stop the tension rumble
#define MOTOR_MAX       100      // strongest the motor ever goes, %. 0 = motor off.
                                 // 100 = full strength. Try ~50 if full strength makes the board drop out.

// =====================================================================
//                       vibration motor (GP12, PWM)
// =====================================================================
// A pattern = list of {strength %, milliseconds}, ending with {0, 0}.
// Tip: small motors often don't spin below ~30%, so keep "on" steps at 40% or more.
typedef struct { uint8_t level; uint16_t ms; } vibe_step_t;

static const vibe_step_t PAT_LAUNCH[] = { {100, 220}, {0, 0} };                               // big kick
static const vibe_step_t PAT_FIZZLE[] = { {45, 90}, {0, 0} };                                 // weak "pfft"
static const vibe_step_t PAT_LAND[]   = { {80, 120}, {0, 0} };                                // thud
static const vibe_step_t PAT_BEST[]   = { {100, 100}, {0, 80}, {100, 100}, {0, 80}, {100, 300}, {0, 0} }; // celebration
static const vibe_step_t PAT_RELOAD[] = { {50, 60}, {0, 0} };                                 // tiny tick
static const vibe_step_t PAT_PIG[]    = { {90, 70}, {0, 50}, {90, 140}, {0, 0} };             // pop-POP
static const vibe_step_t PAT_CALIB[]  = { {60, 120}, {0, 0} };                                // calibration done
static const vibe_step_t PAT_HELLO[]  = { {60, 80}, {0, 80}, {60, 80}, {0, 0} };              // connected

static const vibe_step_t *const event_patterns[VIBE_COUNT] = {
    [VIBE_LAUNCH] = PAT_LAUNCH, [VIBE_FIZZLE] = PAT_FIZZLE, [VIBE_LAND] = PAT_LAND,
    [VIBE_BEST]   = PAT_BEST,   [VIBE_RELOAD] = PAT_RELOAD, [VIBE_PIG]  = PAT_PIG,
};

static const vibe_step_t *vibe_pat = NULL;   // pattern playing right now (NULL = none)
static int      vibe_idx = 0;
static uint64_t vibe_step_end = 0;
static int      motor_level = -1;

static void motor_init(void) {
    gpio_set_drive_strength(VIBE_PIN, GPIO_DRIVE_STRENGTH_12MA);  // ~5 mA base current for the 2N3904
    gpio_set_function(VIBE_PIN, GPIO_FUNC_PWM);
    uint slice = pwm_gpio_to_slice_num(VIBE_PIN);
    pwm_set_wrap(slice, 999);                 // duty 0..1000
    pwm_set_clkdiv(slice, 150.0f);            // ~1 kHz at 150 MHz
    pwm_set_gpio_level(VIBE_PIN, 0);
    pwm_set_enabled(slice, true);
}

static void motor_set(int percent) {
    if (percent < 0) percent = 0;
    percent = percent * MOTOR_MAX / 100;      // scale every buzz down (or off)
    if (percent > 100) percent = 100;
    if (percent == motor_level) return;
    motor_level = percent;
    pwm_set_gpio_level(VIBE_PIN, percent * 10);
}

static void vibe_play(const vibe_step_t *pat, uint64_t now) {
    if (!pat) return;
    vibe_pat = pat;
    vibe_idx = 0;
    vibe_step_end = now + pat[0].ms * 1000ull;
}

// Call often (every 10 ms). A playing pattern wins; otherwise the continuous tension rumble.
static void vibe_update(uint64_t now, int tension) {
    while (vibe_pat && now >= vibe_step_end) {
        vibe_idx++;
        if (vibe_pat[vibe_idx].ms == 0) vibe_pat = NULL;              // pattern finished
        else vibe_step_end += vibe_pat[vibe_idx].ms * 1000ull;
    }
    motor_set(vibe_pat ? vibe_pat[vibe_idx].level : tension);
}

// Vibe packets from the VGA board arrive here (interrupt). Just store the latest one.
static vibe_packet_t rx_vibe;
static volatile uint32_t rx_vibe_count = 0;
static volatile uint64_t rx_vibe_us = 0;

static void on_vibe_packet(void *arg, struct udp_pcb *pcb, struct pbuf *p, const ip_addr_t *addr, u16_t port) {
    vibe_packet_t v;
    if (p->tot_len == sizeof v && pbuf_copy_partial(p, &v, sizeof v, 0) == sizeof v && v.magic == VIBE_MAGIC) {
        rx_vibe = v;
        rx_vibe_count++;
        rx_vibe_us = time_us_64();
    }
    pbuf_free(p);
}

// =====================================================================
//                         load cells (hx711.c)
// =====================================================================
typedef struct {
    hx711_t hx;
    uint dat, sck;
    int32_t offset;   // tare value
    int32_t latest;   // most recent reading minus tare
    bool ok;          // answered during tare
} cell_t;

static cell_t cell1 = { .dat = 2,  .sck = 3  };
static cell_t cell2 = { .dat = 14, .sck = 15 };

// Wait for a reading, but give up after timeout_ms (so a disconnected HX711 can't freeze the board).
static bool cell_wait(const cell_t *c, uint32_t timeout_ms) {
    absolute_time_t deadline = make_timeout_time_ms(timeout_ms);
    while (!hx711_ready(&c->hx)) if (time_reached(deadline)) return false;
    return true;
}

// Tare both cells together. A cell that doesn't answer is marked not ok and skipped from then on.
static void tare_cells(void) {
    int64_t s1 = 0, s2 = 0;
    int n1 = 0, n2 = 0;
    cell1.ok = cell2.ok = true;
    for (int i = 0; i < TARE_SAMPLES; i++) {
        if (cell1.ok) { if (cell_wait(&cell1, 500)) { s1 += hx711_read(&cell1.hx); n1++; } else cell1.ok = false; }
        if (cell2.ok) { if (cell_wait(&cell2, 500)) { s2 += hx711_read(&cell2.hx); n2++; } else cell2.ok = false; }
    }
    if (n1) cell1.offset = (int32_t)(s1 / n1);
    if (n2) cell2.offset = (int32_t)(s2 / n2);
    if (cell1.ok) printf("load cell 1: ok, tare = %ld\n", (long)cell1.offset);
    else          printf("load cell 1: NO RESPONSE - check DAT->GP2 (pin 4), SCK->GP3 (pin 5), 3V3, GND\n");
    if (cell2.ok) printf("load cell 2: ok, tare = %ld\n", (long)cell2.offset);
    else          printf("load cell 2: NO RESPONSE - check DAT->GP14 (pin 19), SCK->GP15 (pin 20), 3V3, GND\n");
}

// =====================================================================
//         core 1: sensors -> "shared" (guarded by a spin lock)
// =====================================================================
typedef struct {
    uint32_t sample_seq, sample_us;
    int32_t  cell1, cell2;
    float    comp_deg, accel_deg;
} snapshot_t;

static snapshot_t shared;          // written by core 1, copied by core 0
static spin_lock_t *shared_lock;   // so core 0 never copies a half-updated snapshot

static snapshot_t get_snapshot(void) {
    uint32_t s = spin_lock_blocking(shared_lock);
    snapshot_t copy = shared;
    spin_unlock(shared_lock, s);
    return copy;
}

static void core1_sensors(void) {
    uint64_t next_imu_us = time_us_64();
    while (true) {
        uint64_t now = time_us_64();
        if (imu_found() && now >= next_imu_us) {
            next_imu_us = now + 1000;             // 1 kHz, like slingshot.c
            imu_poll();
            uint32_t s = spin_lock_blocking(shared_lock);
            shared.comp_deg = imu_angle_deg();    // already relative to the power-up zero
            shared.accel_deg = imu_accel_deg();
            spin_unlock(shared_lock, s);
        }
        bool fresh = false;
        if (cell1.ok && hx711_ready(&cell1.hx)) { cell1.latest = hx711_read(&cell1.hx) - cell1.offset; fresh = true; }
        if (cell2.ok && hx711_ready(&cell2.hx)) { cell2.latest = hx711_read(&cell2.hx) - cell2.offset; fresh = true; }
        if (fresh) {
            uint32_t s = spin_lock_blocking(shared_lock);
            shared.cell1 = cell1.latest;
            shared.cell2 = cell2.latest;
            shared.sample_us = (uint32_t)time_us_64();
            shared.sample_seq++;
            spin_unlock(shared_lock, s);
        }
    }
}

// =====================================================================
//                    core 0: Wi-Fi sender + serial
// =====================================================================
static struct udp_pcb *pcb;
static ip_addr_t dest;

static void send_packet(const packet_t *pkt) {
    cyw43_arch_lwip_begin();   // lwIP isn't thread-safe: wrap every call
    struct pbuf *p = pbuf_alloc(PBUF_TRANSPORT, sizeof *pkt, PBUF_RAM);
    if (p) {
        memcpy(p->payload, pkt, sizeof *pkt);
        udp_sendto(pcb, p, &dest, UDP_PORT);
        pbuf_free(p);
    }
    cyw43_arch_lwip_end();
}

static int wifi_status(void) {
    cyw43_arch_lwip_begin();
    int st = cyw43_tcpip_link_status(&cyw43_state, CYW43_ITF_STA);
    cyw43_arch_lwip_end();
    return st;   // CYW43_LINK_UP (3) = connected; 1-2 = joining; <= 0 = not connected
}

void run_slingshot(uint32_t *core1_stack, size_t core1_stack_bytes) {
    sleep_ms(1000);   // let USB serial come up (doesn't wait for it: works on battery too)
    printf("\n=== SLINGSHOT board (GP28 jumpered to GND) ===\n");
    motor_init();
    hx711_init(&cell1.hx, cell1.dat, cell1.sck);
    hx711_init(&cell2.hx, cell2.dat, cell2.sck);
    imu_init();
    printf("taring load cells - don't touch them...\n");
    tare_cells();

    shared_lock = spin_lock_init(spin_lock_claim_unused(true));
    multicore_reset_core1();
    multicore_launch_core1_with_stack(core1_sensors, core1_stack, core1_stack_bytes);
    // let the IMU filter settle; imu.c zeroes itself 0.5 s after its first update
    absolute_time_t settle = make_timeout_time_ms(1000);
    while (imu_found() && !imu_ready() && !time_reached(settle)) tight_loop_contents();
    printf("calibration done\n");
    motor_set(PAT_CALIB[0].level);                     // tick = "done calibrating, you can touch it now"
    sleep_ms(PAT_CALIB[0].ms);
    motor_set(0);

    if (cyw43_arch_init()) { printf("Wi-Fi chip init FAILED\n"); while (true) tight_loop_contents(); }
    cyw43_arch_enable_sta_mode();
    cyw43_wifi_pm(&cyw43_state, CYW43_NONE_PM);   // no Wi-Fi power saving: the radio never naps -> lower delay, fewer drops
    cyw43_arch_lwip_begin();
    pcb = udp_new();
    struct udp_pcb *vibe_pcb = udp_new();              // listens for buzz commands from the VGA board
    udp_bind(vibe_pcb, IP_ANY_TYPE, VIBE_PORT);
    udp_recv(vibe_pcb, on_vibe_packet, NULL);
    cyw43_arch_lwip_end();
    ipaddr_aton(VGA_IP, &dest);

    packet_t pkt = {
        .magic = PACKET_MAGIC,
        .imu_ok = imu_ready(), .cell1_ok = cell1.ok, .cell2_ok = cell2.ok,
    };
    uint64_t next_send = time_us_64(), next_print = 0, next_join = 0;
    bool connected = false, was_connected = false, led = false;
    bool vibe_synced = false;      // have we seen the VGA board's current event_seq yet?
    uint8_t last_event_seq = 0;
    int drops = 0;                 // times we lost the network since power-up
    int32_t rssi = 0;              // signal strength in dBm (-30 great ... -70 weak ... -85 about to drop)
    uint64_t next_rssi = 0;

    while (true) {
        uint64_t now = time_us_64();
        if (now < next_send) continue;
        next_send += SEND_PERIOD_US;
        if (next_send < now) next_send = now + SEND_PERIOD_US;   // catch up after a stall

        // ---- Wi-Fi: join (and re-join) the VGA board's network without ever blocking ----
        int st = wifi_status();
        connected = (st == CYW43_LINK_UP);
        if (!connected && st <= CYW43_LINK_DOWN && now >= next_join) {
            cyw43_arch_wifi_connect_async(WIFI_SSID, WIFI_PASS, CYW43_AUTH_WPA2_AES_PSK);
            next_join = now + 3000000;   // give each attempt 3 s
        }
        if (connected != was_connected) {
            printf(connected ? ">>> connected to '%s', sending to %s\n" : ">>> lost '%s', looking for it again\n",
                   WIFI_SSID, VGA_IP);
            was_connected = connected;
            if (connected) {
                vibe_play(PAT_HELLO, now);                 // double tick = connected
                cyw43_wifi_pm(&cyw43_state, CYW43_NONE_PM); // make sure power saving is still off after joining
            } else {
                drops++;
            }
        }

        // ---- vibration: play new events from the VGA board, otherwise the tension rumble ----
        uint32_t irq = save_and_disable_interrupts();  // copy the latest vibe packet in one piece
        vibe_packet_t v = rx_vibe;
        uint32_t vcount = rx_vibe_count;
        uint64_t vlast = rx_vibe_us;
        restore_interrupts(irq);
        bool vibe_alive = vcount > 0 && now - vlast < VIBE_TIMEOUT_US;
        if (!vibe_alive) {
            vibe_synced = false;                       // VGA board gone: next packet re-syncs, doesn't replay
        } else if (!vibe_synced) {
            last_event_seq = v.event_seq;              // don't replay an old event when (re)connecting
            vibe_synced = true;
        } else if (v.event_seq != last_event_seq) {
            last_event_seq = v.event_seq;
            if (v.event < VIBE_COUNT) vibe_play(event_patterns[v.event], now);
        }
        vibe_update(now, vibe_alive ? v.tension : 0);

        // ---- build + send the packet ----
        snapshot_t snap = get_snapshot();
        pkt.sample_seq = snap.sample_seq;
        pkt.sample_us  = snap.sample_us;
        pkt.cell1      = snap.cell1;
        pkt.cell2      = snap.cell2;
        pkt.angle_deg  = snap.comp_deg;
        pkt.accel_deg  = snap.accel_deg;
        if (connected) { pkt.seq++; send_packet(&pkt); }

        // ---- LED: fast blink = searching, slow blink = connected (only touch it when it changes) ----
        bool want = connected ? ((now / 500000) & 1) : ((now / 100000) & 1);
        if (want != led) { led = want; cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, led); }

        // ---- serial, 10x per second ----
        if (connected && now >= next_rssi) {
            next_rssi = now + 1000000;
            cyw43_wifi_get_rssi(&cyw43_state, &rssi);
        }
        if (now >= next_print) {
            next_print = now + 100000;
            printf("%s signal=%4lddBm drops=%d sent=%-7lu motor=%3d%% | cell1=%8ld%s cell2=%8ld%s | angle=%6.1f (accel %6.1f)%s\n",
                   connected ? "WIFI OK  " : "searching", (long)(connected ? rssi : 0), drops,
                   (unsigned long)pkt.seq, motor_level,
                   (long)snap.cell1, cell1.ok ? "" : "(MISSING)",
                   (long)snap.cell2, cell2.ok ? "" : "(MISSING)",
                   pkt.angle_deg, pkt.accel_deg, imu_found() ? "" : " IMU MISSING");
        }
    }
}

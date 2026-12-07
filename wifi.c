// wifi.c -- VGA board: Wi-Fi access point, slingshot packets in, vibration packets out.
// Receive / link health / re-zero / restart logic is from the tested bird_game.c.
#include "wifi.h"
#include "slingshot/release.h"
#include "gfx.h"
#include "game.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "pico/cyw43_arch.h"
#include "hardware/sync.h"
#include "lwip/udp.h"
#include "lwip/pbuf.h"

// ============================ TUNING ============================
#define LINK_TIMEOUT_US  300000    // no packet for this long = slingshot disconnected
#define VIBE_TENSION_MIN 0         // motor % rumble when you just start pulling...
#define VIBE_TENSION_MAX 0         // ...rising to this at full power. 0 and 0 = OFF (too much current).
                                   // To bring it back, try e.g. 35 and 80.
// If the load cells drift (power not ~0 with nobody touching it): type `tare` on serial,
// or power-cycle the slingshot board (it re-tares at power-up).
// =================================================================

static bool wifi_ok = false;

// ---------------- receive (lwIP calls on_packet from an interrupt) ----------------
static packet_t rx_pkt;
static volatile uint32_t rx_count = 0;
static volatile uint64_t rx_last_us = 0;

static void on_packet(void *arg, struct udp_pcb *pcb, struct pbuf *p, const ip_addr_t *addr, u16_t port) {
    packet_t pkt;
    if (p->tot_len == sizeof pkt && pbuf_copy_partial(p, &pkt, sizeof pkt, 0) == sizeof pkt
        && pkt.magic == PACKET_MAGIC) {
        rx_pkt = pkt;
        rx_count++;
        rx_last_us = time_us_64();
    }
    pbuf_free(p);
}

// Copy the latest packet out with interrupts off, so it can't change halfway through the copy.
static uint32_t get_latest_packet(packet_t *out, uint64_t *last_us) {
    uint32_t irq = save_and_disable_interrupts();
    *out = rx_pkt;
    *last_us = rx_last_us;
    uint32_t count = rx_count;
    restore_interrupts(irq);
    return count;
}

// ---------------- state (all on core 0) ----------------
static packet_t pkt;                    // latest packet
static bool     linked, was_linked, ever_linked, led;
static uint32_t count;
static int32_t  off1, off2;             // extra re-zero offsets, on top of the slingshot's own tare
static uint32_t last_sample_seq, last_pkt_seq;
static release_t rel;
static float    power;
static bool     aiming;

// link health
static int      pkt_rate, link_drops;
static uint32_t rate_prev, worst_gap_ms, worst_gap_cur;
static uint64_t next_rate_us;

// vibration
static struct udp_pcb *vibe_pcb = NULL;
static ip_addr_t slingshot_addr;
static uint8_t  vibe_event_id = VIBE_NONE, vibe_event_seq = 0;
static uint8_t  pending_event = VIBE_NONE;

void wifi_init(void) {
    if (cyw43_arch_init()) { printf("Wi-Fi chip init FAILED -- playing without the wireless slingshot\r\n"); return; }
    cyw43_wifi_ap_set_channel(&cyw43_state, WIFI_CHANNEL);   // must be set before the AP starts
    cyw43_arch_enable_ap_mode(WIFI_SSID, WIFI_PASS, CYW43_AUTH_WPA2_AES_PSK);
    cyw43_wifi_pm(&cyw43_state, CYW43_NONE_PM);              // no Wi-Fi power saving: lower delay, fewer drops
    cyw43_arch_lwip_begin();
    struct udp_pcb *pcb = udp_new();
    udp_bind(pcb, IP_ANY_TYPE, UDP_PORT);
    udp_recv(pcb, on_packet, NULL);
    vibe_pcb = udp_new();
    cyw43_arch_lwip_end();
    ipaddr_aton(SLINGSHOT_IP, &slingshot_addr);
    release_reset(&rel);
    wifi_ok = true;
    printf("made Wi-Fi network '%s' on channel %d, my IP = %s, listening on port %d\r\n",
           WIFI_SSID, WIFI_CHANNEL, VGA_IP, UDP_PORT);
}

static float force_now(void) {
    return fabsf((float)(pkt.cell1 - off1)) + fabsf((float)(pkt.cell2 - off2));
}

void wifi_rezero(void) {
    if (!linked) return;
    off1 = pkt.cell1;
    off2 = pkt.cell2;
    release_reset(&rel);
    printf("slingshot load cells re-zeroed\r\n");
}

void wifi_poll(remote_input_t *out, bool game_aiming) {
    memset(out, 0, sizeof *out);
    aiming = game_aiming;
    if (!wifi_ok) return;

    uint64_t now = time_us_64();
    uint64_t last_rx_us;
    count = get_latest_packet(&pkt, &last_rx_us);
    linked = count > 0 && now - last_rx_us < LINK_TIMEOUT_US;
    if (linked != led) { led = linked; cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, led); }

    // ---- link health: packets per second (want ~100), longest silence, number of dropouts ----
    if (was_linked && !linked) {
        link_drops++;
        release_reset(&rel);                    // lost the slingshot mid-pull: no launch
        printf("!!! slingshot link dropped (#%d)\r\n", link_drops);
    }
    if (linked && !was_linked) printf("slingshot connected\r\n");
    was_linked = linked;
    if (linked) ever_linked = true;
    if (count > 0) {
        uint32_t gap = (uint32_t)((now - last_rx_us) / 1000);
        if (gap > worst_gap_cur) worst_gap_cur = gap;
    }
    if (now >= next_rate_us) {
        next_rate_us = now + 1000000;
        pkt_rate = (int)(count - rate_prev);
        rate_prev = count;
        worst_gap_ms = worst_gap_cur;
        worst_gap_cur = 0;
    }
    if (!linked) { power = 0; return; }

    // ---- slingshot restarted (it re-tared itself): drop our extra offsets ----
    if (pkt.seq < last_pkt_seq) {
        off1 = off2 = 0;
        release_reset(&rel);
        last_sample_seq = pkt.sample_seq;
        printf("slingshot restarted\r\n");
    }
    last_pkt_seq = pkt.seq;

    float force = force_now();
    power = force / FULL_FORCE;
    if (power > 1.0f) power = 1.0f;

    // ---- release detection, on the slingshot's own clock ----
    if (pkt.sample_seq != last_sample_seq) {   // a new load cell sample arrived
        last_sample_seq = pkt.sample_seq;
        float fp;
        release_event_t ev = release_feed(&rel, pkt.sample_us, power, &fp);
        if (ev == REL_FIRE) {
            out->fire = true;
            out->fire_power = fp;
            printf("slingshot: RELEASE, power %d%%\r\n", (int)(fp * 100.0f));
        } else if (ev == REL_FIZZLE) {
            if (game_aiming) haptic_event(VIBE_FIZZLE);
            printf("slingshot: eased off slowly, no launch\r\n");
        }
    }

    out->linked = true;
    out->imu_ok = pkt.imu_ok;
    out->power = power;
    out->angle_deg = pkt.angle_deg;
}

// ---------------- vibration ----------------
// If several events land in the same frame, keep the one that matters most.
static int event_rank(uint8_t ev) {
    switch (ev) {
    case VIBE_BEST:   return 6;
    case VIBE_LAUNCH: return 5;
    case VIBE_PIG:    return 4;
    case VIBE_LAND:   return 3;
    case VIBE_FIZZLE: return 2;
    case VIBE_RELOAD: return 1;
    default:          return 0;
    }
}

void haptic_event(uint8_t ev) {
    if (!linked) return;
    if (event_rank(ev) > event_rank(pending_event)) pending_event = ev;
}

void wifi_end_frame(void) {
    if (!wifi_ok || !linked || !vibe_pcb) return;
    if (pending_event != VIBE_NONE) {
        vibe_event_id = pending_event;
        vibe_event_seq++;
        pending_event = VIBE_NONE;
    }
    int tension = (aiming && rel.pulling)
        ? (int)(VIBE_TENSION_MIN + power * (VIBE_TENSION_MAX - VIBE_TENSION_MIN)) : 0;
    vibe_packet_t v = { .magic = VIBE_MAGIC, .tension = (uint8_t)tension,
                        .event = vibe_event_id, .event_seq = vibe_event_seq };
    cyw43_arch_lwip_begin();
    struct pbuf *p = pbuf_alloc(PBUF_TRANSPORT, sizeof v, PBUF_RAM);
    if (p) {
        memcpy(p->payload, &v, sizeof v);
        udp_sendto(vibe_pcb, p, &slingshot_addr, VIBE_PORT);
        pbuf_free(p);
    }
    cyw43_arch_lwip_end();
}

// ---------------- on-screen status ----------------
static void text_centered(int y, const char *s, int scale, char c) {
    gfx_text_outlined(SCREEN_W / 2 - gfx_text_width(s, scale) / 2, y, s, scale, c, BLACK);
}

void wifi_draw_overlay(char *framebuffer) {
    gfx_target(framebuffer);
    gfx_set_shake(0);
    char buf[64];

    if (!wifi_ok) {
        snprintf(buf, sizeof buf, "wifi: chip init failed");
    } else if (!ever_linked) {
        snprintf(buf, sizeof buf, "slingshot: waiting (wifi ch%d)", WIFI_CHANNEL);
    } else {
        snprintf(buf, sizeof buf, "slingshot: %d pkt/s  gap %lums  drops %d",
                 pkt_rate, (unsigned long)worst_gap_ms, link_drops);
    }
    char c = (!wifi_ok || (ever_linked && !linked)) ? RED : (linked && pkt_rate < 80 ? YELLOW : WHITE);
    gfx_text_outlined(SCREEN_W - 6 - gfx_text_width(buf, 1), 448, buf, 1, c, BLACK);

    if (!wifi_ok) return;
    if (ever_linked && !linked) {
        text_centered(100, "SLINGSHOT DISCONNECTED", 3, RED);
        text_centered(130, "playing with serial / wired input until it's back", 1, WHITE);
        return;
    }
    if (linked) {
        int y = 100;
        if (!pkt.imu_ok)   { text_centered(y, "IMU NOT FOUND on slingshot board - check SDA GP26 / SCL GP27, then reset it", 1, RED); y += 12; }
        if (!pkt.cell1_ok) { text_centered(y, "LOAD CELL 1 NOT FOUND - check DAT GP2 / SCK GP3", 1, RED); y += 12; }
        if (!pkt.cell2_ok) { text_centered(y, "LOAD CELL 2 NOT FOUND - check DAT GP14 / SCK GP15", 1, RED); }
    }
}

// ---------------- serial ----------------
bool wifi_handle_line(const char *line, char *reply, size_t reply_len) {
    char cmd[16] = {0};
    if (sscanf(line, "%15s", cmd) < 1) return false;
    for (char *c = cmd; *c; c++) *c = (char)tolower((unsigned char)*c);
    if (strcmp(cmd, "link")) return false;

    if (!wifi_ok) {
        snprintf(reply, reply_len, "wifi: chip init failed\r\n");
    } else if (!linked) {
        snprintf(reply, reply_len, "wifi: '%s' ch%d, slingshot %s (dropouts %d)\r\n",
                 WIFI_SSID, WIFI_CHANNEL, ever_linked ? "DISCONNECTED" : "not seen yet", link_drops);
    } else {
        snprintf(reply, reply_len,
                 "wifi: %d pkt/s (want 100), longest gap %lu ms, dropouts %d\r\n"
                 "  cell1=%ld cell2=%ld (after re-zero) power=%d%%  angle=%.1f (accel %.1f)  imu=%s\r\n",
                 pkt_rate, (unsigned long)worst_gap_ms, link_drops,
                 (long)(pkt.cell1 - off1), (long)(pkt.cell2 - off2), (int)(power * 100.0f),
                 pkt.angle_deg, pkt.accel_deg, pkt.imu_ok ? "ok" : "MISSING");
    }
    return true;
}

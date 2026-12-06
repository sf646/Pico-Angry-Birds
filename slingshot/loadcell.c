// loadcell.c -- two load cells through two HX711s, polled from a protothread.
// Same wiring, tare and force math as the tested wireless slingshot (slingshot.c + bird_game.c),
// but wired straight to the VGA Pico for now.
//
// Wiring:
//   Load cell 1 (HX711):  DAT -> GP2   (pin 4)     SCK -> GP3   (pin 5)
//   Load cell 2 (HX711):  DAT -> GP14  (pin 19)    SCK -> GP15  (pin 20)
//   HX711 VCC -> 3V3(OUT) (pin 36), GND -> GND.  Use 3.3 V, NOT 5 V.
//   Load cell -> HX711 board: red->E+, black->E-, green->A+, white->A-
//
// At power-up: don't touch the slingshot for ~2 s, the cells tare themselves.
//
// Serial commands:
//   force    one reading
//   watch    live readings on/off (10 per second) -- use this to tune LC_FULL_FORCE
//   tare     zero both cells again (nothing pulling on the sling)
//
// Firing: pull, then let go FAST -> the bird launches (loadcell_take_release).
// Easing off slowly does nothing.
#include "loadcell.h"
#include "hx711.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pico/stdlib.h"

// ---------------- settings ----------------
#define LC_FULL_FORCE    200000.0f  // counts (both cells added) that = 100% power. Same as bird_game.c.
#define LC_TARE_SAMPLES  15         // ~1.5 s at 10 Hz
#define LC_TIMEOUT_US    1000000    // no reading for this long = cell missing
#define LC_WATCH_PERIOD_US 100000
// release detection -- same numbers as bird_game.c
#define LC_AIM_FORCE        0.06f    // above this fraction of LC_FULL_FORCE you are "pulling"
#define LC_RELEASE_DROP     0.35f    // release = force falls below 35% of its recent peak...
#define LC_RELEASE_WINDOW_US 300000  // ...within this much time (0.3 s). Slower than that = no launch.
// ------------------------------------------

typedef struct {
    hx711_t hx;
    int pin_dat, pin_sck;
    int32_t offset;        // tare value
    int32_t latest;        // most recent reading minus tare
    bool have_sample;
    uint32_t last_us;      // when the last reading came in
    bool tared;
    int64_t tare_sum;      // tare in progress: running sum / count
    int tare_n;
    bool taring;
} cell_t;

static cell_t cells[2] = {
    { .pin_dat = 2,  .pin_sck = 3  },
    { .pin_dat = 14, .pin_sck = 15 },
};

static bool watching;
static uint32_t last_watch_us;

// ---- release detection ----
// Recent total-force samples, timestamped when they were read.
typedef struct { uint32_t t; float f; } sample_t;
#define HIST_N 16
static sample_t hist[HIST_N];
static int hist_head;
static bool pulling;            // force went above LC_AIM_FORCE and hasn't been let go yet
static bool release_pending;    // a release happened; waiting for input_poll to take it
static float release_power;

static bool cell_present(const cell_t *c) {
    return c->have_sample && (time_us_32() - c->last_us) < LC_TIMEOUT_US;
}

static void start_tare(void) {
    for (int i = 0; i < 2; i++) {
        cells[i].taring = true;
        cells[i].tare_sum = 0;
        cells[i].tare_n = 0;
    }
}

void loadcell_init(void) {
    for (int i = 0; i < 2; i++) hx711_init(&cells[i].hx, cells[i].pin_dat, cells[i].pin_sck);
    start_tare();   // auto-tare from the first readings
}

bool loadcell_ready(void) {
    bool any = false;
    for (int i = 0; i < 2; i++)
        if (cell_present(&cells[i]) && cells[i].tared) any = true;
    return any;
}

float loadcell_power(void) {
    // Like bird_game.c: add the size of both readings (a cell wired "backwards" still counts).
    float force = 0.0f;
    for (int i = 0; i < 2; i++)
        if (cell_present(&cells[i]) && cells[i].tared) force += (float)abs(cells[i].latest);
    float p = force / LC_FULL_FORCE;
    return p > 1.0f ? 1.0f : p;
}

static void hist_push(uint32_t t, float f) {
    hist_head = (hist_head + 1) % HIST_N;
    hist[hist_head].t = t;
    hist[hist_head].f = f;
}

// biggest force seen in the last LC_RELEASE_WINDOW_US
static float hist_recent_peak(uint32_t now) {
    float peak = 0.0f;
    for (int i = 0; i < HIST_N; i++)
        if (now - hist[i].t <= LC_RELEASE_WINDOW_US && hist[i].f > peak) peak = hist[i].f;
    return peak;
}

// Called every time a new reading comes in.
static void check_release(uint32_t now) {
    if (!loadcell_ready()) { pulling = false; return; }
    float power = loadcell_power();
    hist_push(now, power);

    if (!pulling) {
        if (power > LC_AIM_FORCE) pulling = true;
        return;
    }
    float peak = hist_recent_peak(now);
    if (peak > LC_AIM_FORCE * 2 && power < peak * LC_RELEASE_DROP) {
        // FAST drop -> launch with the strength from just before letting go
        pulling = false;
        release_pending = true;
        release_power = peak;
        printf("load cells: RELEASE, power %d%%\r\n", (int)(peak * 100.0f));
    } else if (power < LC_AIM_FORCE) {
        pulling = false;                 // eased off slowly: no launch
        printf("load cells: eased off slowly, no launch\r\n");
    }
}

bool loadcell_take_release(float *power) {
    if (!release_pending) return false;
    release_pending = false;
    *power = release_power;
    return true;
}

static void format_reading(char *buf, size_t len) {
    int n = 0;
    for (int i = 0; i < 2 && n < (int)len; i++) {
        const cell_t *c = &cells[i];
        if (!cell_present(c))
            n += snprintf(buf + n, len - n, "cell%d: NOT DETECTED (DAT=GP%d SCK=GP%d)   ",
                          i + 1, c->pin_dat, c->pin_sck);
        else if (!c->tared)
            n += snprintf(buf + n, len - n, "cell%d: taring...   ", i + 1);
        else
            n += snprintf(buf + n, len - n, "cell%d=%8ld   ", i + 1, (long)c->latest);
    }
    if (n < (int)len)
        snprintf(buf + n, len - n, "power=%3d%%\r\n", (int)(loadcell_power() * 100.0f));
}

void loadcell_poll(void) {
    uint32_t now = time_us_32();
    bool fresh = false;

    for (int i = 0; i < 2; i++) {
        cell_t *c = &cells[i];
        if (!hx711_ready(&c->hx)) continue;
        int32_t raw = hx711_read(&c->hx);
        c->have_sample = true;
        c->last_us = now;
        if (c->taring) {
            c->tare_sum += raw;
            if (++c->tare_n >= LC_TARE_SAMPLES) {
                c->offset = (int32_t)(c->tare_sum / c->tare_n);
                c->taring = false;
                c->tared = true;
                printf("load cell %d: tared (offset %ld)\r\n", i + 1, (long)c->offset);
            }
        }
        c->latest = raw - c->offset;
        fresh = true;
    }
    if (fresh) check_release(now);

    if (watching && now - last_watch_us >= LC_WATCH_PERIOD_US) {
        char buf[160];
        last_watch_us = now;
        format_reading(buf, sizeof buf);
        printf("%s", buf);
    }
}

bool loadcell_handle_line(const char *line, char *reply, size_t reply_len) {
    char cmd[16] = {0};
    if (sscanf(line, "%15s", cmd) < 1) return false;
    for (char *c = cmd; *c; c++) *c = (char)tolower((unsigned char)*c);

    if (!strcmp(cmd, "force")) {
        format_reading(reply, reply_len);
    } else if (!strcmp(cmd, "watch")) {
        watching = !watching;
        snprintf(reply, reply_len, "watch %s\r\n", watching ? "on" : "off");
    } else if (!strcmp(cmd, "tare")) {
        start_tare();
        pulling = release_pending = false;
        snprintf(reply, reply_len, "taring -- keep the sling unloaded for ~2 s...\r\n");
    } else {
        return false;
    }
    return true;
}

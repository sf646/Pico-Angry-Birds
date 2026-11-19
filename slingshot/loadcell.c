// loadcell.c -- one load cell through an HX711, polled from a protothread.
//
// Wiring:
//   HX711 VCC -> 3V3(OUT)     HX711 GND -> GND
//   HX711 DT  -> GP2          HX711 SCK -> GP3
//   Load cell: red E+, black E-, white A-, green A+  (if pulling makes the
//   reading go negative, swap white/green -- or just calibrate, which handles it)
//
// Serial commands:
//   force         one reading
//   watch         live readings on/off (10 per second)
//   tare          zero it (nothing pulling on the sling)
//   cal <grams>   calibrate: hang a known weight first, then send its mass
#include "loadcell.h"
#include "hx711.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"

// ---------------- settings ----------------
#define LC_PIN_DOUT 2
#define LC_PIN_SCK 3
#define LC_AVG_SAMPLES 20        // readings averaged for tare / calibration
// Counts per gram. 0 = uncalibrated. Run `cal`, then paste the printed value
// here so it survives a reboot.
#define LC_SCALE_COUNTS_PER_GRAM 0.0f
#define LC_WATCH_PERIOD_US 100000
// ------------------------------------------

static hx711_t cell;
static int32_t last_raw;
static bool have_sample;
static uint32_t last_sample_us;

// samples per second (~10 or ~80, depending on the HX711 board's RATE pin)
static uint32_t sps_count, sps_window_us;
static float sps;

// tare / calibration average running in the background
typedef enum { JOB_NONE, JOB_TARE, JOB_CAL } job_t;
static job_t job;
static int64_t job_sum;
static int job_n;
static float cal_grams;

static bool watching;
static uint32_t last_watch_us;

void loadcell_init(void) {
    hx711_init(&cell, LC_PIN_DOUT, LC_PIN_SCK);
    cell.scale = LC_SCALE_COUNTS_PER_GRAM;
    sps_window_us = time_us_32();
    job = JOB_TARE;  // auto-tare from the first readings
}

bool loadcell_present(void) {
    return have_sample && (time_us_32() - last_sample_us) < 1000000;
}

int32_t loadcell_net(void) {
    return last_raw - cell.offset;
}

float loadcell_grams(void) {
    return cell.scale != 0.0f ? loadcell_net() / cell.scale : 0.0f;
}

static void format_reading(char *buf, size_t len) {
    if (!loadcell_present()) {
        snprintf(buf, len, "load cell: not detected (DT=GP%d, SCK=GP%d)\r\n",
                 LC_PIN_DOUT, LC_PIN_SCK);
    } else if (cell.scale != 0.0f) {
        snprintf(buf, len, "raw %ld  net %ld  %.1f g  (%.0f sps)\r\n",
                 (long)last_raw, (long)loadcell_net(), loadcell_grams(), sps);
    } else {
        snprintf(buf, len, "raw %ld  net %ld  uncalibrated  (%.0f sps)\r\n",
                 (long)last_raw, (long)loadcell_net(), sps);
    }
}

static void finish_job(void) {
    int32_t avg = (int32_t)(job_sum / job_n);
    if (job == JOB_TARE) {
        cell.offset = avg;
        printf("load cell: tared (offset %ld)\r\n", (long)avg);
    } else {
        float scale = (float)(avg - cell.offset) / cal_grams;
        if (scale == 0.0f) {
            printf("load cell: cal failed -- no change from tare, is the weight on?\r\n");
        } else {
            cell.scale = scale;  // negative is fine: it just flips the sign
            printf("load cell: scale = %.4f counts/g -- put %.4ff in "
                   "LC_SCALE_COUNTS_PER_GRAM (loadcell.c) to keep it\r\n", scale, scale);
        }
    }
    job = JOB_NONE;
}

void loadcell_poll(void) {
    uint32_t now = time_us_32();

    if (hx711_is_ready(&cell)) {
        int32_t raw;
        if (hx711_read_raw(&cell, &raw, 0)) {
            last_raw = raw;
            have_sample = true;
            last_sample_us = now;
            sps_count++;
            if (job != JOB_NONE) {
                job_sum += raw;
                if (++job_n >= LC_AVG_SAMPLES) finish_job();
            }
        }
    }

    if (now - sps_window_us >= 1000000) {
        sps = sps_count * 1e6f / (float)(now - sps_window_us);
        sps_count = 0;
        sps_window_us = now;
    }

    if (watching && now - last_watch_us >= LC_WATCH_PERIOD_US) {
        char buf[96];
        last_watch_us = now;
        format_reading(buf, sizeof buf);
        printf("%s", buf);
    }
}

static void start_job(job_t j) {
    job_sum = 0;
    job_n = 0;
    job = j;
}

bool loadcell_handle_line(const char *line, char *reply, size_t reply_len) {
    char cmd[16] = {0};
    float value = 0.0f;
    int n = sscanf(line, "%15s %f", cmd, &value);
    if (n < 1) return false;
    for (char *c = cmd; *c; c++) *c = (char)tolower((unsigned char)*c);

    if (!strcmp(cmd, "force")) {
        format_reading(reply, reply_len);
    } else if (!strcmp(cmd, "watch")) {
        watching = !watching;
        snprintf(reply, reply_len, "watch %s\r\n", watching ? "on" : "off");
    } else if (!strcmp(cmd, "tare")) {
        if (!loadcell_present()) { format_reading(reply, reply_len); return true; }
        start_job(JOB_TARE);
        snprintf(reply, reply_len, "taring -- keep the sling unloaded...\r\n");
    } else if (!strcmp(cmd, "cal")) {
        if (!loadcell_present()) { format_reading(reply, reply_len); return true; }
        if (n < 2 || value <= 0.0f) {
            snprintf(reply, reply_len, "usage: cal <grams>  (hang the weight first)\r\n");
            return true;
        }
        cal_grams = value;
        start_job(JOB_CAL);
        snprintf(reply, reply_len, "calibrating with %.1f g...\r\n", value);
    } else {
        return false;
    }
    return true;
}

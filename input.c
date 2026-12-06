// input.c -- serial-command implementation of the slingshot input
#include "input.h"
#include "game.h"
#include "slingshot/loadcell.h"
#include "slingshot/imu.h"

// Aim from the IMU (same as bird_game.c)
#define AIM_GAIN     1.0f    // aim degrees per degree of tilt (2.0 = only need to tilt half as far)
#define AIM_SIGN     1.0f    // set to -1.0f if raising the band makes the aim go DOWN
#define MAX_AIM_DEG 85.0f

#include <stdio.h>
#include <string.h>
#include <ctype.h>

static float s_angle_deg;
static float s_power;
static bool  s_fire;
static bool  s_reset;

void input_init(void) {
    s_angle_deg = 45.0f;
    s_power     = 0.5f;
    s_fire      = false;
    s_reset     = false;
}

static float clampf(float v, float lo, float hi);

void input_poll(slingshot_input_t *out) {
    // IMU connected -> tilt sets the aim. Otherwise the serial `angle` value.
    out->angle_deg = imu_ready() ? clampf(AIM_SIGN * AIM_GAIN * imu_angle_deg(), ANGLE_MIN_DEG, MAX_AIM_DEG)
                                 : s_angle_deg;
    // Load cells wired up and tared -> they set the power. Otherwise the serial `power` value.
    out->power     = loadcell_ready() ? loadcell_power() : s_power;
    out->fire      = s_fire;
    // Let go of the sling fast -> fire, with the power from just before letting go
    // (by now the live power has already dropped back toward 0).
    float release_power;
    if (loadcell_take_release(&release_power)) {
        out->fire  = true;
        out->power = release_power;
    }
    out->reset     = s_reset;
    s_fire  = false;  // one-shot
    s_reset = false;
}

static float clampf(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

void input_handle_line(const char *line, char *reply, size_t reply_len) {
    char cmd[16] = {0};
    float value = 0.0f;
    int n = sscanf(line, "%15s %f", cmd, &value);

    if (n < 1) {  // empty line
        reply[0] = '\0';
        return;
    }
    for (char *c = cmd; *c; c++) *c = (char)tolower((unsigned char)*c);

    if (!strcmp(cmd, "angle") || !strcmp(cmd, "a")) {
        if (n < 2) {
            snprintf(reply, reply_len, "usage: angle <%.0f-%.0f>\r\n", ANGLE_MIN_DEG, ANGLE_MAX_DEG);
            return;
        }
        s_angle_deg = clampf(value, ANGLE_MIN_DEG, ANGLE_MAX_DEG);
        snprintf(reply, reply_len, imu_ready()
                     ? "angle = %.0f deg (ignored: the IMU sets the aim while connected)\r\n"
                     : "angle = %.0f deg\r\n", s_angle_deg);
    }
    else if (!strcmp(cmd, "power") || !strcmp(cmd, "p")) {
        if (n < 2) {
            snprintf(reply, reply_len, "usage: power <0-100>\r\n");
            return;
        }
        s_power = clampf(value, 0.0f, 100.0f) / 100.0f;
        snprintf(reply, reply_len, loadcell_ready()
                     ? "power = %.0f%% (ignored: the load cells set the power while connected)\r\n"
                     : "power = %.0f%%\r\n", s_power * 100.0f);
    }
    else if (!strcmp(cmd, "fire") || !strcmp(cmd, "f")) {
        s_fire = true;
        snprintf(reply, reply_len, "fire!\r\n");
    }
    else if (!strcmp(cmd, "reset") || !strcmp(cmd, "r")) {
        s_reset = true;
        snprintf(reply, reply_len, "level reset\r\n");
    }
    else if (!strcmp(cmd, "help") || !strcmp(cmd, "h") || !strcmp(cmd, "?")) {
        snprintf(reply, reply_len,
                 "commands:\r\n"
                 "  angle <0-90>   (a)  aim angle in degrees\r\n"
                 "  power <0-100>  (p)  pull strength in percent\r\n"
                 "  fire           (f)  launch the bird\r\n"
                 "  reset          (r)  rebuild the level\r\n"
                 "  help           (h)  this list\r\n");
    }
    else {
        snprintf(reply, reply_len, "unknown command '%s' -- type help\r\n", cmd);
    }
}

// input.c -- where aim / power / fire come from:
//   1. the wireless slingshot (wifi.c), while it's connected
//   2. otherwise, serial commands (angle / power)
// The serial `fire` and `reset` commands work no matter which source is active.
#include "input.h"
#include "game.h"
#include "wifi.h"

// Aim from the slingshot's IMU (same as bird_game.c)
#define AIM_GAIN     1.8f    // aim degrees per degree of tilt. The pouch only tilts ~47 deg at the
                             // bottom of a full pull, so 1.8 stretches that to the full 0-85 range.
#define AIM_SIGN     1.0f    // set to -1.0f if raising the band makes the aim go DOWN
#define MAX_AIM_DEG 85.0f

// Freeze the aim when the pouch snaps on release. The load cells only update 10x/s, so the
// release is detected up to ~0.1 s late; in that gap the aim would follow the snap.
// Real aiming is slow; a snap moves the aim more than SNAP_DEG in one frame (1/60 s).
#define SNAP_DEG     3.0f    // aim jump in one frame that counts as a snap, not aiming
#define HOLD_FRAMES  15      // how long to hold the last good aim after a snap (15 = 0.25 s)

#include <math.h>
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

static float tilt_to_aim(float tilt_deg) {
    return clampf(AIM_SIGN * AIM_GAIN * tilt_deg, ANGLE_MIN_DEG, MAX_AIM_DEG);
}

void input_poll(slingshot_input_t *out) {
    remote_input_t r;
    wifi_poll(&r, game_is_aiming());

    out->fire = s_fire;
    if (r.linked) {
        static float last_aim, held_aim, held_power;
        static int hold = 0;
        float aim = r.imu_ok ? tilt_to_aim(r.angle_deg) : s_angle_deg;
        if (fabsf(aim - last_aim) > SNAP_DEG) hold = HOLD_FRAMES;   // pouch snapped: freeze
        last_aim = aim;
        bool frozen = hold > 0;
        if (frozen) hold--;
        else { held_aim = aim; held_power = r.power; }               // normal aiming: follow live
        out->angle_deg = held_aim;
        out->power     = held_power;
        if (r.fire) {
            out->fire = true;
            if (!frozen) {     // dots weren't frozen: use the power + angle from peak pull, not the snap
                out->power = r.fire_power;
                if (r.imu_ok) out->angle_deg = tilt_to_aim(r.fire_angle);
            }                  // dots frozen: launch exactly where they point (held_aim, held_power)
        }
    } else {
        out->power     = s_power;
        out->angle_deg = s_angle_deg;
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
        snprintf(reply, reply_len, "angle = %.0f deg\r\n", s_angle_deg);
    }
    else if (!strcmp(cmd, "power") || !strcmp(cmd, "p")) {
        if (n < 2) {
            snprintf(reply, reply_len, "usage: power <0-100>\r\n");
            return;
        }
        s_power = clampf(value, 0.0f, 100.0f) / 100.0f;
        snprintf(reply, reply_len, "power = %.0f%%\r\n", s_power * 100.0f);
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

// release.c -- release detection, moved out of bird_game.c (hist_push / hist_recent_peak).
#include "release.h"
#include <string.h>

void release_reset(release_t *r) {
    memset(r, 0, sizeof *r);
}

// biggest power seen in the RELEASE_WINDOW_US before `now`
static float recent_peak(const release_t *r, uint32_t now) {
    float peak = 0.0f;
    for (int i = 0; i < REL_HIST_N; i++)
        if ((uint32_t)(now - r->t[i]) <= RELEASE_WINDOW_US && r->p[i] > peak) peak = r->p[i];
    return peak;
}

release_event_t release_feed(release_t *r, uint32_t t_us, float power, float *fire_power) {
    r->head = (r->head + 1) % REL_HIST_N;
    r->t[r->head] = t_us;
    r->p[r->head] = power;

    if (!r->pulling) {
        if (power > AIM_FORCE) r->pulling = true;
        return REL_NONE;
    }
    float peak = recent_peak(r, t_us);
    if (peak > AIM_FORCE * 2 && power < peak * RELEASE_DROP) {
        r->pulling = false;          // FAST drop -> launch with the strength from just before letting go
        *fire_power = peak;
        return REL_FIRE;
    }
    if (power < AIM_FORCE) {
        r->pulling = false;          // eased off slowly: no launch
        return REL_FIZZLE;
    }
    return REL_NONE;
}

// release.c -- release detection
#include "release.h"
#include <string.h>

void release_reset(release_t *r) {
    memset(r, 0, sizeof *r);
}

// index of the sample with the biggest power in the RELEASE_WINDOW_US before "now"
static int recent_peak(const release_t *r, uint32_t now) {
    int best = r->head;
    for (int i = 0; i < REL_HIST_N; i++)
        if ((uint32_t)(now - r->t[i]) <= RELEASE_WINDOW_US && r->p[i] > r->p[best]) best = i;
    return best;
}

release_event_t release_feed(release_t *r, uint32_t t_us, float power, float angle,
                             float *fire_power, float *fire_angle) {
    r->head = (r->head + 1) % REL_HIST_N;
    r->t[r->head] = t_us;
    r->p[r->head] = power;
    r->a[r->head] = angle;

    if (!r->pulling) {
        if (power > AIM_FORCE) r->pulling = true;
        return REL_NONE;
    }
    int i = recent_peak(r, t_us);
    float peak = r->p[i];
    if (peak > AIM_FORCE * 2 && power < peak * RELEASE_DROP) {
        r->pulling = false;          // FAST drop -> launch with the strength AND angle from just before letting go
        *fire_power = peak;
        *fire_angle = r->a[i];
        return REL_FIRE;
    }
    if (power < AIM_FORCE) {
        r->pulling = false;          // eased off slowly: no launch
        return REL_FIZZLE;
    }
    return REL_NONE;
}

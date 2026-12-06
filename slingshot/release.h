// release.h -- "did the player let go of the slingshot?" (same rule as the tested bird_game.c)
//
// Pulled past AIM_FORCE, then the force fell below RELEASE_DROP of its recent peak within
// RELEASE_WINDOW_US -> FIRE, with that peak as the power. Easing off slowly -> FIZZLE (no launch).
//
// Used by both the wired load cells (loadcell.c) and the Wi-Fi slingshot (wifi.c).
// Timestamps are whatever clock took the samples (the slingshot board's own clock over Wi-Fi,
// so radio delays can't fake or hide a fast release).
#ifndef RELEASE_H
#define RELEASE_H

#include <stdbool.h>
#include <stdint.h>

// ---------------- tuning (shared by wired + Wi-Fi) ----------------
#define FULL_FORCE        200000.0f // load cell counts (both cells added) that = 100% power
#define AIM_FORCE         0.06f     // above this fraction of FULL_FORCE you are "pulling"
#define RELEASE_DROP      0.35f     // release = force falls below 35% of its recent peak...
#define RELEASE_WINDOW_US 300000    // ...within this much time (0.3 s). Slower than that = no launch.
// -------------------------------------------------------------------

typedef enum { REL_NONE, REL_FIRE, REL_FIZZLE } release_event_t;

#define REL_HIST_N 16
typedef struct {
    uint32_t t[REL_HIST_N];   // sample times (us)
    float    p[REL_HIST_N];   // power 0..1 at those times
    int      head;
    bool     pulling;         // went above AIM_FORCE and hasn't been let go yet
} release_t;

// Forget everything (e.g. the link dropped mid-pull, or the cells were re-zeroed).
void release_reset(release_t *r);

// Feed one new load cell sample. On REL_FIRE, *fire_power = the peak power just before letting go.
release_event_t release_feed(release_t *r, uint32_t t_us, float power, float *fire_power);

#endif

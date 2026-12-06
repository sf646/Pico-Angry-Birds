// loadcell.h -- slingshot pull force from TWO load cells (HX711 each), wired to this Pico.
// Never blocks: if the hardware isn't connected, it just reports "not detected".
#ifndef LOADCELL_H
#define LOADCELL_H

#include <stdbool.h>
#include <stddef.h>

void loadcell_init(void);

// Call often (every ~1 ms). Picks up new readings when they're ready.
void loadcell_poll(void);

// Handles the serial commands force / watch / tare.
// Returns false if the line isn't a load cell command.
bool loadcell_handle_line(const char *line, char *reply, size_t reply_len);

// true once both cells have answered and the start-up tare is done
bool  loadcell_ready(void);

// Pull strength 0.0 .. 1.0  (|cell1| + |cell2|, divided by FULL_FORCE in release.h)
float loadcell_power(void);

// Release detection (same rule as bird_game.c): pulled past AIM_FORCE, then the
// force fell below RELEASE_DROP of its recent peak within RELEASE_WINDOW_US (release.h).
// Returns true once per release, with the peak power from just before letting go.
// Easing off slowly is not a release.
bool  loadcell_take_release(float *power);

#endif

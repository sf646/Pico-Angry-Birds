// loadcell.h -- slingshot pull force from one load cell + HX711.
// Never blocks: if the hardware isn't connected, it just reports "not detected".
#ifndef LOADCELL_H
#define LOADCELL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void loadcell_init(void);

// Call often (every ~1 ms). Picks up a new reading if one is ready.
void loadcell_poll(void);

// Handles the serial commands force / watch / tare / cal <grams>.
// Returns false if the line isn't a load cell command.
bool loadcell_handle_line(const char *line, char *reply, size_t reply_len);

// Latest reading, for the game to use later.
bool    loadcell_present(void);   // got a reading in the last second
int32_t loadcell_net(void);       // counts above tare
float   loadcell_grams(void);     // 0 until calibrated

#endif

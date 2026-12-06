// Minimal HX711 load-cell amplifier driver (bit-banged, channel A, gain 128).
// Same read routine as the tested slingshot.c / hx711_test.c.
// One hx711_t per amplifier board.
#ifndef HX711_H
#define HX711_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    unsigned int dat;   // HX711 DAT (DOUT) -> Pico input
    unsigned int sck;   // HX711 SCK        <- Pico output
} hx711_t;

void hx711_init(hx711_t *hx, unsigned int dat_pin, unsigned int sck_pin);

// True when a new reading is waiting (DAT pulled low by the HX711, ~10x per second).
bool hx711_ready(const hx711_t *hx);

// Read one 24-bit sample. Only call when hx711_ready() is true. Takes ~50 us.
int32_t hx711_read(const hx711_t *hx);

#endif

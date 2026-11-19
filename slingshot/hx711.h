// Minimal HX711 load-cell amplifier driver (bit-banged, channel A, gain 128).
// One hx711_t per amplifier board; adding a second board = a second hx711_t.
#ifndef HX711_H
#define HX711_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    unsigned int dout_pin;  // HX711 DOUT (DT)  -> Pico input
    unsigned int sck_pin;   // HX711 PD_SCK (SCK) <- Pico output
    int32_t offset;         // raw reading with no load (set by hx711_tare)
    float scale;            // counts per gram (0 = uncalibrated)
} hx711_t;

void hx711_init(hx711_t *h, unsigned int dout_pin, unsigned int sck_pin);

// True when a new conversion is waiting (DOUT pulled low by the HX711).
bool hx711_is_ready(const hx711_t *h);

// Wait up to timeout_ms for a conversion, then read it. Returns false on timeout
// (board missing, unpowered or miswired).
bool hx711_read_raw(const hx711_t *h, int32_t *out, uint32_t timeout_ms);

// Average `samples` readings. Returns false if any read times out.
bool hx711_read_average(const hx711_t *h, int samples, int32_t *out);

// Average `samples` readings and store the result as the zero offset.
bool hx711_tare(hx711_t *h, int samples);

#endif

#include "hx711.h"
#include "pico/stdlib.h"
#include "hardware/sync.h"

void hx711_init(hx711_t *h, unsigned int dout_pin, unsigned int sck_pin) {
    h->dout_pin = dout_pin;
    h->sck_pin = sck_pin;
    h->offset = 0;
    h->scale = 0.0f;

    gpio_init(sck_pin);
    gpio_set_dir(sck_pin, GPIO_OUT);
    gpio_put(sck_pin, 0);  // SCK low = powered on / normal mode

    gpio_init(dout_pin);
    gpio_set_dir(dout_pin, GPIO_IN);
    // Pull-up: if the board is missing, DOUT floats high = "never ready",
    // so reads time out cleanly instead of returning garbage.
    gpio_pull_up(dout_pin);

    // Reset: holding SCK high > 60 us powers the chip down; releasing it
    // powers it back up in a known state (channel A, gain 128).
    gpio_put(sck_pin, 1);
    sleep_us(100);
    gpio_put(sck_pin, 0);
}

bool hx711_is_ready(const hx711_t *h) {
    return gpio_get(h->dout_pin) == 0;
}

bool hx711_read_raw(const hx711_t *h, int32_t *out, uint32_t timeout_ms) {
    absolute_time_t deadline = make_timeout_time_ms(timeout_ms);
    while (!hx711_is_ready(h)) {
        if (time_reached(deadline)) return false;
        tight_loop_contents();
    }

    // Interrupts off while clocking: if SCK stayed high > 60 us (e.g. a USB
    // interrupt landed mid-pulse) the HX711 would power down. ~50 us total.
    uint32_t value = 0;
    uint32_t irq = save_and_disable_interrupts();
    for (int i = 0; i < 24; i++) {  // 24 data bits, MSB first
        gpio_put(h->sck_pin, 1);
        busy_wait_us_32(1);
        value = (value << 1) | gpio_get(h->dout_pin);
        gpio_put(h->sck_pin, 0);
        busy_wait_us_32(1);
    }
    // 25th pulse selects channel A, gain 128 for the next conversion.
    gpio_put(h->sck_pin, 1);
    busy_wait_us_32(1);
    gpio_put(h->sck_pin, 0);
    restore_interrupts(irq);

    // 24-bit two's complement -> 32-bit signed
    if (value & 0x800000) value |= 0xFF000000;
    *out = (int32_t)value;
    return true;
}

bool hx711_read_average(const hx711_t *h, int samples, int32_t *out) {
    int64_t sum = 0;
    for (int i = 0; i < samples; i++) {
        int32_t v;
        if (!hx711_read_raw(h, &v, 1000)) return false;
        sum += v;
    }
    *out = (int32_t)(sum / samples);
    return true;
}

bool hx711_tare(hx711_t *h, int samples) {
    int32_t avg;
    if (!hx711_read_average(h, samples, &avg)) return false;
    h->offset = avg;
    return true;
}

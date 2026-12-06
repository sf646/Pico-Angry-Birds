// hx711.c -- copied from the tested slingshot.c (hx711_init / hx711_ready / hx711_read).
#include "hx711.h"
#include "pico/stdlib.h"
#include "hardware/sync.h"

void hx711_init(hx711_t *hx, unsigned int dat_pin, unsigned int sck_pin) {
    hx->dat = dat_pin;
    hx->sck = sck_pin;
    gpio_init(hx->dat);
    gpio_set_dir(hx->dat, GPIO_IN);
    gpio_pull_up(hx->dat);         // an unplugged HX711 then reads "not ready" instead of random junk
    gpio_init(hx->sck);
    gpio_set_dir(hx->sck, GPIO_OUT);
    gpio_put(hx->sck, 0);          // SCK high > 60 us powers the HX711 down
}

bool hx711_ready(const hx711_t *hx) { return gpio_get(hx->dat) == 0; }

int32_t hx711_read(const hx711_t *hx) {
    // no interrupts while clocking: a long interrupt with SCK high would power the HX711 down
    uint32_t irq = save_and_disable_interrupts();
    uint32_t value = 0;
    for (int i = 0; i < 25; i++) {         // 24 data bits + 25th pulse (= channel A, gain 128 next)
        gpio_put(hx->sck, 1);
        busy_wait_us_32(1);
        if (i < 24) value = (value << 1) | gpio_get(hx->dat);
        gpio_put(hx->sck, 0);
        busy_wait_us_32(1);
    }
    restore_interrupts(irq);
    if (value & 0x800000) value |= 0xFF000000;   // sign-extend 24-bit two's complement
    return (int32_t)value;
}

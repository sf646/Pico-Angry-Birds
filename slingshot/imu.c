// imu.c -- MPU6050 complementary filter, copied from the tested slingshot.c.
//
// Wiring:
//   MPU6050:  SDA -> GP26 (pin 31)  SCL -> GP27 (pin 32)   VCC -> 3V3(OUT) (pin 36)   GND -> GND
//
// At power-up: hold the slingshot how you want a flat (0 degree) shot for ~1 s.
//
// One difference from slingshot.c: there, a whole core ran the filter at 1 kHz. Here core 0
// also runs the game and draws, and each IMU read is ~0.4 ms of I2C, so it runs at ~200 Hz.
// The filter uses the real time between updates, so it behaves the same as at 1 kHz.
#include "imu.h"
#include "mpu6050.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "hardware/i2c.h"

// ---------------- settings ----------------
#define GYRO_SIGN      -1.0f   // sign of gyro X vs. the accel angle; flip if the angle lags/fights when you move it
#define ZERO_AFTER_US  500000  // let the filter settle this long after start-up, then call that 0 degrees
// Filter time constants. slingshot.c ran at 1 kHz with these per-update factors:
//   accel low-pass 0.0625 per 1 ms   -> ~15 ms time constant
//   complementary  0.99   per 1 ms   -> ~100 ms time constant
#define ACCEL_TAU_S    0.0155f
#define COMP_TAU_S     0.0995f
#define MAX_DT_S       0.05f   // if the game hogged core 0 longer than this, don't integrate one huge step
// ------------------------------------------

static bool  imu_ok = false;
static fix15 acceleration[3], gyro[3];
// The band swings the IMU around its X axis, so only Y and Z matter:
//   accel angle = atan2(z, y)  (where gravity points in the Y-Z plane, degrees)
//   gyro        = rotation rate around X
static float filt_ay = 0, filt_az = 0;   // low-passed Y and Z acceleration (g)
static float accel_deg = 0;              // angle from the accelerometer alone (noisy, no drift)
static float comp_deg = 0;               // complementary filter output (smooth, no drift)
static float zero_deg = 0;               // comp_deg that counts as 0 degrees
static bool  zeroed = false;
static uint32_t start_us, last_us;
static bool  started = false;

static int imu_who_am_i(void) {
    uint8_t reg = 0x75, val = 0;
    if (i2c_write_timeout_us(I2C_CHAN, ADDRESS, &reg, 1, true, 2000) != 1) return -1;
    if (i2c_read_timeout_us(I2C_CHAN, ADDRESS, &val, 1, false, 2000) != 1) return -1;
    return val;
}

// If the Pico was reset in the middle of an I2C read, the MPU6050 can be left holding SDA low forever.
// Clocking SCL by hand ~9 times and sending a STOP lets it finish and let go of the bus.
static void i2c_bus_unstick(void) {
    gpio_init(SDA_PIN); gpio_set_dir(SDA_PIN, GPIO_IN); gpio_pull_up(SDA_PIN);
    gpio_init(SCL_PIN); gpio_set_dir(SCL_PIN, GPIO_OUT); gpio_put(SCL_PIN, 1);
    sleep_us(10);
    for (int i = 0; i < 9 && !gpio_get(SDA_PIN); i++) {
        gpio_put(SCL_PIN, 0); sleep_us(5);
        gpio_put(SCL_PIN, 1); sleep_us(5);
    }
    gpio_put(SCL_PIN, 0); sleep_us(5);
    gpio_set_dir(SDA_PIN, GPIO_OUT); gpio_put(SDA_PIN, 0); sleep_us(5);
    gpio_put(SCL_PIN, 1); sleep_us(5);
    gpio_put(SDA_PIN, 1); sleep_us(5);
    gpio_set_dir(SDA_PIN, GPIO_IN);
}

void imu_init(void) {
    int id = -1;
    for (int attempt = 0; attempt < 5 && id < 0; attempt++) {
        i2c_bus_unstick();
        i2c_init(I2C_CHAN, I2C_BAUD_RATE);
        gpio_set_function(SDA_PIN, GPIO_FUNC_I2C);
        gpio_set_function(SCL_PIN, GPIO_FUNC_I2C);
        gpio_pull_up(SDA_PIN);
        gpio_pull_up(SCL_PIN);
        id = imu_who_am_i();
        if (id < 0) sleep_ms(50);
    }
    if (id < 0) {
        printf("IMU: NO RESPONSE - check SDA->GP26 (pin 31), SCL->GP27 (pin 32), 3V3, GND\r\n");
        return;
    }
    printf("IMU: ok (WHO_AM_I = 0x%02X)\r\n", id);
    mpu6050_reset();
    mpu6050_read_raw(acceleration, gyro);
    filt_ay = fix2float15(acceleration[1]);
    filt_az = fix2float15(acceleration[2]);
    accel_deg = comp_deg = atan2f(filt_az, filt_ay) * 180.0f / (float)M_PI;
    imu_ok = true;
}

void imu_poll(void) {
    if (!imu_ok) return;
    uint32_t now = time_us_32();
    if (!started) {              // the settle-then-zero timer starts at the first update
        started = true;
        start_us = last_us = now;
    }
    float dt = (now - last_us) * 1e-6f;
    last_us = now;
    if (dt > MAX_DT_S) dt = MAX_DT_S;

    mpu6050_read_raw(acceleration, gyro);
    float a = dt / (ACCEL_TAU_S + dt);
    filt_ay += (fix2float15(acceleration[1]) - filt_ay) * a;
    filt_az += (fix2float15(acceleration[2]) - filt_az) * a;
    accel_deg = atan2f(filt_az, filt_ay) * 180.0f / (float)M_PI;

    float gyro_delta = GYRO_SIGN * fix2float15(gyro[0]) * dt;   // gyro X (deg/s) * dt

    // keep accel_deg within +-180 of comp_deg so the filter never jumps across the +-180 seam
    while (accel_deg - comp_deg > 180.0f) accel_deg -= 360.0f;
    while (accel_deg - comp_deg < -180.0f) accel_deg += 360.0f;

    float k = COMP_TAU_S / (COMP_TAU_S + dt);
    comp_deg = k * (comp_deg + gyro_delta) + (1.0f - k) * accel_deg;

    if (!zeroed && now - start_us >= ZERO_AFTER_US) {
        zero_deg = comp_deg;     // how it's held right now = 0 degrees
        zeroed = true;
        printf("IMU: angle zero = %.1f deg\r\n", zero_deg);
    }
}

bool imu_ready(void) { return imu_ok && zeroed; }

float imu_angle_deg(void) { return comp_deg - zero_deg; }

bool imu_found(void) { return imu_ok; }

float imu_accel_deg(void) { return accel_deg - zero_deg; }

bool imu_handle_line(const char *line, char *reply, size_t reply_len) {
    char cmd[16] = {0};
    if (sscanf(line, "%15s", cmd) < 1) return false;
    for (char *c = cmd; *c; c++) *c = (char)tolower((unsigned char)*c);

    if (!strcmp(cmd, "imu")) {
        if (!imu_ok)
            snprintf(reply, reply_len, "IMU: NOT DETECTED (SDA=GP%d SCL=GP%d)\r\n", SDA_PIN, SCL_PIN);
        else
            snprintf(reply, reply_len, "IMU: angle %.1f deg  (accel only %.1f)%s\r\n",
                     imu_angle_deg(), accel_deg - zero_deg, zeroed ? "" : "  zeroing...");
    } else if (!strcmp(cmd, "zero")) {
        if (!imu_ok) {
            snprintf(reply, reply_len, "IMU: NOT DETECTED\r\n");
        } else {
            zero_deg = comp_deg;
            zeroed = true;
            snprintf(reply, reply_len, "IMU: this tilt is now 0 deg\r\n");
        }
    } else {
        return false;
    }
    return true;
}

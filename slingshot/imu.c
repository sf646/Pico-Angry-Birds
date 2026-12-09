// imu.c -- MPU6050 complementary filter
//
// Wiring:
//   MPU6050:  SDA -> GP26 (pin 31)  SCL -> GP27 (pin 32)   VCC -> 3V3(OUT) (pin 36)   GND -> GND
//
// 0 degrees = pouch held level (gravity straight along -Y). No calibration needed at power-up.
#include "imu.h"
#include "mpu6050.h"

#include <math.h>
#include <stdio.h>
#include "pico/stdlib.h"
#include "hardware/i2c.h"

// ---------------- settings ----------------
#define GYRO_SIGN      -1.0f   // sign of gyro X vs. the accel angle; flip if the angle lags/fights when you move it
// Filter time constants:
//   ACCEL_TAU_S: low-pass on the accelerometer (smooths out jitter)
//   COMP_TAU_S:  how long the filter trusts the gyro before the accelerometer pulls it back.
//                The accelerometer can't tell gravity from your hand moving the slingshot, so
//                moving it along a curve makes the accel angle wrong for a moment. Bigger = trust
//                the gyro longer, so that motion barely shows up. Too big = slow to fix gyro drift.
//                (was 0.1 s; try 0.3 to 1.0 s)
#define ACCEL_TAU_S    0.0155f
#define COMP_TAU_S     0.5f
// ------------------------------------------

static bool  imu_ok = false;
static fix15 acceleration[3], gyro[3];
// The IMU rides in the pouch. Measured: at rest gravity is on Y (gY = -1); pulling the pouch
// down along its curve tips it around the X axis, so gravity moves from Y into Z
// (bottom of the pull: gY = -0.77, gZ = -0.82, about 47 degrees of tilt). X stays ~0.
//   accel angle = atan2(-z, -y)  (0 when level, ~47 at the bottom of the pull)
//   gyro        = rotation rate around X
static float filt_ay = 0, filt_az = 0;   // low-passed Y and Z acceleration (g)
static float accel_deg = 0;              // angle from the accelerometer alone (noisy, no drift)
static float comp_deg = 0;               // complementary filter output (smooth, no drift)
static uint32_t last_us;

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
    accel_deg = comp_deg = atan2f(-filt_az, -filt_ay) * 180.0f / (float)M_PI;
    last_us = time_us_32();
    imu_ok = true;
}

void imu_poll(void) {
    if (!imu_ok) return;
    uint32_t now = time_us_32();
    float dt = (now - last_us) * 1e-6f;
    last_us = now;

    mpu6050_read_raw(acceleration, gyro);
    float a = dt / (ACCEL_TAU_S + dt);
    filt_ay += (fix2float15(acceleration[1]) - filt_ay) * a;
    filt_az += (fix2float15(acceleration[2]) - filt_az) * a;
    accel_deg = atan2f(-filt_az, -filt_ay) * 180.0f / (float)M_PI;

    float gyro_delta = GYRO_SIGN * fix2float15(gyro[0]) * dt;   // gyro X (deg/s) * dt

    // keep accel_deg within +-180 of comp_deg so the filter never jumps across the +-180 seam
    while (accel_deg - comp_deg > 180.0f) accel_deg -= 360.0f;
    while (accel_deg - comp_deg < -180.0f) accel_deg += 360.0f;

    float k = COMP_TAU_S / (COMP_TAU_S + dt);
    comp_deg = k * (comp_deg + gyro_delta) + (1.0f - k) * accel_deg;

    // keep the output in -180..180 (a fast spin, like the pouch snapping on release, can push it a full turn off)
    if (comp_deg > 180.0f)  comp_deg -= 360.0f;
    if (comp_deg < -180.0f) comp_deg += 360.0f;
}

float imu_angle_deg(void) { return comp_deg; }

bool imu_found(void) { return imu_ok; }

// DEBUG: raw acceleration on one axis (0 = X, 1 = Y, 2 = Z), in g
float imu_raw_g(int axis) { return fix2float15(acceleration[axis]); }

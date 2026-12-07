// imu.h -- slingshot aim angle from an MPU6050 (I2C1: SDA GP26, SCL GP27), wired to this Pico.
// Never blocks the game: if the IMU isn't connected, imu_ready() just stays false.
#ifndef IMU_H
#define IMU_H

#include <stdbool.h>
#include <stddef.h>

// Looks for the MPU6050 (a few ms). Call once at start-up.
void imu_init(void);

// Call every few ms. Reads the IMU and updates the angle filter.
void imu_poll(void);

// true once the IMU answered and the start-up zero is done (~0.5 s after power-up)
bool  imu_ready(void);

// Tilt in degrees, relative to how the slingshot was held at power-up (or at the last `zero`).
float imu_angle_deg(void);

// true if the MPU6050 answered at start-up (even before the zero is done)
bool  imu_found(void);

// Accelerometer-only angle, same zero (debug only)
float imu_accel_deg(void);

// Serial commands: imu (one reading), zero (current tilt = 0 degrees).
// Returns false if the line isn't an IMU command.
bool imu_handle_line(const char *line, char *reply, size_t reply_len);

#endif

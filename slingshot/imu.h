// imu.h -- slingshot aim angle from an MPU6050 (I2C1: SDA GP26, SCL GP27), on the slingshot board.
// Never blocks the game: if the IMU isn't connected, imu_found() is false.
#ifndef IMU_H
#define IMU_H

#include <stdbool.h>
#include <stddef.h>

// Looks for the MPU6050 (a few ms). Call once at start-up.
void imu_init(void);

// Call every few ms. Reads the IMU and updates the angle filter.
void imu_poll(void);

// Pouch tilt in degrees: 0 = level, bigger = pulled further down.
float imu_angle_deg(void);

// true if the MPU6050 answered at start-up
bool  imu_found(void);

// DEBUG: raw acceleration on one axis (0 = X, 1 = Y, 2 = Z), in g
float imu_raw_g(int axis);


#endif

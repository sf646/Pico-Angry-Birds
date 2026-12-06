// link.h - everything BOTH boards must agree on: Wi-Fi settings, role jumper, and the packet layout.
// Both boards run the same program, so this file can never get out of sync between them.
// (From the tested wireless prototype; VIBE_PIG added.)
#ifndef LINK_H
#define LINK_H

#include <stddef.h>
#include <stdint.h>

// GP28 (physical pin 34) jumpered to GND (pin 33) = slingshot board. Nothing on GP28 = VGA board.
#define ROLE_PIN      28

#define WIFI_SSID     "bird-sling-net"    // change if a classmate is using the same name
#define WIFI_PASS     "flappy4760"        // at least 8 characters
#define WIFI_CHANNEL  11                  // 1, 6 or 11 are best. The Pico's default is 3, which every other
                                          // Pico W hotspot in the lab is probably also using -> interference.
                                          // If it's still flaky, try 1 or 6.
#define VGA_IP        "192.168.4.1"       // VGA board = access point. Slingshot = 192.168.4.2 (CMakeLists.txt)
#define UDP_PORT      4760

// One packet = the slingshot's latest sensor readings. Sent 100x per second.
typedef struct {
    uint32_t magic;        // PACKET_MAGIC, so we ignore anything that isn't ours
    uint32_t seq;          // packet counter (goes back to 0 if the slingshot board restarts)
    uint32_t sample_seq;   // load cell sample counter: bumps every time a new HX711 reading arrives (~10x/s)
    uint32_t sample_us;    // slingshot's clock (us) when that load cell reading was taken
    int32_t  cell1;        // load cell 1, counts, tared at slingshot power-up
    int32_t  cell2;        // load cell 2, counts, tared at slingshot power-up
    float    angle_deg;    // IMU complementary-filter angle, relative to how it was held at power-up
    float    accel_deg;    // accel-only angle (debug only)
    uint8_t  imu_ok;       // 1 if the MPU6050 answered at power-up
    uint8_t  cell1_ok;     // 1 if HX711 #1 answered at power-up
    uint8_t  cell2_ok;     // 1 if HX711 #2 answered at power-up
    uint8_t  unused;
} packet_t;

#define PACKET_MAGIC 0xB1DB1D01u

// ---------------- the other direction: VGA board -> slingshot board (vibration motor) ----------------
#define SLINGSHOT_IP  "192.168.4.2"
#define VIBE_PORT     4761

// Buzz patterns for game events (the actual buzz timings are in sling_board.c)
enum {
    VIBE_NONE = 0,
    VIBE_LAUNCH,    // bird fired
    VIBE_FIZZLE,    // let go too slowly, no launch
    VIBE_LAND,      // bird's first hit on something
    VIBE_BEST,      // level cleared
    VIBE_RELOAD,    // new bird is in the pouch
    VIBE_PIG,       // a pig popped
    VIBE_COUNT
};

// Sent every frame (60x per second). The latest event is repeated in every packet, so one lost
// packet can't lose a buzz: the slingshot plays it once, when event_seq changes.
typedef struct {
    uint32_t magic;      // VIBE_MAGIC
    uint8_t  tension;    // 0-100 % continuous rumble (while pulling back)
    uint8_t  event;      // VIBE_* of the most recent event
    uint8_t  event_seq;  // bumps by 1 for every new event
    uint8_t  unused;
} vibe_packet_t;

#define VIBE_MAGIC 0xB1DB1D02u

// sling_board.c: everything the slingshot board does. Never returns.
// Core 1 runs on the stack it's given (main.c owns the array).
void run_slingshot(uint32_t *core1_stack, size_t core1_stack_bytes);

#endif

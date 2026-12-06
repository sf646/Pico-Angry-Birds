// wifi.h -- the VGA board's side of the wireless slingshot (protocol in slingshot/link.h).
//
// The VGA board makes the Wi-Fi network, receives the slingshot's sensor packets (100x/s),
// turns them into power / aim / fire, and sends vibration events back (60x/s).
// Logic from the tested bird_game.c.
#ifndef WIFI_H
#define WIFI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "slingshot/link.h"   // VIBE_* event names

// Start the access point. Call once, AFTER initVGA() (VGA claims fixed PIO state machines,
// the Wi-Fi chip takes whatever's left). If it fails the game still runs, just without Wi-Fi.
void wifi_init(void);

typedef struct {
    bool  linked;        // packets arriving from the slingshot right now
    bool  imu_ok;        // the slingshot's IMU is working (else: use another aim source)
    float power;         // 0..1, live pull strength
    float angle_deg;     // raw IMU tilt from the slingshot (input.c applies gain / sign / limits)
    bool  fire;          // the player just let go fast
    float fire_power;    // power from just before letting go
} remote_input_t;

// Once per game frame (core 0). game_aiming = a bird is waiting in the pouch.
void wifi_poll(remote_input_t *out, bool game_aiming);

// Once per game frame, after the game rules ran: sends the vibration packet.
void wifi_end_frame(void);

// Ask the slingshot to buzz (VIBE_LAUNCH, VIBE_PIG, ...). If several happen in one frame,
// the strongest one wins. Does nothing while the slingshot isn't connected.
void haptic_event(uint8_t ev);

// Re-zero the remote load cells right now (serial `tare`).
void wifi_rezero(void);

// Link status, warnings, "SLINGSHOT DISCONNECTED" -- drawn on top of the finished frame.
void wifi_draw_overlay(char *framebuffer);

// Serial command: link (status). Returns false if the line isn't a Wi-Fi command.
bool wifi_handle_line(const char *line, char *reply, size_t reply_len);

#endif

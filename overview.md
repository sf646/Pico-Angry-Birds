# Pico Slingshot Game

## Setup

Both Pico 2 W boards use the same UF2. GP28 grounded selects the handheld board. GP28 open selects the VGA board.

**Handheld:** Core 1 reads the sensors. Core 0 sends readings over Wi-Fi and handles vibration.

**VGA:** Core 0 reads input, updates the game, and draws. Core 1 runs the physics. The renderer draws from a snapshot while physics updates the live world.


Which core draws? Core 0. Which core calculates movement? Core 1. What physically outputs the pixels? DMA feeds the pixel bytes to PIO, and PIO drives the VGA pins. Wi-Fi enters this process as controller input. The pictures are generated locally on the VGA board.

## Each core's role

**Handheld core0:** Handles Wi-Fi, vibration, and diagnostic prints after startup. It copies the latest sensor readings and sends them to the VGA board at 100 packets/s.

**Handheld core1:** Reads the sensors. It polls the IMU at about 1 kHz, computes the filtered tilt angle, and reads each load-cell converter whenever a fresh reading is ready.

**VGA core0:** Runs the serial and game protothreads, handles input and game rules, and draws the scene. It also services Wi-Fi and audio callbacks.

**VGA core1:** Runs the rigid-body physics. It waits on a semaphore until core 0 requests one simulation step.


## Game and physics

**main.c** — Boot, role selection, and the VGA frame loop. Look for `protothread_game()` and `core1_main()` for the handoff between cores.

**game.c / game.h** — Aiming, launch, flight, and reload. Handles score, stars, and the effects triggered by physics events. `view = world` takes the snapshot used for drawing.

**physics.c / physics.h** — `physics_launch()` sets the initial velocity. `find_contacts()` checks for collisions. `solve_contacts()` handles bounce, friction, and spin. `world_step()` moves bodies and applies damage.

**levels.c / levels.h** — `LEVEL_1` defines the fort, block materials, and six pigs.

**pt_cornell_rp2040_v1_4.h** — Runs the VGA game and serial tasks cooperatively on core 0.

## Handheld, input, and Wi-Fi

**slingshot/sling_board.c** — Handheld wiring, load-cell calibration, sensor reads, UDP sending, and PWM vibration patterns.

**slingshot/hx711.c / hx711.h** — Reads the signed 24-bit load-cell values.

**slingshot/mpu6050.c / mpu6050.h** — Configures the IMU and reads acceleration and angular rate over I²C.

**slingshot/imu.c / imu.h** — Blends gyro and accelerometer readings to estimate tilt. Sets zero from the startup orientation.

**slingshot/release.c / release.h** — Detects a quick drop in pull. A shot uses the recent peak power. A slow release fizzles.

**slingshot/link.h** — Shared role pin, IP addresses, UDP ports, and packet formats.

**wifi.c / wifi.h** — VGA access point. Receives tilt and load-cell data, checks for release, and sends vibration events back.

**input.c / input.h** — `input_poll()` combines wireless or serial input into angle, power, fire, and reset.

**lwipopts.h** — Network stack settings and buffer sizes.

## Graphics

**render.c / render.h** — Draws the bird, blocks, pigs, aim dots, trail, and score. `draw_aim_arc()` previews the shot under gravity.

**background.c** — Builds the scenery once and copies it into each new frame.

**gfx.c / gfx.h** — Pixel packing, clipping, drawing shapes, text, and dithering.

**fx.c / fx.h** — Debris, dust, feathers, and floating points.

**VGA/vga16_graphics_v3.c / .h** — Sets up PIO and DMA. DMA feeds pixel data to PIO and swaps the draw and display buffers.

**VGA/hsync.pio, vsync.pio, rgb.pio** — Horizontal timing, vertical timing, and pixel output.

**VGA/font files** — Character bitmaps for drawing text.

## Audio and build

**audio.c / audio.h** — Synthesizes music and sound effects. DMA streams samples to the MCP4822 over SPI while an interrupt refills the other buffer.

**songs.c / songs.h** — Notes and durations for melody, harmony, bass, and drums.

**CMakeLists.txt / pico_sdk_import.cmake** — Find the Pico SDK, assemble the PIO programs, and build one UF2 for both boards.

**.vscode/ and .gitignore** — Editor and debug settings, plus files Git ignores.

## Numbers to remember

**Release:** Starts tracking above 6% pull. Fires when pull drops below 35% of a recent peak, if that peak was above 12% and within the last 300 ms.

**Timing:** Handheld sends 100 packets/s. Each HX711 produces roughly 10 readings/s. The game runs at about 60 frames/s.

**Physics:** Screen y increases downward. Gravity is 400 px/s². Max launch speed is 500 px/s. Each physics frame has 8 substeps with 4 contact passes each.

**VGA:** 640×480, 16 colors, 2 pixels per byte. Two framebuffers plus a cached background.

**Audio:** 25 kHz sample rate, 256 samples per buffer, 12-bit DAC.

**Serial fallback:** `angle 45`, `power 80`, `fire`, `reset`.

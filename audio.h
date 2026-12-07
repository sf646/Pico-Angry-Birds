// audio.h -- synthesized music through the MCP4822 DAC (SPI0, channel A).
//
// Samples are computed in a DMA interrupt and streamed to the DAC by DMA,
// so the game loop never has to feed the speaker.
#ifndef AUDIO_H
#define AUDIO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// ---- song format ----
// note: MIDI note number (60 = middle C), 0 = rest. On the drum track,
//       1 = hi-hat, 2 = snare.
// len:  length in 16th notes
typedef struct { uint8_t note; uint8_t len; } step_t;
typedef struct { const step_t *steps; uint16_t count; } track_t;

#define MUSIC_TRACKS 4  // 0 melody, 1 harmony, 2 bass, 3 drums
typedef struct {
    track_t tracks[MUSIC_TRACKS];  // each track loops on its own
    uint16_t bpm;
} song_t;

void audio_init(void);

void music_play(const song_t *song);  // starts from the top, loops forever

// ---- sound effects ----
typedef enum {
    SFX_THWANG,       // slingshot band snaps
    SFX_SCREECH,      // bird squawks as it's launched
    SFX_POOF,         // bird disappears after a shot
    SFX_HIT,          // hard impact
    SFX_BREAK_WOOD,
    SFX_BREAK_ICE,
    SFX_BREAK_STONE,
    SFX_PIG_EXPLODE,
    SFX_COUNT
} sfx_id_t;

// Start a sound effect (volume 0-100). Call from core 0 only. Up to 3 play at
// once; if all are busy, the quietest is replaced (or the new one is dropped
// if it's quieter than everything playing).
void sfx_play(sfx_id_t id, int volume);

#endif

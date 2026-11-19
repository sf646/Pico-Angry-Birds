// songs.c -- note data for the game's music (original compositions).
//
// Each step is {note, length}. Lengths are in 16th notes:
//   N16 = 16th, N8 = 8th, N4 = quarter, N2 = half.  One bar = 16.
// Tracks loop independently, so the melody, harmony and bass must all have
// the same total length (here 16 bars = 256), and the drum loop must divide it.
#include "songs.h"

#define COUNT(a) ((uint16_t)(sizeof(a) / sizeof((a)[0])))

enum { N16 = 1, N8 = 2, N4 = 4, N2 = 8 };

// MIDI note numbers (C4 = middle C). R = rest.
enum {
    R = 0,
    E2 = 40, F2 = 41, G2 = 43, A2 = 45, C3 = 48,
    C4 = 60, D4 = 62, E4 = 64, F4 = 65, G4 = 67, A4 = 69, B4 = 71,
    C5 = 72, D5 = 74, E5 = 76, F5 = 77, G5 = 79, A5 = 81, B5 = 83,
    C6 = 84, D6 = 86, E6 = 88,
};
enum { HAT = 1, SNARE = 2 };

// ==================================================
// "Happy" -- bouncy C major loop, 150 BPM, 16 bars
//   chords:  C  G  Am F | C  G  Am F-G | F  G  Em Am-G | F  G  C  C
// ==================================================
static const step_t happy_melody[] = {
    // --- A: C G Am F ---
    {E5,N8},{G5,N8},{C6,N4},{G5,N8},{E5,N8},{G5,N4},
    {D5,N8},{G5,N8},{B5,N4},{A5,N8},{G5,N8},{D5,N4},
    {C5,N8},{E5,N8},{A5,N4},{G5,N8},{E5,N8},{C5,N8},{E5,N8},
    {F5,N8},{A5,N8},{G5,N8},{F5,N8},{E5,N4},{R,N4},
    // --- A': C G Am F-G ---
    {E5,N8},{G5,N8},{C6,N4},{G5,N8},{E5,N8},{G5,N4},
    {D5,N8},{G5,N8},{B5,N8},{D6,N8},{C6,N8},{B5,N8},{G5,N4},
    {A5,N8},{G5,N8},{E5,N8},{C5,N8},{D5,N8},{E5,N8},{A5,N4},
    {F5,N8},{A5,N8},{G5,N8},{F5,N8},{D5,N4},{G5,N4},
    // --- B: F G Em Am-G (bouncy repeated notes) ---
    {A5,N16},{A5,N16},{R,N8},{A5,N8},{C6,N8},{A5,N8},{F5,N8},{A5,N4},
    {B5,N16},{B5,N16},{R,N8},{B5,N8},{D6,N8},{B5,N8},{G5,N8},{B5,N4},
    {G5,N8},{E5,N8},{G5,N8},{B5,N8},{A5,N8},{G5,N8},{E5,N4},
    {A5,N8},{C6,N8},{B5,N8},{A5,N8},{G5,N4},{D5,N4},
    // --- ending: F G C C ---
    {F5,N8},{A5,N8},{C6,N8},{A5,N8},{G5,N8},{F5,N8},{A5,N4},
    {G5,N8},{B5,N8},{D6,N8},{B5,N8},{A5,N8},{G5,N8},{B5,N4},
    {C6,N4},{G5,N8},{E5,N8},{G5,N8},{C6,N8},{E6,N4},
    {D6,N8},{C6,N8},{G5,N8},{E5,N8},{C5,N4},{R,N4},
};

// Off-beat chord "plucks", two chord notes per bar
#define STAB(a, b)      {R,N8},{a,N8},{R,N8},{b,N8},{R,N8},{a,N8},{R,N8},{b,N8}
#define STAB_HALF(a, b) {R,N8},{a,N8},{R,N8},{b,N8}
#define CH_C  E4, G4
#define CH_G  D4, G4
#define CH_AM E4, A4
#define CH_F  F4, A4
#define CH_EM E4, G4
#define STAB_(x)      STAB(x)       // expand CH_x into two arguments
#define STAB_HALF_(x) STAB_HALF(x)

static const step_t happy_harmony[] = {
    STAB_(CH_C), STAB_(CH_G), STAB_(CH_AM), STAB_(CH_F),
    STAB_(CH_C), STAB_(CH_G), STAB_(CH_AM), STAB_HALF_(CH_F), STAB_HALF_(CH_G),
    STAB_(CH_F), STAB_(CH_G), STAB_(CH_EM), STAB_HALF_(CH_AM), STAB_HALF_(CH_G),
    STAB_(CH_F), STAB_(CH_G), STAB_(CH_C), STAB_(CH_C),
};

// "Oom-pah" bass: root, octave up, root, octave up...
#define BASS(r)      {r,N8},{r+12,N8},{r,N8},{r+12,N8},{r,N8},{r+12,N8},{r,N8},{r+12,N8}
#define BASS_HALF(r) {r,N8},{r+12,N8},{r,N8},{r+12,N8}

static const step_t happy_bass[] = {
    BASS(C3), BASS(G2), BASS(A2), BASS(F2),
    BASS(C3), BASS(G2), BASS(A2), BASS_HALF(F2), BASS_HALF(G2),
    BASS(F2), BASS(G2), BASS(E2), BASS_HALF(A2), BASS_HALF(G2),
    BASS(F2), BASS(G2), BASS(C3), BASS(C3),
};

// One bar: hats on the off-beats, snare on beats 2 and 4
static const step_t happy_drums[] = {
    {R,N8},{HAT,N8},{SNARE,N8},{HAT,N8},{R,N8},{HAT,N8},{SNARE,N8},{HAT,N8},
};

const song_t song_happy = {
    .tracks = {
        { happy_melody,  COUNT(happy_melody)  },
        { happy_harmony, COUNT(happy_harmony) },
        { happy_bass,    COUNT(happy_bass)    },
        { happy_drums,   COUNT(happy_drums)   },
    },
    .bpm = 150,
};

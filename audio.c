// audio.c -- music synthesizer streamed to the MCP4822 DAC.
//
// HARDWARE (same wiring as lab 2)
//  - GPIO 4 (MISO), 5 (CS), 6 (SCK), 7 (MOSI) ---> MCP4822, SPI0
//  - DAC channel A ---> speaker / amplifier
//
// How it works:
//   Two sample buffers take turns. DMA channel 0 streams buffer 0 to the DAC
//   (one sample per DMA-timer tick, 25 kHz) while buffer 1 waits; when it
//   finishes it chains to channel 1 and raises an interrupt, and the
//   interrupt refills buffer 0. Then the same in reverse. The interrupt runs
//   every ~10 ms and takes a small fraction of that.
//
//   Each sample = sum of 4 music voices (melody, harmony, bass, drums) plus
//   up to 3 sound-effect voices. Each voice has a phase accumulator (pitch),
//   a waveform and a volume envelope. Loud effects turn the music down
//   ("ducking") while they play.
#include "audio.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pico/stdlib.h"
#include "hardware/clocks.h"
#include "hardware/dma.h"
#include "hardware/irq.h"
#include "hardware/spi.h"

// ---------------- settings ----------------
#define PIN_MISO 4
#define PIN_CS   5
#define PIN_SCK  6
#define PIN_MOSI 7
#define SPI_PORT spi0
#define DAC_CHAN_A 0x3000       // MCP4822: channel A, 1x gain, output on

#define SAMPLE_RATE 25000       // Hz (150 MHz / 6000 exactly)
#define BUF_LEN 256             // samples per buffer (~10 ms)
#define NOTE_GAP 400            // samples (16 ms) of release at the end of each
                                // note, so repeated notes sound separate
#define DEFAULT_VOLUME 60       // percent
// ------------------------------------------

typedef enum { WAVE_PULSE25, WAVE_SQUARE, WAVE_TRIANGLE, WAVE_NOISE } wave_t;

typedef struct {
    wave_t wave;
    int32_t amp;      // peak contribution, in DAC counts (sum of all < 2047)
    int32_t sustain;  // envelope level held after the decay (Q15, 32767 = full)
    int32_t decay;    // envelope drop per sample while the note is held
    int32_t release;  // envelope drop per sample after the note ends
} voice_cfg_t;

static const voice_cfg_t voice_cfg[MUSIC_TRACKS] = {
    { WAVE_PULSE25,  650, 20000,  5, 30 },  // melody: bright chiptune lead
    { WAVE_SQUARE,   260,     0,  9, 40 },  // harmony: soft plucked chords
    { WAVE_TRIANGLE, 700, 24000,  3, 40 },  // bass: round and bouncy
    { WAVE_NOISE,    300,     0, 40, 60 },  // drums (decay set per hit)
};

typedef struct {
    uint16_t idx;     // next step in the track
    uint32_t left;    // samples until the next step starts
    uint32_t gate;    // samples until this note is released
    bool on;          // note held (false = releasing)
    uint32_t phase;
    uint32_t inc;     // phase step per sample = pitch
    int32_t env;      // Q15 volume envelope
    int32_t decay;
} track_state_t;

static uint16_t buf[2][BUF_LEN];
static int dma_chan[2];

static uint32_t note_inc[128];   // phase step for each MIDI note
static uint32_t samples_per_16th;
static track_state_t ts[MUSIC_TRACKS];
static uint16_t lfsr = 0xACE1;   // noise generator

// ==================================================
// === sound effect designs
// ==================================================
// Every effect = a tone + noise, with a quick fade-in (attack) and an
// exponential fade-out over its length.
//   f0 -> f1 -> f2   tone pitch at the start, middle and end (Hz); 0 = no tone
//   vib              warble: rate in Hz, depth in % of the pitch
//   hop_ms           if > 0, the tone jumps to a random pitch between f0 and f2
//                    this often (glassy tinkles) instead of sliding
//   noise_filter     0 = raw hiss, +k = muffled (low-pass, bigger = deeper),
//                    -k = thin and bright (high-pass)
//   duck             turn the music down while this plays
typedef struct {
    wave_t wave;
    uint16_t f0, f1, f2;
    uint16_t len_ms, attack_ms;
    int16_t tone_amp, noise_amp;  // DAC counts
    int8_t noise_filter;
    uint8_t vib_hz, vib_pct;
    uint8_t hop_ms;
    bool duck;
} sfx_patch_t;

static const sfx_patch_t sfx_patches[SFX_COUNT] = {
    // band snap: quick low "thwang" that drops in pitch with a little wobble
    [SFX_THWANG]      = { WAVE_SQUARE,    260,  140,   80, 180,  2, 420, 120,  2, 14,  6,  0, false },
    // squawk: rises then falls, with a fast rough warble and some hiss
    [SFX_SCREECH]     = { WAVE_PULSE25,   750, 1350,  650, 450, 15, 520, 110, -2, 26, 14,  0, false },
    // soft muffled puff of air
    [SFX_POOF]        = { WAVE_TRIANGLE,    0,    0,    0, 300, 40,   0, 480,  3,  0,  0,  0, false },
    // dull thud
    [SFX_HIT]         = { WAVE_TRIANGLE,  150,   75,   45, 160,  1, 650, 260,  3,  0,  0,  0, false },
    // sharp crack: bright noise burst with a short knock under it
    [SFX_BREAK_WOOD]  = { WAVE_SQUARE,    320,  190,  120, 220,  1, 230, 520,  0,  0,  0,  0, false },
    // shatter: random high blips + thin hiss
    [SFX_BREAK_ICE]   = { WAVE_SQUARE,   1900,    0, 3800, 380,  1, 300, 320, -2,  0,  0, 22, false },
    // crunchy low rumble
    [SFX_BREAK_STONE] = { WAVE_TRIANGLE,   95,   60,   40, 480,  3, 420, 650,  4,  0,  0,  0, true  },
    // boom: crunchy noise blast with a deep falling tone
    [SFX_PIG_EXPLODE] = { WAVE_TRIANGLE,  170,   60,   30, 750,  2, 600, 750,  2,  0,  0,  0, true  },
};

#define SFX_VOICES 3

typedef struct {
    bool active;
    const sfx_patch_t *p;
    uint32_t t, len, attack, half, hop;
    float gain;          // volume asked for, 0..1
    float env;           // fade-out level after the attack
    float decay_mul;     // env multiplier per sample
    float loud;          // current loudness, for picking which voice to replace
    float hz, dhz;       // pitch and its change per sample
    float phase, vib_phase;
    float lp, noise_gain;  // noise filter state, make-up gain for low-passed noise
} sfx_voice_t;

static sfx_voice_t sfx_v[SFX_VOICES];
static float duck = 1.0f;  // music level multiplier (1 = full)

// Requests from sfx_play() wait here until the interrupt picks them up.
#define SFX_QUEUE 8
static volatile uint8_t q_id[SFX_QUEUE], q_vol[SFX_QUEUE];
static volatile uint8_t q_head, q_tail;

static const song_t *song;                     // used by the interrupt
static const song_t *volatile requested_song;  // set by music_play
static volatile bool song_changed;
static volatile int volume_pct = DEFAULT_VOLUME;

// ==================================================
// === synthesis (runs inside the DMA interrupt)
// ==================================================
static void start_step(int t) {
    track_state_t *s = &ts[t];
    const track_t *tr = &song->tracks[t];
    if (tr->count == 0) { s->left = UINT32_MAX; return; }  // empty track

    const step_t *st = &tr->steps[s->idx];
    if (++s->idx >= tr->count) s->idx = 0;

    s->left = st->len * samples_per_16th;
    s->gate = s->left > 2 * NOTE_GAP ? s->left - NOTE_GAP : s->left / 2;
    if (st->note == 0) {  // rest: let the previous note fade
        s->on = false;
        return;
    }
    s->on = true;
    if (t == 3) {  // drums: 1 = short quiet hat, 2 = longer louder snare
        s->env   = st->note == 1 ? 14000 : 32767;
        s->decay = st->note == 1 ? 40 : 10;
    } else {
        s->inc   = note_inc[st->note & 127];
        s->env   = 32767;
        s->decay = voice_cfg[t].decay;
    }
}

static int32_t music_sample(void) {
    if (!song) return 0;

    int32_t mix = 0;
    for (int t = 0; t < MUSIC_TRACKS; t++) {
        track_state_t *s = &ts[t];
        const voice_cfg_t *c = &voice_cfg[t];

        if (--s->left == 0) start_step(t);
        if (s->gate && --s->gate == 0) s->on = false;

        // envelope: decay to the sustain level while held, then release to 0
        if (s->on) {
            if (s->env > c->sustain) {
                s->env -= s->decay;
                if (s->env < c->sustain) s->env = c->sustain;
            }
        } else if (s->env > 0) {
            s->env -= c->release;
            if (s->env < 0) s->env = 0;
        }
        if (s->env == 0) continue;

        s->phase += s->inc;
        int32_t w;  // waveform, -32767..32767
        switch (c->wave) {
        case WAVE_PULSE25: w = s->phase < 0x40000000u ? 32767 : -32767; break;
        case WAVE_SQUARE:  w = s->phase < 0x80000000u ? 32767 : -32767; break;
        case WAVE_TRIANGLE: {
            int32_t p = (int32_t)(s->phase >> 16);  // 0..65535
            w = p < 32768 ? p * 2 - 32767 : (65535 - p) * 2 - 32767;
            break;
        }
        default:           w = (lfsr & 1) ? 32767 : -32767; break;
        }
        mix += (((w * s->env) >> 15) * c->amp) >> 15;
    }
    return mix;
}

static float rand01(void) {  // cheap random number 0..1 from the noise generator
    return (float)(lfsr & 0x3FF) / 1023.0f;
}

static void sfx_start(int id, int vol) {
    const sfx_patch_t *p = &sfx_patches[id];
    float gain = vol / 100.0f;

    // Use a free voice, else replace the quietest one -- unless the new
    // sound is quieter than everything already playing.
    int best = -1;
    float best_loud = gain;
    for (int k = 0; k < SFX_VOICES; k++) {
        float loud = sfx_v[k].active ? sfx_v[k].loud : -1.0f;
        if (loud < best_loud) { best_loud = loud; best = k; }
    }
    if (best < 0) return;

    sfx_voice_t *v = &sfx_v[best];
    memset(v, 0, sizeof *v);
    v->p = p;
    v->gain = gain;
    v->len = p->len_ms * (SAMPLE_RATE / 1000);
    v->attack = p->attack_ms * (SAMPLE_RATE / 1000);
    if (v->attack < 1) v->attack = 1;
    v->half = v->len / 2;
    v->hop = p->hop_ms * (SAMPLE_RATE / 1000);
    v->env = 1.0f;
    v->decay_mul = powf(0.01f, 1.0f / (float)(v->len - v->attack));  // 1% by the end
    v->hz = p->f0;
    v->dhz = ((float)p->f1 - p->f0) / v->half;
    int k = p->noise_filter > 0 ? p->noise_filter : 0;
    v->noise_gain = sqrtf((float)(2 << k)) * 0.7f;  // low-passing makes noise quieter
    v->active = true;
}

static float sfx_sample(sfx_voice_t *v) {
    const sfx_patch_t *p = v->p;

    float env;
    if (v->t < v->attack) {
        env = (float)v->t / v->attack;
    } else {
        v->env *= v->decay_mul;
        env = v->env;
    }
    v->loud = env * v->gain;

    float out = 0.0f;
    if (p->tone_amp && (p->f0 || p->f2)) {
        if (v->hop) {  // random pitch jumps
            if (v->t % v->hop == 0) v->hz = p->f0 + rand01() * (p->f2 - p->f0);
        } else {       // slide f0 -> f1 -> f2
            if (v->t == v->half) v->dhz = ((float)p->f2 - p->f1) / (v->len - v->half);
            v->hz += v->dhz;
        }
        float hz = v->hz;
        if (p->vib_hz) {
            v->vib_phase += (float)p->vib_hz / SAMPLE_RATE;
            if (v->vib_phase >= 1.0f) v->vib_phase -= 1.0f;
            float tri = 4.0f * fabsf(v->vib_phase - 0.5f) - 1.0f;
            hz *= 1.0f + tri * p->vib_pct / 100.0f;
        }
        v->phase += hz / SAMPLE_RATE;
        if (v->phase >= 1.0f) v->phase -= 1.0f;

        float w;
        switch (p->wave) {
        case WAVE_PULSE25: w = v->phase < 0.25f ? 1.0f : -1.0f; break;
        case WAVE_SQUARE:  w = v->phase < 0.5f ? 1.0f : -1.0f; break;
        default:           w = 4.0f * fabsf(v->phase - 0.5f) - 1.0f; break;  // triangle
        }
        out += w * p->tone_amp;
    }
    if (p->noise_amp) {
        float n = (lfsr & 1) ? 1.0f : -1.0f;
        int k = p->noise_filter < 0 ? -p->noise_filter : p->noise_filter;
        v->lp += (n - v->lp) / (float)(1 << k);
        float nf = p->noise_filter > 0 ? v->lp * v->noise_gain
                 : p->noise_filter < 0 ? n - v->lp
                 : n;
        out += nf * p->noise_amp;
    }

    if (++v->t >= v->len) v->active = false;
    return out * env * v->gain;
}

static int32_t next_sample(void) {
    lfsr = (lfsr >> 1) ^ (-(lfsr & 1u) & 0xB400u);

    float fx = 0.0f;
    bool ducking = false;
    for (int k = 0; k < SFX_VOICES; k++) {
        if (!sfx_v[k].active) continue;
        if (sfx_v[k].p->duck) ducking = true;
        fx += sfx_sample(&sfx_v[k]);
    }
    // music: down to 45% within ~10 ms, back up over ~100 ms
    if (ducking) duck += (0.45f - duck) * 0.004f;
    else         duck += (1.0f - duck) * 0.0004f;

    return (int32_t)(music_sample() * duck + fx);
}

static void fill(uint16_t *b) {
    while (q_tail != q_head) {  // new sound effect requests
        sfx_start(q_id[q_tail], q_vol[q_tail]);
        q_tail = (q_tail + 1) % SFX_QUEUE;
    }
    if (song_changed) {
        song_changed = false;
        song = requested_song;
        memset(ts, 0, sizeof ts);
        if (song) {
            samples_per_16th = SAMPLE_RATE * 60u / (song->bpm * 4u);
            for (int t = 0; t < MUSIC_TRACKS; t++) ts[t].left = 1;  // start now
        }
    }
    int vol = volume_pct;
    for (int i = 0; i < BUF_LEN; i++) {
        int32_t v = 2048 + next_sample() * vol / 100;
        if (v < 0) v = 0;
        if (v > 4095) v = 4095;
        b[i] = DAC_CHAN_A | (uint16_t)v;
    }
}

static void dma_handler(void) {
    for (int k = 0; k < 2; k++) {
        if (dma_irqn_get_channel_status(0, dma_chan[k])) {
            dma_irqn_acknowledge_channel(0, dma_chan[k]);
            // This buffer just finished playing; the other one is playing now.
            dma_channel_set_read_addr(dma_chan[k], buf[k], false);
            fill(buf[k]);
        }
    }
}

// ==================================================
// === setup + controls
// ==================================================
void audio_init(void) {
    for (int n = 0; n < 128; n++) {
        double hz = 440.0 * pow(2.0, (n - 69) / 12.0);
        note_inc[n] = (uint32_t)(hz * 4294967296.0 / SAMPLE_RATE);
    }

    spi_init(SPI_PORT, 20000000);
    spi_set_format(SPI_PORT, 16, SPI_CPOL_0, SPI_CPHA_0, SPI_MSB_FIRST);
    gpio_set_function(PIN_MISO, GPIO_FUNC_SPI);
    gpio_set_function(PIN_CS, GPIO_FUNC_SPI);
    gpio_set_function(PIN_SCK, GPIO_FUNC_SPI);
    gpio_set_function(PIN_MOSI, GPIO_FUNC_SPI);

    // DMA timer paces the samples: sys_clk * 1 / (sys_clk / SAMPLE_RATE)
    int timer = dma_claim_unused_timer(true);
    dma_timer_set_fraction(timer, 1, (uint16_t)(clock_get_hz(clk_sys) / SAMPLE_RATE));

    dma_chan[0] = dma_claim_unused_channel(true);
    dma_chan[1] = dma_claim_unused_channel(true);
    for (int k = 0; k < 2; k++) {
        dma_channel_config c = dma_channel_get_default_config(dma_chan[k]);
        channel_config_set_transfer_data_size(&c, DMA_SIZE_16);
        channel_config_set_read_increment(&c, true);
        channel_config_set_write_increment(&c, false);
        channel_config_set_dreq(&c, dma_get_timer_dreq(timer));
        channel_config_set_chain_to(&c, dma_chan[k ^ 1]);  // ping-pong
        dma_channel_configure(dma_chan[k], &c, &spi_get_hw(SPI_PORT)->dr,
                              buf[k], BUF_LEN, false);
        dma_irqn_set_channel_enabled(0, dma_chan[k], true);
    }
    irq_add_shared_handler(DMA_IRQ_0, dma_handler,
                           PICO_SHARED_IRQ_HANDLER_DEFAULT_ORDER_PRIORITY);
    irq_set_enabled(DMA_IRQ_0, true);

    fill(buf[0]);  // silence (no song yet)
    fill(buf[1]);
    dma_channel_start(dma_chan[0]);
}

// The last song played, so `music on` can resume it.
static const song_t *last_song;

void music_play(const song_t *s) {
    if (s) last_song = s;
    requested_song = s;
    song_changed = true;
}

void music_stop(void) { music_play(NULL); }

void sfx_play(sfx_id_t id, int volume) {
    if ((unsigned)id >= SFX_COUNT || volume <= 0) return;
    if (volume > 100) volume = 100;
    uint8_t next = (q_head + 1) % SFX_QUEUE;
    if (next == q_tail) return;  // queue full: skip this one
    q_id[q_head] = (uint8_t)id;
    q_vol[q_head] = (uint8_t)volume;
    q_head = next;
}

bool music_is_playing(void) { return requested_song != NULL; }

void audio_set_volume(int percent) {
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    volume_pct = percent;
}

bool audio_handle_line(const char *line, char *reply, size_t reply_len) {
    char cmd[16] = {0}, arg[16] = {0};
    int n = sscanf(line, "%15s %15s", cmd, arg);
    if (n < 1) return false;
    for (char *c = cmd; *c; c++) *c = (char)tolower((unsigned char)*c);
    for (char *c = arg; *c; c++) *c = (char)tolower((unsigned char)*c);

    if (!strcmp(cmd, "music")) {
        bool on = n < 2 ? !music_is_playing() : !strcmp(arg, "on");
        if (on && last_song) music_play(last_song);
        else music_stop();
        snprintf(reply, reply_len, "music %s\r\n", music_is_playing() ? "on" : "off");
    } else if (!strcmp(cmd, "sfx")) {
        static const char *names[SFX_COUNT] = {
            "thwang", "screech", "poof", "hit", "wood", "ice", "stone", "pig explode" };
        int id = n >= 2 ? atoi(arg) : -1;
        if (id < 0 || id >= SFX_COUNT) {
            snprintf(reply, reply_len,
                     "usage: sfx <n>  0 thwang 1 screech 2 poof 3 hit 4 wood 5 ice 6 stone 7 pig\r\n");
        } else {
            sfx_play((sfx_id_t)id, 100);
            snprintf(reply, reply_len, "playing %s\r\n", names[id]);
        }
    } else if (!strcmp(cmd, "vol")) {
        if (n >= 2) audio_set_volume(atoi(arg));
        snprintf(reply, reply_len, "volume %d%%\r\n", volume_pct);
    } else {
        return false;
    }
    return true;
}

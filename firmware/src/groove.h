/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef LEZVIE_GROOVE_H
#define LEZVIE_GROOVE_H

#include "bassline.h"
#include "rat.h"

enum {
    CUTOFF, RESONANCE, ENV_MOD, DECAY,
    WIDTH, TUNE, ACCENT, VOLUME,
    LFO_TARGET, LFO_RATE, LFO_DEPTH, LFO_PHASE,
    /* Keep the old insert bytes in the persisted sound layout. */
    LEGACY_DIST_PROGRAM, LEGACY_DIST_PRE, LEGACY_DIST_AMOUNT, LEGACY_DIST_POST,
    PARAM_COUNT
};

#define DEFAULT_SOUND { .knob = {64, 126, 126, 0, 50, 48, 50, 100, 0, 1, 0, 0, 0, 81, 163, 10}, .bpm = 120 }

typedef struct {
    uint8_t knob[PARAM_COUNT];
    uint16_t bpm;
    uint8_t pulse, sync_glide;
} sound_t;

bassline_patch_t sound_to_patch(const sound_t *sound);

enum { GROOVE_BASS = 2, GROOVE_DRUMS = 8, GROOVE_STEPS = 32, GROOVE_PATTERNS = 16, GROOVE_KITS_MAX = 3 };
enum { DRUM_KICK, DRUM_SNARE, DRUM_CLAP, DRUM_CH, DRUM_OH, DRUM_LOW_TOM, DRUM_MID_TOM, DRUM_RIDE };
enum { PART_DRUMS, PART_BASS1, PART_BASS2, PART_MIX };
enum { MIX_LEVEL_MAX = 100 };
enum { STEP_NOTE = 255, STEP_ACCENT = 256, STEP_SLIDE = 512, STEP_DISABLED = 1024 };

static inline uint32_t groove_active_event(uint32_t event)
{
    return event & STEP_DISABLED ? 0u : event;
}

enum { BASS_GATE_DEFAULT = 75, DRUM_LOCK_PARAMS = 4 };
enum { LOCK_VELOCITY, LOCK_TUNE, LOCK_DECAY, LOCK_CHANCE };

typedef struct {
    uint8_t level, tune, decay, pan;
} drum_settings_t;

typedef struct {
    uint8_t value[DRUM_LOCK_PARAMS]; /* Zero inherits, otherwise value + 1. */
} drum_step_t;

typedef struct {
    sound_t bass[GROOVE_BASS];
    uint32_t drums[GROOVE_DRUMS];
    drum_settings_t drum[GROOVE_DRUMS];
    uint16_t notes[GROOVE_BASS][GROOVE_STEPS];        /* MIDI + 1 and step flags, zero is empty. */
    uint8_t length, kit, sidechain, reserved;
    uint8_t sample[GROOVE_DRUMS];                   /* Zero inherits the pattern kit. */
    uint8_t gate[GROOVE_BASS][GROOVE_STEPS];         /* Zero uses the original 75% gate. */
    drum_step_t lock[GROOVE_DRUMS][GROOVE_STEPS];
    uint8_t mix_level[PART_MIX], rat_send[PART_MIX];  /* Post-voice levels and sends in percent. */
} groove_pattern_t;

typedef struct {
    uint32_t version, generation, occupied;
    uint16_t bpm, reserved;
    groove_pattern_t pattern[GROOVE_PATTERNS];
    rat_settings_t rat;
} groove_bank_t;

enum { PERF_FILTERS = 2 };
enum { PERF_FILL_OFF, PERF_FILL_ARMED, PERF_FILL_ACTIVE, PERF_ROLL_ACTIVE = 4 };

typedef struct {
    uint8_t filter[GROOVE_BASS][PERF_FILTERS];
    uint8_t filter_slot, filter_mask;
    uint8_t fill_slot, fill_request, roll;
} groove_performance_t;

typedef struct {
    groove_bank_t bank;
    uint8_t requested, playing, muted;
    groove_performance_t perf;
} groove_controls_t;

enum { GROOVE_IDLE_STEP = 63 };
#define GROOVE_POSITION(slot, step) (((uint32_t)(slot) << 8) | (uint32_t)(step))

uint32_t groove_kit_count(void);
const char *groove_sample_name(uint32_t kit, uint32_t drum);
uint32_t groove_drum_kit(const groove_pattern_t *p, uint32_t drum);
uint32_t groove_drum_value(const groove_pattern_t *p, uint32_t drum, uint32_t step, uint32_t param);

static inline uint32_t groove_perf_filter_bit(uint32_t bass, uint32_t filter)
{
    return 1u << (bass * PERF_FILTERS + filter);
}

static inline uint8_t groove_perf_filter(const groove_performance_t *perf, const groove_pattern_t *pattern,
                                         uint32_t slot, uint32_t bass, uint32_t filter)
{
    if (perf->filter_slot == slot && (perf->filter_mask & groove_perf_filter_bit(bass, filter)))
        return perf->filter[bass][filter];
    return pattern->bass[bass].knob[CUTOFF + filter];
}

static inline uint32_t groove_gate(const groove_pattern_t *p, uint32_t bass, uint32_t step)
{
    return p->gate[bass][step] ? p->gate[bass][step] : BASS_GATE_DEFAULT;
}
/* Only the audio caller changes transport and voice state. */
void groove_reset(void);
uint32_t groove_render(const groove_controls_t *controls, int32_t *out, uint32_t frames, uint32_t *quiet);
uint32_t groove_perf_status(void);

#endif

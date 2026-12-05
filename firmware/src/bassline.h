/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef LEZVIE_BASSLINE_H
#define LEZVIE_BASSLINE_H

#include <stdint.h>

#define BASSLINE_SAMPLE_RATE 44100u
#define BASSLINE_TEMPO_MIN 40
#define BASSLINE_TEMPO_MAX 300
#define BASSLINE_LFO_RATES 13
#define BASSLINE_SLIDE_MIN (BASSLINE_SAMPLE_RATE / 12u)
#define BASSLINE_SLIDE_FIXED (BASSLINE_SAMPLE_RATE / 10u)
#define BASSLINE_WAVE_SAMPLES 4096u

enum { BASSLINE_WAVE_SAW, BASSLINE_WAVE_PULSE, BASSLINE_WAVE_TABLE };
enum { BASSLINE_LFO_OFF, BASSLINE_LFO_PWM, BASSLINE_LFO_VCF, BASSLINE_LFO_VCA };

typedef struct {
    int32_t pulse;            /* BASSLINE_WAVE_* (legacy field name) */
    int32_t tune_q16;         /* -12..12 semitones */
    int32_t cutoff_q16;       /* clamped to 0.01..0.8 */
    int32_t resonance_q16;    /* 0..1 */
    int32_t env_mod_q16;      /* 0..1 */
    int32_t decay_q16;        /* 0..1 */
    int32_t accent_q16;       /* 0..1 */
    int32_t volume_q16;       /* 0..2 */
    int32_t pulse_width_q24;  /* -0.45..0 */
    int32_t lfo_target, lfo_rate, lfo_depth_q16, lfo_phase_q16;
    int32_t tempo_bpm;
    const int16_t *wavetable; /* 4096 Q15 samples for BASSLINE_WAVE_TABLE */
} bassline_patch_t;

typedef struct {
    uint64_t phase, phase_inc, target_inc, glide_inc, glide_step;
    uint32_t glide_left, glide_length, glide_remainder, glide_error;
    int32_t glide_sign;
    int32_t tune_q28, pulse, pulse_threshold, pulse_offset;
    int32_t width_q24, cutoff_q16, base_exponent, peak_exponent;
    int32_t accent_q16, volume_q16, note;
    uint32_t velocity_q16, accented;
    uint32_t lfo_phase, lfo_step, lfo_offset;
    int32_t lfo_target, lfo_depth, lfo_cutoff;
    uint32_t lfo_block_left;
    int32_t lfo_sampled;
    int32_t base_w, env_start, env, env_decay, inv_resonance;
    uint32_t coef_left;
    int32_t filter_damping, filter_drive, y1, y2;
    int32_t vca, vca_target;
    const int16_t *wavetable;
} bassline_t;

/* One owner calls these functions at 44.1 kHz. Patch updates are control-rate. */
void bassline_init(bassline_t *voice, const bassline_patch_t *patch);
void bassline_set_patch(bassline_t *voice, const bassline_patch_t *patch);
/* MIDI note 0..127, velocity 0..65536. Zero slide_samples retriggers the envelope. */
void bassline_note_on(bassline_t *voice, uint32_t note, uint32_t velocity_q16,
                      uint32_t accent, uint32_t slide_samples);
void bassline_note_off(bassline_t *voice, uint32_t note);
/* Mono output in Q27. The caller converts it to the target PCM format. */
void bassline_render(bassline_t *voice, int32_t *out, uint32_t frames);
/* Keep the VCF control period intact when a sequencer divides an audio block. */
void bassline_render_continuous(bassline_t *voice, int32_t *out, uint32_t frames);

#endif

/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef LEZVIE_RAT_H
#define LEZVIE_RAT_H

#include <stdint.h>

typedef struct {
    uint8_t distortion, filter, volume, enabled;
} rat_settings_t;

#define RAT_DEFAULT ((rat_settings_t){.distortion = 35, .filter = 35, .volume = 80})

typedef struct {
    int32_t input[8], even[8], odd[8];
    uint32_t cursor;
} rat_half_band_t;

typedef struct {
    rat_half_band_t first, second;
    int32_t input_coupling, input_rf;
    int32_t op_amp, feedback_voltage, bass_cap, mid_cap;
    int32_t clip_coupling, tone_cap, gate_coupling, output_coupling;
} rat_signal_t;

typedef struct {
    rat_signal_t signal;
    uint32_t tail;
    int32_t volume;
    uint8_t distortion, filter, coefficient_frames;
} rat_t;

/* A Q15 sample represents the same voltage as the Mega Synth input (1 FS = 1 V).
 * The input bus may exceed full scale. The result is a wet-only Q15 sample. */
int32_t rat_process(rat_t *rat, const rat_settings_t *settings, int32_t input);

#endif

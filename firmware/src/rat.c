/* SPDX-License-Identifier: GPL-3.0-only */
/* Sound Playground. Fixed-point mono port of the Mega Synth RAT (4754bfd). */
#include "rat.h"
#include "bassline.h"

typedef struct {
    int32_t bass, mid, cap, beta, feedback, correction_q24, slew_error;
} rat_feedback_t;

typedef struct {
    int32_t feed, load;
    uint32_t diode_row_q8;
} rat_filter_t;

#include "rat_tables.h"

_Static_assert(RAT_MODEL_RATE == 4u * BASSLINE_SAMPLE_RATE, "RAT coefficient sample rate");

enum { RAT_INPUT_MAX = 4 * 32768, RAT_TAIL = BASSLINE_SAMPLE_RATE * 45 / 100,
       RAT_FADE = 256, RAT_VOLUME_STEP = 16, RAT_CONTROL_INTERVAL = 16 };

static inline int32_t clamp(int32_t sample, int32_t limit)
{
    if (sample < -limit) return -limit;
    if (sample > limit) return limit;
    return sample;
}

static inline int32_t q30(int64_t value)
{
    return (int32_t)((value + (1 << 29)) >> 30);
}

static inline int32_t mul_q30(int32_t value, int32_t coefficient)
{
    return q30((int64_t)value * coefficient);
}

/* Symmetric polyphase FIR from Mega Synth. The interpolation doubles the even phase. */
static inline int32_t half_band_phase(const int32_t *delay, uint32_t cursor)
{
    int64_t result = (int64_t)164333017 * (delay[(cursor - 3u) & 7u] + delay[(cursor - 4u) & 7u]);
    result -= (int64_t)36866388 * (delay[(cursor - 2u) & 7u] + delay[(cursor - 5u) & 7u]);
    result += (int64_t)8718830 * (delay[(cursor - 1u) & 7u] + delay[(cursor - 6u) & 7u]);
    result -= (int64_t)1967730 * (delay[cursor] + delay[(cursor - 7u) & 7u]);
    return (int32_t)((result + (1 << 28)) >> 29);
}

static inline int32_t upsample(rat_half_band_t *filter, int32_t input)
{
    filter->input[filter->cursor] = input;
    return 2 * half_band_phase(filter->input, filter->cursor);
}

static inline int32_t downsample(rat_half_band_t *filter, int32_t even, int32_t odd)
{
    uint32_t cursor = filter->cursor;
    filter->even[cursor] = even;
    filter->odd[cursor] = odd;
    filter->cursor = (cursor + 1u) & 7u;
    return half_band_phase(filter->even, cursor) + (filter->odd[(cursor - 4u) & 7u] >> 1);
}

/* The offline diode solve includes the load of the Filter network.
 * Bilinear interpolation replaces the two Newton divisions at each 4x step. */
static inline int32_t diodes(int32_t source, uint32_t row_q8)
{
    uint32_t magnitude = (uint32_t)(source < 0 ? -source : source);
    if (magnitude >= RAT_SOURCE_STEPS << RAT_SOURCE_BITS)
        magnitude = (RAT_SOURCE_STEPS << RAT_SOURCE_BITS) - 1u;
    uint32_t column = magnitude >> RAT_SOURCE_BITS;
    int32_t fraction = (int32_t)((magnitude >> (RAT_SOURCE_BITS - 8)) & 255u);
    uint32_t row = row_q8 >> 8;
    if (row == RAT_RATIO_STEPS) --row;
    const uint16_t *a = &rat_diodes[row][column];
    const uint16_t *b = &rat_diodes[row + 1u][column];
    int32_t low = a[0] * 256 + ((int32_t)a[1] - a[0]) * fraction;
    int32_t high = b[0] * 256 + ((int32_t)b[1] - b[0]) * fraction;
    int32_t result = low + (((high - low) * (int32_t)(row_q8 - row * 256u)) >> 8);
    return source < 0 ? -4 * result : 4 * result;
}

static inline int32_t circuit_step(rat_signal_t *s, const rat_feedback_t *feedback,
                                   const rat_filter_t *filter, int32_t input)
{
    /* Circuit voltages are Q26. Coefficients are Q30 except the op-amp correction. */
    s->input_coupling += mul_q30(input - s->input_coupling, rat_input_step);
    s->input_rf += mul_q30(input - s->input_coupling - s->input_rf, rat_rf_step);
    int32_t history = q30((int64_t)s->bass_cap * feedback->bass + (int64_t)s->mid_cap * feedback->mid
                          - (int64_t)s->feedback_voltage * feedback->cap);
    int32_t error = s->input_rf - history - mul_q30(s->op_amp, feedback->feedback);
    int32_t bounded = clamp(error, feedback->slew_error);
    int32_t delta = (int32_t)(((int64_t)bounded * feedback->correction_q24 + (1 << 23)) >> 24);
    s->op_amp = clamp(s->op_amp + delta, RAT_RAIL);
    int32_t inverting = mul_q30(s->op_amp, feedback->beta) + history;
    s->bass_cap += mul_q30(inverting - s->bass_cap, rat_bass_step);
    s->mid_cap += mul_q30(inverting - s->mid_cap, rat_mid_step);
    s->feedback_voltage = s->op_amp - inverting;

    int32_t tone_history = s->tone_cap + mul_q30(s->gate_coupling - s->tone_cap, rat_gate_mix);
    int32_t source = s->op_amp - s->clip_coupling;
    int32_t clipped = diodes(source + mul_q30(tone_history - source, filter->load), filter->diode_row_q8);
    s->clip_coupling += mul_q30(source - clipped, rat_clip_step);
    s->tone_cap = tone_history + mul_q30(clipped - tone_history, filter->feed);
    s->gate_coupling += mul_q30(s->tone_cap - s->gate_coupling, rat_gate_step);

    int32_t buffered = mul_q30(s->tone_cap - s->gate_coupling, rat_buffer_gain);
    s->output_coupling += mul_q30(buffered - s->output_coupling, rat_output_step);
    return buffered - s->output_coupling;
}

static inline int32_t stage_4x(rat_signal_t *s, const rat_feedback_t *feedback,
                              const rat_filter_t *filter, int32_t input)
{
    int32_t even = upsample(&s->second, input);
    int32_t odd = s->second.input[(s->second.cursor - 3u) & 7u];
    even = circuit_step(s, feedback, filter, even);
    odd = circuit_step(s, feedback, filter, odd);
    return downsample(&s->second, even, odd);
}

static uint8_t slew_control(uint8_t current, uint8_t target)
{
    return (uint8_t)(current + (current < target) - (current > target));
}

int32_t rat_process(rat_t *rat, const rat_settings_t *settings, int32_t input)
{
    int32_t gain = settings->enabled ? rat_volume[settings->volume] : 0;
    rat->volume += clamp(gain - rat->volume, RAT_VOLUME_STEP);
    if (!rat->volume) {
        if (rat->tail) rat->signal = (rat_signal_t){.op_amp = 0};
        rat->tail = 0;
        return 0;
    }

    if (!rat->tail) {
        if (!input) return 0;
        rat->distortion = settings->distortion;
        rat->filter = settings->filter;
        rat->coefficient_frames = RAT_CONTROL_INTERVAL;
    } else if (!--rat->coefficient_frames) {
        rat->coefficient_frames = RAT_CONTROL_INTERVAL;
        rat->distortion = slew_control(rat->distortion, settings->distortion);
        rat->filter = slew_control(rat->filter, settings->filter);
    }
    if (input) rat->tail = RAT_TAIL;
    else if (--rat->tail == 0) {
        rat->signal = (rat_signal_t){.op_amp = 0};
        return 0;
    }

    rat_signal_t *s = &rat->signal;
    const rat_feedback_t *feedback = &rat_feedback[rat->distortion];
    const rat_filter_t *filter = &rat_filter[rat->filter];
    int32_t even = upsample(&s->first, clamp(input, RAT_INPUT_MAX) * 2048);
    int32_t odd = s->first.input[(s->first.cursor - 3u) & 7u];
    even = stage_4x(s, feedback, filter, even);
    odd = stage_4x(s, feedback, filter, odd);
    int32_t wet = downsample(&s->first, even, odd);
    int32_t volume = rat->volume;
    if (rat->tail < RAT_FADE) volume = (volume * (int32_t)rat->tail) >> 8;
    return (int32_t)(((int64_t)wet * volume + (1 << 22)) >> 23);
}

/* SPDX-License-Identifier: GPL-3.0-only */
#include "bassline.h"

#define Q16_ONE 65536
#define Q24_ONE 16777216
#define Q30_ONE 1073741824
#define LN2_Q24 11629080
#define COEF_INTERVAL 16u
#define VCF_INTERVAL 128u

static int32_t clamp(int32_t value, int32_t lower, int32_t upper)
{
    if (value < lower) return lower;
    if (value > upper) return upper;
    return value;
}

static int32_t scale_q16(int32_t value, int32_t control)
{
    return (int32_t)(((int64_t)value * control + (Q16_ONE / 2)) >> 16);
}

static int32_t mul_q30(int32_t a, int32_t b)
{
    return (int32_t)(((int64_t)a * b + (Q30_ONE / 2)) >> 30);
}

static int32_t exp_polynomial(int32_t x, int32_t fifth)
{
    int32_t y = 44739243 + mul_q30(x, fifth);   /* 1/4! */
    y = 178956971 + mul_q30(x, y);             /* 1/3! */
    y = 536870912 + mul_q30(x, y);             /* 1/2! */
    y = Q30_ONE + mul_q30(x, y);
    return Q30_ONE + mul_q30(x, y);
}

/* Round the power of two to leave a residual in [-ln(2)/2, ln(2)/2].
 * The call sites use output shifts between 0 and 8. */
static int32_t control_exp(int32_t exponent_q24, int32_t fraction_bits)
{
    int32_t half_ln2 = LN2_Q24 / 2;
    int32_t power = (exponent_q24 + (exponent_q24 < 0 ? -half_ln2 : half_ln2)) / LN2_Q24;
    int32_t x = (exponent_q24 - power * LN2_Q24) * 64;
    int32_t tail = 213044 + mul_q30(x, 26631);      /* 1/7! + x/8! */
    tail = 1491308 + mul_q30(x, tail);             /* 1/6! */
    tail = 8947849 + mul_q30(x, tail);             /* 1/5! */
    int32_t mantissa = exp_polynomial(x, tail);
    int32_t shift = 30 - fraction_bits - power;
    if (shift == 0) return mantissa;
    return (mantissa + (1 << (shift - 1))) >> shift;
}

static uint64_t note_increment(uint32_t note, int32_t tune_q28);
static void start_glide(bassline_t *voice, uint64_t from, uint32_t samples);

static void set_cutoff(bassline_t *voice, int32_t cutoff)
{
    int32_t exp = scale_q16(36159934, clamp(cutoff, 655, 52429));
    voice->base_w = control_exp(voice->base_exponent + exp, 30);
    voice->env_start = control_exp(voice->peak_exponent + exp, 30) - voice->base_w;
}

static void set_width(bassline_t *voice, int32_t width)
{
    width = clamp(width, -7549747, 0);
    voice->pulse_threshold = width * 256;
    voice->pulse_offset = width * 4;
}

static void update_vca_target(bassline_t *voice)
{
    uint32_t accent = voice->accented ? (uint32_t)voice->accent_q16 : 0u;
    voice->vca_target = (int32_t)(voice->velocity_q16 + accent) * 4096;
}

void bassline_set_patch(bassline_t *voice, const bassline_patch_t *patch)
{
    int32_t resonance = clamp(patch->resonance_q16, 0, Q16_ONE);
    int32_t env_mod = clamp(patch->env_mod_q16, 0, Q16_ONE);
    int32_t decay = clamp(patch->decay_q16, 0, Q16_ONE);
    int32_t tune = clamp(patch->tune_q16, -12 * Q16_ONE, 12 * Q16_ONE);

    /* Base angular frequency and frequency at envelope peak. Include pi/Fs
     * in the log so both results fit directly in Q30. */
    voice->cutoff_q16 = clamp(patch->cutoff_q16, 655, 52429);
    voice->base_exponent = -78955008 - scale_q16(13421773, env_mod) + scale_q16(12911745, resonance);
    voice->peak_exponent = -77854422 + scale_q16(26635508, env_mod) + scale_q16(20132659, resonance);
    voice->inv_resonance = control_exp(20132659 - scale_q16(57965281, resonance), 28);

    /* Exponent = -16*ln(10)/duration. Keep the duration in half samples
     * and recover the last six bits with a second 32-bit division. */
    int32_t seconds_q24 = 2097152 + scale_q16(38587597, decay);
    uint32_t duration = (uint32_t)(((int64_t)seconds_q24 * (2 * BASSLINE_SAMPLE_RATE)
                                   + (1 << 23)) >> 24);
    uint32_t decay_q24 = 1236190959u / duration;  /* 32*ln(10), Q24 */
    uint32_t remainder = 1236190959u % duration;
    int32_t decay_exp = (int32_t)(64 * decay_q24 + (64 * remainder + duration / 2) / duration);
    voice->env_decay = exp_polynomial(-decay_exp, 8947849);

    int32_t tuning = control_exp(scale_q16(LN2_Q24, tune) / 12, 28);
    if (voice->note >= 0 && tuning != voice->tune_q28) {
        voice->target_inc = note_increment((uint32_t)voice->note, tuning);
        if (voice->glide_left) start_glide(voice, voice->glide_inc, voice->glide_left);
        else voice->phase_inc = voice->target_inc;
    }
    voice->tune_q28 = tuning;
    voice->pulse = patch->pulse == BASSLINE_WAVE_PULSE;
    voice->wavetable = patch->pulse == BASSLINE_WAVE_TABLE ? patch->wavetable : 0;
    voice->width_q24 = clamp(patch->pulse_width_q24, -7549747, 0);
    set_width(voice, voice->width_q24);
    voice->accent_q16 = clamp(patch->accent_q16, 0, Q16_ONE);
    voice->volume_q16 = clamp(patch->volume_q16, 0, 2 * Q16_ONE);
    if (voice->note >= 0) update_vca_target(voice);

    static const uint16_t rates[BASSLINE_LFO_RATES] = {1, 2, 4, 8, 12, 16, 24, 32, 48, 64, 96, 128, 256};
    uint32_t bpm = (uint32_t)clamp(patch->tempo_bpm ? patch->tempo_bpm : 120, BASSLINE_TEMPO_MIN, BASSLINE_TEMPO_MAX);
    uint32_t rate = rates[clamp(patch->lfo_rate, 0, BASSLINE_LFO_RATES - 1)];
    uint32_t period = (BASSLINE_SAMPLE_RATE * 60u * 16u) / (bpm * rate);
    voice->lfo_step = UINT32_MAX / period + (UINT32_MAX % period >= period / 2u);
    voice->lfo_offset = (uint32_t)clamp(patch->lfo_phase_q16, 0, Q16_ONE) << 16;
    voice->lfo_depth = clamp(patch->lfo_depth_q16, 0, Q16_ONE);
    voice->lfo_target = voice->lfo_depth ? clamp(patch->lfo_target, BASSLINE_LFO_OFF, BASSLINE_LFO_VCA) : BASSLINE_LFO_OFF;
    if (voice->lfo_target != BASSLINE_LFO_VCF) {
        voice->lfo_cutoff = 0;
        voice->lfo_block_left = 0;
    }
    set_cutoff(voice, scale_q16(voice->cutoff_q16, Q16_ONE + voice->lfo_cutoff));
    voice->coef_left = 0;
}

void bassline_init(bassline_t *voice, const bassline_patch_t *patch)
{
    *voice = (bassline_t){.note = -1};
    bassline_set_patch(voice, patch);
}

static uint64_t note_increment(uint32_t note, int32_t tune_q28)
{
    /* Q40 increments for MIDI 72..83 at 44100 Hz. Preserve sub-Q32 phase
     * across multiple glides so rounding does not accumulate at wave edges. */
    static const uint64_t octave[12] = {
        13045820915ull, 13821565795ull, 14643438866ull, 15514183053ull, 16436704384ull, 17414081687ull,
        18449576870ull, 19546645800ull, 20708949844ull, 21940368083ull, 23245010260ull, 24627230499ull
    };
    uint64_t tuned = octave[note % 12u] * (uint32_t)tune_q28;
    uint32_t bits = 34u - note / 12u;
    return (tuned + (UINT64_C(1) << (bits - 1u))) >> bits;
}

static void start_glide(bassline_t *voice, uint64_t from, uint32_t samples)
{
    uint64_t to = voice->target_inc;
    uint64_t distance = from < to ? to - from : from - to;
    uint32_t upper = (uint32_t)(distance >> 8);
    uint32_t remainder = upper % samples;
    uint32_t tail = 0;
    /* The upper 32 bits use the hardware divider. Divide the last eight
     * bits one at a time to keep the remainder valid for any slide length. */
    for (int32_t bit = 7; bit >= 0; --bit) {
        uint32_t carry = remainder >> 31;
        remainder = (remainder << 1) | (((uint32_t)distance >> bit) & 1u);
        uint32_t subtract = carry || remainder >= samples;
        if (subtract) remainder -= samples;
        tail = (tail << 1) | subtract;
    }
    uint64_t step = ((uint64_t)(upper / samples) << 8) | tail;
    voice->glide_inc = from;
    voice->glide_sign = from < to ? 1 : -1;
    voice->glide_step = from < to ? step : 0u - step;
    voice->glide_remainder = remainder;
    voice->glide_error = samples / 2u;
    voice->glide_length = samples;
    voice->glide_left = samples;
}

void bassline_note_on(bassline_t *voice, uint32_t note, uint32_t velocity_q16,
                      uint32_t accent, uint32_t slide_samples)
{
    if (note > 127u || voice->note == (int32_t)note) return;
    voice->note = (int32_t)note;
    voice->target_inc = note_increment(note, voice->tune_q28);
    if (slide_samples != 0u) {
        start_glide(voice, voice->phase_inc, slide_samples);
    } else {
        voice->phase_inc = voice->target_inc;
        voice->glide_left = 0;
        voice->env = voice->env_start;
    }
    if (velocity_q16 > Q16_ONE) velocity_q16 = Q16_ONE;
    voice->velocity_q16 = velocity_q16;
    voice->accented = accent != 0u;
    update_vca_target(voice);
    voice->coef_left = 0;
}

void bassline_note_off(bassline_t *voice, uint32_t note)
{
    if (note > 127u || voice->note != (int32_t)note) return;
    voice->vca_target = 0;
    voice->note = -1;
    voice->coef_left = 0;
}

static void advance_phase(bassline_t *voice)
{
    if (voice->glide_left == 0u) {
        voice->phase += voice->phase_inc;
        return;
    }
    /* Incremental rounded interpolation, including long glides, with no division. */
    voice->glide_inc += voice->glide_step;
    uint32_t until_carry = voice->glide_length - voice->glide_error;
    if (voice->glide_remainder >= until_carry) {
        voice->glide_inc += voice->glide_sign;
        voice->glide_error = voice->glide_remainder - until_carry;
    } else {
        voice->glide_error += voice->glide_remainder;
    }
    if (--voice->glide_left == 0u) voice->phase_inc = voice->target_inc;
    voice->phase += voice->glide_inc;
}

static void update_filter(bassline_t *voice)
{
    int32_t w = voice->base_w + voice->env;
    int64_t damping_exp = ((int64_t)w * voice->inv_resonance) >> 28;
    /* A live patch change can leave the previous envelope above the normal
     * range. Keep the fifth-order damping approximation in its stable range. */
    if (damping_exp > Q30_ONE) damping_exp = Q30_ONE;
    int32_t k = exp_polynomial(-(int32_t)damping_exp, 8947849);

    /* cos(2w) as a parabolic sine at pi/2 - 2w, normalised by pi. */
    int32_t x = Q30_ONE / 2 - mul_q30(w, 683565276);
    int32_t abs_x = x < 0 ? -x : x;
    int32_t cos2w = 4 * mul_q30(x, Q30_ONE - abs_x);
    int32_t k2 = mul_q30(k, k);
    int32_t cos_k = mul_q30(cos2w, k);

    /* y = y1 + k^2*(y1-y2) + g*(input-y1), with g = 1 - 2*cos(2w)*k + k^2.
     * Both coefficients use Q29 to fit g and share the rounding in the loop. */
    voice->filter_damping = (k2 + 1) >> 1;
    voice->filter_drive = (int32_t)(((int64_t)Q30_ONE + k2 + 1) >> 1) - cos_k;
    voice->env = (int32_t)(((int64_t)voice->env * voice->env_decay) >> 30);
}

static int32_t lfo_at(const bassline_t *voice, uint32_t phase)
{
    int32_t u = (int32_t)(phase + voice->lfo_offset) >> 14;   /* [-2, 2) Q16 */
    int32_t distance = u < 0 ? -u : u;
    return scale_q16(Q16_ONE - distance, voice->lfo_depth);
}

static int32_t output_sample(const bassline_t *voice, int32_t level)
{
    int64_t sample = ((int64_t)voice->y1 * level + (Q16_ONE / 2)) >> 16;
    const int32_t limit = 1 << 30;
    if (sample > limit) return limit;
    if (sample < -limit) return -limit;
    return (int32_t)sample;
}

static void render_block(bassline_t *voice, int32_t *out, uint32_t frames)
{
    for (uint32_t i = 0; i < frames; ++i) {
        voice->lfo_phase += voice->lfo_step;
        if (voice->coef_left == 0u) {
            if (voice->lfo_target == BASSLINE_LFO_PWM && voice->pulse) {
                set_width(voice, voice->width_q24 + lfo_at(voice, voice->lfo_phase) * 256);
            }
            update_filter(voice);
            voice->coef_left = COEF_INTERVAL;
        }
        --voice->coef_left;

        uint32_t phase_bits = (uint32_t)(voice->phase >> 8);
        int32_t phase = (int32_t)phase_bits;
        int32_t osc = phase >> 5;
        if (voice->pulse) {
            int32_t pulse = phase >= voice->pulse_threshold ? (1 << 25) : -(1 << 25);
            osc = pulse + voice->pulse_offset;
        } else if (voice->wavetable) {
            uint32_t index = (phase_bits ^ (1u << 31)) >> 20;
            osc = (int32_t)voice->wavetable[index] * 4096;
        }
        int32_t input = mul_q30(osc, voice->vca);
        int64_t delta = (int64_t)voice->filter_damping * (voice->y1 - voice->y2)
                      + (int64_t)voice->filter_drive * (input - voice->y1);
        int32_t y = voice->y1 + (int32_t)((delta + (1 << 28)) >> 29);
        /* A rounded feedback limit can leave a constant DC residue in silence.
         * Clear the plateau so a high-gain effect cannot amplify it. */
        if (y && y == voice->y1 && y == voice->y2 && !voice->vca_target && !voice->vca) {
            y = 0;
            voice->y1 = 0;
        }
        voice->y2 = voice->y1;
        voice->y1 = clamp(y, -(1 << 29), 1 << 29);
        int32_t level = voice->volume_q16;
        if (voice->lfo_target == BASSLINE_LFO_VCA) {
            level = scale_q16(level, Q16_ONE + lfo_at(voice, voice->lfo_phase));
        }
        out[i] = output_sample(voice, level);

        advance_phase(voice);
        voice->vca += (int32_t)(((int64_t)(voice->vca_target - voice->vca) * 60129542) >> 30);
    }
}

static void apply_cutoff_lfo(bassline_t *voice)
{
    voice->lfo_cutoff = voice->lfo_sampled;
    set_cutoff(voice, scale_q16(voice->cutoff_q16, Q16_ONE + voice->lfo_cutoff));
}

void bassline_render_continuous(bassline_t *voice, int32_t *out, uint32_t frames)
{
    if (voice->lfo_target != BASSLINE_LFO_VCF) {
        render_block(voice, out, frames);
        return;
    }

    /* The reference samples the cutoff LFO at the start of a block and
     * applies that value for the following block. */
    while (frames) {
        if (!voice->lfo_block_left) {
            voice->lfo_sampled = lfo_at(voice, voice->lfo_phase + voice->lfo_step);
            voice->lfo_block_left = VCF_INTERVAL;
        }
        uint32_t block = frames < voice->lfo_block_left ? frames : voice->lfo_block_left;
        render_block(voice, out, block);
        if (!(voice->lfo_block_left -= block)) apply_cutoff_lfo(voice);
        frames -= block;
        out += block;
    }
}

void bassline_render(bassline_t *voice, int32_t *out, uint32_t frames)
{
    bassline_render_continuous(voice, out, frames);
    if (voice->lfo_block_left) {
        voice->lfo_block_left = 0;
        apply_cutoff_lfo(voice);
    }
}

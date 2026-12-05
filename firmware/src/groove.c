/* SPDX-License-Identifier: GPL-3.0-only */
#include "groove.h"

typedef struct { const int16_t *pcm; uint32_t length; } drum_sample_t;
#include "drum_samples.h"

_Static_assert(DRUM_SAMPLE_RATE * 2u == BASSLINE_SAMPLE_RATE, "Drum pitch table sample rate");
_Static_assert(DRUM_KIT_COUNT <= GROOVE_KITS_MAX, "Drum kit count");
enum { MIX_FRAMES = 256, MIX_ONE = 1 << 12, MIX_SLEW = MIX_ONE / 128 };
enum { CHOKE_FRAMES = 16, STEP_CLOCK = BASSLINE_SAMPLE_RATE * 60u };
enum { DUCK_ATTACK = 32, DUCK_GAIN_ONE = 1 << 15, DUCK_PHASE_ONE = 1 << 24 };
enum { FILTER_RAMP_FRAMES = 128, FILTER_RAMP_STEP = 16, FILL_STEPS = 4 };

typedef struct {
    const int16_t *pcm;
    uint32_t index, frac, rate, env, decay_step, end, choke;
    int32_t left, right;
} drum_voice_t;

static struct {
    bassline_t bass[GROOVE_BASS];
    sound_t sound[GROOVE_BASS];
    drum_voice_t drum[GROOVE_DRUMS];
    uint32_t glide[GROOVE_BASS], gate_left[GROOVE_BASS], bpm, slot, step, step_left, remainder, ties, random;
    uint32_t offbeat_at, filter_ramp_left, live_filters;
    int32_t duck, duck_peak, duck_attack_step;
    uint32_t duck_attack_left, duck_hold_left, duck_release_phase, duck_release_step;
    int32_t mix_gain[PART_MIX], rat_send[PART_MIX];
    rat_t rat;
    uint8_t initialized, playing, fill_seen, fill, roll;
} groove;

static int32_t bus[GROOVE_BASS][MIX_FRAMES];

static int32_t mix_gain_q12(uint32_t level)
{
    return (int32_t)((level * MIX_ONE + MIX_LEVEL_MAX / 2) / MIX_LEVEL_MAX);
}

uint32_t groove_kit_count(void)
{
    return DRUM_KIT_COUNT;
}

const char *groove_sample_name(uint32_t kit, uint32_t drum)
{
    return drum_sample_names[kit][drum];
}

uint32_t groove_drum_kit(const groove_pattern_t *p, uint32_t drum)
{
    uint32_t kit = p->sample[drum] ? p->sample[drum] - 1u : p->kit;
    return kit < DRUM_KIT_COUNT ? kit : 0u;
}

uint32_t groove_drum_value(const groove_pattern_t *p, uint32_t drum, uint32_t step, uint32_t param)
{
    uint32_t lock = p->lock[drum][step].value[param];
    if (lock) return lock - 1u;
    if (param == LOCK_TUNE) return p->drum[drum].tune;
    if (param == LOCK_DECAY) return p->drum[drum].decay;
    return 100u;
}

void groove_reset(void)
{
    groove.playing = 0;
    groove.initialized = 0;
    groove.step_left = groove.remainder = groove.ties = 0;
    groove.offbeat_at = groove.filter_ramp_left = groove.live_filters = 0;
    groove.fill_seen = groove.fill = groove.roll = 0;
    groove.random = 0x7f4a7c15u;
    for (uint32_t i = 0; i < GROOVE_BASS; ++i) groove.gate_left[i] = 0;
    groove.duck = groove.duck_peak = 0;
    groove.duck_attack_left = groove.duck_hold_left = 0;
    for (uint32_t part = 0; part < PART_MIX; ++part) groove.rat_send[part] = 0;
    groove.rat = (rat_t){.tail = 0};
    for (uint32_t i = 0; i < GROOVE_DRUMS; ++i) groove.drum[i].end = 0;
}

static void update_sounds(const groove_controls_t *controls, uint32_t smooth)
{
    const groove_pattern_t *pattern = &controls->bank.pattern[groove.slot];
    if (!groove.initialized)
        for (uint32_t part = 0; part < PART_MIX; ++part)
            groove.mix_gain[part] = mix_gain_q12(pattern->mix_level[part]);
    const groove_performance_t *perf = &controls->perf;
    uint32_t filters = perf->filter_slot == groove.slot ? perf->filter_mask : 0;
    uint32_t ramp = smooth ? filters | groove.live_filters : 0;
    uint32_t pending = 0;
    for (uint32_t i = 0; i < GROOVE_BASS; ++i) {
        sound_t sound = pattern->bass[i];
        sound.bpm = (uint16_t)groove.bpm;
        const sound_t *previous = &groove.sound[i];
        for (uint32_t filter = 0; filter < PERF_FILTERS; ++filter) {
            uint32_t bit = groove_perf_filter_bit(i, filter), id = CUTOFF + filter;
            uint8_t value = groove_perf_filter(perf, pattern, groove.slot, i, filter);
            if ((ramp & bit) && value != previous->knob[id]) {
                int32_t delta = (int32_t)value - previous->knob[id], step = FILTER_RAMP_STEP;
                if (groove.filter_ramp_left) step = 0;
                if (delta > step) delta = step;
                if (delta < -step) delta = -step;
                sound.knob[id] = (uint8_t)(previous->knob[id] + delta);
                if (sound.knob[id] != value) pending |= bit;
            } else sound.knob[id] = value;
        }
        uint32_t changed = sound.bpm != previous->bpm || sound.pulse != previous->pulse
                         || sound.sync_glide != previous->sync_glide;
        for (uint32_t k = 0; k < PARAM_COUNT; ++k) changed |= sound.knob[k] != previous->knob[k];
        if (!groove.initialized || changed) {
            bassline_patch_t patch = sound_to_patch(&sound);
            if (!groove.initialized) bassline_init(&groove.bass[i], &patch);
            else bassline_set_patch(&groove.bass[i], &patch);
            groove.sound[i] = sound;
            groove.glide[i] = sound.sync_glide ? BASSLINE_SLIDE_MIN : BASSLINE_SLIDE_FIXED;
        }
    }
    if (!pending) groove.filter_ramp_left = 0;
    else if (!groove.filter_ramp_left) groove.filter_ramp_left = FILTER_RAMP_FRAMES;
    groove.live_filters = filters | pending;
    groove.initialized = 1;
}

static void release_bass(uint32_t mask)
{
    for (uint32_t i = 0; i < GROOVE_BASS; ++i)
        if ((mask & (1u << i)) && groove.bass[i].note >= 0)
            bassline_note_off(&groove.bass[i], (uint32_t)groove.bass[i].note);
}

static void trigger_drum(uint32_t index, const drum_sample_t *sample, const drum_settings_t *settings,
                         uint32_t velocity)
{
    static const uint32_t pitch[] = {
        16384, 17358, 18390, 19484, 20643, 21870, 23170, 24548, 26008, 27554, 29193, 30929,
        32768, 34716, 36781, 38968, 41285, 43740, 46341, 49097, 52016, 55109, 58386, 61858, 65536
    };
    drum_voice_t *voice = &groove.drum[index];
    uint32_t length = sample->length;
    uint32_t end = settings->decay == 100u ? length : 1u + (length - 1u) * (5u + settings->decay) / 105u;
    uint32_t duration = ((end << 8) + (pitch[settings->tune] >> 8) - 1u) / (pitch[settings->tune] >> 8);
    int32_t level = (settings->level * 256u + 50u) / 100u;
    level = (level * (int32_t)velocity + 50) / 100;
    *voice = (drum_voice_t){
        .pcm = sample->pcm,
        .rate = pitch[settings->tune], .end = end, .env = 1u << 24,
        .decay_step = settings->decay == 100u ? 0u : (1u << 24) / duration,
        .left = level * (settings->pan > 50u ? 100 - settings->pan : 50) / 50,
        .right = level * (settings->pan < 50u ? settings->pan : 50) / 50,
    };
}

static void trigger_sidechain(uint32_t depth)
{
    if (!depth && !groove.duck && !groove.duck_peak) return;
    /* Raise the remaining bass gain to the fourth power for an audible mid-range. */
    uint32_t gain = ((100u - depth) * DUCK_GAIN_ONE + 50u) / 100u;
    uint32_t squared = (gain * gain + DUCK_GAIN_ONE / 2u) >> 15;
    groove.duck_peak = DUCK_GAIN_ONE - (int32_t)((squared * squared + DUCK_GAIN_ONE / 2u) >> 15);
    groove.duck_attack_step = (groove.duck_peak - groove.duck) / DUCK_ATTACK;
    groove.duck_attack_left = DUCK_ATTACK;
    /* Hold for a 32nd, then recover over five 32nds. */
    uint32_t hold = STEP_CLOCK / (8u * groove.bpm), release = hold * 5u;
    groove.duck_hold_left = depth ? hold : 0;
    groove.duck_release_phase = 0;
    groove.duck_release_step = (DUCK_PHASE_ONE + release - 1u) / release;
}

static uint32_t drum_fires(uint32_t chance)
{
    if (!chance || chance == 100u) return chance;
    groove.random = groove.random * 1664525u + 1013904223u;
    return (groove.random >> 16) * 100u < chance * 65536u;
}

static void choke_open_hat(void)
{
    if (groove.drum[DRUM_OH].end) groove.drum[DRUM_OH].choke = CHOKE_FRAMES;
}

static void trigger_drums(const groove_pattern_t *pattern, uint32_t step, uint32_t muted, uint32_t fill, uint32_t roll)
{
    uint32_t bit = 1u << step;
    uint32_t hits = 0;
    uint8_t velocities[GROOVE_DRUMS];
    for (uint32_t i = 0; i < GROOVE_DRUMS; ++i) {
        if (!(pattern->drums[i] & bit)) continue;
        velocities[i] = (uint8_t)groove_drum_value(pattern, i, step, LOCK_VELOCITY);
        if (velocities[i] && drum_fires(groove_drum_value(pattern, i, step, LOCK_CHANCE))) hits |= 1u << i;
    }
    if ((hits & (1u << DRUM_KICK)) && !(muted & (1u << PART_DRUMS)) &&
        pattern->drum[DRUM_KICK].level && pattern->mix_level[PART_DRUMS])
        trigger_sidechain(pattern->sidechain);
    /* Keep the programmed hit when it shares a step with a performance hit. */
    if (!(muted & (1u << PART_DRUMS))) {
        if (fill && !(hits & (1u << DRUM_SNARE))) {
            static const uint8_t velocity[] = {0, 92, 74, 53, 36};
            velocities[DRUM_SNARE] = velocity[fill];
            hits |= 1u << DRUM_SNARE;
        }
        if (roll && !(hits & (1u << DRUM_CH))) {
            velocities[DRUM_CH] = 76;
            hits |= 1u << DRUM_CH;
        }
    }
    if (hits & (1u << DRUM_CH)) {
        choke_open_hat();
        hits &= ~(1u << DRUM_OH);
    }
    for (uint32_t i = 0; i < GROOVE_DRUMS; ++i) {
        if (!(hits & (1u << i))) continue;
        drum_settings_t settings = pattern->drum[i];
        settings.tune = (uint8_t)groove_drum_value(pattern, i, step, LOCK_TUNE);
        settings.decay = (uint8_t)groove_drum_value(pattern, i, step, LOCK_DECAY);
        trigger_drum(i, &drum_kits[groove_drum_kit(pattern, i)][i], &settings, velocities[i]);
    }
}

static void trigger_offbeat(const groove_controls_t *controls)
{
    if (controls->muted & (1u << PART_DRUMS)) return;
    const groove_pattern_t *pattern = &controls->bank.pattern[groove.slot];
    if (groove.fill == PERF_FILL_ACTIVE && pattern->length - groove.step <= 2u) {
        uint32_t drum = DRUM_SNARE, kit = groove_drum_kit(pattern, drum);
        trigger_drum(drum, &drum_kits[kit][drum], &pattern->drum[drum], groove.step + 1u == pattern->length ? 82u : 48u);
    }
    if (groove.roll && controls->perf.roll) {
        uint32_t drum = DRUM_CH, kit = groove_drum_kit(pattern, drum);
        choke_open_hat();
        trigger_drum(drum, &drum_kits[kit][drum], &pattern->drum[drum], 43);
    }
}

static void trigger_basses(const groove_pattern_t *pattern, uint32_t step, uint32_t next, uint32_t wraps_to_other)
{
    uint32_t tied = groove.ties;
    groove.ties = 0;
    for (uint32_t i = 0; i < GROOVE_BASS; ++i) {
        uint32_t bit = 1u << i;
        uint32_t event = groove_active_event(pattern->notes[i][step]), note = event & STEP_NOTE;
        uint32_t tie_in = (tied & bit) && note && groove.bass[i].note == (int32_t)(note - 1u);
        if (!tie_in) {
            uint32_t slide = note && (event & STEP_SLIDE) && groove.bass[i].note >= 0;
            if (!slide) release_bass(bit);
            if (note) bassline_note_on(&groove.bass[i], note - 1u, 65536u, event & STEP_ACCENT,
                                       slide ? groove.glide[i] : 0);
        }
        uint32_t gate = groove_gate(pattern, i, step);
        uint32_t following = wraps_to_other ? 0u : groove_active_event(pattern->notes[i][next]);
        uint32_t tie_out = note && gate == 100u && note == (following & STEP_NOTE);
        if (tie_out) groove.ties |= bit;
        groove.gate_left[i] = note && !tie_out && !(following & STEP_SLIDE)
            ? (groove.step_left * gate) / 100u : 0u;
    }
}

static void begin_step(const groove_controls_t *controls)
{
    const groove_pattern_t *pattern = &controls->bank.pattern[groove.slot];
    if (!groove.playing || ++groove.step >= pattern->length) {
        groove.step = 0;
        if (groove.fill == PERF_FILL_ACTIVE) groove.fill = PERF_FILL_OFF;
        if (groove.slot != controls->requested) {
            release_bass((1u << GROOVE_BASS) - 1u);
            groove.ties = 0;
            groove.slot = controls->requested;
            pattern = &controls->bank.pattern[groove.slot];
            groove.fill = PERF_FILL_OFF;
            update_sounds(controls, 0);
        }
    }
    groove.playing = 1;
    uint32_t ticks = STEP_CLOCK + groove.remainder;
    uint32_t divisor = groove.bpm * 4u;
    groove.step_left = ticks / divisor;
    groove.remainder = ticks % divisor;
    uint32_t next = groove.step + 1u < pattern->length ? groove.step + 1u : 0u;
    uint32_t remaining = pattern->length - groove.step;
    if (groove.fill == PERF_FILL_ARMED && remaining <= FILL_STEPS) groove.fill = PERF_FILL_ACTIVE;
    uint32_t fill = groove.fill == PERF_FILL_ACTIVE && remaining <= FILL_STEPS ? remaining : 0;
    groove.roll = controls->perf.roll;
    /* The offbeat is halfway through this step, including its clock remainder. */
    groove.offbeat_at = (groove.roll || (fill && fill <= 2u)) ? groove.step_left >> 1 : 0;
    trigger_drums(pattern, groove.step, controls->muted, fill, groove.roll);
    trigger_basses(pattern, groove.step, next, !next && groove.slot != controls->requested);
}

static int32_t drum_sample(uint32_t index)
{
    drum_voice_t *voice = &groove.drum[index];
    const int16_t *pcm = voice->pcm;
    uint32_t at = voice->index;
    int32_t a = pcm[at], b = at + 1u < voice->end ? pcm[at + 1u] : 0;
    int32_t sample = a + (((b - a) * (int32_t)(voice->frac >> 1)) >> 15);
    if (voice->decay_step) {
        sample = (sample * (int32_t)(voice->env >> 9)) >> 15;
        if (voice->env > voice->decay_step) voice->env -= voice->decay_step;
        else voice->env = 0;
    }
    if (voice->choke) {
        sample = sample * (int32_t)voice->choke / CHOKE_FRAMES;
        if (!--voice->choke) voice->end = 0;
    }
    voice->frac += voice->rate;
    voice->index += voice->frac >> 16;
    voice->frac &= 65535u;
    return sample;
}

static void advance_sidechain(void)
{
    if (groove.duck_attack_left) {
        groove.duck += groove.duck_attack_step;
        if (!--groove.duck_attack_left) groove.duck = groove.duck_peak;
    } else if (groove.duck_hold_left) {
        --groove.duck_hold_left;
    } else if (groove.duck) {
        groove.duck_release_phase += groove.duck_release_step;
        if (groove.duck_release_phase >= DUCK_PHASE_ONE) groove.duck = 0;
        else {
            uint32_t progress = groove.duck_release_phase >> 9;
            uint32_t recovered = (progress * progress) >> 15;
            groove.duck = (int32_t)(((DUCK_GAIN_ONE - recovered) * (uint32_t)groove.duck_peak) >> 15);
        }
    }
}

static int32_t bass_with_sidechain(int32_t sample)
{
    if (!groove.duck) return sample;
    return (int32_t)(((int64_t)sample * (DUCK_GAIN_ONE - groove.duck)) >> 15);
}

static int32_t pcm_clip(int32_t sample)
{
    if (sample > 32767) return 32767;
    if (sample < -32767) return -32767;
    return sample;
}

static inline int32_t next_mix_gain(int32_t *gain, int32_t target)
{
    int32_t previous = *gain, delta = target - previous;
    if (delta > MIX_SLEW) target = previous + MIX_SLEW;
    if (delta < -MIX_SLEW) target = previous - MIX_SLEW;
    *gain = target;
    return target;
}

static void render_mix(int32_t *out, uint32_t frames, const groove_pattern_t *pattern,
                       const rat_settings_t *rat, uint32_t muted, uint32_t *quiet)
{
    if (!pattern->sidechain && groove.duck_peak) trigger_sidechain(0);

    int32_t target[PART_MIX], send_target[PART_MIX];
    uint32_t has_send = 0;
    for (uint32_t part = 0; part < PART_MIX; ++part) {
        target[part] = mix_gain_q12(pattern->mix_level[part]);
        send_target[part] = mix_gain_q12(rat->enabled && rat->volume ? pattern->rat_send[part] : 0);
        has_send |= (uint32_t)(send_target[part] | groove.rat_send[part]);
    }
    uint32_t process_rat = has_send || groove.rat.tail;

    for (uint32_t i = 0; i < GROOVE_BASS; ++i)
        bassline_render_continuous(&groove.bass[i], bus[i], frames);

    for (uint32_t frame = 0; frame < frames; ++frame) {
        int32_t bass = 0, drums_left = 0, drums_right = 0, send = 0;
        for (uint32_t i = 0; i < GROOVE_BASS; ++i) {
            uint32_t part = PART_BASS1 + i;
            int32_t gain = next_mix_gain(&groove.mix_gain[part], target[part]);
            int32_t sample = 0;
            if (!(muted & (1u << part))) sample = ((bus[i][frame] >> 14) * gain) >> 12;
            bass += sample;
            if (process_rat) send += (sample * next_mix_gain(&groove.rat_send[part], send_target[part])) >> 12;
        }
        advance_sidechain();
        bass = bass_with_sidechain(bass);
        int32_t drums_gain = next_mix_gain(&groove.mix_gain[PART_DRUMS], target[PART_DRUMS]);
        for (uint32_t i = 0; i < GROOVE_DRUMS; ++i) {
            drum_voice_t *voice = &groove.drum[i];
            if (voice->index >= voice->end) continue;
            int32_t sample = drum_sample(i);
            if (!(muted & (1u << PART_DRUMS))) {
                drums_left += (sample * voice->left) >> 9;
                drums_right += (sample * voice->right) >> 9;
            }
        }
        drums_left = (drums_left * drums_gain) >> 12;
        drums_right = (drums_right * drums_gain) >> 12;
        if (process_rat) {
            int32_t drum_send = next_mix_gain(&groove.rat_send[PART_DRUMS], send_target[PART_DRUMS]);
            send = bass_with_sidechain(send) + ((((drums_left + drums_right) >> 1) * drum_send) >> 12);
            bass += rat_process(&groove.rat, rat, send);
        }
        int32_t left = bass + drums_left;
        int32_t right = bass + drums_right;
        if (left < -1 || left > 1 || right < -1 || right > 1) *quiet = 0;
        *out++ = pcm_clip(left);
        *out++ = pcm_clip(right);
    }
}

uint32_t groove_render(const groove_controls_t *controls, int32_t *out, uint32_t frames, uint32_t *quiet)
{
    if (!controls->playing) {
        if (groove.playing) release_bass((1u << GROOVE_BASS) - 1u);
        groove.playing = 0;
        groove.step_left = groove.remainder = 0;
        groove.ties = 0;
        groove.offbeat_at = groove.fill = groove.roll = 0;
    }
    uint32_t old_slot = groove.slot;
    if (!groove.playing) groove.slot = controls->requested;
    if (controls->perf.fill_request != groove.fill_seen) {
        groove.fill_seen = controls->perf.fill_request;
        if (controls->playing && controls->perf.fill_slot == groove.slot && groove.fill == PERF_FILL_OFF)
            groove.fill = PERF_FILL_ARMED;
    }
    if (groove.bpm != controls->bank.bpm) {
        groove.bpm = controls->bank.bpm;
        groove.remainder = 0;
    }
    update_sounds(controls, groove.initialized && old_slot == groove.slot);
    *quiet = !controls->playing;
    while (frames) {
        uint32_t count = frames < MIX_FRAMES ? frames : MIX_FRAMES;
        if (controls->playing) {
            if (!groove.step_left) begin_step(controls);
            if (groove.offbeat_at) {
                uint32_t until = groove.step_left - groove.offbeat_at;
                if (!until) {
                    groove.offbeat_at = 0;
                    trigger_offbeat(controls);
                } else if (count > until) count = until;
            }
            if (count > groove.step_left) count = groove.step_left;
            for (uint32_t i = 0; i < GROOVE_BASS; ++i)
                if (groove.gate_left[i] && count > groove.gate_left[i]) count = groove.gate_left[i];
        }
        if (groove.filter_ramp_left && count > groove.filter_ramp_left) count = groove.filter_ramp_left;
        render_mix(out, count, &controls->bank.pattern[groove.slot], &controls->bank.rat, controls->muted, quiet);
        if (controls->playing) {
            groove.step_left -= count;
            uint32_t ended = 0;
            for (uint32_t i = 0; i < GROOVE_BASS; ++i)
                if (groove.gate_left[i] && !(groove.gate_left[i] -= count)) ended |= 1u << i;
            if (ended) release_bass(ended);
        }
        out += 2u * count;
        frames -= count;
        if (groove.filter_ramp_left && !(groove.filter_ramp_left -= count) && frames)
            update_sounds(controls, 1);
    }
    return GROOVE_POSITION(groove.slot, groove.playing ? groove.step : GROOVE_IDLE_STEP);
}

uint32_t groove_perf_status(void)
{
    return groove.fill | (groove.roll ? PERF_ROLL_ACTIVE : 0);
}

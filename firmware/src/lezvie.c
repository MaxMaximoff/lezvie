/* SPDX-License-Identifier: GPL-3.0-only */
#define APP_NAME "LEZVIE"
static void app_idle(void);
#define LCD_IDLE app_idle
#include "platform.c"
#include "groove.h"
#include "starter_project.h"
#include "bassline_wavetable.h"

_Static_assert(FS == BASSLINE_SAMPLE_RATE, "Bassline sample rate");

enum { KEY0 = 53, KEY_COUNT = 27, HELD_MAX = 128, MIDI_ACCENT = 112 };
enum { PAGE_FILTER, PAGE_VOICE, PAGE_LFO, PAGE_COUNT, KNOBS = 4 };
#define C_ACC RGB(179, 240, 48)
#define C_OFF RGB(146, 154, 147)
#define NOTE_MASK 255u
#define NOTE_ACCENT (1u << 15)
#define NOTE_SLIDE (1u << 16)
#define NOTE_GENERATION (1u << 17)

static const struct { const char *label; uint8_t min, max, step; } controls[PAGE_COUNT * KNOBS] = {
    {"CUTOFF", 0, 127, 4}, {"RESONANCE", 0, 127, 4}, {"ENV MOD", 0, 127, 4}, {"DECAY", 0, 127, 4},
    {"P.WIDTH %", 50, 95, 2}, {"TUNE ST", 0, 96, 4}, {"ACCENT %", 0, 100, 5}, {"VOLUME %", 0, 200, 10},
    {"TARGET", 0, BASSLINE_LFO_VCA, 1}, {"CYCLE STEPS", 0, BASSLINE_LFO_RATES - 1, 1},
    {"DEPTH %", 0, 100, 5}, {"PHASE %", 0, 100, 5},
};

/* Only the main loop publishes controls. The ISR owns the voice. */
static volatile sound_t patch_request = DEFAULT_SOUND;
static volatile uint32_t patch_generation;
static volatile uint32_t note_request;
static volatile uint32_t audio_quiet = 1;
static bassline_t voice;

static groove_controls_t groove_edit, groove_snapshots[2];
static volatile uint32_t groove_mode, groove_snapshot;
static volatile uint32_t groove_position = GROOVE_POSITION(0, GROOVE_IDLE_STEP);
static volatile uint32_t performance_status;

static void publish_groove(void)
{
    uint32_t next = groove_snapshot ^ 1u;
    groove_snapshots[next] = groove_edit;
    fm1_irq_off();
    groove_snapshot = next;
    fm1_irq_on();
}

static void publish_patch(const sound_t *sound)
{
    fm1_irq_off();
    patch_request = *sound;
    ++patch_generation;
    fm1_irq_on();
}

static int32_t q16_from_midi(uint32_t value)
{
    return (int32_t)((value * 65536u + 63u) / 127u);
}

static int32_t q16_scaled(uint32_t value, uint32_t units)
{
    return (int32_t)((value * 65536u + units / 2u) / units);
}

bassline_patch_t sound_to_patch(const sound_t *sound)
{
    const uint8_t *k = sound->knob;
    return (bassline_patch_t){
        .pulse = sound->pulse,
        .cutoff_q16 = 655 + (int32_t)((k[CUTOFF] * 51774u + 63u) / 127u),
        .resonance_q16 = q16_from_midi(k[RESONANCE]),
        .env_mod_q16 = q16_from_midi(k[ENV_MOD]),
        .decay_q16 = q16_from_midi(k[DECAY]),
        .pulse_width_q24 = -((k[WIDTH] - 50) * (1 << 24) + 50) / 100,
        .tune_q16 = (k[TUNE] - 48) * 16384,
        .accent_q16 = q16_scaled(k[ACCENT], 100),
        .volume_q16 = q16_scaled(k[VOLUME], 100),
        .lfo_target = k[LFO_TARGET], .lfo_rate = k[LFO_RATE],
        .lfo_depth_q16 = q16_scaled(k[LFO_DEPTH], 100), .lfo_phase_q16 = q16_scaled(k[LFO_PHASE], 100),
        .tempo_bpm = sound->bpm,
        .wavetable = LEZVIE_WAVE_TABLE,
    };
}

static void app_audio(int32_t *out, uint32_t frames)
{
    static uint32_t applied_patch, applied_note, glide_samples;
    static int initialized, was_groove;
    if (groove_mode) {
        uint32_t quiet;
        groove_position = groove_render(&groove_snapshots[groove_snapshot], out, frames, &quiet);
        performance_status = groove_perf_status();
        audio_quiet = quiet;
        was_groove = 1;
        return;
    }
    if (was_groove) {
        groove_reset();
        initialized = was_groove = 0;
        applied_note = 0;
    }
    uint32_t patch = patch_generation;
    uint32_t command = note_request;
    uint32_t note = command & NOTE_MASK;          /* MIDI note + 1; zero releases */

    if (!initialized || patch != applied_patch) {
        sound_t sound = patch_request;
        bassline_patch_t params = sound_to_patch(&sound);
        if (!initialized) bassline_init(&voice, &params);
        else bassline_set_patch(&voice, &params);
        glide_samples = sound.sync_glide ? BASSLINE_SLIDE_MIN : BASSLINE_SLIDE_FIXED;
        initialized = 1;
        applied_patch = patch;
    }
    if (command != applied_note) {
        uint32_t previous = applied_note & NOTE_MASK;
        int slide = previous && note && (command & NOTE_SLIDE);
        if (previous && !slide) bassline_note_off(&voice, previous - 1u);
        if (note && (!slide || note != previous)) {
            uint32_t velocity = (command >> 8) & 127u;
            bassline_note_on(&voice, note - 1u, (uint32_t)q16_from_midi(velocity),
                             command & NOTE_ACCENT, slide ? glide_samples : 0u);
        }
        applied_note = command;
    }

    bassline_render(&voice, out, frames);
    uint32_t quiet = !note && !voice.vca;
    /* Expand mono in place, from the end to keep the unread Q27 samples. */
    while (frames) {
        uint32_t i = --frames;
        int32_t sample = (out[i] + 2048) >> 12;
        if (sample < -1 || sample > 1) quiet = 0;
        if (sample > 32767) sample = 32767;
        if (sample < -32767) sample = -32767;
        out[2u * i] = out[2u * i + 1u] = sample;
    }
    audio_quiet = quiet;
}

/* The last held key wins. USB and TRS have distinct groups for each MIDI channel. */
typedef struct { uint16_t id; uint8_t note, velocity; } held_note_t;
static held_note_t held[HELD_MAX];
static uint32_t held_count, generation;
static uint32_t local_accent;

static void publish_note(int slide)
{
    if (!held_count) {
        note_request = 0;
        return;
    }
    const held_note_t *top = &held[held_count - 1u];
    uint32_t velocity = top->velocity & 127u;
    generation += NOTE_GENERATION;
    note_request = generation | ((uint32_t)top->note + 1u) | velocity << 8
                 | (top->velocity & 128u ? NOTE_ACCENT : 0u) | (slide ? NOTE_SLIDE : 0u);
}

static void remove_held(uint32_t index)
{
    --held_count;
    for (; index < held_count; ++index) held[index] = held[index + 1u];
}

static void key_on(uint16_t id, uint8_t note, uint8_t velocity, int accent)
{
    int slide = held_count && held[held_count - 1u].id != id;
    for (uint32_t i = 0; i < held_count; ++i) {
        if (held[i].id == id) {
            remove_held(i);
            break;
        }
    }
    if (held_count == HELD_MAX) remove_held(0);
    held[held_count++] = (held_note_t){id, note, (uint8_t)(velocity | (accent ? 128u : 0u))};
    publish_note(slide);
}

static void key_off(uint16_t id)
{
    for (uint32_t i = 0; i < held_count; ++i) {
        if (held[i].id == id) {
            remove_held(i);
            if (i == held_count) publish_note(1);
            return;
        }
    }
}

/* Group zero clears MIDI notes on all channels, keeping the built-in keys held. */
static void midi_release(uint32_t group)
{
    if (!held_count) return;
    uint16_t previous = held[held_count - 1u].id;
    uint32_t kept = 0;
    for (uint32_t i = 0; i < held_count; ++i) {
        uint32_t source_group = held[i].id >> 7;
        if (source_group && (!group || source_group == group)) continue;
        held[kept++] = held[i];
    }
    held_count = kept;
    if (!held_count || held[held_count - 1u].id != previous) publish_note(1);
}

typedef struct { sound_t sound; int8_t octave; uint8_t channel, reserved[2]; } settings_t;
typedef struct { uint32_t patch; int8_t octave; uint8_t channel, reserved[2]; } old_settings_t;
_Static_assert(sizeof(settings_t) == 24 && sizeof(old_settings_t) == 8, "settings payload sizes");
static const settings_t defaults = {.sound = DEFAULT_SOUND, .octave = -1};
static settings_t settings;
static uint32_t idle_ok;

static int valid_keyboard(int8_t octave, uint8_t channel)
{
    return octave >= -2 && octave <= 2 && channel <= 16u;
}

static int valid_sound(const sound_t *sound)
{
    if (sound->pulse > BASSLINE_WAVE_TABLE || sound->sync_glide > 1u
        || sound->bpm < BASSLINE_TEMPO_MIN || sound->bpm > BASSLINE_TEMPO_MAX) return 0;
    for (uint32_t i = 0; i < PAGE_COUNT * KNOBS; ++i)
        if (sound->knob[i] < controls[i].min || sound->knob[i] > controls[i].max) return 0;
    return sound->knob[LEGACY_DIST_PROGRAM] <= 4u && sound->knob[LEGACY_DIST_PRE] <= 100u
        && sound->knob[LEGACY_DIST_AMOUNT] <= 200u && sound->knob[LEGACY_DIST_POST] <= 100u;
}

static int valid_settings(const settings_t *s)
{
    return valid_keyboard(s->octave, s->channel) && valid_sound(&s->sound);
}

static void load_settings(void)
{
    if (!settings_load(&settings, sizeof settings) && valid_settings(&settings)) return;
    settings = defaults;
    old_settings_t old;
    if (settings_load(&old, sizeof old) || !valid_keyboard(old.octave, old.channel) || old.patch >> 29) return;
    for (uint32_t i = 0; i < KNOBS; ++i) settings.sound.knob[i] = (old.patch >> (7u * i)) & 127u;
    settings.sound.pulse = (uint8_t)(old.patch >> 28);
    settings.octave = old.octave;
    settings.channel = old.channel;
}

static void receive_midi(void)
{
    uint8_t status, d1, d2;
    int source;
    while ((source = midi_get(&status, &d1, &d2)) != 0) {
        uint32_t channel = status & 15u;
        if (settings.channel && channel + 1u != settings.channel) continue;
        if (d1 >= 128u || d2 >= 128u) continue;
        uint32_t group = 1u + ((uint32_t)source - 1u) * 16u + channel;
        uint16_t id = (uint16_t)(group << 7 | d1);
        uint32_t command = status & 0xf0u;
        if (command == 0x90u && d2) key_on(id, d1, d2, d2 >= MIDI_ACCENT);
        else if (command == 0x80u || command == 0x90u) key_off(id);
        else if (command == 0xb0u && (d1 == 120u || d1 == 123u)) midi_release(group);
    }
}

static void app_idle(void)
{
    if (!idle_ok) return;
    if (!groove_mode) {
        receive_midi();
    } else {
        uint8_t status, data1, data2;
        while (midi_get(&status, &data1, &data2)) {}
    }
}

static void note_label(uint32_t note)
{
    static const char *const names[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    char label[6] = "-";
    if (note < 128u) {
        const char *name = names[note % 12u];
        uint32_t i = 0;
        while (*name) label[i++] = *name++;
        if (note < 12u) label[i++] = '-';
        label[i++] = (char)('0' + (note < 12u ? 1u : note / 12u - 1u));
        label[i] = 0;
    }
    draw_text_box(0, 75, 240, &FONT_LG, label, C_WHITE, 1);
}

static void status_line(void)
{
    char line[] = "SAW   OCT -1   MIDI OMNI";
    if (settings.sound.pulse == BASSLINE_WAVE_PULSE) memcpy(line, "PULSE", 5);
    if (settings.sound.pulse == BASSLINE_WAVE_TABLE && LEZVIE_WAVE_MAX == BASSLINE_WAVE_TABLE)
        memcpy(line, "TABLE", 5);
    int32_t oct = settings.octave;
    line[10] = oct < 0 ? '-' : '+';
    line[11] = (char)('0' + (oct < 0 ? -oct : oct));
    if (settings.channel) {
        line[20] = 'C'; line[21] = 'H';
        line[22] = settings.channel < 10u ? ' ' : '1';
        line[23] = (char)('0' + settings.channel % 10u);
    }
    draw_text_box(0, 47, 240, &FONT_MD, line, C_OFF, 1);
}

static char *write_number(char *out, uint32_t value)
{
    if (value >= 100u) *out++ = (char)('0' + value / 100u);
    if (value >= 10u) *out++ = (char)('0' + value / 10u % 10u);
    *out++ = (char)('0' + value % 10u);
    *out = 0;
    return out;
}

static const char *parameter_value(uint32_t parameter, uint32_t value, char text[8])
{
    static const char *const targets[] = {"OFF", "PWM", "VCF", "VCA"};
    /* Steps per cycle (64 / rate), in the order used by bassline_set_patch(). */
    static const char *const periods[] = {
        "64", "32", "16", "8", "5 1/3", "4", "2 2/3",
        "2", "1 1/3", "1", "2/3", "1/2", "1/4"
    };
    if (parameter == LFO_TARGET) return targets[value];
    if (parameter == LFO_RATE) return periods[value];

    char *out = text;
    if (parameter == TUNE) {
        int32_t hundredths = 25 * ((int32_t)value - 48);
        if (hundredths < 0) { *out++ = '-'; hundredths = -hundredths; }
        out = write_number(out, (uint32_t)hundredths / 100u);
        *out++ = '.';
        *out++ = (char)('0' + hundredths / 10 % 10);
        *out++ = (char)('0' + hundredths % 10);
        *out = 0;
    } else {
        write_number(out, value);
    }
    return text;
}

static void page_line(uint32_t page)
{
    static const char *const pages[] = {"FILTER", "VOICE", "LFO"};
    const char *label = pages[page];
    char tempo[12] = "LFO ";
    if (page == PAGE_LFO) {
        char *end = write_number(tempo + 4, settings.sound.bpm);
        memcpy(end, " BPM", sizeof " BPM");
        label = tempo;
    }
    const char *glide = settings.sound.sync_glide ? "83 MS" : "";
    if (local_accent) glide = settings.sound.sync_glide ? "ACCENT 83 MS" : "ACCENT";
    draw_text_box(12, 104, 104, &FONT_MD, label, C_ACC, 1);
    draw_text_box(124, 104, 104, &FONT_MD, glide, C_ACC, 1);
}

static void parameter_box(uint32_t position, uint32_t parameter, const sound_t *sound)
{
    uint32_t value = sound->knob[parameter];
    uint32_t x = 12u + (position & 1u) * 112u;
    uint32_t y = 125u + (position >> 1) * 50u;
    uint32_t offset = value - controls[parameter].min;
    uint32_t range = controls[parameter].max - controls[parameter].min;
    char text[8];
    cv_begin(104, 39, C_BLACK);
    cv_rect(0, 35, 104, 3, RGB(49, 56, 49));
    cv_rect(0, 35, (int32_t)(104u * offset / range), 3, C_ACC);
    cv_blit(x, y);
    draw_text_box(x, y, 104, &FONT_MD, controls[parameter].label, C_OFF, 1);
    draw_text_box(x, y + 17u, 104, &FONT_MD, parameter_value(parameter, value, text), C_WHITE, 1);
}

static int32_t step_value(int32_t value, int32_t step, int32_t min, int32_t max)
{
    if (step > max - value) return max;
    if (step < min - value) return min;
    return value + step;
}

enum { GROOVE_BANK_VERSION = 5, STEP_HOLD_MS = 180, PATTERN_HOLD_MS = 400, STEP_DEFAULT_NOTE = 37 };
enum { SAVE_IDLE, SAVE_WAIT, SAVE_DONE, SAVE_ERROR };
enum { VIEW_HOME, VIEW_PATTERN, VIEW_TRACKS, VIEW_STEPS, VIEW_PARAMS, VIEW_RECORD, VIEW_MIX, VIEW_SEND, VIEW_PERF, VIEW_FX };
enum { PATTERN_GRID, PATTERN_MENU, PATTERN_DESTINATION, PATTERN_CLEAR, PATTERN_OVERWRITE };
enum { BTN_SHIFT = BTN_LFO, KEY_PERF_FILL = 8, KEY_PERF_ROLL = 10 };
enum { PERCENT_STEP = 5, BPM_STEP = 5 };

static const uint8_t step_keys[16] = {0, 2, 4, 6, 7, 9, 11, 12, 14, 16, 18, 19, 21, 23, 24, 26};
static const uint8_t part_keys[PART_MIX] = {1, 3, 5};
static const char *const drum_names[GROOVE_DRUMS] = {"KICK", "SN", "CLAP", "CH", "OH", "L TOM", "M TOM", "RIDE"};
static const char *const part_names[] = {"DRUMS", "ACID A", "ACID B"};
static const char *const drum_params[] = {"LEVEL %", "TUNE ST", "DECAY %", "PAN"};
static const uint8_t drum_lock_max[DRUM_LOCK_PARAMS] = {100, 24, 100, 100};
enum { PROJECT_LIST, PROJECT_CLEAR, PROJECT_UNSAVED, PROJECT_WAIT };
enum { PROJECT_OPEN, PROJECT_NEW, PROJECT_RESET };

static struct {
    uint32_t generation;
    uint8_t present, copy, patterns;
} project_catalog[PROJECT_COUNT];

static struct {
    uint8_t active, focus, mode, action, dirty, save_first, error;
} project_ui;
static struct {
    uint32_t saved_at, held_at;
    uint8_t part, view, page, drum, cursor, bass_page, accent, slide, save;
    uint8_t held_key, step_editor;
    int8_t octave;
} groove_ui = {.octave = -1};

static struct {
    groove_pattern_t previous;
    uint32_t held_at;
    uint8_t mode, held, source, destination, undo, was_occupied;  /* Held and undo store slot + 1. */
} pattern_actions;

typedef struct {
    sound_t bass[GROOVE_BASS];
    uint32_t drums[GROOVE_DRUMS];
    drum_settings_t drum[GROOVE_DRUMS];
    uint16_t notes[GROOVE_BASS][GROOVE_STEPS];
    uint8_t length, kit, sidechain, reserved;
} groove_pattern_v1_t;

typedef struct {
    uint32_t version, generation, occupied;
    uint16_t bpm, reserved;
    groove_pattern_v1_t pattern[GROOVE_PATTERNS];
} groove_bank_v1_t;

_Static_assert(sizeof(groove_bank_t) == 21460u, "Version 4 and 5 bank size");
_Static_assert(sizeof(groove_bank_t) <= SLOT_MAX, "Pattern bank must fit in one slot");
_Static_assert(sizeof(groove_bank_v1_t) == 3792u, "Legacy bank size");
_Static_assert(__builtin_offsetof(groove_pattern_t, sample) == sizeof(groove_pattern_v1_t), "Legacy pattern prefix");
enum {
    BANK_HEADER_SIZE = __builtin_offsetof(groove_bank_t, pattern),
    PATTERN_V2_SIZE = __builtin_offsetof(groove_pattern_t, mix_level),
    PATTERN_V3_FIELDS = __builtin_offsetof(groove_pattern_t, rat_send),
    PATTERN_V3_SIZE = PATTERN_V2_SIZE + 4, /* Three levels and one byte of padding. */
    BANK_V2_SIZE = BANK_HEADER_SIZE + GROOVE_PATTERNS * PATTERN_V2_SIZE,
    BANK_V3_SIZE = BANK_HEADER_SIZE + GROOVE_PATTERNS * PATTERN_V3_SIZE
};
_Static_assert(BANK_V2_SIZE == 21328u && BANK_V3_SIZE == 21392u, "Legacy bank sizes");

static int valid_bank(const groove_bank_t *bank)
{
    if (bank->version != GROOVE_BANK_VERSION || bank->occupied >> GROOVE_PATTERNS
        || bank->bpm < BASSLINE_TEMPO_MIN || bank->bpm > BASSLINE_TEMPO_MAX
        || bank->rat.distortion > 100u || bank->rat.filter > 100u || bank->rat.volume > 100u
        || bank->rat.enabled > 1u) return 0;
    for (uint32_t slot = 0; slot < GROOVE_PATTERNS; ++slot) {
        const groove_pattern_t *p = &bank->pattern[slot];
        if (!p->length || p->length > GROOVE_STEPS || p->kit >= GROOVE_KITS_MAX || p->sidechain > 100u) return 0;
        for (uint32_t part = 0; part < PART_MIX; ++part)
            if (p->mix_level[part] > MIX_LEVEL_MAX || p->rat_send[part] > MIX_LEVEL_MAX) return 0;
        for (uint32_t drum = 0; drum < GROOVE_DRUMS; ++drum) {
            const drum_settings_t *d = &p->drum[drum];
            if (d->level > 100u || d->tune > 24u || d->decay > 100u || d->pan > 100u) return 0;
            if (p->sample[drum] > GROOVE_KITS_MAX) return 0;
            for (uint32_t step = 0; step < GROOVE_STEPS; ++step)
                for (uint32_t k = 0; k < DRUM_LOCK_PARAMS; ++k)
                    if (p->lock[drum][step].value[k] > drum_lock_max[k] + 1u) return 0;
        }
        for (uint32_t bass = 0; bass < GROOVE_BASS; ++bass) {
            if (!valid_sound(&p->bass[bass])) return 0;
            for (uint32_t step = 0; step < GROOVE_STEPS; ++step) {
                uint32_t event = p->notes[bass][step], note = event & STEP_NOTE;
                if ((event && !note) || note > 128u
                    || event & ~(STEP_NOTE | STEP_ACCENT | STEP_SLIDE | STEP_DISABLED)) return 0;
                if (p->gate[bass][step] > 100u) return 0;
            }
        }
    }
    return 1;
}

static void init_bank(groove_bank_t *bank, uint32_t demo)
{
    memset(bank, 0, sizeof *bank);
    bank->version = GROOVE_BANK_VERSION;
    bank->rat = RAT_DEFAULT;
    bank->bpm = demo ? settings.sound.bpm : defaults.sound.bpm;
    static const uint8_t levels[GROOVE_DRUMS] = {100, 78, 72, 54, 60, 70, 70, 60};
    for (uint32_t slot = 0; slot < GROOVE_PATTERNS; ++slot) {
        groove_pattern_t *p = &bank->pattern[slot];
        p->length = 16;
        memset(p->mix_level, MIX_LEVEL_MAX, sizeof p->mix_level);
        p->bass[0] = demo ? settings.sound : (sound_t)DEFAULT_SOUND;
        p->bass[1] = (sound_t)DEFAULT_SOUND;
        p->bass[1].pulse = 1;
        p->bass[1].knob[CUTOFF] = 48;
        p->bass[1].knob[VOLUME] = 64;
        for (uint32_t drum = 0; drum < GROOVE_DRUMS; ++drum)
            p->drum[drum] = (drum_settings_t){levels[drum], 12, 100, 50};
    }
    if (!demo) return;
    bank->occupied = 3;
    groove_pattern_t *first = &bank->pattern[0];
    first->sidechain = 35;
    first->drums[DRUM_KICK] = 0x1111u;
    first->drums[DRUM_CLAP] = 0x1010u;
    first->drums[DRUM_CH] = 0xaaaau;
    first->drums[DRUM_OH] = 0x4444u;
    first->drums[DRUM_MID_TOM] = 0x2080u;
    first->notes[0][0] = 37u | STEP_ACCENT;
    first->notes[0][3] = 37;
    first->notes[0][4] = 44u | STEP_SLIDE;
    first->notes[0][7] = 37;
    first->notes[0][8] = 37;
    first->notes[0][11] = 49u | STEP_ACCENT;
    first->notes[0][14] = 40;
    first->notes[1][2] = 61;
    first->notes[1][6] = 56u | STEP_ACCENT;
    first->notes[1][10] = 64;
    first->notes[1][12] = 61;
    first->notes[1][13] = 56u | STEP_SLIDE;
    bank->pattern[1] = *first;
    bank->pattern[1].drums[DRUM_KICK] = 0x5111u;
    bank->pattern[1].drums[DRUM_LOW_TOM] = 0xa002u;
    bank->pattern[1].notes[0][0] = 32u | STEP_ACCENT;
    bank->pattern[1].notes[1][10] = 68u | STEP_ACCENT;
}

static uint8_t used_patterns(uint32_t bits)
{
    uint8_t count = 0;
    for (; bits; bits &= bits - 1u) ++count;
    return count;
}

static uint32_t newer_generation(uint32_t candidate, uint32_t current)
{
    uint32_t age = candidate - current;
    return age && age < (1u << 31);
}

static void catalog_bank(uint32_t project, uint32_t copy, const groove_bank_t *bank)
{
    project_catalog[project].generation = bank->generation;
    project_catalog[project].present = 1;
    project_catalog[project].copy = (uint8_t)copy;
    project_catalog[project].patterns = used_patterns(bank->occupied);
}

static void migrate_rat(groove_bank_t *bank)
{
    bank->rat = RAT_DEFAULT;
    for (uint32_t slot = 0; slot < GROOVE_PATTERNS; ++slot) {
        groove_pattern_t *p = &bank->pattern[slot];
        for (uint32_t bass = 0; bass < GROOVE_BASS; ++bass) {
            const uint8_t *knob = p->bass[bass].knob;
            if (!knob[LEGACY_DIST_PROGRAM]) continue;
            uint32_t level = (uint32_t)knob[LEGACY_DIST_PRE] * knob[LEGACY_DIST_POST];
            uint32_t part = PART_BASS1 + bass;
            if (!level) p->mix_level[part] = 0;
            else {
                uint32_t send = (level + 99u) / 100u;
                p->rat_send[part] = (uint8_t)(send > MIX_LEVEL_MAX ? MIX_LEVEL_MAX : send);
                if (bank->occupied & (1u << slot)) bank->rat.enabled = 1;
            }
        }
    }
}

static int read_bank(uint32_t project, uint32_t copy, groove_bank_t *bank)
{
    uint32_t index = project * 2u + copy;
    if (!slot_load(index, bank, sizeof *bank)) {
        /* v4 has the same layout, without disabled steps. */
        if (bank->version == 4u) bank->version = GROOVE_BANK_VERSION;
        return !valid_bank(bank);
    }
    uint32_t stride, fields;
    if (!slot_load(index, bank, BANK_V3_SIZE) && bank->version == 3u) {
        stride = PATTERN_V3_SIZE;
        fields = PATTERN_V3_FIELDS;
    } else if (!slot_load(index, bank, BANK_V2_SIZE) && bank->version == 2u) {
        stride = fields = PATTERN_V2_SIZE;
    } else return -1;

    /* Expand the packed patterns in place, moving the overlapping ranges backwards. */
    for (uint32_t slot = GROOVE_PATTERNS; slot-- > 0;) {
        const uint8_t *old = (const uint8_t *)bank + BANK_HEADER_SIZE + slot * stride;
        groove_pattern_t *pattern = &bank->pattern[slot];
        uint8_t *bytes = (uint8_t *)pattern;
        for (uint32_t i = fields; i-- > 0;) bytes[i] = old[i];
        memset(bytes + fields, 0, sizeof *pattern - fields);
        if (stride == PATTERN_V2_SIZE) memset(pattern->mix_level, MIX_LEVEL_MAX, sizeof pattern->mix_level);
    }
    bank->version = GROOVE_BANK_VERSION;
    migrate_rat(bank);
    return !valid_bank(bank);
}

static void scan_project(uint32_t project, groove_bank_t *scratch)
{
    project_catalog[project].present = 0;
    for (uint32_t copy = 0; copy < 2u; ++copy) {
        if (read_bank(project, copy, scratch)) continue;
        if (!project_catalog[project].present || newer_generation(scratch->generation, project_catalog[project].generation))
            catalog_bank(project, copy, scratch);
    }
}

static void load_legacy_project(groove_bank_t *bank, groove_bank_t *scratch)
{
    static groove_bank_v1_t legacy;
    uint32_t loaded = 0;
    for (uint32_t slot = 0; slot < 2u; ++slot) {
        if (blob_load(slot, &legacy, sizeof legacy) || legacy.version != 1u) continue;
        if (loaded && !newer_generation(legacy.generation, bank->generation)) continue;
        memset(scratch, 0, sizeof *scratch);
        scratch->version = GROOVE_BANK_VERSION;
        scratch->generation = legacy.generation;
        scratch->occupied = legacy.occupied;
        scratch->bpm = legacy.bpm;
        for (uint32_t i = 0; i < GROOVE_PATTERNS; ++i) {
            memcpy(&scratch->pattern[i], &legacy.pattern[i], sizeof legacy.pattern[i]);
            memset(scratch->pattern[i].mix_level, MIX_LEVEL_MAX, sizeof scratch->pattern[i].mix_level);
        }
        migrate_rat(scratch);
        if (!valid_bank(scratch)) continue;
        *bank = *scratch;
        loaded = 1;
    }
    if (!loaded) {
        init_bank(bank, 0);
        _Static_assert(sizeof starter_patterns <= sizeof bank->pattern, "Starter patterns fit in one project");
        bank->bpm = STARTER_BPM;
        bank->rat = starter_rat;
        bank->occupied = STARTER_OCCUPIED;
        memcpy(bank->pattern, starter_patterns, sizeof starter_patterns);
    }
}

static uint32_t project_exists(uint32_t project)
{
    return project == 0 || project_catalog[project].present;
}

static int open_saved_project(uint32_t project, groove_bank_t *bank)
{
    uint32_t copy = project_catalog[project].copy;
    if (!read_bank(project, copy, bank)) return 0;
    if (read_bank(project, copy ^ 1u, bank)) return -1;
    catalog_bank(project, copy ^ 1u, bank);
    return 0;
}

static void adopt_project(uint32_t project, const groove_bank_t *bank, uint8_t view)
{
    if (bank != &groove_edit.bank) groove_edit.bank = *bank;
    groove_edit.requested = groove_edit.playing = groove_edit.muted = 0;
    /* Preserve the serial number the audio engine has already consumed. */
    uint8_t fill_request = groove_edit.perf.fill_request;
    groove_edit.perf = (groove_performance_t){.fill_request = fill_request};
    groove_ui.part = groove_ui.page = groove_ui.drum = groove_ui.cursor = groove_ui.bass_page = 0;
    groove_ui.held_key = groove_ui.step_editor = groove_ui.accent = groove_ui.slide = 0;
    groove_ui.octave = -1;
    groove_ui.view = view;
    pattern_actions.mode = PATTERN_GRID;
    pattern_actions.held = pattern_actions.undo = 0;
    project_ui.active = project_ui.focus = (uint8_t)project;
    project_ui.dirty = 0;
    publish_groove();
}

static void load_groove(void)
{
    groove_bank_t *scratch = &groove_snapshots[groove_snapshot ^ 1u].bank;
    for (uint32_t project = 0; project < PROJECT_COUNT; ++project)
        scan_project(project, scratch);
    groove_bank_t *bank = &groove_edit.bank;
    if (!project_catalog[0].present || open_saved_project(0, bank)) {
        project_catalog[0].present = 0;
        load_legacy_project(bank, scratch);
        project_catalog[0].patterns = used_patterns(bank->occupied);
    }
    memset(&project_ui, 0, sizeof project_ui);
    adopt_project(0, bank, VIEW_HOME);
}

static int write_project(uint32_t project, groove_bank_t *bank)
{
    uint32_t previous = bank->generation;
    uint32_t next = project_catalog[project].present ? project_catalog[project].copy ^ 1u : 1u;
    ++bank->generation;
    if (!bank->generation) bank->generation = 1;
    if (slot_save(project * 2u + next, bank, sizeof *bank)) {
        bank->generation = previous;
        return -1;
    }
    catalog_bank(project, next, bank);
    return 0;
}

static int save_groove(void)
{
    int rc = write_project(project_ui.active, &groove_edit.bank);
    if (!rc) project_ui.dirty = 0;
    groove_ui.save = rc ? SAVE_ERROR : SAVE_DONE;
    groove_ui.saved_at = fm1_ms;
    return rc;
}

static int run_project_action(void)
{
    uint32_t project = project_ui.focus, action = project_ui.action;
    groove_bank_t *scratch = &groove_snapshots[groove_snapshot ^ 1u].bank;
    if (action == PROJECT_OPEN) {
        if (!project && !project_catalog[0].present) {
            /* No v2 copy has been saved for the first project. */
            groove_bank_t *legacy = &groove_edit.bank;
            load_legacy_project(legacy, scratch);
            adopt_project(0, legacy, VIEW_PATTERN);
            return 0;
        }
        if (open_saved_project(project, scratch)) return -1;
    } else {
        init_bank(scratch, 0);
        scratch->generation = project_catalog[project].present ? project_catalog[project].generation : 0;
        if (write_project(project, scratch)) return -1;
        if (action == PROJECT_RESET && project != project_ui.active) return 0;
    }
    adopt_project(project, scratch, action == PROJECT_RESET ? VIEW_HOME : VIEW_PATTERN);
    return 0;
}

static void wait_for_project(uint8_t save_first)
{
    project_ui.mode = PROJECT_WAIT;
    project_ui.save_first = save_first;
    if (groove_edit.playing) {
        groove_edit.playing = 0;
        publish_groove();
    }
}

static uint32_t project_input(int32_t select, uint32_t buttons, uint32_t *redraw)
{
    uint32_t home = buttons & (1u << BTN_HOME), seq = buttons & (1u << BTN_SEQ);
    if (project_ui.mode != PROJECT_LIST) {
        uint32_t before = project_ui.mode;
        if (home) {
            project_ui.mode = PROJECT_LIST;
            project_ui.error = 0;
        } else if (before == PROJECT_WAIT) {
            if (audio_quiet && (groove_position & 255u) == GROOVE_IDLE_STEP) {
                if (project_ui.save_first && save_groove()) project_ui.mode = PROJECT_UNSAVED;
                else {
                    groove_ui.save = SAVE_IDLE;
                    project_ui.error = run_project_action() != 0;
                    project_ui.mode = PROJECT_LIST;
                }
            }
        } else if (before == PROJECT_CLEAR && seq) wait_for_project(0);
        else if (before == PROJECT_UNSAVED) {
            if (buttons & (1u << BTN_SAVE)) wait_for_project(1);
            else if (seq) wait_for_project(0);
        }
        *redraw |= before != project_ui.mode;
        return 1;
    }
    if (select) {
        project_ui.focus = (uint8_t)step_value(project_ui.focus, select, 0, PROJECT_COUNT - 1u);
        project_ui.error = 0;
        *redraw = 1;
    }
    if (!seq && !(buttons & (1u << BTN_FX))) return 0;
    *redraw = 1;
    project_ui.error = 0;
    if (seq) {
        if (project_ui.focus == project_ui.active) groove_ui.view = VIEW_PATTERN;
        else if (groove_ui.save != SAVE_WAIT) {
            project_ui.action = project_exists(project_ui.focus) ? PROJECT_OPEN : PROJECT_NEW;
            if (project_ui.dirty) project_ui.mode = PROJECT_UNSAVED;
            else wait_for_project(0);
        }
    } else if (project_exists(project_ui.focus) && groove_ui.save != SAVE_WAIT) {
        project_ui.action = PROJECT_RESET;
        project_ui.mode = PROJECT_CLEAR;
    }
    return 1;
}

static void slot_number(char *out, uint32_t slot)
{
    ++slot;
    out[0] = (char)('0' + slot / 10u);
    out[1] = (char)('0' + slot % 10u);
}

#include "groove_screen.c"

static uint32_t edit_value(uint8_t *value, int32_t delta, int32_t min, int32_t max)
{
    uint8_t before = *value;
    *value = (uint8_t)step_value(before, delta, min, max);
    return *value != before;
}

static uint32_t edit_sound_knob(uint8_t *value, uint32_t id, int32_t delta, uint32_t fine)
{
    return edit_value(value, delta * (fine ? 1 : controls[id].step), controls[id].min, controls[id].max);
}

static void fit_groove_cursor(uint32_t length)
{
    if (groove_ui.page && length <= 16u) groove_ui.page = 0;
    uint32_t first = 16u * groove_ui.page;
    if (groove_ui.cursor < first || groove_ui.cursor >= length || groove_ui.cursor >= first + 16u)
        groove_ui.cursor = (uint8_t)first;
}

static void record_step(groove_pattern_t *pattern, uint16_t event)
{
    uint32_t bass = groove_ui.part - PART_BASS1;
    pattern->notes[bass][groove_ui.cursor] = event;
    pattern->gate[bass][groove_ui.cursor] = 0;
    if (++groove_ui.cursor >= pattern->length) groove_ui.cursor = 0;
    groove_ui.page = groove_ui.cursor / 16u;
}

static uint32_t pick_key(uint32_t down, const uint8_t *map, uint32_t count)
{
    for (uint32_t i = 0; i < count; ++i)
        if (down & (1u << map[i])) return i;
    return count;
}

static void remember_pattern(uint32_t slot)
{
    pattern_actions.previous = groove_edit.bank.pattern[slot];
    pattern_actions.was_occupied = (uint8_t)(groove_edit.bank.occupied >> slot & 1u);
    pattern_actions.undo = (uint8_t)(slot + 1u);
}

static void copy_pattern(uint32_t destination)
{
    remember_pattern(destination);
    groove_edit.bank.pattern[destination] = groove_edit.bank.pattern[pattern_actions.source];
    groove_edit.bank.occupied |= 1u << destination;
    project_ui.dirty = 1;
    if (!groove_edit.playing) groove_edit.requested = (uint8_t)destination;
    pattern_actions.mode = PATTERN_GRID;
}

static uint32_t pattern_input(uint32_t active, uint32_t buttons, uint32_t down, uint32_t keys, uint32_t *redraw)
{
    uint32_t mode = pattern_actions.mode;
    if (mode != PATTERN_GRID && (buttons & (1u << BTN_HOME))) {
        pattern_actions.mode = mode == PATTERN_CLEAR ? PATTERN_MENU
                             : mode == PATTERN_OVERWRITE ? PATTERN_DESTINATION : PATTERN_GRID;
        *redraw = 1;
        return 0;
    }

    if (mode == PATTERN_GRID) {
        if (buttons & (1u << BTN_REC)) {
            pattern_actions.held = 0;
            pattern_actions.source = (uint8_t)active;
            pattern_actions.mode = PATTERN_DESTINATION;
            *redraw = 1;
            return 0;
        }
        uint32_t selected = 0;
        if (pattern_actions.held) {
            uint32_t slot = pattern_actions.held - 1u;
            uint32_t held = 1u << step_keys[slot];
            if (fm1_ms - pattern_actions.held_at >= PATTERN_HOLD_MS) {
                pattern_actions.source = (uint8_t)slot;
                pattern_actions.held = 0;
                pattern_actions.mode = PATTERN_MENU;
                *redraw = 1;
                return 0;
            }
            if (keys & held) return 0;
            groove_edit.requested = (uint8_t)slot;
            pattern_actions.held = 0;
            selected = 1;
        }
        uint32_t slot = pick_key(down, step_keys, GROOVE_PATTERNS);
        if (slot < GROOVE_PATTERNS) {
            pattern_actions.held = (uint8_t)(slot + 1u);
            pattern_actions.held_at = fm1_ms;
        }
        return selected;
    }

    if (mode == PATTERN_MENU) {
        if (buttons & (1u << BTN_FX)) {
            pattern_actions.mode = PATTERN_DESTINATION;
            *redraw = 1;
        } else if ((buttons & (1u << BTN_EDIT)) && (groove_edit.bank.occupied & (1u << pattern_actions.source))) {
            pattern_actions.mode = PATTERN_CLEAR;
            *redraw = 1;
        } else if ((buttons & (1u << BTN_SEL)) && pattern_actions.undo) {
            uint32_t slot = pattern_actions.undo - 1u, bit = 1u << slot;
            groove_edit.bank.pattern[slot] = pattern_actions.previous;
            groove_edit.bank.occupied = (groove_edit.bank.occupied & ~bit) | (pattern_actions.was_occupied << slot);
            pattern_actions.undo = 0;
            project_ui.dirty = 1;
            pattern_actions.mode = PATTERN_GRID;
            *redraw = 1;
            return 1;
        }
        return 0;
    }

    if (mode == PATTERN_CLEAR) {
        if (!(buttons & (1u << BTN_EDIT))) return 0;
        uint32_t slot = pattern_actions.source;
        groove_pattern_t *p = &groove_edit.bank.pattern[slot];
        remember_pattern(slot);
        memset(p->drums, 0, sizeof p->drums);
        memset(p->notes, 0, sizeof p->notes);
        memset(p->gate, 0, sizeof p->gate);
        memset(p->lock, 0, sizeof p->lock);
        groove_edit.bank.occupied &= ~(1u << slot);
        project_ui.dirty = 1;
        pattern_actions.mode = PATTERN_GRID;
        *redraw = 1;
        return 1;
    }

    if (mode == PATTERN_OVERWRITE) {
        if (!(buttons & (1u << BTN_FX))) return 0;
        copy_pattern(pattern_actions.destination);
        *redraw = 1;
        return 1;
    }

    if (buttons & (1u << BTN_REC)) {
        pattern_actions.mode = PATTERN_GRID;
        *redraw = 1;
        return 0;
    }
    uint32_t slot = pick_key(down, step_keys, GROOVE_PATTERNS);
    if (slot == GROOVE_PATTERNS || slot == pattern_actions.source) return 0;
    *redraw = 1;
    if (groove_edit.bank.occupied & (1u << slot)) {
        pattern_actions.destination = (uint8_t)slot;
        pattern_actions.mode = PATTERN_OVERWRITE;
        return 0;
    }
    copy_pattern(slot);
    return 1;
}

static uint32_t pick_note(uint32_t down)
{
    for (uint32_t key = 0; key < KEY_COUNT; ++key)
        if (down & (1u << key)) return key;
    return KEY_COUNT;
}

static uint32_t toggle_step(groove_pattern_t *p)
{
    uint32_t step = groove_ui.cursor;
    if (groove_ui.part == PART_DRUMS) {
        uint32_t drum = groove_ui.drum;
        p->drums[drum] ^= 1u << step;
        if (!(p->drums[drum] & (1u << step))) p->lock[drum][step] = (drum_step_t){.value = {0}};
    } else {
        uint32_t bass = groove_ui.part - PART_BASS1;
        uint16_t *event = &p->notes[bass][step];
        if (*event) *event ^= STEP_DISABLED;
        else {
            *event = STEP_DEFAULT_NOTE;
            p->gate[bass][step] = 0;
        }
    }
    return 1;
}

static uint32_t edit_held_step(groove_pattern_t *p, const int32_t *knobs, int32_t oct, uint32_t down,
                               int32_t percent_step)
{
    uint32_t step = groove_ui.cursor;
    if (groove_ui.part == PART_DRUMS) {
        uint32_t drum = groove_ui.drum, edited = 0;
        for (uint32_t k = 0; k < DRUM_LOCK_PARAMS; ++k) {
            if (!knobs[k]) continue;
            uint32_t current = groove_drum_value(p, drum, step, k);
            int32_t delta = knobs[k] * (k == LOCK_TUNE ? 1 : percent_step);
            uint32_t next = (uint32_t)step_value((int32_t)current, delta, 0, drum_lock_max[k]);
            if (next != current || !(p->drums[drum] & (1u << step))) {
                p->lock[drum][step].value[k] = (uint8_t)(next + 1u);
                edited = 1;
            }
        }
        if (edited) p->drums[drum] |= 1u << step;
        return edited;
    }

    uint32_t bass = groove_ui.part - PART_BASS1;
    uint16_t *event = &p->notes[bass][step];
    uint32_t note = *event & STEP_NOTE, flags = *event & (STEP_ACCENT | STEP_SLIDE);
    uint32_t key = pick_note(down);
    if ((*event & STEP_DISABLED) && key == KEY_COUNT && !knobs[0]) return 0;
    if (key < KEY_COUNT) note = (uint32_t)(KEY0 + 12 * groove_ui.octave) + key + 1u;
    if (!note && knobs[0]) note = STEP_DEFAULT_NOTE;
    if (!note) return 0;
    note = (uint32_t)step_value((int32_t)note, knobs[0], 1, 128);
    note = (uint32_t)step_value((int32_t)note, oct * 12, 1, 128);
    if (knobs[1]) flags = knobs[1] > 0 ? flags | STEP_ACCENT : flags & ~STEP_ACCENT;
    if (knobs[2]) flags = knobs[2] > 0 ? flags | STEP_SLIDE : flags & ~STEP_SLIDE;
    uint16_t next = (uint16_t)(note | flags);
    uint32_t edited = *event != next;
    *event = next;
    if (knobs[3]) {
        uint8_t gate = (uint8_t)groove_gate(p, bass, step);
        if (edit_value(&gate, knobs[3] * percent_step, 1, 100)) {
            p->gate[bass][step] = gate;
            edited = 1;
        }
    }
    return edited;
}

static uint32_t edit_steps(groove_pattern_t *p, uint32_t down, uint32_t keys,
                           const int32_t *knobs, int32_t oct, int32_t percent_step, uint32_t *redraw)
{
    uint32_t edited = 0;
    uint32_t held = groove_ui.held_key ? 1u << (groove_ui.held_key - 1u) : 0u;
    if (held && !(held & keys)) {
        if (!groove_ui.step_editor && fm1_ms - groove_ui.held_at < STEP_HOLD_MS) edited = toggle_step(p);
        if (groove_ui.step_editor) *redraw = 1;
        groove_ui.held_key = groove_ui.step_editor = 0;
        held = 0;
    }
    if (!held) {
        uint32_t index = pick_key(down, step_keys, 16u);
        uint32_t step = groove_ui.page * 16u + index;
        if (index < 16u && step < p->length) {
            groove_ui.cursor = (uint8_t)step;
            held = 1u << step_keys[index];
            if (!(keys & held)) return toggle_step(p) | edited; /* A tap finished during the previous redraw. */
            groove_ui.held_key = step_keys[index] + 1u;
            groove_ui.held_at = fm1_ms;
        } else {
            if (p->length > 16u && edit_value(&groove_ui.page, oct, 0, 1)) {
                groove_ui.cursor = groove_ui.page * 16u;
                *redraw = 1;
            }
            return edited;
        }
    }

    down &= ~held;
    uint32_t gesture = groove_ui.part != PART_DRUMS && (oct || down);
    for (uint32_t k = 0; k < KNOBS; ++k) gesture |= knobs[k] != 0;
    if (!groove_ui.step_editor && (gesture || fm1_ms - groove_ui.held_at >= STEP_HOLD_MS)) {
        groove_ui.step_editor = 1;
        *redraw = 1;
    }
    return edited | edit_held_step(p, knobs, oct, down, percent_step);
}

static void groove_leds(uint32_t active, uint32_t step, const groove_pattern_t *pattern, uint32_t refresh)
{
    static uint32_t bright_drawn, dim_drawn;
    uint32_t bright = 0, dim = 0;
    uint32_t view = groove_ui.view;
    if (view == VIEW_TRACKS || view == VIEW_STEPS || view == VIEW_PARAMS) {
        bright = 1u << part_keys[groove_ui.part];
        for (uint32_t i = 0; i < PART_MIX; ++i)
            if (i != groove_ui.part) dim |= 1u << part_keys[i];
    } else if (view == VIEW_HOME || view == VIEW_MIX || view == VIEW_SEND || view == VIEW_PERF) {
        for (uint32_t i = 0; i < PART_MIX; ++i) {
            uint32_t key = 1u << part_keys[i];
            uint32_t muted = groove_edit.muted & (1u << i);
            if (view == VIEW_PERF) {
                if (!muted) bright |= key;
            } else {
                dim |= key;
                if (muted) bright |= key;
            }
        }
    }
    if (groove_ui.view == VIEW_PERF && groove_edit.playing) {
        uint32_t status = performance_status;
        dim |= (1u << KEY_PERF_FILL) | (1u << KEY_PERF_ROLL);
        if ((status & PERF_FILL_ACTIVE) || ((status & PERF_FILL_ARMED) && (fm1_ms / 125u & 1u)))
            bright |= 1u << KEY_PERF_FILL;
        if ((status & PERF_ROLL_ACTIVE) && groove_edit.perf.roll) bright |= 1u << KEY_PERF_ROLL;
    }
    for (uint32_t i = 0; i < GROOVE_PATTERNS; ++i) {
        uint32_t key = 1u << step_keys[i], at = groove_ui.page * 16u + i;
        if (groove_ui.view == VIEW_PATTERN || groove_ui.view == VIEW_PERF) {
            if (i == active || (i == groove_edit.requested && (fm1_ms / 250u & 1u))) bright |= key;
            if (groove_edit.bank.occupied & (1u << i)) dim |= key;
        } else if (groove_ui.view == VIEW_STEPS || groove_ui.view == VIEW_RECORD) {
            if (at == step || (groove_ui.step_editor && at == groove_ui.cursor)) bright |= key;
            if (at >= pattern->length) continue;
            uint32_t hit = groove_ui.part == PART_DRUMS
                ? pattern->drums[groove_ui.drum] & (1u << at)
                : groove_active_event(pattern->notes[groove_ui.part - PART_BASS1][at]);
            if (hit) dim |= key;
        }
    }
    for (uint32_t k = 0; k < KEY_COUNT; ++k) {
        if (refresh || ((bright ^ bright_drawn) >> k & 1u)) fm1_led_key(KEY_LED(k), bright >> k & 1u);
        if (refresh || ((dim ^ dim_drawn) >> k & 1u)) fm1_led_key_glow(KEY_LED(k), dim >> k & 1u);
    }
    bright_drawn = bright;
    dim_drawn = dim;
}

static uint32_t edit_performance_filters(uint32_t active, const groove_pattern_t *pattern, const int32_t *knobs,
                                         uint32_t fine, uint32_t reset)
{
    groove_performance_t *perf = &groove_edit.perf;
    if (reset) {
        uint32_t changed = perf->filter_mask != 0;
        perf->filter_mask = 0;
        return changed;
    }
    uint32_t changed = 0;
    for (uint32_t i = 0; i < KNOBS; ++i) {
        if (!knobs[i]) continue;
        uint32_t bass = i / PERF_FILTERS, filter = i % PERF_FILTERS;
        uint32_t bit = groove_perf_filter_bit(bass, filter);
        uint8_t base = pattern->bass[bass].knob[CUTOFF + filter];
        uint8_t value = groove_perf_filter(perf, pattern, active, bass, filter);
        if (edit_sound_knob(&value, CUTOFF + filter, knobs[i], fine)) {
            perf->filter[bass][filter] = value;
            if (value == base) perf->filter_mask &= (uint8_t)~bit;
            else perf->filter_mask |= (uint8_t)bit;
            changed = 1;
        }
    }
    return changed;
}

static void groove_panel(uint32_t buttons, uint32_t down, uint32_t keys, uint32_t refresh)
{
    static uint32_t drawn_slot, drawn_step, drawn_perf_status;
    static uint16_t drawn_bpm;
    static uint8_t drawn_playing, drawn_request;

    uint32_t fine = (fm1_in.buttons >> BTN_SHIFT) & 1u;
    int32_t percent_step = fine ? 1 : PERCENT_STEP;
    int32_t knobs[KNOBS];
    for (uint32_t i = 0; i < KNOBS; ++i) knobs[i] = fm1_enc_take(ENC_KNOB1 + i);
    int32_t algorithm = fm1_enc_take(ENC_ALGORITHM), select = fm1_enc_take(ENC_SELECT);
    int32_t oct = (int32_t)(buttons >> BTN_OCT_UP & 1u) - (int32_t)(buttons >> BTN_OCT_DOWN & 1u);
    fm1_enc_take(ENC_PRESETS);
    uint32_t old_view = groove_ui.view, old_part = groove_ui.part;
    uint32_t pattern_modal = old_view == VIEW_PATTERN && pattern_actions.mode != PATTERN_GRID;
    uint32_t old_muted = groove_edit.muted, changed = 0, edited = 0, redraw = refresh, sound_rows = 0, mix_rows = 0, fx_rows = 0;
    uint32_t perf_filters = 0;
    if (old_view == VIEW_HOME && project_input(select, buttons, &redraw)) {
        buttons = down = keys = 0;
        select = algorithm = oct = 0;
        memset(knobs, 0, sizeof knobs);
    }
    uint32_t position = groove_position;
    uint32_t step = position & 255u;
    uint32_t active = groove_edit.playing && step != GROOVE_IDLE_STEP ? position >> 8 : groove_edit.requested;
    if (refresh || active != drawn_slot) {
        if (groove_ui.held_key) {
            down = 0;
            memset(knobs, 0, sizeof knobs);
            oct = 0;
        }
        groove_ui.held_key = groove_ui.step_editor = 0;
    }

    if (buttons & (1u << BTN_PLAY)) {
        groove_edit.playing ^= 1u;
        changed = 1;
        if (!groove_edit.playing) {
            active = groove_edit.requested;
            step = GROOVE_IDLE_STEP;
            groove_ui.held_key = groove_ui.step_editor = 0;
        }
    }
    if (!pattern_modal) {
        if (buttons & (1u << BTN_SAVE)) { groove_ui.save = SAVE_WAIT; redraw = 1; }
        if (buttons & (1u << BTN_HOME)) groove_ui.view = VIEW_HOME;
        else if (buttons & ((1u << BTN_SEQ) | (1u << BTN_SEL))) {
            if (groove_ui.view != VIEW_RECORD || buttons & (1u << BTN_SEL)) groove_ui.view = VIEW_PATTERN;
        } else if (buttons & (1u << BTN_GLO)) {
            groove_ui.view = old_view == VIEW_MIX || old_view == VIEW_FX ? VIEW_SEND : VIEW_MIX;
        } else if ((buttons & (1u << BTN_FX)) && old_view != VIEW_RECORD) groove_ui.view = VIEW_FX;
        else if (buttons & (1u << BTN_ENV)) groove_ui.view = VIEW_PERF;
        else if (buttons & (1u << BTN_EDIT)) {
            switch (groove_ui.view) {
            case VIEW_STEPS:  groove_ui.view = VIEW_PARAMS; break;
            case VIEW_PARAMS:
            case VIEW_RECORD: groove_ui.view = VIEW_STEPS; break;
            default:          groove_ui.view = VIEW_TRACKS; break;
            }
        }
    }

    if (groove_ui.view != old_view) {
        down = 0;
        groove_ui.held_key = groove_ui.step_editor = 0;
        pattern_actions.held = 0;
        if (groove_ui.view == VIEW_HOME) {
            project_ui.focus = project_ui.active;
            project_ui.error = 0;
        }
    }
    if (groove_ui.view == VIEW_PERF) {
        for (uint32_t i = 0; i < PART_MIX; ++i) {
            if (!(down & (1u << part_keys[i]))) continue;
            groove_edit.muted ^= 1u << i;
            changed = 1;
        }
        uint32_t slot = pick_key(down, step_keys, GROOVE_PATTERNS);
        if (slot < GROOVE_PATTERNS) {
            changed |= groove_edit.requested != slot;
            groove_edit.requested = (uint8_t)slot;
            if (!groove_edit.playing) active = slot;
        }
    } else if (groove_ui.view == VIEW_HOME || groove_ui.view == VIEW_MIX || groove_ui.view == VIEW_SEND) {
        uint32_t part = pick_key(down, part_keys, PART_MIX);
        if (part == PART_MIX && groove_ui.view != VIEW_HOME) part = pick_key(down, step_keys, PART_MIX);
        if (part < PART_MIX) {
            groove_edit.muted ^= 1u << part;
            changed = 1;
        }
    }
    if (groove_ui.view == VIEW_TRACKS || groove_ui.view == VIEW_PARAMS
        || (groove_ui.view == VIEW_STEPS && !groove_ui.held_key && pick_key(down, step_keys, 16u) == 16u)) {
        uint32_t part = pick_key(down, part_keys, PART_MIX);
        if (part < PART_MIX) {
            groove_ui.part = (uint8_t)part;
            if (groove_ui.view == VIEW_TRACKS) groove_ui.view = VIEW_STEPS;
            down = 0;
        }
    }
    uint32_t bass = groove_ui.part != PART_DRUMS;
    if ((buttons & (1u << BTN_REC)) && bass && (groove_ui.view == VIEW_STEPS || groove_ui.view == VIEW_RECORD)) {
        groove_ui.view = groove_ui.view == VIEW_RECORD ? VIEW_STEPS : VIEW_RECORD;
        groove_ui.held_key = groove_ui.step_editor = 0;
        down = 0;
    }

    groove_pattern_t *p = &groove_edit.bank.pattern[active];
    groove_performance_t *perf = &groove_edit.perf;
    if (perf->filter_slot != active) {
        perf->filter_slot = (uint8_t)active;
        perf->filter_mask = 0;
        changed = 1;
    }
    fit_groove_cursor(p->length);
    if ((groove_ui.view == VIEW_PATTERN && !pattern_modal) || groove_ui.view == VIEW_MIX || groove_ui.view == VIEW_SEND) {
        uint16_t bpm = (uint16_t)step_value(groove_edit.bank.bpm, select * (fine ? 1 : BPM_STEP),
                                           BASSLINE_TEMPO_MIN, BASSLINE_TEMPO_MAX);
        if (bpm != groove_edit.bank.bpm) {
            groove_edit.bank.bpm = bpm;
            project_ui.dirty = 1;
            changed = 1;
        }
    }
    if (groove_ui.view == VIEW_PATTERN) {
        changed |= pattern_input(active, buttons, down, keys, &redraw);
        if (!pattern_modal && pattern_actions.mode == PATTERN_GRID)
            edited |= edit_value(&p->length, knobs[3], 1, GROOVE_STEPS);
    } else if (groove_ui.view == VIEW_MIX || groove_ui.view == VIEW_SEND) {
        uint32_t sends = groove_ui.view == VIEW_SEND;
        uint8_t *levels = sends ? p->rat_send : p->mix_level;
        for (uint32_t part = 0; part < PART_MIX; ++part)
            if (edit_value(&levels[part], knobs[part] * percent_step, 0, MIX_LEVEL_MAX))
                mix_rows |= 1u << part;
        if (!sends && edit_value(&p->sidechain, knobs[3] * percent_step, 0, 100)) mix_rows |= 1u << PART_MIX;
        edited |= mix_rows != 0u;
    } else if (groove_ui.view == VIEW_FX) {
        rat_settings_t *rat = &groove_edit.bank.rat;
        if (edit_value(&rat->distortion, knobs[0] * percent_step, 0, 100)) fx_rows |= 1u;
        if (edit_value(&rat->filter, knobs[1] * percent_step, 0, 100)) fx_rows |= 2u;
        if (edit_value(&rat->volume, knobs[2] * percent_step, 0, 100)) fx_rows |= 4u;
        if (edit_value(&rat->enabled, knobs[3], 0, 1)) fx_rows |= 8u;
        if (fx_rows) {
            changed = 1;
            project_ui.dirty = 1;
        }
    } else if (groove_ui.view == VIEW_PERF) {
        perf_filters = edit_performance_filters(active, p, knobs, fine,
                                                old_view == VIEW_PERF && (buttons & (1u << BTN_ENV)));
        changed |= perf_filters;
        if (groove_edit.playing && (down & (1u << KEY_PERF_FILL))) {
            perf->fill_slot = (uint8_t)active;
            ++perf->fill_request;
            changed = 1;
        }
    } else if (groove_ui.view == VIEW_RECORD) {
        if (oct) { groove_ui.octave = (int8_t)step_value(groove_ui.octave, oct, -2, 2); redraw = 1; }
        if (buttons & (1u << BTN_ARP)) { groove_ui.accent ^= 1u; redraw = 1; }
        if (buttons & (1u << BTN_FX)) { groove_ui.slide ^= 1u; redraw = 1; }
        if (buttons & (1u << BTN_SEQ)) { record_step(p, 0); edited = 1; }
        uint32_t key = pick_note(down);
        if (key < KEY_COUNT) {
            uint32_t note = (uint32_t)(KEY0 + 12 * groove_ui.octave) + key + 1u;
            record_step(p, (uint16_t)(note | (groove_ui.accent ? STEP_ACCENT : 0u)
                               | (groove_ui.slide ? STEP_SLIDE : 0u)));
            edited = 1;
        }
    } else if (groove_ui.view == VIEW_STEPS || groove_ui.view == VIEW_PARAMS) {
        if (!bass && !groove_ui.held_key) {
            redraw |= edit_value(&groove_ui.drum, select, 0, GROOVE_DRUMS - 1);
            if (algorithm) {
                uint32_t kit = groove_drum_kit(p, groove_ui.drum);
                uint32_t next = (uint32_t)step_value(kit, algorithm, 0, (int32_t)groove_kit_count() - 1);
                if (next != kit) { p->sample[groove_ui.drum] = (uint8_t)(next + 1u); edited = 1; }
            }
        }
        if (groove_ui.view == VIEW_STEPS) edited |= edit_steps(p, down, keys, knobs, oct, percent_step, &redraw);
        else if (bass) {
            sound_t *sound = &p->bass[groove_ui.part - PART_BASS1];
            redraw |= edit_value(&groove_ui.bass_page, select, 0, PAGE_COUNT - 1);
            uint32_t wave_changed = algorithm && edit_value(&sound->pulse, algorithm, 0, LEZVIE_WAVE_MAX);
            edited |= wave_changed;
            redraw |= wave_changed;
            if (oct) edited |= edit_value(&sound->sync_glide, oct, 0, 1);
            for (uint32_t i = 0; i < KNOBS; ++i) {
                uint32_t id = groove_ui.bass_page * KNOBS + i;
                if (edit_sound_knob(&sound->knob[id], id, knobs[i], fine))
                    sound_rows |= 1u << (i / 2u);
            }
            edited |= sound_rows != 0u;
        } else {
            drum_settings_t *d = &p->drum[groove_ui.drum];
            edited |= edit_value(&d->level, knobs[0] * percent_step, 0, 100);
            edited |= edit_value(&d->tune, knobs[1], 0, 24);
            edited |= edit_value(&d->decay, knobs[2] * percent_step, 0, 100);
            edited |= edit_value(&d->pan, knobs[3] * percent_step, 0, 100);
        }
    }
    if (edited) {
        project_ui.dirty = 1;
        groove_edit.bank.occupied |= 1u << active;
        if (pattern_actions.undo == active + 1u) pattern_actions.undo = 0;
    }
    uint32_t roll_key = 1u << KEY_PERF_ROLL;
    uint32_t roll = groove_ui.view == VIEW_PERF && groove_edit.playing && (keys & roll_key)
                 && (perf->roll || (down & roll_key));
    uint32_t roll_changed = perf->roll != roll;
    perf->roll = (uint8_t)roll;
    if (!groove_edit.playing) {
        active = groove_edit.requested;
        step = GROOVE_IDLE_STEP;
    }
    if (changed || edited || roll_changed) publish_groove();
    p = &groove_edit.bank.pattern[active];
    fit_groove_cursor(p->length);
    if (groove_ui.save == SAVE_WAIT && !groove_edit.playing && audio_quiet) { save_groove(); redraw = 1; }
    if (groove_ui.save >= SAVE_DONE && fm1_ms - groove_ui.saved_at >= 2000u) {
        groove_ui.save = SAVE_IDLE;
        redraw = 1;
    }

    uint32_t layout = refresh || old_view != groove_ui.view || old_part != groove_ui.part;
    uint32_t slot_changed = active != drawn_slot;
    uint32_t request_changed = groove_edit.requested != drawn_request;
    if (layout || slot_changed || request_changed || groove_edit.playing != drawn_playing
        || groove_edit.bank.bpm != drawn_bpm) {
        if (groove_ui.view != VIEW_HOME) draw_groove_transport(active);
    }
    uint32_t screen_changed = layout || redraw || (edited && !sound_rows && !mix_rows)
                           || (groove_ui.view != VIEW_HOME && (slot_changed || groove_edit.muted != old_muted))
                           || (groove_ui.view == VIEW_PATTERN && request_changed);
    if (screen_changed && groove_ui.view == VIEW_HOME) draw_projects(layout);
    else if (screen_changed) draw_groove_body(active, p);
    else if (sound_rows) draw_sound_values(p, sound_rows);
    else if (mix_rows) draw_groove_mix(p, mix_rows);
    else if (fx_rows) draw_rat_controls(fx_rows);
    else if (groove_ui.view == VIEW_PERF && perf_filters) draw_performance_filters(active, p);
    uint32_t status = performance_status;
    if (groove_ui.view == VIEW_PERF && (screen_changed || status != drawn_perf_status || roll_changed))
        draw_performance_gestures(status);
    if (screen_changed || step != drawn_step) draw_groove_playhead(step, p->length);
    drawn_slot = active;
    drawn_step = step;
    drawn_bpm = groove_edit.bank.bpm;
    drawn_playing = groove_edit.playing;
    drawn_request = groove_edit.requested;
    drawn_perf_status = status;
    groove_leds(active, step, p, refresh);
    fm1_led_key(BTN_HOME, groove_ui.view == VIEW_HOME);
    fm1_led_key(BTN_GLO, groove_ui.view == VIEW_MIX || groove_ui.view == VIEW_SEND);
    fm1_led_key(BTN_EDIT, groove_ui.view == VIEW_TRACKS || groove_ui.view == VIEW_STEPS || groove_ui.view == VIEW_PARAMS);
    fm1_led_key(BTN_SEQ, groove_ui.view == VIEW_PATTERN);
    fm1_led_key(BTN_REC, groove_ui.view == VIEW_RECORD);
    fm1_led_key(BTN_PLAY, groove_edit.playing);
    fm1_led_key(BTN_ENV, groove_ui.view == VIEW_PERF);
    fm1_led_key(BTN_SHIFT, (int)fine);
    fm1_led_key(BTN_SEL, 0);
    fm1_led_key(BTN_ARP, 0);
    fm1_led_key(BTN_FX, groove_ui.view == VIEW_FX);
    fm1_led_key(BTN_OCT_DOWN, 0);
    fm1_led_key(BTN_OCT_UP, 0);
}

static void app_main(void)
{
    static const uint8_t page_buttons[PAGE_COUNT] = {BTN_HOME, BTN_EDIT, BTN_LFO};
    uint32_t keys_before = 0, status_drawn = ~0u, page = PAGE_FILTER, page_drawn = ~0u, page_line_drawn = ~0u;
    uint32_t note_drawn = ~0u, lit_drawn = ~0u, changed_at = 0, dirty = 0;
    uint8_t knobs_drawn[KNOBS] = {0};
    uint8_t local_notes[KEY_COUNT] = {0};
    uint8_t local_channels[KEY_COUNT] = {0};
    uint32_t local_active = 0;

    load_settings();
    load_groove();
    publish_patch(&settings.sound);
#if defined(DINGHY_HOST) && defined(LEZVIE_TEST_STANDALONE)
    /* Exercise the previous single voice in the host regression without a panel shortcut. */
    lcd_fill(0, 0, 240, 240, C_BLACK);
    draw_text_box(0, 14, 240, &FONT_LG, APP_NAME, C_ACC, 1);
    draw_text_box(0, 221, 240, &FONT_MD, "v" APP_VER, C_OFF, 1);
#else
    groove_mode = 1;
    groove_panel(0, 0, 0, 1);
#endif

    for (;;) {
        platform_poll();
        uint32_t released;
        uint32_t buttons = fm1_input_edges(&released);
        uint32_t note_edges = fm1_input_note_edges();
        uint32_t keys = fm1_in.notes;
        uint32_t up = keys_before & ~keys;
        uint32_t down = keys & ~keys_before;
        keys_before = keys;
        if (groove_mode) {
            idle_ok = 1;
            app_idle();
            groove_panel(buttons, down | note_edges, keys, 0);
            idle_ok = 0;
            continue;
        }
        int32_t oct_before = settings.octave;
        uint32_t channel_before = settings.channel;
        int32_t oct_step = (int32_t)((buttons >> BTN_OCT_UP) & 1u) - (int32_t)((buttons >> BTN_OCT_DOWN) & 1u);
        settings.octave = (int8_t)step_value(settings.octave, oct_step, -2, 2);
        settings.channel = (uint8_t)step_value(settings.channel, fm1_enc_take(ENC_PRESETS), 0, 16);
        if (settings.channel != channel_before) midi_release(0);
        for (uint32_t i = 0; i < PAGE_COUNT; ++i)
            if (buttons & (1u << page_buttons[i])) page = i;
        uint32_t sound_changed = 0;
        if (buttons & (1u << BTN_FX)) {
            settings.sound.pulse = settings.sound.pulse < LEZVIE_WAVE_MAX ? settings.sound.pulse + 1 : 0;
            sound_changed = 1;
        }
        if (buttons & (1u << BTN_SEQ)) { settings.sound.sync_glide ^= 1u; sound_changed = 1; }
        if (buttons & (1u << BTN_REC)) local_accent ^= 1u;
        int32_t tempo_step = fm1_enc_take(ENC_SELECT);
        if (page == PAGE_LFO && tempo_step) {
            uint16_t bpm = (uint16_t)step_value(settings.sound.bpm, tempo_step, BASSLINE_TEMPO_MIN, BASSLINE_TEMPO_MAX);
            sound_changed |= bpm != settings.sound.bpm;
            settings.sound.bpm = bpm;
        }
        for (uint32_t i = 0; i < KNOBS; ++i) {
            uint32_t id = page * KNOBS + i;
            uint8_t value = settings.sound.knob[id];
            uint8_t next = (uint8_t)step_value(value, fm1_enc_take(ENC_KNOB1 + i), controls[id].min, controls[id].max);
            sound_changed |= value != next;
            settings.sound.knob[id] = next;
        }
        if (sound_changed) publish_patch(&settings.sound);
        if (sound_changed || settings.octave != oct_before || settings.channel != channel_before) {
            dirty = 1;
            changed_at = fm1_ms;
        }

        uint32_t base = (uint32_t)(KEY0 + 12 * settings.octave);
        uint32_t out_channel = settings.channel ? settings.channel - 1u : 0u;
        for (uint32_t k = 0; k < KEY_COUNT; ++k) {
            if ((up & local_active) >> k & 1u) {
                key_off((uint16_t)k);
                midi_send(0x80u | local_channels[k], local_notes[k], 0);
            }
        }
        local_active = (local_active & ~up) | down;
        for (uint32_t k = 0; k < KEY_COUNT; ++k) {
            if (down >> k & 1u) {
                uint32_t vel = local_accent ? 127u : 100u;
                local_notes[k] = (uint8_t)(base + k);
                local_channels[k] = (uint8_t)out_channel;
                key_on((uint16_t)k, local_notes[k], (uint8_t)vel, (int)local_accent);
                midi_send(0x90u | out_channel, local_notes[k], vel);
            }
        }
        receive_midi();

        uint32_t note = held_count ? held[held_count - 1u].note : 255u;
        uint32_t lit = note >= base && note < base + KEY_COUNT ? 1u << (note - base) : 0u;
        if (lit != lit_drawn) {
            for (uint32_t k = 0; k < KEY_COUNT; ++k) fm1_led_key(KEY_LED(k), (lit >> k) & 1u);
            lit_drawn = lit;
        }
        fm1_led_key(BTN_OCT_DOWN, settings.octave < 0);
        fm1_led_key(BTN_OCT_UP, settings.octave > 0);
        for (uint32_t i = 0; i < PAGE_COUNT; ++i) fm1_led_key(page_buttons[i], i == page);
        fm1_led_key(BTN_FX, settings.sound.pulse);
        fm1_led_key(BTN_SEQ, settings.sound.sync_glide);
        fm1_led_key(BTN_REC, local_accent);

        idle_ok = 1;
        uint32_t status = (uint32_t)(settings.octave + 2) | (uint32_t)settings.channel << 3 | (uint32_t)settings.sound.pulse << 8;
        if (status != status_drawn) { status_drawn = status; status_line(); }
        if (note != note_drawn) { note_drawn = note; note_label(note); }
        uint32_t page_status = page | local_accent << 2 | (uint32_t)settings.sound.sync_glide << 3
                             | (uint32_t)settings.sound.bpm << 4;
        if (page_status != page_line_drawn) { page_line_drawn = page_status; page_line(page); }
        for (uint32_t i = 0; i < KNOBS; ++i) {
            uint32_t id = page * KNOBS + i;
            uint8_t value = settings.sound.knob[id];
            if (page != page_drawn || value != knobs_drawn[i]) parameter_box(i, id, &settings.sound);
            knobs_drawn[i] = value;
        }
        page_drawn = page;
        idle_ok = 0;

        if (dirty && !held_count && audio_quiet && fm1_ms - changed_at > 2000u) {
            settings_save(&settings, sizeof settings);
            dirty = 0;
        }
        if (groove_ui.save == SAVE_WAIT && !held_count && audio_quiet) save_groove();
    }
}

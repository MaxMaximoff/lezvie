/* SPDX-License-Identifier: GPL-3.0-only */
/* Included by lezvie.c to use the panel state and the shared LCD canvas. */

enum { SCREEN_W = 240, BAR_H = 52, BODY_Y = 79, FOOTER_Y = 211 };
enum { DRUM_X = 49, DRUM_CELL = 11, DRUM_Y = 101, BASS_RAIL_Y = 205 };

#include "ui_colors.h"

static void cv_center_text(int32_t x, int32_t y, int32_t width, const felucca_font_t *font,
                           const char *label, uint16_t color)
{
    cv_text(x + (width - text_w(font, label)) / 2, y, font, label, color);
}

static void cv_right_text(int32_t right, int32_t y, const felucca_font_t *font,
                          const char *label, uint16_t color)
{
    cv_text(right - text_w(font, label), y, font, label, color);
}

typedef struct {
    const char *control, *action;
} control_hint_t;

enum { HINT_LEFT, HINT_CENTER, HINT_RIGHT };

static int32_t hint_width(const felucca_font_t *font, control_hint_t hint)
{
    int32_t width = hint.action ? text_w(font, hint.action) : 0;
    if (hint.control) width += text_w(font, hint.control) + text_w(font, ": ");
    return width;
}

static int32_t draw_control_hint(int32_t x, int32_t y, const felucca_font_t *font,
                                 control_hint_t hint, uint16_t ink, int align)
{
    if (align == HINT_CENTER) x -= hint_width(font, hint) / 2;
    else if (align == HINT_RIGHT) x -= hint_width(font, hint);
    if (hint.control) {
        x = cv_text(x, y, font, hint.control, UI_ACCENT_TEXT);
        x = cv_text(x, y, font, ": ", ink);
    }
    if (hint.action) x = cv_text(x, y, font, hint.action, ink);
    return x;
}

static void cv_frame(int32_t x, int32_t y, int32_t w, int32_t h, uint16_t edge, uint16_t fill)
{
    cv_rect(x, y, w, h, edge);
    cv_rect(x + 1, y + 1, w - 2, h - 2, fill);
}

static void pitch_label(char *out, uint32_t pitch)
{
    static const char *const names[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    const char *name = names[pitch % 12u];
    while (*name) *out++ = *name++;
    if (pitch < 12u) *out++ = '-';
    write_number(out, pitch < 12u ? 1u : pitch / 12u - 1u);
}

static void percent_label(char *out, uint32_t value)
{
    char *end = write_number(out, value);
    memcpy(end, "%", 2);
}

static void signed_label(char *out, int32_t value)
{
    *out++ = value < 0 ? '-' : '+';
    write_number(out, (uint32_t)(value < 0 ? -value : value));
}

static const char *sample_label(const groove_pattern_t *p, uint32_t drum)
{
    return groove_sample_name(groove_drum_kit(p, drum), drum);
}

static void draw_groove_transport(uint32_t active)
{
    static const char *const headings[] = {"HOME", "SEQ", "EDIT", "EDIT", "EDIT", "REC", "MIX", "MIX", "PERF", "FX"};
    char tempo[8];
    char *end = write_number(tempo, groove_edit.bank.bpm);
    memcpy(end, " BPM", sizeof " BPM");
    cv_begin(SCREEN_W, BAR_H, UI_BG);
    cv_text(12, 2, &FONT_LG, headings[groove_ui.view], C_WHITE);
    cv_right_text(228, 9, &FONT_MD, groove_edit.playing ? "PLAY" : "STOP",
                  groove_edit.playing ? UI_ACCENT_TEXT : UI_LABEL);
    cv_text(12, 31, &FONT_SM, "LEZVIE", UI_LABEL);
    if (active != groove_edit.requested) {
        char next[] = "NEXT P00";
        slot_number(next + 6, groove_edit.requested);
        cv_text(89, 31, &FONT_SM, next, UI_QUEUE);
    }
    cv_right_text(228, 29, &FONT_MD, tempo, C_WHITE);
    cv_rect(12, BAR_H - 2, 216, 1, UI_EDGE);
    cv_blit(0, 0);
}

static uint32_t ties_on_screen(const groove_pattern_t *p, uint32_t bass, uint32_t step)
{
    uint32_t next = step + 1u < p->length ? step + 1u : 0u;
    if (!next && groove_edit.playing && (groove_position >> 8) != groove_edit.requested) return 0;
    uint32_t note = groove_active_event(p->notes[bass][step]) & STEP_NOTE;
    return note && groove_gate(p, bass, step) == 100u
        && note == (groove_active_event(p->notes[bass][next]) & STEP_NOTE);
}

static uint32_t pattern_dialog_open(void)
{
    return pattern_actions.mode == PATTERN_MENU || pattern_actions.mode == PATTERN_CLEAR
        || pattern_actions.mode == PATTERN_OVERWRITE;
}

static void draw_groove_context(uint32_t active, const groove_pattern_t *p)
{
    cv_begin(SCREEN_W, BODY_Y - BAR_H, UI_BG);
    char pattern[] = "P00";
    slot_number(pattern + 1, active);
    if (groove_ui.view == VIEW_PATTERN) {
        char length[9];
        uint32_t steps = pattern_dialog_open() ? groove_edit.bank.pattern[pattern_actions.source].length : p->length;
        char *end = write_number(length, steps);
        memcpy(end, " STEPS", sizeof " STEPS");
        if (pattern_actions.mode == PATTERN_DESTINATION || pattern_actions.mode == PATTERN_OVERWRITE) {
            char copy[] = "COPY P00";
            slot_number(copy + 6, pattern_actions.source);
            cv_text(12, 2, &FONT_MD, copy, UI_QUEUE);
            cv_right_text(228, 3, &FONT_SM, "CHOOSE SLOT", UI_LABEL);
        } else {
            cv_text(12, 2, &FONT_MD, "PATTERNS", C_WHITE);
            cv_right_text(228, 3, &FONT_SM, length, UI_LABEL);
        }
    } else if (groove_ui.view == VIEW_FX) {
        cv_text(12, 0, &FONT_MD, "RAT", C_WHITE);
        cv_right_text(228, 3, &FONT_SM, "PROJECT EFFECT", UI_LABEL);
    } else if (groove_ui.view == VIEW_PERF) {
        uint32_t muted = groove_edit.muted & (1u << PART_DRUMS);
        cv_text(12, 0, &FONT_MD, pattern, UI_ACCENT_TEXT);
        cv_right_text(228, 3, &FONT_SM, muted ? "DRUMS MUTE" : "DRUMS ON", muted ? UI_QUEUE : UI_ACCENT_TEXT);
    } else {
        static const char *const ops[] = {"OP1", "OP2", "OP3"};
        const char *part = part_names[groove_ui.part];
        if (groove_ui.view == VIEW_TRACKS) part = "TRACKS";
        if (groove_ui.view == VIEW_MIX) part = "LEVELS";
        if (groove_ui.view == VIEW_SEND) part = "RAT SENDS";
        const char *hint = ops[groove_ui.part];
        uint16_t ink = UI_ACCENT_TEXT;
        char step[] = "STEP 00";
        if (groove_ui.view == VIEW_TRACKS || groove_ui.view == VIEW_MIX || groove_ui.view == VIEW_SEND) hint = "";
        else if (groove_ui.view == VIEW_PARAMS) {
            hint = "SOUND";
            ink = UI_LABEL;
        }
        else if (groove_ui.step_editor || groove_ui.view == VIEW_RECORD) {
            slot_number(step + 5, groove_ui.cursor);
            hint = step;
            ink = UI_LABEL;
        }
        cv_text(12, 0, &FONT_MD, pattern, UI_ACCENT_TEXT);
        cv_text(66, 0, &FONT_MD, part, C_WHITE);
        cv_right_text(228, 3, &FONT_SM, hint, ink);
    }
    cv_blit(0, BAR_H);
}

static uint16_t pattern_dim(uint16_t color)
{
    return (uint16_t)((color & 0xf79eu) >> 1);
}

static void draw_groove_slots(uint32_t active)
{
    uint32_t dim = pattern_dialog_open();
    uint32_t copying = pattern_actions.mode == PATTERN_DESTINATION || pattern_actions.mode == PATTERN_OVERWRITE;
    for (uint32_t block = 0; block < 2u; ++block) {
        cv_begin(SCREEN_W, 64, UI_BG);
        for (uint32_t j = 0; j < 8u; ++j) {
            uint32_t i = block * 8u + j;
            int32_t x = 12 + (int32_t)(55u * (j & 3u)), y = (int32_t)(32u * (j / 4u));
            uint32_t source = copying && i == pattern_actions.source;
            uint32_t now = i == active && !source;
            uint32_t next = source || (!copying && i == groove_edit.requested && !now);
            char slot[] = "00";
            slot_number(slot, i);
            uint16_t edge = now ? UI_ACCENT : next ? UI_QUEUE : UI_EDGE;
            uint16_t fill = now ? UI_ACCENT : UI_SURFACE;
            uint16_t ink = now ? UI_BG : next ? UI_QUEUE : (groove_edit.bank.occupied & (1u << i)) ? C_WHITE : UI_QUIET;
            cv_frame(x, y, 51, 28, dim ? pattern_dim(edge) : edge, dim ? pattern_dim(fill) : fill);
            cv_center_text(x, y + 4, 51, &FONT_MD, slot, dim ? pattern_dim(ink) : ink);
        }
        cv_blit(0, BODY_Y + block * 64u);
    }
    lcd_fill(0, 207, SCREEN_W, FOOTER_Y - 207u, UI_BG);
}

static void draw_pattern_action(int32_t y, const char *key, const char *label, const char *slot, uint16_t color)
{
    cv_frame(10, y, 172, 24, UI_EDGE, UI_CELL);
    cv_rect(11, y + 1, 39, 22, UI_BG);
    cv_center_text(11, y + 4, 39, &FONT_SM, key, color == UI_QUIET ? UI_ACCENT : UI_ACCENT_TEXT);
    cv_text(60, y + 3, &FONT_MD, label, color);
    if (slot) cv_right_text(174, y + 4, &FONT_SM, slot, UI_LABEL);
}

static void draw_pattern_dialog(void)
{
    if (pattern_actions.mode == PATTERN_MENU) {
        char title[] = "PATTERN P00", undo[] = "P00";
        uint32_t can_clear = groove_edit.bank.occupied & (1u << pattern_actions.source);
        slot_number(title + 9, pattern_actions.source);
        if (pattern_actions.undo) slot_number(undo + 1, pattern_actions.undo - 1u);
        cv_begin(192, 64, UI_SURFACE);
        cv_frame(0, 0, 192, 65, UI_EDGE, UI_SURFACE);
        cv_text(10, 7, &FONT_MD, title, C_WHITE);
        cv_rect(10, 27, 172, 1, UI_EDGE);
        draw_pattern_action(34, "FX", "COPY", 0, C_WHITE);
        cv_blit(24, 76);
        cv_begin(192, 64, UI_SURFACE);
        cv_frame(0, -1, 192, 65, UI_EDGE, UI_SURFACE);
        draw_pattern_action(0, "EDIT", "CLEAR", 0, can_clear ? UI_QUEUE : UI_QUIET);
        draw_pattern_action(30, "SEL", "UNDO", pattern_actions.undo ? undo : 0,
                            pattern_actions.undo ? C_WHITE : UI_QUIET);
        cv_blit(24, 140);
    } else {
        uint32_t clear = pattern_actions.mode == PATTERN_CLEAR;
        char erase[] = "CLEAR P00?", replace[] = "REPLACE P00?", from[] = "COPY FROM P00";
        slot_number(erase + 7, pattern_actions.source);
        slot_number(replace + 9, pattern_actions.destination);
        slot_number(from + 11, pattern_actions.source);
        cv_begin(192, 74, UI_SURFACE);
        cv_frame(0, 0, 192, 74, UI_QUEUE, UI_SURFACE);
        cv_text(10, 7, &FONT_MD, clear ? erase : replace, UI_QUEUE);
        cv_text(10, 29, &FONT_SM, clear ? "ALL DRUM AND BASS STEPS" : from, UI_LABEL);
        draw_pattern_action(44, clear ? "EDIT" : "FX", clear ? "CLEAR" : "REPLACE", 0, UI_QUEUE);
        cv_blit(24, 102);
    }
}

static void draw_groove_tracks(void)
{
    const uint32_t stride = 42u;
    for (uint32_t i = 0; i < PART_MIX; ++i) {
        char key[] = "OP1";
        key[2] += i;
        cv_begin(SCREEN_W, stride, UI_BG);
        cv_frame(12, 1, 216, stride - 4u, UI_EDGE, UI_SURFACE);
        cv_text(21, 5, &FONT_MD, part_names[i], C_WHITE);
        cv_right_text(219, 6, &FONT_SM, key, UI_ACCENT_TEXT);
        cv_blit(0, BODY_Y + i * stride);
    }
    lcd_fill(0, 205, SCREEN_W, FOOTER_Y - 205u, UI_BG);
}

static void draw_mix_row(uint32_t row, const char *label, uint32_t level, uint32_t muted, uint32_t toggle)
{
    const uint32_t stride = (FOOTER_Y - BODY_Y) / KNOBS;
    uint16_t color = muted || (toggle && !level) ? UI_QUIET : UI_ACCENT_TEXT;
    char knob[] = "K1", value[5];
    knob[1] += row;
    percent_label(value, level);
    cv_begin(SCREEN_W, stride, UI_BG);
    cv_frame(12, 1, 216, stride - 3u, UI_EDGE, UI_SURFACE);
    cv_text(21, 5, &FONT_SM, knob, UI_ACCENT_TEXT);
    cv_text(45, 3, &FONT_MD, label, C_WHITE);
    if (muted) cv_text(138, 5, &FONT_SM, "MUTE", UI_QUEUE);
    cv_right_text(219, 3, &FONT_MD, toggle ? (level ? "ON" : "OFF") : value, color);
    if (!toggle) {
        cv_rect(21, 24, 198, 3, UI_EDGE);
        cv_rect(21, 24, level * 198u / 100u, 3, color);
    }
    cv_blit(0, BODY_Y + row * stride);
}

static void draw_groove_mix(const groove_pattern_t *p, uint32_t rows)
{
    uint32_t sends = groove_ui.view == VIEW_SEND;
    const uint8_t *levels = sends ? p->rat_send : p->mix_level;
    for (uint32_t part = 0; part < PART_MIX; ++part)
        if (rows & (1u << part))
            draw_mix_row(part, part_names[part], levels[part], groove_edit.muted & (1u << part), 0);
    if (!(rows & (1u << PART_MIX))) return;
    if (sends) {
        uint32_t y = BODY_Y + PART_MIX * ((FOOTER_Y - BODY_Y) / KNOBS);
        lcd_fill(0, y, SCREEN_W, FOOTER_Y - y, UI_BG);
    } else draw_mix_row(PART_MIX, "SIDECHAIN", p->sidechain, 0, 0);
}

static void draw_rat_controls(uint32_t rows)
{
    const rat_settings_t *rat = &groove_edit.bank.rat;
    if (rows & 1u) draw_mix_row(0, "DISTORTION", rat->distortion, 0, 0);
    if (rows & 2u) draw_mix_row(1, "FILTER", rat->filter, 0, 0);
    if (rows & 4u) draw_mix_row(2, "VOLUME", rat->volume, 0, 0);
    if (rows & 8u) draw_mix_row(3, "RAT", rat->enabled, 0, 1);
}

static void draw_drum_grid(const groove_pattern_t *p, uint32_t first)
{
    cv_begin(SCREEN_W, DRUM_Y - BODY_Y, UI_BG);
    for (uint32_t i = 0; i < 16u && first + i < p->length; i += 4u) {
        char step[] = "00";
        slot_number(step, first + i);
        cv_text(DRUM_X + i * DRUM_CELL, 1, &FONT_SM, step, UI_LABEL);
    }
    cv_blit(0, BODY_Y);
    for (uint32_t block = 0; block < 2u; ++block) {
        cv_begin(SCREEN_W, block ? FOOTER_Y - DRUM_Y - 52u : 52u, UI_BG);
        for (uint32_t row = 0; row < 4u; ++row) {
            uint32_t drum = 4u * block + row;
            int32_t y = 13 * (int32_t)row;
            uint32_t selected = drum == groove_ui.drum;
            if (selected) {
                cv_rect(9, y, 222, 13, UI_SELECTED);
                cv_rect(9, y + 2, 2, 9, UI_ACCENT);
            }
            cv_text(13, y - 1, &FONT_SM, drum_names[drum], selected ? UI_ACCENT_TEXT : UI_LABEL);
            for (uint32_t i = 0; i < 16u && first + i < p->length; ++i) {
                uint32_t hit = p->drums[drum] & (1u << (first + i));
                int32_t x = DRUM_X + (int32_t)(i * DRUM_CELL);
                cv_rect(x + 1, y + 4, 8, 6, hit ? (selected ? UI_ACCENT : UI_LABEL) : UI_CELL);
            }
        }
        cv_blit(0, DRUM_Y + 52u * block);
    }
}

static void draw_bass_grid(const groove_pattern_t *p, uint32_t first)
{
    uint32_t bass = groove_ui.part - PART_BASS1;
    const uint16_t *notes = p->notes[bass];
    for (uint32_t block = 0; block < 2u; ++block) {
        cv_begin(SCREEN_W, 63, UI_BG);
        for (uint32_t j = 0; j < 8u; ++j) {
            uint32_t s = first + block * 8u + j;
            if (s >= p->length) break;
            uint32_t event = groove_active_event(notes[s]), note = event & STEP_NOTE;
            int32_t x = 12 + (int32_t)(55u * (j & 3u)), y = (int32_t)(31u * (j / 4u));
            char step[] = "00", pitch[6] = "-";
            slot_number(step, s);
            if (note) pitch_label(pitch, note - 1u);
            cv_rect(x, y, 51, 28, note ? UI_SELECTED : UI_CELL);
            cv_text(x + 4, y, &FONT_SM, step, note ? UI_LABEL : UI_QUIET);
            cv_text(x + 4, y + 11, &FONT_MD, pitch, note ? UI_ACCENT_TEXT : UI_QUIET);
            if (event & STEP_ACCENT) cv_text(x + 31, y + 1, &FONT_SM, "A", UI_QUEUE);
            if (event & STEP_SLIDE) cv_text(x + 42, y + 1, &FONT_SM, "S", UI_LABEL);
            if (ties_on_screen(p, bass, s)) cv_text(x + 39, y + 12, &FONT_SM, ">", UI_ACCENT_TEXT);
        }
        cv_blit(0, BODY_Y + block * 63u);
    }
}

static void param_tile(uint32_t k, int32_t y, const char *label, const char *value, const char *hint, uint16_t color)
{
    int32_t x = 12 + (int32_t)(110u * (k & 1u));
    char knob[] = "K1";
    knob[1] += k;
    cv_rect(x, y, 106, 40, UI_CELL);
    cv_text(x + 6, y + 2, &FONT_SM, knob, color == UI_LABEL ? UI_ACCENT : UI_ACCENT_TEXT);
    cv_text(x + 27, y + 2, &FONT_SM, label, UI_LABEL);
    cv_text(x + 6, y + 16, &FONT_MD, value, C_WHITE);
    if (hint) cv_right_text(x + 100, y + 18, &FONT_SM, hint, color);
}

static void draw_step_editor(const groove_pattern_t *p, uint32_t first)
{
    static const char *const drum_labels[] = {"VELOCITY", "TUNE", "DECAY", "CHANCE"};
    static const char *const bass_labels[] = {"NOTE", "ACCENT", "SLIDE IN", "GATE"};
    uint32_t drum = groove_ui.drum, step = groove_ui.cursor, is_drum = groove_ui.part == PART_DRUMS;
    uint32_t bass = is_drum ? 0u : groove_ui.part - PART_BASS1;
    uint32_t event = groove_active_event(p->notes[bass][step]);
    uint32_t tied = !is_drum && ties_on_screen(p, bass, step);
    char target[] = "TIE > 00";
    if (tied) slot_number(target + 6, step + 1u < p->length ? step + 1u : 0u);
    cv_begin(SCREEN_W, 27, UI_BG);
    for (uint32_t i = 0; i < 16u && first + i < p->length; ++i) {
        uint32_t s = first + i;
        uint32_t on = is_drum ? p->drums[drum] & (1u << s) : groove_active_event(p->notes[bass][s]);
        uint32_t next = step + 1u < p->length ? step + 1u : 0u;
        uint32_t focus = s == step || (tied && s == next);
        cv_rect(12 + i * 13u, 9, 10, 7, focus ? UI_ACCENT : on ? UI_LABEL : UI_CELL);
        if (tied && s == step && next == step + 1u && i < 15u) cv_rect(22 + i * 13u, 11, 3, 3, UI_ACCENT);
    }
    cv_blit(0, BODY_Y);
    for (uint32_t row = 0; row < 2u; ++row) {
        cv_begin(SCREEN_W, row ? 59u : 46u, UI_BG);
        for (uint32_t col = 0; col < 2u; ++col) {
            uint32_t k = row * 2u + col;
            char number[8] = "REST";
            const char *value = number, *hint = 0;
            uint16_t color = UI_ACCENT_TEXT;
            if (is_drum) {
                uint32_t n = groove_drum_value(p, drum, step, k);
                if (k == LOCK_TUNE) {
                    signed_label(number, (int32_t)n - 12);
                    hint = "ST";
                } else percent_label(number, n);
                if (!p->lock[drum][step].value[k]) color = UI_LABEL;
            } else {
                if (!k && (event & STEP_NOTE)) pitch_label(number, (event & STEP_NOTE) - 1u);
                if (!k) hint = "OCT- OCT+";
                if (k == 1u) value = event & STEP_ACCENT ? "ON" : "OFF";
                if (k == 2u) value = event & STEP_SLIDE ? "ON" : "OFF";
                if (k == 3u) {
                    percent_label(number, groove_gate(p, bass, step));
                    if (tied) hint = target;
                }
            }
            param_tile(k, 0, is_drum ? drum_labels[k] : bass_labels[k], value, hint, color);
        }
        cv_blit(0, 106u + row * 46u);
    }
}

static void draw_sound_values(const groove_pattern_t *p, uint32_t rows)
{
    uint32_t is_drum = groove_ui.part == PART_DRUMS;
    const sound_t *sound = is_drum ? 0 : &p->bass[groove_ui.part - PART_BASS1];
    const drum_settings_t *drum = &p->drum[groove_ui.drum];
    for (uint32_t row = 0; row < 2u; ++row) {
        if (!(rows & (1u << row))) continue;
        cv_begin(SCREEN_W, row ? 45u : 44u, UI_BG);
        for (uint32_t col = 0; col < 2u; ++col) {
            uint32_t k = row * 2u + col, id = groove_ui.bass_page * KNOBS + k;
            const char *label, *value;
            char number[8];
            if (sound) {
                label = controls[id].label;
                value = parameter_value(id, sound->knob[id], number);
            } else {
                label = drum_params[k];
                if (k == 0u) percent_label(number, drum->level);
                if (k == 1u) signed_label(number, (int32_t)drum->tune - 12);
                if (k == 2u) percent_label(number, drum->decay);
                if (k == 3u) signed_label(number, (int32_t)drum->pan - 50);
                value = number;
            }
            param_tile(k, 0, label, value, 0, UI_ACCENT_TEXT);
        }
        cv_blit(0, 122u + row * 44u);
    }
}

static void draw_groove_sound(const groove_pattern_t *p)
{
    static const char *const pages[] = {"FILTER", "VOICE", "LFO"};
    uint32_t is_drum = groove_ui.part == PART_DRUMS;
    const sound_t *sound = is_drum ? 0 : &p->bass[groove_ui.part - PART_BASS1];
    cv_begin(SCREEN_W, 43, UI_BG);
    if (sound) {
        for (uint32_t i = 0; i < PAGE_COUNT; ++i) {
            int32_t x = 12 + (int32_t)(55u * i);
            uint32_t selected = i == groove_ui.bass_page;
            cv_rect(x, 0, 51, 20, selected ? UI_SELECTED : UI_CELL);
            if (selected) cv_rect(x, 18, 51, 2, UI_ACCENT);
            cv_center_text(x, 1, 51, &FONT_SM, pages[i], selected ? UI_ACCENT_TEXT : UI_LABEL);
        }
        cv_text(12, 24, &FONT_SM, "WAVE", UI_LABEL);
        const char *wave = sound->pulse == BASSLINE_WAVE_PULSE ? "PULSE" : "SAW";
        if (sound->pulse == BASSLINE_WAVE_TABLE && LEZVIE_WAVE_MAX == BASSLINE_WAVE_TABLE) wave = "TABLE";
        cv_text(50, 23, &FONT_MD, wave, C_WHITE);
        cv_right_text(228, 24, &FONT_SM, "ALGORITHM", UI_ACCENT_TEXT);
    } else {
        cv_text(12, 3, &FONT_MD, drum_names[groove_ui.drum], UI_ACCENT_TEXT);
        cv_right_text(228, 4, &FONT_SM, sample_label(p, groove_ui.drum), UI_LABEL);
    }
    cv_blit(0, BODY_Y);
    draw_sound_values(p, 3u);
}

static void draw_record(const groove_pattern_t *p)
{
    uint32_t bass = groove_ui.part - PART_BASS1;
    uint32_t note = groove_active_event(p->notes[bass][groove_ui.cursor]) & STEP_NOTE;
    char pitch[6] = "REST", octave[] = "OCT +0";
    octave[4] = groove_ui.octave < 0 ? '-' : '+';
    octave[5] += groove_ui.octave < 0 ? -groove_ui.octave : groove_ui.octave;
    if (note) pitch_label(pitch, note - 1u);
    cv_begin(SCREEN_W, 60, UI_BG);
    cv_text(12, 4, &FONT_MD, octave, UI_LABEL);
    cv_text(12, 27, &FONT_LG, pitch, UI_ACCENT_TEXT);
    cv_blit(0, BODY_Y);
    cv_begin(SCREEN_W, 64, UI_BG);
    cv_text(12, 6, &FONT_MD, groove_ui.accent ? "ACCENT ON" : "ACCENT OFF", UI_LABEL);
    cv_text(125, 6, &FONT_MD, groove_ui.slide ? "SLIDE ON" : "SLIDE OFF", UI_LABEL);
    cv_blit(0, BODY_Y + 60u);
    lcd_fill(0, 203, SCREEN_W, FOOTER_Y - 203u, UI_BG);
}

static void draw_performance_filters(uint32_t active, const groove_pattern_t *p)
{
    static const char *const labels[] = {"CUTOFF", "RESO"};
    for (uint32_t filter = 0; filter < PERF_FILTERS; ++filter) {
        uint32_t top = filter ? BODY_Y + 53u : BODY_Y;
        int32_t y = filter ? 0 : 21;
        cv_begin(SCREEN_W, filter ? 169u - top : 53u, UI_BG);
        for (uint32_t bass = 0; bass < GROOVE_BASS; ++bass) {
            int32_t x = 12 + (int32_t)bass * 110;
            if (!filter) {
                uint32_t part = PART_BASS1 + bass;
                cv_text(x, 0, &FONT_MD, part_names[part], C_WHITE);
                if (groove_edit.muted & (1u << part))
                    cv_right_text(x + 106, 3, &FONT_SM, "MUTE", UI_QUEUE);
            }
            char knob[] = "K1", number[4];
            knob[1] += bass * PERF_FILTERS + filter;
            uint8_t value = groove_perf_filter(&groove_edit.perf, p, active, bass, filter);
            write_number(number, value);
            cv_rect(x, y, 106, 28, UI_CELL);
            cv_text(x + 5, y + 7, &FONT_SM, knob, UI_ACCENT_TEXT);
            cv_text(x + 25, y + 7, &FONT_SM, labels[filter], UI_LABEL);
            cv_right_text(x + 101, y + 5, &FONT_MD, number,
                          value == p->bass[bass].knob[CUTOFF + filter] ? C_WHITE : UI_ACCENT_TEXT);
        }
        cv_blit(0, top);
    }
}

static void draw_performance_gestures(uint32_t status)
{
    cv_begin(SCREEN_W, FOOTER_Y - 169u, UI_BG);
    uint32_t fill = status & (PERF_FILL_ARMED | PERF_FILL_ACTIVE);
    uint32_t roll = groove_edit.perf.roll && (status & PERF_ROLL_ACTIVE);
    cv_frame(12, 0, 106, 35, fill ? UI_QUEUE : UI_EDGE, UI_SURFACE);
    cv_frame(122, 0, 106, 35, roll ? UI_ACCENT : UI_EDGE, UI_SURFACE);
    draw_control_hint(18, 1, &FONT_MD, (control_hint_t){"OP4", "FILL"}, C_WHITE, HINT_LEFT);
    draw_control_hint(128, 1, &FONT_MD, (control_hint_t){"OP5", "ROLL"}, C_WHITE, HINT_LEFT);
    cv_text(18, 20, &FONT_SM, fill == PERF_FILL_ACTIVE ? "ACTIVE" : fill ? "ARMED" : "TAP",
            fill ? UI_QUEUE : UI_LABEL);
    cv_text(128, 20, &FONT_SM, roll ? "ACTIVE" : "HOLD", roll ? UI_ACCENT_TEXT : UI_LABEL);
    cv_blit(0, 169);
}

static void draw_groove_footer(const groove_pattern_t *p)
{
    cv_begin(SCREEN_W, 240u - FOOTER_Y, UI_BG);
    cv_rect(12, 0, 216, 1, UI_EDGE);
    control_hint_t left = {0}, right = {0};
    control_hint_t extra_left = {0}, extra_right = {0};
    switch (groove_ui.view) {
    case VIEW_PATTERN:
        left = (control_hint_t){"HOME", "BACK"};
        if (pattern_actions.mode == PATTERN_DESTINATION) right = (control_hint_t){"KEY", "COPY TO"};
        break;
    case VIEW_TRACKS:
        left = (control_hint_t){"OP1-3", "TRACK"};
        right = (control_hint_t){"SEQ", "PATTERNS"};
        break;
    case VIEW_MIX:
        left = (control_hint_t){"OP1-3", "MUTE"};
        right = (control_hint_t){"GLO", "SENDS"};
        break;
    case VIEW_SEND:
        left = (control_hint_t){"OP1-3", "MUTE"};
        right = (control_hint_t){"GLO", "LEVELS"};
        break;
    case VIEW_FX:
        right = (control_hint_t){"GLO", "SENDS"};
        break;
    case VIEW_PERF:
        left = (control_hint_t){"OP1-3", "MUTE"};
        right = (control_hint_t){"ENV", "RESET"};
        break;
    case VIEW_PARAMS:
        left = (control_hint_t){"SELECT", groove_ui.part == PART_DRUMS ? "DRUM" : "PAGE"};
        right = (control_hint_t){"EDIT", "STEPS"};
        break;
    case VIEW_RECORD:
        left = (control_hint_t){"KEYS", "NOTE"};
        extra_right = (control_hint_t){"SEQ", "REST"};
        right = (control_hint_t){"REC", "DONE"};
        break;
    case VIEW_STEPS:
        if (groove_ui.step_editor) {
            left = groove_ui.part == PART_DRUMS ? (control_hint_t){0, drum_names[groove_ui.drum]}
                                               : (control_hint_t){"TAP KEY", "NOTE"};
            right = (control_hint_t){"RELEASE STEP", "RETURN"};
        } else if (groove_ui.part == PART_DRUMS) {
            left = (control_hint_t){"ALGO", "SAMPLE"};
            right = (control_hint_t){0, sample_label(p, groove_ui.drum)};
        } else {
            if (p->length > 16u) left = (control_hint_t){"OCT", "PAGE"};
            else {
                left = (control_hint_t){"TAP", "ON-OFF"};
                extra_left = (control_hint_t){"HOLD", "STEP"};
            }
            right = (control_hint_t){"EDIT", "SOUND"};
        }
        break;
    }
    if (groove_ui.save) {
        static const char *const status[] = {"", "SAVE AFTER STOP", "PROJECT SAVED", "SAVE FAILED"};
        cv_center_text(12, 4, 216, &FONT_SM, status[groove_ui.save],
                       groove_ui.save == SAVE_ERROR ? UI_RECORD : UI_ACCENT_TEXT);
    } else if (groove_ui.view == VIEW_PATTERN && pattern_actions.mode == PATTERN_GRID) {
        draw_control_hint(12, 4, &FONT_SM, (control_hint_t){"HOLD", "MENU"}, UI_LABEL, HINT_LEFT);
        draw_control_hint(120, 4, &FONT_SM, (control_hint_t){"REC", "COPY"}, UI_TEXT, HINT_CENTER);
        draw_control_hint(228, 4, &FONT_SM, (control_hint_t){"K4", "LENGTH"}, UI_TEXT, HINT_RIGHT);
    } else {
        const int32_t gap = 9;
        int32_t end = draw_control_hint(12, 4, &FONT_SM, left, UI_LABEL, HINT_LEFT);
        if (extra_left.control) draw_control_hint(end + gap, 4, &FONT_SM, extra_left, UI_LABEL, HINT_LEFT);
        if (extra_right.control)
            draw_control_hint(228 - hint_width(&FONT_SM, right) - gap, 4, &FONT_SM, extra_right, C_WHITE, HINT_RIGHT);
        if (groove_ui.view == VIEW_PERF)
            draw_control_hint(120, 4, &FONT_SM, (control_hint_t){"WHITE", "01-16"}, C_WHITE, HINT_CENTER);
        if (groove_ui.view == VIEW_PARAMS || groove_ui.view == VIEW_MIX
            || groove_ui.view == VIEW_SEND || groove_ui.view == VIEW_FX)
            draw_control_hint(120, 4, &FONT_SM, (control_hint_t){"LFO", "FINE"}, UI_LABEL, HINT_CENTER);
        draw_control_hint(228, 4, &FONT_SM, right, groove_ui.view == VIEW_PATTERN ? UI_TEXT : C_WHITE, HINT_RIGHT);
        if (groove_ui.view == VIEW_STEPS && groove_ui.part == PART_DRUMS && !groove_ui.step_editor) {
            draw_control_hint(12, 16, &FONT_SM, (control_hint_t){"EDIT", "DRUM TRACK"}, UI_LABEL, HINT_LEFT);
            draw_control_hint(228, 16, &FONT_SM, (control_hint_t){"HOLD STEP", "EDIT"}, C_WHITE, HINT_RIGHT);
        }
    }
    cv_blit(0, FOOTER_Y);
}

static void draw_projects(uint32_t full)
{
    static uint8_t drawn_active, drawn_focus, drawn_mode, drawn_dirty;
    full |= drawn_mode != project_ui.mode;
    if (full || drawn_active != project_ui.active || drawn_dirty != project_ui.dirty) {
        char open[] = "OPEN PROJECT 00";
        slot_number(open + 13, project_ui.active);
        cv_begin(SCREEN_W, 64, UI_BG);
        cv_text(12, 8, &FONT_MD, "HOME", C_WHITE);
        cv_right_text(228, 9, &FONT_SM, "PROJECTS", UI_LABEL);
        cv_rect(12, 33, 216, 1, UI_EDGE);
        cv_text(12, 41, &FONT_SM, open, UI_LABEL);
        if (project_ui.dirty) cv_right_text(228, 41, &FONT_SM, "UNSAVED", UI_QUEUE);
        cv_blit(0, 0);
    }

    for (uint32_t project = 0; project < 4u; ++project) {
        if (!full && (drawn_focus == project_ui.focus ||
            (project != drawn_focus && project != project_ui.focus))) continue;
        cv_begin(SCREEN_W, 34, UI_BG);
        if (project < PROJECT_COUNT) {
            uint32_t focused = project_ui.focus == project, present = project_exists(project);
            char index[3] = {0};
            char count[] = "00/16 PTN";
            uint32_t patterns = project == project_ui.active ? used_patterns(groove_edit.bank.occupied)
                              : project_catalog[project].patterns;
            slot_number(index, project);
            count[0] = (char)('0' + patterns / 10u);
            count[1] = (char)('0' + patterns % 10u);
            cv_frame(12, 0, 216, 29, focused ? UI_ACCENT : UI_EDGE, focused ? UI_SELECTED : UI_CELL);
            cv_text(20, 6, &FONT_SM, index, focused ? UI_ACCENT_TEXT : UI_QUIET);
            cv_text(43, 6, &FONT_MD, present ? "PROJECT" : "EMPTY", present ? C_WHITE : UI_LABEL);
            if (present) cv_right_text(220, 6, &FONT_SM, count, UI_LABEL);
        }
        cv_blit(0, 64u + project * 34u);
    }
    drawn_active = project_ui.active;
    drawn_focus = project_ui.focus;
    drawn_mode = project_ui.mode;
    drawn_dirty = project_ui.dirty;

    cv_begin(SCREEN_W, 40, UI_BG);
    const char *status = "";
    if (project_ui.error) status = "PROJECT ACTION FAILED";
    else if (groove_ui.save == SAVE_WAIT) status = "SAVE AFTER STOP";
    else if (groove_ui.save == SAVE_DONE) status = "PROJECT SAVED";
    else if (groove_ui.save == SAVE_ERROR) status = "SAVE FAILED";
    if (*status) cv_center_text(12, 1, 216, &FONT_SM, status,
                                project_ui.error || groove_ui.save == SAVE_ERROR ? UI_RECORD : UI_ACCENT_TEXT);
    uint32_t present = project_exists(project_ui.focus);
    int32_t actions_y = *status ? 17 : 6;
    if (project_ui.mode == PROJECT_LIST && groove_ui.save != SAVE_WAIT) {
        cv_frame(12, actions_y, present ? 132 : 216, 22, UI_ACCENT, UI_SELECTED);
        draw_control_hint(present ? 78 : 120, actions_y + 2, &FONT_SM,
                          (control_hint_t){"SEQ", present ? "OPEN PROJECT" : "NEW PROJECT"}, UI_TEXT, HINT_CENTER);
        if (present) {
            cv_frame(150, actions_y, 78, 22, UI_EDGE, UI_SURFACE);
            draw_control_hint(189, actions_y + 2, &FONT_SM, (control_hint_t){"FX", "CLEAR"}, UI_LABEL, HINT_CENTER);
        }
    }
    cv_blit(0, 200);

    if (project_ui.mode != PROJECT_LIST) {
        uint32_t clear = project_ui.mode == PROJECT_CLEAR, wait = project_ui.mode == PROJECT_WAIT;
        char target[] = "PROJECT 00";
        slot_number(target + 8, project_ui.focus);
        const char *heading = clear ? "CLEAR PROJECT?" : wait ? "PLEASE WAIT" : "UNSAVED CHANGES";
        uint16_t edge = clear ? UI_RECORD : UI_QUEUE;
        cv_begin(216, 56, UI_SURFACE);
        cv_rect(0, 0, 216, 1, edge);
        cv_rect(0, 0, 1, 56, edge);
        cv_rect(215, 0, 1, 56, edge);
        cv_text(10, 5, &FONT_MD, heading, C_WHITE);
        cv_text(10, 31, &FONT_SM, clear ? target : wait ? "WAITING FOR SILENCE" :
                groove_ui.save == SAVE_ERROR ? "SAVE FAILED" : "SAVE BEFORE SWITCHING?", UI_LABEL);
        cv_blit(12, 81);
        cv_begin(216, 46, UI_SURFACE);
        cv_rect(0, 0, 1, 46, edge);
        cv_rect(215, 0, 1, 46, edge);
        cv_rect(0, 45, 216, 1, edge);
        draw_control_hint(10, 4, &FONT_SM, (control_hint_t){"HOME", "BACK"}, UI_LABEL, HINT_LEFT);
        if (!wait) draw_control_hint(206, 4, &FONT_SM,
                                     (control_hint_t){"SEQ", clear ? "CLEAR" : "DISCARD"}, edge, HINT_RIGHT);
        if (!clear && !wait)
            draw_control_hint(10, 22, &FONT_SM, (control_hint_t){"SAVE", "SAVE"}, UI_TEXT, HINT_LEFT);
        cv_blit(12, 137);
    }
}

static void draw_groove_body(uint32_t active, const groove_pattern_t *p)
{
    draw_groove_context(active, p);
    uint32_t first = groove_ui.page * 16u;
    switch (groove_ui.view) {
    case VIEW_TRACKS:  draw_groove_tracks(); break;
    case VIEW_MIX:
    case VIEW_SEND:    draw_groove_mix(p, (1u << KNOBS) - 1u); break;
    case VIEW_PERF:    draw_performance_filters(active, p); break;
    case VIEW_FX:      draw_rat_controls((1u << KNOBS) - 1u); break;
    case VIEW_PATTERN:
        draw_groove_slots(active);
        if (pattern_dialog_open()) draw_pattern_dialog();
        break;
    case VIEW_PARAMS:  draw_groove_sound(p); break;
    case VIEW_RECORD:  draw_record(p); break;
    case VIEW_STEPS:
        if (groove_ui.step_editor) draw_step_editor(p, first);
        else if (groove_ui.part == PART_DRUMS) draw_drum_grid(p, first);
        else draw_bass_grid(p, first);
        break;
    }
    draw_groove_footer(p);
}

static void draw_groove_playhead(uint32_t step, uint32_t length)
{
    if (groove_ui.view == VIEW_PATTERN) {
        uint32_t cells = length > 16u ? 32u : 16u, stride = length > 16u ? 7u : 13u;
        cv_begin(SCREEN_W, 9, UI_BG);
        for (uint32_t i = 0; i < length && i < cells; ++i)
            cv_rect(12 + i * stride, 1, stride - 2u, 4,
                    step < length && i <= step ? UI_ACCENT : UI_EDGE);
        cv_blit(0, 231);
    } else if (groove_ui.view == VIEW_STEPS && !groove_ui.step_editor) {
        uint32_t first = groove_ui.page * 16u, drum = groove_ui.part == PART_DRUMS;
        cv_begin(SCREEN_W, 4, UI_BG);
        if (step >= first && step < first + 16u && step < length)
            cv_rect(drum ? DRUM_X + (step - first) * DRUM_CELL : 12 + (step - first) * 13u,
                    1, 8, 2, UI_ACCENT);
        cv_blit(0, drum ? DRUM_Y - 4u : BASS_RAIL_Y);
    }
}

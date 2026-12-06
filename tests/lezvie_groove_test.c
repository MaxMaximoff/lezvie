/* SPDX-License-Identifier: GPL-3.0-only */
#include <assert.h>

#define main dinghy_host_main
#include "../firmware/src/lezvie.c"
#undef main

static uint32_t advance(groove_controls_t *state, uint32_t frames)
{
    int32_t audio[512];
    uint32_t position = 0, quiet;
    while (frames) {
        uint32_t n = frames < 256u ? frames : 256u;
        position = groove_render(state, audio, n, &quiet);
        frames -= n;
    }
    return position;
}

static void transport(void)
{
    groove_controls_t state = {.playing = 1, .muted = 7};
    init_bank(&state.bank, 1);
    state.bank.bpm = 123;
    state.bank.pattern[0].length = 32;
    groove_reset();
    uint32_t at = 0;
    for (uint32_t step = 0; step < 32u; ++step) {
        uint32_t boundary = ((step + 1u) * FS * 60u) / (4u * state.bank.bpm);
        if (step == 9u) state.requested = 1;
        if (step == 24u) state.requested = 2;
        assert(advance(&state, boundary - at) == GROOVE_POSITION(0, step));
        at = boundary;
    }
    assert(advance(&state, 1) == GROOVE_POSITION(2, 0));
    state.playing = 0;
    state.requested = 1;
    assert(advance(&state, 1) == GROOVE_POSITION(1, GROOVE_IDLE_STEP));
    state.playing = 1;
    assert(advance(&state, 1) == GROOVE_POSITION(1, 0));
}

enum { DUCK_START = FS / 8, AUDIO_FRAMES = DUCK_START + FS / 2 };
static int32_t dry[AUDIO_FRAMES * 2], wet[AUDIO_FRAMES * 2], kick[AUDIO_FRAMES * 2];

static void capture(groove_controls_t *state, int32_t *out)
{
    groove_reset();
    uint32_t quiet;
    groove_render(state, out, AUDIO_FRAMES, &quiet);
    assert(!quiet);
}

static void performance_audio(void)
{
    groove_controls_t state = {.playing = 1, .muted = 1u << PART_DRUMS};
    init_bank(&state.bank, 1);
    groove_pattern_t *pattern = &state.bank.pattern[0];
    memset(pattern->notes, 0, sizeof pattern->notes);
    for (uint32_t bass = 0; bass < GROOVE_BASS; ++bass)
        pattern->notes[bass][0] = (uint16_t)(37u + 12u * bass);

    for (uint32_t bass = 0; bass < GROOVE_BASS; ++bass) {
        uint32_t other = !bass;
        state.muted = (1u << PART_DRUMS) | (1u << (PART_BASS1 + other));
        state.perf.filter_mask = 0;
        capture(&state, dry);
        state.perf.filter_mask = (uint8_t)groove_perf_filter_bit(other, 0);
        capture(&state, wet);
        assert(!memcmp(dry, wet, sizeof dry));
        state.perf.filter_mask = (uint8_t)groove_perf_filter_bit(bass, 0);
        capture(&state, wet);
        assert(memcmp(dry, wet, sizeof dry));
        state.perf.filter_slot = 1;
        capture(&state, wet);
        assert(!memcmp(dry, wet, sizeof dry));
        state.perf.filter_slot = 0;
    }

    state.perf = (groove_performance_t){0};
    state.muted = (1u << PART_BASS1) | (1u << PART_BASS2);
    state.bank.bpm = 150;
    enum { STEP_FRAMES = FS / 10u, HALF_STEP = STEP_FRAMES / 2u };
    pattern->length = 8;
    memset(pattern->drums, 0, sizeof pattern->drums);
    memset(state.bank.pattern[1].drums, 0, sizeof state.bank.pattern[1].drums);
    groove_reset();
    assert(advance(&state, 1) == GROOVE_POSITION(0, 0));
    state.perf.fill_request = 1;
    state.requested = 1;
    assert(advance(&state, 4u * STEP_FRAMES - 1u) == GROOVE_POSITION(0, 3));
    assert(groove_perf_status() == PERF_FILL_ARMED);
    uint32_t quiet;
    assert(groove_render(&state, wet, 256, &quiet) == GROOVE_POSITION(0, 4));
    assert(groove_perf_status() == PERF_FILL_ACTIVE);
    memset(dry, 0, sizeof dry);
    assert(memcmp(dry, wet, 512u * sizeof wet[0]));
    assert(advance(&state, 4u * STEP_FRAMES - 256u) == GROOVE_POSITION(0, 7));
    assert(advance(&state, 1) == GROOVE_POSITION(1, 0));
    assert(groove_perf_status() == PERF_FILL_OFF);

    state.requested = 0;
    state.perf = (groove_performance_t){.roll = 1};
    groove_reset();
    groove_render(&state, wet, HALF_STEP * 2u, &quiet);
    assert(groove_perf_status() == PERF_ROLL_ACTIVE);
    groove_reset();
    groove_render(&state, dry, HALF_STEP, &quiet);
    state.perf.roll = 0;
    groove_render(&state, dry + HALF_STEP * 2u, HALF_STEP, &quiet);
    uint32_t midpoint = HALF_STEP * 2u * sizeof wet[0];
    assert(!memcmp(dry, wet, midpoint));
    assert(memcmp(dry + HALF_STEP * 2u, wet + HALF_STEP * 2u, midpoint));
    assert(advance(&state, 1) == GROOVE_POSITION(0, 1));
    assert(groove_perf_status() == PERF_FILL_OFF);

    state.muted |= 1u << PART_DRUMS;
    state.perf.roll = 1;
    state.perf.fill_request = 1;
    pattern->length = 4;
    capture(&state, wet);
    memset(dry, 0, sizeof dry);
    assert(!memcmp(dry, wet, sizeof dry));
    state.playing = 0;
    advance(&state, 1);
    assert(groove_perf_status() == PERF_FILL_OFF);
    puts("Lezvie performance audio: independent filters, one-shot fill, exact roll release and drum mute OK");
}

static void bass_steps(void)
{
    groove_controls_t state = {.playing = 1, .muted = (1u << PART_DRUMS) | (1u << PART_BASS2)};
    init_bank(&state.bank, 1);
    uint16_t *steps = state.bank.pattern[0].notes[0];
    memset(steps, 0, sizeof state.bank.pattern[0].notes[0]);
    steps[0] = 37;
    steps[1] = 44;
    capture(&state, dry);
    steps[0] |= STEP_ACCENT;
    steps[1] |= STEP_SLIDE;
    capture(&state, wet);
    uint32_t normal = 0, accented = 0, released = 0, legato = 0;
    for (uint32_t frame = 200; frame < 900; ++frame) {
        normal += (uint32_t)abs(dry[2u * frame]);
        accented += (uint32_t)abs(wet[2u * frame]);
    }
    for (uint32_t frame = DUCK_START - 500; frame < DUCK_START; ++frame) {
        released += (uint32_t)abs(dry[2u * frame]);
        legato += (uint32_t)abs(wet[2u * frame]);
    }
    printf("Bass steps: normal %u, accent %u, release %u, legato %u\n", normal, accented, released, legato);
    assert(accented > normal && legato > 1000u && released < legato / 16u);
}

static void mix_levels(void)
{
    groove_controls_t state = {.playing = 1};
    init_bank(&state.bank, 1);
    groove_pattern_t *p = &state.bank.pattern[0];
    p->sidechain = 0;
    p->notes[1][0] = 56;
    for (uint32_t part = 0; part < PART_MIX; ++part) {
        state.muted = ((1u << PART_MIX) - 1u) ^ (1u << part);
        capture(&state, dry);
        p->mix_level[part] = 50;
        capture(&state, wet);
        uint32_t level = 0;
        for (uint32_t i = 0; i < 2u * AUDIO_FRAMES; ++i) {
            assert(wet[i] == (dry[i] >> 1));
            level += (uint32_t)abs(wet[i]);
        }
        assert(level > 1000u);

        p->mix_level[part] = 0;
        capture(&state, wet);
        state.muted |= 1u << part;
        p->mix_level[part] = MIX_LEVEL_MAX;
        capture(&state, dry);
        assert(!memcmp(wet, dry, sizeof wet));
    }
}

static void rat_bus_audio(void)
{
    groove_controls_t state = {.playing = 1};
    init_bank(&state.bank, 1);
    state.bank.rat = (rat_settings_t){70, 35, 90, 1};
    groove_pattern_t *p = &state.bank.pattern[0];
    p->sidechain = 0;
    p->notes[1][0] = 56;
    p->drum[DRUM_KICK].pan = 10;
    memset(p->mix_level, 35, sizeof p->mix_level);

    for (uint32_t part = 0; part < PART_MIX; ++part) {
        state.muted = ((1u << PART_MIX) - 1u) ^ (1u << part);
        capture(&state, dry);  /* Enabled with no sends is dry. */
        p->rat_send[part] = 100;
        capture(&state, wet);
        assert(memcmp(dry, wet, sizeof dry));
        for (uint32_t i = 0; i < 2u * AUDIO_FRAMES; i += 2)
            assert(wet[i] - dry[i] == wet[i + 1] - dry[i + 1]);
        state.bank.rat.enabled = 0;
        capture(&state, wet);
        assert(!memcmp(dry, wet, sizeof dry));
        state.bank.rat.enabled = 1;
        p->mix_level[part] = 0;
        capture(&state, wet);
        for (uint32_t i = 0; i < 2u * AUDIO_FRAMES; ++i) assert(!wet[i]);
        p->mix_level[part] = 35;
        state.muted |= 1u << part;
        capture(&state, kick);
        assert(!memcmp(wet, kick, sizeof wet));
        p->rat_send[part] = 0;
    }

    /* Two bass sends on a nonlinear shared bus have intermodulation. */
    state.muted = 1u << PART_DRUMS;
    capture(&state, dry);
    p->rat_send[PART_BASS1] = 100;
    capture(&state, wet);
    p->rat_send[PART_BASS1] = 0;
    p->rat_send[PART_BASS2] = 100;
    capture(&state, kick);
    int64_t independent = 0;
    for (uint32_t i = 400; i < 6000; ++i) independent += abs(wet[i] + kick[i] - 2 * dry[i]);
    p->rat_send[PART_BASS1] = 100;
    capture(&state, wet);
    int64_t shared = 0;
    for (uint32_t i = 400; i < 6000; ++i) shared += abs(wet[i] - dry[i]);
    assert(independent > 10000 && abs((int32_t)(shared - independent)) > 1000);

    state.playing = 0;
    advance(&state, FS);
    uint32_t quiet;
    groove_render(&state, wet, 256, &quiet);
    assert(quiet);
    for (uint32_t i = 0; i < 512; ++i) assert(!wet[i]);
    puts("Lezvie RAT bus: three post-fader sends, centered return, shared clipping, bypass and tail OK");
}

static void rat_extremes(void)
{
    rat_t rat = {0};
    rat_settings_t settings = {0, 0, 100, 1};
    uint32_t random = 7;
    for (uint32_t i = 0; i < 40000; ++i) {
        if (!(i % 8000)) {
            settings.distortion = settings.distortion ? 0 : 100;
            settings.filter = settings.filter ? 0 : 100;
        }
        random = random * 1664525u + 1013904223u;
        int32_t sample = rat_process(&rat, &settings, (int32_t)(random >> 13) - 262144);
        assert(sample >= -32768 && sample <= 32767);
    }
    for (uint32_t i = 0; i < FS / 2u; ++i) rat_process(&rat, &settings, 0);
    assert(!rat.tail && !rat_process(&rat, &settings, 0));
}

static void sidechain(void)
{
    groove_controls_t state = {.playing = 1};
    init_bank(&state.bank, 1);
    groove_pattern_t *p = &state.bank.pattern[0];
    memset(p->drums, 0, sizeof p->drums);
    memset(p->notes, 0, sizeof p->notes);
    p->notes[0][0] = 37;
    p->notes[1][0] = 56;
    for (uint32_t step = 1; step <= 4; ++step) {
        p->notes[0][step] = 37 | STEP_SLIDE;
        p->notes[1][step] = 56 | STEP_SLIDE;
    }
    p->drums[DRUM_KICK] = 1u << 1;
    for (uint32_t part = PART_BASS1; part <= PART_BASS2; ++part) {
        uint32_t other = 1u << (PART_BASS1 + PART_BASS2 - part);
        state.muted = other | (1u << PART_DRUMS);
        p->sidechain = 0;
        capture(&state, dry);
        p->sidechain = 100;
        capture(&state, wet);
        assert(!memcmp(dry, wet, sizeof dry));
        state.muted = other;
        p->drum[DRUM_KICK].level = 0;
        capture(&state, wet);
        assert(!memcmp(dry, wet, sizeof dry));

        p->drum[DRUM_KICK].level = 100;
        p->mix_level[PART_DRUMS] = 0;
        capture(&state, wet);
        assert(!memcmp(dry, wet, sizeof dry));
        p->mix_level[PART_DRUMS] = MIX_LEVEL_MAX;
        capture(&state, wet);
        state.muted = (1u << PART_BASS1) | (1u << PART_BASS2);
        capture(&state, kick);
        uint32_t dry_level = 0, ducked_level = 0;
        for (uint32_t i = 2u * (DUCK_START + 40); i < 2u * (DUCK_START + 160); ++i) {
            dry_level += (uint32_t)abs(dry[i]);
            ducked_level += (uint32_t)abs(wet[i] - kick[i]);
        }
        assert(dry_level > 1000u && ducked_level < dry_level / 16u);
        for (uint32_t i = 2u * (DUCK_START + FS * 38 / 100); i < 2u * AUDIO_FRAMES; ++i)
            assert(wet[i] - kick[i] == dry[i]);

        p->sidechain = 35;
        state.muted = other;
        capture(&state, wet);
        dry_level = ducked_level = 0;
        for (uint32_t i = 2u * (DUCK_START + FS / 50); i < 2u * (DUCK_START + FS / 40); ++i) {
            dry_level += (uint32_t)abs(dry[i]);
            ducked_level += (uint32_t)abs(wet[i] - kick[i]);
        }
        assert(dry_level > 1000u && ducked_level * 100u < dry_level * 20u);

        /* At 120 BPM the offbeat comes 250 ms after the kick. */
        dry_level = ducked_level = 0;
        for (uint32_t i = 2u * (DUCK_START + FS / 4); i < 2u * (DUCK_START + FS * 11 / 40); ++i) {
            dry_level += (uint32_t)abs(dry[i]);
            ducked_level += (uint32_t)abs(wet[i] - kick[i]);
        }
        assert(dry_level > 1000u && ducked_level * 100u < dry_level * 55u);

        /* Turning the effect off mid-envelope recovers before the next kick. */
        groove_reset();
        advance(&state, DUCK_START + FS / 50);
        p->sidechain = 0;
        uint32_t quiet, start = DUCK_START + FS / 50;
        groove_render(&state, wet + 2u * start, 256, &quiet);
        for (uint32_t i = 2u * (start + 32u); i < 2u * (start + 256u); ++i)
            assert(wet[i] - kick[i] == dry[i]);
    }
}

static void gate_and_tie(void)
{
    groove_controls_t state = {.playing = 1, .muted = (1u << PART_DRUMS) | (1u << PART_BASS2)};
    init_bank(&state.bank, 1);
    groove_pattern_t *p = &state.bank.pattern[0];
    memset(p->notes, 0, sizeof p->notes);
    p->notes[0][0] = p->notes[0][1] = 37;
    p->gate[0][0] = p->gate[0][1] = 100;
    state.bank.bpm = 120;
    capture(&state, wet);

    /* A single equal-length note is the reference for a 100% same-pitch tie. */
    state.bank.bpm = 60;
    p->notes[0][1] = 0;
    capture(&state, dry);
    assert(!memcmp(wet, dry, 2u * (FS / 4u) * sizeof *wet));

    state.bank.bpm = 120;
    p->notes[0][1] = 44;
    capture(&state, wet);
    assert(memcmp(wet + 2u * DUCK_START, dry + 2u * DUCK_START, 400u * sizeof *wet));
    p->notes[0][1] = 0;
    p->gate[0][0] = 25;
    capture(&state, wet);
    p->gate[0][0] = 75;
    capture(&state, dry);
    assert(memcmp(wet + DUCK_START, dry + DUCK_START, 400u * sizeof *wet));

    p->notes[0][1] = 37 | STEP_DISABLED | STEP_ACCENT | STEP_SLIDE;
    capture(&state, wet);
    assert(!memcmp(wet, dry, sizeof wet)); /* A disabled slide leaves the preceding gate alone. */
    p->gate[0][0] = 100;
    capture(&state, wet);
    p->notes[0][1] = 0;
    capture(&state, dry);
    assert(!memcmp(wet, dry, sizeof wet)); /* A disabled note cannot receive a tie. */
}

static void drum_locks(void)
{
    groove_controls_t state = {.playing = 1};
    init_bank(&state.bank, 1);
    groove_pattern_t *p = &state.bank.pattern[0];
    memset(p->drums, 0, sizeof p->drums);
    p->drums[DRUM_KICK] = 2;
    p->sidechain = 100;
    uint8_t *lock = p->lock[DRUM_KICK][1].value;
    lock[LOCK_CHANCE] = 1; /* 0% */
    capture(&state, wet);
    p->drums[DRUM_KICK] = 0;
    capture(&state, dry);
    assert(!memcmp(dry, wet, sizeof dry));
    p->drums[DRUM_KICK] = 2;
    lock[LOCK_CHANCE] = 0;
    lock[LOCK_VELOCITY] = 1;
    capture(&state, wet);
    assert(!memcmp(dry, wet, sizeof dry));

    state.muted = (1u << PART_BASS1) | (1u << PART_BASS2);
    memset(lock, 0, DRUM_LOCK_PARAMS);
    capture(&state, dry);
    p->sample[DRUM_KICK] = 2;
    capture(&state, wet);
    assert(memcmp(dry, wet, sizeof dry) && groove_drum_kit(p, DRUM_SNARE) == 0);
    p->sample[DRUM_KICK] = 0;
    lock[LOCK_TUNE] = 17;
    lock[LOCK_DECAY] = 41;
    capture(&state, wet);
    assert(memcmp(dry, wet, sizeof dry));
}

static void starter_project_storage(void)
{
    load_groove();
    assert(valid_bank(&groove_edit.bank) && groove_edit.bank.occupied == STARTER_OCCUPIED);
    assert(groove_edit.bank.bpm == STARTER_BPM && !project_catalog[0].present);
    assert(!memcmp(&groove_edit.bank.rat, &starter_rat, sizeof starter_rat));
    for (uint32_t i = 0; i < sizeof starter_patterns / sizeof starter_patterns[0]; ++i) {
        uint32_t slot = starter_patterns[i].slot;
        assert(!memcmp(&groove_edit.bank.pattern[slot], &starter_patterns[i].pattern, sizeof(groove_pattern_t)));
    }

    groove_edit.bank.bpm = 145;
    groove_edit.bank.occupied = 1u;
    groove_edit.bank.pattern[0].drums[DRUM_KICK] = 1u;
    assert(!save_groove());
    load_groove();
    assert(project_catalog[0].present && groove_edit.bank.bpm == 145);
    assert(groove_edit.bank.occupied == 1u && groove_edit.bank.pattern[0].drums[DRUM_KICK] == 1u);

    audio_quiet = 1;
    groove_panel(1u << BTN_FX, 0, 0, 0);
    groove_panel(1u << BTN_SEQ, 0, 0, 0);
    groove_panel(0, 0, 0, 0);
    load_groove();
    assert(project_catalog[0].present && !groove_edit.bank.occupied && groove_edit.bank.bpm == 120);
    memset(host_slot, 0, sizeof host_slot);
    puts("Lezvie Project 1: starter on first boot, save and clear survive restart OK");
}

static void bank_storage(void)
{
    load_groove();
    assert(valid_bank(&groove_edit.bank));
    groove_bank_v1_t old = {.version = 1, .generation = 7, .occupied = 11, .bpm = 127};
    for (uint32_t slot = 0; slot < GROOVE_PATTERNS; ++slot)
        memcpy(&old.pattern[slot], &groove_edit.bank.pattern[slot], sizeof old.pattern[slot]);
    old.pattern[3] = old.pattern[1];
    old.pattern[3].length = 32;
    old.pattern[3].kit = 1;
    old.pattern[3].sidechain = 62;
    assert(!blob_save(0, &old, sizeof old));
    old.generation = 8;
    old.pattern[3].sidechain = 63;
    assert(!blob_save(1, &old, sizeof old));
    load_groove();

    groove_pattern_t *pattern = &groove_edit.bank.pattern[3];
    assert(groove_edit.bank.bpm == 127 && groove_edit.bank.generation == 8);
    assert(pattern->length == 32 && pattern->sidechain == 63 && groove_edit.bank.occupied == 11u);
    assert(!memcmp(pattern->notes, old.pattern[3].notes, sizeof pattern->notes));
    assert(groove_gate(pattern, 0, 0) == 75 && groove_drum_kit(pattern, DRUM_SNARE) == 1);
    for (uint32_t part = 0; part < PART_MIX; ++part) assert(pattern->mix_level[part] == MIX_LEVEL_MAX);

    pattern->gate[1][21] = 100;
    pattern->lock[DRUM_OH][21].value[LOCK_DECAY] = 88;
    pattern->sample[DRUM_OH] = 1;
    static uint8_t v2[BANK_V2_SIZE];
    for (uint32_t slot = 0; slot < GROOVE_PATTERNS; ++slot)
        groove_edit.bank.pattern[slot].notes[1][13] = (uint16_t)(slot + 1u);
    memcpy(v2, &groove_edit.bank, BANK_HEADER_SIZE);
    v2[0] = 2;
    for (uint32_t slot = 0; slot < GROOVE_PATTERNS; ++slot)
        memcpy(v2 + BANK_HEADER_SIZE + slot * PATTERN_V2_SIZE, &groove_edit.bank.pattern[slot], PATTERN_V2_SIZE);
    assert(!slot_save(0, v2, sizeof v2));
    load_groove();
    assert(project_catalog[0].copy == 0 && pattern->sidechain == 63 && pattern->sample[DRUM_OH] == 1);
    assert(pattern->lock[DRUM_OH][21].value[LOCK_DECAY] == 88 && pattern->gate[1][21] == 100);
    for (uint32_t slot = 0; slot < GROOVE_PATTERNS; ++slot) {
        const groove_pattern_t *p = &groove_edit.bank.pattern[slot];
        assert(p->notes[1][13] == slot + 1u);
        for (uint32_t part = 0; part < PART_MIX; ++part) assert(p->mix_level[part] == MIX_LEVEL_MAX);
    }

    /* v3 stored faders and a padding byte at the future first send offset. */
    static uint8_t v3[BANK_V3_SIZE];
    memcpy(v3, &groove_edit.bank, BANK_HEADER_SIZE);
    v3[0] = 3;
    pattern->mix_level[PART_DRUMS] = 85;
    pattern->bass[1].knob[LEGACY_DIST_PROGRAM] = 4;
    pattern->bass[1].knob[LEGACY_DIST_PRE] = 80;
    pattern->bass[1].knob[LEGACY_DIST_POST] = 60;
    for (uint32_t slot = 0; slot < GROOVE_PATTERNS; ++slot) {
        uint8_t *old = v3 + BANK_HEADER_SIZE + slot * PATTERN_V3_SIZE;
        memcpy(old, &groove_edit.bank.pattern[slot], PATTERN_V3_FIELDS);
        old[PATTERN_V3_FIELDS] = 255;
    }
    assert(!slot_save(0, v3, sizeof v3));
    load_groove();
    assert(pattern->mix_level[PART_DRUMS] == 85 && !pattern->rat_send[PART_DRUMS]);
    assert(pattern->rat_send[PART_BASS2] == 48 && groove_edit.bank.rat.enabled);
    assert(pattern->notes[1][13] == 4 && pattern->lock[DRUM_OH][21].value[LOCK_DECAY] == 88);
    groove_edit.bank.rat = (rat_settings_t){45, 50, 90, 1};
    pattern->rat_send[PART_DRUMS] = 33;
    pattern->mix_level[PART_BASS1] = 0;
    pattern->mix_level[PART_BASS2] = 55;
    save_groove();
    assert(groove_ui.save == SAVE_DONE && project_catalog[0].copy == 1);
    groove_edit.bank.version = 4;
    assert(!slot_save(1, &groove_edit.bank, sizeof groove_edit.bank));
    load_groove();
    assert(groove_edit.bank.version == GROOVE_BANK_VERSION && project_catalog[0].copy == 1);
    assert(groove_edit.bank.rat.enabled && pattern->notes[1][13] == 4);
    pattern->notes[1][13] |= STEP_DISABLED;
    pattern->gate[1][13] = 90;
    pattern->sample[DRUM_OH] = 3;
    pattern->sidechain = 83;
    save_groove();
    assert(groove_ui.save == SAVE_DONE && project_catalog[0].copy == 0);
    load_groove();
    assert(pattern->sidechain == 83 && pattern->gate[1][21] == 100);
    assert(pattern->sample[DRUM_OH] == 3 && groove_drum_kit(pattern, DRUM_OH) == (groove_kit_count() == 3u ? 2u : 0u));
    assert(pattern->notes[1][13] == (4u | STEP_DISABLED) && pattern->gate[1][13] == 90);
    assert(pattern->mix_level[PART_DRUMS] == 85 && pattern->mix_level[PART_BASS1] == 0);
    assert(pattern->mix_level[PART_BASS2] == 55 && pattern->rat_send[PART_DRUMS] == 33);
    assert(groove_edit.bank.rat.filter == 50 && groove_edit.bank.rat.volume == 90);
    host_slot[0][0] = 0; /* Simulate an interrupted write with no valid header. */
    load_groove();
    assert(project_catalog[0].copy == 1 && pattern->sidechain == 63 && pattern->sample[DRUM_OH] == 1);
    assert(pattern->lock[DRUM_OH][21].value[LOCK_DECAY] == 88 && pattern->gate[1][21] == 100);
    assert(pattern->mix_level[PART_DRUMS] == 85 && pattern->mix_level[PART_BASS1] == 0);
}

static void tap(uint32_t key)
{
    uint32_t mask = 1u << key;
    groove_panel(0, mask, mask, 0);
    fm1_ms += 25u;
    groove_panel(0, 0, 0, 0);
}

static void rat_panel(void)
{
    groove_edit = (groove_controls_t){0};
    init_bank(&groove_edit.bank, 0);
    adopt_project(0, &groove_edit.bank, VIEW_PATTERN);
    groove_panel(1u << BTN_FX, 0, 0, 0);
    assert(groove_ui.view == VIEW_FX);
    host_enc[ENC_KNOB1] = 2;
    host_enc[ENC_KNOB2] = -3;
    host_enc[ENC_KNOB3] = 3;
    host_enc[ENC_KNOB4] = 1;
    groove_panel(0, 0, 0, 0);
    const rat_settings_t *rat = &groove_edit.bank.rat;
    assert(rat->distortion == 45 && rat->filter == 20 && rat->volume == 95 && rat->enabled);
    assert(project_ui.dirty && !groove_edit.bank.occupied);
    groove_panel(1u << BTN_GLO, 0, 0, 0);
    assert(groove_ui.view == VIEW_SEND);
    host_enc[ENC_KNOB1] = 2;
    host_enc[ENC_KNOB2] = 12;
    host_enc[ENC_KNOB3] = 7;
    host_enc[ENC_KNOB4] = 5;
    groove_panel(0, 0, 0, 0);
    groove_pattern_t *p = &groove_edit.bank.pattern[0];
    assert(p->rat_send[PART_DRUMS] == 10 && p->rat_send[PART_BASS1] == 60 && p->rat_send[PART_BASS2] == 35);
    assert(p->mix_level[PART_BASS1] == 100 && !p->sidechain);
    tap(part_keys[PART_BASS1]);
    assert(groove_edit.muted == (1u << PART_BASS1));
    groove_panel(1u << BTN_GLO, 0, 0, 0);
    assert(groove_ui.view == VIEW_MIX);
    groove_panel(1u << BTN_GLO, 0, 0, 0);
    assert(groove_ui.view == VIEW_SEND);
}

static void performance_panel(void)
{
    groove_edit = (groove_controls_t){0};
    init_bank(&groove_edit.bank, 1);
    groove_ui.view = VIEW_HOME;
    groove_position = GROOVE_POSITION(0, GROOVE_IDLE_STEP);
    groove_pattern_t *pattern = &groove_edit.bank.pattern[0];
    groove_pattern_t saved = *pattern;
    uint32_t occupied = groove_edit.bank.occupied;
    groove_panel(1u << BTN_ENV, 0, 0, 1);
    assert(groove_ui.view == VIEW_PERF);
    uint64_t track_leds = 0;
    for (uint32_t part = 0; part < PART_MIX; ++part)
        track_leds |= UINT64_C(1) << KEY_LED(part_keys[part]);
    assert((host_leds & track_leds) == track_leds && !(host_glow & track_leds));
    for (uint32_t knob = 0; knob < KNOBS; ++knob) host_enc[ENC_KNOB1 + knob] = -1 - (int32_t)knob;
    groove_panel(0, 0, 0, 0);
    assert(groove_edit.perf.filter_mask == 15u && groove_edit.bank.occupied == occupied);
    for (uint32_t knob = 0; knob < KNOBS; ++knob) {
        uint32_t bass = knob / PERF_FILTERS, filter = knob % PERF_FILTERS;
        assert(groove_perf_filter(&groove_edit.perf, pattern, 0, bass, filter)
               == saved.bass[bass].knob[CUTOFF + filter] - 4u * (1u + knob));
    }
    fm1_in.buttons = 1u << BTN_SHIFT;
    host_enc[ENC_KNOB1] = 1;
    groove_panel(1u << BTN_SHIFT, 0, 0, 0);
    assert(groove_perf_filter(&groove_edit.perf, pattern, 0, 0, 0) == saved.bass[0].knob[CUTOFF] - 3u);
    assert(host_leds & (1u << BTN_SHIFT));
    fm1_in.buttons = 0;
    groove_panel(0, 0, 0, 0);
    assert(!(host_leds & (1u << BTN_SHIFT)));
    assert(!memcmp(pattern, &saved, sizeof saved));
    save_groove();
    groove_bank_t *stored = &groove_snapshots[groove_snapshot ^ 1u].bank;
    assert(!open_saved_project(project_ui.active, stored));
    assert(!memcmp(&stored->pattern[0], &saved, sizeof saved));

    for (uint32_t part = 0; part < PART_MIX; ++part) {
        uint64_t led = UINT64_C(1) << KEY_LED(part_keys[part]);
        tap(part_keys[part]);
        assert(groove_edit.muted == (1u << part));
        assert((host_leds & track_leds) == (track_leds & ~led) && !(host_glow & track_leds));
        groove_panel(1u << BTN_GLO, 0, 0, 0);
        assert(groove_edit.muted == (1u << part));
        assert((host_leds & track_leds) == led && (host_glow & track_leds) == track_leds);
        groove_panel(1u << BTN_ENV, 0, 0, 0);
        assert((host_leds & track_leds) == (track_leds & ~led) && !(host_glow & track_leds));
        tap(part_keys[part]);
        assert(groove_edit.muted == 0 && groove_edit.perf.filter_mask == 15u);
        assert((host_leds & track_leds) == track_leds && !(host_glow & track_leds));
    }
    tap(step_keys[15]);
    assert(groove_ui.view == VIEW_PERF && groove_edit.requested == 15 && groove_edit.perf.filter_slot == 15);
    assert(groove_edit.perf.filter_mask == 0);
    assert(host_leds & (UINT64_C(1) << KEY_LED(step_keys[15])));
    tap(step_keys[0]);
    assert(groove_edit.requested == 0 && groove_edit.perf.filter_slot == 0);
    host_enc[ENC_KNOB1] = 1;
    groove_panel(0, 0, 0, 0);
    assert(groove_edit.perf.filter_mask == 1u);
    groove_panel(1u << BTN_ENV, 0, 0, 0);
    assert(groove_edit.perf.filter_mask == 0);

    groove_reset();
    groove_panel(1u << BTN_PLAY, 0, 0, 0);
    assert((host_leds & track_leds) == track_leds && !(host_glow & track_leds));
    uint32_t cycle = (pattern->length * FS * 60u) / (4u * groove_edit.bank.bpm);
    groove_position = advance(&groove_snapshots[groove_snapshot], cycle / 2u);
    assert((groove_position >> 8) == 0);
    host_enc[ENC_KNOB1] = 10;
    groove_panel(0, 0, 0, 0);
    tap(step_keys[1]);
    assert(groove_ui.view == VIEW_PERF && groove_edit.requested == 1 && groove_edit.perf.filter_slot == 0);
    assert(groove_edit.perf.fill_request == 0 && !groove_edit.perf.roll);
    tap(step_keys[0]);
    assert(groove_edit.requested == 0);
    tap(KEY_PERF_FILL);
    assert(groove_edit.perf.fill_request == 1 && groove_edit.perf.fill_slot == 0);
    uint32_t roll_key = 1u << KEY_PERF_ROLL;
    groove_panel(0, roll_key, roll_key, 0);
    assert(groove_edit.perf.roll && groove_edit.requested == 0 && groove_edit.muted == 0);
    groove_panel(0, 0, roll_key, 0);
    assert(groove_edit.perf.roll);
    groove_panel(0, 0, 0, 0);
    assert(!groove_edit.perf.roll);
    tap(step_keys[1]);
    assert(groove_edit.requested == 1 && groove_edit.perf.filter_mask == 1u);
    groove_position = advance(&groove_snapshots[groove_snapshot], cycle - cycle / 2u);
    assert(groove_position == GROOVE_POSITION(0, pattern->length - 1u));
    groove_position = advance(&groove_snapshots[groove_snapshot], 1);
    assert(groove_position == GROOVE_POSITION(1, 0));
    groove_panel(0, 0, 0, 0);
    assert(groove_edit.perf.filter_mask == 0 && !memcmp(pattern, &saved, sizeof saved));
    puts("Lezvie performance panel: controls, shared mutes, track LEDs, OP4/OP5 and pattern queue OK");
}

static void assert_edit_track_leds(uint32_t selected)
{
    for (uint32_t part = 0; part < PART_MIX; ++part) {
        uint64_t led = UINT64_C(1) << KEY_LED(part_keys[part]);
        assert(((host_leds & led) != 0) == (part == selected));
        assert(((host_glow & led) != 0) == (part != selected));
    }
}

static void panel_navigation(void)
{
    init_bank(&groove_edit.bank, 1);
    groove_ui.save = SAVE_IDLE;
    groove_edit.requested = 0;
    groove_pattern_t *pattern = &groove_edit.bank.pattern[0];
    uint32_t kick = pattern->drums[DRUM_KICK];
    groove_panel(1u << BTN_SEQ, 0, 0, 1);
    assert(groove_ui.view == VIEW_PATTERN);
    groove_panel(1u << BTN_EDIT, 0, 0, 0);
    assert(groove_ui.view == VIEW_TRACKS);
    assert_edit_track_leds(groove_ui.part);
    tap(part_keys[0]);
    assert(groove_ui.view == VIEW_STEPS && groove_ui.part == PART_DRUMS && pattern->drums[DRUM_KICK] == kick);
    assert_edit_track_leds(PART_DRUMS);
    host_enc[ENC_SELECT] = 1;
    host_enc[ENC_ALGORITHM] = 1;
    groove_panel(0, 0, 0, 0);
    assert(groove_ui.drum == DRUM_SNARE && groove_drum_kit(pattern, DRUM_SNARE) == 1);
    if (groove_kit_count() == 3u) {
        host_enc[ENC_ALGORITHM] = 1;
        groove_panel(0, 0, 0, 0);
        assert(pattern->sample[DRUM_SNARE] == 3 && !strcmp(groove_sample_name(2, DRUM_SNARE), "909 C"));
        host_enc[ENC_ALGORITHM] = -1;
        groove_panel(0, 0, 0, 0);
        assert(groove_drum_kit(pattern, DRUM_SNARE) == 1);
    }
    assert(groove_drum_kit(pattern, DRUM_KICK) == 0 && groove_edit.bank.bpm == settings.sound.bpm);
    tap(step_keys[4]);
    assert(pattern->drums[DRUM_SNARE] == 16u);

    uint32_t held = 1u << step_keys[4];
    groove_panel(0, held, held, 0);
    host_enc[ENC_KNOB1] = -4;
    host_enc[ENC_KNOB4] = -7;
    groove_panel(0, 0, held, 0);
    assert(groove_ui.step_editor && groove_drum_value(pattern, DRUM_SNARE, 4, LOCK_VELOCITY) == 80);
    assert(groove_drum_value(pattern, DRUM_SNARE, 4, LOCK_CHANCE) == 65);
    fm1_in.buttons = 1u << BTN_SHIFT;
    host_enc[ENC_KNOB1] = -2;
    groove_panel(1u << BTN_SHIFT, 0, held, 0);
    assert(groove_drum_value(pattern, DRUM_SNARE, 4, LOCK_VELOCITY) == 78);
    fm1_in.buttons = 0;
    groove_panel(0, 0, 0, 0);
    assert(!groove_ui.step_editor && pattern->drums[DRUM_SNARE] == 16u);

    tap(part_keys[1]);
    assert(groove_ui.part == PART_BASS1);
    assert_edit_track_leds(PART_BASS1);
    uint16_t note6 = pattern->notes[0][5];
    groove_panel(0, held, held, 0);
    uint32_t sharp = 1u << 8; /* C#3; the neighboring C3 key is the held step. */
    groove_panel(0, sharp, held | sharp, 0);
    assert(groove_ui.step_editor && (pattern->notes[0][4] & STEP_NOTE) == 50u);
    host_enc[ENC_KNOB1] = -1;
    groove_panel(0, 0, held, 0);
    assert((pattern->notes[0][4] & STEP_NOTE) == 49u);
    host_enc[ENC_KNOB4] = 25;
    groove_panel(1u << BTN_OCT_UP, 0, held, 0);
    assert((pattern->notes[0][4] & STEP_NOTE) == 61u && pattern->gate[0][4] == 100u);
    host_enc[ENC_KNOB4] = -1;
    groove_panel(0, 0, held, 0);
    assert(pattern->gate[0][4] == 95u);
    fm1_in.buttons = 1u << BTN_SHIFT;
    host_enc[ENC_KNOB4] = 5;
    groove_panel(1u << BTN_SHIFT, 0, held, 0);
    assert(pattern->gate[0][4] == 100u && groove_ui.view == VIEW_STEPS);
    fm1_in.buttons = 0;
    uint32_t d3 = 1u << step_keys[5];
    groove_panel(0, d3, held | d3, 0);
    assert((pattern->notes[0][4] & STEP_NOTE) == 51u && pattern->notes[0][5] == note6);
    groove_panel(0, 0, 0, 0);
    assert((pattern->notes[0][4] & STEP_NOTE) == 51u && pattern->gate[0][4] == 100u);

    tap(step_keys[1]);
    assert(pattern->notes[0][1] == STEP_DEFAULT_NOTE);
    tap(step_keys[1]);
    assert(pattern->notes[0][1] == (STEP_DEFAULT_NOTE | STEP_DISABLED));
    uint16_t edited_note = pattern->notes[0][4] | STEP_ACCENT | STEP_SLIDE;
    pattern->notes[0][4] = edited_note;
    uint64_t step_led = UINT64_C(1) << KEY_LED(step_keys[4]);
    tap(step_keys[4]);
    assert(pattern->notes[0][4] == (edited_note | STEP_DISABLED) && !(host_glow & step_led));
    groove_panel(0, held, held, 0);
    fm1_ms += STEP_HOLD_MS;
    groove_panel(0, 0, held, 0);
    assert(groove_ui.step_editor);
    groove_panel(0, 0, 0, 0);
    assert(pattern->notes[0][4] == (edited_note | STEP_DISABLED) && !groove_ui.step_editor);
    tap(step_keys[4]);
    assert(pattern->notes[0][4] == edited_note && pattern->gate[0][4] == 100u && (host_glow & step_led));

    groove_panel(1u << BTN_EDIT, 0, 0, 0);
    assert(groove_ui.view == VIEW_PARAMS);
    assert_edit_track_leds(PART_BASS1);
    uint8_t cutoff_a = pattern->bass[0].knob[CUTOFF];
    uint8_t cutoff_b = pattern->bass[1].knob[CUTOFF];
    host_enc[ENC_KNOB1] = 1;
    groove_panel(0, 0, 0, 0);
    assert(pattern->bass[0].knob[CUTOFF] == cutoff_a + 4u && pattern->bass[1].knob[CUTOFF] == cutoff_b);
    fm1_in.buttons = 1u << BTN_SHIFT;
    host_enc[ENC_KNOB1] = -1;
    groove_panel(1u << BTN_SHIFT, 0, 0, 0);
    assert(pattern->bass[0].knob[CUTOFF] == cutoff_a + 3u && groove_ui.bass_page == PAGE_FILTER);
    fm1_in.buttons = 0;
    tap(part_keys[2]);
    host_enc[ENC_SELECT] = 2;
    host_enc[ENC_ALGORITHM] = -1;
    groove_panel(0, 0, 0, 0);
    assert(groove_ui.part == PART_BASS2 && groove_ui.view == VIEW_PARAMS && groove_ui.bass_page == PAGE_LFO);
    assert_edit_track_leds(PART_BASS2);
    assert(!pattern->bass[1].pulse);
    host_enc[ENC_KNOB1] = host_enc[ENC_KNOB2] = 1;
    groove_panel(0, 0, 0, 0);
    assert(pattern->bass[1].knob[LFO_TARGET] == BASSLINE_LFO_PWM && pattern->bass[1].knob[LFO_RATE] == 2u);
    groove_panel(1u << BTN_EDIT, 0, 0, 0);
    assert(groove_ui.view == VIEW_STEPS && groove_ui.part == PART_BASS2);
    assert_edit_track_leds(PART_BASS2);
    pattern->length = 32;
    groove_panel(1u << BTN_OCT_UP, 0, 0, 0);
    assert(groove_ui.page == 1);
    tap(step_keys[0]);
    assert(pattern->notes[1][16] == STEP_DEFAULT_NOTE);

    groove_panel(1u << BTN_GLO, 0, 0, 0);
    tap(part_keys[0]);
    assert(groove_ui.view == VIEW_MIX && groove_edit.muted == (1u << PART_DRUMS));
    host_enc[ENC_SELECT] = 1;
    host_enc[ENC_KNOB1] = -1;
    host_enc[ENC_KNOB2] = -2;
    host_enc[ENC_KNOB3] = -3;
    host_enc[ENC_KNOB4] = 2;
    groove_panel(0, 0, 0, 0);
    assert(groove_edit.bank.bpm == settings.sound.bpm + 5u && pattern->sidechain == 45u);
    assert(pattern->mix_level[PART_DRUMS] == 95 && pattern->mix_level[PART_BASS1] == 90);
    assert(pattern->mix_level[PART_BASS2] == 85);
    fm1_in.buttons = 1u << BTN_SHIFT;
    host_enc[ENC_SELECT] = host_enc[ENC_KNOB1] = host_enc[ENC_KNOB4] = -1;
    groove_panel(1u << BTN_SHIFT, 0, 0, 0);
    assert(groove_edit.bank.bpm == settings.sound.bpm + 4u && pattern->sidechain == 44u);
    assert(pattern->mix_level[PART_DRUMS] == 94);
    fm1_in.buttons = 0;
    groove_panel(1u << BTN_SEQ, 0, 0, 0);
    groove_panel(1u << BTN_PLAY, 0, 0, 0);
    groove_position = GROOVE_POSITION(0, 8);
    tap(step_keys[3]);
    assert(groove_edit.requested == 3);
    groove_panel(1u << BTN_EDIT, 0, 0, 0);
    tap(part_keys[2]);
    uint16_t queued_note = groove_edit.bank.pattern[3].notes[1][16];
    tap(step_keys[0]);
    assert(pattern->notes[1][16] == (STEP_DEFAULT_NOTE | STEP_DISABLED));
    assert(groove_edit.bank.pattern[3].notes[1][16] == queued_note);
    groove_panel(1u << BTN_SEQ, 0, 0, 0);
    groove_panel(1u << BTN_REC, 0, 0, 0);
    assert(pattern_actions.mode == PATTERN_DESTINATION && pattern_actions.source == 0);
    groove_position = GROOVE_POSITION(3, 0);
    tap(step_keys[5]);
    assert(pattern_actions.mode == PATTERN_GRID && groove_edit.requested == 3 && groove_edit.playing);
    assert(groove_edit.bank.occupied & (1u << 5));
    assert(!memcmp(pattern, &groove_edit.bank.pattern[5], sizeof *pattern));
    puts("Lezvie panel: pattern queue, EDIT track LEDs, held step, quick pitch, sound, mix and live copy OK");
}

static void hold_pattern(uint32_t slot)
{
    uint32_t key = 1u << step_keys[slot];
    groove_panel(0, key, key, 0);
    fm1_ms += PATTERN_HOLD_MS;
    groove_panel(0, 0, key, 0);
    groove_panel(0, 0, 0, 0);
    assert(pattern_actions.mode == PATTERN_MENU && pattern_actions.source == slot);
}

static void pattern_commands(void)
{
    init_bank(&groove_edit.bank, 1);
    memset(&pattern_actions, 0, sizeof pattern_actions);
    groove_ui.save = SAVE_IDLE;
    groove_edit.playing = 0;
    groove_edit.requested = 0;
    groove_panel(1u << BTN_SEQ, 0, 0, 1);
    groove_panel(1u << BTN_PLAY, 0, 0, 0);
    groove_position = GROOVE_POSITION(0, 8);

    groove_pattern_t *target = &groove_edit.bank.pattern[1];
    target->length = 23;
    target->notes[1][19] = 57u | STEP_SLIDE;
    target->gate[1][19] = 80;
    target->lock[DRUM_KICK][0].value[LOCK_DECAY] = 33;
    target->sample[DRUM_KICK] = 2;
    groove_pattern_t original = *target;
    uint32_t key = 1u << step_keys[1];
    groove_panel(0, key, key, 0);
    fm1_ms += PATTERN_HOLD_MS - 1u;
    groove_panel(0, 0, key, 0);
    assert(pattern_actions.mode == PATTERN_GRID && groove_edit.requested == 0);
    ++fm1_ms;
    groove_panel(0, 0, key, 0);
    groove_panel(0, 0, 0, 0);
    assert(pattern_actions.mode == PATTERN_MENU && groove_edit.requested == 0 && groove_edit.playing);

    groove_panel(1u << BTN_SEL, 0, 0, 0);
    assert(pattern_actions.mode == PATTERN_MENU);
    groove_panel(1u << BTN_EDIT, 0, 0, 0);
    assert(pattern_actions.mode == PATTERN_CLEAR && !memcmp(target, &original, sizeof original));
    groove_panel(1u << BTN_HOME, 0, 0, 0);
    assert(pattern_actions.mode == PATTERN_MENU && !memcmp(target, &original, sizeof original));
    groove_panel(1u << BTN_EDIT, 0, 0, 0);
    groove_panel(1u << BTN_EDIT, 0, 0, 0);
    assert(pattern_actions.mode == PATTERN_GRID && !(groove_edit.bank.occupied & 2u));
    groove_pattern_t empty = original;
    memset(empty.drums, 0, sizeof empty.drums);
    memset(empty.notes, 0, sizeof empty.notes);
    memset(empty.gate, 0, sizeof empty.gate);
    memset(empty.lock, 0, sizeof empty.lock);
    assert(!memcmp(target, &empty, sizeof empty));
    assert(!memcmp(&groove_snapshots[groove_snapshot].bank.pattern[1], &empty, sizeof empty));
    hold_pattern(5);
    groove_panel(1u << BTN_SEL, 0, 0, 0);
    assert(pattern_actions.mode == PATTERN_GRID && !pattern_actions.undo);
    assert(!memcmp(target, &original, sizeof original) && (groove_edit.bank.occupied & 2u));

    hold_pattern(0);
    groove_panel(1u << BTN_FX, 0, 0, 0);
    tap(step_keys[0]);
    assert(pattern_actions.mode == PATTERN_DESTINATION && !pattern_actions.undo);
    tap(step_keys[1]);
    assert(pattern_actions.mode == PATTERN_OVERWRITE && !memcmp(target, &original, sizeof original));
    groove_panel(1u << BTN_HOME, 0, 0, 0);
    assert(pattern_actions.mode == PATTERN_DESTINATION && !memcmp(target, &original, sizeof original));
    tap(step_keys[1]);
    groove_panel(1u << BTN_FX, 0, 0, 0);
    assert(pattern_actions.mode == PATTERN_GRID && groove_edit.requested == 0);
    assert(!memcmp(target, &groove_edit.bank.pattern[0], sizeof original));
    hold_pattern(0);
    groove_panel(1u << BTN_SEL, 0, 0, 0);
    assert(!memcmp(target, &original, sizeof original));

    groove_panel(1u << BTN_PLAY, 0, 0, 0);
    hold_pattern(1);
    groove_panel(1u << BTN_FX, 0, 0, 0);
    tap(step_keys[5]);
    assert(groove_edit.requested == 5 && (groove_edit.bank.occupied & (1u << 5)));
    hold_pattern(5);
    groove_panel(1u << BTN_SEL, 0, 0, 0);
    assert(!(groove_edit.bank.occupied & (1u << 5)));

    tap(step_keys[1]);
    hold_pattern(1);
    groove_panel(1u << BTN_EDIT, 0, 0, 0);
    groove_panel(1u << BTN_EDIT, 0, 0, 0);
    host_enc[ENC_KNOB4] = 1;
    groove_panel(0, 0, 0, 0);
    assert(!pattern_actions.undo && target->length == 24u && !target->notes[1][19]);
    puts("Lezvie pattern actions: hold, clear/copy confirmation, restore and later edit OK");
}

static void move_project(int32_t delta)
{
    host_enc[ENC_SELECT] = delta;
    groove_panel(0, 0, 0, 0);
}

static void project_panel(void)
{
    load_groove();
    groove_ui.save = SAVE_IDLE;
    groove_position = GROOVE_POSITION(0, GROOVE_IDLE_STEP);
    audio_quiet = 1;
    uint16_t original_bpm = groove_edit.bank.bpm;
    assert(project_exists(0) && !project_exists(1));
    move_project(1);
    assert(project_ui.focus == 1 && groove_edit.bank.bpm == original_bpm);
    groove_panel(1u << BTN_SEQ, 0, 0, 0);
    assert(project_ui.mode == PROJECT_WAIT);
    audio_quiet = 0;
    groove_panel(0, 0, 0, 0);
    assert(project_ui.mode == PROJECT_WAIT && !project_exists(1));
    audio_quiet = 1;
    host_slot_write_error = 1;
    groove_panel(0, 0, 0, 0);
    assert(project_ui.active == 0 && project_ui.error && !project_exists(1));
    host_slot_write_error = 0;
    groove_panel(1u << BTN_SEQ, 0, 0, 0);
    groove_panel(0, 0, 0, 0);
    assert(project_ui.active == 1 && groove_ui.view == VIEW_PATTERN && project_exists(1));
    assert(valid_bank(&groove_edit.bank) && !groove_edit.bank.occupied && groove_edit.bank.bpm == 120);

    host_enc[ENC_SELECT] = 1;    /* Change BPM in the opened project. */
    groove_panel(0, 0, 0, 0);
    assert(project_ui.dirty && groove_edit.bank.bpm == 125);
    groove_panel(1u << BTN_HOME, 0, 0, 0);
    move_project(-1);
    groove_panel(1u << BTN_SEQ, 0, 0, 0);
    assert(project_ui.mode == PROJECT_UNSAVED);
    groove_panel(1u << BTN_HOME, 0, 0, 0);
    assert(project_ui.mode == PROJECT_LIST && project_ui.active == 1 && project_ui.dirty);
    groove_panel(1u << BTN_SEQ, 0, 0, 0);
    groove_panel(1u << BTN_SAVE, 0, 0, 0);
    host_slot_write_error = 1;
    groove_panel(0, 0, 0, 0);
    assert(project_ui.mode == PROJECT_UNSAVED && project_ui.active == 1 && project_ui.dirty);
    assert(groove_edit.bank.bpm == 125 && groove_ui.save == SAVE_ERROR);
    host_slot_write_error = 0;
    groove_panel(1u << BTN_SAVE, 0, 0, 0);
    groove_panel(0, 0, 0, 0);
    assert(project_ui.active == 0 && !project_ui.dirty && groove_edit.bank.bpm == original_bpm);

    load_groove();
    assert(project_exists(1) && project_ui.active == 0);
    move_project(1);
    groove_panel(1u << BTN_FX, 0, 0, 0);
    assert(project_ui.mode == PROJECT_CLEAR);
    groove_panel(1u << BTN_HOME, 0, 0, 0);
    groove_bank_t *saved = &groove_snapshots[groove_snapshot ^ 1u].bank;
    assert(!open_saved_project(1, saved) && saved->bpm == 125);
    groove_panel(1u << BTN_FX, 0, 0, 0);
    groove_panel(1u << BTN_SEQ, 0, 0, 0);
    groove_panel(0, 0, 0, 0);
    assert(project_ui.active == 0 && groove_edit.bank.bpm == original_bpm);
    assert(!open_saved_project(1, saved) && !saved->occupied && saved->bpm == 120);
    uint32_t new_copy = 2u + project_catalog[1].copy;
    host_slot[new_copy][0] = 0;    /* The previous project survives a cut write. */
    load_groove();
    saved = &groove_snapshots[groove_snapshot ^ 1u].bank;
    assert(!open_saved_project(1, saved) && saved->bpm == 125);
    move_project(1);
    groove_panel(1u << BTN_SEQ, 0, 0, 0);
    groove_panel(0, 0, 0, 0);
    host_enc[ENC_SELECT] = 1;
    groove_panel(0, 0, 0, 0);
    groove_panel(1u << BTN_HOME, 0, 0, 0);
    move_project(-1);
    groove_panel(1u << BTN_SEQ, 0, 0, 0);
    groove_panel(1u << BTN_SEQ, 0, 0, 0);
    groove_panel(0, 0, 0, 0);
    assert(project_ui.active == 0 && !project_ui.dirty && groove_edit.bank.bpm == original_bpm);
    saved = &groove_snapshots[groove_snapshot ^ 1u].bank;
    assert(!open_saved_project(1, saved) && saved->bpm == 125);
    puts("Lezvie projects: create, save, open, discard, clear and fallback OK");
}

int main(void)
{
    load_settings();
    transport();
    bass_steps();
    gate_and_tie();
    drum_locks();
    mix_levels();
    rat_bus_audio();
    rat_extremes();
    sidechain();
    performance_audio();
    starter_project_storage();
    bank_storage();
    panel_navigation();
    pattern_commands();
    performance_panel();
    project_panel();
    rat_panel();
    puts("Lezvie groove: exact step and wrap timing, queued switch, both ducked basses, kick mute and bank recovery OK");
    return 0;
}

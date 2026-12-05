/* SPDX-License-Identifier: GPL-3.0-only */
#include <assert.h>

#define main dinghy_host_main
#include "../firmware/src/lezvie.c"
#undef main

int main(void)
{
    const old_settings_t old = {
        .patch = 11u | 22u << 7 | 33u << 14 | 44u << 21 | 1u << 28,
        .octave = 2, .channel = 16,
    };
    assert(!settings_save(&old, sizeof old));
    load_settings();
    assert(settings.octave == 2 && settings.channel == 16 && settings.sound.pulse == 1);
    assert(settings.sound.knob[CUTOFF] == 11 && settings.sound.knob[RESONANCE] == 22);
    assert(settings.sound.knob[ENV_MOD] == 33 && settings.sound.knob[DECAY] == 44);
    assert(settings.sound.knob[WIDTH] == 50 && settings.sound.knob[LEGACY_DIST_PROGRAM] == 0);

    settings.sound.knob[LEGACY_DIST_PROGRAM] = 3;
    settings.sound.knob[LFO_TARGET] = BASSLINE_LFO_VCF;
    settings.sound.bpm = 138;
    settings.sound.sync_glide = 1;
    const settings_t updated = settings;
    assert(!settings_save(&updated, sizeof updated));
    settings = defaults;
    load_settings();
    assert(!memcmp(&updated, &settings, sizeof settings));
    puts("Lezvie settings: migrate v0.1 and reload v0.2 OK");
    return 0;
}

"""Compile the firmware voice on Linux, compare with the float model and render WAVs."""

import argparse
import ctypes as ct
import math
import os
from pathlib import Path
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import bassline_ref as bl  # noqa: E402
from render_presets import FS, read_preset, render_pattern, write_wav_16  # noqa: E402

Q16 = 1 << 16
Q27 = 1 << 27


class Patch(ct.Structure):
    _fields_ = [(name, ct.c_int32) for name in (
        "pulse", "tune_q16", "cutoff_q16", "resonance_q16", "env_mod_q16", "decay_q16",
        "accent_q16", "volume_q16", "pulse_width_q24",
        "lfo_target", "lfo_rate", "lfo_depth_q16", "lfo_phase_q16",
        "tempo_bpm",
    )] + [("wavetable", ct.POINTER(ct.c_int16))]

    @classmethod
    def from_params(cls, params, bpm=130):
        p = [params.get(i, default) for i, default in enumerate(bl.DEFAULTS)]
        controls = [round(p[i] * Q16) for i in range(bl.TUNE, bl.PW)]
        wave = params.get(bl.WAVETABLE)
        table = (ct.c_int16 * 4096)(*wave) if wave is not None else None
        return cls(int(p[bl.WAVEFORM]), *controls, round(p[bl.PW] * (1 << 24)),
                   int(p[bl.LFO_TARGET]), int(p[bl.LFO_RATE]), round(p[bl.LFO_DEPTH] * Q16),
                   round(p[bl.LFO_PHASE] * Q16), round(bpm), table)


def compile_voice(output):
    src = HERE.parent / "firmware" / "src"
    subprocess.run([
        os.environ.get("CC", "cc"), "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
        "-fsanitize=undefined", "-fno-sanitize-recover=undefined", "-shared", "-fPIC",
        "-I", str(src), str(src / "bassline.c"), "-x", "c", "-", "-o", str(output),
    ], input='#include "bassline.h"\nunsigned host_voice_size(void) { return sizeof(bassline_t); }\n',
       text=True, check=True)
    lib = ct.CDLL(str(output))
    lib.host_voice_size.argtypes = []
    lib.host_voice_size.restype = ct.c_uint
    for name, arguments in {
        "init": [ct.POINTER(Patch)],
        "set_patch": [ct.POINTER(Patch)],
        "note_on": [ct.c_uint32] * 4,
        "note_off": [ct.c_uint32],
        "render": [ct.POINTER(ct.c_int32), ct.c_uint32],
    }.items():
        function = getattr(lib, f"bassline_{name}")
        function.argtypes = [ct.c_void_p, *arguments]
        function.restype = None
    return lib


class FixedBassline:
    def __init__(self, lib, params, bpm):
        self.lib = lib
        self.state = (ct.c_uint64 * ((lib.host_voice_size() + 7) // 8))()
        self.patch = Patch.from_params(params, bpm)
        lib.bassline_init(self.state, ct.byref(self.patch))

    def note_on(self, note, slide=False, accent=False, velocity=1.0):
        duration = FS // 12 if slide else 0
        self.lib.bassline_note_on(self.state, note, round(velocity * Q16), accent, duration)

    def note_off(self, note):
        self.lib.bassline_note_off(self.state, note)

    def render(self, frames):
        pcm = (ct.c_int32 * frames)()
        self.lib.bassline_render(self.state, pcm, frames)
        return [sample / Q27 for sample in pcm]


def compare(lib, params):
    reference, _ = render_pattern({**params, bl.DIST_PROGRAM: 0}, 2, 130)
    fixed, _ = render_pattern(params, 2, 130, voice_factory=lambda p, bpm: FixedBassline(lib, p, bpm))
    errors = [actual - expected for actual, expected in zip(fixed, reference, strict=True)]
    peak_error = max(abs(e) for e in errors)
    reference_energy = sum(s * s for s in reference)
    if reference_energy == 0:
        return reference, fixed, peak_error, math.inf if peak_error else 0.0
    rms_error = math.sqrt(sum(e * e for e in errors) / reference_energy)
    return reference, fixed, peak_error, rms_error


def stress_voice(lib):
    # Change patch at the top of the envelope, then cover both ends of the note range.
    loud = {bl.CUTOFF: 0.8, bl.RESO: 1, bl.ENVMOD: 1, bl.TUNE: 12, bl.VOLUME: 2}
    voice = FixedBassline(lib, loud, 130)
    voice.note_on(127, accent=True)
    audio = voice.render(16)
    lib.bassline_set_patch(voice.state, ct.byref(Patch.from_params({**loud, bl.RESO: 0, bl.TUNE: -12})))
    voice.note_on(0, slide=True)
    voice.note_off(127)
    audio += voice.render(FS)
    voice.note_off(0)
    audio += voice.render(FS)
    if not 0.001 < max(abs(s) for s in audio) < 8:
        raise RuntimeError("extreme patch change produced silence or a saturated filter")
    if max(abs(s) for s in audio[-1024:]) > 0.00001:
        raise RuntimeError("release did not settle to the quantisation floor")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, default=HERE.parent / "build" / "fixed")
    parser.add_argument("--presets", type=Path, help="also check local .bassline files")
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    cycle = [round(16384 * math.sin(math.tau * i / 4096)) for i in range(4096)]
    cases = [
        ("saw", {}),
        ("pulse", {bl.WAVEFORM: 1, bl.PW: -0.27, bl.TUNE: 5.25, bl.CUTOFF: 0.18, bl.DECAY: 0.55}),
        ("table", {bl.WAVEFORM: 2, bl.WAVETABLE: cycle}),
        ("low-cutoff", {bl.CUTOFF: 0.01, bl.RESO: 1, bl.ENVMOD: 0, bl.DECAY: 1}),
        ("high-cutoff", {bl.CUTOFF: 0.8, bl.RESO: 0, bl.ENVMOD: 1, bl.VOLUME: 2}),
    ]
    lfo = {bl.LFO_RATE: 8, bl.LFO_DEPTH: 0.77, bl.LFO_PHASE: 0.11}
    effects = [
        ("pwm", {**lfo, bl.LFO_TARGET: 1, bl.WAVEFORM: 1, bl.PW: 0}),
        ("vcf", {**lfo, bl.LFO_TARGET: 2, bl.CUTOFF: 0.32, bl.RESO: 0.75}),
        ("vca", {**lfo, bl.LFO_TARGET: 3, bl.LFO_RATE: 12}),
    ]
    with tempfile.TemporaryDirectory() as tmp:
        lib = compile_voice(Path(tmp) / "bassline.so")
        stress_voice(lib)
        for group, tolerance in ((cases, 0.005), (effects, 0.02)):
            for name, params in group:
                reference, fixed, peak_error, rms_error = compare(lib, params)
                print(f"{name:12s} peak error {peak_error:.6f}, relative RMS error {rms_error:.3%}")
                if rms_error > tolerance:
                    raise RuntimeError(f"{name} differs from the float reference by more than {tolerance:.1%} RMS")
                gain = 0.7079 / max(abs(s) for s in reference)
                write_wav_16(args.out / f"{name}-float.wav", [s * gain for s in reference])
                write_wav_16(args.out / f"{name}-fixed.wav", [s * gain for s in fixed])
        if args.presets:
            files = sorted(args.presets.glob("*.bassline"))
            if not files:
                parser.error(f"no .bassline files in {args.presets}")
            presets = [read_preset(path) for path in files]
            wet_rms = max(compare(lib, p)[3] for p in presets)
            worst_rms = max(compare(lib, {**p, bl.LFO_TARGET: 0, bl.DIST_PROGRAM: 0})[3] for p in presets)
            print(f"{len(files)} local patches, worst relative RMS error {wet_rms:.3%} with LFO, {worst_rms:.3%} without LFO")
            # A quantised phase can put an isolated pulse edge one sample earlier/later.
            if max(worst_rms, wet_rms) > 0.015:
                raise RuntimeError("a local patch differs from the float reference by more than 1.5% RMS")


if __name__ == "__main__":
    main()

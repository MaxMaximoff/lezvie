"""Render the Bassline reference model over an acid test pattern.

Usage:  python render_presets.py [--bars N] [--bpm X] [--out DIR] [--presets DIR]

Without local/lezvie/presets (not in git) only the default patch is rendered.
Writes per patch: <name>.wav (32-bit float, raw model level, for comparisons)
and _listen.wav (16-bit, every patch normalised to -3 dBFS, one after another).
"""

import argparse
import glob
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bassline_ref as bl  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", "..", ".."))
FS = int(bl.FS)

# Our own test line: (semitones above base or None for rest, accent, slide-in)
PATTERN = [
    (0, True, False), (0, False, False), (12, False, True), (0, False, False),
    (3, False, False), (None, False, False), (0, True, False), (7, False, True),
    (5, False, False), (0, False, False), (12, True, False), (10, False, True),
    (0, False, False), (None, False, False), (3, True, False), (0, False, True),
]
BASE_NOTE = 36      # C2
GATE = 0.5          # fraction of a step for non-tied notes


def read_preset(path):
    b = open(path, "rb").read()
    vals, i = {}, 0
    while True:
        i = b.find(b"CTRL", i)
        if i < 0:
            break
        cid, v = struct.unpack_from("<If", b, i + 8)
        vals[cid] = v
        i += 16
    return vals


def render_pattern(params, bars, bpm, *, voice_factory=bl.Bassline):
    synth = voice_factory(params, bpm=bpm)
    step_len = int(60.0 / bpm / 4 * FS)
    gate_len = int(step_len * GATE)
    out = []
    held = None
    steps = PATTERN * bars
    for i, (semi, acc, slide) in enumerate(steps):
        nxt = steps[(i + 1) % len(steps)]
        tied_next = nxt[0] is not None and nxt[2] and semi is not None
        if semi is None:
            if held is not None:
                synth.note_off(held)
                held = None
            out += synth.render(step_len)
            continue
        note = BASE_NOTE + semi
        glide = slide and held is not None
        if held is not None and not glide:
            synth.note_off(held)
        synth.note_on(note, slide=glide, accent=acc)
        if held is not None and glide and held != note:
            synth.note_off(held)          # ignored by the voice: different note now
        held = note
        if tied_next:
            out += synth.render(step_len)
        else:
            out += synth.render(gate_len)
            synth.note_off(held)
            held = None
            out += synth.render(step_len - gate_len)
    out += synth.render(FS // 2)          # tail
    return out, synth


def write_wav_float(path, data):
    raw = struct.pack("<%df" % len(data), *data)
    hdr = b"RIFF" + struct.pack("<I", 36 + len(raw)) + b"WAVE"
    hdr += b"fmt " + struct.pack("<IHHIIHH", 16, 3, 1, FS, FS * 4, 4, 32)
    hdr += b"data" + struct.pack("<I", len(raw))
    with open(path, "wb") as f:
        f.write(hdr + raw)


def write_wav_16(path, data):
    pcm = struct.pack("<%dh" % len(data),
                      *(max(-32767, min(32767, int(round(x * 32767)))) for x in data))
    hdr = b"RIFF" + struct.pack("<I", 36 + len(pcm)) + b"WAVE"
    hdr += b"fmt " + struct.pack("<IHHIIHH", 16, 1, 1, FS, FS * 2, 2, 16)
    hdr += b"data" + struct.pack("<I", len(pcm))
    with open(path, "wb") as f:
        f.write(hdr + pcm)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bars", type=int, default=2)
    ap.add_argument("--bpm", type=float, default=130.0)
    ap.add_argument("--out", default=os.path.join(ROOT, "firmwares", "lezvie", "build", "ref"))
    ap.add_argument("--presets", default=os.path.join(ROOT, "local", "lezvie", "presets", "bassline"))
    args = ap.parse_args()

    patches = [("DEFAULT (model)", {})]
    files = sorted(glob.glob(os.path.join(args.presets, "*.bassline")))
    if files:
        patches = [(os.path.basename(f)[:-len(".bassline")], read_preset(f)) for f in files]
    else:
        print("no presets in", args.presets, "- rendering the default patch only")

    os.makedirs(args.out, exist_ok=True)
    listen = []
    gap = [0.0] * (FS // 4)
    print("%-16s %8s %8s %8s" % ("patch", "peak", "rms", "min x"))
    for name, params in patches:
        data, synth = render_pattern(params, args.bars, args.bpm)
        peak = max(abs(x) for x in data)
        rms = (sum(x * x for x in data) / len(data)) ** 0.5
        bad = any(x != x or abs(x) > 1e6 for x in data)
        print("%-16s %8.4f %8.4f %8.3f%s" % (name, peak, rms, synth.min_x, "  UNSTABLE" if bad else ""))
        write_wav_float(os.path.join(args.out, name + ".wav"), data)
        if peak > 0 and not bad:
            g = 0.7079 / peak
            listen += [x * g for x in data] + gap
    write_wav_16(os.path.join(args.out, "_listen.wav"), listen)
    print("written to", args.out)


if __name__ == "__main__":
    main()

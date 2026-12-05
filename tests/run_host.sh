#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Run Lezvie on the host: build/host/lezvie.wav and the screens as PNG.
#   sh tests/run_host.sh [script]           tests/host.c describes the script format
set -e
cd "$(dirname "$0")/.."
mkdir -p build/host
if [ "${LEZVIE_TEST_USE_BUILD_ASSETS:-0}" != 1 ]; then
    python3 tools/pack_drums.py build/drum_samples.h
    python3 tools/pack_wavetable.py build/bassline_wavetable.h
fi
standalone=
if [ "${LEZVIE_TEST_STANDALONE:-0}" = 1 ]; then
    standalone=-DLEZVIE_TEST_STANDALONE
fi
"${CC:-cc}" -O2 -Wall -Wno-unused-function -DDINGHY_HOST -DAPP_VER="\"${APP_VER:-0.3-dev}\"" \
    ${standalone:+"$standalone"} \
    -Ifirmware/hal -Ifirmware/src -Ifirmware/gen -Ibuild -o build/host/lezvie \
    firmware/src/lezvie.c firmware/src/bassline.c firmware/src/groove.c firmware/src/rat.c
build/host/lezvie "${2:-build/host/lezvie}" "${1:-tests/scripts/groove.txt}"
python3 - <<'PY'
from pathlib import Path
from PIL import Image
for p in sorted(Path("build/host").glob("lezvie-*.ppm")):
    Image.open(p).resize((480, 480), Image.NEAREST).save(p.with_suffix(".png"))
    p.unlink()
    print("screen ->", p.with_suffix(".png"))
PY

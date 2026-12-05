#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Lezvie host and update tests. Run after sh build.sh (or pass a release package).
# The OTA and loader fixtures come from Dinghy and the fm1-to-smk37 kit.
set -e
export AC79_SDK="${AC79_SDK:-$HOME/fw-AC79_AIoT_SDK}"   # (fm1pkg_make.py: the SDK files of a package)
cd "$(dirname "$0")/.."
OUT=build/host
mkdir -p "$OUT"
CC="${CC:-cc} -O1 -Wall -Wno-unused-function"
fail=0
run() { echo "== $1"; shift; "$@" || fail=1; }

PACKAGE=${1:-build/lezvie.fwsc}
[ -f "$PACKAGE" ] || { echo "run sh build.sh first"; exit 1; }
# Use the same sample and wave tables as the firmware being tested.
export LEZVIE_TEST_USE_BUILD_ASSETS=1

run "Lezvie: keybed, USB and TRS MIDI, patch controls" \
    env LEZVIE_TEST_STANDALONE=1 sh tests/run_host.sh tests/scripts/lezvie.txt "$OUT/lezvie-standalone"
run "Lezvie: check the rendered note sequence and release" python3 tests/lezvie_host_test.py "$OUT/lezvie-standalone.wav"
run "Lezvie: render the panel, performance controls and pattern queue" sh -c '
    sh tests/run_host.sh tests/scripts/groove.txt "$1/lezvie-env" &&
    test -s "$1/lezvie-env-2050.png" && test -s "$1/lezvie-env-2440.png" &&
    ! cmp -s "$1/lezvie-env-2010.png" "$1/lezvie-env-2050.png" &&
    ! cmp -s "$1/lezvie-env-2400.png" "$1/lezvie-env-2440.png"
' sh "$OUT"
$CC -DDINGHY_HOST -Ifirmware/hal -Ifirmware/src -Ifirmware/gen -Ibuild -o "$OUT/lezvie_settings_test" \
    tests/lezvie_settings_test.c firmware/src/bassline.c firmware/src/groove.c firmware/src/rat.c
run "Lezvie: migrate stored controls and reload the extended patch" "$OUT/lezvie_settings_test"
$CC -DDINGHY_HOST -Ifirmware/hal -Ifirmware/src -Ifirmware/gen -Ibuild -fsanitize=undefined -fno-sanitize-recover=undefined \
    -o "$OUT/lezvie_groove_test" tests/lezvie_groove_test.c firmware/src/bassline.c firmware/src/groove.c firmware/src/rat.c
run "Lezvie: three parts, pattern timing, performance, sidechain and bank recovery" "$OUT/lezvie_groove_test"
run "RAT: generated circuit tables" python3 tools/gen_rat_tables.py --check
run "Bassline: fixed-point parity and undefined behaviour checks" python3 -I tools/check_bassline_fixed.py

$CC -DBOARD_SMK37=1 -Ifirmware/hal -o "$OUT/smk_flash_test" tests/smk_flash_test.c
run "SMK-37 flash map: settings, blobs, owner tag, slots in the store; never the head, BTIF/USRTRIM, USR, key_mac" "$OUT/smk_flash_test"
$CC -o "$OUT/smk_wheel_test" tests/smk_wheel_test.c
run "SMK-37 pitch wheel: the bend is back to 0 at rest, however slowly the wheel was moved" "$OUT/smk_wheel_test"

$CC -o "$OUT/ota_test" tests/ota_test.c
run "M-UPGRADE entry (FM-1)" "$OUT/ota_test" "$PACKAGE"
head -c 49152 build/lezvie.bin > "$OUT/old_app.bin"
python3 tools/fm1pkg_make.py "$OUT/old_app.bin" build/loader/ota.bin "$OUT/old.fwsc" >/dev/null
$CC -Ifirmware/gen -o "$OUT/ldr_screen_test" tests/ldr_screen_test.c
run "Lezvie update screen: waiting, checking, writing, finishing and result" "$OUT/ldr_screen_test" "$OUT"
$CC -o "$OUT/ldr_test" tests/ldr_test.c
run "update loader (FM-1, Puya): other app -> Lezvie" "$OUT/ldr_test" "$OUT/old.fwsc" "$PACKAGE" 0x856014
run "update loader (FM-1, UC25HQ80): other app -> Lezvie" "$OUT/ldr_test" "$OUT/old.fwsc" "$PACKAGE" 0xB36014

# SMK-37: the OTA staging and the loader windows on SMK-layout packages (made here from the FM-1 binaries: only the
# layout and the protocol are under test)
python3 tools/fm1pkg_make.py --board smk37 build/lezvie.bin build/loader/ota.bin "$OUT/smk_new.fwsc" >/dev/null
python3 tools/fm1pkg_make.py --board smk37 "$OUT/old_app.bin" build/loader/ota.bin "$OUT/smk_old.fwsc" >/dev/null
run "SMK-37 package layout (fm1pkg_make --board smk37): PRCT 0x9D000, stock region table" \
    python3 tests/smk_pkg_test.py "$OUT/smk_new.fwsc" "SMK-37 Pro_900"
$CC -DBOARD_SMK37=1 -o "$OUT/ota_test_smk" tests/ota_test.c
run "M-UPGRADE entry, SMK-37 Pro (staging 0xBB000, parm ota-SMK-37 Pro_016)" "$OUT/ota_test_smk" "$OUT/smk_new.fwsc"
for m in 1 2; do
    $CC -DBOARD_SMK37=1 -DT_MODEL=$m -o "$OUT/ota_test_smk_m$m" tests/ota_test.c
    run "M-UPGRADE entry, SMK-37 model $m (1 Elite, 2 MKE-P37): identity and parm under its name" "$OUT/ota_test_smk_m$m" "$OUT/smk_new.fwsc"
done
$CC -DBOARD_SMK37=1 -o "$OUT/ldr_test_smk" tests/ldr_test.c
run "update loader, SMK-37: app area 0x4000-0x9CFFF, protected ranges untouched" "$OUT/ldr_test_smk" "$OUT/smk_old.fwsc" "$OUT/smk_new.fwsc"
run "installer: identity, package CRC, MIDI port and update-mode resume" python3 tests/install_test.py "$PACKAGE"

[ "$fail" = 0 ] && echo "ALL TESTS PASSED" || echo "SOME TESTS FAILED"
exit "$fail"

"""Check note routing and release in the recording of tests/scripts/lezvie.txt."""

from array import array
import math
import sys
import wave

def require(condition, message):
    if not condition:
        raise SystemExit(message)


with wave.open(sys.argv[1], "rb") as wav:
    rate = wav.getframerate()
    require((rate, wav.getnchannels(), wav.getsampwidth()) == (44100, 2, 2), "expected stereo PCM at 44.1 kHz")
    pcm = array("h")
    pcm.frombytes(wav.readframes(wav.getnframes()))
if sys.byteorder == "big":
    pcm.byteswap()
samples = pcm[::2]
require(samples == pcm[1::2], "mono voice should be centred")


def window(start, end):
    return samples[start * rate // 1000:end * rate // 1000]


def check_pitch(start, end, note):
    section = window(start, end)
    period = round(rate / (440 * 2 ** ((note - 69) / 12)))
    energy = sum(s * s for s in section)
    require(energy > len(section) * 64**2, f"{start} ms: missing MIDI note {note}")
    error = sum((section[i] - section[i - period]) ** 2 for i in range(period, len(section)))
    require(error < 0.02 * energy, f"{start} ms: expected MIDI note {note}, period {period}")


for start, end, note in (
    (510, 630, 41), (775, 835, 48), (1020, 1125, 41),  # key priority and fallback
    (2110, 2235, 36),                                  # TRS note survives USB Note Off
    (3225, 3335, 36),                                  # channel 2, MIDI velocity
    (3900, 4025, 41), (4300, 4425, 41),                 # pulse and octave/channel edits during hold
    (7700, 7880, 65), (8150, 8330, 53),                 # tune a sounding note from VOICE
):
    check_pitch(start, end, note)

for start, end in ((30, 170), (1280, 1400), (2400, 2500), (2700, 2800), (3430, 3480),
                   (4600, 4700), (11750, 11900)):
    require(max(abs(s) for s in window(start, end)) <= 1, f"{start} ms: unexpected sound")


def rms(start, end):
    section = window(start, end)
    return math.sqrt(sum(s * s for s in section) / len(section))


require(rms(2910, 3080) > 1.35 * rms(1510, 1680), "MIDI accent is missing")
print("Lezvie host audio: key priority, MIDI routing, accent, tuning and release OK")

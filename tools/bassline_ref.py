"""Lezvie: float reference model of the Bassline voice (host only).

Written from our own description of the algorithm (local/lezvie/caustic-bassline.md,
not published). The filter/envelope is the well-known Lauri Koponen TB-303 emulation;
the rest follows the behaviour described there. This model is the ground truth the
fixed-point firmware code is compared against.

Plain Python, no numpy. Sample rate is 44100 (same as FM-1).
"""

import math

FS = 44100.0
COEF_INTERVAL = 16          # filter coefficients recomputed every N samples
VCA_RATE = 0.056            # one-pole gate smoothing (~18 samples)
DENORM = 1e-30              # [hypothesis] real threshold not read out
LFO_RATES = [1 / 16, 1 / 8, 1 / 4, 1 / 2, 3 / 4, 1, 1.5, 2, 3, 4, 6, 8, 16]  # cycles per beat

# Parameter IDs (as in .bassline files)
WAVEFORM, TUNE, CUTOFF, RESO, ENVMOD, DECAY, ACCENT, VOLUME, PW, \
    LFO_TARGET, LFO_RATE, LFO_DEPTH, LFO_PHASE, \
    DIST_PROGRAM, DIST_PREGAIN, DIST_AMOUNT, DIST_POSTGAIN, P17 = range(18)

PARAM_NAMES = ["waveform", "tune", "filter_cutoff", "filter_resonance", "filter_envmod",
               "filter_decay", "accent", "volume_out", "pulse_width", "lfo_target",
               "lfo_rate", "lfo_depth", "lfo_phase", "distortion_program",
               "distortion_pregain", "distortion_amount", "distortion_postgain", "p17"]

DEFAULTS = [0, 0, 0.405, 0.99, 0.99, 0, 0.5, 1.0, 0, 0, 1, 0, 0, 0, 4.05, 16.3, 0.1, 0]
WAVETABLE = len(DEFAULTS)        # Optional Q15 cycle, outside the Caustic control IDs


def note_freq(note):
    """MIDI numbering, A4 = 69 = 440 Hz."""
    return 440.0 * 2.0 ** ((note - 69) / 12.0)


def exp_poly(x):
    """5th-order Taylor series of exp(x), exactly as the original evaluates it.

    Inaccurate below x ~ -2.5, but the parameter ranges keep x >= ~-0.93
    (resonance 0.01, cutoff 0.8, envmod 1), where the error is < 0.1 %.
    """
    return (120 + x * (120 + x * (60 + x * (20 + x * (5 + x))))) * (1.0 / 120)


def cos2w_approx(w):
    """cos(2w) via a wrapped parabolic sine: t = wrap(2w + pi/2) into [-pi, pi)."""
    t = 2 * w + math.pi / 2 + math.pi
    t = t - math.floor(t / (2 * math.pi)) * (2 * math.pi) - math.pi
    return 1.2732395 * t - 0.40528473 * t * abs(t)


def distort(x, program, amount):
    """program is the Bassline value 1..4 (0 = off, handled by the caller)."""
    a = amount
    if program == 1:
        k = a * a
        ax = abs(x)
        return (ax + k) * x / (x * x + (k - 1) * ax + 1)
    if program == 2:
        k = 2 * (a / 20) / (1 - a / 20.1)
        return (1 + k) * x / (1 + k * abs(x))
    if program == 3:
        t = 1 - a / 22.222
        if x > t or x < -t:
            x = abs(abs(math.fmod(x - t, 4 * t)) - 2 * t) - t
        return x / t
    if program == 4:
        t = 1 - a / 20
        if t < 0.001:
            t = 0.001
        return max(-t, min(t, x)) / t
    return x


class Bassline:
    def __init__(self, params=None, bpm=120.0, block=128, glide_fixed=False):
        self.p = list(DEFAULTS)
        self.bpm = bpm
        self.block = block
        self.glide_fixed = glide_fixed
        self.wavetable = params.get(WAVETABLE) if params else None
        # oscillator
        self.phase = 0.0
        self.inc_from = 0.0
        self.inc_to = 0.0
        self.inc_cur = 0.0
        self.glide_pos = 0
        self.glide_len = 1
        # filter
        self.y1 = 0.0
        self.y2 = 0.0
        self.a = self.b = 0.0
        self.g = 1.0
        self.env_c0 = 0.0
        self.coef_count = COEF_INTERVAL
        # vca
        self.vca = 0.0
        self.vca_target = 0.0
        self.cur_note = None
        # transport (for the tempo-synced LFO)
        self.pos = 0
        self.min_x = 0.0          # diagnostics: most negative exp argument seen
        if params:
            for i, v in params.items():
                if i != WAVETABLE:
                    self.p[i] = v
        self.cutoff_eff = self.p[CUTOFF]
        self._pw_from_knob(self.p[PW])
        self.recalc()

    # --- parameters -------------------------------------------------------
    def set(self, pid, value):
        self.p[pid] = value
        if pid == CUTOFF:
            self.cutoff_eff = value
        if pid == PW:
            self._pw_from_knob(value)
        self.recalc()

    def _pw_from_knob(self, pw):
        if pw < -0.45:
            self.pw_thresh, self.pw_offset = -0.45, -0.225
        elif pw <= 0:
            self.pw_thresh, self.pw_offset = pw, pw * 0.5
        else:
            self.pw_thresh, self.pw_offset = 0.0, 0.0

    def recalc(self):
        p = self.p
        cutoff = min(max(self.cutoff_eff, 0.01), 0.8)
        reso, envmod, decay = p[RESO], p[ENVMOD], p[DECAY]
        self.rescoeff = math.exp(3.455 * reso - 1.2)
        d = (decay * 2.3 + 0.125) * FS
        self.envdecay = 0.1 ** (COEF_INTERVAL / d) if d >= 1 else 0.1 ** COEF_INTERVAL
        e1 = math.exp(6.109 + 1.5876 * envmod + 2.1553 * cutoff - 1.2 * (1 - reso))
        e0 = math.exp(5.613 - 0.8 * envmod + 2.1553 * cutoff - 0.7696 * (1 - reso))
        self.e0 = e0 * math.pi / FS
        self.e1 = e1 * math.pi / FS - self.e0
        self.tune_mul = 2.0 ** (p[TUNE] / 12.0)

    # --- notes ------------------------------------------------------------
    def note_on(self, note, slide=False, accent=False, velocity=1.0, overlap_seconds=0):
        if note == self.cur_note:
            return
        self.cur_note = note
        self.inc_from = self.inc_cur
        self.inc_to = note_freq(note) * self.tune_mul / FS
        if self.glide_fixed:
            self.glide_len = int(0.1 * FS + 0.5)
        else:
            self.glide_len = int(max(overlap_seconds, 1 / 12) * FS)
        self.glide_pos = 0 if slide else self.glide_len - 1
        self.vca_target = velocity * 0.25 + (self.p[ACCENT] * 0.25 if accent else 0.0)
        self.coef_count = COEF_INTERVAL
        if not slide:
            self.env_c0 = self.e1

    def note_off(self, note):
        if note == self.cur_note:
            self.vca_target = 0.0
            self.coef_count = COEF_INTERVAL
            self.cur_note = None

    # --- LFO --------------------------------------------------------------
    def _lfo_block(self, n):
        depth = self.p[LFO_DEPTH]
        rate_i = int(self.p[LFO_RATE])
        cpb = LFO_RATES[rate_i] if 0 <= rate_i <= 12 else 1.0
        period = int(60.0 / self.bpm / cpb * FS)
        u = 4.0 * ((self.pos % period) / period + self.p[LFO_PHASE])
        step = 4.0 / period
        out = []
        for _ in range(n):
            u += step
            u = (u + 2.0) % 4.0 - 2.0          # into [-2, 2)
            out.append(depth * (1.0 - abs(u)))
        return out

    # --- audio ------------------------------------------------------------
    def render(self, n):
        out = []
        while n > 0:
            m = min(n, self.block)
            out.extend(self._block(m))
            n -= m
        return out

    def _block(self, n):
        p = self.p
        target = int(p[LFO_TARGET])
        lfo = self._lfo_block(n) if target else None
        wave = int(p[WAVEFORM])
        vol = p[VOLUME]
        prog = int(p[DIST_PROGRAM])
        pre, amt, post = p[DIST_PREGAIN], p[DIST_AMOUNT], p[DIST_POSTGAIN]
        res = []
        for i in range(n):
            if self.coef_count >= COEF_INTERVAL:
                if target == 1:
                    self._pw_from_knob(p[PW] + lfo[i])
                w = self.env_c0 + self.e0
                x = -w / self.rescoeff
                if x < self.min_x:
                    self.min_x = x
                k = exp_poly(x)
                self.env_c0 *= self.envdecay
                self.a = 2.0 * cos2w_approx(w) * k
                self.b = -k * k
                self.g = 1.0 - self.a - self.b
                self.coef_count = 1
            else:
                self.coef_count += 1

            ph = self.phase
            if wave == 1:
                osc = (0.25 if ph >= self.pw_thresh else -0.25) + self.pw_offset
            elif wave == 2 and self.wavetable is not None:
                osc = self.wavetable[int((ph + 0.5) * 4096) & 4095] / 32768
            else:
                osc = ph

            y = self.a * self.y1 + self.b * self.y2 + self.g * osc * self.vca
            self.y2 = self.y1
            self.y1 = y

            self.glide_pos += 1
            frac = self.glide_pos / self.glide_len
            if frac < 1.0:
                inc = frac * self.inc_to + (1.0 - frac) * self.inc_from
            else:
                inc = self.inc_to
                self.inc_cur = inc
            ph += inc
            if ph > 0.5:
                ph -= 1.0
            self.phase = ph

            v = self.vca + (self.vca_target - self.vca) * VCA_RATE
            self.vca = v if v > 0.0 else 0.0

            if target == 3:
                y *= 1.0 + lfo[i]
            if abs(y) < DENORM:
                y = 0.0
            s = y * vol
            if prog:
                s = distort(s * pre, prog, amt) * post
            res.append(s)
        self.pos += n
        if target == 2:
            self.cutoff_eff = p[CUTOFF] * (1.0 + lfo[0])
            self.recalc()
        return res

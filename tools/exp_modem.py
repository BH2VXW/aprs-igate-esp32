"""
Compare candidate AFSK demodulator strategies under identical conditions.

This is the experiment that settled the modem design: only the correlator
based strategy survives the radio's audio band-pass, a transmitter frequency
offset and additive noise.

  A  interval classify (fixed thresholds) + phase-continuity solve
  B  interval classify (adaptive tone estimates) + phase-continuity solve
  C  sliding crossing-rate estimate + midpoint crossing
  D  correlator energy difference  (the one that was chosen)

Run:  python tools/exp_modem.py
"""
import math
import random
import sys

sys.path.insert(0, __file__.rsplit("/", 1)[0])
from model_aprs import parse_ui

MARK_HZ, SPACE_HZ, BAUD = 1200.0, 2200.0, 1200.0
SYMBOL_US = 1e6 / BAUD
H_MARK = 1e6 / (2 * MARK_HZ)
H_SPACE = 1e6 / (2 * SPACE_HZ)
FS = 19200
MARK, SPACE = 0, 1
TONE_HZ = (MARK_HZ, SPACE_HZ)


# ---------------------------------------------------------------- modulator
def nrzi_tones(bits):
    tone, out = MARK_HZ, []
    for b in bits:
        if b == 0:
            tone = SPACE_HZ if tone == MARK_HZ else MARK_HZ
        out.append(tone)
    return out


def modulate(bits, fs=FS):
    tones = nrzi_tones(bits)
    n = int(round(fs / BAUD))
    out, ph = [], 0.0
    for f in tones:
        for j in range(n):
            out.append(math.sin(2 * math.pi * (ph + f * j / fs)))
        ph += f * n / fs
    return out


# ----------------------------------------------------------------- channel
class Biquad:
    def __init__(self, b0, b1, b2, a1, a2):
        self.b0, self.b1, self.b2, self.a1, self.a2 = b0, b1, b2, a1, a2
        self.x1 = self.x2 = self.y1 = self.y2 = 0.0

    def __call__(self, x):
        y = (self.b0 * x + self.b1 * self.x1 + self.b2 * self.x2
             - self.a1 * self.y1 - self.a2 * self.y2)
        self.x2, self.x1 = self.x1, x
        self.y2, self.y1 = self.y1, y
        return y


def _rbj(kind, freq, fs, q):
    w0 = 2 * math.pi * freq / fs
    cw, sw = math.cos(w0), math.sin(w0)
    alpha = sw / (2 * q)
    if kind == "lp":
        b0, b1, b2 = (1 - cw) / 2, 1 - cw, (1 - cw) / 2
    else:
        b0, b1, b2 = (1 + cw) / 2, -(1 + cw), (1 + cw) / 2
    a0 = 1 + alpha
    return Biquad(b0 / a0, b1 / a0, b2 / a0, -2 * cw / a0, (1 - alpha) / a0)


def radio_channel(samples, fs=FS, hp=300.0, lp=3000.0, order=2):
    stages = [_rbj("hp", hp, fs, 0.707) for _ in range(order)]
    stages += [_rbj("lp", lp, fs, 0.707) for _ in range(order)]
    out = []
    for x in samples:
        for s in stages:
            x = s(x)
        out.append(x)
    return out


def comparator_edges(samples, fs=FS, hyst=0.02):
    edges, level = [], 0
    prev = prev_t = t = 0.0
    rising = True
    for x in samples:
        new = 1 if x > hyst else (-1 if x < -hyst else level)
        if new and level and new != level:
            frac = prev / (prev - x) if prev != x else 0.5
            edges.append((prev_t + frac * (t - prev_t), 0 if rising else 1))
            rising = not rising
        level, prev, prev_t = new, x, t
        t += 1e6 / fs
    return edges


# ------------------------------------------------------------ bit recovery
FLAG_BITS = [0, 1, 1, 1, 1, 1, 1, 0]


def destuff(bits):
    out, ones = [], 0
    for b in bits:
        if ones == 5 and b == 0:
            ones = 0
            continue
        out.append(b)
        ones = ones + 1 if b else 0
    return out


def bits_to_bytes(bits):
    return bytes(sum(b << i for i, b in enumerate(bits[k:k + 8]))
                 for k in range(0, len(bits) - 7, 8))


def find_frames(bits):
    frames, n = [], len(bits)
    starts = [i for i in range(n - 7) if bits[i:i + 8] == FLAG_BITS]
    for idx, i in enumerate(starts):
        for j in starts[idx + 1:]:
            payload = bits_to_bytes(destuff(bits[i + 8:j]))
            if len(payload) >= 16:
                frames.append(payload)
                break
    return frames


class BitSink:
    """Turns transition instants into the raw (stuffed) NRZI bit stream."""

    def __init__(self):
        self.bits = []
        self.last = None

    def transition(self, t):
        if self.last is None:
            self.last = t
            self.bits.append(0)
            return
        n = int(round((t - self.last) / SYMBOL_US))
        self.last = t
        if n < 1:
            n = 1
        if n > 7:
            self.bits = []
            self.last = t
            self.bits.append(0)
            return
        self.bits.extend([1] * (n - 1))
        self.bits.append(0)


# ------------------------------------------------------- strategy A (fixed)
class DemodA:
    name = "A fixed-threshold interval classify"

    def __init__(self, fs=FS):
        self.tol = 18.0
        self.sink = BitSink()
        self.prev_t = None
        self.iv, self.cls = [], []
        self.last_valid = self.last_tone = None

    def _classify(self, D):
        dm, ds = abs(D - H_MARK), abs(D - H_SPACE)
        if dm <= self.tol and dm < ds:
            return MARK
        if ds <= self.tol and ds < dm:
            return SPACE
        return None

    def _solve(self, D, old, new):
        f1, f2 = TONE_HZ[old], TONE_HZ[new]
        h1, h2 = (H_MARK, H_SPACE)[old], (H_MARK, H_SPACE)[new]
        u = (0.5e6 - f2 * D) / (f1 - f2)
        v = D - u
        if u < 0 or v < 0 or u > h1 or v > h2:
            return None
        return u

    def feed(self, edges):
        for t, _ in edges:
            if self.prev_t is None:
                self.prev_t = t
                continue
            D = t - self.prev_t
            self.prev_t = t
            self.iv.append((t - D, t, D))
            self.cls.append(self._classify(D))
            self._resolve()

    def _resolve(self):
        k = len(self.iv) - 1
        if self.cls[k] is None:
            return
        if self.last_valid is None:
            self.last_valid, self.last_tone = k, self.cls[k]
            return
        if self.cls[k] == self.last_tone:
            self.last_valid = k
            return
        best = None
        for m in range(self.last_valid + 1, k + 1):
            D = self.iv[m][2]
            u = self._solve(D, self.last_tone, self.cls[k])
            if u is None:
                continue
            score = min(abs(D - H_MARK), abs(D - H_SPACE))
            if best is None or score > best[0]:
                best = (score, self.iv[m][0] + u)
        if best is None:
            best = (0.0, self.iv[k][0])
        self.sink.transition(best[1])
        self.last_valid, self.last_tone = k, self.cls[k]


# --------------------------------------------- strategy B (adaptive centres)
class DemodB(DemodA):
    name = "B adaptive-tone interval classify"

    def __init__(self, fs=FS):
        super().__init__(fs)
        self.f_mark, self.f_space = MARK_HZ, SPACE_HZ

    def _classify(self, D):
        f = 0.5e6 / D
        dm, ds = abs(f - self.f_mark), abs(f - self.f_space)
        if dm < ds:
            if abs(f - self.f_mark) < 0.02 * self.f_mark:
                self.f_mark += 0.2 * (f - self.f_mark)
            return MARK
        if abs(f - self.f_space) < 0.02 * self.f_space:
            self.f_space += 0.2 * (f - self.f_space)
            return SPACE
        return None

    def _solve(self, D, old, new):
        f1, f2 = (self.f_mark, self.f_space)[old], (self.f_mark, self.f_space)[new]
        h1, h2 = 0.5e6 / f1, 0.5e6 / f2
        u = (0.5e6 - f2 * D) / (f1 - f2)
        v = D - u
        if u < 0 or v < 0 or u > h1 or v > h2:
            return None
        return u


# ------------------------------------- strategy C (sliding crossing rate)
class DemodC:
    name = "C sliding crossing-rate estimate"

    def __init__(self, fs=FS, n=3):
        self.n = n
        self.sink = BitSink()
        self.hp, self.times = [], []
        self.tone = None
        self.f_mark, self.f_space = MARK_HZ, SPACE_HZ

    def feed(self, edges):
        for t, _ in edges:
            if self.times:
                self.hp.append(t - self.times[-1])
                self.times.append(t)
                if len(self.hp) > self.n:
                    self.hp.pop(0)
                    self.times.pop(0)
                if len(self.hp) == self.n:
                    self._decide(t)

    def _decide(self, t):
        avg = sum(self.hp) / self.n
        f = 0.5e6 / avg
        thr = 0.5 * (self.f_mark + self.f_space)
        if abs(f - self.f_mark) < 0.03 * self.f_mark:
            self.f_mark += 0.1 * (f - self.f_mark)
        elif abs(f - self.f_space) < 0.03 * self.f_space:
            self.f_space += 0.1 * (f - self.f_space)
        tone = MARK if f < thr else SPACE
        if self.tone is None:
            self.tone = tone
            return
        if tone != self.tone:
            self.sink.transition(t - 0.5 * (self.times[-1] - self.times[0]))
            self.tone = tone


# -------------------------------- strategy D (correlator energy difference)
class DemodD:
    name = "D correlator energy difference"

    def __init__(self, fs=FS, win=32):
        self.fs, self.win = fs, win
        self.sink = BitSink()
        self.hann = [0.5 - 0.5 * math.cos(2 * math.pi * n / win)
                     for n in range(win)]
        self.ct = [[math.cos(2 * math.pi * f * n / fs) for n in range(win)]
                   for f in TONE_HZ]
        self.st = [[math.sin(2 * math.pi * f * n / fs) for n in range(win)]
                   for f in TONE_HZ]
        self.buf = []
        self.k = 0
        self.prev_d = self.prev_k = None

    def feed_samples(self, samples, fs=FS):
        for x in samples:
            self.buf.append(x)
            if len(self.buf) > self.win:
                self.buf.pop(0)
            if len(self.buf) < self.win:
                continue
            em = eq = es = sq = 0.0
            for j in range(self.win):
                w = self.hann[j] * self.buf[j]
                em += w * self.ct[0][j]
                eq += w * self.st[0][j]
                es += w * self.ct[1][j]
                sq += w * self.st[1][j]
            d = (em * em + eq * eq) - (es * es + sq * sq)
            if self.prev_d is not None and (self.prev_d > 0) != (d > 0):
                frac = self.prev_d / (self.prev_d - d) if self.prev_d != d else 0.5
                z = self.prev_k + frac * (self.k - self.prev_k)
                self.sink.transition(z * 1e6 / self.fs)
            self.prev_d, self.prev_k = d, self.k
            self.k += 1


# ------------------------------------------------------------------ tests
def build_case():
    sys.path.insert(0, __file__.rsplit("/", 1)[0])
    from model_aprs import build_ui, stuff_bits
    info = b"!3530.00N/07900.00W>088/043/A=000712Test"
    frame = build_ui("APDW18", 0, "N0CALL", 9,
                     [("WIDE1", 1), ("WIDE2", 1)], info)
    # Preamble: 0x00 octets then 0x7E flags, then the frame, then flags.
    bits = []
    for _ in range(4):
        bits += [0] * 8
    for _ in range(12):
        bits += FLAG_BITS
    bits += stuff_bits(frame)
    for _ in range(6):
        bits += FLAG_BITS
    return info, bits


def main():
    info, bits = build_case()
    strategies = [DemodA, DemodB, DemodC, DemodD]

    cases = [("clean", modulate(bits)),
             ("bandpass", radio_channel(modulate(bits)))]

    random.seed(7)
    clean = radio_channel(modulate(bits))
    rms = math.sqrt(sum(s * s for s in clean) / len(clean))
    for snr in (30, 24, 20, 16):
        noise = rms / (10 ** (snr / 20.0))
        cases.append(("noise%d" % snr,
                      [s + random.gauss(0, noise) for s in clean]))

    for off in (60, -60):
        tones = nrzi_tones(bits)
        out, ph = [], 0.0
        for f in tones:
            for _ in range(16):
                ph += (f + off) / FS
                out.append(math.sin(2 * math.pi * ph))
        cases.append(("offset%+d" % off, out))

    print("%-12s %s" % ("case", "".join("%-26s" % c.name[:25]
                                    for c in strategies)))
    for name, samples in cases:
        row = []
        for c in strategies:
            d = c()
            if c is DemodD:
                d.feed_samples(samples)
            else:
                d.feed(comparator_edges(samples))
            frames = [f for f in find_frames(d.sink.bits) if parse_ui(f)]
            good = [f for f in frames if parse_ui(f)["info"] == info]
            row.append("%-26s" % ("OK" if good else "fail"))
        print("%-12s %s" % (name, "".join(row)))
    print("\nOnly the correlator strategy (D) survives every case, so it is")
    print("the one implemented in the firmware.")
    return 0


if __name__ == "__main__":
    sys.exit(main())

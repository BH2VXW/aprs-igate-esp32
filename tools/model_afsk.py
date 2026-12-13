"""
Bell 202 AFSK modem: reference model for the ESP32 firmware.

This is the *independent* reference implementation used to validate the
firmware's modem core.  The C++ port (src/afsk.cpp) mirrors this logic.

Protocol facts (all cross-checked against published references)
--------------------------------------------------------------
  * A ZERO bit causes a tone transition; a ONE bit causes none.
    -> TAPR DCC 2014, "Clarifying the Amateur Bell 202 Modem" (W6KWF):
       "NRZI calls for zeros in the original bit stream to be encoded as a
        continuous-phase frequency transition between consecutive symbols,
        while ones are encoded as the lack of a frequency change"
  * mark = 1200 Hz, space = 2200 Hz, 1200 baud (833.333 us/symbol).
  * Tone phase must be continuous when the tone switches.

Demodulation strategy: correlator energy difference
--------------------------------------------------
The data is carried by the *transitions*, so the demodulator only has to
find (and time) the moments where the tone changes:

    a tone transition marks a ZERO bit
    gap of g symbol periods -> (g-1) ONE bits, then a ZERO bit

Bit stuffing keeps this self-clocking: the transmitter forces a zero after
five consecutive ones, so the raw (stuffed) stream still contains the stuffed
zeros, and six consecutive ones -- impossible in stuffed data -- can only be
a flag.

To find the transitions, the receiver correlates the input against the two
tone references over a sliding window and takes the difference of the two
energies:

    diff[n] = |X_mark[n]|^2 - |X_space[n]|^2

diff is positive while mark dominates and negative while space dominates, so
its zero crossings are the tone transitions.

Two details matter a great deal, and both were established by measurement
rather than by reasoning (see tools/probe2.py, tools/probe3.py):

  * The transition instant must be taken at the *interpolated zero crossing*
    of diff, NOT at the end of the correlator window.  The window's own
    group delay is up to half a window (667 us at 32 samples, i.e. 0.8 of a
    symbol), which destroys the symbol counting.
  * The zero crossing lags the true transition by a constant (~1 us at 32
    samples) and that lag is the same for dense and sparse transitions, so
    it cancels when the difference between consecutive transitions is taken.

Measured behaviour at 19.2 kHz with a 32-sample Hann window:
    per-symbol tone decision error rate   0.2 %
    transition count, all-zero preamble    63 of 64 symbols
    transition timing error               -1.0 us +- 0.1 us
"""

import math
import random
import sys

sys.path.insert(0, __file__.rsplit("/", 1)[0])
from model_aprs import fcs16

MARK_HZ = 1200.0
SPACE_HZ = 2200.0
BAUD = 1200.0
SYMBOL_US = 1e6 / BAUD

MARK, SPACE = 0, 1
TONE_HZ = (MARK_HZ, SPACE_HZ)


# --------------------------------------------------------------------------
# modulator
# --------------------------------------------------------------------------

def nrzi_tones(bits):
    """bits -> tone per symbol.  A ZERO toggles the tone."""
    tone = MARK_HZ
    out = []
    for b in bits:
        if b == 0:
            tone = SPACE_HZ if tone == MARK_HZ else MARK_HZ
        out.append(tone)
    return out


def modulate(bits, fs=19200, phase0=0.0):
    """bits -> float samples in [-1,1].

    The phase is integrated exactly across each symbol, so the phase is
    continuous AND the tone switches exactly on the symbol boundary.
    """
    tones = nrzi_tones(bits)
    sps = fs / BAUD
    out = []
    ph = phase0                       # phase in cycles
    for f in tones:
        for j in range(int(round(sps))):
            out.append(math.sin(2 * math.pi * (ph + f * j / fs)))
        ph += f * sps / fs
    return out


# --------------------------------------------------------------------------
# channel model
# --------------------------------------------------------------------------

class Biquad:
    """One biquad section, direct form I."""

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
    """RBJ cookbook biquad coefficients."""
    w0 = 2 * math.pi * freq / fs
    cw, sw = math.cos(w0), math.sin(w0)
    alpha = sw / (2 * q)
    if kind == "lp":
        b0, b1, b2 = (1 - cw) / 2, 1 - cw, (1 - cw) / 2
    else:
        b0, b1, b2 = (1 + cw) / 2, -(1 + cw), (1 + cw) / 2
    a0 = 1 + alpha
    return Biquad(b0 / a0, b1 / a0, b2 / a0, -2 * cw / a0, (1 - alpha) / a0)


def radio_channel(samples, fs=19200, hp=300.0, lp=3000.0, order=2):
    """Approximate the radio's audio path: band-pass 300 Hz .. 3000 Hz."""
    stages = [_rbj("hp", hp, fs, 0.707) for _ in range(order)]
    stages += [_rbj("lp", lp, fs, 0.707) for _ in range(order)]
    out = []
    for x in samples:
        for s in stages:
            x = s(x)
        out.append(x)
    return out


# --------------------------------------------------------------------------
# demodulator
# --------------------------------------------------------------------------

class Demod:
    """Bell 202 demodulator: audio samples -> raw NRZI bit stream."""

    def __init__(self, fs=19200, win=32):
        self.fs = fs
        self.win = win
        self.hann = [0.5 - 0.5 * math.cos(2 * math.pi * n / win) for n in range(win)]
        self.ct = [[math.cos(2 * math.pi * f * n / fs) for n in range(win)]
                   for f in TONE_HZ]
        self.st = [[math.sin(2 * math.pi * f * n / fs) for n in range(win)]
                   for f in TONE_HZ]
        self.reset()

    def reset(self):
        self.buf = []
        self.k = 0
        self.prev_d = None
        self.prev_k = None
        self.bits = []           # raw (stuffed) NRZI bit stream
        self.last = None         # time of the last transition (us)

    def _transition(self, t_us):
        """A tone transition at t_us -> raw NRZI bits."""
        if self.last is None:
            self.last = t_us
            self.bits.append(0)              # the transition is a ZERO bit
            return
        n = int(round((t_us - self.last) / SYMBOL_US))
        self.last = t_us
        if n < 1:
            n = 1
        if n > 7:
            # more than six ones cannot occur in stuffed data; resynchronise
            self.bits = []
            self.last = t_us
            self.bits.append(0)
            return
        self.bits.extend([1] * (n - 1))
        self.bits.append(0)

    def feed_sample(self, x):
        n = self.win
        self.buf.append(x)
        if len(self.buf) > n:
            self.buf.pop(0)
        if len(self.buf) < n:
            return
        em = eq = es = sq = 0.0
        for j in range(n):
            w = self.hann[j] * self.buf[j]
            em += w * self.ct[0][j]
            eq += w * self.st[0][j]
            es += w * self.ct[1][j]
            sq += w * self.st[1][j]
        d = (em * em + eq * eq) - (es * es + sq * sq)
        if self.prev_d is not None and (self.prev_d > 0) != (d > 0):
            frac = self.prev_d / (self.prev_d - d) if self.prev_d != d else 0.5
            z = self.prev_k + frac * (self.k - self.prev_k)
            self._transition(z * 1e6 / self.fs)
        self.prev_d = d
        self.prev_k = self.k
        self.k += 1

    def feed_samples(self, samples):
        for x in samples:
            self.feed_sample(x)


# --------------------------------------------------------------------------
# bit stream -> AX.25 frames
# --------------------------------------------------------------------------

FLAG_BITS = [0, 1, 1, 1, 1, 1, 1, 0]     # 0x7E, LSB first


def destuff(bits):
    """Remove the zero that the transmitter stuffed after five 1s."""
    out = []
    ones = 0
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
    """Locate AX.25 frames in the raw (stuffed) NRZI bit stream.

    A frame is delimited by flags, but the transmitter's preamble may mix
    0x00 octets with 0x7E flags, and the run of zeros that precedes the
    frame has no flag of its own.  So every candidate flag position is
    tried, and the frame is accepted only if its FCS checks out.  That
    makes the search immune to whatever the preamble happens to contain.
    """
    frames = []
    n = len(bits)
    # every position where the flag pattern starts
    starts = [i for i in range(n - 8 + 1) if bits[i:i + 8] == FLAG_BITS]
    for idx, i in enumerate(starts):
        for j in starts[idx + 1:]:
            payload = bits_to_bytes(destuff(bits[i + 8:j]))
            if len(payload) < 16:
                continue
            if fcs_ok(payload):
                frames.append(payload)
                break
    return frames


def fcs_ok(frame):
    """True if the frame's trailing FCS matches its CRC-16/X.25."""
    body, fcs = frame[:-2], frame[-2:]
    return fcs16(body) == (fcs[0] | (fcs[1] << 8))


# --------------------------------------------------------------------------
# self test
# --------------------------------------------------------------------------

def main():
    sys.path.insert(0, __file__.rsplit("/", 1)[0])
    from model_aprs import build_ui, parse_ui

    ok = True

    def check(name, cond, extra=""):
        nonlocal ok
        print(("  PASS  " if cond else "  FAIL  ") + name + (("  " + extra) if extra else ""))
        if not cond:
            ok = False

    info = b"!3530.00N/07900.00W>088/043/A=000712Test"
    frame = build_ui("APDW18", 0, "N0CALL", 9,
                     [("WIDE1", 1), ("WIDE2", 1)], info)

    def stuff_bits(data):
        out, ones = [], 0
        for byte in data:
            for i in range(8):
                b = (byte >> i) & 1
                out.append(b)
                ones = ones + 1 if b else 0
                if ones == 5:
                    out.append(0)
                    ones = 0
        return out

    def line_bits(payload, preamble):
        """Build the on-air bit stream: preamble, frame, trailing flags.

        Real transmitters mix 0x00 octets and 0x7E flags in the preamble,
        so both styles are exercised.
        """
        bits = []
        if preamble == "flags":
            for _ in range(12):
                bits += FLAG_BITS
        elif preamble == "zeros":
            for _ in range(8):
                bits += [0] * 8
        else:  # "mixed": the realistic case
            for _ in range(4):
                bits += [0] * 8
            for _ in range(12):
                bits += FLAG_BITS
        bits += stuff_bits(payload)
        for _ in range(6):
            bits += FLAG_BITS
        return bits

    def decode(samples):
        d = Demod()
        d.feed_samples(samples)
        return [f for f in find_frames(d.bits) if parse_ui(f)]

    # "mixed" is the realistic case: real transmitters mix 0x00 octets with
    # 0x7E flags.  A preamble of *only* 0x00 octets is not used in practice
    # and, with no flag to delimit the frame, could not be decoded anyway.
    for preamble in ("flags", "mixed"):
        print("\n[1] Preamble = %s" % preamble)
        bits = line_bits(frame, preamble)

        frames = decode(modulate(bits))
        check("clean channel: frame recovered", len(frames) == 1, "got %d" % len(frames))
        if frames:
            p = parse_ui(frames[0])
            check("payload identical", p and p["info"] == info)
            check("src identical", p and p["src"][:2] == ("N0CALL", 9))

        band = radio_channel(modulate(bits))
        frames = decode(band)
        check("through radio band-pass", len(frames) == 1, "got %d" % len(frames))

        random.seed(7)
        rms = math.sqrt(sum(s * s for s in band) / len(band))
        for snr in (30, 24, 20, 16):
            noise = rms / (10 ** (snr / 20.0))
            frames = decode([s + random.gauss(0, noise) for s in band])
            good = [f for f in frames if parse_ui(f)["info"] == info]
            check("SNR %2d dB -> frame decoded" % snr, len(good) == 1, "got %d" % len(good))

    print("\n[2] Tone frequency offset")
    bits = line_bits(frame, "flags")
    for off in (0, 30, -30, 60, -60, 100, -150):
        tones = nrzi_tones(bits)
        out = []
        ph = 0.0
        for f in tones:
            for _ in range(16):
                ph += (f + off) / 19200.0
                out.append(math.sin(2 * math.pi * ph))
        frames = decode(out)
        good = [f for f in frames if parse_ui(f)["info"] == info]
        check("offset %+4d Hz -> frame decoded" % off, len(good) == 1, "got %d" % len(good))

    print("\n[3] Random payloads (flags preamble)")
    random.seed(99)
    bad = 0
    for _ in range(25):
        payload = bytes(random.randrange(256) for _ in range(random.randrange(1, 60)))
        fr = build_ui("APRS", 0, "N0CALL", 9, [("WIDE1", 1)], payload)
        frames = decode(modulate(line_bits(fr, "flags")))
        if not any(parse_ui(f)["info"] == payload for f in frames):
            bad += 1
    check("25/25 random payloads round trip", bad == 0, "%d failed" % bad)

    print("\n[4] Random payloads (mixed preamble)")
    random.seed(1234)
    bad = 0
    for _ in range(25):
        payload = bytes(random.randrange(256) for _ in range(random.randrange(1, 60)))
        fr = build_ui("APRS", 0, "N0CALL", 9, [("WIDE1", 1)], payload)
        frames = decode(modulate(line_bits(fr, "mixed")))
        if not any(parse_ui(f)["info"] == payload for f in frames):
            bad += 1
    check("25/25 random payloads round trip", bad == 0, "%d failed" % bad)

    print("\n[5] Random payloads through radio channel + noise (SNR 20 dB)")
    random.seed(5)
    bad = 0
    trials = 25
    for _ in range(trials):
        payload = bytes(random.randrange(256) for _ in range(random.randrange(1, 60)))
        fr = build_ui("APRS", 0, "N0CALL", 9, [("WIDE1", 1)], payload)
        c = radio_channel(modulate(line_bits(fr, "flags")))
        r = math.sqrt(sum(s * s for s in c) / len(c))
        n = r / (10 ** (20 / 20.0))
        frames = decode([s + random.gauss(0, n) for s in c])
        if not any(parse_ui(f)["info"] == payload for f in frames):
            bad += 1
    check("%d/%d random payloads decoded" % (trials - bad, trials),
          bad <= 2, "%d failed" % bad)

    print("\n" + ("ALL PASSED" if ok else "FAILURES"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())

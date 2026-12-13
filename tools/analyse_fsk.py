"""Analyse the zero-crossing structure of Bell 202 FSK for the cases that
matter to the demodulator:

  * a run of ZERO bits (tone flips every symbol)  -> dense transitions
  * a flag (0x7E)                                  -> sparse transitions
  * an isolated ZERO bit                            -> one transition

The output tells us which interval lengths can occur and whether the tone
switch can be located exactly from the crossing times alone.
"""
import math
import sys

MARK_HZ, SPACE_HZ, BAUD = 1200.0, 2200.0, 1200.0
H_MARK = 1e6 / (2 * MARK_HZ)
H_SPACE = 1e6 / (2 * SPACE_HZ)
SYMBOL_US = 1e6 / BAUD

FS = 19200
SPS = 16


def tones_for_bits(bits, start_mark=True):
    """NRZI: a ZERO flips the tone."""
    t = MARK_HZ if start_mark else SPACE_HZ
    out = []
    for b in bits:
        if b == 0:
            t = SPACE_HZ if t == MARK_HZ else MARK_HZ
        out.append(t)
    return out


def synth(tones):
    out, ph = [], 0.0
    for f in tones:
        for _ in range(SPS):
            ph += f / FS
            out.append(math.sin(2 * math.pi * ph))
    return out


def crossings(samples, fs=FS):
    res, prev, prev_t, t, lvl, rising = [], 0.0, 0.0, 0.0, 0, True
    for x in samples:
        if x > 0.02:
            new = 1
        elif x < -0.02:
            new = -1
        else:
            new = lvl
        if new and lvl and new != lvl:
            frac = prev / (prev - x)
            res.append((prev_t + frac * (t - prev_t), rising))
            rising = not rising
        lvl = new
        prev, prev_t = x, t
        t += 1e6 / fs
    return res


def classify(D):
    dm, ds = abs(D - H_MARK), abs(D - H_SPACE)
    if dm <= 15 and dm <= ds:
        return "M"
    if ds <= 15 and ds < dm:
        return "S"
    return "mix"


def report(name, bits):
    print("\n=== %s ===" % name)
    tones = tones_for_bits(bits)
    cs = crossings(synth(tones))
    print("bits      :", "".join(map(str, bits)))
    print("tones     :", "".join("M" if f == MARK_HZ else "S" for f in tones))
    print("intervals :")
    prev_tone = tones[0]
    for i in range(len(cs) - 1):
        D = cs[i + 1][0] - cs[i][0]
        # which tones does this interval overlap?
        print("   %8.2f -> %8.2f  D=%7.2f  %-4s" %
              (cs[i][0], cs[i + 1][0], D, classify(D)))
    # summary
    hist = {}
    for i in range(len(cs) - 1):
        D = round((cs[i + 1][0] - cs[i][0]) / 10) * 10
        hist[D] = hist.get(D, 0) + 1
    print("   histogram:", dict(sorted(hist.items())))


def main():
    report("all zeros (tone flips every symbol)", [0] * 12)
    report("flag 0x7E = 01111110 (LSB first)", [0, 1, 1, 1, 1, 1, 1, 0] * 2)
    report("isolated zero between ones", [1, 1, 1, 0, 1, 1, 1, 1])
    report("alternating 0101", [0, 1, 0, 1, 0, 1, 0, 1])
    return 0


if __name__ == "__main__":
    sys.exit(main())

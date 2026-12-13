"""Dump the demodulator's internal decisions next to ground truth."""
import math
import sys
sys.path.insert(0, __file__.rsplit("/", 1)[0])
from model_afsk import (modulate, nrzi_tones, comparator_edges, MARK_HZ,
                         SPACE_HZ, H_MARK, H_SPACE, SYMBOL_US)


def run(bits, label):
    tones = nrzi_tones(bits)
    fs = 19200
    samples = modulate(bits, fs)
    edges = comparator_edges(samples, fs)

    def sym_tone(t_us):
        """Tone during the symbol containing t_us."""
        k = int(round(t_us / SYMBOL_US))
        k = max(0, min(k, len(tones) - 1))
        return tones[k]

    print("\n=== %s ===" % label)
    print("symbols:", "".join("M" if f == MARK_HZ else "S" for f in tones))
    print("edges:", len(edges))
    hdr = "  %-3s %-9s %-8s %-5s %-4s %-4s %-7s %-9s"
    print(hdr % ("i", "t_us", "D", "cls", "tb", "ta", "kind", "u_solve"))
    for i in range(1, len(edges)):
        t0, t1 = edges[i - 1][0], edges[i][0]
        D = t1 - t0
        tb = sym_tone(t0 + 1)
        ta = sym_tone(t1 - 1)
        if abs(D - H_MARK) <= 18 and abs(D - H_MARK) < abs(D - H_SPACE):
            cls = "M"
        elif abs(D - H_SPACE) <= 18 and abs(D - H_SPACE) < abs(D - H_MARK):
            cls = "S"
        else:
            cls = "mix"
        kind = "same" if tb == ta else "SWITCH"
        u = "-"
        if tb != ta:
            f1 = MARK_HZ if tb == MARK_HZ else SPACE_HZ
            f2 = MARK_HZ if ta == MARK_HZ else SPACE_HZ
            uu = (0.5e6 - f2 * D) / (f1 - f2)
            vv = D - uu
            h1 = H_MARK if f1 == MARK_HZ else H_SPACE
            h2 = H_SPACE if f2 == SPACE_HZ else H_MARK
            ok = (0 < uu <= h1) and (0 < vv <= h2)
            u = "%.1f%s" % (uu, "" if ok else " INVALID")
        print(hdr % (i, "%.1f" % t1, "%.2f" % D, cls,
                     "M" if tb == MARK_HZ else "S",
                     "M" if ta == MARK_HZ else "S", kind, u))


def main():
    from model_aprs import build_ui, line_bits
    info = b"!3530.00N/07900.00W>088/043/A=000712Test"
    frame = build_ui("APDW18", 0, "N0CALL", 9,
                     [("WIDE1", 1), ("(" + "WIDE2" + ")", 1)], info)
    bits = line_bits(frame)

    run(bits[:40], "first 40 symbols (0x00 preamble then flags)")
    run([0] * 12, "12 zeros (tone flips every symbol)")
    run([0, 1, 1, 1, 1, 1, 1, 0] * 2, "two flags")
    return 0


if __name__ == "__main__":
    sys.exit(main())

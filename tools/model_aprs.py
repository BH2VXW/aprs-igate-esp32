"""
AX.25 protocol layer: reference model for the ESP32 firmware.

This is the *independent* reference implementation used to validate the
firmware's AX.25 codec (src/ax25.cpp).  The modem lives in model_afsk.py.

Everything here has been checked byte-for-byte against the worked example in
"APRS Packet Anatomy" (N4LLZ):

    N0CALL-9>APDW18,WIDE1-1,WIDE2-1:!3530.00N/07900.00W>088/043/A=000712Test

    Destination APDW18   82 A0 88 AE 62 70 E0
    Source      N0CALL-9 9C 60 86 82 98 98 72
    Digi        WIDE1-1  AE 92 88 8A 62 40 62
    Digi        WIDE2-1  AE 92 88 8A 64 40 63
    Control/PID        03 F0
    FCS                 0xFC52, transmitted low byte first (52 FC)

Protocol facts
--------------
  * The frame check sequence is CRC-16/X.25: polynomial 0x1021 reflected
    (0x8408), init 0xFFFF, final xor 0xFFFF, computed over every byte from
    the first address byte through the last information byte, and sent
    low byte first.
  * Every address is 7 bytes: six call-sign characters shifted left one bit
    and padded with spaces, then an SSID byte laid out as

        bit:  7   6   5   4   3   2   1   0
              C   R   R   S   S   S   S   E

    C = command/response bit (set on the destination for UI frames),
    R R = reserved (set to 1), SSSS = SSID 0..15,
    E = address extension bit, set on the last address of the frame.
  * Bytes go out least significant bit first.
  * A zero bit is stuffed after five consecutive one bits; the receiver
    removes a zero that follows five ones.
"""

import sys

FLAG = 0x7E
FLAG_BITS = [0, 1, 1, 1, 1, 1, 1, 0]     # 0x7E, LSB first


# --------------------------------------------------------------------------
# FCS
# --------------------------------------------------------------------------

def fcs16(data: bytes) -> int:
    """CRC-16/X.25 over data.

    Reflected polynomial 0x8408, init 0xFFFF, final xor 0xFFFF.
    Verified: the published example above yields 0xFC52.
    """
    crc = 0xFFFF
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = (crc >> 1) ^ 0x8408 if crc & 1 else crc >> 1
    return crc ^ 0xFFFF


# --------------------------------------------------------------------------
# addresses
# --------------------------------------------------------------------------

def enc_addr(call: str, ssid: int, c_bit: bool, h_bit: bool, last: bool) -> bytes:
    """Encode one 7-byte AX.25 address."""
    call = (call + "      ")[:6]
    out = bytes(((ord(c) << 1) & 0xFE) for c in call)
    b = 0x60 | ((ssid & 0x0F) << 1)
    if c_bit:
        b |= 0x80
    if h_bit:
        b |= 0x80
    if last:
        b |= 0x01
    return out + bytes([b])


def dec_addr(raw: bytes):
    """Decode one 7-byte AX.25 address -> (call, ssid, c_bit, h_bit, last)."""
    call = "".join(chr((b >> 1) & 0x7F) for b in raw[:6]).strip()
    b = raw[6]
    return call, (b >> 1) & 0x0F, bool(b & 0x80), bool(b & 0x40), bool(b & 0x01)


# --------------------------------------------------------------------------
# frames
# --------------------------------------------------------------------------

def build_ui(dst: str, dst_ssid: int, src: str, src_ssid: int,
             path, info: bytes) -> bytes:
    """Build a complete AX.25 UI frame (addresses..info..FCS)."""
    path = list(path)
    addrs = [enc_addr(dst, dst_ssid, True, False, False),
             enc_addr(src, src_ssid, False, False, len(path) == 0)]
    for i, (c, s) in enumerate(path):
        addrs.append(enc_addr(c, s, False, False, i == len(path) - 1))
    body = b"".join(addrs) + bytes([0x03, 0xF0]) + info
    crc = fcs16(body)
    return body + bytes([crc & 0xFF, (crc >> 8) & 0xFF])


def parse_ui(frame: bytes):
    """Parse a UI frame; returns None if the FCS does not match."""
    if len(frame) < 16:
        return None
    body, fcs_rx = frame[:-2], frame[-2:]
    if fcs16(body) != (fcs_rx[0] | (fcs_rx[1] << 8)):
        return None
    off = 0
    addrs = []
    while off < len(body):
        a = body[off:off + 7]
        if len(a) < 7:
            return None
        addrs.append(dec_addr(a))
        off += 7
        if a[6] & 0x01:
            break
    if len(addrs) < 2:
        return None
    ctrl, pid = body[off], body[off + 1]
    info = body[off + 2:]
    return {"dst": addrs[0], "src": addrs[1], "path": addrs[2:],
            "ctrl": ctrl, "pid": pid, "info": info}


# --------------------------------------------------------------------------
# bit stuffing
# --------------------------------------------------------------------------

def stuff_bits(data: bytes):
    """Insert a zero after every five consecutive ones."""
    out = []
    ones = 0
    for byte in data:
        for i in range(8):
            b = (byte >> i) & 1
            out.append(b)
            ones = ones + 1 if b else 0
            if ones == 5:
                out.append(0)
                ones = 0
    return out


def destuff_bits(bits):
    """Remove the zero that follows five consecutive ones."""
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
    """Pack bits (LSB first) into bytes."""
    return bytes(sum(b << i for i, b in enumerate(bits[k:k + 8]))
                 for k in range(0, len(bits) - 7, 8))


def bytes_to_bits(data: bytes):
    """Unpack bytes into bits, LSB first."""
    bits = []
    for byte in data:
        for i in range(8):
            bits.append((byte >> i) & 1)
    return bits


def stuff_bytes(data: bytes) -> bytes:
    """Stuff bits and pack back to bytes.

    NOTE: stuffing is a BIT-stream operation -- a stuffed zero can land
    anywhere, including across a byte boundary -- so the result may be
    longer than the input.  Unstuffing must therefore also work on the bit
    stream, not on byte boundaries.
    """
    return bits_to_bytes(stuff_bits(data))


def destuff_bytes(data: bytes) -> bytes:
    """Unstuff a bit stream that was packed into bytes."""
    return bits_to_bytes(destuff_bits(bytes_to_bits(data)))


# --------------------------------------------------------------------------
# TNC2 text format (what APRS-IS speaks)
# --------------------------------------------------------------------------

def to_tnc2(frame: dict) -> str:
    """Render a parsed frame as a TNC2 text line (no trailing CRLF)."""
    def one(a):
        call, ssid = a[0], a[1]
        return call if ssid == 0 else "%s-%d" % (call, ssid)

    src = one(frame["src"])
    dst = one(frame["dst"])
    path = ",".join(one(a) for a in frame["path"])
    info = frame["info"].decode("latin-1")
    if path:
        return "%s>%s,%s:%s" % (src, dst, path, info)
    return "%s>%s:%s" % (src, dst, info)


def from_tnc2(text: str):
    """Parse a TNC2 text line -> (src, ssid, dst, dst_ssid, path, info)."""
    text = text.strip("\r\n")
    head, _, info = text.partition(":")
    src_s, _, dst_s = head.partition(">")
    dst_s, _, path_s = dst_s.partition(",")
    path = []
    for p in path_s.split(","):
        if not p:
            continue
        call, _, ss = p.partition("-")
        path.append((call, int(ss) if ss.isdigit() else 0))
    src_call, _, src_ss = src_s.partition("-")
    dst_call, _, dst_ss = dst_s.partition("-")
    return (src_call, int(src_ss) if src_ss.isdigit() else 0,
            dst_call, int(dst_ss) if dst_ss.isdigit() else 0,
            path, info)


# --------------------------------------------------------------------------
# self test
# --------------------------------------------------------------------------

def main():
    ok = True

    def check(name, cond, extra=""):
        nonlocal ok
        print(("  PASS  " if cond else "  FAIL  ") + name + (("  " + extra) if extra else ""))
        if not cond:
            ok = False

    print("[1] Published worked example")
    hdr = bytes.fromhex(
        "82A088AE6270E0"   # dest  APDW18
        "9C608682989872"   # src   N0CALL-9
        "AE92888A624062"   # digi  WIDE1-1
        "AE92888A644063")  # digi  WIDE2-1 (last address, E=1)
    info = b"!3530.00N/07900.00W>088/043/A=000712Test"
    frame = hdr + bytes([0x03, 0xF0]) + info
    crc = fcs16(frame)
    check("FCS == 0xFC52", crc == 0xFC52, "got 0x%04X" % crc)
    check("wire order is low byte first (52 FC)",
          bytes([crc & 0xFF, crc >> 8]) == b"\x52\xfc")

    print("\n[2] Address encoding")
    check("dest APDW18", enc_addr("APDW18", 0, True, False, False).hex().upper() == "82A088AE6270E0")
    check("src N0CALL-9", enc_addr("N0CALL", 9, False, False, False).hex().upper() == "9C608682989872")
    check("digi WIDE1-1", enc_addr("WIDE1", 1, False, False, False).hex().upper() == "AE92888A624062")
    check("digi WIDE2-1 (last)", enc_addr("WIDE2", 1, False, False, True).hex().upper() == "AE92888A644063")

    print("\n[3] Build / parse round trip")
    f = build_ui("APDW18", 0, "N0CALL", 9, [("WIDE1", 1), ("WIDE2", 1)], info)
    check("byte-identical to the published frame", f == frame + b"\x52\xfc")
    p = parse_ui(f)
    check("parse src", p and p["src"][:2] == ("N0CALL", 9))
    check("parse dst", p and p["dst"][:2] == ("APDW18", 0))
    check("parse path", p and [(a[0], a[1]) for a in p["path"]] == [("WIDE1", 1), ("WIDE2", 1)])
    check("parse info", p and p["info"] == info)
    bad = bytearray(f)
    bad[30] ^= 0x01
    check("corrupted frame is rejected", parse_ui(bytes(bad)) is None)

    print("\n[4] Bit stuffing")
    # stuffing works on the bit stream, so a stuffed zero may fall across a
    # byte boundary; the round trip is therefore checked bit-wise.
    payload = b"\xff\xff\x00\xff"
    want = bytes_to_bits(payload)
    check("stuff/destuff round trip (bit stream)",
          destuff_bits(stuff_bits(payload)) == want)
    stuffed = stuff_bits(bytes(range(256)))
    check("no six-ones run survives stuffing",
          not any(all(b == 1 for b in stuffed[k:k + 6])
                  for k in range(len(stuffed) - 5)))

    print("\n[5] TNC2 text format")
    t = to_tnc2(p)
    check("round trip", t == "N0CALL-9>APDW18,WIDE1-1,WIDE2-1:" + info.decode())
    back = from_tnc2(t)
    check("parse back", back[0] == "N0CALL" and back[1] == 9
          and back[2] == "APDW18" and back[3] == 0
          and [(c, s) for c, s in back[4]] == [("WIDE1", 1), ("WIDE2", 1)])

    print("\n" + ("ALL PASSED" if ok else "FAILURES PRESENT"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())

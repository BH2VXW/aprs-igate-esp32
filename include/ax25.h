/*
 * ax25.h - AX.25 UI frame codec.
 *
 * Ported from tools/model_aprs.py, which is the reference implementation
 * and has been checked byte-for-byte against the published worked example
 * in "APRS Packet Anatomy" (N4LLZ):
 *
 *   N0CALL-9>APDW18,WIDE1-1,WIDE2-1:!3530.00N/07900.00W>088/043/A=000712Test
 *
 *   dest APDW18    82 A0 88 AE 62 70 E0
 *   src  N0CALL-9  9C 60 86 82 98 98 72
 *   WIDE1-1        AE 92 88 8A 62 40 62
 *   WIDE2-1        AE 92 88 8A 64 40 63   (E bit set: last address)
 *   FCS            0xFC52, sent low byte first (52 FC)
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace ax25 {

constexpr size_t kMaxFrame = 512;
constexpr size_t kMaxDigis = 8;

struct Address {
    char call[7];      // NUL-terminated, space padded
    uint8_t ssid;
    bool h_bit;        // has-been-repeated (digipeater only)
};

struct Frame {
    Address dst;
    Address src;
    Address path[kMaxDigis];
    uint8_t path_count;
    uint8_t control;   // 0x03 = UI
    uint8_t pid;       // 0xF0 = no layer 3
    uint8_t info_len;
    uint8_t info[kMaxFrame];
};

/* CRC-16/X.25: reflected poly 0x8408, init 0xFFFF, final xor 0xFFFF. */
uint16_t fcs16(const uint8_t *data, size_t len);

/* Encode one 7-byte address.  c_bit sets the command/response bit and
 * h_bit the has-been-repeated bit; both live in bit 7 of the SSID byte. */
void encode_address(uint8_t out[7], const char *call, uint8_t ssid,
                    bool c_bit, bool h_bit, bool last);

/* Decode one 7-byte address. */
void decode_address(const uint8_t in[7], Address &out);

/* Build a complete UI frame (addresses..info..FCS) into out.
 * Returns the frame length, or 0 if it does not fit. */
size_t build_ui(uint8_t *out, size_t cap,
                const char *dst, uint8_t dst_ssid,
                const char *src, uint8_t src_ssid,
                const Address *path, uint8_t path_count,
                const uint8_t *info, uint8_t info_len);

/* Parse a UI frame.  Returns false if the FCS does not match. */
bool parse_ui(const uint8_t *frame, size_t len, Frame &out);

/* Bit stuffing on a bit stream: a zero is inserted after five ones.
 * Returns the number of bits written. */
size_t stuff_bits(const uint8_t *data, size_t len, uint8_t *out, size_t cap_bits);

/* Remove stuffed zeros.  Returns the number of bits written. */
size_t destuff_bits(const uint8_t *in, size_t in_bits, uint8_t *out, size_t cap_bits);

/* Pack a bit stream into bytes, LSB first. */
size_t bits_to_bytes(const uint8_t *bits, size_t nbits, uint8_t *out, size_t cap);

/* Unpack bytes into a bit stream, LSB first. */
size_t bytes_to_bits(const uint8_t *data, size_t len, uint8_t *out, size_t cap_bits);

/* TNC2 text form, as APRS-IS uses it.  Returns the length written. */
size_t to_tnc2(const Frame &f, char *out, size_t cap);

/* Parse a TNC2 line.  Returns false on a malformed line. */
bool from_tnc2(const char *text, Frame &out);

}  // namespace ax25

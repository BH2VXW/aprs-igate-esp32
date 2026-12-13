/*
 * ax25.cpp - AX.25 UI frame codec.
 *
 * See ax25.h for the protocol notes and the reference vectors.
 */
#include "ax25.h"

#include <string.h>

namespace ax25 {

// --------------------------------------------------------------------------
// FCS
// --------------------------------------------------------------------------

uint16_t fcs16(const uint8_t *data, size_t len) {
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc & 1) ? ((crc >> 1) ^ 0x8408) : (crc >> 1);
        }
    }
    return crc ^ 0xFFFF;
}

// --------------------------------------------------------------------------
// addresses
// --------------------------------------------------------------------------

void encode_address(uint8_t out[7], const char *call, uint8_t ssid,
                    bool c_bit, bool h_bit, bool last) {
    char padded[6];
    memset(padded, ' ', sizeof(padded));
    if (call) {
        for (size_t i = 0; i < 6 && call[i]; i++) padded[i] = call[i];
    }
    for (int i = 0; i < 6; i++) {
        out[i] = (uint8_t)(((uint8_t)padded[i] << 1) & 0xFE);
    }
    uint8_t b = 0x60 | (uint8_t)((ssid & 0x0F) << 1);
    if (c_bit) b |= 0x80;
    if (h_bit) b |= 0x80;
    if (last) b |= 0x01;
    out[6] = b;
}

void decode_address(const uint8_t in[7], Address &out) {
    for (int i = 0; i < 6; i++) {
        out.call[i] = (char)((in[i] >> 1) & 0x7F);
    }
    out.call[6] = '\0';
    // trim trailing spaces
    for (int i = 5; i >= 0 && out.call[i] == ' '; i--) out.call[i] = '\0';
    out.ssid = (uint8_t)((in[6] >> 1) & 0x0F);
    out.h_bit = (in[6] & 0x80) != 0;
}

// --------------------------------------------------------------------------
// frames
// --------------------------------------------------------------------------

size_t build_ui(uint8_t *out, size_t cap,
                const char *dst, uint8_t dst_ssid,
                const char *src, uint8_t src_ssid,
                const Address *path, uint8_t path_count,
                const uint8_t *info, uint8_t info_len) {
    size_t need = 7 + 7 + 7 * (size_t)path_count + 2 + info_len + 2;
    if (need > cap || path_count > kMaxDigis) return 0;

    size_t off = 0;
    encode_address(out + off, dst, dst_ssid, true, false, path_count == 0);
    off += 7;
    encode_address(out + off, src, src_ssid, false, false, path_count == 0);
    off += 7;
    for (uint8_t i = 0; i < path_count; i++) {
        encode_address(out + off, path[i].call, path[i].ssid, false,
                      path[i].h_bit, i == path_count - 1);
        off += 7;
    }
    out[off++] = 0x03;   // UI
    out[off++] = 0xF0;   // no layer 3
    if (info_len) {
        memcpy(out + off, info, info_len);
        off += info_len;
    }
    uint16_t crc = fcs16(out, off);
    out[off++] = (uint8_t)(crc & 0xFF);       // low byte first
    out[off++] = (uint8_t)((crc >> 8) & 0xFF);
    return off;
}

bool parse_ui(const uint8_t *frame, size_t len, Frame &out) {
    if (len < 16 || len > kMaxFrame) return false;
    const uint8_t *body = frame;
    size_t body_len = len - 2;
    uint16_t crc = fcs16(body, body_len);
    uint16_t rx = (uint16_t)(frame[len - 2] | ((uint16_t)frame[len - 1] << 8));
    if (crc != rx) return false;

    size_t off = 0;
    Address addrs[kMaxDigis + 2];
    uint8_t n = 0;
    while (off + 7 <= body_len && n < kMaxDigis + 2) {
        decode_address(body + off, addrs[n]);
        n++;
        off += 7;
        if (body[off - 1] & 0x01) break;   // E bit: last address
    }
    if (n < 2) return false;

    out.dst = addrs[0];
    out.src = addrs[1];
    out.path_count = (uint8_t)(n - 2);
    for (uint8_t i = 0; i < out.path_count; i++) out.path[i] = addrs[i + 2];
    if (off + 2 > body_len) return false;
    out.control = body[off++];
    out.pid = body[off++];
    out.info_len = (uint8_t)(body_len - off);
    if (out.info_len > kMaxFrame) return false;
    if (out.info_len) memcpy(out.info, body + off, out.info_len);
    return true;
}

// --------------------------------------------------------------------------
// bit stuffing
// --------------------------------------------------------------------------

size_t stuff_bits(const uint8_t *data, size_t len, uint8_t *out, size_t cap_bits) {
    size_t n = 0;
    uint8_t ones = 0;
    for (size_t i = 0; i < len; i++) {
        for (int b = 0; b < 8; b++) {
            if (n >= cap_bits) return 0;
            uint8_t bit = (uint8_t)((data[i] >> b) & 1);
            out[n++] = bit;
            if (bit) {
                ones++;
                if (ones == 5) {
                    if (n >= cap_bits) return 0;
                    out[n++] = 0;
                    ones = 0;
                }
            } else {
                ones = 0;
            }
        }
    }
    return n;
}

size_t destuff_bits(const uint8_t *in, size_t in_bits, uint8_t *out, size_t cap_bits) {
    size_t n = 0;
    uint8_t ones = 0;
    for (size_t i = 0; i < in_bits; i++) {
        if (ones == 5 && in[i] == 0) {
            ones = 0;
            continue;                    // stuffed zero: drop it
        }
        if (n >= cap_bits) return 0;
        out[n++] = in[i];
        if (in[i]) ones++;
        else ones = 0;
    }
    return n;
}

size_t bits_to_bytes(const uint8_t *bits, size_t nbits, uint8_t *out, size_t cap) {
    size_t nbytes = nbits / 8;
    if (nbytes > cap) return 0;
    memset(out, 0, nbytes);
    for (size_t i = 0; i < nbits; i++) {
        if (bits[i]) out[i / 8] |= (uint8_t)(1u << (i % 8));
    }
    return nbytes;
}

size_t bytes_to_bits(const uint8_t *data, size_t len, uint8_t *out, size_t cap_bits) {
    if (len * 8 > cap_bits) return 0;
    size_t n = 0;
    for (size_t i = 0; i < len; i++) {
        for (int b = 0; b < 8; b++) out[n++] = (uint8_t)((data[i] >> b) & 1);
    }
    return n;
}

// --------------------------------------------------------------------------
// TNC2 text
// --------------------------------------------------------------------------

static size_t append_call(char *out, size_t cap, size_t off,
                          const char *call, uint8_t ssid) {
    size_t n = strlen(call);
    if (off + n + 4 >= cap) return off;
    memcpy(out + off, call, n);
    off += n;
    if (ssid) {
        out[off++] = '-';
        if (ssid >= 10) out[off++] = (char)('0' + ssid / 10);
        out[off++] = (char)('0' + ssid % 10);
    }
    out[off] = '\0';
    return off;
}

size_t to_tnc2(const Frame &f, char *out, size_t cap) {
    size_t off = 0;
    if (cap < 8) return 0;
    out[0] = '\0';
    off = append_call(out, cap, off, f.src.call, f.src.ssid);
    if (off + 1 >= cap) return 0;
    out[off++] = '>';
    off = append_call(out, cap, off, f.dst.call, f.dst.ssid);
    for (uint8_t i = 0; i < f.path_count; i++) {
        if (off + 1 >= cap) return 0;
        out[off++] = ',';
        off = append_call(out, cap, off, f.path[i].call, f.path[i].ssid);
    }
    if (off + 1 >= cap) return 0;
    out[off++] = ':';
    for (uint8_t i = 0; i < f.info_len; i++) {
        if (off + 1 >= cap) return 0;
        out[off++] = (char)f.info[i];
    }
    out[off] = '\0';
    return off;
}

/* Parse "CALL[-SSID]" into a call string and SSID. */
static bool split_call(const char *s, size_t len, char *call, size_t call_cap,
                       uint8_t *ssid) {
    size_t i = 0;
    while (i < len && s[i] != '-') i++;
    size_t n = i;
    if (n >= call_cap) return false;
    memcpy(call, s, n);
    call[n] = '\0';
    *ssid = 0;
    if (i < len && s[i] == '-') {
        uint16_t v = 0;
        for (size_t j = i + 1; j < len; j++) {
            if (s[j] < '0' || s[j] > '9') break;
            v = v * 10 + (uint16_t)(s[j] - '0');
        }
        *ssid = (uint8_t)(v & 0x0F);
    }
    return true;
}

bool from_tnc2(const char *text, Frame &out) {
    // split off the information field
    const char *colon = strchr(text, ':');
    if (!colon) return false;
    size_t head_len = (size_t)(colon - text);
    char head[128];
    if (head_len >= sizeof(head)) return false;
    memcpy(head, text, head_len);
    head[head_len] = '\0';

    char *gt = strchr(head, '>');
    if (!gt) return false;
    *gt = '\0';
    char *src = head;
    char *dst = gt + 1;
    char *comma = strchr(dst, ',');
    if (comma) {
        *comma = '\0';
    }

    if (!split_call(src, strlen(src), out.src.call, sizeof(out.src.call),
                    &out.src.ssid)) return false;
    if (!split_call(dst, strlen(dst), out.dst.call, sizeof(out.dst.call),
                    &out.dst.ssid)) return false;

    out.path_count = 0;
    if (comma) {
        char *p = comma + 1;
        while (*p && out.path_count < kMaxDigis) {
            char *c = strchr(p, ',');
            if (c) *c = '\0';
            if (!split_call(p, strlen(p), out.path[out.path_count].call,
                            sizeof(out.path[out.path_count].call),
                            &out.path[out.path_count].ssid)) return false;
            out.path[out.path_count].h_bit = false;
            out.path_count++;
            if (!c) break;
            p = c + 1;
        }
    }
    out.control = 0x03;
    out.pid = 0xF0;
    size_t ilen = strlen(colon + 1);
    if (ilen > kMaxFrame) return false;
    out.info_len = (uint8_t)ilen;
    memcpy(out.info, colon + 1, ilen);
    return true;
}

}  // namespace ax25

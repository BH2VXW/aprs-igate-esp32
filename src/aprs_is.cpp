/*
 * aprs_is.cpp - APRS-IS client and gateway gating rules.
 *
 * See aprs_is.h for the rules implemented here.
 */
#include "aprs_is.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "config.h"

#ifndef HOST_BUILD
#include <strings.h>   // strcasecmp / strncasecmp (POSIX)
#endif

namespace aprsis {

/* Case-insensitive compare that does not depend on <strings.h>. */
static int ci_cmp(const char *a, const char *b) {
    while (*a && *b) {
        char ca = *a, cb = *b;
        if (ca >= 'a' && ca <= 'z') ca = (char)(ca - 'a' + 'A');
        if (cb >= 'a' && cb <= 'z') cb = (char)(cb - 'a' + 'A');
        if (ca != cb) return (int)(unsigned char)ca - (int)(unsigned char)cb;
        a++;
        b++;
    }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

static int ci_ncmp(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        char ca = a[i], cb = b[i];
        if (ca >= 'a' && ca <= 'z') ca = (char)(ca - 'a' + 'A');
        if (cb >= 'a' && cb <= 'z') cb = (char)(cb - 'a' + 'A');
        if (ca != cb) return (int)(unsigned char)ca - (int)(unsigned char)cb;
        if (ca == '\0') break;
    }
    return 0;
}

// --------------------------------------------------------------------------
// passcode
// --------------------------------------------------------------------------

int passcode(const char *callsign) {
    if (!callsign) return -1;

    // Work on the base call sign, upper-cased, without the SSID.
    char base[16];
    size_t n = 0;
    for (size_t i = 0; callsign[i] && n + 1 < sizeof(base); i++) {
        char c = callsign[i];
        if (c == '-') break;
        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
        base[n++] = c;
    }
    base[n] = '\0';
    if (n == 0) return -1;

    // Seed 0x73E2 -- 0x73 is "best regards" in Morse.
    uint16_t hash = 0x73E2;
    size_t i = 0;
    while (i + 1 < n) {
        hash ^= (uint16_t)((uint8_t)base[i] << 8);
        hash ^= (uint8_t)base[i + 1];
        i += 2;
    }
    if (i < n) {
        // Odd length: the last character goes in the high byte.
        hash ^= (uint16_t)((uint8_t)base[i] << 8);
    }
    return (int)(hash & 0x7FFF);
}

size_t build_login(const char *callsign, int pass, const char *filter,
                   char *out, size_t cap) {
    int n;
    if (filter && *filter) {
        n = snprintf(out, cap, "user %s pass %d vers %s %s %s\r\n", callsign, pass,
                     APP_NAME, APP_VERSION, filter);
    } else {
        n = snprintf(out, cap, "user %s pass %d vers %s %s\r\n", callsign, pass,
                     APP_NAME, APP_VERSION);
    }
    if (n < 0 || (size_t)n >= cap) return 0;
    return (size_t)n;
}

// --------------------------------------------------------------------------
// helpers
// --------------------------------------------------------------------------

static bool path_contains(const ax25::Frame &f, const char *token) {
    size_t tlen = strlen(token);
    for (uint8_t i = 0; i < f.path_count; i++) {
        const ax25::Address &a = f.path[i];
        size_t clen = strlen(a.call);
        if (clen < tlen) continue;
        if (ci_ncmp(a.call, token, tlen) == 0) return true;
    }
    return false;
}

/* True if the payload looks like a third-party frame ('}' prefix). */
static bool is_third_party(const ax25::Frame &f) {
    return f.info_len > 0 && f.info[0] == '}';
}

bool may_gate_to_network(const ax25::Frame &frame) {
    // Only UI frames are relayed.
    if (frame.control != 0x03) return false;

    // Packets that came from the network must not be relayed back onto it.
    if (path_contains(frame, "TCPIP") || path_contains(frame, "TCPXX") ||
        path_contains(frame, "NOGATE") || path_contains(frame, "RFONLY")) {
        return false;
    }
    // Generic queries are not worth relaying.
    if (frame.info_len > 0 && frame.info[0] == '?') return false;

    // A third-party frame must carry its third-party header so the network
    // can tell where it really came from.
    if (is_third_party(frame)) {
        // ...which means the path must not contain TCPIP/TCPXX.
        if (path_contains(frame, "TCPIP") || path_contains(frame, "TCPXX")) {
            return false;
        }
    }
    return true;
}

size_t format_for_network(const ax25::Frame &frame, const char *gate_call,
                          bool transmit_capable, char *out, size_t cap) {
    if (!may_gate_to_network(frame)) return 0;

    size_t off = 0;
    // Source
    size_t n = strlen(frame.src.call);
    if (off + n + 8 >= cap) return 0;
    memcpy(out + off, frame.src.call, n);
    off += n;
    if (frame.src.ssid) {
        out[off++] = '-';
        out[off++] = (char)('0' + (frame.src.ssid % 10));
    }
    out[off++] = '>';
    // Destination
    n = strlen(frame.dst.call);
    if (off + n + 8 >= cap) return 0;
    memcpy(out + off, frame.dst.call, n);
    off += n;
    if (frame.dst.ssid) {
        out[off++] = '-';
        out[off++] = (char)('0' + (frame.dst.ssid % 10));
    }
    // Path: keep the digipeaters, then add the q construct.
    for (uint8_t i = 0; i < frame.path_count; i++) {
        if (off + 16 >= cap) return 0;
        out[off++] = ',';
        const ax25::Address &a = frame.path[i];
        n = strlen(a.call);
        memcpy(out + off, a.call, n);
        off += n;
        if (a.ssid) {
            out[off++] = '-';
            out[off++] = (char)('0' + (a.ssid % 10));
        }
        if (a.h_bit) out[off++] = '*';   // already used by a digipeater
    }
    // The q construct identifying this gateway.
    if (off + 16 >= cap) return 0;
    out[off++] = ',';
    out[off++] = 'q';
    out[off++] = transmit_capable ? 'A' : 'O';
    out[off++] = 'R';
    out[off++] = ',';
    n = strlen(gate_call);
    memcpy(out + off, gate_call, n);
    off += n;
    out[off++] = ':';

    // Payload.  A third-party frame keeps its '}' header so the network
    // knows it is a relayed third-party packet; other frames are sent as is.
    for (uint8_t i = 0; i < frame.info_len; i++) {
        if (off + 2 >= cap) return 0;
        out[off++] = (char)frame.info[i];
    }
    out[off] = '\0';
    return off;
}

// --------------------------------------------------------------------------
// network -> radio
// --------------------------------------------------------------------------

bool may_gate_to_radio(const char *tnc2, const char *gate_call) {
    if (!tnc2 || !*tnc2) return false;
    // Skip comments.
    if (tnc2[0] == '#') return false;

    // Parse the header to find the destination.
    const char *colon = strchr(tnc2, ':');
    if (!colon) return false;
    size_t head_len = (size_t)(colon - tnc2);
    char head[128];
    if (head_len >= sizeof(head)) return false;
    memcpy(head, tnc2, head_len);
    head[head_len] = '\0';

    char *gt = strchr(head, '>');
    if (!gt) return false;
    *gt = '\0';
    char *dst = gt + 1;
    char *comma = strchr(dst, ',');
    if (comma) *comma = '\0';

    // Only packets addressed to this gateway are transmitted.  The
    // comparison includes the SSID, so "BG5ESN-1" matches the gateway
    // "BG5ESN-1" but not "BG5ESN-2".
    char dst_full[24];
    size_t n = 0;
    for (size_t i = 0; dst[i] && n + 1 < sizeof(dst_full); i++) {
        if (dst[i] == '*') break;         // path marker, not part of the call
        dst_full[n++] = dst[i];
    }
    dst_full[n] = '\0';

    char gate_full[24];
    n = 0;
    for (size_t i = 0; gate_call && gate_call[i] && n + 1 < sizeof(gate_full); i++) {
        gate_full[n++] = gate_call[i];
    }
    gate_full[n] = '\0';

    return ci_cmp(dst_full, gate_full) == 0;
}

bool build_for_radio(const char *tnc2, const char *gate_call, uint8_t ssid,
                     const char *digipeater_path, uint8_t *out, size_t cap,
                     size_t *out_len) {
    if (!may_gate_to_radio(tnc2, gate_call)) return false;

    // Split the incoming line into source, destination, path and payload.
    const char *colon = strchr(tnc2, ':');
    if (!colon) return false;
    size_t head_len = (size_t)(colon - tnc2);
    char head[128];
    if (head_len >= sizeof(head)) return false;
    memcpy(head, tnc2, head_len);
    head[head_len] = '\0';

    char *gt = strchr(head, '>');
    if (!gt) return false;
    *gt = '\0';
    char *src = head;
    char *dst = gt + 1;
    char *comma = strchr(dst, ',');
    if (comma) *comma = '\0';

    const char *payload = colon + 1;
    size_t payload_len = strlen(payload);

    // Build the third-party wrapper:
    //   <GATE>>APRS,<PATH>:}<SRC>><DST>,TCPIP,<GATE>*:<payload>
    // The third-party header tells other gateways not to relay again.
    char body[512];
    int n = snprintf(body, sizeof(body), "}%s>%s,TCPIP,%s*:%s", src, dst,
                     gate_call, payload);
    if (n < 0 || (size_t)n >= sizeof(body)) return false;

    // The source of the transmitted frame is this gateway.
    ax25::Address path[ax25::kMaxDigis];
    uint8_t path_count = 0;
    if (digipeater_path && *digipeater_path) {
        // "WIDE1-1,WIDE2-1" -> list of addresses.
        char tmp[64];
        snprintf(tmp, sizeof(tmp), "%s", digipeater_path);
        char *p = tmp;
        while (p && *p && path_count < ax25::kMaxDigis) {
            char *c = strchr(p, ',');
            if (c) *c = '\0';
            char call[16];
            uint8_t s = 0;
            size_t k = 0;
            for (size_t i = 0; p[i] && p[i] != '-' && k + 1 < sizeof(call); i++) {
                call[k++] = p[i];
            }
            call[k] = '\0';
            if (p[0] == '-') s = (uint8_t)(atoi(p + 1) & 0x0F);
            strncpy(path[path_count].call, call, sizeof(path[path_count].call) - 1);
            path[path_count].call[sizeof(path[path_count].call) - 1] = '\0';
            path[path_count].ssid = s;
            path[path_count].h_bit = false;
            path_count++;
            p = c ? c + 1 : nullptr;
        }
    }

    size_t len = ax25::build_ui(out, cap, "APRS", 0, gate_call, ssid,
                                path, path_count, (const uint8_t *)body,
                                (uint8_t)strlen(body));
    if (len == 0) return false;
    *out_len = len;
    return true;
}

}  // namespace aprsis

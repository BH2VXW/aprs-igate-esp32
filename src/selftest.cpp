/*
 * selftest.cpp - self test of the AX.25, AFSK and gating codecs.
 *
 * The same file runs on the ESP32 (type "selftest" on the serial console)
 * and on a PC (tools/host/host_main.cpp), so the code that is verified on
 * the host is byte-for-byte the code that runs on the radio.
 *
 * Reference values come from tools/model_aprs.py and tools/model_afsk.py.
 */
#include "selftest.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>

#if defined(HOST_BUILD)
#include "host_shim.h"
#else
#include <Arduino.h>
#endif

#include "afsk.h"
#include "aprs_is.h"
#include "ax25.h"
#include "config.h"
#include "position.h"
#include "profiles.h"
#include "settings.h"
#include "webform.h"
#include "webui.h"

static int g_fail = 0;
static int g_pass = 0;

static void check(const char *name, bool cond, const char *extra = "") {
    if (cond) {
        g_pass++;
        Serial.printf("  PASS  %s %s\n", name, extra);
    } else {
        g_fail++;
        Serial.printf("  FAIL  %s %s\n", name, extra);
    }
}

// --------------------------------------------------------------------------
// a simple band-pass, standing in for the radio's 300-3000 Hz audio stage
// --------------------------------------------------------------------------

struct Biquad {
    float b0 = 0, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
    float x1 = 0, x2 = 0, y1 = 0, y2 = 0;
    float process(float x) {
        float y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
        x2 = x1; x1 = x;
        y2 = y1; y1 = y;
        return y;
    }
};

static void makeSection(Biquad &bq, bool highpass, float freq, float fs, float q) {
    float w0 = 2.0f * 3.14159265f * freq / fs;
    float cw = cosf(w0), sw = sinf(w0);
    float alpha = sw / (2.0f * q);
    float b0, b1, b2;
    if (highpass) {
        b0 = (1 + cw) / 2; b1 = -(1 + cw); b2 = (1 + cw) / 2;
    } else {
        b0 = (1 - cw) / 2; b1 = 1 - cw; b2 = (1 - cw) / 2;
    }
    float a0 = 1 + alpha;
    bq.b0 = b0 / a0; bq.b1 = b1 / a0; bq.b2 = b2 / a0;
    bq.a1 = -2 * cw / a0; bq.a2 = (1 - alpha) / a0;
}

static void bandpass(const int16_t *in, size_t n, int16_t *out, int fs) {
    Biquad hp1, hp2, lp1, lp2;
    makeSection(hp1, true, 300, fs, 0.707f);
    makeSection(hp2, true, 300, fs, 0.707f);
    makeSection(lp1, false, 3000, fs, 0.707f);
    makeSection(lp2, false, 3000, fs, 0.707f);
    for (size_t i = 0; i < n; i++) {
        float x = (float)in[i] / 32768.0f;
        x = hp1.process(x); x = hp2.process(x);
        x = lp1.process(x); x = lp2.process(x);
        float v = x * 32768.0f;
        if (v > 32767.0f) v = 32767.0f;
        if (v < -32768.0f) v = -32768.0f;
        out[i] = (int16_t)v;
    }
}

// --------------------------------------------------------------------------
// tests
// --------------------------------------------------------------------------

static void testAx25() {
    Serial.println("\n[1] AX.25 published worked example");
    const char *info = "!3530.00N/07900.00W>088/043/A=000712Test";

    uint8_t frame[256];
    ax25::Address path[2];
    strncpy(path[0].call, "WIDE1", sizeof(path[0].call) - 1);
    path[0].ssid = 1; path[0].h_bit = false;
    strncpy(path[1].call, "WIDE2", sizeof(path[1].call) - 1);
    path[1].ssid = 1; path[1].h_bit = false;

    size_t len = ax25::build_ui(frame, sizeof(frame), "APDW18", 0, "N0CALL", 9,
                                path, 2, (const uint8_t *)info,
                                (uint8_t)strlen(info));
    check("frame built", len > 0);

    // The published bytes, up to and including the FCS.
    const uint8_t expect[72] = {
        0x82, 0xA0, 0x88, 0xAE, 0x62, 0x70, 0xE0,
        0x9C, 0x60, 0x86, 0x82, 0x98, 0x98, 0x72,
        0xAE, 0x92, 0x88, 0x8A, 0x62, 0x40, 0x62,
        0xAE, 0x92, 0x88, 0x8A, 0x64, 0x40, 0x63,
        0x03, 0xF0,
        '!', '3', '5', '3', '0', '.', '0', '0', 'N', '/', '0', '7', '9', '0',
        '0', '.', '0', '0', 'W', '>', '0', '8', '8', '/', '0', '4', '3', '/',
        'A', '=', '0', '0', '0', '7', '1', '2', 'T', 'e', 's', 't',
        0x52, 0xFC};
    check("frame is byte-identical to the published example",
          len == sizeof(expect) && memcmp(frame, expect, len) == 0);

    uint16_t crc = ax25::fcs16(expect, 70);
    char buf[64];
    snprintf(buf, sizeof(buf), "(got 0x%04X)", crc);
    check("FCS == 0xFC52", crc == 0xFC52, buf);

    ax25::Frame parsed;
    check("frame parses", ax25::parse_ui(frame, len, parsed));
    check("source call", strcmp(parsed.src.call, "N0CALL") == 0);
    check("source ssid", parsed.src.ssid == 9);
    check("destination call", strcmp(parsed.dst.call, "APDW18") == 0);
    check("path count", parsed.path_count == 2);
    check("path[0] WIDE1-1",
          strcmp(parsed.path[0].call, "WIDE1") == 0 && parsed.path[0].ssid == 1);
    check("info matches", parsed.info_len == strlen(info) &&
          memcmp(parsed.info, info, parsed.info_len) == 0);

    // A corrupted frame must be rejected.
    uint8_t bad[256];
    memcpy(bad, frame, len);
    bad[30] ^= 0x01;
    ax25::Frame p2;
    check("corrupted frame rejected", !ax25::parse_ui(bad, len, p2));

    // TNC2 round trip.
    char tnc2[256];
    size_t n = ax25::to_tnc2(parsed, tnc2, sizeof(tnc2));
    check("tnc2 rendered", n > 0);
    Serial.printf("        %s\n", tnc2);
    ax25::Frame back;
    check("tnc2 parsed back", ax25::from_tnc2(tnc2, back));
    check("tnc2 src", strcmp(back.src.call, "N0CALL") == 0 && back.src.ssid == 9);
    check("tnc2 dst", strcmp(back.dst.call, "APDW18") == 0);
}

static void testPasscode() {
    Serial.println("\n[2] APRS-IS passcode");
    int p = aprsis::passcode("N0CALL");
    char b[64];
    snprintf(b, sizeof(b), "(N0CALL -> %d)", p);
    check("N0CALL passcode", p >= 0, b);
    check("passcode fits in 15 bits", p >= 0 && p <= 0x7FFF);
    check("SSID is ignored", aprsis::passcode("N0CALL-9") == p);
    check("case is ignored", aprsis::passcode("n0call") == p);
}

static void testModem() {
    Serial.println("\n[3] Modem round trip");
    const char *info = "!3530.00N/07900.00W>088/043/A=000712Test";

    uint8_t frame[256];
    ax25::Address path[1];
    strncpy(path[0].call, "WIDE1", sizeof(path[0].call) - 1);
    path[0].ssid = 1; path[0].h_bit = false;
    size_t len = ax25::build_ui(frame, sizeof(frame), "APRS", 0, "N0CALL", 9,
                                path, 1, (const uint8_t *)info,
                                (uint8_t)strlen(info));

    afsk::Modulator tx;
    tx.begin(AFSK_SAMPLE_RATE, AFSK_TX_AMPLITUDE);
    check("modulator started", tx.start(frame, len));

    std::vector<int16_t> samples;
    int16_t chunk[512];
    for (;;) {
        size_t n = tx.render(chunk, sizeof(chunk) / sizeof(chunk[0]));
        if (n == 0) break;
        samples.insert(samples.end(), chunk, chunk + n);
    }
    Serial.printf("        %u samples\n", (unsigned)samples.size());

    // Straight back into the demodulator.
    {
        afsk::Demodulator rx;
        rx.begin(AFSK_SAMPLE_RATE, AFSK_CORR_WINDOW);
        rx.feedSamples(samples.data(), samples.size());
        uint8_t out[512];
        size_t olen = 0;
        bool got = rx.takeFrame(out, sizeof(out), &olen);
        check("frame demodulated", got);
        if (got) {
            check("demodulated length matches", olen == len);
            check("demodulated bytes match",
                  olen == len && memcmp(out, frame, olen) == 0);
        }
        Serial.printf("        transitions %u  frames %u  crc errors %u\n",
                      rx.transitions(), rx.frames(), rx.crcErrors());
    }

    // Through the radio's audio band-pass.
    {
        std::vector<int16_t> filtered(samples.size());
        bandpass(samples.data(), samples.size(), filtered.data(), AFSK_SAMPLE_RATE);
        afsk::Demodulator rx;
        rx.begin(AFSK_SAMPLE_RATE, AFSK_CORR_WINDOW);
        rx.feedSamples(filtered.data(), filtered.size());
        uint8_t out[512];
        size_t olen = 0;
        bool got = rx.takeFrame(out, sizeof(out), &olen);
        check("frame demodulated through the band-pass", got);
        if (got) {
            check("band-pass bytes match",
                  olen == len && memcmp(out, frame, olen) == 0);
        }
        Serial.printf("        transitions %u  frames %u  crc errors %u\n",
                      rx.transitions(), rx.frames(), rx.crcErrors());
    }

    // Two frames back to back.  The receiver drops the bits in front of
    // the flag that closed the first frame, so the second one must still
    // be found - and it must not be found twice.
    {
        std::vector<int16_t> both(samples);
        both.insert(both.end(), samples.begin(), samples.end());
        afsk::Demodulator rx;
        rx.begin(AFSK_SAMPLE_RATE, AFSK_CORR_WINDOW);
        rx.feedSamples(both.data(), both.size());
        uint8_t out[512];
        size_t olen = 0;
        int found = 0;
        while (rx.takeFrame(out, sizeof(out), &olen)) {
            if (olen == len && memcmp(out, frame, olen) == 0) found++;
        }
        check("two frames in a row are both decoded", found == 2);
        check("no duplicate frame", rx.frames() == 2);
    }

    // A frame buried in a long stretch of noise.  This is what the receive
    // task sees all day long on a quiet channel: the bit stream grows, gets
    // trimmed, and the frame still has to come out.
    {
        std::vector<int16_t> noisy;
        uint32_t seed = 12345;
        for (int i = 0; i < 40000; i++) {
            seed = seed * 1103515245u + 12345u;
            noisy.push_back((int16_t)((seed >> 16) & 0x3FF));
        }
        noisy.insert(noisy.end(), samples.begin(), samples.end());
        for (int i = 0; i < 40000; i++) {
            seed = seed * 1103515245u + 12345u;
            noisy.push_back((int16_t)((seed >> 16) & 0x3FF));
        }
        afsk::Demodulator rx;
        rx.begin(AFSK_SAMPLE_RATE, AFSK_CORR_WINDOW);
        rx.feedSamples(noisy.data(), noisy.size());
        uint8_t out[512];
        size_t olen = 0;
        bool got = rx.takeFrame(out, sizeof(out), &olen);
        check("frame decoded after long noise", got);
        if (got) {
            check("frame after noise is intact",
                  olen == len && memcmp(out, frame, olen) == 0);
        }
        Serial.printf("        transitions %u  frames %u  crc errors %u\n",
                      rx.transitions(), rx.frames(), rx.crcErrors());
    }
}

static void testGating() {
    Serial.println("\n[4] Gateway gating rules");
    ax25::Frame f;
    char tnc2[256];

    ax25::Address path[1];
    strncpy(path[0].call, "WIDE1", sizeof(path[0].call) - 1);
    path[0].ssid = 1; path[0].h_bit = false;
    uint8_t frame[256];
    const char *info = ">Hello";
    size_t len = ax25::build_ui(frame, sizeof(frame), "APRS", 0, "N0CALL", 9,
                                path, 1, (const uint8_t *)info,
                                (uint8_t)strlen(info));
    ax25::parse_ui(frame, len, f);
    size_t n = aprsis::format_for_network(f, "BG5ESN-1", true, tnc2, sizeof(tnc2));
    check("radio packet is gated to the network", n > 0);
    Serial.printf("        %s\n", tnc2);
    check("qAR construct added", strstr(tnc2, ",qAR,BG5ESN-1") != nullptr);

    ax25::Address tcp[1];
    strncpy(tcp[0].call, "TCPIP", sizeof(tcp[0].call) - 1);
    tcp[0].ssid = 0; tcp[0].h_bit = false;
    uint8_t frame2[256];
    len = ax25::build_ui(frame2, sizeof(frame2), "APRS", 0, "N0CALL", 9, tcp, 1,
                         (const uint8_t *)info, (uint8_t)strlen(info));
    ax25::Frame f2;
    ax25::parse_ui(frame2, len, f2);
    check("packet with TCPIP in the path is not gated to the network",
          aprsis::format_for_network(f2, "BG5ESN-1", true, tnc2, sizeof(tnc2)) == 0);

    // Only packets addressed to this gateway go to the radio.  It is the
    // DESTINATION that matters, not the source.
    check("packet for another station is not gated to the radio",
          !aprsis::may_gate_to_radio("BG5ESN-9>BG5ESN-2,TCPIP*:hi", "BG5ESN-1"));
    check("packet for this station is gated to the radio",
          aprsis::may_gate_to_radio("BG5ESN-9>BG5ESN-1,TCPIP*:hi", "BG5ESN-1"));
    check("a comment is never gated to the radio",
          !aprsis::may_gate_to_radio("# logresp BG5ESN-1 accepted", "BG5ESN-1"));

    uint8_t radio_frame[512];
    size_t radio_len = 0;
    bool ok = aprsis::build_for_radio("BG5ESN-9>BG5ESN-1,TCPIP*:Hello", "BG5ESN-1",
                                     1, "WIDE1-1", radio_frame, sizeof(radio_frame),
                                     &radio_len);
    check("frame for the radio built", ok);
    if (ok) {
        ax25::Frame rf;
        check("radio frame parses", ax25::parse_ui(radio_frame, radio_len, rf));
        check("radio frame source is the gateway",
              strcmp(rf.src.call, "BG5ESN") == 0 && rf.src.ssid == 1);
        check("radio frame payload is third-party",
              rf.info_len > 0 && rf.info[0] == '}');
        Serial.printf("        %.*s\n", (int)rf.info_len, rf.info);
    }
}

// --------------------------------------------------------------------------
// the gateway position
// --------------------------------------------------------------------------

static void testPosition() {
    Serial.println("\n[5] Gateway position");
    char buf[64];
    double value = 0.0;

    check("degrees parsed", position::parseDegrees("38.9042", &value) &&
          fabs(value - 38.9042) < 1e-9);
    check("negative degrees parsed", position::parseDegrees("-121.5321", &value) &&
          fabs(value + 121.5321) < 1e-9);
    check("explicit plus accepted", position::parseDegrees("+12.5", &value) &&
          fabs(value - 12.5) < 1e-9);
    check("surrounding space ignored", position::parseDegrees("  38.5 ", &value) &&
          fabs(value - 38.5) < 1e-9);
    check("trailing junk rejected", !position::parseDegrees("38.9abc", &value));
    check("empty text rejected", !position::parseDegrees("", &value));
    check("two decimal points rejected", !position::parseDegrees("38.9.1", &value));

    check("range check", position::valid(38.9, -121.5) &&
          !position::valid(91.0, 0.0) && !position::valid(0.0, 181.0));

    size_t n = position::formatAprs(38.9042, -121.5321, '/', buf, sizeof(buf));
    check("position formatted", n > 0);
    Serial.printf("        %s\n", buf);
    check("northern and western hemisphere",
          strcmp(buf, "!3854.25N/12131.93W") == 0);

    n = position::formatAprs(-33.8688, 151.2093, '/', buf, sizeof(buf));
    Serial.printf("        %s\n", buf);
    check("southern and eastern hemisphere",
          strcmp(buf, "!3352.13S/15112.56E") == 0);

    // 38.99999 must not become 3859.99 but 3900.00.
    n = position::formatAprs(38.99999, 0.0, '/', buf, sizeof(buf));
    Serial.printf("        %s\n", buf);
    check("minute carry handled", strcmp(buf, "!3900.00N/00000.00E") == 0);

    // The alternate symbol table goes between the latitude and the
    // longitude.
    n = position::formatAprs(38.9042, -121.5321, '\\', buf, sizeof(buf));
    Serial.printf("        %s\n", buf);
    check("alternate symbol table used",
          strcmp(buf, "!3854.25N\\12131.93W") == 0);

    check("out of range not formatted",
          position::formatAprs(95.0, 0.0, '/', buf, sizeof(buf)) == 0);
    check("small buffer refused",
          position::formatAprs(38.9, -121.5, '/', buf, 4) == 0);
}

// --------------------------------------------------------------------------
// the web form
// --------------------------------------------------------------------------

static void testWebform() {
    Serial.println("\n[6] Web form");
    check("plain text decoded", webform::urlDecode("abc") == "abc");
    check("plus becomes a space", webform::urlDecode("a+b") == "a b");
    check("percent escape decoded", webform::urlDecode("a%20b") == "a b");
    check("utf-8 escape decoded",
          webform::urlDecode("%E5%8C%97") == "\xE5\x8C\x97");
    check("empty text decoded", webform::urlDecode("") == "");

    webform::Fields fields;
    fields.parse("name=%E5%AE%B6&call=BG5ESN-1&tx_enabled=on");
    check("first field parsed", fields.get("name") == "\xE5\xAE\xB6");
    check("second field parsed", fields.get("call") == "BG5ESN-1");
    check("missing field falls back", fields.get("nope", "fallback") == "fallback");
    check("ticked checkbox found", fields.getBool("tx_enabled"));
    check("unticked checkbox absent", !fields.getBool("missing"));
    check("integer field", fields.getInt("call", 0) == 0);

    webform::Fields twice;
    twice.parse("a=1&a=2");
    check("the first value of a repeated key wins", twice.get("a") == "1");

    webform::Fields empty;
    empty.parse("");
    check("empty body gives no fields", empty.size() == 0);

    check("html escaped",
          webform::escape("<a href=\"x\">&") == "&lt;a href=&quot;x&quot;&gt;&amp;");
    check("quotes escaped", webform::escape("it's") == "it&#39;s");
    check("trimmed", webform::trim("  hi  ") == "hi");
    check("starts with", webform::startsWith("hello", "he") &&
          !webform::startsWith("he", "hello"));

    // The URI matcher: this is what keeps "/p?id=0" from answering
    // "not found".
    check("plain path matches", webform::uriMatch("/p", "/p"));
    check("path with query matches", webform::uriMatch("/p", "/p?id=0"));
    check("root matches", webform::uriMatch("/", "/"));
    check("different path does not match", !webform::uriMatch("/p", "/save"));
    check("longer path does not match", !webform::uriMatch("/p", "/profile"));
    check("prefix does not match", !webform::uriMatch("/save", "/save2"));
    check("catch-all matches everything", webform::uriMatch("/*", "/generate_204"));
    check("catch-all matches the root too", webform::uriMatch("/*", "/"));
}

// --------------------------------------------------------------------------
// the configuration profiles
// --------------------------------------------------------------------------

static void testProfiles() {
    Serial.println("\n[7] Configuration profiles");

    // ---- one "配网信息" ------------------------------------------------
    Profile p;
    profiles::setDefaults(p);
    check("default profile has no wifi", p.wifi_ssid[0] == '\0');

    // ---- the single "其他设置" record ----------------------------------
    DeviceSettings s;
    profiles::setDefaults(s);
    check("default call sign", strcmp(s.callsign, DEFAULT_CALLSIGN) == 0);
    check("default passcode is automatic", s.passcode == PROFILE_PASSCODE_AUTO);
    check("default server", strcmp(s.aprsis_host, DEFAULT_APRSIS_HOST) == 0);
    check("default port", s.aprsis_port == DEFAULT_APRSIS_PORT);
    check("default has no position", !s.position_valid);
    check("default enables transmission", s.tx_enabled);
    check("default symbol table", s.symbol_table == '/');
    check("default symbol code", s.symbol_code == '_');

    snprintf(s.callsign, sizeof(s.callsign), " bg5esn-3 ");
    s.lat = 38.9;
    s.lon = -121.5;
    s.position_valid = true;
    profiles::sanitize(s);
    check("call sign trimmed and upper cased", strcmp(s.callsign, "BG5ESN-3") == 0);
    check("ssid taken from the call sign", s.ssid == 3);
    check("position kept", s.position_valid);

    s.lat = 95.0;
    profiles::sanitize(s);
    check("out of range position dropped", !s.position_valid);

    s.symbol_table = 'x';
    s.symbol_code = '\n';
    profiles::sanitize(s);
    check("illegal symbol table replaced", s.symbol_table == '/');
    check("illegal symbol code replaced", s.symbol_code == '_');
    s.symbol_table = '\\';
    profiles::sanitize(s);
    check("alternate symbol table kept", s.symbol_table == '\\');

    snprintf(s.callsign, sizeof(s.callsign), "BG5ESN");
    s.passcode = PROFILE_PASSCODE_AUTO;
    check("automatic passcode computed",
          profiles::resolvePasscode(s) == aprsis::passcode(s.callsign));
    s.passcode = PROFILE_PASSCODE_RXONLY;
    check("receive only passcode kept", profiles::resolvePasscode(s) == -1);
    s.passcode = 12345;
    check("literal passcode kept", profiles::resolvePasscode(s) == 12345);
    s.passcode = -99;
    profiles::sanitize(s);
    check("nonsense passcode clamped", s.passcode == PROFILE_PASSCODE_RXONLY);
}

// --------------------------------------------------------------------------
// the order in which the stored networks are tried
// --------------------------------------------------------------------------

static void testConnectionOrder() {
    Serial.println("\n[10] Network fallback order");

    Profile items[PROFILE_MAX];
    int order[PROFILE_MAX];
    for (int i = 0; i < PROFILE_MAX; i++) profiles::setDefaults(items[i]);

    snprintf(items[0].name, sizeof(items[0].name), "%s", "Home");
    snprintf(items[0].wifi_ssid, sizeof(items[0].wifi_ssid), "%s", "home-wifi");
    snprintf(items[0].wifi_pass, sizeof(items[0].wifi_pass), "%s", "home-pw");
    snprintf(items[1].name, sizeof(items[1].name), "%s", "Car");
    snprintf(items[1].wifi_ssid, sizeof(items[1].wifi_ssid), "%s", "car-wifi");
    snprintf(items[2].name, sizeof(items[2].name), "%s", "Empty");
    // items[2] keeps the default: no network name at all.
    snprintf(items[3].name, sizeof(items[3].name), "%s", "Home again");
    snprintf(items[3].wifi_ssid, sizeof(items[3].wifi_ssid), "%s", "home-wifi");
    snprintf(items[3].wifi_pass, sizeof(items[3].wifi_pass), "%s", "home-pw");
    snprintf(items[4].name, sizeof(items[4].name), "%s", "Same name, other key");
    snprintf(items[4].wifi_ssid, sizeof(items[4].wifi_ssid), "%s", "home-wifi");
    snprintf(items[4].wifi_pass, sizeof(items[4].wifi_pass), "%s", "other-pw");

    // The active entry comes first, the others follow in stored order.
    int n = profiles::connectionOrder(items, 5, 1, order, PROFILE_MAX);
    check("every stored entry is a candidate", n == 4);
    check("the active one is tried first", n > 0 && order[0] == 1);
    check("the rest follow in stored order",
          n == 4 && order[1] == 0 && order[2] == 2 && order[3] == 4);

    // An entry without a network name is tried as well.
    n = profiles::connectionOrder(items, 3, 0, order, PROFILE_MAX);
    check("an entry without a network name is not skipped",
          n == 3 && order[0] == 0 && order[1] == 1 && order[2] == 2);

    // A network that is stored twice with the same key is only tried once.
    n = profiles::connectionOrder(items, 5, 0, order, PROFILE_MAX);
    check("the same network is not tried twice",
          n == 4 && order[0] == 0 && order[1] == 1 && order[2] == 2 &&
          order[3] == 4);

    // Two nameless entries would be the very same attempt.
    profiles::setDefaults(items[5]);
    n = profiles::connectionOrder(items, 6, 0, order, PROFILE_MAX);
    check("two nameless entries are tried once",
          n == 4 && order[0] == 0 && order[1] == 1 && order[2] == 2 &&
          order[3] == 4);

    // Nothing stored, or an active index out of range.
    check("no profiles means no candidates",
          profiles::connectionOrder(items, 0, 0, order, PROFILE_MAX) == 0);
    n = profiles::connectionOrder(items, 2, 9, order, PROFILE_MAX);
    check("a bad active index still yields the stored entries",
          n == 2 && order[0] == 0 && order[1] == 1);

    // The list is never longer than the buffer it is written into.
    n = profiles::connectionOrder(items, 5, 0, order, 2);
    check("the candidate list respects the capacity", n == 2);
}

// --------------------------------------------------------------------------
// the APRS-IS login line
// --------------------------------------------------------------------------

static void testLogin() {
    Serial.println("\n[8] APRS-IS login");
    char line[192];
    size_t n = aprsis::build_login("BG5ESN-1", 12345, nullptr, line, sizeof(line));
    check("login line built", n > 0);
    Serial.printf("        %.*s", (int)n, line);
    check("login carries the call sign", strstr(line, "user BG5ESN-1") != nullptr);
    check("login carries the passcode", strstr(line, "pass 12345") != nullptr);
    check("no filter when none was asked for", strstr(line, "filter") == nullptr);
    check("login ends with a line break", n >= 2 && line[n - 2] == '\r' &&
          line[n - 1] == '\n');

    n = aprsis::build_login("BG5ESN-1", -1, "filter r/38.90/-121.53/200", line,
                            sizeof(line));
    check("login with a filter built", n > 0);
    Serial.printf("        %.*s", (int)n, line);
    check("filter appended", strstr(line, "filter r/38.90/-121.53/200") != nullptr);
    check("receive only passcode kept", strstr(line, "pass -1") != nullptr);
}

// --------------------------------------------------------------------------
// the configuration page
// --------------------------------------------------------------------------

static void testWebui() {
    Serial.println("\n[9] Configuration page");
    settings::Store store;
    memset(&store, 0, sizeof(store));
    profiles::setDefaults(store.items[0]);
    profiles::setDefaults(store.device);
    store.count = 1;
    store.active = 0;
    snprintf(store.items[0].name, sizeof(store.items[0].name), "%s", "Home");
    snprintf(store.items[0].wifi_ssid, sizeof(store.items[0].wifi_ssid), "%s", "my-wifi");
    snprintf(store.device.callsign, sizeof(store.device.callsign), "%s", "BG5ESN-1");
    store.device.lat = 38.9;
    store.device.lon = -121.5;
    store.device.position_valid = true;
    webui::Status status;
    status.app_version = "1.1.0";
    status.wifi_ssid = "my-wifi";
    status.hostname = "aprs-gw.local";

    std::string index = webui::renderIndex(store, status);
    check("index page rendered", index.size() > 500);
    check("index lists the call sign", index.find("BG5ESN-1") != std::string::npos);
    check("index shows the position", index.find("38.90000") != std::string::npos);
    check("index offers a new profile", index.find("/p?id=-1") != std::string::npos);
    check("index links the device settings", index.find("/s\"") != std::string::npos);
    check("index shows the mDNS name", index.find("aprs-gw.local") != std::string::npos);
    check("index offers the certificate", index.find("/cert.der") != std::string::npos);
    check("no external resources",
          index.find("src=\"http") == std::string::npos &&
          index.find("href=\"http") == std::string::npos);

    std::string edit = webui::renderProfile(store.items[0], 0);
    check("profile page rendered", edit.size() > 500);
    check("profile page carries the wifi name", edit.find("my-wifi") != std::string::npos);
    check("profile page posts to /save", edit.find("action=\"/save\"") != std::string::npos);
    check("the password field exists", edit.find("id=\"wifi_pass\"") != std::string::npos);

    // The stored password must never be written back into the page.
    Profile withSecret = store.items[0];
    snprintf(withSecret.wifi_pass, sizeof(withSecret.wifi_pass), "%s", "s3cr3t-pw");
    std::string secretPage = webui::renderProfile(withSecret, 0);
    check("the stored password is not echoed",
          secretPage.find("s3cr3t-pw") == std::string::npos);

    std::string device = webui::renderDevice(store.device);
    check("device page rendered", device.size() > 500);
    check("device page carries the call sign", device.find("BG5ESN-1") != std::string::npos);
    check("device page has the location button", device.find("locbtn") != std::string::npos);
    check("device page has the passcode button", device.find("calcbtn") != std::string::npos);
    check("device page posts to /save", device.find("action=\"/save\"") != std::string::npos);
    check("device page has the beacon setting",
          device.find("id=\"beacon_interval_min\"") != std::string::npos);
    check("device page has the status message setting",
          device.find("id=\"status_message\"") != std::string::npos);
    check("device page has the symbol setting",
          device.find("id=\"symbol_code\"") != std::string::npos);
    check("device page has the symbol table",
          device.find("id=\"symbol_table\"") != std::string::npos);
    check("device page has the symbol preset list",
          device.find("id=\"symbol_preset\"") != std::string::npos);
    check("device page has the APRS-IS server",
          device.find("id=\"aprsis_host\"") != std::string::npos);
    check("the profile page has no APRS-IS server",
          edit.find("aprsis_host") == std::string::npos);

    // The script in the page finds these fields by id: without them the
    // "use the phone's location" button silently does nothing.
    check("the latitude field has an id", device.find("id=\"lat\"") != std::string::npos);
    check("the longitude field has an id", device.find("id=\"lon\"") != std::string::npos);
    check("the call sign field has an id", device.find("id=\"callsign\"") != std::string::npos);
    check("the passcode field has an id", device.find("id=\"passcode\"") != std::string::npos);

    // The script that defines fillPasscode() and locate() has to run before
    // the buttons are wired up, otherwise the buttons stay dead.
    size_t definedAt = device.find("function fillPasscode");
    size_t wiredAt = device.find("onclick=fillPasscode");
    check("the buttons are wired after the script is defined",
          definedAt != std::string::npos && wiredAt != std::string::npos &&
          wiredAt > definedAt);

    std::string json = webui::renderStatusJson(store, status);
    check("status json rendered",
          json.find("\"callsign\":\"BG5ESN-1\"") != std::string::npos);
    check("status json carries the position",
          json.find("\"lat\":38.900000") != std::string::npos);
    check("status json carries the passcode",
          json.find("\"effective_passcode\":") != std::string::npos);
    check("status json carries the symbol",
          json.find("\"symbol_code\":\"_\"") != std::string::npos);

    // A factory fresh gateway has no profile at all: the page still has to
    // render and offer the way to add the first one.
    settings::Store empty;
    memset(&empty, 0, sizeof(empty));
    profiles::setDefaults(empty.device);
    empty.count = 0;
    empty.active = 0;
    std::string emptyIndex = webui::renderIndex(empty, status);
    check("index page without profiles rendered", emptyIndex.size() > 500);
    check("empty index says that there is no profile",
          emptyIndex.find("还没有保存任何配网信息") != std::string::npos);
    check("empty index still offers a new profile",
          emptyIndex.find("/p?id=-1") != std::string::npos);
    std::string emptyJson = webui::renderStatusJson(empty, status);
    check("status json without profiles has an empty list",
          emptyJson.find("\"profiles\":[]") != std::string::npos);
}

void runSelfTest() {
    Serial.println("\n=====================================================");
    Serial.println(" APRS gateway self test");
    Serial.println("=====================================================");
    g_pass = g_fail = 0;
    testAx25();
    testPasscode();
    testModem();
    testGating();
    testPosition();
    testWebform();
    testProfiles();
    testConnectionOrder();
    testLogin();
    testWebui();
    Serial.println("\n-----------------------------------------------------");
    Serial.printf(" %d passed, %d failed\n", g_pass, g_fail);
    Serial.println("=====================================================\n");
}

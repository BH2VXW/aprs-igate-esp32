/*
 * profiles.cpp - the gateway configuration data model.
 */
#include "profiles.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "aprs_is.h"
#include "config.h"
#include "position.h"

namespace profiles {

void setDefaults(Profile &p) {
    memset(&p, 0, sizeof(p));
    snprintf(p.name, sizeof(p.name), "%s", "默认配置");
    snprintf(p.wifi_ssid, sizeof(p.wifi_ssid), "%s", "");
    snprintf(p.wifi_pass, sizeof(p.wifi_pass), "%s", "");
}

void setDefaults(DeviceSettings &s) {
    memset(&s, 0, sizeof(s));
    snprintf(s.callsign, sizeof(s.callsign), "%s", DEFAULT_CALLSIGN);
    s.ssid = DEFAULT_SSID;
    s.passcode = PROFILE_PASSCODE_AUTO;
    snprintf(s.aprsis_host, sizeof(s.aprsis_host), "%s", DEFAULT_APRSIS_HOST);
    s.aprsis_port = DEFAULT_APRSIS_PORT;
    snprintf(s.digipeater_path, sizeof(s.digipeater_path), "%s", "WIDE1-1");
    s.rx_radius_km = DEFAULT_RX_RADIUS_KM;
    s.use_radius_filter = false;
    s.tx_enabled = true;
    s.lat = 0.0;
    s.lon = 0.0;
    s.position_valid = false;
    s.beacon_interval_min = DEFAULT_BEACON_INTERVAL_MIN;
    snprintf(s.status_message, sizeof(s.status_message), "%s", "");
    s.status_interval_min = DEFAULT_STATUS_INTERVAL_MIN;
    s.symbol_table = DEFAULT_SYMBOL_TABLE;
    s.symbol_code = DEFAULT_SYMBOL_CODE;
}

int ssidFromCallsign(const char *callsign) {
    if (!callsign) return 0;
    const char *dash = strchr(callsign, '-');
    if (!dash || !dash[1]) return 0;
    // The SSID is one or two digits (AX.25 allows 0..15).
    int value = atoi(dash + 1);
    if (value < 0 || value > 15) return 0;
    return value;
}

void sanitize(Profile &p) {
    // The name may not contain characters that would break the HTML.
    char name[sizeof(p.name)];
    size_t n = 0;
    for (const char *s = p.name; *s && n + 1 < sizeof(name); s++) {
        unsigned char c = (unsigned char)*s;
        if (c < ' ') continue;
        name[n++] = (char)c;
    }
    name[n] = '\0';
    memcpy(p.name, name, n + 1);
    if (n == 0) snprintf(p.name, sizeof(p.name), "%s", "配置");
}

void sanitize(DeviceSettings &s) {
    // Call sign: trim, upper-case, and strip characters that have no place
    // in an AX.25 address.
    char call[sizeof(s.callsign)];
    size_t n = 0;
    for (const char *src = s.callsign; *src && n + 1 < sizeof(call); src++) {
        unsigned char c = (unsigned char)*src;
        if (c <= ' ') continue;
        if (isalpha(c)) c = (unsigned char)toupper(c);
        if (!isalnum(c) && c != '-') continue;
        call[n++] = (char)c;
    }
    call[n] = '\0';
    memcpy(s.callsign, call, n + 1);

    // A call sign may carry one hyphen with a one or two digit SSID.
    char *dash = strchr(s.callsign, '-');
    if (dash) {
        size_t digits = 0;
        for (const char *p = dash + 1; *p; p++, digits++) {
            if (!isdigit((unsigned char)*p)) break;
        }
        if (digits == 0 || digits > 2) {
            // No usable SSID: drop the hyphen.
            memcpy(dash, dash + 1, strlen(dash + 1) + 1);
        }
    }
    s.ssid = (uint8_t)ssidFromCallsign(s.callsign);

    if (s.rx_radius_km > 65000) s.rx_radius_km = 65000;
    if (s.aprsis_port == 0) s.aprsis_port = DEFAULT_APRSIS_PORT;
    if (s.beacon_interval_min > 1440) s.beacon_interval_min = 1440;
    if (s.status_interval_min > 1440) s.status_interval_min = 1440;

    // A passcode below -1 has no meaning; -1 is "receive only".
    if (s.passcode < PROFILE_PASSCODE_RXONLY) s.passcode = PROFILE_PASSCODE_RXONLY;

    if (!position::valid(s.lat, s.lon)) {
        s.lat = 0.0;
        s.lon = 0.0;
        s.position_valid = false;
    }

    // Only the two legal symbol tables exist.
    if (s.symbol_table != '\\') s.symbol_table = '/';
    // The symbol code is a single printable character.
    unsigned char code = (unsigned char)s.symbol_code;
    if (code < 0x21 || code > 0x7E) s.symbol_code = DEFAULT_SYMBOL_CODE;
}

int resolvePasscode(const DeviceSettings &s) {
    if (s.passcode == PROFILE_PASSCODE_AUTO) {
        return aprsis::passcode(s.callsign);
    }
    return (int)s.passcode;
}

int connectionOrder(const Profile *items, int count, int active, int *order,
                    int cap) {
    if (!items || !order || cap <= 0) return 0;
    if (count < 0) count = 0;
    if (count > PROFILE_MAX) count = PROFILE_MAX;

    int n = 0;
    // Pass 0 takes the active entry, pass 1 everything else.  An active
    // index that is out of range simply contributes nothing.
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < count && n < cap; i++) {
            if ((pass == 0) != (i == active)) continue;

            // An entry that repeats a network already in the list would
            // only cost another timeout.  Everything else is tried, even
            // one without a network name.
            bool duplicate = false;
            for (int k = 0; k < n && !duplicate; k++) {
                const Profile &seen = items[order[k]];
                duplicate = strcmp(seen.wifi_ssid, items[i].wifi_ssid) == 0 &&
                            strcmp(seen.wifi_pass, items[i].wifi_pass) == 0;
            }
            if (!duplicate) order[n++] = i;
        }
    }
    return n;
}

}  // namespace profiles

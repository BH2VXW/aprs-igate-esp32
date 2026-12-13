/*
 * profiles.h - the gateway configuration.
 *
 * The configuration is split in two:
 *
 *   Profile          one entry per "配网信息": where to connect.  Several of
 *                    them can be stored (home, car, portable ...) and one of
 *                    them is the active one.
 *
 *   DeviceSettings   everything that describes the gateway itself and is
 *                    therefore the same no matter which network it is on:
 *                    the call sign, the passcode, where the gateway stands,
 *                    what it may relay, the beacon and the symbol.
 *
 * This module holds the data model and the pure helpers that keep it
 * consistent.  It has no Arduino dependency so the host self test can
 * cover it.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* How many "配网信息" fit in the flash. */
#define PROFILE_MAX 6

/* Passcode sentinels.
 *
 * APRS-IS uses the passcode to keep the network for licensed amateur radio
 * operators: only a client that logs in with the correct passcode is
 * "verified" and may inject packets into the network.  A gateway that is
 * only used to listen logs in with -1 (receive only).
 *
 * PROFILE_PASSCODE_AUTO means "compute it from the call sign", which is
 * what a normal gateway wants.  PROFILE_PASSCODE_RXONLY means -1. */
#define PROFILE_PASSCODE_AUTO    0
#define PROFILE_PASSCODE_RXONLY  (-1)

/* One "配网信息": the network the gateway joins. */
struct Profile {
    char name[24];              // label shown in the web page
    char wifi_ssid[33];
    char wifi_pass[65];
};

/* Everything else: one single record for the device. */
struct DeviceSettings {
    char callsign[16];          // with SSID, e.g. "BG5ESN-1"
    uint8_t ssid;               // numeric SSID, derived from the call sign
    int32_t passcode;           // AUTO / RXONLY / a literal passcode
    char aprsis_host[64];       // the APRS-IS server
    uint16_t aprsis_port;
    char digipeater_path[32];   // e.g. "WIDE1-1"
    uint16_t rx_radius_km;      // 0 = no limit
    bool use_radius_filter;     // ask APRS-IS for a radius filter
    bool tx_enabled;            // may this gateway transmit to the radio?

    double lat;                 // gateway position, degrees north
    double lon;                 // gateway position, degrees east
    bool position_valid;

    /* APRS 消息设置 */
    uint16_t beacon_interval_min;   // position beacon, 0 = off
    char status_message[64];        // fixed status text, empty = off
    uint16_t status_interval_min;   // how often the status text goes out

    /* 图标设置 */
    char symbol_table;          // '/' or '\'
    char symbol_code;           // one character, e.g. '_' for home
};

namespace profiles {

/* Fill in the factory defaults. */
void setDefaults(Profile &p);
void setDefaults(DeviceSettings &s);

/* Bring a profile back into a consistent state: the port is clamped and
 * the name is trimmed. */
void sanitize(Profile &p);

/* Bring the device settings back into a consistent state:
 *   - the call sign is trimmed and upper-cased,
 *   - the numeric SSID is taken from the call sign,
 *   - the radius and the intervals are clamped,
 *   - an out-of-range position is dropped instead of being beaconed,
 *   - the symbol is forced to a legal table and code.
 * Call this after every edit, no matter where the edit came from. */
void sanitize(DeviceSettings &s);

/* The numeric SSID of a call sign like "BG5ESN-1"; 0 when there is none. */
int ssidFromCallsign(const char *callsign);

/* The passcode that goes into the APRS-IS login line:
 *   - PROFILE_PASSCODE_AUTO resolves to the value computed from the call
 *     sign,
 *   - PROFILE_PASSCODE_RXONLY stays -1 (receive only),
 *   - anything else is used as typed. */
int resolvePasscode(const DeviceSettings &s);

/* The order in which the stored networks are tried when the gateway looks
 * for a network: the active "配网信息" first, then every other one in the
 * order they are stored.
 *
 * Every stored entry is a candidate, including one without a network name.
 * Only an entry that repeats a network already in the list (same name and
 * same password) is left out -- trying it again would only cost another
 * timeout.
 *
 * `order` receives the indices of at most `cap` candidates; the return
 * value is how many were written. */
int connectionOrder(const Profile *items, int count, int active, int *order,
                    int cap);

}  // namespace profiles

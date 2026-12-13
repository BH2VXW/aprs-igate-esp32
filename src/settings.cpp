/*
 * settings.cpp - the configuration in NVS.
 *
 * Key layout inside the "aprsgw" namespace:
 *
 *   np            number of stored profiles           (uint8)
 *   act           index of the active profile          (uint8)
 *   p<i>_<code>   the fields of profile i
 *   s_<code>      the single record of everything else
 *
 * The field codes are short because an NVS key may not exceed 15
 * characters.
 *
 *   profile i     n  name          w  wifi ssid      p  wifi pass
 *
 *   device        call  call sign      ssid  ssid       pass  passcode
 *                 host  aprsis host    port  aprsis port
 *                 path  digi path      radius  km       filter radius filter
 *                 tx    transmit       lat    latitude   lon   longitude
 *                 posv  position set   beacon beacon min
 *                 status  status text  statusint status min
 *                 symtab  symbol table symcode symbol code
 */
#include "settings.h"

#include <Arduino.h>
#include <Preferences.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <nvs.h>
#include <stdio.h>
#include <string.h>

#include "config.h"

namespace settings {

static Preferences prefs;
static const char *kNs = "aprsgw";

/* Bumped whenever the key layout changes.  Written by save(). */
static const uint8_t kLayoutVersion = 3;

static SemaphoreHandle_t s_mutex = nullptr;

void lock() {
    if (!s_mutex) {
        s_mutex = xSemaphoreCreateRecursiveMutex();
    }
    if (s_mutex) xSemaphoreTakeRecursive(s_mutex, portMAX_DELAY);
}

void unlock() {
    if (s_mutex) xSemaphoreGiveRecursive(s_mutex);
}

namespace {

/* The NVS key of one field of one profile, e.g. "p2_w". */
void profileKey(char *out, size_t cap, int index, const char *code) {
    snprintf(out, cap, "p%d_%s", index, code);
}

/* The NVS key of one field of the device record, e.g. "s_call". */
void deviceKey(char *out, size_t cap, const char *code) {
    snprintf(out, cap, "s_%s", code);
}

// ---------------------------------------------------------------- profiles

void readProfile(Preferences &p, int index, Profile &prof) {
    char key[16];

    profileKey(key, sizeof(key), index, "n");
    p.getString(key, prof.name, sizeof(prof.name));
    profileKey(key, sizeof(key), index, "w");
    p.getString(key, prof.wifi_ssid, sizeof(prof.wifi_ssid));
    profileKey(key, sizeof(key), index, "p");
    p.getString(key, prof.wifi_pass, sizeof(prof.wifi_pass));
}

void writeProfile(Preferences &p, int index, const Profile &prof) {
    char key[16];

    profileKey(key, sizeof(key), index, "n");
    p.putString(key, prof.name);
    profileKey(key, sizeof(key), index, "w");
    p.putString(key, prof.wifi_ssid);
    profileKey(key, sizeof(key), index, "p");
    p.putString(key, prof.wifi_pass);
}

void eraseProfile(Preferences &p, int index) {
    static const char *codes[] = {"n", "w", "p"};
    char key[16];
    for (size_t i = 0; i < sizeof(codes) / sizeof(codes[0]); i++) {
        profileKey(key, sizeof(key), index, codes[i]);
        p.remove(key);
    }
}

// ----------------------------------------------------------- device record

void readDevice(Preferences &p, DeviceSettings &s) {
    char key[20];

    deviceKey(key, sizeof(key), "call");
    p.getString(key, s.callsign, sizeof(s.callsign));
    deviceKey(key, sizeof(key), "ssid");
    s.ssid = p.getUChar(key, s.ssid);
    deviceKey(key, sizeof(key), "pass");
    s.passcode = p.getInt(key, s.passcode);
    deviceKey(key, sizeof(key), "host");
    p.getString(key, s.aprsis_host, sizeof(s.aprsis_host));
    deviceKey(key, sizeof(key), "port");
    s.aprsis_port = (uint16_t)p.getUShort(key, s.aprsis_port);
    deviceKey(key, sizeof(key), "path");
    p.getString(key, s.digipeater_path, sizeof(s.digipeater_path));
    deviceKey(key, sizeof(key), "radius");
    s.rx_radius_km = (uint16_t)p.getUShort(key, s.rx_radius_km);
    deviceKey(key, sizeof(key), "filter");
    s.use_radius_filter = p.getBool(key, s.use_radius_filter);
    deviceKey(key, sizeof(key), "tx");
    s.tx_enabled = p.getBool(key, s.tx_enabled);
    deviceKey(key, sizeof(key), "lat");
    s.lat = p.getDouble(key, s.lat);
    deviceKey(key, sizeof(key), "lon");
    s.lon = p.getDouble(key, s.lon);
    deviceKey(key, sizeof(key), "posv");
    s.position_valid = p.getBool(key, s.position_valid);
    deviceKey(key, sizeof(key), "beacon");
    s.beacon_interval_min = (uint16_t)p.getUShort(key, s.beacon_interval_min);
    deviceKey(key, sizeof(key), "status");
    p.getString(key, s.status_message, sizeof(s.status_message));
    deviceKey(key, sizeof(key), "statusint");
    s.status_interval_min = (uint16_t)p.getUShort(key, s.status_interval_min);

    // The two symbol fields hold a single character.  They must be read
    // through a buffer of at least two bytes: Preferences::getString()
    // wants room for the terminating NUL as well, and when the stored
    // string does not fit it returns 0 WITHOUT writing anything - so a
    // one byte buffer silently kept the default and the icon setting never
    // survived a reboot.
    char one[4];
    deviceKey(key, sizeof(key), "symtab");
    if (p.getString(key, one, sizeof(one)) > 0 && one[0]) s.symbol_table = one[0];
    deviceKey(key, sizeof(key), "symcode");
    if (p.getString(key, one, sizeof(one)) > 0 && one[0]) s.symbol_code = one[0];
}

void writeDevice(Preferences &p, const DeviceSettings &s) {
    char key[20];

    deviceKey(key, sizeof(key), "call");
    p.putString(key, s.callsign);
    deviceKey(key, sizeof(key), "ssid");
    p.putUChar(key, s.ssid);
    deviceKey(key, sizeof(key), "pass");
    p.putInt(key, s.passcode);
    deviceKey(key, sizeof(key), "host");
    p.putString(key, s.aprsis_host);
    deviceKey(key, sizeof(key), "port");
    p.putUShort(key, s.aprsis_port);
    deviceKey(key, sizeof(key), "path");
    p.putString(key, s.digipeater_path);
    deviceKey(key, sizeof(key), "radius");
    p.putUShort(key, s.rx_radius_km);
    deviceKey(key, sizeof(key), "filter");
    p.putBool(key, s.use_radius_filter);
    deviceKey(key, sizeof(key), "tx");
    p.putBool(key, s.tx_enabled);
    deviceKey(key, sizeof(key), "lat");
    p.putDouble(key, s.lat);
    deviceKey(key, sizeof(key), "lon");
    p.putDouble(key, s.lon);
    deviceKey(key, sizeof(key), "posv");
    p.putBool(key, s.position_valid);
    deviceKey(key, sizeof(key), "beacon");
    p.putUShort(key, s.beacon_interval_min);
    deviceKey(key, sizeof(key), "status");
    p.putString(key, s.status_message);
    deviceKey(key, sizeof(key), "statusint");
    p.putUShort(key, s.status_interval_min);
    deviceKey(key, sizeof(key), "symtab");
    p.putString(key, s.symbol_table == '\\' ? "\\" : "/");
    deviceKey(key, sizeof(key), "symcode");
    {
        char code[2] = {s.symbol_code, '\0'};
        p.putString(key, code);
    }
}

// -------------------------------------------------------------- migration

/* The keys used by the very first firmware version, which stored one flat
 * set of values. */
const char *kLegacyKeys[] = {"ssid", "pass", "call", "host", "port",
                             "path", "radius", "tx"};

/* Read a flat set of settings written by the oldest firmware version. */
bool readLegacy(Preferences &p, Profile &prof, DeviceSettings &dev) {
    if (!p.isKey("call")) return false;

    profiles::setDefaults(prof);
    profiles::setDefaults(dev);
    p.getString("ssid", prof.wifi_ssid, sizeof(prof.wifi_ssid));
    p.getString("pass", prof.wifi_pass, sizeof(prof.wifi_pass));
    p.getString("call", dev.callsign, sizeof(dev.callsign));
    p.getString("host", dev.aprsis_host, sizeof(dev.aprsis_host));
    dev.aprsis_port = (uint16_t)p.getUShort("port", dev.aprsis_port);
    p.getString("path", dev.digipeater_path, sizeof(dev.digipeater_path));
    dev.rx_radius_km = (uint16_t)p.getUShort("radius", dev.rx_radius_km);
    dev.tx_enabled = p.getBool("tx", dev.tx_enabled);
    snprintf(prof.name, sizeof(prof.name), "%s", "迁移的旧配置");
    profiles::sanitize(prof);
    profiles::sanitize(dev);
    return true;
}

void eraseLegacy(Preferences &p) {
    for (size_t i = 0; i < sizeof(kLegacyKeys) / sizeof(kLegacyKeys[0]); i++) {
        p.remove(kLegacyKeys[i]);
    }
}

/* The fields that used to live in profile 0 and now live in the device
 * record.  Removing them needs a READ-WRITE handle: with a read-only one
 * Preferences::remove() refuses and the keys stay behind forever. */
const char *kMovedKeys[] = {"c", "s", "k", "h", "o", "d", "r", "t", "f",
                            "la", "lo", "pv"};

void eraseMovedProfileKeys(Preferences &p) {
    char key[16];
    for (size_t i = 0; i < sizeof(kMovedKeys) / sizeof(kMovedKeys[0]); i++) {
        profileKey(key, sizeof(key), 0, kMovedKeys[i]);
        if (p.isKey(key)) p.remove(key);
    }
}

/* The second firmware version kept everything in profile 0.  Move the
 * device related fields into the single device record. */
bool migrateProfileToDevice(Preferences &p, DeviceSettings &dev) {
    char key[16];

    profileKey(key, sizeof(key), 0, "c");
    if (!p.isKey(key)) return false;

    p.getString(key, dev.callsign, sizeof(dev.callsign));
    profileKey(key, sizeof(key), 0, "s");
    dev.ssid = p.getUChar(key, dev.ssid);
    profileKey(key, sizeof(key), 0, "k");
    dev.passcode = p.getInt(key, dev.passcode);
    profileKey(key, sizeof(key), 0, "h");
    p.getString(key, dev.aprsis_host, sizeof(dev.aprsis_host));
    profileKey(key, sizeof(key), 0, "o");
    dev.aprsis_port = (uint16_t)p.getUShort(key, dev.aprsis_port);
    profileKey(key, sizeof(key), 0, "d");
    p.getString(key, dev.digipeater_path, sizeof(dev.digipeater_path));
    profileKey(key, sizeof(key), 0, "r");
    dev.rx_radius_km = (uint16_t)p.getUShort(key, dev.rx_radius_km);
    profileKey(key, sizeof(key), 0, "t");
    dev.tx_enabled = p.getBool(key, dev.tx_enabled);
    profileKey(key, sizeof(key), 0, "f");
    dev.use_radius_filter = p.getBool(key, dev.use_radius_filter);
    profileKey(key, sizeof(key), 0, "la");
    dev.lat = p.getDouble(key, dev.lat);
    profileKey(key, sizeof(key), 0, "lo");
    dev.lon = p.getDouble(key, dev.lon);
    profileKey(key, sizeof(key), 0, "pv");
    dev.position_valid = p.getBool(key, dev.position_valid);

    eraseMovedProfileKeys(p);
    return true;
}

/* Read back what was just written.  A write that silently did nothing
 * (NVS full, handle not open, ...) is the worst kind of bug: the page
 * says "saved" and the settings are gone after the reboot. */
bool verify(const Store &s, int count) {
    if (!prefs.begin(kNs, true)) return false;

    bool ok = prefs.getUChar("np", 0) == (uint8_t)count;

    char key[20];
    char text[80];
    deviceKey(key, sizeof(key), "call");
    if (ok) {
        text[0] = '\0';
        prefs.getString(key, text, sizeof(text));
        ok = strcmp(text, s.device.callsign) == 0;
    }
    if (ok) {
        deviceKey(key, sizeof(key), "port");
        ok = (uint16_t)prefs.getUShort(key, 0) == s.device.aprsis_port;
    }
    if (ok) {
        deviceKey(key, sizeof(key), "symcode");
        text[0] = '\0';
        prefs.getString(key, text, sizeof(text));
        ok = text[0] == s.device.symbol_code;
    }
    if (ok && count > 0) {
        int index = s.active < count ? s.active : 0;
        profileKey(key, sizeof(key), index, "n");
        text[0] = '\0';
        prefs.getString(key, text, sizeof(text));
        ok = strcmp(text, s.items[index].name) == 0;
    }

    prefs.end();
    return ok;
}

}  // namespace

void setDefaults(Store &s) {
    lock();
    memset(&s, 0, sizeof(s));
    // A factory fresh gateway has NO "配网信息" at all: the first one is
    // created when the user adds it.  Only the device record gets defaults.
    s.count = 0;
    s.active = 0;
    profiles::setDefaults(s.device);
    unlock();
}

void load(Store &s) {
    lock();
    setDefaults(s);

    /* Read-write on purpose.
     *
     * The migrations below have to erase the keys they take over.  With a
     * read-only handle Preferences::remove() returns false and does
     * nothing, so the old keys stayed in the flash - and then the
     * migration ran again on EVERY boot, overwrote the settings that had
     * just been saved and wrote them back.  That is why nothing the page
     * changed ever survived a restart. */
    if (!prefs.begin(kNs, false)) {
        unlock();
        return;
    }

    uint8_t version = prefs.getUChar("ver", 0);
    uint8_t count = prefs.getUChar("np", 0);
    uint8_t active = prefs.getUChar("act", 0);
    bool dirty = false;

    if (version == 0 && count == 0) {
        // Nothing written by this layout yet: maybe the flash still holds
        // the settings of the oldest firmware version.  A store that was
        // written by this layout always carries "ver", so a stored profile
        // list with zero entries is never mistaken for "nothing stored".
        Profile legacyProfile;
        DeviceSettings legacyDevice;
        if (!prefs.isKey("s_call") &&
            readLegacy(prefs, legacyProfile, legacyDevice)) {
            s.items[0] = legacyProfile;
            s.count = 1;
            s.active = 0;
            s.device = legacyDevice;
            eraseLegacy(prefs);
            dirty = true;
        }
    } else {
        if (count > PROFILE_MAX) count = PROFILE_MAX;
        for (uint8_t i = 0; i < count; i++) {
            readProfile(prefs, i, s.items[i]);
            profiles::sanitize(s.items[i]);
        }
        s.count = count;
        s.active = active < count ? active : 0;

        readDevice(prefs, s.device);

        // The device record may still live in profile 0.  It is taken over
        // ONLY when the new record has never been written; otherwise the
        // stale keys would overwrite whatever was saved since.
        if (!prefs.isKey("s_call")) {
            if (migrateProfileToDevice(prefs, s.device)) dirty = true;
        } else {
            // Leftovers of an earlier version: remove them so that they
            // can never be picked up again.
            eraseMovedProfileKeys(prefs);
        }
        profiles::sanitize(s.device);
    }

    prefs.end();
    unlock();

    if (dirty || version != kLayoutVersion) save(s);
}

bool save(const Store &s) {
    lock();

    // Zero is a legal number of profiles: a fresh gateway stores none.
    int count = s.count > PROFILE_MAX ? PROFILE_MAX : s.count;
    if (count < 0) count = 0;

    if (!prefs.begin(kNs, false)) {
        unlock();
        return false;
    }
    prefs.putUChar("ver", kLayoutVersion);
    prefs.putUChar("np", (uint8_t)count);
    prefs.putUChar("act", (uint8_t)(count > 0 && s.active < count ? s.active : 0));
    for (int i = 0; i < count; i++) {
        writeProfile(prefs, i, s.items[i]);
    }
    // Drop the fields of profiles that no longer exist.
    for (int i = count; i < PROFILE_MAX; i++) {
        eraseProfile(prefs, i);
    }
    writeDevice(prefs, s.device);
    prefs.end();

    bool ok = verify(s, count);
    unlock();
    return ok;
}

/* List every key in the namespace, for the serial console. */
void dumpKeys() {
    nvs_iterator_t it = nvs_entry_find("nvs", kNs, NVS_TYPE_ANY);
    if (!it) {
        Serial.println("  (nothing stored in this namespace)");
        return;
    }
    while (it) {
        nvs_entry_info_t info;
        nvs_entry_info(it, &info);
        Serial.printf("  %-12s type=%d\n", info.key, (int)info.type);
        it = nvs_entry_next(it);
    }
    // A NULL iterator was already released by the library.
}

/* The profile in use.
 *
 * A store may legitimately hold no profile at all (a factory fresh
 * gateway).  In that case items[0] is handed out: it is zeroed, so reading
 * from it is harmless, but the caller must check `count` before it writes
 * to it or expects it to be stored. */
Profile *active(Store &s) {
    lock();
    if (s.active < 0 || s.active >= s.count) {
        s.active = 0;
    }
    unlock();
    return &s.items[s.active];
}

}  // namespace settings

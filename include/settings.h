/*
 * settings.h - the stored configuration.
 *
 * The settings live in NVS so they survive a reboot:
 *
 *   items[]   the "配网信息", several of them, one of them active
 *   device    everything else, a single record for the device
 *
 * This module is the only place that talks to NVS.  Everything above it
 * works with the plain data model, which keeps the logic testable on a
 * host machine.
 */
#pragma once

#include "profiles.h"

namespace settings {

struct Store {
    Profile items[PROFILE_MAX];
    int count;          // how many "配网信息" are stored
    int active;         // index of the one in use
    DeviceSettings device;   // the single record of everything else
};

/* Apply the factory defaults: no "配网信息" at all, and the device record
 * filled with its defaults.  The first profile is created when the user
 * adds one. */
void setDefaults(Store &s);

/* Read the configuration from NVS.  Settings written by older firmware
 * versions are migrated into the new layout. */
void load(Store &s);

/* Write the configuration back to NVS.
 *
 * Returns false when the write did not survive a read-back, so that a
 * caller can tell the user instead of pretending everything is fine. */
bool save(const Store &s);

/* Print every key stored in the namespace (serial console helper). */
void dumpKeys();

/* The profile in use.  Never NULL, but when `count` is zero the store holds
 * no profile at all and the pointer refers to a zeroed entry: check `count`
 * before writing through it. */
Profile *active(Store &s);

/* The web server runs in its own task and may change the store while the
 * main loop is reading it, so the store is guarded by a mutex.  The lock is
 * recursive, so a locked section may call the other functions here. */
void lock();
void unlock();

}  // namespace settings

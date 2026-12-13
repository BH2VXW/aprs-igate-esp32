/*
 * webui.h - the configuration web page.
 *
 * The page is rendered as a single HTML document with the style sheet and
 * the script inline: the gateway has no access to the internet, so nothing
 * may be loaded from outside.
 *
 * The configuration is split in two parts, and so is the page:
 *
 *   /       the list: the status, the single "其他设置" record and the
 *           table of "配网信息"
 *   /p?id=N edit one "配网信息"
 *   /s      edit the single "其他设置" record
 */
#pragma once

#include <stdint.h>

#include <string>

#include "profiles.h"
#include "settings.h"

namespace webui {

/* What the gateway is doing right now; shown on the list page. */
struct Status {
    bool ap_mode = false;
    bool aprsis_connected = false;
    std::string wifi_ssid;
    std::string wifi_ip;
    uint32_t rx_frames = 0;
    uint32_t crc_errors = 0;
    std::string app_version;
    std::string hostname;       // the mDNS name, e.g. "aprs-gw.local"
    char clock[24] = {0};       // the time the gateway believes it is
};

/* The list page. */
std::string renderIndex(const settings::Store &store, const Status &status);

/* The edit page for one "配网信息".  An id below zero means "a new one". */
std::string renderProfile(const Profile &p, int id);

/* The edit page for the single "其他设置" record. */
std::string renderDevice(const DeviceSettings &s);

/* A short page shown after a change was made. */
std::string renderMessage(const std::string &title, const std::string &text);

/* The diagnostic page of the HTTPS part.  It is reachable over plain HTTP,
 * so it also works when the TLS server does not come up. */
std::string renderTlsReport(const std::string &report);

/* The machine readable status document. */
std::string renderStatusJson(const settings::Store &store, const Status &status);

}  // namespace webui

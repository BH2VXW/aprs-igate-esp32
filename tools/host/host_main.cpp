/*
 * host_main.cpp - run the firmware's codec self test on a PC.
 *
 * The ax25.cpp / afsk.cpp / aprs_is.cpp / position.cpp / profiles.cpp /
 * webform.cpp / webui.cpp / selftest.cpp sources are compiled UNCHANGED;
 * only the Arduino API is replaced by the shim in host_shim.h.  That makes
 * this a real test of the code that goes on the radio, not of a separate
 * copy.
 *
 * With --preview the configuration pages are written to
 * tools/host/preview-*.html so that they can be opened in a browser and
 * looked at without flashing anything.
 */
#include "host_shim.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>

#include "profiles.h"
#include "settings.h"
#include "webui.h"

FakeSerial Serial;

void FakeSerial::printf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(stdout, fmt, ap);
    va_end(ap);
}

void runSelfTest();

namespace {

void writeFile(const char *path, const std::string &text) {
    FILE *file = std::fopen(path, "wb");
    if (!file) {
        std::fprintf(stderr, "cannot write %s\n", path);
        return;
    }
    std::fwrite(text.c_str(), 1, text.size(), file);
    std::fclose(file);
    std::printf("wrote %s (%u bytes)\n", path, (unsigned)text.size());
}

void dumpPages() {
    settings::Store store;
    std::memset(&store, 0, sizeof(store));
    profiles::setDefaults(store.items[0]);
    profiles::setDefaults(store.items[1]);
    profiles::setDefaults(store.device);
    store.count = 2;
    store.active = 0;

    snprintf(store.items[0].name, sizeof(store.items[0].name), "%s", "家里");
    snprintf(store.items[0].wifi_ssid, sizeof(store.items[0].wifi_ssid), "%s", "HomeWiFi");

    snprintf(store.items[1].name, sizeof(store.items[1].name), "%s", "车载便携");
    snprintf(store.items[1].wifi_ssid, sizeof(store.items[1].wifi_ssid), "%s", "CarHotspot");

    snprintf(store.device.callsign, sizeof(store.device.callsign), "%s", "BG5ESN-1");
    snprintf(store.device.aprsis_host, sizeof(store.device.aprsis_host), "%s",
             "rotate.aprs2.net");
    store.device.lat = 38.9042;
    store.device.lon = -121.5321;
    store.device.position_valid = true;
    store.device.use_radius_filter = true;
    snprintf(store.device.status_message, sizeof(store.device.status_message), "%s",
             "网关在线");

    webui::Status status;
    status.app_version = "1.1.0";
    status.wifi_ssid = "HomeWiFi";
    status.wifi_ip = "192.168.1.42";
    status.aprsis_connected = true;
    status.rx_frames = 128;
    status.crc_errors = 3;
    status.hostname = "aprs-gw.local";

    writeFile("tools/host/preview-index.html", webui::renderIndex(store, status));
    writeFile("tools/host/preview-profile.html", webui::renderProfile(store.items[0], 0));
    writeFile("tools/host/preview-device.html", webui::renderDevice(store.device));
    writeFile("tools/host/preview-status.json", webui::renderStatusJson(store, status));
}

}  // namespace

int main(int argc, char **argv) {
    runSelfTest();

    for (int i = 1; i < argc; i++) {
        if (std::strcmp(argv[i], "--preview") == 0) {
            dumpPages();
        }
    }
    return 0;
}

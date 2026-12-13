/*
 * main.cpp - ESP32 APRS gateway.
 *
 * Topology
 * --------
 *
 *   radio (K-head)            APRS-IS network
 *        |  audio in  ----+          ^
 *        |               |          |
 *        +--> ESP32 <----+----------+
 *              |
 *              +--> PTT transistor --> radio PTT
 *
 * The gateway is half duplex: while it transmits, the receiver is muted and
 * the audio input is ignored, so the gateway does not hear its own output.
 *
 * Configuration
 * -------------
 * The configuration is split in two (see profiles.h):
 *
 *   Profile          the "配网信息": which Wi-Fi network to join and which
 *                    APRS-IS server to talk to.  Several of them can be
 *                    stored, one of them is the active one.
 *
 *   DeviceSettings   everything else: the call sign, the passcode, where
 *                    the gateway stands, the beacon, the symbol.  One single
 *                    record, the same on every network.
 *
 * Both are edited on the configuration web page, which is served on port 80
 * and, with a self-signed certificate, on port 443.  The HTTPS port is not
 * optional decoration: browsers refuse to hand out the phone's location on
 * a plain HTTP page.
 *
 * Console
 * -------
 *   status              show the current state
 *   profiles            list the stored "配网信息"
 *   use <n>             make configuration n the active one
 *   set wifi <ssid> [pass]
 *   set name <text>
 *   set host <host> [port]
 *   set call <CALL>
 *   set pass <code>     0 = compute from the call sign, -1 = receive only
 *   set path <WIDE1-1>
 *   set radius <km>
 *   set lat <degrees>
 *   set lon <degrees>
 *   set beacon <minutes>
 *   set status <text>
 *   set symbol <table> <code>
 *   pos                 show the gateway position
 *   tx <text>           transmit a text message to the radio
 *   save                store the settings
 *   selftest            run the codec self test
 *   help
 */
#include <Arduino.h>
#include <DNSServer.h>
#include <ESPmDNS.h>
#include <WiFi.h>

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "afsk.h"
#include "aprs_is.h"
#include "ax25.h"
#include "config.h"
#include "position.h"
#include "profiles.h"
#include "settings.h"
#include "webserver.h"
#include "webui.h"

// --------------------------------------------------------------------------
// state
// --------------------------------------------------------------------------

static settings::Store g_store;      // every stored configuration
static Profile g_profile;             // snapshot of the active one
static DeviceSettings g_device;       // snapshot of the device settings
static afsk::Modulator g_tx;
static afsk::Demodulator g_rx;
static WiFiClient g_aprsis;
static DNSServer g_dns;

enum class LinkState {
    kIdle,
    kConnecting,
    kConnected,
};

static LinkState g_link = LinkState::kIdle;
static uint32_t g_last_rx_ms = 0;
static uint32_t g_last_keepalive_ms = 0;
static uint32_t g_retry_ms = 0;
static bool g_ap_mode = false;
static uint32_t g_led_ms = 0;
static uint32_t g_ap_started_ms = 0;
static uint32_t g_ap_last_retry_ms = 0;
static uint32_t g_wifi_retry_ms = 0;   // when the next re-join may start

// TX state
static bool g_tx_active = false;
static bool g_tx_done = false;
static uint32_t g_tx_started_ms = 0;
static uint32_t g_tx_drop_ms = 0;
static bool g_ptt_on = false;
static size_t g_tx_frame_len = 0;
static uint8_t g_tx_frame[AFSK_MAX_FRAME];

// RX accumulation
static uint8_t g_rx_frame[AFSK_MAX_FRAME];
static size_t g_rx_frame_len = 0;

// --------------------------------------------------------------------------
// helpers
// --------------------------------------------------------------------------

static void logLine(const char *fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    Serial.println(buf);
}

static void setLed(bool on) {
    digitalWrite(PIN_LED, on ? HIGH : LOW);
}

static void setPtt(bool on) {
    if (on == g_ptt_on) return;
    g_ptt_on = on;
    digitalWrite(PIN_PTT, on ? HIGH : LOW);
    logLine("[ptt] %s", on ? "TX" : "RX");
}

// Push samples into the DAC ring buffer; the timer ISR drains it.
static void dacFeed(const int16_t *samples, size_t n);

// Self test of the AX.25 / AFSK codecs (see selftest.cpp).
void runSelfTest();

// --------------------------------------------------------------------------
// the active configuration
// --------------------------------------------------------------------------

/* Change the active profile under the lock and refresh the snapshot the
 * main loop works with. */
template <typename Fn>
static void updateProfile(Fn mutate) {
    settings::lock();
    if (g_store.count < 1) {
        // A factory fresh gateway has no profile: create the first one
        // instead of writing into a slot that is not stored.
        profiles::setDefaults(g_store.items[0]);
        snprintf(g_store.items[0].name, sizeof(g_store.items[0].name), "%s",
                 "配置 1");
        g_store.count = 1;
        g_store.active = 0;
    }
    Profile *profile = settings::active(g_store);
    mutate(*profile);
    profiles::sanitize(*profile);
    g_profile = *profile;
    settings::unlock();
}

/* Change the device settings under the lock and refresh the snapshot. */
template <typename Fn>
static void updateDevice(Fn mutate) {
    settings::lock();
    mutate(g_store.device);
    profiles::sanitize(g_store.device);
    g_device = g_store.device;
    settings::unlock();
}

/* Replace the snapshots with the stored values. */
static void refreshActive() {
    settings::lock();
    g_profile = *settings::active(g_store);
    g_device = g_store.device;
    settings::unlock();
}

// --------------------------------------------------------------------------
// Wi-Fi
// --------------------------------------------------------------------------

static void startMdns() {
    static bool started = false;
    if (started) return;   // a re-join must not announce the name twice
    if (MDNS.begin(WEB_HOSTNAME)) {
        MDNS.addService("http", "tcp", WEB_HTTP_PORT);
        MDNS.addService("https", "tcp", WEB_HTTPS_PORT);
        logLine("[mdns] %s.local", WEB_HOSTNAME);
        started = true;
    } else {
        logLine("[mdns] could not start; use the IP address instead");
    }
}

/* Join one network and wait until it associates or the timeout expires. */
static bool joinNetwork(const Profile &p, uint32_t timeout_ms) {
    WiFi.disconnect();
    delay(100);
    WiFi.mode(WIFI_STA);
    WiFi.setHostname(WEB_HOSTNAME);
    WiFi.begin(p.wifi_ssid, p.wifi_pass);

    uint32_t t0 = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - t0 < timeout_ms) {
        delay(250);
    }
    return WiFi.status() == WL_CONNECTED;
}

/* True when at least one "配网信息" is stored, with or without a network
 * name: every stored entry is given a chance to connect. */
static bool hasStoredProfiles() {
    settings::lock();
    bool found = g_store.count > 0;
    settings::unlock();
    return found;
}

/* True when at least one stored entry carries a network name.  Used only to
 * decide whether it is worth interrupting the configuration AP to retry. */
static bool anyNetworkNamed() {
    settings::lock();
    bool found = false;
    for (int i = 0; i < g_store.count && !found; i++) {
        found = g_store.items[i].wifi_ssid[0] != '\0';
    }
    settings::unlock();
    return found;
}

/* Join the network of the active "配网信息".  When that one cannot be
 * reached the other stored ones are tried in turn, so that a gateway that
 * was carried somewhere else still comes online without anyone opening the
 * configuration page.  An entry without a network name is tried as well.
 *
 * The entry that worked becomes the active one and is written to the
 * flash, so the next start goes straight to it instead of wasting another
 * timeout on the network that is not there. */
static bool joinStoredNetwork() {
    // A copy of the list: the store must not stay locked while the radio
    // spends seconds trying to associate, the web server task needs it.
    static Profile items[PROFILE_MAX];
    int order[PROFILE_MAX];
    int count = 0;
    int active = 0;

    settings::lock();
    count = g_store.count > PROFILE_MAX ? PROFILE_MAX : g_store.count;
    active = g_store.active;
    for (int i = 0; i < count; i++) items[i] = g_store.items[i];
    settings::unlock();

    int candidates = profiles::connectionOrder(items, count, active, order,
                                                PROFILE_MAX);
    if (candidates == 0) {
        logLine("[wifi] no network profile is stored");
        return false;
    }

    for (int k = 0; k < candidates; k++) {
        int index = order[k];
        const Profile &p = items[index];
        // The active entry with a network name gets the long timeout; an
        // entry without a name cannot be expected to associate quickly.
        uint32_t timeout = (k == 0 && p.wifi_ssid[0]) ? WIFI_JOIN_TIMEOUT_MS
                                                      : WIFI_FALLBACK_TIMEOUT_MS;
        logLine("[wifi] %d/%d trying %s (%s) ...", k + 1, candidates,
                p.wifi_ssid[0] ? p.wifi_ssid : "(no network name)", p.name);

        if (joinNetwork(p, timeout)) {
            logLine("[wifi] connected, address %s",
                    WiFi.localIP().toString().c_str());
            if (index != active) {
                settings::lock();
                g_store.active = index;
                bool stored = settings::save(g_store);
                settings::unlock();
                logLine("[wifi] switched to profile %d (%s)%s", index, p.name,
                        stored ? "" : "  [could NOT be stored]");
            }
            refreshActive();
            startMdns();
            return true;
        }
        logLine("[wifi] %s did not answer",
                p.wifi_ssid[0] ? p.wifi_ssid : "(no network name)");
    }

    logLine("[wifi] none of the %d stored profiles could be reached",
            candidates);
    WiFi.disconnect();
    return false;
}

// --------------------------------------------------------------------------
// APRS-IS
// --------------------------------------------------------------------------

/* The server command that asks for the traffic around the gateway. */
static void buildRadiusFilter(char *out, size_t cap) {
    out[0] = '\0';
    if (!g_device.use_radius_filter) return;
    if (!g_device.position_valid) return;
    if (g_device.rx_radius_km == 0) return;
    snprintf(out, cap, "filter r/%.4f/%.4f/%u", g_device.lat, g_device.lon,
             (unsigned)g_device.rx_radius_km);
}

static bool aprsisConnect() {
    char filter[80];
    buildRadiusFilter(filter, sizeof(filter));

    int pass = profiles::resolvePasscode(g_device);

    if (g_aprsis.connect(g_device.aprsis_host, g_device.aprsis_port)) {
        char line[192];
        aprsis::build_login(g_device.callsign, pass, filter, line, sizeof(line));
        g_aprsis.print(line);
        logLine("[aprs-is] connected to %s:%u, pass %d%s%s", g_device.aprsis_host,
                g_device.aprsis_port, pass, filter[0] ? ", " : "", filter);
        g_link = LinkState::kConnected;
        g_last_rx_ms = millis();
        g_last_keepalive_ms = millis();
        return true;
    }
    g_link = LinkState::kIdle;
    logLine("[aprs-is] connect to %s:%u failed", g_device.aprsis_host,
            g_device.aprsis_port);
    return false;
}

static void aprsisDisconnect() {
    if (g_link == LinkState::kConnected) {
        g_aprsis.stop();
        logLine("[aprs-is] disconnected");
    }
    g_link = LinkState::kIdle;
}

// --------------------------------------------------------------------------
// transmit path
// --------------------------------------------------------------------------

static void startTransmit(const uint8_t *frame, size_t len) {
    if (g_tx_active) return;
    if (len > sizeof(g_tx_frame)) return;
    memcpy(g_tx_frame, frame, len);
    g_tx_frame_len = len;

    if (!g_tx.start(g_tx_frame, g_tx_frame_len)) {
        logLine("[tx] failed to build waveform");
        return;
    }
    g_tx_active = true;
    g_tx_started_ms = millis();
    // Key the radio slightly before the first sample goes out: the PTT
    // contact needs a moment to settle and the transmitter needs to ramp up.
    setPtt(true);
    logLine("[tx] transmitting %u bytes", (unsigned)len);
}

static void serviceTx() {
    if (!g_tx_active) return;

    static int16_t chunk[512];
    size_t n = g_tx.render(chunk, sizeof(chunk) / sizeof(chunk[0]));
    if (n) {
        dacFeed(chunk, n);
        return;   // more to send next time round
    }
    // The waveform is done; keep the PTT closed for the tail delay so the
    // radio transmits the trailing flags before it drops the carrier.
    if (!g_tx_done) {
        g_tx_done = true;
        g_tx_drop_ms = millis() + 100;
    }
    if ((int32_t)(millis() - g_tx_drop_ms) >= 0) {
        g_tx_active = false;
        g_tx_done = false;
        setPtt(false);
        logLine("[tx] done");
    }
}

// --------------------------------------------------------------------------
// receive path
// --------------------------------------------------------------------------

static void serviceRx() {
    // A parsed frame is about 600 bytes; keep it out of the loop task's
    // stack, which also has to survive the web server and the console.
    static ax25::Frame f;
    size_t len = 0;
    while (g_rx.takeFrame(g_rx_frame, sizeof(g_rx_frame), &len)) {
        if (!ax25::parse_ui(g_rx_frame, len, f)) continue;

        char text[256];
        size_t n = aprsis::format_for_network(f, g_device.callsign,
                                              g_device.tx_enabled, text,
                                              sizeof(text));
        if (n == 0) {
            logLine("[rx] frame not gated (dropped)");
            continue;
        }
        logLine("[rx] %s", text);
        if (g_link == LinkState::kConnected) {
            g_aprsis.print(text);
            g_aprsis.print("\r\n");
        }
    }
}

// --------------------------------------------------------------------------
// audio task
// --------------------------------------------------------------------------

// The DAC output is produced by a timer ISR so the sample rate is stable;
// the ISR pulls samples from a ring buffer filled by the TX path.
static volatile int16_t g_dac_ring[1024];
static volatile size_t g_dac_head = 0;   // write position
static volatile size_t g_dac_tail = 0;   // read position (ISR)
static portMUX_TYPE g_dac_mux = portMUX_INITIALIZER_UNLOCKED;

extern "C" void IRAM_ATTR dacIsr() {
    size_t tail = g_dac_tail;
    size_t head = g_dac_head;
    if (tail != head) {
        int16_t s = g_dac_ring[tail];
        tail = (tail + 1) % (sizeof(g_dac_ring) / sizeof(g_dac_ring[0]));
        g_dac_tail = tail;
        dacWrite(PIN_TX_AUDIO, (uint8_t)((s >> 8) + 128));
    } else {
        // Underrun: output the mid point so the radio hears silence.
        dacWrite(PIN_TX_AUDIO, 128);
    }
}

static void dacFeed(const int16_t *samples, size_t n) {
    for (size_t i = 0; i < n; i++) {
        size_t head = g_dac_head;
        size_t next = (head + 1) % (sizeof(g_dac_ring) / sizeof(g_dac_ring[0]));
        if (next == g_dac_tail) break;      // ring full, drop the rest
        g_dac_ring[head] = samples[i];
        g_dac_head = next;
    }
}

// The receive path samples the radio's audio output with the ADC.
static void rxTask(void *arg) {
    (void)arg;
    analogSetPinAttenuation(PIN_RX_AUDIO, ADC_11db);
    // The sample block lives in static storage: the task's stack is small
    // and the ADC driver needs some of it.
    static int16_t buf[256];
    bool reported = false;
    for (;;) {
        if (g_tx_active) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;                      // do not hear our own transmission
        }
        int n = 0;
        unsigned long t0 = micros();
        while (n < (int)(sizeof(buf) / sizeof(buf[0])) &&
               (micros() - t0) < 20000) {  // ~20 ms of audio
            int v = analogRead(PIN_RX_AUDIO);
            buf[n++] = (int16_t)(((v - 512) * 64));
        }
        g_rx.feedSamples(buf, (size_t)n);

        if (!reported && millis() > 15000) {
            // The smallest free stack this task has ever had.  If it ever
            // gets close to zero the task will be killed by the stack
            // overflow hook, so it is worth knowing.
            reported = true;
            logLine("[rx] stack high water mark: %u bytes",
                    (unsigned)(uxTaskGetStackHighWaterMark(nullptr) * sizeof(StackType_t)));
        }
        vTaskDelay(1);
    }
}

// --------------------------------------------------------------------------
// the clock
// --------------------------------------------------------------------------

/* Set the clock from the network.
 *
 * The ESP32 has no battery backed clock, so after a power cycle it thinks
 * it is 1970 until somebody tells it the time.  That matters for the
 * timestamps in the packets and for anything the user reads on the page.
 *
 * China Standard Time is UTC+8 without daylight saving. */
static void syncClock() {
    configTime(8 * 3600, 0, "ntp.aliyun.com", "pool.ntp.org", "time.nist.gov");

    struct tm info;
    uint32_t start = millis();
    while (!getLocalTime(&info) && millis() - start < 15000) {
        delay(200);
    }
    if (getLocalTime(&info)) {
        char stamp[32];
        strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", &info);
        logLine("[ntp] the clock is set: %s", stamp);
    } else {
        logLine("[ntp] the clock could not be set (no answer from the NTP server)");
    }
}

// --------------------------------------------------------------------------
// configuration web page
// --------------------------------------------------------------------------

static void webStatus(void *ctx, webui::Status *out) {
    (void)ctx;
    out->ap_mode = g_ap_mode;
    out->aprsis_connected = (g_link == LinkState::kConnected);
    out->wifi_ssid = g_profile.wifi_ssid;
    if (WiFi.status() == WL_CONNECTED) {
        out->wifi_ip = WiFi.localIP().toString().c_str();
    }
    out->rx_frames = g_rx.frames();
    out->crc_errors = g_rx.crcErrors();
    out->app_version = APP_VERSION;
    out->hostname = std::string(WEB_HOSTNAME) + ".local";

    struct tm info;
    if (getLocalTime(&info)) {
        strftime(out->clock, sizeof(out->clock), "%Y-%m-%d %H:%M:%S", &info);
    }
}

static void webRestart(void *ctx) {
    (void)ctx;
    logLine("[web] restarting to apply the new configuration");
    delay(500);          // let the response reach the browser
    ESP.restart();
}

static void startWebServer() {
    if (webserver::running()) return;

    webserver::Hooks hooks;
    hooks.ctx = nullptr;
    hooks.status = &webStatus;
    hooks.restart = &webRestart;

    if (webserver::start(&g_store, hooks)) {
        logLine("[web] configuration page: http://<address>/ and https://<address>/");
    } else {
        logLine("[web] failed to start the configuration web server");
    }
}

// --------------------------------------------------------------------------
// captive portal
// --------------------------------------------------------------------------

static void startCaptivePortal() {
    g_ap_mode = true;
    g_ap_started_ms = millis();
    char ssid[32];
    snprintf(ssid, sizeof(ssid), "%s%04X", AP_SSID_PREFIX,
             (uint16_t)(ESP.getEfuseMac() & 0xFFFF));
    // The network is left open on purpose: the user has to be able to reach
    // the configuration page without knowing a password.
    WiFi.softAP(ssid);
    g_dns.start(53, "*", WiFi.softAPIP());
    logLine("[wifi] configuration AP: %s (open)  http://192.168.4.1", ssid);
}

/* After the AP has been up for a while, try the stored networks again.
 * When nothing worth retrying is stored the AP stays up: the device has
 * nothing else to do, and turning the only way to reach it off would be
 * silly. */
static void serviceCaptivePortal() {
    if (!g_ap_mode) return;
    if (!anyNetworkNamed()) return;
    if (millis() - g_ap_started_ms < AP_HOLD_SECONDS * 1000) return;
    if (millis() - g_ap_last_retry_ms < 60000) return;
    g_ap_last_retry_ms = millis();

    logLine("[wifi] retrying the stored networks");
    g_dns.stop();
    WiFi.softAPdisconnect(true);
    g_ap_mode = false;

    if (joinStoredNetwork()) {
        // The APRS-IS session has to be rebuilt with the new address.
        aprsisDisconnect();
        g_retry_ms = millis() + 1000;
    } else {
        startCaptivePortal();
    }
}

// --------------------------------------------------------------------------
// position beacon and status message
// --------------------------------------------------------------------------

static void serviceBeacon() {
    static uint32_t last_ms = 0;
    if (g_link != LinkState::kConnected) return;
    if (!g_device.position_valid) return;
    if (g_device.beacon_interval_min == 0) return;

    uint32_t period = (uint32_t)g_device.beacon_interval_min * 60;
    uint32_t now = millis();
    if (last_ms != 0 && (now - last_ms) < period * 1000) return;
    last_ms = now;

    char pos[64];
    size_t n = position::formatAprs(g_device.lat, g_device.lon,
                                     g_device.symbol_table, pos, sizeof(pos));
    if (n == 0) return;

    // An uncompressed position report; the symbol code follows the
    // longitude, the symbol table is already inside the position.
    char body[96];
    snprintf(body, sizeof(body), "%s%c", pos, g_device.symbol_code);
    logLine("[beacon] %s", body);

    // The beacon goes to the network only; transmitting it on the air as well
    // would clutter the channel.
    char line[160];
    int m = snprintf(line, sizeof(line), "%s>APRS,TCPIP*:%s\r\n", g_device.callsign, body);
    if (m > 0 && (size_t)m < sizeof(line)) {
        g_aprsis.print(line);
    }
}

static void serviceStatusMessage() {
    static uint32_t last_ms = 0;
    if (g_link != LinkState::kConnected) return;
    if (!g_device.status_message[0]) return;
    if (g_device.status_interval_min == 0) return;

    uint32_t period = (uint32_t)g_device.status_interval_min * 60;
    uint32_t now = millis();
    if (last_ms != 0 && (now - last_ms) < period * 1000) return;
    last_ms = now;

    char line[192];
    int m = snprintf(line, sizeof(line), "%s>APRS,TCPIP*:%s\r\n",
                     g_device.callsign, g_device.status_message);
    if (m > 0 && (size_t)m < sizeof(line)) {
        logLine("[status] %s", g_device.status_message);
        g_aprsis.print(line);
    }
}

// --------------------------------------------------------------------------
// console
// --------------------------------------------------------------------------

static void printHelp() {
    logLine("commands:");
    logLine("  status                 show the current state");
    logLine("  profiles               list the stored configurations");
    logLine("  use <n>                make configuration n the active one");
    logLine("  set wifi <ssid> [pass]");
    logLine("  set name <text>");
    logLine("  set host <host> [port]");
    logLine("  set call <CALL>");
    logLine("  set pass <code>        0 = compute, -1 = receive only");
    logLine("  set path <WIDE1-1>");
    logLine("  set radius <km>");
    logLine("  set lat <degrees>");
    logLine("  set lon <degrees>");
    logLine("  set beacon <minutes>");
    logLine("  set status <text>");
    logLine("  set symbol <table> <code>");
    logLine("  pos                    show the gateway position");
    logLine("  tx <text>              transmit a text message");
    logLine("  selftest               run the codec self test");
    logLine("  save                   store the settings");
    logLine("  nvs                    list the keys stored in the flash");
    logLine("  help");
}

static void printStatus() {
    if (g_store.count > 0) {
        logLine("profile   : %s (%d of %d)", g_profile.name, g_store.active + 1,
                g_store.count);
        logLine("wifi      : %s [%s]", g_profile.wifi_ssid,
                g_ap_mode ? "AP mode" : "associated");
    } else {
        logLine("profile   : (none stored)");
        logLine("wifi      : [%s]", g_ap_mode ? "AP mode" : "not associated");
    }
    logLine("call      : %s (passcode %d)", g_device.callsign,
            profiles::resolvePasscode(g_device));
    logLine("aprs-is   : %s:%u [%s]", g_device.aprsis_host, g_device.aprsis_port,
            g_link == LinkState::kConnected ? "connected" : "offline");
    logLine("digipeater: %s", g_device.digipeater_path);
    logLine("position  : %s", g_device.position_valid ? "set" : "not set");
    if (g_device.position_valid) {
        logLine("  lat/lon: %.5f %.5f", g_device.lat, g_device.lon);
    }
    logLine("symbol    : %c%c", g_device.symbol_table, g_device.symbol_code);
    logLine("radius    : %u km %s", g_device.rx_radius_km,
            g_device.use_radius_filter ? "(filter on)" : "(filter off)");
    logLine("beacon    : %s", g_device.beacon_interval_min
            ? "on" : "off");
    logLine("status    : %s", g_device.status_message[0]
            ? g_device.status_message : "(none)");
    logLine("tx        : %s", g_device.tx_enabled ? "enabled" : "disabled");
    logLine("rx frames : %u   crc errors: %u", g_rx.frames(), g_rx.crcErrors());
}

static void printProfiles() {
    if (g_store.count == 0) {
        logLine("(no profile is stored)");
        return;
    }
    for (int i = 0; i < g_store.count; i++) {
        const Profile &p = g_store.items[i];
        logLine("%c %d: %-12s wifi %s", i == g_store.active ? '*' : ' ',
                i, p.name, p.wifi_ssid[0] ? p.wifi_ssid : "(no network name)");
    }
}

static void handleConsole() {
    static char buf[256];
    static size_t len = 0;
    while (Serial.available()) {
        char c = (char)Serial.read();
        if (c == '\r') continue;
        if (c == '\n') {
            buf[len] = '\0';
            len = 0;
            if (buf[0] == '\0') continue;

            if (strcmp(buf, "help") == 0) {
                printHelp();
            } else if (strcmp(buf, "selftest") == 0) {
                runSelfTest();
            } else if (strcmp(buf, "status") == 0) {
                printStatus();
            } else if (strcmp(buf, "profiles") == 0) {
                printProfiles();
            } else if (strcmp(buf, "pos") == 0) {
                logLine("position  : %s", g_device.position_valid ? "set" : "not set");
                if (g_device.position_valid) {
                    logLine("  lat/lon: %.5f %.5f", g_device.lat, g_device.lon);
                    char aprs[64];
                    if (position::formatAprs(g_device.lat, g_device.lon,
                                             g_device.symbol_table, aprs,
                                             sizeof(aprs))) {
                        logLine("  aprs   : %s%c", aprs, g_device.symbol_code);
                    }
                }
            } else if (strncmp(buf, "use ", 4) == 0) {
                int index = atoi(buf + 4);
                settings::lock();
                if (index >= 0 && index < g_store.count) {
                    g_store.active = index;
                    bool stored = settings::save(g_store);
                    logLine("active profile -> %d (%s)%s", index,
                            g_store.items[index].name,
                            stored ? "" : "  [could NOT be stored]");
                } else {
                    logLine("no such profile");
                }
                settings::unlock();
                refreshActive();
            } else if (strncmp(buf, "set ", 4) == 0) {
                char *key = buf + 4;
                char *val = strchr(key, ' ');
                if (val) *val++ = '\0';
                if (strcmp(key, "wifi") == 0 && val) {
                    char *pass = strchr(val, ' ');
                    if (pass) *pass++ = '\0';
                    updateProfile([&](Profile &p) {
                        snprintf(p.wifi_ssid, sizeof(p.wifi_ssid), "%s", val);
                        if (pass) snprintf(p.wifi_pass, sizeof(p.wifi_pass), "%s", pass);
                    });
                    logLine("set wifi -> %s", g_profile.wifi_ssid);
                } else if (strcmp(key, "name") == 0 && val) {
                    updateProfile([&](Profile &p) {
                        snprintf(p.name, sizeof(p.name), "%s", val);
                    });
                    logLine("set name -> %s", g_profile.name);
                } else if (strcmp(key, "host") == 0 && val) {
                    char *port = strchr(val, ' ');
                    if (port) *port++ = '\0';
                    updateDevice([&](DeviceSettings &s) {
                        snprintf(s.aprsis_host, sizeof(s.aprsis_host), "%s", val);
                        if (port) s.aprsis_port = (uint16_t)atoi(port);
                    });
                    logLine("set host -> %s:%u", g_device.aprsis_host, g_device.aprsis_port);
                } else if (strcmp(key, "call") == 0 && val) {
                    updateDevice([&](DeviceSettings &s) {
                        snprintf(s.callsign, sizeof(s.callsign), "%s", val);
                    });
                    logLine("set call -> %s", g_device.callsign);
                } else if (strcmp(key, "pass") == 0 && val) {
                    updateDevice([&](DeviceSettings &s) {
                        s.passcode = (int32_t)atoi(val);
                    });
                    logLine("set pass -> %d (login uses %d)", (int)g_device.passcode,
                            profiles::resolvePasscode(g_device));
                } else if (strcmp(key, "path") == 0 && val) {
                    updateDevice([&](DeviceSettings &s) {
                        snprintf(s.digipeater_path, sizeof(s.digipeater_path), "%s", val);
                    });
                    logLine("set path -> %s", g_device.digipeater_path);
                } else if (strcmp(key, "radius") == 0 && val) {
                    updateDevice([&](DeviceSettings &s) {
                        s.rx_radius_km = (uint16_t)atoi(val);
                    });
                    logLine("set radius -> %u km", g_device.rx_radius_km);
                } else if (strcmp(key, "lat") == 0 && val) {
                    double lat = 0.0;
                    if (position::parseDegrees(val, &lat)) {
                        updateDevice([&](DeviceSettings &s) { s.lat = lat; });
                    } else {
                        logLine("not a number: %s", val);
                    }
                    logLine("set lat -> %.5f", g_device.lat);
                } else if (strcmp(key, "lon") == 0 && val) {
                    double lon = 0.0;
                    if (position::parseDegrees(val, &lon)) {
                        updateDevice([&](DeviceSettings &s) { s.lon = lon; });
                    } else {
                        logLine("not a number: %s", val);
                    }
                    logLine("set lon -> %.5f", g_device.lon);
                } else if (strcmp(key, "beacon") == 0 && val) {
                    updateDevice([&](DeviceSettings &s) {
                        s.beacon_interval_min = (uint16_t)atoi(val);
                    });
                    logLine("set beacon -> every %u minutes", g_device.beacon_interval_min);
                } else if (strcmp(key, "status") == 0 && val) {
                    updateDevice([&](DeviceSettings &s) {
                        snprintf(s.status_message, sizeof(s.status_message), "%s", val);
                    });
                    logLine("set status -> %s", g_device.status_message);
                } else if (strcmp(key, "symbol") == 0 && val) {
                    char *code = strchr(val, ' ');
                    if (code) *code++ = '\0';
                    updateDevice([&](DeviceSettings &s) {
                        s.symbol_table = (val[0] == '\\') ? '\\' : '/';
                        if (code && code[0]) s.symbol_code = code[0];
                    });
                    logLine("set symbol -> %c%c", g_device.symbol_table,
                            g_device.symbol_code);
                } else {
                    logLine("unknown setting");
                }
            } else if (strcmp(buf, "save") == 0) {
                settings::lock();
                bool stored = settings::save(g_store);
                settings::unlock();
                if (stored) {
                    logLine("settings saved");
                } else {
                    logLine("settings could NOT be stored - see the nvs command");
                }
            } else if (strcmp(buf, "nvs") == 0) {
                logLine("keys in the flash:");
                settings::dumpKeys();
            } else if (strncmp(buf, "tx ", 3) == 0) {
                // Build a status message and transmit it.
                ax25::Address path[1];
                strncpy(path[0].call, "WIDE1-1", sizeof(path[0].call) - 1);
                path[0].ssid = 1;
                path[0].h_bit = false;
                const char *text = buf + 3;
                char body[128];
                snprintf(body, sizeof(body), ">%s", text);
                uint8_t frame[AFSK_MAX_FRAME];
                size_t len = ax25::build_ui(frame, sizeof(frame), "APRS", 0,
                                            g_device.callsign, g_device.ssid, path, 1,
                                            (const uint8_t *)body,
                                            (uint8_t)strlen(body));
                if (len) startTransmit(frame, len);
            } else {
                logLine("unknown command, try 'help'");
            }
        } else if (len < sizeof(buf) - 1) {
            buf[len++] = c;
        }
    }
}

// --------------------------------------------------------------------------
// setup / loop
// --------------------------------------------------------------------------

void setup() {
    Serial.begin(CONSOLE_BAUD);
    delay(200);
    logLine("\n%s %s starting", APP_NAME, APP_VERSION);

    pinMode(PIN_LED, OUTPUT);
    pinMode(PIN_PTT, OUTPUT);
    digitalWrite(PIN_PTT, LOW);

    settings::load(g_store);
    refreshActive();
    if (g_store.count > 0) {
        logLine("profile   : %s (%d of %d)", g_profile.name,
                g_store.active + 1, g_store.count);
    } else {
        logLine("profile   : (none stored)");
    }
    logLine("call sign : %s", g_device.callsign);

    g_tx.begin(AFSK_SAMPLE_RATE, AFSK_TX_AMPLITUDE);
    g_rx.begin(AFSK_SAMPLE_RATE, AFSK_CORR_WINDOW);

    // The ADC1 driver takes a mutex on every read and creates it on the
    // first one.  Do that here, while the heap is still healthy, so that
    // a failure shows up in this line and not as a crash in the receive
    // task half a minute later.
    analogSetPinAttenuation(PIN_RX_AUDIO, ADC_11db);
    int first = analogRead(PIN_RX_AUDIO);
    logLine("[adc] first read of GPIO%d: %d (free heap %u bytes)", PIN_RX_AUDIO,
            first, (unsigned)ESP.getFreeHeap());

    // Bring up the DAC timer.  One sample per timer tick at the sample rate.
    hw_timer_t *timer = timerBegin(0, 80, true);   // 1 MHz tick
    timerAttachInterrupt(timer, &dacIsr, true);
    timerAlarmWrite(timer, 1000000 / AFSK_SAMPLE_RATE, true);
    timerAlarmEnable(timer);

    // Wi-Fi: try every stored network, or bring up the configuration AP.
    // The AP is only opened here, at start-up: a gateway that loses its
    // association while it runs keeps retrying quietly instead of
    // hijacking the user's phone onto an open network.
    bool online = false;
    if (hasStoredProfiles()) {
        online = joinStoredNetwork();
    }
    if (!online) {
        logLine("[wifi] no network, starting the configuration AP");
        startCaptivePortal();
    } else {
        syncClock();
        logLine("[web] open https://%s.local/ or https://%s/", WEB_HOSTNAME,
                WiFi.localIP().toString().c_str());
    }

    // The configuration page is reachable in both modes: through the
    // captive portal AP, and over the local network.
    startWebServer();

    // The receive task decodes audio.  It used to have 4096 bytes, which
    // the frame extractor overflowed; it now needs far less because all
    // of its buffers live in the demodulator object, but 8192 leaves room
    // for the ADC driver and for whatever the next change adds.
    BaseType_t created = xTaskCreatePinnedToCore(rxTask, "rx", 8192, nullptr, 5,
                                                 nullptr, 1);
    if (created != pdPASS) {
        logLine("[rx] the receive task could not be created!");
    }

    g_retry_ms = millis() + 1000;
}

void loop() {
    handleConsole();
    serviceBeacon();
    serviceStatusMessage();
    serviceCaptivePortal();

    // Wi-Fi watchdog.  A lost association is not an emergency: the stored
    // networks are tried again and again, and the configuration AP is NOT
    // brought up here -- that only happens at start-up, when nothing at
    // all could be joined.
    static uint32_t last_wifi_check = 0;
    if (millis() - last_wifi_check > 5000) {
        last_wifi_check = millis();
        if (!g_ap_mode && WiFi.status() != WL_CONNECTED &&
            (int32_t)(millis() - g_wifi_retry_ms) >= 0) {
            g_wifi_retry_ms = millis() + WIFI_RETRY_SECONDS * 1000;
            logLine("[wifi] lost the association, looking for a stored network");
            if (hasStoredProfiles() && joinStoredNetwork()) {
                aprsisDisconnect();
                g_retry_ms = millis() + 1000;
            } else {
                logLine("[wifi] no stored network could be reached; "
                        "retrying in %d s (restart the gateway to open the "
                        "configuration AP)", WIFI_RETRY_SECONDS);
            }
        }
    }

    // APRS-IS session
    if (!g_ap_mode && WiFi.status() == WL_CONNECTED) {
        if (g_link != LinkState::kConnected) {
            if ((int32_t)(millis() - g_retry_ms) >= 0) {
                g_retry_ms = millis() + APRSIS_RECONNECT_SEC * 1000;
                aprsisConnect();
            }
        } else {
            if (g_aprsis.available()) {
                String line = g_aprsis.readStringUntil('\n');
                line.trim();
                if (line.length() > 0) {
                    g_last_rx_ms = millis();
                    if (line[0] == '#') {
                        logLine("[aprs-is] %s", line.c_str());
                    } else {
                        // A packet from the network: gate it to the radio.
                        if (g_device.tx_enabled && !g_tx_active) {
                            uint8_t frame[AFSK_MAX_FRAME];
                            size_t flen = 0;
                            if (aprsis::build_for_radio(line.c_str(),
                                                       g_device.callsign,
                                                       g_device.ssid,
                                                       g_device.digipeater_path,
                                                       frame, sizeof(frame),
                                                       &flen)) {
                                logLine("[aprs-is] -> radio: %s", line.c_str());
                                startTransmit(frame, flen);
                            }
                        }
                    }
                }
            }
            // Keepalive
            if (millis() - g_last_keepalive_ms > APRSIS_KEEPALIVE_SEC * 1000) {
                g_last_keepalive_ms = millis();
                g_aprsis.print("# keepalive\r\n");
            }
            // Link timeout
            if (millis() - g_last_rx_ms > APRSIS_TIMEOUT_SEC * 1000) {
                logLine("[aprs-is] timeout, reconnecting");
                aprsisDisconnect();
                g_retry_ms = millis() + APRSIS_RECONNECT_SEC * 1000;
            }
        }
    }

    serviceTx();
    serviceRx();

    // Status LED: slow blink when idle, fast when linked.
    static bool led_state = false;
    if (millis() - g_led_ms > (g_link == LinkState::kConnected ? 250 : 1000)) {
        g_led_ms = millis();
        led_state = !led_state;
        setLed(led_state);
    }

    delay(2);
}

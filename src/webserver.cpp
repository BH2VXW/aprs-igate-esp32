/*
 * webserver.cpp - the configuration web server.
 *
 * Built on the ESP-IDF http server, which the Arduino framework ships as
 * well.  Using it instead of the Arduino WebServer buys two things: the
 * handlers run in their own task, so a slow page does not stall the modem,
 * and the same code can serve the page over TLS, which the phone's
 * location service insists on.
 *
 * URI matching
 * ------------
 * The default matcher of the framework compares the whole request URI with
 * strncmp(), and the request URI carries the query string.  So "/p?id=0"
 * does not match the template "/p" and the page answers "not found".
 *
 * The matcher below compares only the path part of the URI, and the
 * template "/*" matches everything - it is registered last and catches the
 * probes of the captive portal.
 */
#include "webserver.h"

#include <Arduino.h>
#include <esp_http_server.h>
#include <esp_https_server.h>
#include <esp_system.h>
#include <lwip/sockets.h>
#include <mbedtls/pk.h>
#include <mbedtls/x509_crt.h>

#include <arpa/inet.h>
#include <netinet/in.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <string>

#include "config.h"
#include "position.h"
#include "profiles.h"
#include "tls_cert.h"
#include "webform.h"

namespace webserver {

namespace {

/* The ESP-IDF version in this framework has no typedef for the handler
 * pointer, so declare one here. */
typedef esp_err_t (*UriHandler)(httpd_req_t *req);

httpd_handle_t s_http = nullptr;
httpd_handle_t s_https = nullptr;
settings::Store *g_store = nullptr;
Hooks g_hooks;

/* What the TLS part did when it was set up. */
char g_tls_report[1024];
bool g_https_up = false;
bool g_port443_open = false;

/* ------------------------------------------------------------------ */
/* URI matching                                                        */
/* ------------------------------------------------------------------ */

bool uriMatch(const char *uriTemplate, const char *uriToMatch, size_t matchUpTo) {
    (void)matchUpTo;
    return webform::uriMatch(uriTemplate, uriToMatch);
}

/* ------------------------------------------------------------------ */
/* small helpers                                                       */
/* ------------------------------------------------------------------ */

void copyString(char *dst, size_t cap, const std::string &src) {
    snprintf(dst, cap, "%s", src.c_str());
}

void sendHtml(httpd_req_t *req, const std::string &html) {
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_send(req, html.c_str(), html.size());
}

void sendJson(httpd_req_t *req, const std::string &json) {
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, json.c_str(), json.size());
}

void sendRedirect(httpd_req_t *req, const char *location) {
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", location);
    httpd_resp_send(req, "", 0);
}

/* Read the request body of a form post. */
std::string readBody(httpd_req_t *req) {
    if (req->content_len == 0) return std::string();
    size_t len = req->content_len;
    if (len > 4096) len = 4096;          // no form field is that long

    std::string body;
    body.reserve(len + 1);
    char *buffer = new char[len + 1];
    size_t received = 0;
    while (received < len) {
        int n = httpd_req_recv(req, buffer + received, len - received);
        if (n <= 0) break;
        received += (size_t)n;
    }
    buffer[received] = '\0';
    body.assign(buffer, received);
    delete[] buffer;
    return body;
}

/* The query string of the request, without the question mark. */
std::string readQuery(httpd_req_t *req) {
    char buffer[256];
    if (httpd_req_get_url_query_str(req, buffer, sizeof(buffer)) != ESP_OK) {
        return std::string();
    }
    return std::string(buffer);
}

webui::Status currentStatus() {
    webui::Status status;
    if (g_hooks.status) g_hooks.status(g_hooks.ctx, &status);
    return status;
}

/* ------------------------------------------------------------------ */
/* TLS diagnostics                                                     */
/* ------------------------------------------------------------------ */

/* Try to connect to a port on this device.  When the gateway says that
 * https:// does not work, the first question is whether anything is
 * listening at all - and this answers it without guessing. */
bool portIsOpen(uint16_t port) {
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) return false;

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = inet_addr("127.0.0.1");

    int rc = connect(sock, (struct sockaddr *)&addr, sizeof(addr));
    close(sock);
    return rc == 0;
}

/* mbedTLS reads a PEM from the very first byte of the buffer.  A blank
 * line in front of the header makes its PEM reader skip the real header
 * and report MBEDTLS_ERR_PEM_NO_HEADER_FOOTER_PRESENT (-0x2180), so skip
 * any leading whitespace before handing the text over. */
const char *pemStart(const char *pem) {
    while (*pem == '\n' || *pem == '\r' || *pem == ' ' || *pem == '\t') pem++;
    return pem;
}

/* The PEM text and the length that mbedTLS accepts for it. */
struct PemSource {
    const char *text = nullptr;
    size_t length = 0;
    const char *variant = "";
};

/* A copy of the PEM without its trailing newline, so that the terminating
 * NUL sits directly behind the "-----END ...-----" footer.  The certificate
 * and the key need a copy each: they are probed one after the other and
 * the result of the first one has to survive. */
char g_trimmedCert[2048];
char g_trimmedKey[2048];

size_t makeTrimmed(const char *pem, char *out, size_t cap) {
    size_t len = strlen(pem);
    while (len > 0 && (pem[len - 1] == '\n' || pem[len - 1] == '\r')) len--;
    if (len + 1 > cap) return 0;
    memcpy(out, pem, len);
    out[len] = '\0';
    return len;
}

bool tryCert(const char *pem, size_t len) {
    /* mbedtls_x509_crt_parse() releases the chain head itself when the
     * parse fails, so the head must not live on the stack: a stack
     * address handed to free() corrupts the heap, and the damage only
     * shows up much later as a crash somewhere else entirely. */
    mbedtls_x509_crt *cert = (mbedtls_x509_crt *)calloc(1, sizeof(mbedtls_x509_crt));
    if (!cert) return false;
    mbedtls_x509_crt_init(cert);
    int ret = mbedtls_x509_crt_parse(cert, (const unsigned char *)pem, len);
    if (ret != 0) {
        // The library has already released the head - touching it again
        // would be a double free.
        return false;
    }
    mbedtls_x509_crt_free(cert);   // releases the chain and the head
    return true;
}

bool tryKey(const char *pem, size_t len) {
    /* The private key is a little different: on an error the library
     * empties the context and leaves it valid, so it can be released
     * either way. */
    mbedtls_pk_context *key = (mbedtls_pk_context *)calloc(1, sizeof(mbedtls_pk_context));
    if (!key) return false;
    mbedtls_pk_init(key);
    int ret = mbedtls_pk_parse_key(key, (const unsigned char *)pem, len, NULL, 0);
    mbedtls_pk_free(key);
    free(key);
    return ret == 0;
}

/* Ask the library which spelling of the PEM it accepts.
 *
 * mbedTLS wants a NUL terminated string, and some versions of
 * mbedtls_x509_crt_parse() look at the last byte of the buffer and bail
 * out with MBEDTLS_ERR_PEM_NO_HEADER_FOOTER_PRESENT (-0x2180) when that
 * byte is not the terminating NUL.  Other versions are happy without it,
 * and some want the footer to be the very last thing before the NUL.
 *
 * Instead of guessing, try the three usual spellings and keep the one
 * that parses. */
PemSource probePem(const char *pem, bool isCertificate) {
    PemSource best;
    size_t len = strlen(pem);
    char *trimmed = isCertificate ? g_trimmedCert : g_trimmedKey;

    if ((isCertificate ? tryCert(pem, len) : tryKey(pem, len))) {
        best.text = pem; best.length = len; best.variant = "不含结尾 NUL";
        return best;
    }
    if ((isCertificate ? tryCert(pem, len + 1) : tryKey(pem, len + 1))) {
        best.text = pem; best.length = len + 1; best.variant = "含结尾 NUL";
        return best;
    }
    size_t trimmedLen = makeTrimmed(pem, trimmed, 2048);
    if (trimmedLen) {
        if ((isCertificate ? tryCert(trimmed, trimmedLen + 1)
                           : tryKey(trimmed, trimmedLen + 1))) {
            best.text = trimmed; best.length = trimmedLen + 1;
            best.variant = "去掉尾部换行后含结尾 NUL";
            return best;
        }
    }
    return best;
}

/* Parse the certificate and the key with mbedTLS and write down what
 * happened.  This is the same work the HTTPS server does, so a failure
 * here is the reason for a failing handshake. */
void checkCertificate(char *out, size_t cap, const PemSource &cert,
                      const PemSource &key) {
    size_t used = 0;

    used += snprintf(out + used, cap - used,
                     "证书长度：%u 字节（%s）\n", (unsigned)cert.length,
                     cert.variant);
    if (cert.text) {
        mbedtls_x509_crt *crt = (mbedtls_x509_crt *)calloc(1, sizeof(mbedtls_x509_crt));
        if (crt) {
            mbedtls_x509_crt_init(crt);
            int ret = mbedtls_x509_crt_parse(crt, (const unsigned char *)cert.text,
                                             cert.length);
            if (ret == 0) {
                char subject[160];
                mbedtls_x509_dn_gets(subject, sizeof(subject), &crt->subject);
                used += snprintf(out + used, cap - used,
                                 "证书解析：正常\n  主题：%s\n"
                                 "  有效期：%04d-%02d-%02d 到 %04d-%02d-%02d\n",
                                 subject,
                                 crt->valid_from.year, crt->valid_from.mon, crt->valid_from.day,
                                 crt->valid_to.year, crt->valid_to.mon, crt->valid_to.day);
                // mbedtls_x509_crt_free() releases the head as well, so
                // there is nothing left to free here.
                mbedtls_x509_crt_free(crt);
            } else {
                used += snprintf(out + used, cap - used,
                                 "证书解析：失败 (mbedtls -0x%04x)\n", -ret);
                // The library released the head on the error path.
            }
        }
    } else {
        used += snprintf(out + used, cap - used, "证书解析：三种写法都不行\n");
    }

    used += snprintf(out + used, cap - used,
                     "私钥长度：%u 字节（%s）\n", (unsigned)key.length,
                     key.variant);
    used += snprintf(out + used, cap - used, "私钥解析：%s\n",
                     key.text ? "正常" : "三种写法都不行");
}

/* ------------------------------------------------------------------ */
/* handlers                                                            */
/* ------------------------------------------------------------------ */

esp_err_t handleRoot(httpd_req_t *req) {
    settings::lock();
    std::string html = webui::renderIndex(*g_store, currentStatus());
    settings::unlock();
    sendHtml(req, html);
    return ESP_OK;
}

/* Everything that is not a known address: the captive portal of the
 * configuration AP probes odd paths and expects to be redirected to the
 * configuration page. */
esp_err_t handleCatchAll(httpd_req_t *req) {
    sendRedirect(req, "/");
    return ESP_OK;
}

esp_err_t handleProfileEdit(httpd_req_t *req) {
    webform::Fields query;
    query.parse(readQuery(req).c_str());
    int id = query.getInt("id", -1);

    Profile profile;
    settings::lock();
    if (id >= 0 && id < g_store->count) {
        profile = g_store->items[id];
    } else {
        id = -1;
        profiles::setDefaults(profile);
        snprintf(profile.name, sizeof(profile.name), "%s", "新配置");
    }
    settings::unlock();

    sendHtml(req, webui::renderProfile(profile, id));
    return ESP_OK;
}

esp_err_t handleDeviceEdit(httpd_req_t *req) {
    DeviceSettings device;
    settings::lock();
    device = g_store->device;
    settings::unlock();
    sendHtml(req, webui::renderDevice(device));
    return ESP_OK;
}

esp_err_t handleStatusJson(httpd_req_t *req) {
    settings::lock();
    std::string json = webui::renderStatusJson(*g_store, currentStatus());
    settings::unlock();
    sendJson(req, json);
    return ESP_OK;
}

/* The certificate in DER form, so that a phone can install and trust it. */
esp_err_t handleCertificate(httpd_req_t *req) {
    httpd_resp_set_type(req, "application/x-x509-ca-cert");
    httpd_resp_set_hdr(req, "Content-Disposition",
                       "attachment; filename=\"aprs-gw.cer\"");
    httpd_resp_send(req, (const char *)kTlsCertificateDer, kTlsCertificateDerLen);
    return ESP_OK;
}

/* The same certificate in PEM form, for the tools that want that. */
esp_err_t handleCertificatePem(httpd_req_t *req) {
    const char *pem = pemStart(kTlsCertificate);
    httpd_resp_set_type(req, "application/x-pem-file");
    httpd_resp_set_hdr(req, "Content-Disposition",
                       "attachment; filename=\"aprs-gw.pem\"");
    httpd_resp_send(req, pem, strlen(pem));
    return ESP_OK;
}

/* What the TLS part is doing.  Reachable over plain HTTP, so it also works
 * when the HTTPS server does not come up. */
esp_err_t handleTlsReport(httpd_req_t *req) {
    sendHtml(req, webui::renderTlsReport(std::string(g_tls_report)));
    return ESP_OK;
}

/* Save one "配网信息". */
esp_err_t handleSaveProfile(httpd_req_t *req, const webform::Fields &form) {
    int id = form.getInt("id", -1);

    settings::lock();

    Profile profile;
    if (id >= 0 && id < g_store->count) {
        profile = g_store->items[id];
    } else {
        profiles::setDefaults(profile);
        id = -1;
        if (g_store->count >= PROFILE_MAX) {
            settings::unlock();
            sendHtml(req, webui::renderMessage("保存失败",
                        "最多只能保存 " + std::to_string((long)PROFILE_MAX) + " 条配网信息。"));
            return ESP_OK;
        }
    }

    if (form.has("name")) copyString(profile.name, sizeof(profile.name), form.get("name"));
    if (form.has("wifi_ssid")) copyString(profile.wifi_ssid, sizeof(profile.wifi_ssid), form.get("wifi_ssid"));
    if (form.has("wifi_pass")) {
        // An empty password field means "keep the stored one".
        std::string pass = form.get("wifi_pass");
        if (!pass.empty()) copyString(profile.wifi_pass, sizeof(profile.wifi_pass), pass);
    }

    profiles::sanitize(profile);

    if (id < 0) {
        g_store->items[g_store->count] = profile;
        g_store->count++;
        g_store->active = g_store->count - 1;   // a new profile becomes the active one
    } else {
        g_store->items[id] = profile;
    }

    bool stored = settings::save(*g_store);
    settings::unlock();

    if (!stored) {
        sendHtml(req, webui::renderMessage("没有保存成功",
            "设置写进存储器后读回来对不上，设备没有重启。"
            "请在串口里输入 nvs 查看存储器状态，然后重试。"));
        return ESP_OK;
    }
    sendHtml(req, webui::renderMessage("已保存",
        "配网信息已经写入设备的存储器，设备正在重启以应用新的设置。"));
    if (g_hooks.restart) g_hooks.restart(g_hooks.ctx);
    return ESP_OK;
}

/* Save the single "其他设置" record. */
esp_err_t handleSaveDevice(httpd_req_t *req, const webform::Fields &form) {
    settings::lock();
    DeviceSettings &device = g_store->device;

    if (form.has("callsign")) copyString(device.callsign, sizeof(device.callsign), form.get("callsign"));
    if (form.has("aprsis_host")) copyString(device.aprsis_host, sizeof(device.aprsis_host), form.get("aprsis_host"));
    if (form.has("aprsis_port")) device.aprsis_port = (uint16_t)form.getInt("aprsis_port", 14580);
    if (form.has("digipeater_path")) copyString(device.digipeater_path, sizeof(device.digipeater_path), form.get("digipeater_path"));
    if (form.has("rx_radius_km")) device.rx_radius_km = (uint16_t)form.getInt("rx_radius_km", 0);
    if (form.has("beacon_interval_min")) device.beacon_interval_min = (uint16_t)form.getInt("beacon_interval_min", 0);
    if (form.has("status_interval_min")) device.status_interval_min = (uint16_t)form.getInt("status_interval_min", 0);
    if (form.has("status_message")) copyString(device.status_message, sizeof(device.status_message), form.get("status_message"));

    if (form.has("passcode")) {
        std::string value = webform::trim(form.get("passcode"));
        if (value.empty()) {
            device.passcode = PROFILE_PASSCODE_AUTO;
        } else {
            device.passcode = (int32_t)atoi(value.c_str());
        }
    }

    device.tx_enabled = form.getBool("tx_enabled");
    device.use_radius_filter = form.getBool("use_radius_filter");

    double lat = 0.0;
    double lon = 0.0;
    bool haveLat = position::parseDegrees(form.get("lat", "").c_str(), &lat);
    bool haveLon = position::parseDegrees(form.get("lon", "").c_str(), &lon);
    if (haveLat && haveLon && position::valid(lat, lon)) {
        device.lat = lat;
        device.lon = lon;
        device.position_valid = true;
    } else {
        device.lat = 0.0;
        device.lon = 0.0;
        device.position_valid = false;
    }

    if (form.has("symbol_table")) {
        std::string table = webform::trim(form.get("symbol_table"));
        device.symbol_table = (table == "\\") ? '\\' : '/';
    }
    if (form.has("symbol_code")) {
        std::string code = webform::trim(form.get("symbol_code"));
        device.symbol_code = code.empty() ? '_' : code[0];
    }

    profiles::sanitize(device);
    bool stored = settings::save(*g_store);
    settings::unlock();

    if (!stored) {
        sendHtml(req, webui::renderMessage("没有保存成功",
            "设置写进存储器后读回来对不上，设备没有重启。"
            "请在串口里输入 nvs 查看存储器状态，然后重试。"));
        return ESP_OK;
    }
    sendHtml(req, webui::renderMessage("已保存",
        "其他设置已经写入设备的存储器，设备正在重启以应用新的设置。"));
    if (g_hooks.restart) g_hooks.restart(g_hooks.ctx);
    return ESP_OK;
}

/* Both forms post to /save; the hidden "id" field tells them apart. */
esp_err_t handleSave(httpd_req_t *req) {
    webform::Fields form;
    form.parse(readBody(req).c_str());
    if (form.get("id", "") == "device") {
        return handleSaveDevice(req, form);
    }
    return handleSaveProfile(req, form);
}

esp_err_t handleActivate(httpd_req_t *req) {
    webform::Fields form;
    form.parse(readBody(req).c_str());
    int id = form.getInt("id", -1);

    settings::lock();
    bool valid = id >= 0 && id < g_store->count;
    bool stored = true;
    if (valid) {
        g_store->active = id;
        stored = settings::save(*g_store);
    }
    settings::unlock();

    if (!valid) {
        sendHtml(req, webui::renderMessage("无法切换",
            "这条配网信息已经不存在，设备没有重启。"));
        return ESP_OK;
    }
    if (!stored) {
        sendHtml(req, webui::renderMessage("没有保存成功",
            "设置写进存储器后读回来对不上，设备没有重启。"));
        return ESP_OK;
    }
    sendHtml(req, webui::renderMessage("已切换",
        "新的配网信息已经启用，设备正在重启。"));
    if (g_hooks.restart) g_hooks.restart(g_hooks.ctx);
    return ESP_OK;
}

esp_err_t handleDelete(httpd_req_t *req) {
    webform::Fields form;
    form.parse(readBody(req).c_str());
    int id = form.getInt("id", -1);

    settings::lock();
    // The last profile may be deleted as well: a gateway without any
    // stored network is a legal state (that is how a fresh one starts).
    bool valid = id >= 0 && id < g_store->count;
    bool stored = true;
    if (valid) {
        for (int i = id; i < g_store->count - 1; i++) {
            g_store->items[i] = g_store->items[i + 1];
        }
        g_store->count--;
        // Wipe the slot that was freed, so that a stale entry can never be
        // mistaken for a stored one.
        memset(&g_store->items[g_store->count], 0, sizeof(Profile));
        if (g_store->active >= g_store->count) g_store->active = g_store->count - 1;
        if (g_store->active < 0) g_store->active = 0;
        stored = settings::save(*g_store);
    }
    settings::unlock();

    if (!valid) {
        sendHtml(req, webui::renderMessage("无法删除",
            "这条配网信息已经不存在，设备没有重启。"));
        return ESP_OK;
    }
    if (!stored) {
        sendHtml(req, webui::renderMessage("没有保存成功",
            "设置写进存储器后读回来对不上，设备没有重启。"));
        return ESP_OK;
    }
    sendHtml(req, webui::renderMessage("已删除",
        "配网信息已经删除，设备正在重启。"));
    if (g_hooks.restart) g_hooks.restart(g_hooks.ctx);
    return ESP_OK;
}

/* ------------------------------------------------------------------ */
/* server setup                                                        */
/* ------------------------------------------------------------------ */

esp_err_t registerUri(httpd_handle_t handle, const char *uri,
                      httpd_method_t method, UriHandler handler) {
    httpd_uri_t descriptor;
    memset(&descriptor, 0, sizeof(descriptor));
    descriptor.uri = uri;
    descriptor.method = method;
    descriptor.handler = handler;
    descriptor.user_ctx = nullptr;
    return httpd_register_uri_handler(handle, &descriptor);
}

esp_err_t registerRoutes(httpd_handle_t handle) {
    esp_err_t err;

    // A route that cannot be registered must not take the whole server
    // down: the other pages still work.
    struct {
        const char *uri;
        httpd_method_t method;
        UriHandler handler;
    } routes[] = {
        {"/", HTTP_GET, handleRoot},
        {"/p", HTTP_GET, handleProfileEdit},
        {"/s", HTTP_GET, handleDeviceEdit},
        {"/status.json", HTTP_GET, handleStatusJson},
        {"/cert.der", HTTP_GET, handleCertificate},
        {"/cert.pem", HTTP_GET, handleCertificatePem},
        {"/tls", HTTP_GET, handleTlsReport},
        {"/save", HTTP_POST, handleSave},
        {"/activate", HTTP_POST, handleActivate},
        {"/delete", HTTP_POST, handleDelete},
        {"/*", HTTP_GET, handleCatchAll},
    };

    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
        err = registerUri(handle, routes[i].uri, routes[i].method, routes[i].handler);
        if (err != ESP_OK) {
            Serial.printf("[web] the route %s could not be registered (%d)\n",
                          routes[i].uri, (int)err);
        }
    }
    return ESP_OK;
}

}  // namespace

bool start(settings::Store *store, const Hooks &hooks) {
    if (s_http || s_https) return true;
    g_store = store;
    g_hooks = hooks;

    // ---- plain HTTP on port 80 ----------------------------------------
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = WEB_HTTP_PORT;
    config.ctrl_port += 1;
    config.max_uri_handlers = 12;
    config.max_open_sockets = 3;
    config.stack_size = 6144;
    config.lru_purge_enable = true;
    config.uri_match_fn = uriMatch;
    if (httpd_start(&s_http, &config) != ESP_OK) {
        s_http = nullptr;
        return false;
    }
    if (registerRoutes(s_http) != ESP_OK) {
        httpd_stop(s_http);
        s_http = nullptr;
        return false;
    }

    // ---- HTTPS on port 443 --------------------------------------------
    size_t used = 0;
    const char *certPem = pemStart(kTlsCertificate);
    const char *keyPem = pemStart(kTlsPrivateKey);

    // Ask mbedTLS which spelling of the PEM it accepts.
    PemSource cert = probePem(certPem, true);
    PemSource key = probePem(keyPem, false);

    uint32_t heapBefore = ESP.getFreeHeap();

    used += snprintf(g_tls_report + used, sizeof(g_tls_report) - used,
                     "HTTPS 服务器\n");
    used += snprintf(g_tls_report + used, sizeof(g_tls_report) - used,
                     "  目标端口：%d\n", WEB_HTTPS_PORT);

    checkCertificate(g_tls_report + used, sizeof(g_tls_report) - used, cert, key);
    used = strlen(g_tls_report);

    if (!cert.text || !key.text) {
        used += snprintf(g_tls_report + used, sizeof(g_tls_report) - used,
                         "证书或私钥无法解析，HTTPS 起不来。\n");
        Serial.printf("[web] %s", g_tls_report);
        return s_http != nullptr;
    }

    // The framework does not say which of the two port fields the TLS
    // server listens on, and the default of the struct is 0 - a server that
    // ends up on port 0 cannot be reached.  So try the combinations and
    // keep the one that really listens on 443.
    struct {
        uint16_t portSecure;
        uint16_t serverPort;
        const char *what;
    } attempts[] = {
        {WEB_HTTPS_PORT, WEB_HTTPS_PORT, "两个字段都设为 443"},
        {WEB_HTTPS_PORT, 0, "只用 port_secure"},
        {0, WEB_HTTPS_PORT, "只用 httpd.server_port"},
    };

    g_https_up = false;
    g_port443_open = false;

    for (size_t i = 0; i < sizeof(attempts) / sizeof(attempts[0]); i++) {
        httpd_ssl_config_t ssl = HTTPD_SSL_CONFIG_DEFAULT();
        ssl.transport_mode = HTTPD_SSL_TRANSPORT_SECURE;
        ssl.port_secure = attempts[i].portSecure;
        ssl.port_insecure = WEB_HTTPS_PORT + 1;
        ssl.httpd.server_port = attempts[i].serverPort;
        ssl.cacert_pem = (const uint8_t *)cert.text;
        ssl.cacert_len = cert.length;
        ssl.prvtkey_pem = (const uint8_t *)key.text;
        ssl.prvtkey_len = key.length;
        ssl.httpd.max_uri_handlers = 12;
        ssl.httpd.max_open_sockets = 2;
        ssl.httpd.stack_size = 8192;
        ssl.httpd.lru_purge_enable = true;
        ssl.httpd.uri_match_fn = uriMatch;

        esp_err_t err = httpd_ssl_start(&s_https, &ssl);
        if (err != ESP_OK) {
            s_https = nullptr;
            used += snprintf(g_tls_report + used, sizeof(g_tls_report) - used,
                             "  %s：启动失败 (esp_err %d / 0x%04x)\n",
                             attempts[i].what, (int)err, (unsigned)err);
            Serial.printf("[web] HTTPS start failed (%s): %d\n", attempts[i].what, (int)err);
            continue;
        }

        registerRoutes(s_https);

        if (portIsOpen(WEB_HTTPS_PORT)) {
            g_https_up = true;
            g_port443_open = true;
            used += snprintf(g_tls_report + used, sizeof(g_tls_report) - used,
                             "  %s：正常，%d 端口可以连接\n", attempts[i].what,
                             WEB_HTTPS_PORT);
            break;
        }

        // It started, but not where it should be.  Try the next one.
        used += snprintf(g_tls_report + used, sizeof(g_tls_report) - used,
                         "  %s：启动了，但 %d 端口连不上\n", attempts[i].what,
                         WEB_HTTPS_PORT);
        httpd_ssl_stop(s_https);
        s_https = nullptr;
    }

    if (!g_https_up) {
        used += snprintf(g_tls_report + used, sizeof(g_tls_report) - used,
                         "→ HTTPS 起不来，https:// 打不开就是这个原因。\n");
    }

    Serial.printf("[web] %s", g_tls_report);
    Serial.printf("[web] free heap before %u, after %u bytes\n",
                  (unsigned)heapBefore, (unsigned)ESP.getFreeHeap());

    return s_http != nullptr;
}

void stop() {
    if (s_https) {
        httpd_ssl_stop(s_https);
        s_https = nullptr;
    }
    if (s_http) {
        httpd_stop(s_http);
        s_http = nullptr;
    }
}

bool running() {
    return s_http != nullptr || s_https != nullptr;
}

}  // namespace webserver

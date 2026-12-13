/*
 * webui.cpp - the configuration web page.
 */
#include "webui.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "aprs_is.h"
#include "webform.h"

namespace webui {

namespace {

const char *kStyle = R"CSS(
* { box-sizing: border-box; }
body {
  margin: 0; padding: 0;
  font: 15px/1.6 -apple-system, "Segoe UI", "PingFang SC", "Microsoft YaHei", sans-serif;
  background: #10151c; color: #e6edf3;
}
a { color: #4aa8ff; }
.wrap { max-width: 920px; margin: 0 auto; padding: 20px 16px 60px; }
header { display: flex; align-items: center; gap: 12px; flex-wrap: wrap; margin-bottom: 18px; }
header h1 { font-size: 20px; margin: 0; font-weight: 600; letter-spacing: .5px; }
.spacer { flex: 1; }
.card {
  background: #171e27; border: 1px solid #232c38; border-radius: 12px;
  padding: 16px 18px; margin-bottom: 16px;
}
.card h2 { font-size: 15px; margin: 0 0 12px; font-weight: 600; color: #9fb0c3; }
.card h2 .tag {
  font-weight: 400; font-size: 12px; color: #7d8fa3; margin-left: 8px;
}
.badge {
  display: inline-block; padding: 2px 9px; border-radius: 20px;
  font-size: 12px; border: 1px solid #2c3846; color: #9fb0c3; white-space: nowrap;
}
.badge.ok { color: #3fd68f; border-color: #1e5c43; background: #10281f; }
.badge.warn { color: #f0b34e; border-color: #6b4d17; background: #2a2010; }
.badge.bad { color: #f2777a; border-color: #6b2626; background: #2a1414; }
.badge.use { color: #4aa8ff; border-color: #1d4a75; background: #0e2033; }
table { width: 100%; border-collapse: collapse; font-size: 14px; }
th, td { text-align: left; padding: 9px 8px; border-bottom: 1px solid #222c37; }
th { color: #7d8fa3; font-weight: 500; font-size: 12px; text-transform: uppercase; letter-spacing: .4px; }
tr:last-child td { border-bottom: none; }
.mono { font-family: ui-monospace, SFMono-Regular, Consolas, monospace; font-size: 13px; }
.dim { color: #7d8fa3; }
.btn {
  display: inline-block; padding: 6px 13px; border-radius: 8px; cursor: pointer;
  border: 1px solid #2c3846; background: #1e2732; color: #e6edf3;
  font-size: 13px; text-decoration: none; line-height: 1.4; white-space: nowrap;
}
.btn:hover { background: #26313e; }
.btn.primary { background: #1b5fa8; border-color: #2470c4; color: #fff; }
.btn.primary:hover { background: #2170bd; }
.btn.danger { color: #f2777a; border-color: #55272a; }
.btn.danger:hover { background: #2a1618; }
.row { display: flex; gap: 8px; align-items: center; flex-wrap: wrap; }
label { display: block; font-size: 13px; color: #9fb0c3; margin-bottom: 5px; }
input[type=text], input[type=password], input[type=number] {
  width: 100%; padding: 8px 10px; border-radius: 8px;
  border: 1px solid #2c3846; background: #101820; color: #e6edf3; font-size: 14px;
}
input:focus { outline: none; border-color: #3d7fc4; }
.field { margin-bottom: 13px; }
.grid { display: grid; grid-template-columns: 1fr 1fr; gap: 0 14px; }
.check { display: flex; align-items: center; gap: 8px; margin-bottom: 13px; }
.check label { margin: 0; color: #cbd6e2; }
.hint { font-size: 12px; color: #6f8095; margin-top: 5px; }
.warnbox {
  border: 1px solid #6b4d17; background: #221a0d; color: #e8c98a;
  padding: 10px 12px; border-radius: 8px; font-size: 13px; margin-bottom: 14px;
}
.stat { display: grid; grid-template-columns: repeat(auto-fit, minmax(140px, 1fr)); gap: 12px; }
.stat div > span:not(.badge) { display: block; font-size: 12px; color: #7d8fa3; }
.stat div b { font-weight: 600; font-size: 14px; word-break: break-all; }
.kv { display: grid; grid-template-columns: repeat(auto-fit, minmax(210px, 1fr)); gap: 10px 18px; }
.kv div span { display: block; font-size: 12px; color: #7d8fa3; }
.kv div b { font-weight: 600; font-size: 14px; word-break: break-all; }
@media (max-width: 640px) {
  .grid { grid-template-columns: 1fr; }
  /* On a narrow screen the table turns into a stack of cards, one per
     stored configuration. */
  table, tbody, tr, td { display: block; width: 100%; }
  thead { display: none; }
  tr {
    border: 1px solid #232c38; border-radius: 10px;
    padding: 4px 0; margin-bottom: 10px; background: #141a22;
  }
  td { border: none; padding: 5px 12px; display: flex; gap: 10px; align-items: flex-start; }
  td::before {
    content: attr(data-label); color: #7d8fa3; font-size: 12px;
    flex: 0 0 72px; padding-top: 2px;
  }
  td .row { gap: 6px; }
}
)CSS";

const char *kScript = R"JS(
// The APRS-IS passcode is computed from the call sign without the SSID:
// a 15 bit XOR of the characters in pairs, seeded with 0x73E2.
function calcPasscode(call) {
  var base = (call || '').toUpperCase().split('-')[0];
  var hash = 0x73E2;
  var i = 0;
  for (; i + 1 < base.length; i += 2) {
    hash ^= (base.charCodeAt(i) & 0xFF) << 8;
    hash ^= (base.charCodeAt(i + 1) & 0xFF);
  }
  if (i < base.length) hash ^= (base.charCodeAt(i) & 0xFF) << 8;
  return hash & 0x7FFF;
}

function setText(id, text) {
  var el = document.getElementById(id);
  if (el) el.textContent = text;
}

function fillPasscode() {
  var call = document.getElementById('callsign').value;
  var box = document.getElementById('passcode');
  if (!call) { alert('请先填写呼号'); return; }
  box.value = calcPasscode(call);
  setText('passhint', '已按呼号 ' + call.toUpperCase() + ' 自动计算。若你的呼号在 APRS-IS 已登记，请改用登记的 passcode。');
}

function locate() {
  if (!window.isSecureContext) {
    alert('浏览器只允许在 HTTPS 页面上读取定位。\n' +
          '请改用 https://' + location.hostname + '/ 打开本页（自签证书，浏览器会提示一次风险，选择继续访问即可）。');
    return;
  }
  if (!navigator.geolocation) { alert('此浏览器不支持定位功能'); return; }
  var btn = document.getElementById('locbtn');
  btn.disabled = true; btn.textContent = '定位中…';
  navigator.geolocation.getCurrentPosition(function (pos) {
    document.getElementById('lat').value = pos.coords.latitude.toFixed(6);
    document.getElementById('lon').value = pos.coords.longitude.toFixed(6);
    btn.disabled = false; btn.textContent = '使用手机定位';
    setText('lohint2', '已填入手机当前定位。如果网关固定在别的位置，请手动改成网关的实际经纬度。');
  }, function (err) {
    btn.disabled = false; btn.textContent = '使用手机定位';
    alert('定位失败：' + err.message + '\n(错误码 ' + err.code + ')');
  }, { enableHighAccuracy: true, timeout: 20000, maximumAge: 60000 });
}

function confirmDelete(name) {
  return confirm('确定要删除配置「' + name + '」吗？此操作不可撤销。');
}

// Picking a symbol from the list fills the text field; the text field
// stays editable so that any character can be used.
function pickSymbol() {
  var sel = document.getElementById('symbol_preset');
  if (sel && sel.value) {
    document.getElementById('symbol_code').value = sel.value;
  }
}

// Show the preset that matches the current symbol, or "自定义".
function syncSymbol() {
  var code = document.getElementById('symbol_code').value;
  var sel = document.getElementById('symbol_preset');
  if (!sel) return;
  for (var i = 0; i < sel.options.length; i++) {
    if (sel.options[i].value && sel.options[i].value === code) {
      sel.selectedIndex = i;
      return;
    }
  }
  sel.selectedIndex = 0;
}
)JS";

std::string fmt(const char *format, ...) {
    char buffer[512];
    va_list ap;
    va_start(ap, format);
    int n = vsnprintf(buffer, sizeof(buffer), format, ap);
    va_end(ap);
    if (n < 0) return std::string();
    if ((size_t)n >= sizeof(buffer)) return std::string(buffer, sizeof(buffer) - 1);
    return std::string(buffer, (size_t)n);
}

std::string positionText(const DeviceSettings &s) {
    if (!s.position_valid) return std::string("未设置");
    return fmt("%.5f, %.5f", s.lat, s.lon);
}

std::string passcodeText(const DeviceSettings &s) {
    if (s.passcode == PROFILE_PASSCODE_AUTO) return std::string("自动计算");
    if (s.passcode == PROFILE_PASSCODE_RXONLY) return std::string("-1 只收不发");
    return fmt("%d", (int)s.passcode);
}

std::string head(const std::string &title) {
    return std::string("<!DOCTYPE html>\n<html lang=\"zh-CN\">\n<head>\n") +
           "<meta charset=\"utf-8\">\n"
           "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">\n" +
           "<title>" + webform::escape(title) + "</title>\n<style>" + kStyle +
           "</style>\n</head>\n<body>\n<div class=\"wrap\">\n";
}

std::string foot(const std::string &extra = "") {
    // The script has to come before anything that uses it, so a page that
    // wires up its buttons passes them in "extra".
    return std::string("</div>\n<script>") + kScript + "</script>\n" + extra +
           "</body>\n</html>\n";
}

std::string textField(const char *label, const char *name, const std::string &value,
                      const char *type, const char *hint) {
    // The id has to match the name: the script in the page finds the fields
    // by id when it fills in the position from the phone.
    std::string out = "<div class=\"field\"><label>" + std::string(label) +
                      "</label><input type=\"" + type + "\" id=\"" + name +
                      "\" name=\"" + name + "\" value=\"" +
                      webform::escape(value) + "\">";
    if (hint && *hint) out += "<div class=\"hint\">" + std::string(hint) + "</div>";
    out += "</div>";
    return out;
}

std::string checkbox(const char *id, const char *name, bool checked,
                      const char *label) {
    std::string out = "<div class=\"check\"><input type=\"checkbox\" id=\"" +
                      std::string(id) + "\" name=\"" + name + "\" value=\"on\"";
    if (checked) out += " checked";
    out += "><label for=\"" + std::string(id) + "\">" + std::string(label) +
           "</label></div>";
    return out;
}

/* The APRS symbols that people actually use.  The first entry is the
 * primary table, the second the alternate one. */
struct SymbolEntry {
    char code;
    const char *name;
};

const SymbolEntry kSymbols[] = {
    {'_', "家 / 固定台"},
    {'-', "汽车"},
    {'>', "自行车"},
    {'%', "摩托车"},
    {'&', "塔 / 中继站"},
    {'#', "数字中继 (digipeater)"},
    {'\'', "电话"},
    {'(', "来源不明"},
    {'*', "短波电台"},
    {'+', "医院"},
    {',', "气球"},
    {'~', "跑步 / 徒步"},
    {'H', "直升机"},
    {'O', "飞行器"},
    {'Y', "帆船"},
    {'T', "地面车辆"},
    {'N', "赛车"},
    {'s', "卫星"},
    {'x', "屋顶天线"},
    {'C', "电脑 / 联网设备"},
    {'[', "警车"},
    {'!', "警笛 / 紧急"},
};

}  // namespace

std::string renderIndex(const settings::Store &store, const Status &status) {
    std::string out = head("APRS 网关配置");

    out += "<header><h1>APRS 网关</h1>";
    out += "<span class=\"badge\">v" + webform::escape(status.app_version) + "</span>";
    if (status.ap_mode) {
        out += "<span class=\"badge warn\">配网模式</span>";
    } else {
        out += "<span class=\"badge ok\">已联网</span>";
    }
    out += "<span class=\"spacer\"></span>";
    out += "<a class=\"btn primary\" href=\"/p?id=-1\">+ 新增配网信息</a>";
    out += "</header>";

    // ---- status ---------------------------------------------------------
    out += "<div class=\"card\"><h2>运行状态</h2><div class=\"stat\">";
    out += "<div><span>APRS-IS</span><b>";
    if (!status.ap_mode) {
        out += status.aprsis_connected ? "<span class=\"badge ok\">已连接</span>"
                                        : "<span class=\"badge bad\">未连接</span>";
    } else {
        out += "<span class=\"badge warn\">未联网</span>";
    }
    out += "</b></div>";
    out += "<div><span>Wi-Fi</span><b>" + webform::escape(status.wifi_ssid);
    if (!status.wifi_ip.empty()) out += " <span class=\"dim\">" + webform::escape(status.wifi_ip) + "</span>";
    out += "</b></div>";
    out += "<div><span>当前配网</span><b>";
    if (store.count > 0 && store.active < store.count) {
        const Profile &p = store.items[store.active];
        out += webform::escape(p.name);
    } else {
        out += "<span class=\"dim\">无</span>";
    }
    out += "</b></div>";
    out += "<div><span>接收帧 / 校验错</span><b>" + fmt("%u / %u", status.rx_frames,
           status.crc_errors) + "</b></div>";
    if (status.clock[0]) {
        out += "<div><span>网关时间</span><b class=\"mono\">" +
               webform::escape(status.clock) + "</b></div>";
    }
    out += "</div>";

    // How to reach this page.  The name only works when mDNS works, the
    // address always does.
    out += "<div class=\"hint\" style=\"margin-top:12px\">配置页地址：";
    if (!status.hostname.empty()) {
        out += "<span class=\"mono\">https://" + webform::escape(status.hostname) +
               "/</span> 或 ";
    }
    if (!status.wifi_ip.empty()) {
        out += "<span class=\"mono\">https://" + webform::escape(status.wifi_ip) + "/</span>";
    } else {
        out += "<span class=\"mono\">http://192.168.4.1/</span>（配网热点）";
    }
    out += "　·　<a href=\"/cert.der\">下载证书</a>（iPhone 需要安装并信任后才能用 https）";
    out += "</div></div>";

    // ---- the single "其他设置" record -----------------------------------
    const DeviceSettings &dev = store.device;
    out += "<div class=\"card\"><h2>基本设置<span class=\"tag\"></span></h2>";
    out += "<div class=\"kv\">";
    out += "<div><span>呼号</span><b class=\"mono\">" + webform::escape(dev.callsign) + "</b></div>";
    out += "<div><span>Passcode</span><b>" + webform::escape(passcodeText(dev)) + "</b></div>";
    out += "<div><span>APRS-IS</span><b class=\"mono\">" +
           webform::escape(dev.aprsis_host) + ":" + fmt("%u", dev.aprsis_port) + "</b></div>";
    out += "<div><span>网关定位</span><b class=\"mono\">" + webform::escape(positionText(dev)) + "</b></div>";
    out += "<div><span>位置过滤接收</span><b>" +
           (dev.use_radius_filter ? fmt("开启（%u km）", dev.rx_radius_km)
                                   : std::string("关闭")) + "</b></div>";
    out += "<div><span>中继路径</span><b class=\"mono\">" + webform::escape(dev.digipeater_path) + "</b></div>";
    out += "<div><span>图标</span><b class=\"mono\">" +
           std::string(dev.symbol_table == '\\' ? "\\\\" : "/") +
           webform::escape(std::string(1, dev.symbol_code)) + "</b></div>";
    out += "<div><span>位置信标</span><b>" +
           (dev.beacon_interval_min ? fmt("每 %u 分钟", dev.beacon_interval_min)
                                    : std::string("关闭")) + "</b></div>";
    out += "<div><span>状态消息</span><b>" +
           (dev.status_message[0] ? webform::escape(dev.status_message)
                                   : std::string("未设置")) + "</b></div>";
    out += "</div>";
    out += "<div class=\"row\" style=\"margin-top:14px\">"
           "<a class=\"btn\" href=\"/s\">编辑基本设置</a></div>";
    out += "</div>";

    // ---- the "配网信息" table -------------------------------------------
    out += "<div class=\"card\"><h2>配网信息<span class=\"tag\">" +
           fmt("%d", store.count) + "/" + fmt("%d", PROFILE_MAX) +
           " 条，可保存多条</span></h2>";

    if (store.count == 0) {
        out += "<p class=\"dim\">还没有保存任何配网信息。点右上角的"
               "“+ 新增配网信息”添加第一条。</p>";
    } else {
        out += "<table><thead><tr><th>名称</th><th>Wi-Fi</th>"
               "<th>操作</th></tr></thead><tbody>";
        for (int i = 0; i < store.count; i++) {
            const Profile &p = store.items[i];
            const bool isActive = (i == store.active);
            out += "<tr>";
            out += "<td data-label=\"名称\">" + webform::escape(p.name);
            if (isActive) out += " <span class=\"badge use\">使用中</span>";
            out += "</td>";
            out += "<td data-label=\"Wi-Fi\">" +
                   webform::escape(p.wifi_ssid[0] ? p.wifi_ssid : "-") + "</td>";
            out += "<td data-label=\"操作\"><div class=\"row\">";
            out += "<a class=\"btn\" href=\"/p?id=" + fmt("%d", i) + "\">编辑</a>";
            if (!isActive) {
                out += "<form method=\"post\" action=\"/activate\" style=\"display:inline\">"
                       "<input type=\"hidden\" name=\"id\" value=\"" + fmt("%d", i) + "\">"
                       "<button class=\"btn\" type=\"submit\">启用</button></form>";
            }
            // Even the last one may be deleted: a gateway without any
            // stored network is a legal state.
            out += "<form method=\"post\" action=\"/delete\" style=\"display:inline\" "
                   "onsubmit=\"return confirmDelete('" + webform::escape(p.name) + "')\">"
                   "<input type=\"hidden\" name=\"id\" value=\"" + fmt("%d", i) + "\">"
                   "<button class=\"btn danger\" type=\"submit\">删除</button></form>";
            out += "</div></td></tr>";
        }
        out += "</tbody></table>";
        out += "<p class=\"dim\">当前启用的配网信息连不上时，设备会依次尝试其余已保存的"
               "配网信息；连上的那一条会自动变成“使用中”。</p>";
    }
    out += "</div>";

    out += "<div class=\"card\"><h2>说明</h2><div class=\"hint\">"
           "<p><b>配网信息</b>：用于配置无线网络链接（WiFi），最多可以保存6条，"
           "可以把常用的热点保存下来，自动切换。当前启用的连不上时，会自动依次尝试"
           "其余已保存的配网信息（没填 Wi-Fi 名称的条目也会尝试）。</p>"
           "<p><b>配网热点</b>：只有开机时所有已保存的配网信息都连不上才会开启，"
           "保持 10 分钟后自动重试；运行中掉线不会开热点，设备只会在后台反复重连，"
           "需要配网时请重启设备。</p>"
           "<p><b>基本设置</b>：呼号、Passcode、位置、中继路径、图标和信标设置、APRS-IS 等。</p>"
           "<p><b>Passcode</b>：留空表示按呼号自动计算，填 <b>-1</b> 表示只收不发。"
           "只有 passcode 正确（verified）的登录才能把电台收到的报文送进 APRS-IS 网络。</p>"
           "<p>保存后设备会重启并应用新的配置。定位功能需要通过 <b>https://</b> 访问本页，"
           "自签证书会让浏览器提示一次风险，选择继续访问即可。</p>"
           "</div></div>";

    out += foot();
    return out;
}

std::string renderProfile(const Profile &p, int id) {
    std::string out = head(id < 0 ? "新增配网信息" : "编辑配网信息");

    out += "<header><h1>";
    out += id < 0 ? "新增配网信息" : "编辑配网信息";
    out += "</h1><span class=\"spacer\"></span>"
           "<a class=\"btn\" href=\"/\">返回列表</a></header>";

    out += "<form method=\"post\" action=\"/save\">";
    out += "<input type=\"hidden\" name=\"id\" value=\"" + fmt("%d", id) + "\">";

    out += "<div class=\"card\"><h2>Wi-Fi</h2>";
    out += textField("名称", "name", p.name, "text", "用来区分家里、车上、便携等不同用法");
    out += "<div class=\"grid\">";
    out += textField("SSID", "wifi_ssid", p.wifi_ssid, "text", "");
    out += "<div class=\"field\"><label>密码</label>"
           "<input type=\"password\" id=\"wifi_pass\" name=\"wifi_pass\" "
           "autocomplete=\"new-password\" value=\"\">"
           "<div class=\"hint\">留空表示不修改已保存的密码</div></div>";
    out += "</div></div>";

    out += "<div class=\"card\"><div class=\"row\">"
           "<button class=\"btn primary\" type=\"submit\">保存并重启</button>"
           "<a class=\"btn\" href=\"/\">取消</a></div></div>";
    out += "</form>";

    out += foot();
    return out;
}

std::string renderDevice(const DeviceSettings &s) {
    std::string out = head("编辑APRS网关设置");

    out += "<header><h1>编辑APRS网关设置</h1><span class=\"spacer\"></span>"
           "<a class=\"btn\" href=\"/\">返回列表</a></header>";

    out += "<form method=\"post\" action=\"/save\">";
    out += "<input type=\"hidden\" name=\"id\" value=\"device\">";

    // ---- identity -------------------------------------------------------
    out += "<div class=\"card\"><h2>呼号与登录</h2>";
    out += textField("呼号（含 SSID）", "callsign", s.callsign, "text", "例如 BH2VXW-1");
    out += "<div class=\"row\" style=\"margin-bottom:10px; align-items:flex-end\">";
    out += "<div style=\"flex:1\"><label>Passcode</label>"
           "<input type=\"text\" name=\"passcode\" id=\"passcode\" value=\"" +
           webform::escape(s.passcode == PROFILE_PASSCODE_AUTO
                               ? std::string("")
                               : fmt("%d", (int)s.passcode)) + "\"></div>";
    out += "<button class=\"btn\" type=\"button\" id=\"calcbtn\">自动计算</button></div>";
    out += "<div class=\"hint\" id=\"passhint\">留空即按呼号自动计算；填 <b>-1</b> 表示只收不发；"
           "也可以填 APRS-IS 给你分配的验证码。</div>";
    out += textField("中继路径", "digipeater_path", s.digipeater_path, "text", "例如 WIDE1-1");
    out += "</div>";

    // ---- APRS-IS --------------------------------------------------------
    out += "<div class=\"card\"><h2>APRS-IS 服务器</h2><div class=\"grid\">";
    out += textField("服务器", "aprsis_host", s.aprsis_host, "text", "轮询地址 rotate.aprs2.net");
    out += textField("端口", "aprsis_port", fmt("%u", s.aprsis_port), "text", "14580");
    out += "</div></div>";

    // ---- position -------------------------------------------------------
    out += "<div class=\"card\"><h2>网关定位</h2>";
    out += "<div class=\"warnbox\">手机浏览器只在 <b>HTTPS</b> 页面上才允许读取定位。"
           "如果你正在用 <b>http://</b> 访问，请改用 <b>https://</b> 地址"
           "（自签证书会提示一次风险，选择继续访问即可）。</div>";
    out += "<div class=\"grid\">";
    out += textField("纬度", "lat", s.position_valid ? fmt("%.6f", s.lat) : "", "text", "正数为北");
    out += textField("经度", "lon", s.position_valid ? fmt("%.6f", s.lon) : "", "text", "正数为东");
    out += "</div>";
    out += "<div class=\"row\"><button class=\"btn\" type=\"button\" id=\"locbtn\">使用手机定位</button></div>";
    out += "<div class=\"hint\" id=\"lohint2\">也可以直接在地图软件里查网关的实际经纬度后填入。</div>";
    out += textField("接收半径 (km)", "rx_radius_km", fmt("%u", s.rx_radius_km), "text", "0 表示不限制");
    out += checkbox("rf", "use_radius_filter", s.use_radius_filter,
                    "按位置过滤接收（登录时向服务器申请半径过滤）");
    out += "</div>";

    // ---- messages -------------------------------------------------------
    out += "<div class=\"card\"><h2>APRS 消息设置</h2><div class=\"grid\">";
    out += textField("位置信标间隔 (分钟)", "beacon_interval_min",
                     fmt("%u", s.beacon_interval_min), "text", "0 表示不发位置信标");
    out += textField("状态消息间隔 (分钟)", "status_interval_min",
                     fmt("%u", s.status_interval_min), "text", "0 表示不发状态消息");
    out += "</div>";
    out += textField("状态消息内容", "status_message", s.status_message, "text",
                     "例如：网关在线，走路中。留空表示不发");
    out += "</div>";

    // ---- symbol ---------------------------------------------------------
    out += "<div class=\"card\"><h2>图标设置</h2><div class=\"grid\">";
    out += "<div class=\"field\"><label>符号表</label>"
           "<select id=\"symbol_table\" name=\"symbol_table\" "
           "style=\"width:100%;padding:8px 10px;border-radius:8px;border:1px solid #2c3846;"
           "background:#101820;color:#e6edf3;font-size:14px\">"
           "<option value=\"/\"";
    if (s.symbol_table != '\\') out += " selected";
    out += ">/ 主表 (/)</option>"
           "<option value=\"\\\"";
    if (s.symbol_table == '\\') out += " selected";
    out += ">\\ 副表 (\\)</option></select>"
           "<div class=\"hint\">主表是常用的那套符号</div></div>";
    out += textField("符号代码", "symbol_code", std::string(1, s.symbol_code), "text",
                     "单字符：_ 家，- 车，> 自行车");
    out += "</div>";

    // The common symbols as a drop down.  Picking one fills the text field,
    // and the text field stays editable for everything else.
    out += "<div class=\"field\"><label>常用图标</label>"
           "<select id=\"symbol_preset\" "
           "style=\"width:100%;padding:8px 10px;border-radius:8px;border:1px solid #2c3846;"
           "background:#101820;color:#e6edf3;font-size:14px\">"
           "<option value=\"\">自定义…</option>";
    for (size_t i = 0; i < sizeof(kSymbols) / sizeof(kSymbols[0]); i++) {
        out += "<option value=\"";
        out += webform::escape(std::string(1, kSymbols[i].code));
        out += "\">";
        out += webform::escape(std::string(1, kSymbols[i].code));
        out += " ";
        out += kSymbols[i].name;
        out += "</option>";
    }
    out += "</select><div class=\"hint\">选中后会自动填到上面的符号代码里，"
           "也可以直接在文本框里写任意字符</div></div>";
    out += "</div>";

    // ---- radio ----------------------------------------------------------
    out += "<div class=\"card\"><h2>电台</h2>";
    out += checkbox("tx", "tx_enabled", s.tx_enabled,
                    "允许把 APRS-IS 的报文发到电台（双向网关）");
    out += "</div>";

    out += "<div class=\"card\"><div class=\"row\">"
           "<button class=\"btn primary\" type=\"submit\">保存并重启</button>"
           "<a class=\"btn\" href=\"/\">取消</a></div></div>";
    out += "</form>";

    // The buttons are wired up after the script that defines the functions
    // has run: putting this earlier would throw "fillPasscode is not
    // defined" and leave both buttons dead.
    out += foot("<script>document.getElementById('calcbtn').onclick=fillPasscode;"
                "document.getElementById('locbtn').onclick=locate;"
                "document.getElementById('symbol_preset').onchange=pickSymbol;"
                "document.getElementById('symbol_code').oninput=syncSymbol;"
                "syncSymbol();</script>");
    return out;
}

std::string renderMessage(const std::string &title, const std::string &text) {
    std::string out = head(title);
    out += "<div class=\"card\"><h2>" + webform::escape(title) + "</h2>";
    out += "<p>" + webform::escape(text) + "</p>";
    out += "<div class=\"row\"><a class=\"btn primary\" href=\"/\">返回配置列表</a></div>";
    out += "</div>";
    out += foot();
    return out;
}

std::string renderTlsReport(const std::string &report) {
    std::string out = head("HTTPS 诊断");
    out += "<div class=\"card\"><h2>HTTPS 诊断</h2>";
    out += "<div class=\"hint\" style=\"white-space:pre-wrap;font-family:ui-monospace,monospace\">";
    out += webform::escape(report);
    out += "</div>";
    out += "<div class=\"row\" style=\"margin-top:14px\">"
           "<a class=\"btn\" href=\"/cert.der\">下载证书 (DER)</a>"
           "<a class=\"btn\" href=\"/cert.pem\">下载证书 (PEM)</a>"
           "<a class=\"btn\" href=\"/\">返回配置列表</a></div>";
    out += "</div>";
    out += foot();
    return out;
}

std::string renderStatusJson(const settings::Store &store, const Status &status) {
    std::string out = "{";
    out += "\"version\":\"" + webform::escape(status.app_version) + "\",";
    out += "\"ap_mode\":" + std::string(status.ap_mode ? "true" : "false") + ",";
    out += "\"aprsis_connected\":" + std::string(status.aprsis_connected ? "true" : "false") + ",";
    out += "\"wifi_ssid\":\"" + webform::escape(status.wifi_ssid) + "\",";
    out += "\"wifi_ip\":\"" + webform::escape(status.wifi_ip) + "\",";
    out += "\"hostname\":\"" + webform::escape(status.hostname) + "\",";
    out += "\"rx_frames\":" + fmt("%u", status.rx_frames) + ",";
    out += "\"crc_errors\":" + fmt("%u", status.crc_errors) + ",";
    out += "\"active\":" + fmt("%d", store.active) + ",";
    out += "\"count\":" + fmt("%d", store.count) + ",";

    const DeviceSettings &dev = store.device;
    out += "\"device\":{";
    out += "\"callsign\":\"" + webform::escape(dev.callsign) + "\",";
    out += fmt("\"ssid\":%u", dev.ssid);
    out += fmt(",\"passcode\":%d", (int)dev.passcode);
    out += fmt(",\"effective_passcode\":%d", aprsis::passcode(dev.callsign));
    out += ",\"aprsis_host\":\"" + webform::escape(dev.aprsis_host) + "\"";
    out += fmt(",\"aprsis_port\":%u", dev.aprsis_port);
    out += ",\"digipeater_path\":\"" + webform::escape(dev.digipeater_path) + "\"";
    out += fmt(",\"rx_radius_km\":%u", dev.rx_radius_km);
    out += fmt(",\"use_radius_filter\":%s", dev.use_radius_filter ? "true" : "false");
    out += fmt(",\"tx_enabled\":%s", dev.tx_enabled ? "true" : "false");
    out += fmt(",\"position_valid\":%s", dev.position_valid ? "true" : "false");
    if (dev.position_valid) {
        out += fmt(",\"lat\":%.6f,\"lon\":%.6f", dev.lat, dev.lon);
    }
    out += fmt(",\"beacon_interval_min\":%u", dev.beacon_interval_min);
    out += fmt(",\"status_interval_min\":%u", dev.status_interval_min);
    out += ",\"status_message\":\"" + webform::escape(dev.status_message) + "\"";
    out += ",\"symbol_table\":\"" +
           std::string(dev.symbol_table == '\\' ? "\\\\" : "/") + "\"";
    out += ",\"symbol_code\":\"" + webform::escape(std::string(1, dev.symbol_code)) + "\"";
    out += "},";

    out += "\"profiles\":[";
    for (int i = 0; i < store.count; i++) {
        const Profile &p = store.items[i];
        if (i) out += ",";
        out += "{\"name\":\"" + webform::escape(p.name) + "\"";
        out += ",\"wifi_ssid\":\"" + webform::escape(p.wifi_ssid) + "\"";
        out += "}";
    }
    out += "]}";
    return out;
}

}  // namespace webui

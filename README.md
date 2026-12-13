# ESP32E APRS 网关（iGate）

用一块 ESP32-WROOM-32E 开发板，把一台 K 头手台（泉盛 UV-K5 / 森海克斯 8600 等）
变成 **APRS 网关**：

- **射频 → 网络**：电台收到的 APRS 包被解调、校验后送进 APRS-IS
- **网络 → 射频**：APRS-IS 上发给本网关的消息被打包、在电台上发射

网关自己的位置在**配网页面**上填写（可以一键取手机定位），不需要外接 GPS。
设备可保存**多条配网信息**，在家 / 在车上 / 便携随时切换。

```
   对讲机 (K 头)                    APRS-IS 网络
        │  RX 音频                       ▲
        ▼                                │
   ┌─────────┐   AFSK 1200bps      ┌────┴─────┐
   │ ESP32E  │ ◄──────────────────► │  TCP 14580│
   │ 网关    │   TX 音频 + PTT      └───────────┘
   └─────────┘
```

---

## 状态

| 部分                                                | 状态                            |
| --------------------------------------------------- | ------------------------------- |
| AX.25 协议层（编解码 / FCS / 地址 / 位填充 / TNC2） | ✅ 已实现并通过逐字节验证       |
| Bell 202 调制解调（1200 baud AFSK）                 | ✅ 已实现，主机闭环自检通过     |
| APRS-IS 客户端（登录 / keepalive / 收发）           | ✅ 已实现                       |
| 网关门控规则（qAR / 三方转发 / 过滤）               | ✅ 已实现并通过用例             |
| PTT 键控、WiFi 配网、串口控制台                     | ✅ 已实现                       |
| 配网页面（HTTP + HTTPS）                            | ✅ 已实现，浏览器端到端验证通过 |
| 配网信息多条 + 其他设置单份                          | ✅ 已实现                       |
| Passcode（自动计算 / 只收不发 / 手动指定）          | ✅ 已实现                       |
| 网关定位（网页填写 + 手机浏览器定位）               | ✅ 已实现                       |
| APRS 消息设置、图标设置                             | ✅ 已实现                       |
| 真实电台联调                                        | ⬜ 待上机验证（需要硬件）       |

**已验证到什么程度？**

- AX.25 帧与公开文档的实例**逐字节相同**（FCS `0xFC52`，4 个地址字段全部吻合）
- AFSK 调制→解调**比特级往返一致**，包括模拟电台 300–3000 Hz 音频带通、±150 Hz 频偏、16 dB 噪声
- 上述验证跑的是**要烧进 ESP32 的同一份 C++ 源码**（主机上编译，Arduino API 用 shim 替换），不是另写一份
- 配网页面在**真实浏览器**里跑过：定位按钮、passcode 自动计算、表单渲染都验证过

```powershell
# 主机上跑固件源码的自检（137 项）
powershell -ExecutionPolicy Bypass -File tools/host/run_selftest.ps1

# 检查内嵌的证书（按 mbedTLS 的规则验一遍）
python tools/check_tls_cert.py

# 把配网页面导出成本地 HTML，在电脑上看效果
.\tools\host\build\host_selftest.exe --preview
```

---

## 快速开始

### 1. 接线

见 **[docs/WIRING.md](docs/WIRING.md)**。要点：

- TX 音频 → 电台 MIC（K 头 3.5mm Ring）
- RX 音频 → 电台 SPK（K 头 2.5mm Tip）→ **必须分压偏置到 1.65V** 再进 ADC
- PTT → 三极管接地触发
- **动手前用万用表实测确认线序**（WIRING.md 第 4 节），不同品牌差异很大

### 2. 编译烧录

```bash
pio run -t upload
pio device monitor        # 115200
```

工具链：PlatformIO + `espressif32@7.0.0` + Arduino ESP32 core 2.0.17。

### 3. 配置（网页）

首次上电没有 WiFi 配置，会自动起一个**无密码**热点 `APRS-GW-xxxx`。
连上后用手机浏览器打开：

```
http://192.168.4.1/      配网用
https://192.168.4.1/     定位功能必须用这个（见下）
```

连上 WiFi 之后，网关在局域网里也能配：

```
https://aprs-gw.local/   （mDNS 名，证书里的 CN 就是它）
https://<网关IP>/        （IP 地址，串口和列表页上都有）
```

> **mDNS 名字打不开？** 有些路由器会拦截组播（IGMP snooping），`aprs-gw.local` 就解析不了。
> 这时直接用 **IP 地址**：串口启动日志里的 `[wifi] connected, address x.x.x.x`，
> 或列表页「运行状态」里显示的 IP。证书是自签的，Chrome / Edge 选一次
> 「高级 → 继续访问」就行。**iPhone 上的 Safari 不允许绕过证书错误**，需要在
> 列表页点「下载证书」安装并信任（设置 → 通用 → 关于本机 → 证书信任设置）。

网页上分两部分：

**配网信息（可保存多条）** —— 只管"连到哪里"

| 字段 | 说明 |
|---|---|
| 名称 | 区分家里 / 车上 / 便携 |
| Wi-Fi SSID / 密码 | 密码留空表示不修改已保存的密码 |

最多 6 条，可新建 / 编辑 / 启用 / 删除。

**其他设置（只有一份）** —— 网关自己的属性，切到哪条配网信息都用同一份

| 字段 | 说明 |
|---|---|
| 呼号 | 含 SSID，例如 `BG5ESN-1` |
| Passcode | 留空 = 按呼号自动计算；`-1` = 只收不发；也可填 APRS-IS 分配的验证码 |
| 中继路径 | 例如 `WIDE1-1` |
| **APRS-IS 服务器 / 端口** | 默认 `rotate.aprs2.net` / `14580` |
| 网关定位 | 手工填经纬度，或点「使用手机定位」由手机浏览器填入 |
| 位置过滤接收 | 可选，登录时向服务器申请 `filter r/纬度/经度/半径` |
| **APRS 消息设置** | 位置信标间隔（分钟，0=关）、状态消息间隔、状态消息内容 |
| **图标设置** | 符号表（`/` 主表 或 `\` 副表）+ 符号代码。**「常用图标」下拉菜单里有 22 个常用符号**（家、车、自行车、摩托车、中继、医院、气球、跑步、飞行器、帆船、卫星…），选中后自动填进文本框；文本框仍然可以直接改，填任意字符 |
| 允许发射 | 是否把 APRS-IS 的报文发到电台 |

保存后设备重启并应用新配置。

> **为什么定位功能必须用 HTTPS？**
> Chrome 和 Safari 的 Geolocation API **只在安全上下文（HTTPS）下开放**，明文 HTTP 页面
> 调用 `navigator.geolocation` 会被直接拒绝，连权限弹窗都不会出。ESP32 用的是
> **自签证书**（`tools/make_tls_cert.py` 生成），浏览器会提示一次风险，
> 选「高级 → 继续访问」即可，之后页面就被当作安全上下文，定位按钮正常工作。
> 证书只用来让浏览器认这个页面，**不做身份认证**——私钥本来就编在固件里，谁拿到固件谁都能提取。
> 证书有效期从 **2020 年**起算，就是为了兼容"手机连在没外网的热点上、时间没校准"的情况。

### 4. HTTPS 诊断

https 打不开时，打开 **`http://<网关IP>/tls`**（走 HTTP，不需要 TLS 就能看），
上面会写明：

- HTTPS 服务器启动成功没有，失败时的 esp_err 错误码
- 证书和私钥能不能被 mbedTLS 解析，证书主题和有效期
- **mbedTLS 接受的是哪种长度**（含不含结尾的 NUL）
- **本机自检：127.0.0.1:443 能不能连上** —— 这一条直接回答"443 端口通不通"

串口日志里的 `[web]` 段是同样的内容。

> **一个值得记住的坑**
> mbedTLS 2.16.9 判断缓冲区是 PEM 还是 DER，用的是
> `buf[buflen - 1] == '\0'` —— **结尾的 NUL 必须算在声明的长度里**。
> 传 `strlen()` 而不是 `strlen() + 1`，mbedTLS 会把 PEM 当成 DER 去解析，
> 报 `MBEDTLS_ERR_PEM_NO_HEADER_FOOTER_PRESENT (-0x2180)`，
> 看起来像"证书坏了"，其实证书一点问题都没有。
>
> 固件的做法是**开机时自己探测**：把几种写法都试一遍，
> 用 mbedTLS 自己能解析的那一种。`tools/check_tls_cert.py`
> 在电脑上复现同一套判定，改完证书先跑它。

也可以直接用串口：

```
set wifi YourSSID YourPass
set name 家里
set host rotate.aprs2.net
set call BG5ESN-1
set path WIDE1-1
set pass 0          # 0 = 按呼号自动算，-1 = 只收不发
set lat 38.9042
set lon -121.5321
set beacon 5        # 位置信标每 5 分钟
set status 网关在线
set symbol / _
save
```

### 4. 验证

```
selftest     # 跑核心算法自检（137 项），不需要接电台
status       # 当前状态
profiles     # 已保存的配网信息
pos          # 网关定位
tx Hello     # 手动发一条消息到电台上
```

---

## 开机行为

| 情况 | 设备做什么 |
|---|---|
| 有配网信息且连上了 | 连 WiFi → **NTP 校时** → 起 mDNS → 起 HTTP/HTTPS 配网页 → 连 APRS-IS |
| 有配网信息但连不上 | 起**无密码**配网热点；**保持 10 分钟**，之后每隔一分钟重试一次已保存的 WiFi，失败则热点重新计时 |
| 完全没有配网信息 | 起**无密码**配网热点并一直保持（没别的可干），配好保存后重启生效 |
| 运行中掉线 | 自动回到配网热点 |

**校时**：ESP32 没有电池 RTC，断电后时钟停在 1970。连上网络后设备会用
NTP 校时（国内用 `ntp.aliyun.com`，东八区），最多等 15 秒；
校时结果会显示在列表页的「网关时间」里。校不上也不影响其它功能，
只是时间不准。

> **时间为什么重要**：APRS 的报文带时间戳，网关发出的每个包都有；
> 另外浏览器判断自签证书是否在有效期内用的是**手机**的时钟，
> 不是网关的时钟 —— 但手机连在网关自己的热点上时没有外网，
> 时间经常不准，所以证书的有效期从 2020 年起算。

---

## 工作原理

### AX.25 / NRZI

AX.25 用 HDLC 帧结构，**NRZI 编码：0 bit 造成音调跳变，1 bit 不跳变**。
所以数据藏在"跳变"里，而不是音调的高低——解调器只需要找到跳变的位置。

位填充（前导）保证跳变至少每 6 个符号出现一次（5 个 1 后强制插 0），
这既是帧同步需要，也让跳变间隔直接给出比特计数。

### 调制解调

发送端用相位连续的 FSK 生成 1200 Hz(mark) / 2200 Hz(space)。
连续相位是 Bell 202 的硬性要求：音调切换时相位不能跳。

接收端做两件事：

1. **相关器**：把输入分别与 1200 Hz、2200 Hz 参考做滑动相关，取两者**能量差**
   `diff = |X_mark|² − |X_space|²`。`diff` 的符号就是当前音调，过零点就是跳变时刻。
2. **跳变计数**：两次跳变之间隔了几个符号周期，就还原出中间那几个 1 bit。

用能量比而不是直接测过零间隔，是因为**对滤波、频偏、噪声都更宽容**：
电台的音频通道会做 300–3000 Hz 带通，晶振有偏差，接收端还有噪声——
这些都会改变波形的过零时刻，但几乎不改变两个音调的能量比。

窗口长度是个权衡：太短分不清 1200/2200，太长会把密集跳变抹平。
实测（`tools/model_afsk.py`）在 19.2 kHz / 32 点窗下：

- 单符号判决错误率 **0.2 %**
- 跳变定位误差 **−1.0 µs ±0.1 µs**（密集和稀疏场景一致，误差恒定、可在差分中抵消）

### APRS-IS 登录与 Passcode

登录行长这样：

```
user BG5ESN-1 pass 22446 vers ESP32-APRS-GW 1.1.0 filter r/38.90/-121.53/200
```

`pass` 的三种取值：

| 值           | 含义                                                                        |
| ------------ | --------------------------------------------------------------------------- |
| 留空 / `0` | 按呼号自动算出（去掉 SSID、转大写、两两异或、seed 0x73E2、& 0x7FFF）        |
| `-1`       | **只收不发**：连接成功但服务器标记为 unverified，发出去的数据会被丢弃 |
| 具体数字     | 你在 APRS-IS 登记的验证码                                                   |

> 只有 passcode 正确（登录状态为 verified）的客户端才能把报文送进 APRS-IS 网络。
> 网关如果只能收、不能发，填 `-1` 就够；但要当真正的 iGate，必须有正确 passcode。
> 换呼号后 passcode 也要跟着变（自动计算模式下会自动跟着变）。

### 网关门控

按 APRS-IS 的 iGate 规则实现（[IGateDetails](https://www.aprs-is.net/IGateDetails.aspx)）：

| 方向         | 处理                                                                                                                             |
| ------------ | -------------------------------------------------------------------------------------------------------------------------------- |
| 射频 → 网络 | 路径追加 `,qAR,<本网呼号>`；路径含 TCPIP/TCPXX/NOGATE/RFONLY 的丢弃；`?` 查询丢弃；三方包保留 `}` 头                       |
| 网络 → 射频 | 只转发**目的地是本网呼号**的包；去掉 APRS-IS 路径；用三方格式 `}SRC>DST,TCPIP,<GW>*:payload` 上 RF，避免被其它网关再转发 |

### 配网页面的实现

网页不是 Arduino 的 `WebServer` 画的，而是直接用 **ESP-IDF 的 http server**：

- `esp_http_server` 提供 HTTP:80（配网弹窗要用）
- `esp_https_server` 提供 HTTPS:443（定位要用）
- 两者共用同一套路由和渲染代码

好处是处理函数跑在自己的 FreeRTOS 任务里，慢页面不会卡住调制解调；
而且 ESP32 core 2.x 的 `WebServer` **没有 TLS 服务端**，只有 TLS 客户端。

**路由匹配有个坑**：ESP-IDF 默认的匹配器用 `strncmp` 比对**整条**请求 URI，
而请求 URI 里带着查询串 —— 于是 `/p?id=0` 匹配不上模板 `/p`，页面直接回
"not found"。固件自带了 `webform::uriMatch()`，只比对路径部分，
另外用 `/*` 模板（注册在最后）兜住配网弹窗的各种探测请求。

页面的 HTML、CSS、JS 全部内联，**不引用任何外部资源**——网关没有互联网。

---

## 目录结构

```
aprs-gw-esp32/
├── platformio.ini
├── include/
│   ├── config.h        引脚、采样率、服务器默认值
│   ├── ax25.h          AX.25 编解码
│   ├── afsk.h          Bell 202 调制解调
│   ├── aprs_is.h       APRS-IS 客户端 + 门控规则
│   ├── profiles.h      配网信息 + 其他设置的数据模型
│   ├── position.h      经纬度 ↔ APRS 位置报文
│   ├── webform.h       表单解析 / URL 解码 / HTML 转义 / URI 匹配
│   ├── webui.h         配网页面渲染
│   ├── webserver.h     HTTP + HTTPS 服务器
│   ├── settings.h      NVS 存储
│   ├── tls_cert.h      自签证书（生成的）
│   └── selftest.h
├── src/
│   ├── main.cpp        主循环、WiFi 配网、控制台
│   ├── ax25.cpp
│   ├── afsk.cpp
│   ├── aprs_is.cpp
│   ├── profiles.cpp
│   ├── position.cpp
│   ├── webform.cpp
│   ├── webui.cpp
│   ├── webserver.cpp
│   ├── settings.cpp
│   ├── tls_cert.cpp    由 tools/make_tls_cert.py 生成
│   └── selftest.cpp
├── tools/
│   ├── model_aprs.py      AX.25 参考模型（Python，已用官方实例校验）
│   ├── model_afsk.py      AFSK 参考模型（Python，噪声/频偏/带通全通过）
│   ├── exp_modem.py       解调策略对比实验
│   ├── make_tls_cert.py   生成 HTTPS 自签证书（PEM + DER）
│   ├── analyse_fsk.py     过零结构分析
│   ├── debug_afsk.py      比特流比对调试
│   └── host/              主机版自检（MSVC）+ 页面预览
└── docs/
    └── WIRING.md       接线与实测流程
```

---

## 已知限制

- **RX 音频必须经过 1.65V 偏置**。ESP32 ADC 不能采负电压，不做偏置会削顶。
- **ESP32 的 DAC 只有 8 位**，且没有幅度调节。发射电平必须靠外部电位器调。
- **WiFi 开启时 ADC2 不可用**，所以 RX 必须接 ADC1（GPIO32–39），本固件用 GPIO34。
- **ADC 采样率依赖 CPU**，19.2 kHz 是折中值；WiFi 流量大时可能丢样，表现为偶发 CRC 错误。
- 一次只处理一个方向的包，半双工；发射期间不接收（避免自听）。
- **HTTPS 用的是自签证书**，浏览器每次首次访问都会提示风险。证书不提供身份认证，
  私钥编在固件里是公开的——它的唯一作用是让浏览器把页面当作安全上下文。
  **iPhone 的 Safari 不允许绕过证书错误**，必须先装证书（列表页有下载链接）再信任。
- **mDNS 可能被路由器拦掉**（组播被屏蔽），`aprs-gw.local` 打不开时改用 IP 地址。
- 固件 **Flash 占用 79.5 %**（约 1.04 MB / 1.31 MB）。其中约 160 KB 是 mbedTLS 的
  RSA + X.509 代码，是 HTTPS 的代价；剩下的还有富余，但别指望再塞大功能。
- 目前**未在真实电台上联调过**。协议层已用公开实例和噪声仿真验证，但实际电台的
  MIC 输入阻抗、音量设置、静噪行为仍需现场调。
- 只支持 1200 baud AFSK（模拟 APRS）。9600 baud 不支持。
- 最多存 6 条配网信息；其他设置只有一份。

---

## 参考

- [APRS Packet Anatomy (N4LLZ)](https://n4llz.com/guides/aprs-packet-anatomy) — AX.25 帧结构与实例
- [Clarifying the Amateur Bell 202 Modem (TAPR DCC 2014)](https://files.tapr.org/meetings/DCC_2014/DCC2014-Amateur-Bell-202-Modem-W6KWF-and-Bridget-Benson.pdf) — NRZI 极性、连续相位
- [APRS-IS IGate Details](https://www.aprs-is.net/IGateDetails.aspx) — 门控规则
- [Connecting to APRS-IS](https://www.aprs-is.net/connecting.aspx) — 登录行、passcode、`-1` 只收不发
- [q Construct](https://www.aprs-is.net/q.aspx) — qAR/qAO 语义
- [Geolocation on secure contexts only](https://developer.chrome.com/blog/geolocation-on-secure-contexts-only) — 为什么定位必须 HTTPS

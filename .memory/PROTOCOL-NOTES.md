# 项目记忆：ESP32E APRS 网关（aprs-gw-esp32）

## 协议层硬结论（已逐字节验证，别再重新推导）

### AX.25 FCS
- **CRC-16/X.25**：反射多项式 0x8408（0x1021 的反射），init 0xFFFF，**末端取反 0xFFFF**，覆盖「第一个地址字节 ~ 最后一个信息字节」。
- **发送顺序：低字节先发**。
- 官方实例（来自 N4LLZ《APRS Packet Anatomy》）：
  ```
  N0CALL-9>APDW18,WIDE1-1,WIDE2-1:!3530.00N/07900.00W>088/043/A=000712Test
  dest APDW18    82 A0 88 AE 62 70 E0
  src  N0CALL-9  9C 60 86 82 98 98 72
  WIDE1-1        AE 92 88 8A 62 40 62
  WIDE2-1        AE 92 88 8A 64 40 63   ← E位=1（地址字段最后一个）
  FCS            0xFC52，空口发 "52 FC"
  ```
- Python 模型 `tools/model_aprs.py` 已用此实例校验通过。

### 地址字段（7 字节/个）
- 6 字节呼号字符**左移一位**（空格 0x20 → 0x40），第 7 字节 SSID：
  ```
  bit:  7   6   5   4   3   2   1   0
        C   R   R   S   S   S   S   E
  ```
  - bit7 = C（目的地址置 1，源地址置 0）/  digi 地址上表示 H（已被转发）
  - bit6..5 = 保留，置 1
  - bit4..1 = SSID 0..15
  - bit0 = E（地址扩展位，**整个地址字段最后一个字节才置 1**）
- 注意：**E 位只在最后一个地址上置 1**，中间的 digi 地址 E=0（易错点）。

### NRZI 极性（最容易搞反、搞反则完全不通）
- **0 bit = 音调跳变；1 bit = 不跳变**。
- 出处：TAPR DCC 2014《Clarifying the Amateur Bell 202 Modem》原文：
  > "NRZI calls for zeros in the original bit stream to be encoded as a continuous-phase frequency transition between consecutive symbols, while ones are encoded as the lack of a frequency change between two symbols"
- 字节内 **LSB 先发**。
- 位填充：连续 5 个 1 后插入 0（接收端去掉）。因此**原始流里最多 5 个连续 1**，6 个连续 1 只可能是标志 0x7E。

### 跳变间隔 → 比特
- 两次跳变间隔 g 个符号周期 ⇒ 中间是 (g−1) 个 1，然后一个 0。
- g 最大 7（g=7 是标志）。

## 调制解调：为什么用相关器（实测结论）

四种策略在相同条件下对比（`tools/exp_modem.py`）：

| 策略 | clean | 带通 | 噪声30/24/20/16dB | 频偏±60Hz |
|---|---|---|---|---|
| A 固定阈值测过零间隔 | OK | 失败 | 全失败 | 全失败 |
| B 自适应音调估计 | OK | 失败 | 全失败 | 全失败 |
| C 滑动过零率 | 失败 | 失败 | 全失败 | 全失败 |
| **D 相关器能量差** | **OK** | **OK** | **全 OK** | **全 OK** |

- **D 的做法**：对输入分别与 1200 Hz / 2200 Hz 参考做滑动相关，取 `diff = |X_mark|² − |X_space|²`；diff 符号=当前音调，过零点=跳变时刻。
- **为什么 A/B 失败**：电台音频通道有 300–3000 Hz 带通、发射机晶振有频偏、接收端有噪声——这些都改变波形的**过零时刻**，但几乎不改变两个音调的**能量比**。
- **窗口长度是矛盾**：太短分不清 1200/2200（实测 win=16 时判决错误率 1%），太长会抹平密集跳变（全 0 前导每符号都跳）。
  - 实测（19.2 kHz）：win=32 → 判决错误率 0.2%，跳变检出 63/64。
  - **跳变时刻必须取 diff 的过零点插值，不能取相关器窗口结束时刻**：窗口群延迟可达半个窗口（667 µs = 0.8 符号），会让符号计数全乱。
  - 实测过零点相对真实跳变的延迟：win=32 时 −1.0 µs ±0.1 µs，且**密集/稀疏场景一致**（恒定偏移，做差时抵消）。

## 已踩过的坑（Python 模型阶段）

1. **比较器迟滞逻辑写错**：复位后只置了一侧门限，导致**每隔一个过零点漏检**，产生 833 µs / 644 µs 这种物理上不可能的间隔。正确写法是"level 只在越过迟滞带时更新"。
2. **调制器相位公式写错**：符号内相位推进快了 1200 倍（应为 `f/fs` 每采样，不是 `f*t/sps`），且跨符号边界要连续相位（Bell 202 硬性要求）。
3. **按间隔长度分类音调是错的**：混合间隔长度 D ∈ [227.27, 416.67]，与两个纯净值**重叠**，无法区分。必须靠相邻间隔的音调比较 + 相位连续性方程定位跳变。
4. **帧同步不能只认"下一个 flag"**：前导可能是 0x00 纯零段（没有 flag 定界），必须**所有候选 flag 位置都试，用 FCS 校验筛选**。

## 主机验证方法（关键做法）

- **同一份 C++ 源码**编译成主机程序跑自检，而不是另写一份 Python 等价实现——否则两份实现会漂移。
- Arduino API 用 `tools/host/host_shim.h` 替换；MSVC 无 `strings.h`/`__attribute__`，固件代码要写成可移植的。
- 跑法：`powershell -ExecutionPolicy Bypass -File tools/host/run_selftest.ps1`（当前 35 项全通过）。

## 待办 / 未验证

- **未在真实电台上联调**。协议层已用公开实例 + 噪声/频偏/带通仿真验证，但实际电台的 MIC 输入阻抗、音量与静噪行为需现场调。
- 只支持 1200 baud AFSK；9600 baud 不支持。
- 发射电平需外部电位器调（ESP32 DAC 只有 8 位，Kenwood MIC 输入仅 5 mVrms 对应 60% 调制，直接接会严重过调制）。
- RX 音频必须分压偏置到 1.65 V 再进 ADC（ESP32 ADC 不能采负电压）。
- **WiFi 开启时 ADC2 不可用**，RX 音频必须接 ADC1（GPIO32–39）；本项目用 GPIO34。

## APRS-IS 登录与 Passcode（查证自官方文档，别再猜）

官方 `https://www.aprs-is.net/connecting.aspx`：

- 登录行格式：`user <呼号[-SSID]> pass <passcode> [vers <软件名> <版本>] [服务器命令]`
- **只有 verified（passcode 正确）的客户端才能把数据送进 APRS-IS**：
  > "All 'packets' sent to APRS-IS must be in the TNC2 format ... **Only verified (valid passcode) clients may send data to APRS-IS.**"
- **`pass -1` = 只收不发**。连接照样成功，但服务器回 `#logresp <呼号> unverified`，
  之后该客户端发出的包**不会被分发**（aprs.world 原文："a wrong one still connects, but the
  server marks the login unverified and drops what you sends"）。
- passcode 按呼号**去掉 SSID、转大写**后计算（seed 0x73E2，两两异或，& 0x7FFF）。
  所以 `BG5ESN-1` 和 `BG5ESN-9` 的 passcode 相同。
- **通行写法是正数**：`user N0CALL-10 pass 12345 vers MyApp 1.0`。
  aprs.world / APRSdroid / Direwolf 的界面里都是填正数。
- 已登记（verified）的呼号可以由 APRS-IS 管理员分配一个与计算值不同的 passcode，
  这就是固件里为什么允许手动指定而不只自动计算。

本固件的三种取值：`PROFILE_PASSCODE_AUTO(0)` 自动算 / `PROFILE_PASSCODE_RXONLY(-1)` 只收 /
其它正整数原样使用。

## 配网页面为什么必须 HTTPS

- **Chrome/Safari 的 Geolocation API 只在安全上下文（HTTPS 或 localhost）开放**。
  明文 HTTP 页面调 `navigator.geolocation` 会被直接拒绝，连权限弹窗都不出，
  表现为"点了按钮没反应"。
  出处：<https://developer.chrome.com/blog/geolocation-on-secure-contexts-only>
- 自签证书 + 用户手动点过"继续访问"后，浏览器就把该源当作安全上下文，定位可用。
- ESP32 Arduino core **2.0.17 的 `WebServer` 没有 TLS 服务端**（只有 TLS 客户端
  `WiFiClientSecure`），但框架**自带完整的 ESP-IDF `esp_https_server` 组件**
  （`tools/sdk/esp32/include/esp_https_server/`，预编译库 `libesp_https_server.a`），
  可以直接链接使用 → 用 `esp_http_server` 同时开 :80 和 :443。
- 代价：mbedTLS 的 RSA + X.509 代码约 **160 KB Flash**（固件从 65.9% 涨到 78.1%）。

### ESP-IDF 4.4 的 API 差异（和 5.x 不一样，容易踩）
| 事项 | 4.4 实际写法 |
|---|---|
| 服务器证书 | `ssl.cacert_pem` / `cacert_len`（**没有** servercert/serverkey） |
| 私钥 | `ssl.prvtkey_pem` / `prvtkey_len` |
| 传输模式枚举 | `HTTPD_SSL_TRANSPORT_SECURE`（**不是** `HTTP_SSL_...`） |
| 处理器函数指针 | 无 `httpd_uri_handler_t`，自己写 typedef |
| 取查询串 | `httpd_req_get_url_query_str()`（**没有** `req->query`，那是 5.x） |
| 端口 | `port_secure` 与 `httpd.server_port` 都显式设，避免实现差异 |

### 网页端两个致命坑（静态看代码看不出来，必须在浏览器里点）
1. **表单字段必须有 `id`**：`textField()` 生成 `<input name=...>` 但没生成 `id=...`，
   JS 里 `getElementById('lat')` 直接是 null → 手机上点定位**静默失败**。
2. **绑定事件的脚本必须排在定义函数之后**：把 `<script>...onclick=fillPasscode</script>`
   放在主脚本前面会抛 `ReferenceError: fillPasscode is not defined`，
   结果定位和自动算 passcode **两个按钮全是死的**，而且页面看起来完全正常。
   → `foot(extraScript)` 保证额外脚本在 kScript 之后。两条都已加进 selftest 回归项。

### MSVC 编译中文源码
- 必须加 `/utf-8`。否则 MSVC 按系统 ANSI 代码页（中文系统 = GBK）读 UTF-8 文件，
  中文字符串被打乱，报一堆"字符串字面量中的换行符"。

### HTTPS 在 ESP32 上的三个坑（都踩过，代价很大）

**1. 传给 mbedTLS 的 PEM 长度必须包含结尾的 NUL。**

mbedTLS 2.16.9 的 `mbedtls_x509_crt_parse()` 判断缓冲区是 PEM 还是 DER：
```c
if( buflen != 0 && buf[buflen - 1] == '\0' &&
    strstr( (const char *) buf, "-----BEGIN CERTIFICATE-----" ) != NULL )
    buf_format = MBEDTLS_X509_FORMAT_PEM;
```
**结尾的 NUL 必须算在声明的长度里**。传 `strlen()` 而不是 `strlen() + 1`，
mbedTLS 会把 PEM 当 DER 解析，直接报
`MBEDTLS_ERR_PEM_NO_HEADER_FOOTER_PRESENT (-0x2180)`。
**这个错误码看起来像"证书坏了"，其实证书完全正确** —— 用 openssl 验是好的。
排查这个问题花了两轮烧录。

**2. `httpd_ssl_config_t` 有两个端口字段，`httpd.server_port` 默认是 0。**

`HTTPD_SSL_CONFIG_DEFAULT()` 里 `.httpd.server_port = 0`、`.port_secure = 443`。
只设 `port_secure` 而 IDF 用的是 `httpd.server_port` 的话，
服务器会绑到随机端口，443 上什么都没有。
**两个都显式设成 443**，并且启动后自连 127.0.0.1:443 验证。

**3. 证书有效期要往前挪。**

手机连在网关自己的热点上时没有外网，时间经常不准，
浏览器会因为"证书尚未生效"拒绝。证书用
`openssl req -x509 -not_before 20200101000000Z -not_after 20360101000000Z` 生成
（OpenSSL 3.5 支持 `-not_before`）。

**固件的做法**：开机时用 mbedTLS 自己探测能解析的长度（试三种写法），
并把结果打印在串口和 `/tls` 诊断页上。
`tools/check_tls_cert.py` 在电脑上复现同一套判定，改完证书先跑它。

### mbedTLS 的所有权陷阱（这个坑让设备陷入重启循环）

**`mbedtls_x509_crt_parse()` 在解析失败时会释放 chain head 本身。**

`mbedtls_x509_crt_parse_der()`：
```c
if( ( ret = x509_crt_parse_der_core( crt, buf, buflen ) ) != 0 )
{
    if( prev ) prev->next = NULL;
    if( crt != chain ) mbedtls_free( crt );
    return( ret );
}
```
而 `x509_crt_parse_der_core()` 的每个错误出口里**已经**有
`mbedtls_x509_crt_free( crt );` —— 而 `mbedtls_x509_crt_free()` 连结构体本身一起释放。

**后果**：如果 chain head 是**栈变量**，mbedTLS 就对一个栈地址调用了 `free()`
→ 堆损坏。而堆损坏不会当场报错，表现为**别处莫名其妙地崩**：
本例中是 ADC1 驱动惰性创建互斥量时 `xSemaphoreCreateMutex()` 失败 →
`xSemaphoreTake(NULL)` 断言 → panic → 重启 → 再来一遍 → **无限重启循环**。

**正确写法**：
```cpp
mbedtls_x509_crt *cert = (mbedtls_x509_crt *)calloc(1, sizeof(mbedtls_x509_crt));
mbedtls_x509_crt_init(cert);
int ret = mbedtls_x509_crt_parse(cert, pem, len);
if (ret == 0) {
    mbedtls_x509_crt_free(cert);   /* 成功：释放链和 head，head 也一起没了 */
}
/* 失败：mbedTLS 已经释放了 head，绝对不要再碰它 */
```
**私钥不一样**：`mbedtls_pk_parse_key()` 失败时是
`mbedtls_pk_free(pk); mbedtls_pk_init(pk);` —— 上下文仍然有效，
所以失败后照样可以 `mbedtls_pk_free()`；而且 `mbedtls_pk_free()`
**不释放结构体本身**（只清空内容），所以自己 `calloc` 的还得自己 `free()`。

### ADC1 的互斥量是惰性创建的

Arduino core 的 `__analogReadRaw()` **直接调 `adc1_get_raw()`，从不调 `adc1_init()`**。
IDF 4.4 的 `adc1_rtc_mode_acquire()` → `SARADC1_ACQUIRE()` → `_lock_acquire(&adc1_dma_lock)`
→ 互斥量在**第一次读的时候**才创建（`xQueueCreateMutex`）。

**所以第一次 `analogRead()` 必须发生在堆还健康的时候**，
否则它会在某个不相干的地方炸掉。固件在 `setup()` 里先读一次并打印，
把问题挡在启动阶段。

### NTP 校时

ESP32 没有电池 RTC，断电后是 1970。`configTime(8*3600, 0, "ntp.aliyun.com", ...)`
+ 等 `getLocalTime()` 成功。国内用 aliyun 的 NTP 最快。

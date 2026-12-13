/*
 * config.h - compile-time configuration for the ESP32 APRS gateway.
 *
 * Everything that a user is likely to change lives here.  Runtime settings
 * (Wi-Fi credentials, call sign, server) are stored in NVS and can be
 * changed over the serial console or the captive portal.
 *
 * Hardware
 * --------
 *  ESP32-WROOM-32E ("ESP32E") + a K-head hand-mic connected radio
 *  (Quansheng UV-K5 / SenHaiX 8600 or any Kenwood-compatible K-head).
 *
 *  Signal path
 *    RX  radio SPK/audio out -> coupling + divider -> GPIO34 (ADC1_CH6)
 *    TX  GPIO25 (DAC1) -> coupling + attenuator -> radio MIC input
 *    PTT GPIO26 -> transistor -> radio PTT (active low, pulled to GND)
 *
 *  Note on ADC2: on the ESP32, Wi-Fi uses ADC2, so ADC2 CANNOT be used
 *  while Wi-Fi is running.  The RX pin must therefore be on ADC1
 *  (GPIO32..GPIO39).  GPIO34 is ADC1_CHANNEL_6.
 */
#pragma once

#include <stdint.h>

// ---------------------------------------------------------------- identity

#define APP_NAME     "ESP32-APRS-GW"
#define APP_VERSION  "1.1.0"

/* Default gateway identity.  A gateway needs its OWN call sign: the
 * APRS-IS server identifies the login, and the qAR construct names the
 * gateway that relayed the packet. */
#define DEFAULT_CALLSIGN   "N0CALL"
#define DEFAULT_SSID       0

/* APRS-IS server.  aprs2.net is the round-robin pool of the aprs2.net
 * network; rotate.aprs2.net picks one server at random, which is kinder
 * to the network than always hitting the same machine. */
#define DEFAULT_APRSIS_HOST "rotate.aprs2.net"
#define DEFAULT_APRSIS_PORT 14580

/* Maximum radius in km of packets this gateway is willing to relay from
 * APRS-IS to the radio.  0 disables the radius filter. */
#define DEFAULT_RX_RADIUS_KM 200

/* APRS 消息设置 (defaults)
 *
 * beacon_interval_min  how often the position beacon goes out, in minutes.
 *                       0 switches the beacon off.
 * status_interval_min  how often the fixed status message goes out.
 * status_message       the fixed status text; empty means "do not send". */
#define DEFAULT_BEACON_INTERVAL_MIN  5
#define DEFAULT_STATUS_INTERVAL_MIN  30

/* 图标设置 (defaults)
 *
 * An APRS position report carries a symbol table ('/' primary, '\'
 * alternate) and a symbol code.  "_" is the house, "-" the car, ">" a
 * bicycle. */
#define DEFAULT_SYMBOL_TABLE '/'
#define DEFAULT_SYMBOL_CODE  '_'

/* -------------------------------------------------------------------------
 * Pins
 * ---------------------------------------------------------------------- */

/* Radio audio OUT (what we hear) -> ESP32 ADC.
 * GPIO34 is ADC1_CHANNEL_6 and is input-only, which is what we want. */
#define PIN_RX_AUDIO   34

/* ESP32 DAC1 -> radio audio IN (what we transmit).
 * The DAC is 8 bit and unipolar, so it needs an AC coupling capacitor and
 * an attenuator; see docs/WIRING.md. */
#define PIN_TX_AUDIO   25

/* Radio PTT: drives the transistor that pulls the radio's PTT line to
 * ground.  Active high. */
#define PIN_PTT        26

/* Status LED (on most ESP32 boards the blue LED is GPIO2). */
#define PIN_LED        2

/* ---------------------------------------------------------------------- */

/* Sample rate and correlator length for the AFSK demodulator.
 *
 * 19.2 kHz gives exactly 16 samples per symbol (1200 baud).  A 32-sample
 * correlator window measured 0.2 % per-symbol decision error and located
 * tone transitions to within 1 us; see tools/model_afsk.py. */
#define AFSK_SAMPLE_RATE   19200
#define AFSK_CORR_WINDOW   32

/* Full-scale amplitude of the transmitted tone, 0..32767. */
#define AFSK_TX_AMPLITUDE  9000

/* Preamble and trailing flags, in octets. */
#define AFSK_PREAMBLE_ZEROS  4      /* 0x00 octets: every symbol flips tone */
#define AFSK_PREAMBLE_FLAGS  12     /* 0x7E flags: frame delimiters        */
#define AFSK_TRAILING_FLAGS  6

/* Maximum AX.25 frame size we handle. */
#define AFSK_MAX_FRAME      512

/* ---------------------------------------------------------------------- */

/* Wi-Fi captive portal: the AP is brought up when no credentials are
 * stored or the stored ones fail to associate.
 *
 * The network is left open on purpose: the user has to be able to reach
 * the configuration page without knowing a password, and the page is
 * protected by nothing anyway.  The AP is only up for a limited time. */
#define AP_SSID_PREFIX  "APRS-GW-"

/* How long the configuration AP stays up after the gateway failed to
 * associate, in seconds.  After that the gateway tries the stored network
 * again; if there is none it keeps the AP up, because it has nothing else
 * to do. */
#define AP_HOLD_SECONDS 600

/* How long one stored network gets to associate before the next one is
 * tried, in milliseconds.
 *
 * The active "配网信息" is tried first and gets the long timeout, because
 * that is the network the gateway is expected to be on.  The remaining
 * ones are a fallback and get a shorter one, so that a full list of six
 * networks does not stretch the start-up by two minutes. */
#define WIFI_JOIN_TIMEOUT_MS      20000
#define WIFI_FALLBACK_TIMEOUT_MS  12000

/* How long the gateway waits before trying the stored networks again after
 * it lost its association while running, in seconds.  The configuration AP
 * is NOT opened in that case: it only comes up at start-up, when none of
 * the stored networks could be joined. */
#define WIFI_RETRY_SECONDS 60

/* The configuration web server.
 *
 *   80   plain HTTP.  Used by the captive portal of the configuration AP
 *        and handy when the browser refuses the self-signed certificate.
 *   443  HTTPS with the self-signed certificate from src/tls_cert.cpp.
 *        Browsers only hand out the phone's location on a secure context,
 *        so this is the port that makes the location button work.
 *
 * The certificate is generated by tools/make_tls_cert.py. */
#define WEB_HTTP_PORT   80
#define WEB_HTTPS_PORT  443

/* The name of the gateway.  It is also the common name of the certificate
 * and the mDNS name, so the page can be reached at https://aprs-gw.local/ */
#define WEB_HOSTNAME    "aprs-gw"

/* Serial console baud rate. */
#define CONSOLE_BAUD     115200

/* ---------------------------------------------------------------------- */
/* APRS-IS session behaviour                                               */

/* How often to send a keepalive comment to APRS-IS, in seconds. */
#define APRSIS_KEEPALIVE_SEC   30

/* Reconnect delay after the TCP link drops, in seconds. */
#define APRSIS_RECONNECT_SEC   10

/* Seconds of silence before we consider the link dead. */
#define APRSIS_TIMEOUT_SEC     120

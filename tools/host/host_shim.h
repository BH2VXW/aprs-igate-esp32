/*
 * host_shim.h - minimal Arduino shim so the codec sources can be compiled
 * and run on a PC.
 *
 * This lets the EXACT same ax25.cpp / afsk.cpp / aprs_is.cpp that go into
 * the firmware be verified on the host, which is much stronger than
 * "it compiled".
 *
 * Build (from the project root):
 *   cl /nologo /EHsc /std:c++17 /O2 /Iinclude /Itools/host \
 *      tools/host/host_main.cpp src/ax25.cpp src/afsk.cpp src/aprs_is.cpp \
 *      /Fe:tools/host/host_selftest.exe
 */
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

// ---- Arduino shims --------------------------------------------------------

class FakeSerial {
public:
    void begin(int) {}
    void print(const char *s) { std::fputs(s, stdout); }
    void print(const std::string &s) { std::fputs(s.c_str(), stdout); }
    void print(char c) { std::fputc(c, stdout); }
    void print(int v) { std::printf("%d", v); }
    void print(unsigned v) { std::printf("%u", v); }
    void println() { std::fputc('\n', stdout); }
    void println(const char *s) { std::printf("%s\n", s); }
    void println(const std::string &s) { std::printf("%s\n", s.c_str()); }
    void println(int v) { std::printf("%d\n", v); }
    // Arduino's Serial.printf.  MSVC would otherwise bind this to the C
    // library's printf-like builtin, so the call is routed through a
    // differently named helper.
    void printf(const char *fmt, ...);
    int available() { return 0; }
    int read() { return -1; }
};

extern FakeSerial Serial;

inline void delay(unsigned long) {}
inline void pinMode(int, int) {}
inline void digitalWrite(int, int) {}
inline void dacWrite(int, int) {}
inline int analogRead(int) { return 512; }
inline void analogSetPinAttenuation(int, int) {}
inline unsigned long micros() { return 0; }
inline unsigned long millis() { return 0; }

// config.h refers to these; the host build does not use the radio.
#define ADC_11db 3

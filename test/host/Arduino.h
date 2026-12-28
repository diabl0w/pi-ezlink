// Just enough Arduino for the Bluetooth and USB code to run on a PC.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <string>
using std::min;
using std::max;
struct String : std::string { using std::string::string; using std::string::operator=; };
extern uint32_t g_ms;
inline uint32_t millis() { return g_ms; }
struct SerialStub {
  int calls = 0;                      // from USB, for the log's port
  template <typename... A> void printf(const char *, A...) {}
  void tud_cdc_line_state_cb(uint8_t, bool, bool) { calls++; }
  void tud_cdc_line_coding_cb(uint8_t, const void *) { calls++; }
};
inline SerialStub Serial;
struct Rp2040Stub { int getFreeHeap() { return 0; } void reboot() {} };
static Rp2040Stub rp2040;
inline void __dmb() {}
inline size_t host_strlcpy(char *d, const char *s, size_t n) { snprintf(d, n, "%s", s); return strlen(s); }
#define strlcpy host_strlcpy

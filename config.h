#pragma once
#include <Arduino.h>

#define DEVICE_NAME        "pi-ezlink"

/* ---- target wiring ---------------------------------------------------------
 * GPIO numbers. A board can override them in the Makefile. RX and TX must be pins
 * that UART1 can use. */
#ifndef PIN_TARGET_TX
#define PIN_TARGET_TX      4     // UART1 TX -> target RX
#endif
#ifndef PIN_TARGET_RX
#define PIN_TARGET_RX      5     // UART1 RX <- target TX
#endif
#ifndef PIN_DTR_MIRROR
#define PIN_DTR_MIRROR     6     // DTR mirror -> optional 0.1uF -> target /RESET
#endif
#ifndef PIN_RTS_MIRROR
#define PIN_RTS_MIRROR     7     // RTS mirror -> boot-strap / 2nd control line
#endif
#define TargetSerial       Serial2
#define PUMP_CHUNK         1024
inline uint32_t sysFreeHeap() { return rp2040.getFreeHeap(); }
inline void     sysRestart()  { rp2040.reboot(); }

/* 1 = faithful active-low mirror; set 0 only for a target wired the other way. */
#define DTR_ACTIVE_LOW     1
#define RTS_ACTIVE_LOW     1

#define AP_FALLBACK_SSID   DEVICE_NAME "-Setup"
#define AP_FALLBACK_PASS   "ezlink1234"

#define LOGT(tag, fmt, ...) \
  Serial.printf("[%9.3f] %-5s " fmt "\r\n", millis() / 1000.0, tag, ##__VA_ARGS__)
#define LOG_ROW(label) "\r\n    " label "  "      // in fmt: a value on its own line; pad labels to 6

/* ---- persisted settings (flash) ------------------------------------------- */
struct Config {
  String   ssid;                    
  String   pass;
  String   btName  = DEVICE_NAME;
  uint16_t tcpPort = 2217;
  uint32_t defBaud = 115200;        
};
extern Config cfg;

void configLoad();  
void configSave();   

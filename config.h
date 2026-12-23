#pragma once
#include <Arduino.h>

/* ---- board wiring (Waveshare RP2350B-Plus-W) ------------------------------
 * Header pins 6-10, with GND in the middle on pin 8. The radio owns GPIO36-39. */
#define DEVICE_NAME        "pi-ezlink"
#define PIN_TARGET_TX      4     // pin 6:  UART1 TX -> target RX
#define PIN_TARGET_RX      5     // pin 7:  UART1 RX <- target TX
#define PIN_DTR_MIRROR     6     // pin 9:  DTR mirror -> optional 0.1uF -> target /RESET
#define PIN_RTS_MIRROR     7     // pin 10: RTS mirror -> boot-strap / 2nd control line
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
  Serial.printf("[%9.3f %-4s] " fmt "\r\n", millis() / 1000.0, tag, ##__VA_ARGS__)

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

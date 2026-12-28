#include <Arduino.h>
#include "config.h"
#include "target.h"
#include "session.h"
#include "spp.h"
#include "rfc2217.h"
#include "web.h"
#include "usb_serial.h"

void setup() {
  Serial.begin(115200);
  delay(150);
  Serial.println();
  LOGT("sys", "---- " DEVICE_NAME " starting ----");
  configLoad();
  targetInit();
  sppBegin();    // BT first: its controller needs one large contiguous heap block,
  webBegin();   // and WiFi-first can fragment the heap enough to fail BT init
  rfcBegin();
  LOGT("sys", "ready: USB, Bluetooth and WiFi");
}

/* The full status when someone opens the log and once a minute, and the byte counts
 * while they change. Whatever changes the rest of it logs that itself. */
static void heartbeat() {
  static uint32_t lastFull = 0, lastCount = 0, lastSum = 0;
  static bool     wasOpen = false;
  const uint32_t ms = millis(), out = sessionBytesToTarget(), in = sessionBytesToClient();
  const bool open = (bool)Serial, opened = open && !wasOpen;
  wasOpen = open;
  if (opened || ms - lastFull >= 60000) {
    Serial.print("\r\n");
    LOGT("sys", "status" LOG_ROW("owner ") "%s" LOG_ROW("serial") "%u %s"
         LOG_ROW("lines ") "DTR %s, RTS %s" LOG_ROW("bytes ") "%u to target, %u back"
         LOG_ROW("heap  ") "%u free" LOG_ROW("web   ") "%s\r\n",
         sessionOwnerName(), targetBaud(), targetFramingStr(),
         targetLine(Line::DTR) ? "on" : "off", targetLine(Line::RTS) ? "on" : "off",
         out, in, (unsigned)sysFreeHeap(), webAddress().c_str());
    lastFull = ms;
  } else if (out + in == lastSum || ms - lastCount < 1000) {
    return;
  } else if (out + in) {                          // 0: a new session
    LOGT("sys", "bytes: %u to target, %u back", out, in);
  }
  lastSum = out + in;
  lastCount = ms;
}

void loop() {
  webLoop();
  usbLoop();
  sppLoop();
  rfcLoop();
  targetLoop();
  sessionPump();
  heartbeat();
}

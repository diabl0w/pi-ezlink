#include "config.h"
#include <EEPROM.h>

Config cfg;

static void configSanitize() {
  if (cfg.tcpPort == 0) cfg.tcpPort = 2217;       // sanitize; 0 would bind nothing
  if (cfg.defBaud == 0) cfg.defBaud = 115200;
  if (cfg.btName.length() == 0) cfg.btName = DEVICE_NAME;
}

/* One flash sector, separate from the one that holds the Bluetooth link keys. */
struct Stored {
  uint32_t magic;
  uint32_t defBaud;
  uint16_t tcpPort;
  char     ssid[33];
  char     pass[65];
  char     btName[65];
};
#define STORED_MAGIC 0x315A4C45   // "ELZ1"

static void configRead() {
  Stored s;
  EEPROM.begin(sizeof s);
  EEPROM.get(0, s);
  if (s.magic != STORED_MAGIC) return;            // blank flash: keep the defaults
  s.ssid[sizeof s.ssid - 1] = s.pass[sizeof s.pass - 1] = s.btName[sizeof s.btName - 1] = 0;
  cfg.ssid    = s.ssid;
  cfg.pass    = s.pass;
  cfg.btName  = s.btName;
  cfg.tcpPort = s.tcpPort;
  cfg.defBaud = s.defBaud;
}

void configSave() {
  Stored s = {};
  s.magic   = STORED_MAGIC;
  s.defBaud = cfg.defBaud;
  s.tcpPort = cfg.tcpPort;
  strlcpy(s.ssid,   cfg.ssid.c_str(),   sizeof s.ssid);
  strlcpy(s.pass,   cfg.pass.c_str(),   sizeof s.pass);
  strlcpy(s.btName, cfg.btName.c_str(), sizeof s.btName);
  EEPROM.put(0, s);
  const bool ok = EEPROM.commit();
  LOGT("cfg", "%s", ok ? "saved" : "SAVE FAILED");
}

void configLoad() {
  configRead();
  configSanitize();
  LOGT("cfg", "settings" LOG_ROW("wifi  ") "'%s', password %s" LOG_ROW("bt    ") "'%s'"
       LOG_ROW("tcp   ") "port %u" LOG_ROW("baud  ") "%u",
       cfg.ssid.c_str(), cfg.pass.length() ? "set" : "empty",
       cfg.btName.c_str(), cfg.tcpPort, cfg.defBaud);
}

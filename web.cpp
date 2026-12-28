/* WiFi bring-up + the config/status web server. Always on.
 *   GET  /        status + settings form
 *   POST /save    persist settings to flash, reboot
 *   GET  /status  machine-readable state (JSON) for scripts/monitoring
 */
#include "web.h"
#include "config.h"
#include "target.h"
#include "session.h"
#include "spp.h"
#include "usb_serial.h"
#include <WiFi.h>
#include <WebServer.h>
#include <SimpleMDNS.h>

static WebServer server(80);
static bool      s_apMode = false;
static IPAddress s_ip;

static void startWiFi() {
  WiFi.setHostname(DEVICE_NAME);       // the name that routers list
  if (cfg.ssid.length() > 0) {
    WiFi.mode(WIFI_STA);
    WiFi.begin(cfg.ssid.c_str(), cfg.pass.length() ? cfg.pass.c_str() : nullptr);
    for (int i = 0; i < 40 && WiFi.status() != WL_CONNECTED; i++) delay(250);
    if (WiFi.status() == WL_CONNECTED) {
      s_apMode = false;
      s_ip = WiFi.localIP();
      LOGT("wifi", "joined '%s'" LOG_ROW("ip    ") "%s" LOG_ROW("signal") "%d dBm", cfg.ssid.c_str(),
           s_ip.toString().c_str(), WiFi.RSSI());
      return;
    }
    LOGT("wifi", "can't join '%s', starting the setup network", cfg.ssid.c_str());
  }
  WiFi.mode(WIFI_AP);
  WiFi.softAPConfig(IPAddress(192, 168, 4, 1), IPAddress(192, 168, 4, 1),
                    IPAddress(255, 255, 255, 0));
  WiFi.softAP(AP_FALLBACK_SSID, AP_FALLBACK_PASS);
  s_apMode = true;
  s_ip = WiFi.softAPIP();
  LOGT("wifi", "setup network '%s'" LOG_ROW("ip    ") "%s", AP_FALLBACK_SSID, s_ip.toString().c_str());
}

String webAddress() {
  if (s_apMode) return "http://" + s_ip.toString() + LOG_ROW("      ") "on WiFi '" AP_FALLBACK_SSID "'";
  if (WiFi.status() != WL_CONNECTED) return "none, WiFi is down";
  return "http://" + WiFi.localIP().toString() + LOG_ROW("      ") "http://" DEVICE_NAME ".local";
}

static String esc(const String &v) {
  String o;
  o.reserve(v.length());
  for (size_t i = 0; i < v.length(); i++) {
    const char c = v[i];
    if      (c == '&')  o += "&amp;";
    else if (c == '<')  o += "&lt;";
    else if (c == '>')  o += "&gt;";
    else if (c == '"')  o += "&quot;";
    else if (c == '\'') o += "&#39;";
    else o += c;
  }
  return o;
}

static void handleRoot() {
  String s;
  s.reserve(2600);
  s += "<!doctype html><html><head><meta name=viewport content='width=device-width,initial-scale=1'>"
       "<title>" DEVICE_NAME "</title><style>body{font-family:sans-serif;max-width:32em;margin:2em auto;padding:0 1em}"
       "label{display:block;margin:.6em 0 .2em}input{width:100%;padding:.4em;box-sizing:border-box}"
       ".s{background:#f4f4f4;padding:.8em;border-radius:6px;margin-bottom:1em;font-size:.9em}"
       ".m{font-size:.8em;color:#666}button{margin-top:1em;padding:.6em 1em}</style></head>"
       "<body><h2>" DEVICE_NAME " bridge</h2><div class=s><b>Status</b><br>Owner: ";
  s += sessionOwnerName();
  s += "<br>WiFi: "; s += s_apMode ? "AP " : "STA "; s += s_ip.toString();
  s += "<br>RFC2217 port: "; s += String(cfg.tcpPort);
  s += "<br>BT name: "; s += esc(cfg.btName);
  s += "<br>Target: "; s += String(targetBaud()); s += " "; s += targetFramingStr();
  s += "<br>DTR: "; s += targetLine(Line::DTR) ? "asserted" : "clear";
  s += " / RTS: ";  s += targetLine(Line::RTS) ? "asserted" : "clear";
  s += "<br>Traffic: "; s += String(sessionBytesToTarget()); s += " B &rarr; target, ";
  s += String(sessionBytesToClient()); s += " B &rarr; client";
  s += "<br>Uptime: "; s += String(millis() / 60000); s += " min, heap ";
  s += String(sysFreeHeap());
  s += "</div><form method=POST action=/save>"
       "<p class=m>Baud + framing follow the USB port's settings, RPN (BT) or the COM-port options (RFC2217); "
       "BT clients without RPN can send <code>AT+UART=&lt;baud&gt;,&lt;stop&gt;,&lt;parity&gt;</code>. "
       "Reset follows DTR; BT clients that can't signal it can send "
       "<code>AT+DTR=&lt;dtr&gt;,&lt;rts&gt;</code>.</p>"
       "<label>WiFi SSID (blank = setup AP)</label><input name=ssid value='";
  s += esc(cfg.ssid);
  s += "'><label>WiFi password</label><input name=pass type=password value='";
  s += esc(cfg.pass);
  s += "'><label>Bluetooth device name</label><input name=btname value='";
  s += esc(cfg.btName);
  s += "'><label>RFC2217 TCP port</label><input name=tcpport value='";
  s += String(cfg.tcpPort);
  s += "'><label>Default baud (until the host sets one)</label><input name=baud value='";
  s += String(cfg.defBaud);
  s += "'><button type=submit>Save &amp; reboot</button></form>"
       "<p class=m>Saving reboots the bridge to apply settings cleanly.</p></body></html>";
  server.send(200, "text/html", s);
}

static void handleStatus() {
  char j[320];
  snprintf(j, sizeof j,
           "{\"owner\":\"%s\",\"baud\":%u,\"framing\":\"%s\","
           "\"dtr\":%s,\"rts\":%s,\"toTarget\":%u,\"toClient\":%u,"
           "\"wifi\":\"%s\",\"ip\":\"%s\",\"rssi\":%d,"
           "\"heap\":%u,\"uptimeMs\":%u}",
           sessionOwnerName(), targetBaud(), targetFramingStr(),
           targetLine(Line::DTR) ? "true" : "false",
           targetLine(Line::RTS) ? "true" : "false",
           sessionBytesToTarget(), sessionBytesToClient(),
           s_apMode ? "ap" : "sta", s_ip.toString().c_str(),
           s_apMode ? 0 : WiFi.RSSI(),
           (unsigned)sysFreeHeap(), (unsigned)millis());
  server.send(200, "application/json", j);
}

static void handleSave() {
  if (server.hasArg("ssid"))    cfg.ssid    = server.arg("ssid");
  if (server.hasArg("pass"))    cfg.pass    = server.arg("pass");
  if (server.hasArg("btname"))  cfg.btName  = server.arg("btname");
  if (server.hasArg("tcpport")) {
    long p = server.arg("tcpport").toInt();
    if (p > 0 && p <= 65535 && p != 80) cfg.tcpPort = (uint16_t)p;
    else LOGT("web", "rejected tcp port %ld (must be 1-65535, not 80)", p);
  }
  if (server.hasArg("baud")) {
    long b = server.arg("baud").toInt();
    if (b > 0) cfg.defBaud = (uint32_t)b;
  }
  configSave();
  server.send(200, "text/html",
              "<html><body>Saved. Rebooting..."
              "<script>setTimeout(()=>location='/',4000)</script></body></html>");
  delay(400);                    // let the response flush before the restart
  sysRestart();
}

void webBegin() {
  startWiFi();
  server.on("/", handleRoot);
  server.on("/status", handleStatus);
  server.on("/save", HTTP_POST, handleSave);
  server.begin();
  MDNS.begin(DEVICE_NAME);             // http://pi-ezlink.local
  MDNS.addService("http", "tcp", 80);
  LOGT("web", "page at http://%s/ (JSON: /status)", s_ip.toString().c_str());
}

/* The CYW43 driver doesn't rejoin a lost network by itself. Joining blocks the
 * loop for seconds, so it never interrupts a Bluetooth or USB session. */
static void wifiKeepAlive() {
  static uint32_t lostAt = 0;
  if (s_apMode || WiFi.status() == WL_CONNECTED) { lostAt = 0; return; }
  if (lostAt == 0) { lostAt = millis() | 1; return; }
  if (millis() - lostAt < 10000 || sppActive() || usbActive()) return;
  LOGT("wifi", "connection lost, rejoining '%s'", cfg.ssid.c_str());
  WiFi.begin(cfg.ssid.c_str(), cfg.pass.length() ? cfg.pass.c_str() : nullptr);
  if (WiFi.status() == WL_CONNECTED) {
    s_ip = WiFi.localIP();
    LOGT("wifi", "connected again, ip %s", s_ip.toString().c_str());
  }
  lostAt = 0;
}

void webLoop() {
  wifiKeepAlive();
  server.handleClient();
}

#ifndef ARDUINO                      // the firmware build may pick up this directory
/* Runs usb_target.cpp + session.cpp on TinyUSB's real serial driver, built for two
 * ports, on a PC. This file plays the USB controller and the host.
 * Run with: make test */
#include "../config.h"
#include "../session.h"
#include "../target.h"
#include "../usb_serial.h"
#include <tusb.h>
#include <device/usbd_pvt.h>
#include <vector>

uint32_t g_ms = 100000;
Config   cfg;
typedef std::vector<uint8_t> Bytes;

/* ---- the target: everything done to it, in order ------------------------- */
static std::string g_log;
static bool g_dtr, g_rts, g_break, g_quiet;
static size_t g_toTarget;
static Bytes g_fromTarget;
static void note(const std::string &s) { g_log += s + " "; }
void targetSetLines(bool d, bool r) {
  if (d == g_dtr && r == g_rts) return;
  g_dtr = d; g_rts = r;
  note(std::string("lines=") + (d ? "1" : "0") + (r ? "1" : "0"));
}
void targetSessionDefaults() { note("defaults"); g_dtr = g_rts = false; }
void targetSetBaud(uint32_t b) { note("baud=" + std::to_string(b)); }
void targetSetFraming(uint8_t d, Parity p, Stop s) {
  note(std::to_string(d) + "?NOEMS"[(int)p] + (s == Stop::One ? "1" : s == Stop::Two ? "2" : "1.5"));
}
void targetBreak(uint32_t ms) {
  if (ms || g_break) note("break=" + (ms == BREAK_HOLD ? std::string("on") : std::to_string(ms)));
  g_break = ms;
}
void targetDrain() {}
size_t targetRead(uint8_t *b, size_t n) {
  n = min(n, g_fromTarget.size());
  std::copy_n(g_fromTarget.begin(), n, b);
  g_fromTarget.erase(g_fromTarget.begin(), g_fromTarget.begin() + n);
  return n;
}
void targetWrite(const uint8_t *b, size_t n) {
  g_toTarget += n;
  if (!g_quiet) note("[" + std::string((const char *)b, n) + "]");
}

/* ---- the USB controller ---------------------------------------------------- */
static bool g_mounted = true, g_suspended = false, g_reading = true;
static struct { uint8_t *buf; uint16_t len; bool claimed, armed; } g_ep[2][16];    // [in][number]
static Bytes g_got[2];               // what the host read, per port
static auto &ep(uint8_t a) { return g_ep[a >> 7][a & 15]; }
extern "C" {
bool tud_mounted(void) { return g_mounted; }
bool tud_suspended(void) { return g_suspended; }
void tud_task_ext(uint32_t, bool) {}
bool usbd_edpt_open(uint8_t, tusb_desc_endpoint_t const *) { return true; }
bool usbd_open_edpt_pair(uint8_t, uint8_t const *d, uint8_t, uint8_t, uint8_t *out, uint8_t *in) {
  *out = d[2]; *in = d[9];
  return true;
}
bool usbd_edpt_claim(uint8_t, uint8_t a) { if (ep(a).claimed) return false; return ep(a).claimed = true; }
bool usbd_edpt_release(uint8_t, uint8_t a) { ep(a).claimed = false; return true; }
bool usbd_edpt_xfer(uint8_t, uint8_t a, uint8_t *b, uint16_t n) { ep(a).buf = b; ep(a).len = n; return ep(a).armed = true; }
static const void *g_data;           // of the control request that is running
bool tud_control_xfer(uint8_t, tusb_control_request_t const *, void *b, uint16_t n) { memcpy(b, g_data, n); return true; }
bool tud_control_status(uint8_t, tusb_control_request_t const *) { return true; }
}
static bool done(uint8_t a, uint32_t n) {
  ep(a).armed = ep(a).claimed = false;
  return cdcd_xfer_cb(0, a, XFER_RESULT_SUCCESS, n);
}
static void hostReads() {
  for (int port = 0; port < 2; port++) {
    const uint8_t a = 0x82 + port * 2;
    while (g_reading && ep(a).armed) {
      g_got[port].insert(g_got[port].end(), ep(a).buf, ep(a).buf + ep(a).len);
      done(a, ep(a).len);
    }
  }
}

/* ---- the host ---------------------------------------------------------------- */
static void loops(int n = 20) { while (n--) { hostReads(); usbLoop(); sessionPump(); } hostReads(); }
static bool send(const std::string &s, int port = USB_TARGET) {
  if (!ep(1 + port).armed) return false;
  memcpy(ep(1 + port).buf, s.data(), s.size());
  done(1 + port, s.size());
  return true;
}
static void control(uint8_t request, uint16_t value, int port, const void *data = nullptr) {
  tusb_control_request_t r = {};
  r.bmRequestType = 0x21; r.bRequest = request; r.wValue = value; r.wIndex = port * 2;
  g_data = data;
  cdcd_control_xfer_cb(0, CONTROL_STAGE_SETUP, &r);
  cdcd_control_xfer_cb(0, CONTROL_STAGE_ACK, &r);
}
static void lines(bool dtr, bool rts, int port = USB_TARGET) { control(0x22, dtr | rts << 1, port); }
static void coding(uint32_t baud, uint8_t stop, uint8_t parity, uint8_t bits, int port = USB_TARGET) {
  const cdc_line_coding_t c = { baud, stop, parity, bits };
  control(0x20, 0, port, &c);
}
static void brk(uint16_t ms) { control(0x23, ms, USB_TARGET); }

static int bad = 0, n = 0;
static void expect(const char *what, const std::string &want) {
  std::string got = g_log;
  if (!got.empty()) got.pop_back();
  n++;
  const bool ok = got == want;
  bad += !ok;
  printf("%s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) printf("     got  %s\n     want %s\n", got.c_str(), want.c_str());
  g_log.clear();
}
static void expectThat(const char *what, bool ok) { n++; bad += !ok; printf("%s %s\n", ok ? "ok  " : "FAIL", what); }
static std::string owner() { return sessionOwnerName(); }

int main() {
  cdcd_init();
  for (int port = 0; port < 2; port++) {
    const uint8_t d[] = { TUD_CDC_DESCRIPTOR((uint8_t)(port * 2), 0, (uint8_t)(0x85 + port), 8,
                                             (uint8_t)(1 + port), (uint8_t)(0x82 + port * 2), 64) };
    cdcd_open(0, (const tusb_desc_interface_t *)(d + 8), sizeof d - 8);
  }
  tud_mount_cb();
  loops();
  g_log.clear();

  coding(115200, 0, 0, 8); lines(true, true); loops();
  expect("open: 115200 8N1, both lines on", "baud=115200 8N1 lines=11");
  coding(1200, 2, 2, 7); lines(false, true); loops();
  expect("1200 baud is just a speed", "baud=1200 7E2 lines=01");
  lines(true, false); lines(false, false); loops();
  expect("reset sequence", "lines=10 lines=00");
  send("one"); lines(true, true); send("two"); coding(921600, 0, 0, 8); send("three"); brk(0xFFFF); brk(0); send("four"); loops();
  expect("bytes, lines, speed and break stay in order",
         "[one] lines=11 [two] baud=921600 8N1 [three] break=on break=0 [four]");
  brk(250); loops();
  expect("a timed break", "break=250");
  g_break = false;

  const int calls = Serial.calls;
  coding(9600, 0, 0, 8, USB_LOG); lines(true, true, USB_LOG); send("typed into the log", USB_LOG); loops();
  expect("the log's port doesn't touch the target", "");
  expectThat("and its settings go to the log", Serial.calls == calls + 2);

  g_quiet = true; g_toTarget = 0;
  size_t sent = 0; int held = 0;
  while (sent < 640000) { if (send(std::string(64, 'x'))) sent += 64; else { held++; loops(1); } }
  loops();
  expectThat("640 kB from the host: nothing lost, and it was held back", g_toTarget == sent && held > 50);
  g_quiet = false;
  g_got[USB_TARGET].clear();
  for (int i = 0; i < 100000; i++) g_fromTarget.push_back((uint8_t)(i * 7));
  const Bytes want = g_fromTarget;
  loops(2000);
  expectThat("100 kB from the target arrive intact, on the right port", g_got[USB_TARGET] == want && g_got[USB_LOG].empty());

  static const Transport BT = { "bt", nullptr, nullptr, nullptr };
  send("x"); loops();
  expectThat("USB has the target", owner() == "usb" && usbActive());
  g_ms += 700;
  expectThat("Bluetooth can't take it while the host sends", !sessionClaim(&BT) && owner() == "usb");
  send("x"); loops(); g_ms += 700;
  expectThat("each byte extends that", !sessionFreeFor(&BT));
  g_ms += 51;
  expectThat("after 750 ms of silence it can", sessionClaim(&BT) && owner() == "bt" && !usbActive());
  g_log.clear();
  coding(57600, 0, 0, 8); lines(true, true); send("lost"); loops();
  expect("USB can't disturb a Bluetooth session", "");
  sessionRelease(&BT); g_log.clear(); loops();
  expect("and takes over when that ends", "defaults baud=57600 8N1 lines=11");

  lines(false, false); loops(); sessionClaim(&BT); sessionRelease(&BT); g_log.clear(); loops();
  expect("also when its port is closed", "defaults baud=57600 8N1");
  lines(true, false); lines(false, false); send("flash"); loops(); g_log.clear();
  expectThat("both lines off, but sending (esptool): in use", usbActive());
  g_ms += 11000;
  expectThat("and then not", !usbActive());

  g_got[USB_TARGET].clear(); g_reading = false;
  for (int k = 0; k < 10; k++) { g_fromTarget.assign(1000, 'o'); loops(); g_ms += 500; }
  expectThat("nobody reads: the target's output is dropped", g_fromTarget.empty());
  lines(true, true); loops(); g_reading = true; loops();
  g_fromTarget = { 'n', 'e', 'w' }; loops();
  expectThat("the next reader gets at most one old packet", g_got[USB_TARGET].size() <= 67 && g_got[USB_TARGET].back() == 'w');

  g_suspended = true; sessionClaim(&BT); sessionRelease(&BT); loops();
  expectThat("host asleep or unplugged: USB doesn't take it", owner() == "-");
  g_suspended = false; loops();
  expectThat("until it's back", owner() == "usb");
  g_log.clear();
  tud_mount_cb(); loops();
  expect("plugged in again: nothing is open", "lines=00");
  printf("%d checks, %d failed\n", n, bad);
  return bad != 0;
}
#endif

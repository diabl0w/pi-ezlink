#ifndef ARDUINO                      // the firmware build may pick up this directory
/* Runs spp.cpp + session.cpp + atcmd.cpp against BTstack's real rfcomm.c on
 * a PC. This file plays the radio (L2CAP) and the peer, sending raw RFCOMM frames.
 * Run with: make test */
#include "../config.h"
#include "../session.h"
#include "../spp.h"
#include "../target.h"
#include <btstack.h>
#include <deque>
#include <vector>

uint32_t g_ms = 0;
Config   cfg;
typedef std::vector<uint8_t> Bytes;

/* ---- the target: everything done to it, in order ------------------------- */
static std::string g_log;
static bool g_dtr, g_rts, g_break;
static Bytes g_fromTarget;
static void note(const std::string &s) { g_log += s + " "; }
void targetSessionDefaults() { note("defaults"); g_dtr = g_rts = false; }
void targetSetBaud(uint32_t b) { note("baud=" + std::to_string(b)); }
void targetSetFraming(uint8_t d, Parity p, Stop s) {
  note("fmt=" + std::to_string(d) + "?NOEMS"[(int)p] + (s == Stop::One ? "1" : "2"));
}
void targetSetLines(bool d, bool r) {
  if (d == g_dtr && r == g_rts) return;
  g_dtr = d; g_rts = r;
  note(std::string("lines=") + (d ? "1" : "0") + (r ? "1" : "0"));
}
void targetBreak(uint32_t ms) {
  if (ms || g_break) note("break=" + std::to_string(ms));
  g_break = ms;
}
void targetDrain() {}
size_t targetRead(uint8_t *b, size_t n) {
  n = min(n, g_fromTarget.size());
  std::copy_n(g_fromTarget.begin(), n, b);
  g_fromTarget.erase(g_fromTarget.begin(), g_fromTarget.begin() + n);
  return n;
}
static size_t g_toTarget = 0;
static bool   g_quiet = false;
void targetWrite(const uint8_t *b, size_t n) {
  g_toTarget += n;
  if (!g_quiet) note("[" + std::string((const char *)b, n) + "]");
}

/* ---- the radio: a fake L2CAP under the real rfcomm.c ---------------------- */
static btstack_packet_handler_t g_l2cap;
static uint8_t g_out[2048];
static bool    g_wantSend = false;
static std::deque<Bytes> g_sent;
#define CID 0x41
static int g_peerCredits = 0, g_creditsGranted = 0;
static Bytes g_toPeer;
static bool g_dm = false, g_disc = false;  // BTstack refused, or closed the channel
extern "C" {
uint8_t  l2cap_register_service(btstack_packet_handler_t h, uint16_t, uint16_t, gap_security_level_t) { g_l2cap = h; return 0; }
uint8_t  l2cap_unregister_service(uint16_t) { return 0; }
void     l2cap_accept_connection(uint16_t) {}
void     l2cap_decline_connection(uint16_t) {}
uint8_t  l2cap_create_channel(btstack_packet_handler_t, bd_addr_t, uint16_t, uint16_t, uint16_t *) { return 1; }
uint8_t  l2cap_disconnect(uint16_t) { return 0; }
bool     l2cap_can_send_packet_now(uint16_t) { return true; }
bool     l2cap_can_send_prepared_packet_now(uint16_t) { return true; }
uint8_t  l2cap_request_can_send_now_event(uint16_t) { g_wantSend = true; return 0; }
void     l2cap_reserve_packet_buffer(void) {}
void     l2cap_release_packet_buffer(void) {}
uint8_t *l2cap_get_outgoing_buffer(void) { return g_out; }
uint16_t l2cap_max_mtu(void) { return 1691; }
uint8_t  l2cap_send_prepared(uint16_t, uint16_t n) { g_sent.push_back(Bytes(g_out, g_out + n)); return 0; }
uint8_t  l2cap_send(uint16_t, const uint8_t *d, uint16_t n) { g_sent.push_back(Bytes(d, d + n)); return 0; }
void     l2cap_init(void) {}
void     sm_init(void) {}
void     sdp_init(void) {}
uint8_t  sdp_register_service(const uint8_t *) { return 0; }
uint32_t sdp_create_service_record_handle(void) { return 0x10001; }
void     spp_create_sdp_record(uint8_t *, uint32_t, int, const char *) {}
void     hci_add_event_handler(btstack_packet_callback_registration_t *) {}
int      hci_power_control(HCI_POWER_MODE) { return 0; }
void     hci_dump_btstack_event(const uint8_t *, uint16_t) {}
void     hci_dump_log(int, const char *, ...) {}
gap_security_level_t gap_get_security_level(void) { return LEVEL_2; }
void     gap_local_bd_addr(bd_addr_t) {}
void     gap_set_local_name(const char *) {}
void     gap_ssp_set_io_capability(int) {}
void     gap_ssp_set_auto_accept(int) {}
void     gap_discoverable_control(uint8_t) {}
}

/* ---- the peer ------------------------------------------------------------- */
#define DLCI 2                       // server channel 1
static void pump() {                 // let BTstack send, and read what it sent
  for (int i = 0; i < 200 && (g_wantSend || !g_sent.empty()); i++) {
    if (g_wantSend) {
      g_wantSend = false;
      uint8_t e[4] = { L2CAP_EVENT_CAN_SEND_NOW, 2, CID, 0 };
      g_l2cap(HCI_EVENT_PACKET, CID, e, sizeof e);
    }
    while (!g_sent.empty()) {
      const Bytes f = g_sent.front(); g_sent.pop_front();
      const uint8_t dlci = f[0] >> 2;
      size_t at = f[2] & 1 ? 3 : 4;
      if (f[1] == 0x1F || f[1] == 0x0F) g_dm = true;
      if (dlci != DLCI) continue;
      if (f[1] == 0x53) g_disc = true;
      if (f[1] == 0xFF) { g_peerCredits += f[at]; g_creditsGranted += f[at]; at++; }
      if (f[1] == 0xFF || f[1] == 0xEF) g_toPeer.insert(g_toPeer.end(), f.begin() + at, f.end() - 1);
    }
  }
}
static void frame(uint8_t dlci, uint8_t control, const Bytes &data) {
  Bytes f = { (uint8_t)(dlci << 2 | 3), control };
  if (data.size() < 128) f.push_back(data.size() << 1 | 1);
  else { f.push_back((data.size() & 0x7F) << 1); f.push_back(data.size() >> 7); }
  f.insert(f.end(), data.begin(), data.end());
  f.push_back(btstack_crc8_calc(f.data(), 3));
  g_l2cap(L2CAP_DATA_PACKET, CID, f.data(), f.size());
  pump();
}
static void mux(uint8_t type, Bytes d) {
  d.insert(d.begin(), { type, (uint8_t)(d.size() << 1 | 1) });
  frame(0, 0xEF, d);
}
static void msc(bool dtr, bool rts) {    // DV on, as Linux and Android send it
  mux(0xE3, { DLCI << 2 | 3, (uint8_t)(0x81 | (dtr ? 4 : 0) | (rts ? 8 : 0)) });
}
static void mscBreak(bool dtr, bool rts, uint8_t n) {
  mux(0xE3, { DLCI << 2 | 3, (uint8_t)(0x81 | (dtr ? 4 : 0) | (rts ? 8 : 0)), (uint8_t)(n << 4 | 3) });
}
static void rpn(uint8_t baud, uint8_t flags, uint8_t mask) {
  mux(0x93, { DLCI << 2 | 3, baud, flags, 0, 0x11, 0x13, mask, 0 });
}
static void loops(int n = 40) { while (n--) { sppLoop(); sessionPump(); pump(); } }
static void send(const std::string &s) { g_peerCredits--; frame(DLCI, 0xEF, Bytes(s.begin(), s.end())); }
static void l2capUp() {
  uint8_t in[14] = { L2CAP_EVENT_INCOMING_CONNECTION, 12, 1, 2, 3, 4, 5, 6, 0x0B, 0, 3, 0, CID, 0 };
  g_l2cap(HCI_EVENT_PACKET, CID, in, sizeof in);
  uint8_t op[] = { L2CAP_EVENT_CHANNEL_OPENED, 22, 0, 1, 2, 3, 4, 5, 6, 0x0B, 0, 3, 0, CID, 0, 0x50, 0,
                   0x9B, 0x06, 0x9B, 0x06, 0xFF, 0xFF, 1, 0, 0 };
  g_l2cap(HCI_EVENT_PACKET, CID, op, sizeof op);
  frame(0, 0x3F, {});                                      // SABM on the control channel
  mux(0x83, { DLCI, 0xF0, 0, 0, 0x90, 0x06, 0, 7 });       // PN: frame 1680, 7 credits
}
static void connect(bool dtr, bool rts) {
  g_log.clear(); g_toPeer.clear(); g_peerCredits = g_creditsGranted = 0; g_dm = g_disc = false;
  l2capUp();
  frame(DLCI, 0x3F, {});
  msc(dtr, rts);
  mux(0xE1, { DLCI << 2 | 3, 0x8D });                      // our MSC, acknowledged
  loops();
}
static void disconnect() {
  frame(DLCI, 0x53, {});
  uint8_t e[4] = { L2CAP_EVENT_CHANNEL_CLOSED, 2, CID, 0 };
  g_l2cap(HCI_EVENT_PACKET, CID, e, sizeof e);
}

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

int main() {
  btstack_memory_init();
  sppBegin();

  connect(true, true);
  expect("connect with both lines on", "defaults lines=11");
  msc(true, true); loops();
  expect("a repeated MSC changes nothing", "");
  send("AT+DTR=0,1\n"); send("AT+DTR=1,0\nAT+D"); send("TR=0,0\nsync"); loops();
  expect("AT+DTR reset sequence, split across packets", "lines=01 lines=10 lines=00 [sync]");
  msc(true, true); loops();
  expect("a resent MSC doesn't undo AT+DTR", "");
  msc(false, true); msc(true, false); msc(false, false); loops();
  expect("native reset sequence", "lines=01 lines=10 lines=00");

  rpn(0x07, 0x03, 0x01); loops();
  expect("RPN baud only", "baud=115200");
  rpn(0x07, 0x1B, 0x08); loops();
  expect("Linux none->even (parity bit only)", "fmt=8E1");
  rpn(0x07, 0x0B, 0x08); loops();
  expect("Linux even->odd (parity bit only)", "fmt=8O1");
  rpn(0x07, 0x07, 0x0C); loops();
  expect("two stop bits, no parity", "fmt=8N2");

  send("one"); msc(true, true); send("two"); rpn(0x08, 0x03, 0x01); send("three"); loops();
  expect("data, lines and baud stay in order", "[one] lines=11 [two] baud=230400 [three]");
  send("a"); mscBreak(true, true, 15); msc(true, true); send("b"); loops();
  expect("break on and off, between the bytes around it", "[a] break=3000 break=0 [b]");
  mscBreak(true, false, 1); mscBreak(true, false, 15); msc(true, true); loops();
  expect("break along with line changes", "lines=10 break=200 break=3000 lines=11 break=0");
  mscBreak(true, true, 2); loops(); g_log.clear();
  send("ends in A"); loops();
  expect("a trailing A is held", "[ends in ]");
  g_ms += 600; loops();
  expect("and released after 500 ms", "[A]");

  g_quiet = true; g_toTarget = 0;
  size_t sent = 0; int stalls = 0;
  while (sent < 400 * 1600) {
    if (g_peerCredits > 0) { send(std::string(1600, 'x')); sent += 1600; }
    else { stalls++; loops(1); }                           // host faster than the target
  }
  loops();
  expectThat("640 kB from a fast host: nothing lost", g_toTarget == sent);
  expectThat("flow control held the host back", stalls > 50 && g_peerCredits <= 8);
  g_quiet = false;

  for (int i = 0; i < 20000; i++) g_fromTarget.push_back((uint8_t)(i * 7));
  const Bytes want = g_fromTarget;
  loops();
  expectThat("target output waits for the peer's credits", !g_fromTarget.empty() && !g_toPeer.empty());
  frame(DLCI, 0xFF, { 100 });                              // control byte 0xFF: the data is 100 new credits
  loops();
  expectThat("20000 bytes from the target arrive intact", g_toPeer == want);

  send("tail"); disconnect(); loops();
  expect("last bytes are sent before the session closes", "[tail] break=0 lines=00");
  expectThat("session released", !strcmp(sessionOwnerName(), "-"));

  connect(false, false);
  expect("reconnect with both lines off", "defaults");
  send("AT+UART=921600,0,2\nx"); loops();
  expect("AT+UART", "baud=921600 fmt=8E1 [x]");
  disconnect(); loops(); g_log.clear();

  static const Transport TCP = { "tcp", nullptr, nullptr, nullptr };
  sessionClaim(&TCP); g_log.clear();
  connect(true, true);
  expectThat("a client that connects takes the target from WiFi", !g_dm && !strcmp(sessionOwnerName(), "bt"));
  g_log.clear();
  send("lost"); sessionClaim(&TCP); g_log.clear(); loops();
  expect("WiFi takes it back: Bluetooth's bytes don't reach the target", "");
  expectThat("and its client is disconnected", g_disc);
  frame(DLCI, 0x73, {}); loops(); g_log.clear();   // the peer confirms
  expectThat("which leaves WiFi's session alone", sessionOwnedBy(&TCP));
  connect(false, false);
  expectThat("and it can connect again", !strcmp(sessionOwnerName(), "bt"));
  disconnect(); loops();

  static bool busy = true;
  static const Transport USB = { "usb", nullptr, nullptr, []() { return busy; } };
  sessionClaim(&USB);
  connect(true, true);
  expectThat("refused while USB is sending", g_dm && sessionOwnedBy(&USB));
  expect("and the target isn't touched", "");
  busy = false; connect(true, true);
  expectThat("accepted when it's done", !g_dm && !strcmp(sessionOwnerName(), "bt"));
  printf("%d checks, %d failed\n", n, bad);
  return bad != 0;
}
#endif

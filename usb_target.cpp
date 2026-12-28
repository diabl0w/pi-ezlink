/* USB transport: the board as an ordinary USB serial adapter for the target.
 *
 * TinyUSB calls the callbacks below while it holds USB.mutex, often from an interrupt.
 * They only queue what changed, with its place between the received bytes, and
 * usbLoop() acts on it in that order.
 *
 * A host doesn't say that it opens or closes the port. So USB takes the target when
 * the host does anything, and keeps it while DTR or RTS is on or bytes arrive. After
 * that it's idle: it still gets the target's output, but Bluetooth and WiFi clients
 * may take the target from it. */
#include "usb_serial.h"
#include "config.h"
#include "target.h"
#include "session.h"
#include <CoreMutex.h>
#include <USB.h>
#include <tusb.h>

#define IDLE_MS   60000               // esptool works with both lines off, and can be
                                      // silent for long while it erases the flash
#define STALL_MS  1000                // a host that hasn't read for this long isn't there

static size_t usbRoom();
static void   usbSend(const uint8_t *data, size_t len);
static bool   usbIdle();
static const Transport UsbHost = { "usb", usbSend, usbRoom, usbIdle };

/* ---- queue: TinyUSB -> main loop ------------------------------------------ */
enum Kind : uint8_t { U_LINES, U_CODING, U_BREAK };
struct Event {
  uint32_t at;                        // bytes received before it
  Kind     kind;
  bool     dtr, rts;                  // U_LINES
  uint16_t ms;                        // U_BREAK: 0 = end it, 0xFFFF = until ended
  cdc_line_coding_t coding;           // U_CODING
};
static Event             s_q[32];     // a power of two
static volatile uint32_t s_qHead = 0, s_qTail = 0;     // free-running
static uint32_t          s_read = 0;  // bytes taken from TinyUSB; guarded by USB.mutex
static volatile uint32_t s_sentAt = 0;                 // when the host last took data

static void push(Event e) {
  if (s_qHead - s_qTail >= sizeof s_q / sizeof s_q[0]) return;
  e.at = s_read + tud_cdc_n_available(USB_TARGET);
  s_q[s_qHead % (sizeof s_q / sizeof s_q[0])] = e;
  __dmb();
  s_qHead = s_qHead + 1;
}

void tud_cdc_line_state_cb(uint8_t port, bool dtr, bool rts) {
  if (port != USB_TARGET) { Serial.tud_cdc_line_state_cb(port, dtr, rts); return; }
  Event e = {};
  e.kind = U_LINES; e.dtr = dtr; e.rts = rts;
  push(e);
}
void tud_cdc_line_coding_cb(uint8_t port, cdc_line_coding_t const *coding) {
  if (port != USB_TARGET) { Serial.tud_cdc_line_coding_cb(port, coding); return; }
  Event e = {};
  e.kind = U_CODING; e.coding = *coding;
  push(e);
}
void tud_cdc_send_break_cb(uint8_t port, uint16_t ms) {
  if (port != USB_TARGET) return;
  Event e = {};
  e.kind = U_BREAK; e.ms = ms;
  push(e);
}
void tud_mount_cb() {                 // a new host, or the same one again: nothing is open
  Event e = {};
  e.kind = U_LINES;
  push(e);
}
void tud_cdc_tx_complete_cb(uint8_t port) { if (port == USB_TARGET) s_sentAt = millis(); }

/* ---- target -> host ------------------------------------------------------- */
static bool stalled() {               // under USB.mutex
  return tud_cdc_n_write_available(USB_TARGET) < CFG_TUD_CDC_TX_BUFSIZE &&
         millis() - s_sentAt > STALL_MS;
}

static size_t usbRoom() {
  CoreMutex m(&USB.mutex, false);
  /* Nobody reads: take the output and lose it, or the next one gets it late */
  return stalled() ? CFG_TUD_CDC_TX_BUFSIZE : tud_cdc_n_write_available(USB_TARGET);
}

static void usbSend(const uint8_t *data, size_t len) {
  CoreMutex m(&USB.mutex, false);
  const uint32_t room = tud_cdc_n_write_available(USB_TARGET);
  if (room == CFG_TUD_CDC_TX_BUFSIZE) s_sentAt = millis();    // was empty: starts now
  tud_cdc_n_write(USB_TARGET, data, min((uint32_t)len, room));
  tud_cdc_n_write_flush(USB_TARGET);
}

/* ---- host -> target ------------------------------------------------------- */
static volatile bool     s_dtr = false, s_rts = false;
static volatile bool     s_recent = false;             // bytes arrived lately, at s_rxAt
static volatile uint32_t s_rxAt = 0;
static bool              s_codingSeen = false;
static cdc_line_coding_t s_coding;

static volatile bool     s_asleep = true;              // the host sleeps or is unplugged

static bool usbIdle() {
  return s_asleep || (!s_dtr && !s_rts && !(s_recent && millis() - s_rxAt < IDLE_MS));
}
bool usbActive() { return sessionOwnedBy(&UsbHost) && !usbIdle(); }

static void codingApply() {
  if (!s_codingSeen) return;
  targetSetBaud(s_coding.bit_rate);
  if (s_coding.parity > 4) return;
  targetSetFraming(s_coding.data_bits, (Parity)(s_coding.parity + 1),     // 0-4: N O E M S
                   s_coding.stop_bits == 2 ? Stop::Two :
                   s_coding.stop_bits == 1 ? Stop::OneP5 : Stop::One);
}

static void handle(const Event &e, bool ours) {
  switch (e.kind) {
    case U_LINES: {
      const bool closed = s_dtr && s_rts && !e.dtr && !e.rts;    // how hosts close a port
      if (!s_dtr && !s_rts && (e.dtr || e.rts)) {
        CoreMutex m(&USB.mutex, false);
        if (stalled()) tud_cdc_n_write_clear(USB_TARGET);        // output from before
      }
      s_dtr = e.dtr;
      s_rts = e.rts;
      if (closed) s_recent = false;
      if (!ours) break;
      targetDrain();                             // earlier bytes leave with the old lines
      if (closed) targetBreak(0);
      targetSetLines(e.dtr, e.rts);
      break;
    }
    case U_CODING:
      s_coding = e.coding;
      s_codingSeen = true;
      if (ours) codingApply();
      break;
    case U_BREAK:
      if (ours) targetBreak(e.ms == 0xFFFF ? BREAK_HOLD : e.ms);
      break;
  }
}

void usbLoop() {
  uint8_t  buf[256];
  uint32_t n = 0, waiting;
  bool     event;
  {
    CoreMutex m(&USB.mutex, false);
    tud_task();
    s_asleep = !tud_ready();
    waiting  = tud_cdc_n_available(USB_TARGET);
    event    = s_qTail != s_qHead;
  }
  if (!waiting && !event && (s_asleep || (!s_dtr && !s_rts))) return;

  bool ours = sessionOwnedBy(&UsbHost);
  if (!ours && sessionClaim(&UsbHost)) {
    ours = true;
    codingApply();
    targetSetLines(s_dtr, s_rts);
  }

  const Event e = s_q[s_qTail % (sizeof s_q / sizeof s_q[0])];
  {
    CoreMutex m(&USB.mutex, false);
    uint32_t want = sizeof buf;
    if (event) want = min(want, (uint32_t)max((int32_t)(e.at - s_read), (int32_t)0));
    if (want) n = tud_cdc_n_read(USB_TARGET, buf, want);
    s_read += n;
  }
  if (n && ours) {                               // someone else's session: lost
    s_rxAt = millis();
    s_recent = true;
    targetWrite(buf, n);
    sessionCountToTarget(n);
  }
  /* n == 0: nothing left to read, so the count is off (a reset cleared the bytes) */
  if (event && ((int32_t)(e.at - s_read) <= 0 || n == 0)) {
    s_qTail = s_qTail + 1;
    handle(e, ours);
  }
}

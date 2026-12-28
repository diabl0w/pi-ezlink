/* The target UART and control lines (hardware UART1). */
#include "target.h"
#include "config.h"
#include <hardware/gpio.h>
#include <hardware/uart.h>

#define TARGET_UART    uart1          // what Serial2 drives
#define RX_BUFFER      16384          // ~175 ms at 921600: rides out radio stalls

static uint32_t s_baud   = 0;
static uint8_t  s_bits   = 8;
static Parity   s_parity = Parity::None;
static Stop     s_stop   = Stop::One;
static bool     s_line[2] = { false, false };   // semantic asserted-state [DTR, RTS]

static_assert(PIN_DTR_MIRROR < 32 && PIN_RTS_MIRROR < 32, "driveLines() uses the low GPIO bank");

/* The single place a control line touches a pin. One register write moves both,
 * so an ESP target's reset circuit never sees a state between the old and new. */
static void driveLines() {
  const uint32_t dtr = 1u << PIN_DTR_MIRROR, rts = 1u << PIN_RTS_MIRROR;
  gpio_put_masked(dtr | rts, (s_line[0] != (bool)DTR_ACTIVE_LOW ? dtr : 0) |
                             (s_line[1] != (bool)RTS_ACTIVE_LOW ? rts : 0));
}

void targetInit() {
  gpio_init(PIN_DTR_MIRROR);
  gpio_init(PIN_RTS_MIRROR);
  driveLines();                  // park deasserted before the pins become outputs:
  gpio_set_dir(PIN_DTR_MIRROR, GPIO_OUT);   // the reset cap must see no edge at boot
  gpio_set_dir(PIN_RTS_MIRROR, GPIO_OUT);
  TargetSerial.setTX(PIN_TARGET_TX);
  TargetSerial.setRX(PIN_TARGET_RX);
  TargetSerial.setFIFOSize(RX_BUFFER);      // must precede begin()
  TargetSerial.begin(cfg.defBaud, SERIAL_8N1);
  gpio_pull_up(PIN_TARGET_RX);   // idle high with no target attached, not noise
  s_baud = cfg.defBaud;
  LOGT("uart", "target port" LOG_ROW("serial") "%u 8N1" LOG_ROW("pins  ") "RX %d, TX %d, DTR %d, RTS %d"
       LOG_ROW("lines ") "%s",
       s_baud, PIN_TARGET_RX, PIN_TARGET_TX, PIN_DTR_MIRROR, PIN_RTS_MIRROR,
       (DTR_ACTIVE_LOW && RTS_ACTIVE_LOW) ? "active low, like a USB adapter"
                                          : "custom polarity");
}

void targetSessionDefaults() {
  targetBreak(0);
  targetSetBaud(cfg.defBaud);
  targetSetFraming(8, Parity::None, Stop::One);
  targetSetLines(false, false);
  targetPurge(true, false);      // a new client never sees the target's stale chatter
}

void targetSetBaud(uint32_t baud) {
  if (baud == 0 || baud == s_baud) return;
  targetDrain();
  const uint32_t actual = uart_set_baudrate(TARGET_UART, baud);
  s_baud = baud;
  LOGT("uart", "baud %u (actual %u)", baud, actual);
}

void targetSetFraming(uint8_t dataBits, Parity p, Stop s) {
  if (dataBits < 5 || dataBits > 8) return;
  if (p == Parity::Mark || p == Parity::Space) {
    LOGT("uart", "mark/space parity unsupported, keeping %s", targetFramingStr());
    return;
  }
  if (s == Stop::OneP5) s = Stop::Two;   // no 1.5 here; 2 is always acceptable to a receiver
  if (dataBits == s_bits && p == s_parity && s == s_stop) return;
  targetDrain();
  uart_set_format(TARGET_UART, dataBits, s == Stop::Two ? 2 : 1,
                  p == Parity::Odd  ? UART_PARITY_ODD :
                  p == Parity::Even ? UART_PARITY_EVEN : UART_PARITY_NONE);
  s_bits = dataBits; s_parity = p; s_stop = s;
  LOGT("uart", "framing %s", targetFramingStr());
}

static void logLine(Line l) {
  const bool asserted = s_line[(uint8_t)l];
  const bool activeLow = (l == Line::DTR) ? DTR_ACTIVE_LOW : RTS_ACTIVE_LOW;
  LOGT("uart", "%s %s (pin %s)", l == Line::DTR ? "DTR" : "RTS",
       asserted ? "on" : "off", (asserted != activeLow) ? "HIGH" : "LOW");
}

void targetSetLines(bool dtr, bool rts) {
  const bool dtrEdge = s_line[0] != dtr, rtsEdge = s_line[1] != rts;
  if (!dtrEdge && !rtsEdge) return;    // real edges only: no log spam, no re-writes
  s_line[0] = dtr;
  s_line[1] = rts;
  driveLines();                        // pins first: logging can block on USB
  if (dtrEdge) logLine(Line::DTR);
  if (rtsEdge) logLine(Line::RTS);
}

void targetSetLine(Line l, bool asserted) {
  targetSetLines(l == Line::DTR ? asserted : s_line[0],
                 l == Line::RTS ? asserted : s_line[1]);
}

/* ---- break: TX held low, the UART's own settings untouched --------------- */
static bool     s_break   = false;
static uint32_t s_breakAt = 0, s_breakMs = 0;

static bool breakDue() { return s_breakMs != BREAK_HOLD && millis() - s_breakAt >= s_breakMs; }

static void breakEnd() {
  /* On and off can arrive back to back after a radio stall. Under two characters
   * the target might not see a break at all. */
  while (millis() - s_breakAt < 24000 / s_baud + 2) delay(1);
  gpio_set_outover(PIN_TARGET_TX, GPIO_OVERRIDE_NORMAL);
  s_break = false;
  delayMicroseconds(2000000 / s_baud + 1);   // idle before the next start bit
  LOGT("uart", "break off after %lu ms", (unsigned long)(millis() - s_breakAt));
}

void targetBreak(uint32_t ms) {
  if (ms == 0) { if (s_break) breakEnd(); return; }
  if (!s_break) {
    targetDrain();                     // earlier bytes go out first
    gpio_set_outover(PIN_TARGET_TX, GPIO_OVERRIDE_LOW);
    s_break = true;
    LOGT("uart", "break on");
  }
  s_breakAt = millis();
  s_breakMs = ms;
}

void targetLoop() { if (s_break && breakDue()) breakEnd(); }

void targetDrain() { TargetSerial.flush(); }   // block until the TX FIFO drains

void targetPurge(bool rx, bool tx) {
  if (rx) { uint8_t sink[64]; while (targetRead(sink, sizeof sink)) {} }
  if (tx) targetDrain();
}

size_t targetRead(uint8_t *buf, size_t maxLen) {
  const int avail = TargetSerial.available();
  if (avail <= 0) return 0;
  const size_t want = min((size_t)avail, maxLen);
  for (size_t i = 0; i < want; i++) buf[i] = (uint8_t)TargetSerial.read();
  return want;
}

void targetWrite(const uint8_t *buf, size_t len) {
  if (len == 0) return;
  if (s_break) {                       // data can't pass a break: wait out a timed one
    while (s_breakMs != BREAK_HOLD && !breakDue()) delay(1);
    breakEnd();
  }
  TargetSerial.write(buf, len);
}

uint32_t targetBaud()        { return s_baud; }
bool     targetInBreak()     { return s_break; }
bool     targetLine(Line l)  { return s_line[(uint8_t)l]; }

const char *targetFramingStr() {
  static char s[8];
  const char p = s_parity == Parity::Odd ? 'O' : s_parity == Parity::Even ? 'E' : 'N';
  snprintf(s, sizeof s, "%u%c%s", s_bits, p, s_stop == Stop::Two ? "2" : "1");
  return s;
}

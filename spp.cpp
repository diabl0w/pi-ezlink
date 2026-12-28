/* Bluetooth Classic SPP transport, CYW43439 (BTstack).
 *
 * BTstack reports the peer's RPN (baud, framing) and MSC (DTR/RTS) natively.
 * rfcomm.patch adds the MSC's break length, and a fix for odd<->even parity
 * changes from Linux. Hosts that can't send those (Android) use the in-band
 * commands in atcmd.h.
 *
 * BTstack calls packetHandler() from the radio's background interrupt. It only
 * queues; sppLoop() acts on data, line changes and disconnects in the order they
 * arrived. RFCOMM credits are returned as data leaves the queue, so a fast host
 * is slowed down to the target's baud rate instead of losing bytes.
 *
 * BTstack is built for one RFCOMM channel: a second client is refused there. */
#include "spp.h"
#include "atcmd.h"
#include "config.h"
#include "target.h"
#include "session.h"
#include <BluetoothLock.h>
#include <btstack.h>
#include <string.h>

#define SPP_CHANNEL   1
#define MAX_FRAME     1690            // what fits BTstack's ACL buffer (HCI_ACL_PAYLOAD_SIZE)
#define RX_CREDITS    8               // packets the peer may have in flight
#define MSC_DTR       0x04            // RTC in TS 07.10
#define MSC_RTS       0x08            // RTR

static size_t btRoom();
static void   btSend(const uint8_t *data, size_t len);
static const Transport BT = { "bt", btSend, btRoom, nullptr };

/* ---- queue: Bluetooth interrupt -> main loop ----------------------------- */
enum Kind : uint8_t { Q_UP, Q_START, Q_REFUSED, Q_OPEN, Q_CLOSE, Q_DATA, Q_MSC, Q_RPN };
#define Q_HEADER 3                    // kind, length (16 bit)
static uint8_t           s_q[16384];  // a power of two
static volatile uint32_t s_qHead = 0, s_qTail = 0;     // free-running
static_assert(sizeof s_q > RX_CREDITS * (MAX_FRAME + Q_HEADER) + 1024, "queue too small");
static volatile uint32_t s_qLost = 0;

static void qCopyIn(uint32_t at, const uint8_t *src, size_t n) {
  at %= sizeof s_q;
  const size_t first = min(n, sizeof s_q - at);
  memcpy(s_q + at, src, first);
  memcpy(s_q, src + first, n - first);
}
static void qCopyOut(uint32_t at, uint8_t *dst, size_t n) {
  at %= sizeof s_q;
  const size_t first = min(n, sizeof s_q - at);
  memcpy(dst, s_q + at, first);
  memcpy(dst + first, s_q, n - first);
}
static void qPush(Kind kind, const uint8_t *data, uint16_t len) {
  const uint32_t head = s_qHead;
  if (sizeof s_q - (head - s_qTail) < (size_t)len + Q_HEADER) { s_qLost = s_qLost + 1; return; }
  const uint8_t h[Q_HEADER] = { kind, (uint8_t)len, (uint8_t)(len >> 8) };
  qCopyIn(head, h, sizeof h);
  if (len) qCopyIn(head + Q_HEADER, data, len);
  __dmb();
  s_qHead = head + Q_HEADER + len;
}

/* ---- BTstack side (interrupt context) ------------------------------------ */
static volatile uint16_t s_cid   = 0;     // the open RFCOMM channel, 0 = none
static volatile uint16_t s_frame = 0;     // largest packet the peer takes
static bool              s_echo  = false; // the next port event is BTstack's own

static void packetHandler(uint8_t type, uint16_t, uint8_t *p, uint16_t size) {
  if (type == RFCOMM_DATA_PACKET) { qPush(Q_DATA, p, size); return; }
  if (type != HCI_EVENT_PACKET) return;
  switch (hci_event_packet_get_type(p)) {
    case RFCOMM_EVENT_INCOMING_CONNECTION: {
      const uint16_t cid = rfcomm_event_incoming_connection_get_rfcomm_cid(p);
      bd_addr_t a;
      rfcomm_event_incoming_connection_get_bd_addr(p, a);
      if (!sessionFreeFor(&BT)) {
        qPush(Q_REFUSED, a, sizeof a);
        rfcomm_decline_connection(cid);
        break;
      }
      qPush(Q_START, a, sizeof a);
      rfcomm_accept_connection(cid);
      break;
    }
    case RFCOMM_EVENT_CHANNEL_OPENED: {
      if (rfcomm_event_channel_opened_get_status(p)) break;
      const uint16_t cid = rfcomm_event_channel_opened_get_rfcomm_cid(p);
      s_frame = rfcomm_event_channel_opened_get_max_frame_size(p);
      s_cid   = cid;
      s_echo  = true;
      qPush(Q_OPEN, (const uint8_t *)&cid, sizeof cid);
      break;
    }
    case RFCOMM_EVENT_CHANNEL_CLOSED:
      s_cid = 0;
      qPush(Q_CLOSE, nullptr, 0);
      break;
    case RFCOMM_EVENT_REMOTE_MODEM_STATUS: {
      qPush(Q_MSC, p + 4, 2);                  // lines, break length (rfcomm.patch)
      break;
    }
    case RFCOMM_EVENT_PORT_CONFIGURATION:
      /* remote=0: the settings the peer gave our port. The payload is BTstack's
       * rfcomm_rpn_data_t, with earlier settings already merged in. Right after
       * opening, BTstack also reports its default (9600), which nobody asked for. */
      if (s_echo) { s_echo = false; break; }
      if (!rfcomm_event_port_configuration_get_remote(p))
        qPush(Q_RPN, p + 5, sizeof(rfcomm_rpn_data_t));
      break;
    default:
      break;
  }
}

/* The channel of the session the main loop is in. While old queue entries are
 * worked off, s_cid may already belong to the next client; it must get neither
 * the last one's data nor its credits. */
static uint16_t s_sessionCid = 0;
static bool linked() { return s_cid && s_cid == s_sessionCid; }     // under BluetoothLock

/* ---- target -> client ---------------------------------------------------- */
static size_t btRoom() {
  BluetoothLock l;
  return linked() && rfcomm_can_send_packet_now(s_cid) ? s_frame : 0;
}

static void btSend(const uint8_t *data, size_t len) {   // len <= btRoom()
  BluetoothLock l;
  const uint8_t err = linked() ? rfcomm_send(s_cid, (uint8_t *)data, (uint16_t)len) : 0;
  if (err) LOGT("bt", "send failed: 0x%02X, %u bytes lost", err, (unsigned)len);
}

/* ---- client -> target ---------------------------------------------------- */
static bool    s_open = false;                 // this client's session is running
static uint8_t s_msc  = 0;                     // last MSC lines; only a change is acted on
static bool    s_rpnSeen = false;
static rfcomm_rpn_data_t s_rpn;

static uint32_t rpnBaud(uint8_t code) {
  static const uint32_t table[] = { 2400, 4800, 7200, 9600, 19200, 38400,
                                    57600, 115200, 230400 };
  return code < (sizeof table / sizeof table[0]) ? table[code] : 0;
}

static void rpnApply() {
  LOGT("bt", "RPN mask=0x%02X baud=0x%02X flags=0x%02X",
       s_rpn.parameter_mask_0, s_rpn.baud_rate, s_rpn.flags);
  if (s_rpn.parameter_mask_0 & 0x01) {
    const uint32_t b = rpnBaud(s_rpn.baud_rate);
    if (b) targetSetBaud(b);
    else   LOGT("bt", "RPN baud code 0x%02X not in the spec table -> ignored", s_rpn.baud_rate);
  }
  if (s_rpn.parameter_mask_0 & 0x1E) {         // data bits, stop, parity, parity type
    static const Parity parity[] = { Parity::Odd, Parity::Even, Parity::Mark, Parity::Space };
    const uint8_t f = s_rpn.flags;
    targetSetFraming(5 + (f & 3),
                     f & 0x08 ? parity[(f >> 4) & 3] : Parity::None,
                     f & 0x04 ? Stop::OneP5 : Stop::One);
  }
}

static void mscApply() { targetSetLines(s_msc & MSC_DTR, s_msc & MSC_RTS); }

static const AtSink AT = {
  [](const uint8_t *buf, size_t len) {
    targetWrite(buf, len);
    sessionCountToTarget(len);
  },
  [](uint32_t baud, uint8_t stop, uint8_t parity) {
    targetDrain();                             // earlier bytes leave at the old settings
    targetSetBaud(baud);
    targetSetFraming(8, parity == 1 ? Parity::Odd : parity == 2 ? Parity::Even : Parity::None,
                     stop ? Stop::Two : Stop::One);
    LOGT("bt", "AT+UART applied: baud=%u stop=%u parity=%u", baud, stop, parity);
  },
  [](bool dtr, bool rts) {
    targetDrain();                             // ... and with the old line states
    targetSetLines(dtr, rts);
  },
};

static void handle(Kind kind, const uint8_t *d, uint16_t len) {
  switch (kind) {
    case Q_UP:
      LOGT("bt", "SPP up as '%s' (%s)", cfg.btName.c_str(), bd_addr_to_str(d));
      break;
    case Q_START:
      LOGT("bt", "client %s connecting", bd_addr_to_str(d));
      break;
    case Q_REFUSED:
      LOGT("bt", "refused client %s: %s is sending", bd_addr_to_str(d), sessionOwnerName());
      break;
    case Q_OPEN:
      memcpy(&s_sessionCid, d, sizeof s_sessionCid);
      if (!sessionClaim(&BT)) {                // it began to send in the meantime
        LOGT("bt", "refused client: %s is sending", sessionOwnerName());
        BluetoothLock l;
        if (linked()) rfcomm_disconnect(s_cid);
        break;
      }
      s_open = true;
      atReset();
      LOGT("bt", "client connected (frame=%u)", s_frame);
      if (s_rpnSeen) rpnApply();
      mscApply();
      break;
    case Q_CLOSE:
      s_msc = 0;                               // forget them here, not at connect: the
      s_rpnSeen = false;                       // next peer's can arrive before Q_OPEN
      if (!s_open) break;                      // refused, or it lost the target before
      s_open = false;
      targetDrain();
      sessionRelease(&BT);
      LOGT("bt", "client disconnected");
      break;
    case Q_MSC: {
      const uint8_t m = d[0] & (MSC_DTR | MSC_RTS);
      if (m != s_msc) {                        // same as before: AT+DTR stands
        s_msc = m;
        if (s_open) { targetDrain(); mscApply(); }
      }
      if (s_open) targetBreak(d[1] * 200);     // 0 ends one
      break;
    }
    case Q_RPN:
      memcpy(&s_rpn, d, sizeof s_rpn);
      s_rpnSeen = true;
      if (s_open) rpnApply();
      break;
    case Q_DATA: {
      if (s_open) atFeed(AT, d, len, millis());
      BluetoothLock l;
      if (linked()) rfcomm_grant_credits(s_cid, 1);
      break;
    }
  }
}

bool sppActive() { return sessionOwnedBy(&BT); }

void sppLoop() {
  static uint8_t buf[MAX_FRAME];
  if (s_open && !sessionOwnedBy(&BT)) {
    s_open = false;
    LOGT("bt", "disconnecting the client: %s took the target", sessionOwnerName());
    BluetoothLock l;
    if (linked()) rfcomm_disconnect(s_cid);
  }
  if (s_qTail != s_qHead) {                    // one entry per pass keeps replies flowing
    __dmb();
    const uint32_t tail = s_qTail;
    uint8_t h[Q_HEADER];
    qCopyOut(tail, h, sizeof h);
    const uint16_t len = h[1] | (h[2] << 8);
    const uint16_t use = min(len, (uint16_t)sizeof buf);
    qCopyOut(tail + Q_HEADER, buf, use);
    __dmb();
    s_qTail = tail + Q_HEADER + len;
    handle((Kind)h[0], buf, use);
  } else if (s_open) {
    atPoll(AT, millis());
  }
  static uint32_t lostSeen = 0;
  if (s_qLost != lostSeen) {
    lostSeen = s_qLost;
    LOGT("bt", "queue overflow: %u packets lost so far", lostSeen);
  }
}

void sppBegin() {
  static uint8_t sdp[256];
  static btstack_packet_callback_registration_t hciEvents;
  static char name[64];
  strlcpy(name, cfg.btName.c_str(), sizeof name);

  BluetoothLock l;
  hciEvents.callback = [](uint8_t type, uint16_t, uint8_t *p, uint16_t) {
    if (type != HCI_EVENT_PACKET || hci_event_packet_get_type(p) != BTSTACK_EVENT_STATE) return;
    if (btstack_event_state_get_state(p) != HCI_STATE_WORKING) return;
    bd_addr_t a;
    gap_local_bd_addr(a);
    qPush(Q_UP, a, sizeof a);
  };
  hci_add_event_handler(&hciEvents);
  l2cap_init();
  sm_init();                                   // needed for cross-transport key derivation
  rfcomm_init();
  rfcomm_register_service_with_initial_credits(packetHandler, SPP_CHANNEL, MAX_FRAME, RX_CREDITS);
  sdp_init();
  spp_create_sdp_record(sdp, sdp_create_service_record_handle(), SPP_CHANNEL, name);
  sdp_register_service(sdp);
  gap_set_local_name(name);
  gap_ssp_set_io_capability(SSP_IO_CAPABILITY_NO_INPUT_NO_OUTPUT);
  gap_ssp_set_auto_accept(1);
  gap_discoverable_control(1);
  hci_power_control(HCI_POWER_ON);
}

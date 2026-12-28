#include "session.h"
#include "config.h"
#include "target.h"

/* Only the main loop claims or releases; the radio interrupt also reads it. */
static const Transport *volatile s_owner = nullptr;
static uint32_t s_toTarget = 0, s_toClient = 0, s_startMs = 0;

bool sessionFreeFor(const Transport *t) {
  const Transport *o = s_owner;
  return o == nullptr || o == t || (o->idle && o->idle());
}

bool sessionClaim(const Transport *t) {
  if (!sessionFreeFor(t)) return false;
  if (s_owner == t) return true;
  if (s_owner) sessionRelease(s_owner);          // it's idle
  s_owner = t;
  s_toTarget = s_toClient = 0;
  s_startMs = millis();
  targetSessionDefaults();
  LOGT("ses", "%s owns the target", t->name);
  return true;
}

void sessionRelease(const Transport *t) {
  if (s_owner != t) return;
  s_owner = nullptr;
  targetBreak(0);
  targetSetLines(false, false);        // nobody is driving the lines now -- park
                                       // them deasserted (a no-edge state for the cap)
  LOGT("ses", "%s released after %lus: %u B -> target, %u B -> client", t->name,
       (unsigned long)((millis() - s_startMs) / 1000), s_toTarget, s_toClient);
}

bool        sessionOwnedBy(const Transport *t) { return s_owner == t; }
const char *sessionOwnerName()                 { const Transport *t = s_owner; return t ? t->name : "-"; }
void        sessionCountToTarget(size_t n)     { s_toTarget += n; }
uint32_t    sessionBytesToTarget()             { return s_toTarget; }
uint32_t    sessionBytesToClient()             { return s_toClient; }

void sessionPump() {
  const Transport *t = s_owner;
  uint8_t buf[PUMP_CHUNK];
  size_t  n;
  if (t == nullptr) {
    /* Idle: discard so a chatty target can't fill the driver buffer and hand
     * a future client a page of stale output. */
    while (targetRead(buf, sizeof buf)) {}
    return;
  }
  for (;;) {
    size_t want = sizeof buf;
    if (t->room) want = min(want, t->room());    // none: leave it in the UART buffer
    if (want == 0 || (n = targetRead(buf, want)) == 0) return;
    t->sendToClient(buf, n);
    s_toClient += n;
  }
}

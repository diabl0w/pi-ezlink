#pragma once
#include <Arduino.h>

/* Ownership of the single target UART
 *
 * Each transport registers a tiny descriptor. A Bluetooth or WiFi client that
 * connects takes the target from whoever has it, and the transport that lost it
 * disconnects its client. USB takes it whenever nobody else has it. The
 * target->client pump lives here so exactly one place drains the UART and no
 * transport ever polls hardware it doesn't own. Main loop only.
 * Claiming resets the target to session defaults; releasing parks the control
 * lines and logs a traffic summary. */

struct Transport {
  const char *name;
  void (*sendToClient)(const uint8_t *data, size_t len);  // may frame/escape
  size_t (*room)();      // bytes sendToClient() takes right now; null = it blocks instead
};

void        sessionClaim(const Transport *t);    // takes it from another owner
void        sessionRelease(const Transport *t);  // no-op unless t owns
bool        sessionOwnedBy(const Transport *t);  // null: nobody has it
const char *sessionOwnerName();                  // "-" when idle
void        sessionCountToTarget(size_t n);      // client->target byte accounting
uint32_t    sessionBytesToTarget();
uint32_t    sessionBytesToClient();
void        sessionPump();                       // target UART -> owner, chunked

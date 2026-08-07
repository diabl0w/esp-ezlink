#pragma once
#include <Arduino.h>

/* Ownership of the single target UART
 *
 * Each transport registers a tiny descriptor; the first to claim owns the byte
 * pipe until it releases. The target->client pump lives here so exactly one
 * place drains the UART and no transport ever polls hardware it doesn't own.
 * Claiming resets the target to session defaults; releasing parks the control
 * lines and logs a traffic summary. */

struct Transport {
  const char *name;
  void (*sendToClient)(const uint8_t *data, size_t len);  // may frame/escape
};

bool        sessionClaim(const Transport *t);    // true = t owns (fresh or already)
void        sessionRelease(const Transport *t);  // no-op unless t owns
bool        sessionOwnedBy(const Transport *t);
bool        sessionActive();
const char *sessionOwnerName();                  // "-" when idle
void        sessionCountToTarget(size_t n);      // client->target byte accounting
uint32_t    sessionBytesToTarget();
uint32_t    sessionBytesToClient();
void        sessionPump();                       // target UART -> owner, chunked

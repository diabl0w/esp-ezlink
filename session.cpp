#include "session.h"
#include "config.h"
#include "target.h"

/* Claim/release may run from the Bluedroid task while the pump runs in the
 * Arduino loop task, hence the critical section around the owner pointer. */
static const Transport *volatile s_owner = nullptr;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_toTarget = 0, s_toClient = 0, s_startMs = 0;

bool sessionClaim(const Transport *t) {
  bool ok, fresh = false;
  portENTER_CRITICAL(&s_mux);
  if (s_owner == nullptr) { s_owner = t; ok = fresh = true; }
  else                    { ok = (s_owner == t); }
  portEXIT_CRITICAL(&s_mux);
  if (fresh) {
    s_toTarget = s_toClient = 0;
    s_startMs = millis();
    targetSessionDefaults();
    LOGT("ses", "%s owns the target", t->name);
  }
  return ok;
}

void sessionRelease(const Transport *t) {
  bool was = false;
  portENTER_CRITICAL(&s_mux);
  if (s_owner == t) { s_owner = nullptr; was = true; }
  portEXIT_CRITICAL(&s_mux);
  if (was) {
    targetBreak(0);
    targetSetLines(false, false);      // nobody is driving the lines now -- park
                                       // them deasserted (a no-edge state for the cap)
    LOGT("ses", "%s released after %lus: %u B -> target, %u B -> client", t->name,
         (unsigned long)((millis() - s_startMs) / 1000), s_toTarget, s_toClient);
  }
}

bool        sessionOwnedBy(const Transport *t) { return s_owner == t; }
bool        sessionActive()                    { return s_owner != nullptr; }
const char *sessionOwnerName()                 { const Transport *t = s_owner; return t ? t->name : "-"; }
void        sessionCountToTarget(size_t n)     { s_toTarget += n; }
uint32_t    sessionBytesToTarget()             { return s_toTarget; }
uint32_t    sessionBytesToClient()             { return s_toClient; }

void sessionPump() {
  const Transport *t = s_owner;
  uint8_t buf[256];
  size_t  n;
  if (t == nullptr) {
    /* Idle: discard so a chatty target can't fill the driver buffer and hand
     * a future client a page of stale output. */
    while (targetRead(buf, sizeof buf)) {}
    return;
  }
  while ((n = targetRead(buf, sizeof buf)) > 0) {
    t->sendToClient(buf, n);
    s_toClient += n;
  }
}

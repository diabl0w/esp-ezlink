#include <Arduino.h>
#include "config.h"
#include "target.h"
#include "session.h"
#include "spp.h"
#include "rfc2217.h"
#include "web.h"

void setup() {
  Serial.begin(115200);
  delay(150);
  Serial.println();
  LOGT("sys", "==== ezlink starting ====");
  configLoad();
  targetInit();
  sppBegin();    // BT first: its controller needs one large contiguous heap block,
  webBegin();   // and WiFi-first can fragment the heap enough to fail BT init
  rfcBegin();
  LOGT("sys", "startup complete: BT SPP + RFC2217 ready"); 
}

static void heartbeat() {
  static char     last[96];
  static uint32_t lastPrint = 0;
  char now[96];
  snprintf(now, sizeof now, "%s|%u|%s|%d%d|%u|%u",
           sessionOwnerName(), targetBaud(), targetFramingStr(),
           targetLine(Line::DTR), targetLine(Line::RTS),
           sessionBytesToTarget(), sessionBytesToClient());
  const uint32_t ms = millis();
  const bool changed = strcmp(now, last) != 0;
  if ((changed && ms - lastPrint >= 1000) || ms - lastPrint >= 60000) {
    memcpy(last, now, sizeof last);
    lastPrint = ms;
    LOGT("sys", "owner=%s baud=%u %s dtr=%s rts=%s %uB->target %uB->client heap=%u",
         sessionOwnerName(), targetBaud(), targetFramingStr(),
         targetLine(Line::DTR) ? "on" : "off", targetLine(Line::RTS) ? "on" : "off",
         sessionBytesToTarget(), sessionBytesToClient(), (unsigned)ESP.getFreeHeap());
  }
}

void loop() {
  webLoop();
  sppLoop();
  rfcLoop();
  targetLoop();
  sessionPump();
  heartbeat();
}

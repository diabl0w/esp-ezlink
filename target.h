#pragma once
#include <Arduino.h>

/* The one physical target: UART2 plus the two mirrored control lines.
 * Every hardware state change funnels through here, so polarity, edge
 * filtering, baud, etc have single source of truth
 *
 * Framing uses the RFC2217 wire encoding as the canonical form: RFC2217
 * passes straight through; RPN and AT+UART map onto it. */
enum class Parity : uint8_t { None = 1, Odd = 2, Even = 3, Mark = 4, Space = 5 };
enum class Stop   : uint8_t { One = 1, Two = 2, OneP5 = 3 };
enum class Line   : uint8_t { DTR = 0, RTS = 1 };   // DTR mirrors to the reset pin

#define BREAK_HOLD UINT32_MAX          // targetBreak(): until ended, or until data is written

void     targetInit();               // pins to idle (no edges), UART up at defBaud
void     targetSessionDefaults();    // defBaud + 8N1 + lines deasserted + RX flushed
void     targetSetBaud(uint32_t baud);
void     targetSetFraming(uint8_t dataBits, Parity p, Stop s);
void     targetSetLine(Line l, bool asserted);      // logs + drives only real edges
void     targetSetLines(bool dtr, bool rts);        // both pins change at the same instant
void     targetBreak(uint32_t ms);   // hold TX low that long; again = restart, 0 = end now
void     targetLoop();               // ends a break when its time is up
void     targetDrain();              // block until every written byte is on the wire
void     targetPurge(bool rx, bool tx);
size_t   targetRead(uint8_t *buf, size_t maxLen);   // nonblocking chunk drain
void     targetWrite(const uint8_t *buf, size_t len);

uint32_t    targetBaud();
bool        targetLine(Line l);
bool        targetInBreak();
const char *targetFramingStr();      // "8N1", "7E1.5", ... (static buffer)

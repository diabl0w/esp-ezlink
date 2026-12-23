#pragma once
#include <stddef.h>
#include <stdint.h>

/* In-band commands for Bluetooth hosts that can't signal the port natively
 * (Android has no API for RPN or for DTR/RTS):
 *
 *   AT+UART=<baud>,<stop>,<parity>\n   stop 0=1 1=2; parity 0=N 1=O 2=E
 *   AT+DTR=<dtr>,<rts>\n               1 = asserted; both lines change together
 *
 * Commands are swallowed; everything else passes through unchanged. The sink is
 * called strictly in stream order: data() has been handed every byte before a
 * command by the time uart()/lines() runs.
 *
 * Plain C++ with no Arduino dependency, so test/ can run it on a PC. */
struct AtSink {
  void (*data)(const uint8_t *buf, size_t len);
  void (*uart)(uint32_t baud, uint8_t stop, uint8_t parity);
  void (*lines)(bool dtr, bool rts);
};

void atReset();                                            // new client: drop held bytes
void atFeed(const AtSink &sink, const uint8_t *in, size_t n, uint32_t nowMs);
void atPoll(const AtSink &sink, uint32_t nowMs);           // release a stale "A"/"AT"/"AT+"

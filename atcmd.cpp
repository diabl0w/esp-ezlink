#include "atcmd.h"
#include <string.h>
#include <stdlib.h>

static const char UART_PFX[] = "AT+UART=";
static const char DTR_PFX[]  = "AT+DTR=";
#define UART_PLEN (sizeof(UART_PFX) - 1)
#define DTR_PLEN  (sizeof(DTR_PFX) - 1)
#define COMMON_LEN 3               // "AT+"
#define STALE_MS   500             // data may really end in 'A': don't hold it forever

static uint8_t  s_held[40];        // raw bytes of a possible command
static uint8_t  s_len = 0;
static uint32_t s_heldAt = 0;      // when the last byte was held

enum class Step { No, More, Done };

static bool isEol(uint8_t c) { return c == '\r' || c == '\n'; }

static Step stepUart(uint8_t c) {  // s_held + c against AT+UART=<digits and commas>
  if (s_len < UART_PLEN)
    return c == (uint8_t)UART_PFX[s_len] && memcmp(s_held, UART_PFX, s_len) == 0
               ? Step::More : Step::No;
  if (memcmp(s_held, UART_PFX, UART_PLEN) != 0) return Step::No;
  if (isEol(c)) return s_len > UART_PLEN ? Step::Done : Step::No;
  return (c >= '0' && c <= '9') || c == ',' || c == ' ' ? Step::More : Step::No;
}

static Step stepDtr(uint8_t c) {   // s_held + c against AT+DTR=[01],[01]
  if (s_len < DTR_PLEN)
    return c == (uint8_t)DTR_PFX[s_len] && memcmp(s_held, DTR_PFX, s_len) == 0
               ? Step::More : Step::No;
  if (memcmp(s_held, DTR_PFX, DTR_PLEN) != 0) return Step::No;
  switch (s_len - DTR_PLEN) {
    case 0: case 2: return c == '0' || c == '1' ? Step::More : Step::No;
    case 1:         return c == ',' ? Step::More : Step::No;
    default:        return isEol(c) ? Step::Done : Step::No;
  }
}

static void runUart(const AtSink &sink) {
  s_held[s_len] = 0;
  char *s = (char *)s_held + UART_PLEN;
  const uint32_t baud = strtoul(s, &s, 10);
  long stop = 0, par = 0;
  if (*s == ',') stop = strtol(s + 1, &s, 10);
  if (*s == ',') par  = strtol(s + 1, &s, 10);
  sink.uart(baud, (uint8_t)(stop == 1), (uint8_t)(par == 1 || par == 2 ? par : 0));
}

void atReset() { s_len = 0; }

static uint8_t s_out[256];         // pass-through run, flushed before any command
static size_t  s_outLen = 0;

static void flushOut(const AtSink &sink) {
  if (s_outLen) { sink.data(s_out, s_outLen); s_outLen = 0; }
}

static void feedByte(const AtSink &sink, uint8_t c, uint32_t nowMs) {
  const Step u = stepUart(c), d = stepDtr(c);
  if (u == Step::Done || d == Step::Done) {
    flushOut(sink);
    if (u == Step::Done) runUart(sink);
    else sink.lines(s_held[DTR_PLEN] == '1', s_held[DTR_PLEN + 2] == '1');
    s_len = 0;
  } else if ((u == Step::More || d == Step::More) && s_len < sizeof(s_held) - 1) {
    s_held[s_len++] = c;
    s_heldAt = nowMs;
  } else if (s_len == 0) {
    s_out[s_outLen++] = c;
    if (s_outLen == sizeof s_out) flushOut(sink);
  } else {
    /* Not a command after all. Only its first byte is surely data: the real
     * command may start inside what was held ("AT+UAT+DTR=..."), so rescan. */
    uint8_t      held[sizeof s_held];
    const size_t n = s_len;
    memcpy(held, s_held, n);
    s_len = 0;
    s_out[s_outLen++] = held[0];
    if (s_outLen == sizeof s_out) flushOut(sink);
    for (size_t k = 1; k < n; k++) feedByte(sink, held[k], nowMs);
    feedByte(sink, c, nowMs);
  }
}

void atFeed(const AtSink &sink, const uint8_t *in, size_t n, uint32_t nowMs) {
  for (size_t i = 0; i < n; i++) feedByte(sink, in[i], nowMs);
  flushOut(sink);
}

void atPoll(const AtSink &sink, uint32_t nowMs) {
  if (s_len == 0 || s_len > COMMON_LEN || nowMs - s_heldAt < STALE_MS) return;
  uint8_t      out[COMMON_LEN];
  const size_t n = s_len;
  memcpy(out, s_held, n);
  s_len = 0;
  sink.data(out, n);
}

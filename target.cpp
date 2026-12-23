#include "target.h"
#include "config.h"
#include "driver/uart.h"
#include "soc/gpio_struct.h"

#define TARGET_UART_NUM UART_NUM_2   // Serial2

static uint32_t s_baud   = 0;
static uint8_t  s_bits   = 8;
static Parity   s_parity = Parity::None;
static Stop     s_stop   = Stop::One;
static bool     s_line[2] = { false, false };   // semantic asserted-state [DTR, RTS]

static_assert(PIN_DTR_MIRROR < 32 && PIN_RTS_MIRROR < 32, "driveLines() writes GPIO.out");
static portMUX_TYPE s_lineMux = portMUX_INITIALIZER_UNLOCKED;

/* The single place a control line touches a pin. One register write moves both,
 * so an ESP target's reset circuit never sees a state between the old and new. */
static void driveLines() {
  const uint32_t dtr = 1u << PIN_DTR_MIRROR, rts = 1u << PIN_RTS_MIRROR;
  portENTER_CRITICAL(&s_lineMux);
  const uint32_t high = (s_line[0] != (bool)DTR_ACTIVE_LOW ? dtr : 0) |
                        (s_line[1] != (bool)RTS_ACTIVE_LOW ? rts : 0);
  GPIO.out = (GPIO.out & ~(dtr | rts)) | high;
  portEXIT_CRITICAL(&s_lineMux);
}

void targetInit() {
  driveLines();                  // park deasserted before the pins become outputs:
  pinMode(PIN_DTR_MIRROR, OUTPUT);   // the reset cap must see no edge at boot
  pinMode(PIN_RTS_MIRROR, OUTPUT);
  driveLines();
  TargetSerial.setRxBufferSize(1024);   // flashing bursts; must precede begin()
  TargetSerial.setTxBufferSize(1024);
  TargetSerial.begin(cfg.defBaud, SERIAL_8N1, PIN_TARGET_RX, PIN_TARGET_TX);
  s_baud = cfg.defBaud;
  LOGT("uart", "up: %u 8N1 rx=%d tx=%d | DTR->pin%d RTS->pin%d (%s)",
       s_baud, PIN_TARGET_RX, PIN_TARGET_TX, PIN_DTR_MIRROR, PIN_RTS_MIRROR,
       (DTR_ACTIVE_LOW && RTS_ACTIVE_LOW) ? "active-low, adapter-faithful"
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
  s_baud = baud;
  TargetSerial.updateBaudRate(baud);
  LOGT("uart", "baud -> %u", baud);
}

void targetSetFraming(uint8_t dataBits, Parity p, Stop s) {
  if (dataBits < 5 || dataBits > 8) return;
  if (p == Parity::Mark || p == Parity::Space) {
    LOGT("uart", "mark/space parity unsupported by the ESP32 UART -> keeping %s",
         targetFramingStr());
    return;
  }
  if (dataBits == s_bits && p == s_parity && s == s_stop) return;
  uart_set_word_length(TARGET_UART_NUM,
                       (uart_word_length_t)(UART_DATA_5_BITS + (dataBits - 5)));
  uart_set_parity(TARGET_UART_NUM, p == Parity::Odd  ? UART_PARITY_ODD :
                                   p == Parity::Even ? UART_PARITY_EVEN
                                                     : UART_PARITY_DISABLE);
  uart_set_stop_bits(TARGET_UART_NUM, s == Stop::Two   ? UART_STOP_BITS_2 :
                                      s == Stop::OneP5 ? UART_STOP_BITS_1_5
                                                       : UART_STOP_BITS_1);
  s_bits = dataBits; s_parity = p; s_stop = s;
  LOGT("uart", "framing -> %s", targetFramingStr());
}

static void logLine(Line l) {
  const bool asserted = s_line[(uint8_t)l];
  const bool activeLow = (l == Line::DTR) ? DTR_ACTIVE_LOW : RTS_ACTIVE_LOW;
  LOGT("uart", "%s %s (pin -> %s)", l == Line::DTR ? "DTR" : "RTS",
       asserted ? "asserted" : "clear", (asserted != activeLow) ? "HIGH" : "LOW");
}

void targetSetLines(bool dtr, bool rts) {
  const bool dtrEdge = s_line[0] != dtr, rtsEdge = s_line[1] != rts;
  if (!dtrEdge && !rtsEdge) return;    // real edges only: no log spam, no re-writes
  s_line[0] = dtr;
  s_line[1] = rts;
  driveLines();                        // pins first: logging can block on Serial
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
  uart_set_line_inverse(TARGET_UART_NUM, UART_SIGNAL_INV_DISABLE);
  s_break = false;
  delayMicroseconds(2000000 / s_baud + 1);   // idle before the next start bit
  LOGT("uart", "break off after %lu ms", (unsigned long)(millis() - s_breakAt));
}

void targetBreak(uint32_t ms) {
  if (ms == 0) { if (s_break) breakEnd(); return; }
  if (!s_break) {
    targetDrain();                     // earlier bytes go out first
    uart_set_line_inverse(TARGET_UART_NUM, UART_SIGNAL_TXD_INV);   // idle high -> low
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
  int avail = TargetSerial.available();
  if (avail <= 0) return 0;
  size_t want = ((size_t)avail < maxLen) ? (size_t)avail : maxLen;
  return TargetSerial.read(buf, want);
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
  const char p = s_parity == Parity::Odd  ? 'O' : s_parity == Parity::Even  ? 'E' :
                 s_parity == Parity::Mark ? 'M' : s_parity == Parity::Space ? 'S' : 'N';
  snprintf(s, sizeof s, "%u%c%s", s_bits, p,
           s_stop == Stop::Two ? "2" : s_stop == Stop::OneP5 ? "1.5" : "1");
  return s;
}

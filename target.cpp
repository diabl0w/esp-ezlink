#include "target.h"
#include "config.h"
#include "driver/uart.h"

#define TARGET_UART_NUM UART_NUM_2   // Serial2

static uint32_t s_baud   = 0;
static uint8_t  s_bits   = 8;
static Parity   s_parity = Parity::None;
static Stop     s_stop   = Stop::One;
static bool     s_line[2] = { false, false };   // semantic asserted-state [DTR, RTS]

/* The single place a control line touches a pin */
static void driveLine(Line l, bool asserted) {
  const bool activeLow = (l == Line::DTR) ? DTR_ACTIVE_LOW : RTS_ACTIVE_LOW;
  const int  pin       = (l == Line::DTR) ? PIN_DTR_MIRROR : PIN_RTS_MIRROR;
  digitalWrite(pin, (asserted != activeLow) ? HIGH : LOW);
}

void targetInit() {
  pinMode(PIN_DTR_MIRROR, OUTPUT);
  pinMode(PIN_RTS_MIRROR, OUTPUT);
  driveLine(Line::DTR, false);   // park deasserted before the UART comes up:
  driveLine(Line::RTS, false);   // the reset cap must see no edge at boot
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
  targetSetBaud(cfg.defBaud);
  targetSetFraming(8, Parity::None, Stop::One);
  targetSetLine(Line::DTR, false);
  targetSetLine(Line::RTS, false);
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

void targetSetLine(Line l, bool asserted) {
  bool &st = s_line[(uint8_t)l];
  if (st == asserted) return;          // real edges only: no log spam, no re-writes
  st = asserted;
  driveLine(l, asserted);
  const bool activeLow = (l == Line::DTR) ? DTR_ACTIVE_LOW : RTS_ACTIVE_LOW;
  LOGT("uart", "%s %s (pin -> %s)", l == Line::DTR ? "DTR" : "RTS",
       asserted ? "asserted" : "clear", (asserted != activeLow) ? "HIGH" : "LOW");
}

void targetPurge(bool rx, bool tx) {
  if (rx) { uint8_t sink[64]; while (targetRead(sink, sizeof sink)) {} }
  if (tx) TargetSerial.flush();        // block until the TX FIFO drains
}

size_t targetRead(uint8_t *buf, size_t maxLen) {
  int avail = TargetSerial.available();
  if (avail <= 0) return 0;
  size_t want = ((size_t)avail < maxLen) ? (size_t)avail : maxLen;
  return TargetSerial.read(buf, want);
}

void targetWrite(const uint8_t *buf, size_t len) {
  if (len) TargetSerial.write(buf, len);
}

uint32_t targetBaud()        { return s_baud; }
bool     targetLine(Line l)  { return s_line[(uint8_t)l]; }

const char *targetFramingStr() {
  static char s[8];
  const char p = s_parity == Parity::Odd  ? 'O' : s_parity == Parity::Even  ? 'E' :
                 s_parity == Parity::Mark ? 'M' : s_parity == Parity::Space ? 'S' : 'N';
  snprintf(s, sizeof s, "%u%c%s", s_bits, p,
           s_stop == Stop::Two ? "2" : s_stop == Stop::OneP5 ? "1.5" : "1");
  return s;
}

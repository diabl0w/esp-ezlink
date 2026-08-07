/* Bluetooth Classic SPP transport.
 *
 * *** REQUIRES THE PATCHED BLUETOOTH STACK: ./bt-patch ***
 * The patch adds two native callbacks this file relies on (undefined otherwise,
 * so it won't compile against stock libbt.a -- the intended guard):
 *   ESP_SPP_PORT_NEG_EVT      RPN from the peer: baud + framing + param mask
 *   ESP_SPP_MODEM_STATUS_EVT  MSC from the peer: DTR/RTS/DCD line states
 *
 * Hosts whose stacks never send RPN can use the in-band fallback
 * "AT+UART=<baud>,<stop>,<parity>\n" (stop 0=1,1=2; parity 0=N,1=O,2=E).
 *
 * Sessions are tracked by RFCOMM handle: a second client that connects while
 * one is active is refused and disconnected, and its close event can't tear
 * down the active session (events are matched against the owning handle). */
#include "spp.h"
#include "config.h"
#include "target.h"
#include "session.h"
#include "BluetoothSerial.h"
#include "esp_spp_api.h"
#include "esp_bt_device.h"
#include <string.h>
#include <stdlib.h>

#if !defined(CONFIG_BT_ENABLED) || !defined(CONFIG_BLUEDROID_ENABLED)
#error "Bluetooth Classic not enabled. Use an ORIGINAL ESP32 with Bluedroid."
#endif
#if !defined(CONFIG_BT_SPP_ENABLED)
#error "SPP not enabled in this build."
#endif

/* arduino-esp32 3.3.7+ frees the BT controller at boot unless btInUse() says
 * it's needed (espressif/arduino-esp32#12371); */
extern "C" bool btInUse(void) { return true; }

static BluetoothSerial   SerialBT;
static volatile uint32_t s_kickHandle = 0;   // refused client, disconnected from loop
static volatile uint32_t s_handle     = 0;   // RFCOMM handle that owns the session

static void btSend(const uint8_t *data, size_t len) { SerialBT.write(data, len); }
static const Transport BT = { "bt", btSend };

/* ---- RPN decoding (RFCOMM/TS 07.10 codings) ----------------------------- */
#define RPN_PM_BITRATE     0x0001
#define RPN_PM_DATA        0x0002
#define RPN_PM_STOP        0x0004
#define RPN_PM_PARITY      0x0008
#define RPN_PM_PARITY_TYPE 0x0010

static uint32_t rpnBaud(uint8_t code) {
  static const uint32_t table[] = { 2400, 4800, 7200, 9600, 19200, 38400,
                                    57600, 115200, 230400 };
  return code < (sizeof table / sizeof table[0]) ? table[code] : 0;
}

/* Session-scoped framing mirror: RPN masks are per-field, so remember what the
 * peer set earlier in this session and change only the masked fields. */
static uint8_t s_rpnBits   = 8;
static Parity  s_rpnParity = Parity::None;
static Stop    s_rpnStop   = Stop::One;

static void rpnApply(const esp_spp_cb_param_t *param) {
  const uint16_t m = param->port_neg.param_mask;
  LOGT("bt", "RPN mask=0x%04X baud=0x%02X bits=%u parity=%u/%u stop=%u", m,
       param->port_neg.baud_rate, param->port_neg.byte_size,
       param->port_neg.parity, param->port_neg.parity_type,
       param->port_neg.stop_bits);
  if (m & RPN_PM_BITRATE) {
    uint32_t b = rpnBaud(param->port_neg.baud_rate);
    if (b) targetSetBaud(b);
    else   LOGT("bt", "RPN baud code 0x%02X not in the spec table -> ignored",
                param->port_neg.baud_rate);
  }
  if (m & (RPN_PM_DATA | RPN_PM_STOP | RPN_PM_PARITY | RPN_PM_PARITY_TYPE)) {
    if (m & RPN_PM_DATA) s_rpnBits = 5 + (param->port_neg.byte_size & 0x03);
    if (m & RPN_PM_STOP) s_rpnStop = param->port_neg.stop_bits ? Stop::OneP5 : Stop::One;
    /* Linux raises only PM_PARITY even for odd<->even changes, so treat either
     * parity bit as covering the full parity encoding. */
    if (m & (RPN_PM_PARITY | RPN_PM_PARITY_TYPE))
      s_rpnParity = !param->port_neg.parity      ? Parity::None :
                    param->port_neg.parity_type == 0 ? Parity::Odd  :
                    param->port_neg.parity_type == 1 ? Parity::Even :
                    param->port_neg.parity_type == 2 ? Parity::Mark : Parity::Space;
    targetSetFraming(s_rpnBits, s_rpnParity, s_rpnStop);
  }
}

/* ---- AT+UART in-band fallback (binary-safe, replay-on-divergence) -------- */
static const char AT_PREFIX[] = "AT+UART=";
#define AT_PLEN (sizeof(AT_PREFIX) - 1)
static uint8_t s_at[48];       // raw held bytes: prefix, then args
static uint8_t s_atLen = 0;

static void atApply(char *args) {
  char *s = args;
  uint32_t baud = strtoul(s, &s, 10);
  long stop = 0, par = 0;
  if (*s == ',') stop = strtol(s + 1, &s, 10);
  if (*s == ',') par  = strtol(s + 1, &s, 10);
  if (baud) targetSetBaud(baud);
  targetSetFraming(8, par == 1 ? Parity::Odd : par == 2 ? Parity::Even : Parity::None,
                   stop == 1 ? Stop::Two : Stop::One);
  LOGT("bt", "AT+UART applied: baud=%u stop=%ld parity=%ld", baud, stop, par);
}

/* Feed one byte; passthrough output is appended to out[] (caller sizes out to
 * chunk + sizeof(s_at), the worst case of one full replay per chunk). */
static void atFeedByte(uint8_t c, uint8_t *out, size_t *outLen) {
  for (;;) {
    if (s_atLen < AT_PLEN) {                       // matching the prefix
      if (c == (uint8_t)AT_PREFIX[s_atLen]) { s_at[s_atLen++] = c; return; }
      if (s_atLen) {                               // diverged: replay, re-match c
        memcpy(out + *outLen, s_at, s_atLen);
        *outLen += s_atLen;
        s_atLen = 0;
        continue;                                  // c may itself start a match
      }
      out[(*outLen)++] = c;
      return;
    }
    if (c == '\r' || c == '\n') {                  // full command line
      s_at[s_atLen] = 0;
      atApply((char *)s_at + AT_PLEN);
      s_atLen = 0;
      return;                                      // command + newline swallowed
    }
    if (s_atLen < sizeof(s_at) - 1) { s_at[s_atLen++] = c; return; }
    memcpy(out + *outLen, s_at, s_atLen);          // absurd length: not a command
    *outLen += s_atLen;
    s_atLen = 0;
    continue;
  }
}

/* ---- SPP events (run in the Bluedroid task, not the Arduino loop) -------- */
static void sppCallback(esp_spp_cb_event_t event, esp_spp_cb_param_t *param) {
  switch (event) {
    case ESP_SPP_SRV_OPEN_EVT: {
      if (!sessionClaim(&BT)) {
        s_kickHandle = param->srv_open.handle;
        LOGT("bt", "refused client: %s owns the target", sessionOwnerName());
        break;
      }
      s_handle = param->srv_open.handle;
      s_atLen = 0;
      s_rpnBits = 8; s_rpnParity = Parity::None; s_rpnStop = Stop::One;
      const uint8_t *a = param->srv_open.rem_bda;
      LOGT("bt", "client %02X:%02X:%02X:%02X:%02X:%02X connected (rfc=%u)",
           a[0], a[1], a[2], a[3], a[4], a[5], (unsigned)s_handle);
      break;
    }
    case ESP_SPP_CLOSE_EVT:
      if (param->close.handle == s_handle) {       // refused clients close too --
        s_handle = 0;                              // only the owner tears down
        sessionRelease(&BT);
        LOGT("bt", "client disconnected");
      }
      break;
    case ESP_SPP_MODEM_STATUS_EVT:                 // native MSC event (patched stack)
      if (param->modem_status.handle == s_handle) {
        targetSetLine(Line::DTR, param->modem_status.dtr);
        targetSetLine(Line::RTS, param->modem_status.rts);
      }
      break;
    case ESP_SPP_PORT_NEG_EVT:                     // native RPN event (patched stack)
      if (param->port_neg.handle == s_handle) rpnApply(param);
      break;
    case ESP_SPP_START_EVT:
      LOGT("bt", "SPP server started (registered + advertising)");
      break;
    case ESP_SPP_INIT_EVT:
      LOGT("bt", "SPP init");
      break;
    default:
      break;
  }
}

void sppBegin() {
  LOGT("bt", "heap before begin: free=%u largest=%u",
       (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());
  SerialBT.register_callback(sppCallback);
  if (!SerialBT.begin(cfg.btName)) {
    LOGT("bt", "SerialBT.begin('%s') FAILED -- no SPP, no advertising (heap: free=%u largest=%u)",
         cfg.btName.c_str(), (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());
    return;
  }
  const uint8_t *m = esp_bt_dev_get_address();
  LOGT("bt", "SPP up as '%s' (%02X:%02X:%02X:%02X:%02X:%02X)", cfg.btName.c_str(),
       m ? m[0] : 0, m ? m[1] : 0, m ? m[2] : 0, m ? m[3] : 0, m ? m[4] : 0, m ? m[5] : 0);
}

void sppLoop() {
  if (s_kickHandle) { esp_spp_disconnect(s_kickHandle); s_kickHandle = 0; }
  if (!SerialBT.available()) return;
  uint8_t in[256];
  size_t  n = 0;
  while (n < sizeof in && SerialBT.available()) in[n++] = (uint8_t)SerialBT.read();
  if (!sessionOwnedBy(&BT)) return;                // not ours -> discard
  uint8_t out[sizeof in + sizeof s_at];
  size_t  outLen = 0;
  for (size_t i = 0; i < n; i++) atFeedByte(in[i], out, &outLen);
  targetWrite(out, outLen);
  sessionCountToTarget(outLen);
}

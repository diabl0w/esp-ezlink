/* Bluetooth Classic SPP transport.
 *
 * *** REQUIRES THE PATCHED BLUETOOTH STACK: ./bt-patch ***
 * The patch adds two native callbacks this file relies on (undefined otherwise,
 * so it won't compile against stock libbt.a -- the intended guard):
 *   ESP_SPP_PORT_NEG_EVT      RPN from the peer: baud + framing + param mask
 *   ESP_SPP_MODEM_STATUS_EVT  MSC from the peer: DTR/RTS/DCD line states, break
 *
 * Hosts that can't send those (Android) use the in-band commands in atcmd.h.
 *
 * Sessions are tracked by RFCOMM handle: a second client that connects while
 * one is active is refused and disconnected, and its close event can't tear
 * down the active session (events are matched against the owning handle). */
#include "spp.h"
#include "atcmd.h"
#include "config.h"
#include "target.h"
#include "session.h"
#include "BluetoothSerial.h"
#include "esp_spp_api.h"
#include "esp_bt_device.h"
#include <string.h>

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

/* ---- in-band commands (see atcmd.h) ------------------------------------- */
static volatile bool s_newClient = false;      // loop resets the matcher, not the BT task

static const AtSink AT = {
  [](const uint8_t *buf, size_t len) {
    targetWrite(buf, len);
    sessionCountToTarget(len);
  },
  [](uint32_t baud, uint8_t stop, uint8_t parity) {
    targetDrain();                             // earlier bytes leave at the old settings
    targetSetBaud(baud);
    targetSetFraming(8, parity == 1 ? Parity::Odd : parity == 2 ? Parity::Even : Parity::None,
                     stop ? Stop::Two : Stop::One);
    LOGT("bt", "AT+UART applied: baud=%u stop=%u parity=%u", baud, stop, parity);
  },
  [](bool dtr, bool rts) {
    targetDrain();                             // ... and with the old line states
    targetSetLines(dtr, rts);
  },
};

/* Last DTR/RTS the peer signalled natively. A stack resends MSC for its own
 * reasons (flow control); only a change may override what AT+DTR has set. */
static bool s_mscDtr = false, s_mscRts = false;

/* Breaks go to the loop, to be done between the right two bytes: `at` is the number
 * of bytes received before it, ms its length (0 = end the current one). */
struct Break { uint32_t at, ms; };
static QueueHandle_t     s_breaks  = nullptr;
static volatile uint32_t s_rxBytes = 0;        // received; the loop counts what it reads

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
      s_newClient = true;
      xQueueReset(s_breaks);
      s_mscDtr = s_mscRts = false;
      s_rpnBits = 8; s_rpnParity = Parity::None; s_rpnStop = Stop::One;
      const uint8_t *a = param->srv_open.rem_bda;
      LOGT("bt", "client %02X:%02X:%02X:%02X:%02X:%02X connected (rfc=%u)",
           a[0], a[1], a[2], a[3], a[4], a[5], (unsigned)s_handle);
      break;
    }
    case ESP_SPP_DATA_IND_EVT:
      s_rxBytes = s_rxBytes + param->data_ind.len;
      break;
    case ESP_SPP_CLOSE_EVT:
      if (param->close.handle == s_handle) {       // refused clients close too --
        s_handle = 0;                              // only the owner tears down
        sessionRelease(&BT);
        LOGT("bt", "client disconnected");
      }
      break;
    case ESP_SPP_MODEM_STATUS_EVT:                 // native MSC event (patched stack)
      if (param->modem_status.handle == s_handle) {
        const bool dtr = param->modem_status.dtr, rts = param->modem_status.rts;
        if (dtr != s_mscDtr || rts != s_mscRts) {
          s_mscDtr = dtr; s_mscRts = rts;
          targetSetLines(dtr, rts);
        }
        const Break b = { s_rxBytes, param->modem_status.break_length * 200u };
        xQueueSend(s_breaks, &b, 0);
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
  s_breaks = xQueueCreate(16, sizeof(Break));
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
  if (s_newClient)  { s_newClient = false; atReset(); }
  static uint32_t read = 0;
  const bool ours = sessionOwnedBy(&BT);
  Break b;
  const bool brk = ours && xQueuePeek(s_breaks, &b, 0);
  uint8_t in[256];
  size_t  n = 0;
  while (n < sizeof in && !(brk && (int32_t)(b.at - read) <= 0) && SerialBT.available()) {
    in[n++] = (uint8_t)SerialBT.read();
    read++;
  }
  if (!ours) return;                               // discard
  if (n) atFeed(AT, in, n, millis());
  else   atPoll(AT, millis());
  /* n == 0: nothing left to read, so the count is off (bytes were dropped) */
  if (brk && ((int32_t)(b.at - read) <= 0 || n == 0)) {
    xQueueReceive(s_breaks, &b, 0);
    targetBreak(b.ms);
  }
}

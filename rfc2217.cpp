/* RFC 2217 (Telnet COM-Port-Control) TCP transport.
 *
 * SET_BAUDRATE / SET_DATASIZE / SET_PARITY / SET_STOPSIZE configure the target
 * UART (all echoed back per the RFC, which pyserial waits for); SET_CONTROL
 * drives DTR/RTS and break; PURGE flushes; data bytes bridge with IAC escaping both ways.
 * A second TCP client, or any client while BT owns the target, is refused
 * immediately instead of sitting in the accept backlog. */
#include "rfc2217.h"
#include "config.h"
#include "target.h"
#include "session.h"
#include <WiFi.h>
#include <string.h>

/* telnet */
#define TN_SE   240
#define TN_SB   250
#define TN_WILL 251
#define TN_WONT 252
#define TN_DO   253
#define TN_DONT 254
#define TN_IAC  255
#define OPT_BINARY   0
#define OPT_SGA      3
#define OPT_COM_PORT 44
/* com-port-control subcommands (client->server; +100 = server response) */
#define CPC_SIGNATURE          0
#define CPC_SET_BAUDRATE       1
#define CPC_SET_DATASIZE       2
#define CPC_SET_PARITY         3
#define CPC_SET_STOPSIZE       4
#define CPC_SET_CONTROL        5
#define CPC_SET_LINESTATE_MASK 10
#define CPC_SET_MODEMSTATE_MASK 11
#define CPC_PURGE_DATA         12
#define CPC_SERVER_OFFSET      100
/* SET_CONTROL values we act on */
#define CTL_BREAK_ASK 4
#define CTL_BREAK_ON  5
#define CTL_BREAK_OFF 6
#define CTL_DTR_ON  8
#define CTL_DTR_OFF 9
#define CTL_RTS_ON  11
#define CTL_RTS_OFF 12

static WiFiServer s_server;
static WiFiClient s_client;

static void tcpSend(const uint8_t *data, size_t len);
static const Transport TCP = { "tcp", tcpSend };

/* Session-scoped framing mirror (RFC2217 sets fields independently). */
static uint8_t s_bits = 8; static Parity s_parity = Parity::None; static Stop s_stop = Stop::One;

/* telnet decoder */
enum TnState { T_DATA, T_IAC, T_NEG, T_SB, T_SB_IAC };
static TnState tnState;
static uint8_t tnNegCmd;
static uint8_t tnSub[16];
static uint8_t tnSubLen;

static void tcpSend(const uint8_t *data, size_t len) {   // target -> client
  if (!s_client) return;
  uint8_t buf[550];                     // pump chunks are 256; worst case doubles
  size_t  o = 0;
  for (size_t i = 0; i < len; i++) {
    if (data[i] == TN_IAC) buf[o++] = TN_IAC;
    buf[o++] = data[i];
    if (o >= sizeof buf - 2) { s_client.write(buf, o); o = 0; }
  }
  if (o) s_client.write(buf, o);
}

static void sendCmd(uint8_t cmd, uint8_t opt) {
  uint8_t b[3] = { TN_IAC, cmd, opt };
  s_client.write(b, 3);
}

static void sendComResp(uint8_t cmd, const uint8_t *data, size_t len) {
  uint8_t buf[40];
  size_t  o = 0;
  buf[o++] = TN_IAC; buf[o++] = TN_SB; buf[o++] = OPT_COM_PORT; buf[o++] = cmd;
  for (size_t i = 0; i < len && o < sizeof buf - 4; i++) {
    if (data[i] == TN_IAC) buf[o++] = TN_IAC;
    buf[o++] = data[i];
  }
  buf[o++] = TN_IAC; buf[o++] = TN_SE;
  s_client.write(buf, o);
}

/* Telnet option state (RFC 1143-lite). Answer WILL/DO only when it CHANGES
 * something: two stateless endpoints acking each other's acks loop at wire
 * speed forever */
static uint8_t s_optUs = 0, s_optHim = 0;      // bit per option we support
static uint8_t optBit(uint8_t opt) {
  return opt == OPT_BINARY ? 1 : opt == OPT_SGA ? 2 : opt == OPT_COM_PORT ? 4 : 0;
}
static void handleNeg(uint8_t cmd, uint8_t opt) {
  const uint8_t bit = optBit(opt);             // 0 = option we never agree to
  if (cmd == TN_WILL) {
    if (!bit)              { sendCmd(TN_DONT, opt); return; }
    if (!(s_optHim & bit)) { s_optHim |= bit; sendCmd(TN_DO, opt); }
  } else if (cmd == TN_DO) {
    if (!bit)              { sendCmd(TN_WONT, opt); return; }
    if (!(s_optUs & bit))  { s_optUs |= bit; sendCmd(TN_WILL, opt); }
  } else if (cmd == TN_WONT) { s_optHim &= (uint8_t)~bit; }
  else if   (cmd == TN_DONT) { s_optUs  &= (uint8_t)~bit; }
}

static void handleComPort() {
  if (tnSubLen < 2 || tnSub[0] != OPT_COM_PORT) return;
  const uint8_t cmd = tnSub[1];
  uint8_t val = tnSubLen >= 3 ? tnSub[2] : 0;
  switch (cmd) {
    case CPC_SET_BAUDRATE:
      if (tnSubLen >= 6) {
        targetSetBaud(((uint32_t)tnSub[2] << 24) | ((uint32_t)tnSub[3] << 16) |
                      ((uint32_t)tnSub[4] << 8)  |  (uint32_t)tnSub[5]);
        const uint32_t b = targetBaud();
        const uint8_t d[4] = { (uint8_t)(b >> 24), (uint8_t)(b >> 16),
                               (uint8_t)(b >> 8),  (uint8_t)b };
        sendComResp(CPC_SET_BAUDRATE + CPC_SERVER_OFFSET, d, 4);
      }
      break;
    case CPC_SET_DATASIZE:
      if (tnSubLen >= 3) {
        if (val >= 5 && val <= 8) { s_bits = val; targetSetFraming(s_bits, s_parity, s_stop); }
        sendComResp(CPC_SET_DATASIZE + CPC_SERVER_OFFSET, &s_bits, 1);
      }
      break;
    case CPC_SET_PARITY:
      if (tnSubLen >= 3) {
        if (val >= 1 && val <= 5) { s_parity = (Parity)val; targetSetFraming(s_bits, s_parity, s_stop); }
        uint8_t p = (uint8_t)s_parity;
        sendComResp(CPC_SET_PARITY + CPC_SERVER_OFFSET, &p, 1);
      }
      break;
    case CPC_SET_STOPSIZE:
      if (tnSubLen >= 3) {
        if (val >= 1 && val <= 3) { s_stop = (Stop)val; targetSetFraming(s_bits, s_parity, s_stop); }
        uint8_t st = (uint8_t)s_stop;
        sendComResp(CPC_SET_STOPSIZE + CPC_SERVER_OFFSET, &st, 1);
      }
      break;
    case CPC_SET_CONTROL:
      if (tnSubLen >= 3) {
        if (val == CTL_DTR_ON)  targetSetLine(Line::DTR, true);
        if (val == CTL_DTR_OFF) targetSetLine(Line::DTR, false);
        if (val == CTL_RTS_ON)  targetSetLine(Line::RTS, true);
        if (val == CTL_RTS_OFF) targetSetLine(Line::RTS, false);
        if (val == CTL_BREAK_ON)  targetBreak(BREAK_HOLD);
        if (val == CTL_BREAK_OFF) targetBreak(0);
        if (val == CTL_BREAK_ASK) val = targetInBreak() ? CTL_BREAK_ON : CTL_BREAK_OFF;
        sendComResp(CPC_SET_CONTROL + CPC_SERVER_OFFSET, &val, 1);
      }
      break;
    case CPC_SET_LINESTATE_MASK:                   // we never notify, but ack the
    case CPC_SET_MODEMSTATE_MASK:                  // masks so strict clients settle
      if (tnSubLen >= 3) sendComResp(cmd + CPC_SERVER_OFFSET, &val, 1);
      break;
    case CPC_PURGE_DATA:                           // 1=rx 2=tx 3=both
      if (tnSubLen >= 3) {
        targetPurge(val & 1, val & 2);
        sendComResp(CPC_PURGE_DATA + CPC_SERVER_OFFSET, &val, 1);
      }
      break;
    case CPC_SIGNATURE: {
      const char *sig = "ESP32-EZLink";
      sendComResp(CPC_SIGNATURE + CPC_SERVER_OFFSET, (const uint8_t *)sig, strlen(sig));
      break;
    }
    default:
      break;                                       // unknown subcommand: ignore
  }
}

/* Decode one chunk. Plain data accumulates and is flushed to the target in one
 * write -- before any command executes, so byte order vs. baud changes holds. */
static void processChunk(const uint8_t *in, size_t n) {
  uint8_t data[256];
  size_t  d = 0;
  auto flush = [&]() {
    if (d) { targetWrite(data, d); sessionCountToTarget(d); d = 0; }
  };
  for (size_t i = 0; i < n; i++) {
    const uint8_t b = in[i];
    switch (tnState) {
      case T_DATA:
        if (b == TN_IAC) tnState = T_IAC; else data[d++] = b;
        break;
      case T_IAC:
        if      (b == TN_IAC) { data[d++] = TN_IAC; tnState = T_DATA; }
        else if (b == TN_WILL || b == TN_WONT || b == TN_DO || b == TN_DONT) {
          tnNegCmd = b; tnState = T_NEG;
        }
        else if (b == TN_SB) { tnSubLen = 0; tnState = T_SB; }
        else tnState = T_DATA;
        break;
      case T_NEG:
        flush();
        handleNeg(tnNegCmd, b);
        tnState = T_DATA;
        break;
      case T_SB:
        if (b == TN_IAC) tnState = T_SB_IAC;
        else if (tnSubLen < sizeof tnSub) tnSub[tnSubLen++] = b;
        break;
      case T_SB_IAC:
        if (b == TN_SE) { flush(); handleComPort(); tnState = T_DATA; }
        else if (b == TN_IAC) {
          if (tnSubLen < sizeof tnSub) tnSub[tnSubLen++] = TN_IAC;
          tnState = T_SB;
        }
        else tnState = T_SB;
        break;
    }
  }
  flush();
}

void rfcBegin() {
  s_server.begin(cfg.tcpPort);
  s_server.setNoDelay(true);
  LOGT("tcp", "rfc2217 listening on :%u", cfg.tcpPort);
}

void rfcLoop() {
  WiFiClient nc = s_server.available();
  if (nc) {
    if (s_client && s_client.connected()) {
      LOGT("tcp", "refused %s: a tcp client is already connected",
           nc.remoteIP().toString().c_str());
      nc.stop();
    } else if (!sessionClaim(&TCP)) {
      LOGT("tcp", "refused %s: %s owns the target",
           nc.remoteIP().toString().c_str(), sessionOwnerName());
      nc.stop();
    } else {
      s_client = nc;
      s_client.setNoDelay(true);
      tnState = T_DATA; tnSubLen = 0;
      s_bits = 8; s_parity = Parity::None; s_stop = Stop::One;
      /* pre-mark what we announce below so the client's confirmations are
       * absorbed silently instead of re-answered */
      s_optUs  = optBit(OPT_COM_PORT) | optBit(OPT_BINARY);
      s_optHim = optBit(OPT_BINARY);
      sendCmd(TN_WILL, OPT_COM_PORT);
      sendCmd(TN_WILL, OPT_BINARY);
      sendCmd(TN_DO,   OPT_BINARY);
      LOGT("tcp", "client connected from %s", s_client.remoteIP().toString().c_str());
    }
  }

  /* A dead client can flip the WiFiClient's bool to false without
   * connected() ever reporting it, so the release must not hide behind either
   * check -- or the session stays owned by a ghost forever. */
  if (!s_client || !s_client.connected()) {
    if (sessionOwnedBy(&TCP)) {
      s_client.stop();
      sessionRelease(&TCP);
      LOGT("tcp", "client disconnected");
    }
    return;
  }
  uint8_t in[256];
  while (s_client.available() > 0) {
    int n = s_client.read(in, sizeof in);
    if (n <= 0) break;
    processChunk(in, (size_t)n);
  }
}

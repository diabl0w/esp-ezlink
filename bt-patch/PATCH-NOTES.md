`0001-spp-rfcomm-events.patch` is in **git-diff format with paths relative to the
esp-idf root** 

## What the patch does
Makes it so MSC and RPN RFCOMM port-control messages are exposed to the
caller as callbacks. 
Must be done at the esp-idf level as they are not even exposed to Arduino's
`BluetoothSerial.cpp`

### 1. DTR/RTS event (MSC) — IMPLEMENTED → `ESP_SPP_MODEM_STATUS_EVT`
Drives auto-reset (DTR toggle → target reset GPIO).

- `api/include/api/esp_spp_api.h` — new event `ESP_SPP_MODEM_STATUS_EVT` + a
  `modem_status` param struct (handle + dtr/rts/dcd/etc.) in the callback union.
- `stack/rfcomm/…` MSC arrives at BTA_JV's PORT callback (mask incl.
  `PORT_EV_DSR`/`PORT_EV_CTS`); `bta_jv_act.c` reads the modem lines and forwards.
- `btc/profile/std/spp/btc_spp.c` — emits `ESP_SPP_MODEM_STATUS_EVT` to the app.

The event also carries the MSC's break length (`break_length`, in units of 200 ms):

- `stack/rfcomm/port_rfc.c` — `PORT_ControlInd` raises `PORT_EV_BREAK` for a break,
  and also for the first MSC without one, since that ends it.
- `stack/rfcomm/port_api.c` — `PORT_GetPeerBreak()` returns the length.
- `bta/jv/…` — `PORT_EV_BREAK` is in `BTA_JV_RFC_EV_MASK` and handled like a line change.

### 2. Port params event (RPN) — IMPLEMENTED → `ESP_SPP_PORT_NEG_EVT`
Drives live baud + framing (data bits / stop bits / parity) tracking on host
`stty`/termios changes. The event carries the RPN `param_mask` so the app applies
only the fields the peer actually changed.

The RFCOMM core swallowed incoming RPN into `peer_port_pars` with no event, so the
patch **adds** one where RPN is processed and plumbs it all the way up:

- `stack/include/stack/port_api.h` — `#define PORT_EV_PORT_PAR_CHG 0x00040000`
  and `PORT_GetPeerState()` (returns `peer_port_pars`),
- `stack/rfcomm/port_api.c` — implement `PORT_GetPeerState()`.
- `stack/rfcomm/port_rfc.c` — in `PORT_PortNegInd`, after storing `peer_port_pars`,
  fire the callback with `PORT_EV_PORT_PAR_CHG` (gated by `ev_mask`).
- `bta/jv/include/bta_jv_int.h` — add `PORT_EV_PORT_PAR_CHG` to `BTA_JV_RFC_EV_MASK`.
- `bta/include/bta/bta_jv_api.h` — `BTA_JV_RFCOMM_PORT_NEG_EVT` + a
  `tBTA_JV_RFCOMM_PORT_NEG` struct + union member.
- `bta/jv/bta_jv_act.c` — on `PORT_EV_PORT_PAR_CHG`, `PORT_GetPeerState()` and
  forward as `BTA_JV_RFCOMM_PORT_NEG_EVT`.
- `btc/profile/std/spp/btc_spp.c` — emit `ESP_SPP_PORT_NEG_EVT` to the app.
- `api/include/api/esp_spp_api.h` — new event + `port_neg` param struct
  (baud_rate/byte_size/stop_bits/parity/parity_type/param_mask).
- `stack/rfcomm/rfc_port_fsm.c` — take `parity_type` from the value octet whenever
  `PM_PARITY` is set. Linux only ever raises `PM_PARITY` (0x0008) for both
  enable and odd/even changes, never `PM_PARITY_TYPE` (0x0010), so keying on the
  separate type-mask bit would drop odd↔even changes.

## Objects rebuilt
`btc_spp.c`, `bta_jv_act.c`, `port_rfc.c`, `port_api.c`, `rfc_port_fsm.c` — see
`OBJECTS` in `rebuild.sh`. (`esp_spp_api.h` is a header, swapped in separately.)

## If the patch stops applying
An sdk bump drifted the Bluedroid source; rebase it against the file map above.

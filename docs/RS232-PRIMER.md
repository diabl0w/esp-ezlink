# RS-232 primer: normal serial usage, origins, and what every knob means

Companion to AVR-VS-ESP-RESET.md. That doc covers serial lines *abused* as MCU
controls; this one covers what the interface was actually designed to do, and
defines the vocabulary (RTC/RTR, baud, parity, stop bits, flow control) that
RFCOMM emulates and ezlink forwards.

## Origin: everything is a teletype talking to a modem

RS-232 ("Recommended Standard 232", EIA, 1960; the famous revision is
RS-232-C, 1969) standardized one specific cable: between a **DTE** (data
terminal equipment — a teletype, later a terminal, later a PC) and a **DCE**
(data communication equipment — a modem) that put characters onto a phone
line. Every strange thing about RS-232 stops being strange once you see the
modem in the middle:

- The control lines are not general-purpose — they are the *conversation
  between a terminal and its modem*: "are you powered?", "is a call ringing?",
  "do you hear the other modem's carrier?", "may I transmit?"
- Two devices talking directly (DTE↔DTE) was never the designed case; it's
  faked with a **null modem** cable that crosses the pairs (TX↔RX, DTR↔DSR,
  RTS↔CTS) so each side sees the answers it expects — or with loopback
  jumpers on the connector so each side satisfies itself.

The *character framing* is older than the electrical standard: start/stop
asynchronous framing comes from mechanical teletypes (Baudot's 5-bit code,
telegraph "mark" and "space" current). The voltage convention still carries
this: idle/logic-1 = **mark** = negative voltage (−3..−15 V), logic-0 =
**space** = positive — inherited from telegraph marking current. A modern
"TTL serial" UART pin uses the same framing at logic levels (idle high) —
which is why almost everything called RS-232 today is really "UART framing
without RS-232 voltages."

Connectors: DB25 originally (most pins never used in practice), shrunk to the
9-pin DE9 by the IBM PC/AT, which is the pinout below.

## The signal pairs (and the RFCOMM names for them)

Each control signal is an output on one end and an input on the other; the
pairs below are the same statement made by each side. RFCOMM (via the GSM
TS 07.10 multiplexer it was lifted from) emulates these and gives them the
V.24-flavored names in the left column — the same names in ezlink's MSC
handling.

| RFCOMM name | DTE side (DE9 pin) | DCE side | Meaning |
|---|---|---|---|
| **RTC** (Ready To Communicate) | DTR (4) | DSR (6) | equipment-level "I am powered and attentive" — session presence |
| **RTR** (Ready To Receive) | RTS (7) | CTS (8) | "my receive buffer has room" — hardware flow control (modern reading) |
| **DV** (Data Valid) | — | DCD (1) | carrier detect: "I hear the far modem"; a live call exists |
| **IC** (Incoming Call) | — | RI (9) | the phone is ringing |
| | TxD (3) / RxD (2), GND (5) | | the actual data and its reference |

**DTR/DSR (RTC)** is session state, evaluated as a level, changed rarely.
Modem semantics: raising DTR permits the modem to answer or originate;
**dropping DTR hangs up the call** — the one deliberately side-effectful edge
in the standard, and it's on *de*assert. Unix preserves this as `HUPCL`
("hang up on close": drop DTR when the last fd closes), and it's why a getty
watches DCD and why `nohup` is called that — losing the line was losing DCD,
which meant SIGHUP.

**RTS/CTS (RTR)** changed meaning over its life. Originally, with half-duplex
modems, it really was request/grant: terminal raises RTS "I want to
transmit," the modem turns the line around and answers CTS "go ahead." When
full-duplex made direction-switching obsolete, the pair was repurposed as
symmetric receive-readiness — each side's RTS means "free to send *to me*" —
and later standard revisions formalized that reading under the name **RTR**
(Ready To Receive / circuit 133), which is the name RFCOMM uses. It flutters
constantly in operation as buffers fill and drain, unlike the near-static DTR.

Key property of all of it: **levels, continuously evaluated**. Nothing in
normal RS-232 latches a line state at an instant or fires an action on an
assert edge — which is why "host asserts DTR+RTS on open" is simply the
correct quiescent state here, and only becomes a trap when lines get
repurposed as commands (see the other doc).

## Framing: what the "115200 8N1" incantation means

Async serial has no clock wire. Both ends agree on parameters out-of-band
(that's what all these knobs are), and the receiver re-synchronizes on every
character:

```
idle (mark) ... | start | b0 b1 b2 b3 b4 b5 b6 b7 | (parity) | stop (1/1.5/2) | idle ...
                  space    data bits, LSB first                  mark
```

- **Baud** (after Émile Baudot): symbols per second. For a UART, symbol = bit,
  so baud = wire bits/sec *including framing overhead*. 8N1 spends 10 bit
  times per byte → 115200 baud ≈ 11 520 bytes/s. The receiver finds the
  start-bit edge and samples mid-bit (UARTs oversample 16×); clocks only need
  to agree to a few percent since drift resets every start bit. The classic
  rate ladder (110, 300, 1200, ... 9600, ... 115200) is crystal-divisor
  heritage — integer divisions of 1.8432 MHz.
- **Start bit**: the mark→space drop that *is* the synchronization event.
- **Data bits**: 5 (Baudot heritage) through 8. 7 was common in the ASCII+
  parity era; 8 is the modern default.
- **Parity**: one optional check bit. *Even* = parity bit set so the count of
  1s (data+parity) is even; *odd* = odd; *mark/space* = stuck at 1/0
  (archaic). Detects single-bit errors, corrects nothing, and can't detect
  two flipped bits — vestigial today, since real protocols checksum at a
  higher layer. Hence the N in 8N1.
- **Stop bits**: guaranteed mark time between characters — a minimum gap
  before the next start bit. The 1.5 and 2 options are mechanical archaeology:
  teletype receivers needed the extra fraction of a bit for cams and clutches
  to reset (ASR-33s ran 2 stop bits at 110 baud). Electronics need only 1;
  more is just margin. (RFCOMM offers 1 and 1.5 only, so a request for 2 gets
  translated — see the Linux rfcomm driver.)

## Flow control: three generations of "stop sending"

The receiver's buffer is finite; the sender must be stoppable. Three
mechanisms, in historical layers:

1. **Hardware (RTS/CTS, the RTR reading)** — out-of-band, per-character
   granularity: deassert RTS and a compliant sender stops within a character
   or two. Robust with binary data, needs the two extra wires. Termios:
   `crtscts`. Some printer-era gear did the same trick on the DTR/DSR pair
   instead ("DTR handshaking").
2. **Software (XON/XOFF, a.k.a. DC1/DC3, a.k.a. Ctrl-Q/Ctrl-S)** — in-band
   control bytes on a 3-wire link. Frees the wires but steals two byte values
   (raw binary containing 0x13 stalls the link) and can wedge: a lost XON, or
   a human's stray Ctrl-S, freezes the stream until XON arrives — the ancient
   "my terminal is frozen" failure, still alive in every tty today. RFCOMM's
   RPN even carries *which characters* are XON/XOFF, because V.24-era gear
   let you change them.
3. **Credit-based (the modern era)** — the transport itself accounts for
   receiver buffer space (RFCOMM credits, USB CDC, TCP windows). Where a
   serial link is *emulated* over one of these, flow control is structural
   and the RS-232-style settings are carried as decoration: negotiated,
   stored, and ignored. This is why "hardware flow control over Bluetooth" is
   a dead letter while the line *states* (DTR/RTS as signals) still work.

## The one-table summary

| Knob | Governs | Modern default | Why it exists |
|---|---|---|---|
| baud | bit clock both ends assume | 115200 (or 9600 for lazy gear) | no clock wire |
| data bits | payload size per frame | 8 | Baudot→ASCII history |
| parity | 1-bit error detection | none | pre-checksum error handling |
| stop bits | inter-character gap | 1 | teletype mechanics |
| flow control | "stop sending" mechanism | none or RTS/CTS | finite buffers |
| DTR/DSR (RTC) | session presence | asserted while port open | terminal⇄modem lifecycle |
| RTS/CTS (RTR) | receive readiness | asserted (or flow-controlled) | half-duplex turnaround, repurposed |
| DCD / RI | call state | unused | there is no phone call anymore |

The compressed history of the whole interface: a 1960s terminal-to-modem
control panel, whose data framing outlived its electrical layer, whose
control lines outlived the telephone network they described, and whose knobs
now mostly configure emulations of emulations — but every field in an RFCOMM
RPN frame, every member of Bluedroid's `tPORT_STATE`, and every argument to
`stty` is still describing that teletype.

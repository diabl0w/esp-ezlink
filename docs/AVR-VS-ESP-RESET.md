# avrdude vs esptool: DTR/RTS, reset, and bootloader entry

Why this doc lives here: ezlink emulates a serial adapter's control lines over
RFCOMM (DTR/RTS arrive as MSC signals — RTC/RTR — and get mirrored to target
GPIOs). Everything below about what the *wired* tools expect therefore applies
one-for-one to what this bridge must reproduce at the far end.

## The core contrast

|                        | AVR / Atmel (avrdude)             | ESP8266/ESP32 (esptool)                  |
|------------------------|-----------------------------------|------------------------------------------|
| Lines used             | one (DTR, sometimes RTS)          | two, coordinated (DTR + RTS)             |
| Signal semantics       | **edge** (cap-differentiated)     | **levels at a precise instant**          |
| Reset wiring           | line → 100 nF cap → RESET         | two-transistor circuit → EN + GPIO0      |
| Bootloader location    | flash (Optiboot) — can be missing | mask ROM — always present                |
| Bootloader entry       | runs after *every* reset, ~1 s window for sync, then jumps to app | only if GPIO0 sampled LOW at the rising edge of EN |
| Timing tolerance       | loose (any reset works)           | tight (strap must be right at release)   |
| Tool behavior          | pulse the line(s) at open, send STK500 sync (`0x30 0x20`) | choreographed multi-step DTR/RTS dance   |

**AVR:** the adapter passes raw DTR; the *target board* (e.g. Pro Mini) has the
100 nF cap from its DTR/GRN pin to RESET. The cap differentiates the falling
edge into a brief reset pulse — which is why a host that then holds DTR
asserted forever doesn't hold the chip in reset, and why opening a serial
monitor resets an Arduino (the famous annoyance). Contract: any reset works,
bootloader is opt-out (times out into the app).

**ESP:** the ROM loader is entered only if GPIO0 is LOW at the moment EN
rises — a level sampled at an instant. That inherently needs two independent
signals, choreographed. Contract: bootloader is opt-in via strap, timing is
precise, but the loader can never be missing (mask ROM).

Polarity note for both: on TTL-level adapters, "asserted" = pin at 0 V.
pyserial `setDTR(True)` = asserted = LOW.

## esptool's classic reset sequence

Verbatim from `~/ESP/toolchains/esp8266/tools/esptool/esptool.py`
(`_connect_attempt`):

```python
self._setDTR(False)  # IO0=HIGH
self._setRTS(True)   # EN=LOW, chip in reset
time.sleep(0.1)
self._setDTR(True)   # IO0=LOW
self._setRTS(False)  # EN=HIGH, chip out of reset
time.sleep(0.05)
self._setDTR(False)  # IO0=HIGH, done
```

Mapping (NodeMCU convention, what Espressif docs and esptool assume):
**DTR → GPIO0, RTS → EN**. Phases: enter reset with GPIO0 high (RTS alone),
then swap to DTR alone so GPIO0 is low as EN releases, then let go.

The invariant — the ONLY thing the silicon cares about — is *GPIO0's level at
the rising edge of EN*. The manual method (hold BOOT, tap RESET) satisfies it
directly. esptool's stranger order exists because of the adapter circuit:

## The two-transistor (NodeMCU) circuit

Two NPNs cross-coupled between DTR/RTS and EN/GPIO0:

| DTR      | RTS      | EN  | GPIO0 |
|----------|----------|-----|-------|
| deassert | deassert | 1   | 1     |
| deassert | assert   | **0** | 1   |
| assert   | deassert | 1   | **0** |
| assert   | assert   | 1   | 1  ← "touch nothing" |

The both-asserted = do-nothing row is the point: every terminal program
asserts DTR+RTS on open; wired raw, that would hold the chip in reset (or drop
it into the bootloader) on every monitor session. The circuit spends that
input combination on "idle" — and the price is that the adapter **cannot
express "hold GPIO0 low while entering reset."** Hence the phased dance.

Consequences worth knowing:

- The comment `setDTR(True)  # IO0=LOW` is aspirational: RTS is still asserted
  on that line, so the circuit is momentarily in the both-asserted state —
  IO0 stays HIGH and **EN has already started rising**. IO0 only truly drops
  one call later (`setRTS(False)`).
- What makes the written order come true electrically is the RC on EN
  (typically 10 k pull-up + ~1 µF): EN rises slowly enough that the second USB
  command lands first. Boards that skimp on the EN cap have flaky auto-reset —
  see the `esp32r0_delay` workaround comment in esptool itself ("the most
  common auto reset circuit ... if the EN pin does not have enough
  capacitance").
- esptool v4+ adds `UnixTightReset`: DTR and RTS flipped **atomically** in one
  `TIOCMSET` ioctl, eliminating the glitch window — the closest a two-wire
  adapter gets to a thumb on the BOOT button.
- Buttons (and raw jumper-wire DTR/RTS with no transistors) bypass all of
  this and drive the pins directly. Raw both-asserted genuinely holds
  EN+GPIO0 low and works *better* than the dance — at the cost of the
  terminal-reset annoyance returning. The chip itself is happy with EN low +
  GPIO0 low simultaneously; only the adapter circuit can't produce it.

## Adapter AVR/ESP jumpers

USB-TTL boards with an AVR/ESP jumper are selecting which translation DTR/RTS
get:

- **AVR position:** raw passthrough ("a regular CP2102") — DTR straight out;
  the reset *pulse* is manufactured by the cap on the target board. RTS unused.
- **ESP position:** the two-transistor network driving EN + GPIO0.

Vendor blurbs sometimes describe the ESP position with the pin roles swapped
(e.g. "reset on DTR, GPIO0 on RTS"). The standard is DTR→GPIO0, RTS→EN; the
transistor cross-coupling makes "which pin carries which" inherently muddy in
prose, and stock esptool's sequence only works with the standard mapping.
Empirical test: if auto-reset flashing works without holding a button, the
board follows the convention regardless of what the listing says.

## The same accident, outside microcontrollers

Repurposing handshake lines as commands has bitten before, with the same fix.
APC UPSes used "simple signaling" on their DB9 port: not a data conversation
at all, but individual pins with hardwired meanings — the UPS raised one pin
for "on battery," another for "battery low," and treated sustained voltage on
one *input* pin as the command **"kill output power."**

The trap: an RS-232 host drives its control lines (DTR/RTS) to the asserted
voltage as a routine part of opening the port — the normal "I'm here / free to
send" announcement, exactly the both-asserted-at-open behavior terminal
programs show. Connect host and UPS with a **straight-through cable** and that
routine announcement lands on the kill-power input: merely opening the port
(or a getty probing for a login terminal) could cut power to everything on
the UPS.

APC's fix wasn't firmware — it was the proprietary "smart cable"
(940-xxxx series), which physically reroutes which host pins reach which UPS
pins, so a host in its default asserted state touches nothing dangerous. A
pin-remapping widget that makes command-bearing pins safe from a host's
default line behavior: exactly the AVR/ESP jumper, twenty years earlier.

## avrdude extras

- avrdude's `arduino`/`wiring` programmer types just pulse DTR/RTS around
  port-open and send the STK500v1 sync (`0x30 0x20`) — the same bytes ezlink's
  STK sub-mode sniffs for its reset pulse.
- avrdude can also use the handshake lines as raw bit-banged ISP signals
  (`dasa` etc.: RESET=RTS, SCK=DTR, MOSI=TXD, MISO=CTS) — a third, unrelated
  use of the same pins, no bootloader involved at all.
- A sloppy reset has no failure mode on AVR, which is why avrdude never needed
  the atomic-ioctl workarounds esptool carries (Windows usbser.sys ordering,
  `TIOCMSET`, EN-cap races).

## Where the circuit came from

The specific two-transistor circuit comes from the **NodeMCU devkit** — the
open-source ESP8266 board from ~2014–15, whose hardware was designed by Huang
Rui (GitHub: *vowstar*). That board had exactly the problem above: terminal
programs assert DTR and RTS together on open, and raw wiring would have held
the chip in permanent reset — so the NodeMCU schematic spent the both-asserted
state on "do nothing."

What made it *the* standard rather than one board's trick is the chain that
followed: Espressif adopted the same circuit into its own reference designs
(ESP32 DevKitC and successors carry it unchanged), esptool's classic reset
sequence was written to choreograph around it, and every WeMos/DOIT/AliExpress
clone copied the schematic because that's what esptool expects. No standards
document anywhere — it's a de facto standard enforced by tool compatibility,
which is why USB-TTL boards still ship an AVR/ESP jumper for it.

And the lineage runs deeper on both sides: the "reset the MCU from a serial
handshake line" idea entered the hobby world with the **Arduino Diecimila**
(2007), which added the DTR-through-100nF auto-reset so users could stop
pressing the button before every upload — one line, edge-triggered, the AVR
half of the jumper. And using DTR to physically whack the far-end device is
older still: dropping DTR to force a Hayes modem to hang up was standard
practice in the 1980s. The NodeMCU circuit is that old idea, patched for a
chip that needed two coordinated lines and an ecosystem of terminal programs
that couldn't keep their hands off both.

Sources:
- [ESP32 forum: "Auto program Boot Flasher is still mysterious!"](https://www.esp32.com/viewtopic.php?t=5731)
- [esp8266.com: "Why does NodeMCU devkit require connections to RTS, DTR?"](https://www.esp8266.com/viewtopic.php?f=13&t=4034)
- [A Beginner's Guide to the ESP8266 — Uploading](https://tttapa.github.io/ESP8266/Chap06%20-%20Uploading.html)

## ezlink relevance

Over Bluetooth these lines arrive as RFCOMM MSC signals (RTC ≈ DTR/DSR,
RTR ≈ RTS/CTS, both in every MSC frame, fully independent). The patched stack
surfaces both via `ESP_SPP_MODEM_STATUS_EVT` (`dtr`/`rts` fields). Mirroring
DTR alone covers the AVR-style single-line reset; reproducing esptool's full
dance for an ESP *target* additionally needs RTS mirrored to a boot-strap
GPIO — and since the bridge drives target pins directly (no transistor
circuit in the way), it can do better than the dance: hold the strap low,
pulse reset, timing races eliminated by construction.

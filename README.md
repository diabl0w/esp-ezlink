# esp-ezlink

Wireless ESP32 TTL bridge supporting:

- Bluetooth Classic SPP
- TCP RFC2217

Inspired by Adafruit Bluefruit EZ-Link.  
Requires original ESP32 (BT Classic), not -C/-S derivatives (BLE).

## Module map

| file | owns |
|---|---|
| `config.*`  | pins, polarity flags, constants, NVS settings, `LOGT()` |
| `target.*`  | UART2 + mirrored DTR/RTS; baud/framing/purge; single pin-write path |
| `session.*` | ownership (first-wins), byte accounting, the target→client pump |
| `spp.*`     | Bluetooth SPP transport; RPN + MSC events |
| `atcmd.*`   | in-band `AT+UART` / `AT+DTR` for hosts without RPN + MSC |
| `rfc2217.*` | Telnet COM-Port-Control transport |
| `web.*`     | WiFi (STA, AP fallback) + `/` config form + `/status` JSON |

Session lifecycle:

- `sessionClaim()` resets the target to defaults (defBaud, 8N1, lines
  deasserted, RX flushed)
- `sessionRelease()` parks both control lines deasserted (a no-edge state for
  the reset cap) and logs a traffic summary

## Build

Makefile based on [makeEspArduino](https://github.com/plerup/makeEspArduino).  
Requires the **patched Bluetooth stack** (in `bt-patch/`):

```sh
./bt-patch/rebuild.sh patched
make
make UPLOAD_PORT=/dev/ttyUSB0 upload
```

## Use

See [docs/USAGE.md](docs/USAGE.md).

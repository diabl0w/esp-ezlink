# Bluetooth (SPP)

## Initial Connection

```sh
bluetoothctl --timeout 12 scan on
bluetoothctl pair  24:6F:28:B4:A4:E6
bluetoothctl trust 24:6F:28:B4:A4:E6
```

(Optional) Get the channel number with `sdptool browse <MAC>`.

Bind a device node:

```sh
rfcomm bind 0 24:6F:28:B4:A4:E6 1
```

- `0` = `/dev/rfcomm<VAL>`
- `24:6F:28:B4:A4:E6` = MAC
- `1` = channel (1 is the typical value)

`rfcomm bind` does **not** connect — rfcomm dials when the device is *opened*
and hangs up when it is closed. `rfcomm` (no args) lists bindings and shows
`closed` / `connected`.

## Port settings

```sh
stty -F /dev/rfcomm0 115200 cs8 -cstopb -parenb
# or simply
stty -F /dev/rfcomm0 115200
```

- Baud reaches the bridge as an RFCOMM **RPN** frame, and the kernel only
  sends one when termios (`tcsetattr()`) changes.

Hayes AT command `AT+UART=115200,0,0` can be used when:

- Your host doesn't properly support RPN frames
- Rates above 230400 cannot be expressed in RPN at all

DTR/RTS reach the bridge as RFCOMM **MSC** frames, which the kernel sends when a
program changes the lines. Android apps can't send those, so there is a command
for them too:

```
AT+DTR=<dtr>,<rts>      0 or 1 each, 1 = asserted; ends with a newline
```

- Both lines change at the same moment, so an ESP target can be put in its
  bootloader with `AT+DTR=0,1`, `AT+DTR=1,0`, `AT+DTR=0,0`.
- Commands take effect in order with the data around them: bytes sent earlier
  leave the UART first.
- The bridge swallows commands. Anything that isn't exactly a command passes
  through unchanged.
- A repeated MSC frame doesn't undo `AT+DTR`; a changed one does.

A serial **break** arrives in MSC frames too: a frame with a break length holds the
target's RX low for that long (up to 3 s), and one without it ends the break early.
Bytes sent during a break wait until it's over. Linux's `rfcomm` has no way to send
one, so from Linux use WiFi.

To hold a port open *without* resetting the target on every open:

```sh
stty -F /dev/rfcomm0 -hupcl   # keep DTR asserted across closes
```

## Talking to it

Opening the port establishes the connection and asserts DTR **and** RTS —
that is standard tty behavior.

```sh
cat /dev/rfcomm0 &  # read back to terminal
cat > /dev/rfcomm0  # write to device (Ctrl + D to exit)
kill %1             # close the connection
```

Send a file / capture output:

```sh
cat firmware.txt > /dev/rfcomm0
timeout 10 cat /dev/rfcomm0 > captured.log
timeout 5  cat /dev/rfcomm0 | xxd | head      # binary-safe view
```

---

# WiFi (RFC 2217 over TCP)

pyserial (`pip install pyserial`) speaks RFC 2217 natively. It plays the same
role here that the rfcomm kernel driver plays for Bluetooth: it does the
protocol handshake, turns port settings into control frames, and escapes the
data stream — so the socket behaves like a normal serial port.

## Initial Connection

Interactive terminal (Ctrl+] to quit):

```sh
python -m serial.tools.miniterm rfc2217://192.168.1.50:2217 115200
```

Scripted:

```python
import serial
s = serial.serial_for_url("rfc2217://192.168.1.50:2217", baudrate=115200, timeout=2)
```

- On connect the bridge sends three telnet option triplets (`IAC WILL
  COM-PORT-CONTROL`, `IAC WILL BINARY`, `IAC DO BINARY`); pyserial consumes
  and answers them. (On a raw TCP socket they'd show up as ~9 bytes of junk.)

## Port settings

```python
s.baudrate = 57600
s.parity   = serial.PARITY_NONE     # or PARITY_ODD / PARITY_EVEN
s.stopbits = serial.STOPBITS_ONE
s.bytesize = serial.EIGHTBITS

s.dtr = True                # reset pin LOW on typical ESP auto-reset wiring
s.rts = True
s.send_break(0.25)          # hold the target's RX low; or s.break_condition = True/False
s.reset_input_buffer()      # purge the bridge's rx buffer
```

- Each assignment goes over the wire as an RFC 2217 control frame:
  `IAC SB 44 <cmd> <payload> IAC SE`. Baud is cmd 01 with 4 bytes big-endian
  (115200 = `00 01 C2 00`); parity/stop bits are cmds 03/04; DTR/RTS and
  break are cmd 05.
- The bridge acknowledges each frame with the same shape, cmd+100.
- Same idea as the Bluetooth side, where a termios change becomes an RPN frame
  — here the "termios" is the pyserial object's properties.

## Talking to it

```python
s.write(b"hello over wifi\r\n")
print(s.read(64))
```

Send a file / capture output:

```python
with open("firmware.txt", "rb") as f:
    s.write(f.read())
with open("captured.log", "wb") as f:
    f.write(s.read(4096))
s.close()
```

- Byte `0xFF` is the telnet escape (IAC) and must be doubled on the wire in
  both directions. pyserial does this transparently, so binary data is safe.

---

# Troubleshooting

The ESP32 keeps its Bluetooth link keys in NVS, so *any reflash that erases
NVS forgets your pairing* — while your host still presents the old key.
Authentication fails below RFCOMM, so the firmware never sees a connection.
Fix on the host:

```sh
bluetoothctl remove 24:6F:28:B4:A4:E6      # drop the stale bond
bluetoothctl --timeout 10 scan on          # rediscover
# then just open /dev/rfcomm0 again
```

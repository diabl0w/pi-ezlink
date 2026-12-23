# pi-ezlink

Wireless TTL serial bridge for the Waveshare RP2350B-Plus-W (RP2350B + Raspberry
Pi RM2 radio), supporting:

- Bluetooth Classic SPP
- TCP RFC2217

Inspired by Adafruit Bluefruit EZ-Link. The ESP32 version is
[esp-ezlink](https://github.com/diabl0w/esp-ezlink).

## Wiring

| signal | GPIO | header pin |
|---|---|---|
| target RX (our TX) | 4 | 6 |
| target TX (our RX) | 5 | 7 |
| GND | | 8 |
| DTR | 6 | 9 |
| RTS | 7 | 10 |

All signals are 3.3 V. DTR and RTS are active low, like on a USB adapter.

## Build

Uses the [arduino-pico](https://github.com/earlephilhower/arduino-pico) core,
without the Arduino IDE. Needs git, python3, patch and GNU make:

```sh
make setup     # once: core + compiler (about 2 GB), into ~/arduino-pico
make           # -> /tmp/pi-ezlink/pi-ezlink.uf2
make test      # Bluetooth and command tests, on the PC (needs gcc and g++)
```

## Flash

Hold BOOT while plugging in USB, then copy the `.uf2` to the drive that appears
or run `make upload`. The log is on the USB serial port.

## First start

Without saved WiFi settings, the board opens its own network: `pi-ezlink-Setup`,
password `ezlink1234`. Join it and open <http://192.168.4.1/> to set the WiFi
network, Bluetooth name, TCP port and default baud rate. Bluetooth works without
any of this.

See [docs/USAGE.md](docs/USAGE.md) for connecting over Bluetooth and WiFi.

## Module map

| file | owns |
|---|---|
| `config.*`  | pins, polarity flags, constants, flash settings, `LOGT()` |
| `target.*`  | target UART + mirrored DTR/RTS; baud/framing/purge; single pin-write path |
| `session.*` | ownership (first-wins), byte accounting, the target→client pump |
| `spp.*`     | Bluetooth SPP transport (BTstack); RPN + MSC events |
| `rfcomm.patch` | two changes to BTstack's RFCOMM: break, and parity changes from Linux |
| `atcmd.*`   | in-band `AT+UART` / `AT+DTR` for hosts without RPN + MSC |
| `rfc2217.*` | Telnet COM-Port-Control transport |
| `web.*`     | WiFi (STA, AP fallback) + `/` config form + `/status` JSON |

Session lifecycle:

- `sessionClaim()` resets the target to defaults (defBaud, 8N1, lines
  deasserted, RX flushed)
- `sessionRelease()` parks both control lines deasserted (a no-edge state for
  the reset cap) and logs a traffic summary

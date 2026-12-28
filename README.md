# pi-ezlink

A Bluetooth Classic, WiFi and USB serial bridge for RP2350 boards with a CYW43439
wireless chip.

- Bluetooth: SPP
- WiFi: RFC 2217 over TCP
- USB: an ordinary USB serial adapter (CDC ACM)

Inspired by Adafruit Bluefruit EZ-Link. The ESP32 version is
[esp-ezlink](https://github.com/diabl0w/esp-ezlink).

## Boards

| board | `BOARD=` |
|---|---|
| Waveshare RP2350B-Plus-W | `rp2350b-plus-w` (default) |
| Raspberry Pi Pico 2 W | `pico2w` |

Both build, but neither has been tested on hardware yet. To add a board, give it a
block at the top of the [Makefile](Makefile).

## Wiring

| signal | GPIO | header pin |
|---|---|---|
| target RX (our TX) | 4 | 6 |
| target TX (our RX) | 5 | 7 |
| GND | | 8 |
| DTR | 6 | 9 |
| RTS | 7 | 10 |

The header pins are the same on both boards. All signals are 3.3 V. DTR and RTS
are active low, like on a USB adapter.

## Build

Uses the [arduino-pico](https://github.com/earlephilhower/arduino-pico) core,
without the Arduino IDE. Needs git, python3, patch and GNU make:

```sh
make setup          # once: core + compiler (about 2 GB), into ~/arduino-pico
make                # -> /tmp/pi-ezlink/rp2350b-plus-w/pi-ezlink-rp2350b-plus-w.uf2
make BOARD=pico2w   # -> /tmp/pi-ezlink/pico2w/pi-ezlink-pico2w.uf2
make test           # Bluetooth, USB and command tests, on the PC (needs gcc and g++)
```

## Flash

Hold BOOT (BOOTSEL on the Pico 2 W) while plugging in USB, then copy the `.uf2` to
the drive that appears or run `make upload` with the same `BOARD=`.

The board shows up as two USB serial ports. The first is the target, the second is
the log. Opening and closing the log's port at 1200 baud also starts BOOT mode.

## First start

Without saved WiFi settings, the board opens its own network: `pi-ezlink-Setup`,
password `ezlink1234`. Join it and open <http://192.168.4.1/> to set the WiFi
network, Bluetooth name, TCP port and default baud rate. Bluetooth and USB work
without any of this.

Once it's on your network, the page is at <http://pi-ezlink.local/>. If your device
can't open that name, the log repeats the address in its status line: when you open
the log, and then at least once a minute.

See [docs/USAGE.md](docs/USAGE.md) for connecting over Bluetooth, WiFi and USB.

## Module map

| file | owns |
|---|---|
| `config.*`  | pins, polarity flags, constants, flash settings, `LOGT()` |
| `target.*`  | target UART + mirrored DTR/RTS; baud/framing/purge; single pin-write path |
| `session.*` | ownership (the newest Bluetooth or WiFi client, otherwise USB; a USB transfer isn't interrupted), byte accounting, the target→client pump |
| `spp.*`     | Bluetooth SPP transport (BTstack); RPN + MSC events |
| `rfcomm.patch` | two changes to BTstack's RFCOMM: break, and parity changes from Linux |
| `usb_target.cpp` | USB transport: the target's port |
| `usb_ports.cpp` | both USB ports' descriptors, and the log's port (replaces the core's `SerialUSB.cpp`) |
| `atcmd.*`   | in-band `AT+UART` / `AT+DTR` for hosts without RPN + MSC |
| `rfc2217.*` | Telnet COM-Port-Control transport |
| `web.*`     | WiFi (STA, AP fallback) + `pi-ezlink.local` + `/` config form + `/status` JSON |

Session lifecycle:

- `sessionClaim()` resets the target to defaults (defBaud, 8N1, lines
  deasserted, RX flushed)
- `sessionRelease()` parks both control lines deasserted (a no-edge state for
  the reset cap) and logs a traffic summary

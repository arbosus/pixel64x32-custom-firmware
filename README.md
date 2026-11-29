# Pixel64x32 custom firmware

Open firmware for the **GeekMagic Pixel64x32** (8" 64x32 HUB75 stock/crypto ticker).
The vendor repo (github.com/GeekMagicClock/pixel64x32) ships binaries only; this project
is a from-scratch PlatformIO build using hardware details recovered from those binaries.

## Hardware (recovered from stock V1.0.11 – V1.0.19)

| Item | Value |
|---|---|
| MCU | ESP32 (classic), 8 MB flash, DIO 80 MHz, no usable PSRAM |
| Vendor toolchain | PlatformIO, `adafruit_feather_esp32_v2`, Arduino-ESP32 / IDF 4.4.6 |
| Panel | 64x32, 1/16 scan HUB75 (no E line) |
| Stock OTA | web page at `http://<device-ip>/update` |

HUB75 pins (identical in every stock release, see `include/board.h`):

| R1 | G1 | B1 | R2 | G2 | B2 | A | B | C | D | E | LAT | OE | CLK |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 25 | 26 | 27 | 14 | 12 | 13 | 23 | 19 | 5 | 17 | – | 4 | 15 | 16 |

Button: GPIO32 (module pad 8), shorts to GND when pressed. The `probe` build can confirm it.

`scripts/find_hub75_pins.py <firmware.bin>` re-runs the pin-table search on any future stock release.

## Features

- Two modes: **Clock only** (large, centered) and **Lines**
- Lines mode: 1, 2 or 4 lines, each with its own colour. Each line is either
  text (centred if it fits, otherwise scrolls on its own) or a **clock**.
  1 or 2 lines = 16 px text (about 5 chars per line), 4 lines = 8 px text (about 10 chars per line).
- Clock options: POSIX time zone, 12/24 h, **show seconds**.
  At 16 px, `HH:MM:SS` is too wide for 64 px, so seconds are drawn small next to large `HH:MM`.
  Without seconds the colon blinks.
- Wi-Fi setup portal (AP `Pixel64x32-Setup`, via WiFiManager)
- Web UI at `/`, JSON/HTTP API, e.g.
  `GET /api?mode=1&lines=2&l1=BTC%2097k&c1=ffa500&l2=ETH%203.4k&c2=00ffff`
  (`mode`=0 clock only, 1 lines; `lines`=1|2|4; `l1`..`l4` text; `c1`..`c4` hex colour;
  `k1`..`k4`=1/0 make a line a clock; `sec`=1/0 seconds; `brt`; `text=` is an alias for `l1`)
  e.g. clock on top, text below: `/api?mode=1&lines=2&k1=1&sec=1&l2=Hello`
- Web OTA at `/update` (same path as stock, so you can flash the vendor .bin back)
- `git describe` version embedded and shown on boot

## Build

```bash
pip install platformio
git clone <this repo> && cd pixel64x32-fw
pio run                 # -> .pio/build/pixel64x32/firmware.bin
pio run -e probe        # button-finder build
```

## Flash (no case opening)

1. Before flashing, save the matching stock .bin from the vendor repo so you can go back.
2. Open `http://<device-ip>/update` on the stock firmware, choose `.pio/build/pixel64x32/firmware.bin`, then press Update.
3. The panel shows `CUSTOM FW <version>`, then starts the AP `Pixel64x32-Setup`. Join it and enter your Wi-Fi.
4. The IP is shown on the panel. Open it for settings. Later updates and reverting to stock both go through `/update`.

USB flashing (`pio run -t upload`) needs the USB-C port to have a USB-serial bridge. That hasn't been confirmed for this board.

## Finding the button GPIO

Flash the `probe` build, then press the button. The panel shows e.g. `GPIO 32=0`.
Put that number in `platformio.ini` (`-DBUTTON_PIN=32`), then rebuild the normal env.
With a button set: click = next mode, long press = screen off/on, hold at boot = Wi-Fi re-setup.

## Troubleshooting

- **Black or garbled panel:** uncomment `-DPANEL_DRIVER=FM6126A` (or try `ICN2038S`, `FM6124`).
- **Ghosting / shifted pixels:** in `displayInit()` try `mx.clkphase = false;` or `mx.i2sspeed = HUB75_I2S_CFG::HZ_10M;`.
- **Bricked by a bad build:** if `/update` is unreachable, you need serial access (TX/RX/GPIO0 pads on the board) and `esptool.py write_flash 0x10000 firmware.bin`.

Flash at your own risk.

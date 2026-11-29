# Pixel64x32 custom firmware

Open firmware for the **GeekMagic Pixel64x32** (8" 64x32 HUB75 stock/crypto ticker).
The vendor repo (github.com/GeekMagicClock/pixel64x32) ships binaries only; this project
is a from-scratch PlatformIO build using hardware details recovered from those binaries.

**[Complete guide: setup, every option, Home Assistant examples →](docs/GUIDE.md)**

**Download:** ready-built `.bin` files are on the [Releases](../../releases) page. Flash one at `http://<panel-ip>/update`; no build tools needed.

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
- Lines mode: 1-4 lines, each with its own colour. Each line is **Text**
  (centred if it fits, otherwise scrolls on its own) or **Clock**.

  | Lines | Sizes | Chars per line |
  |---|---|---|
  | 1 | 16 px, vertically centred | ~5 |
  | 2 | 12 px + 12 px | ~10 |
  | 3 | 12 px + 8 px + 8 px | ~10 |
  | 4 | 8 px x 4 | ~10 |

  16 and 8 px use the Adafruit GFX built-in font; 12 px uses u8g2 `6x13B` (bold).
- Clock options: POSIX time zone, 12/24 h, **show seconds**.
  24 h: `09:05`; 12 h: `9:05 PM` (no leading zero).
  At 16 px the full text doesn't fit in 64 px, so large `H:MM` gets a small column
  on the right: AM/PM on top, seconds below. Without seconds the colon blinks.
- **Timers:** any line shows a countdown while a timer is sent to it over the API
  (e.g. Home Assistant Alexa timers, `docs/home-assistant.yaml`), then goes back
  to its text or clock. It shows `Pasta 4:32` (just the time at 16 px), turns red
  for the last 10 s and blinks `DONE` for 10 s at zero. Timers live in RAM, not flash.
- Wi-Fi setup portal (AP `Pixel64x32-Setup`, via WiFiManager)
- Web UI at `/`, JSON/HTTP API, e.g.
  `GET /api?mode=1&lines=2&l1=BTC%2097k&c1=ffa500&l2=ETH%203.4k&c2=00ffff`
  (`mode`=0 clock only, 1 lines; `lines`=1-4; `l1`..`l4` text; `c1`..`c4` hex colour;
  `y1`..`y4` line type 0=text 1=clock (`k1`..`k4`=1/0 still work); `sec`=1/0 seconds; `brt`;
  timers: `t1`..`t4` Unix end time (0 clears) or `r1`..`r4` seconds remaining, `n1`..`n4` label;
  flashing: `f1`..`f4` = 1 flash until stopped, 0 stop, N flash for N seconds (not saved);
  `fp1`..`fp4` = flash speed, ms per on/off step (50-5000, default 500);
  alerts (temporary, the line's own content comes back after): `alert` text, `aline` 1-4 (default 1),
  `acolor` hex (default ff0000), `adur` seconds (0/omitted = until cleared), `aflash` ms per step
  (0/omitted = steady), `aclear` = line number or `all`;
  `text=` is an alias for `l1`)
  e.g. 5-minute timer on line 2: `/api?r2=300&n2=Tea`;
  fast red alert on line 2 for 30 s: `/api?alert=Door%20open&aline=2&adur=30&aflash=150`
  e.g. clock on top, text below: `/api?mode=1&lines=2&y1=1&y2=0&sec=1`
- **MQTT**: the same commands as `/api`, published to `<base>/cmd`; state JSON on `<base>/state`, `online`/`offline` on `<base>/status` (set the broker on the settings page; see the guide)
- **Home Assistant MQTT discovery**: shows up as a device with Screen (light), Mode, Lines, Line 1-4 text and type, Show seconds, 12-hour, Restart and IP entities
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

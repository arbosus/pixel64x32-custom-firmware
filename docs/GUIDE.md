# Pixel64x32 Custom Firmware — Complete Guide

For firmware v0.8.1.

- [Overview](#overview)
- [Building and flashing](#building-and-flashing)
- [First setup, settings page and button](#first-setup-settings-page-and-button)
- [Modes and line layouts](#modes-and-line-layouts)
- [Clock options](#clock-options)
- [HTTP API reference](#http-api-reference)
- [Timers and flashing](#timers-and-flashing)
- [Alerts](#alerts)
- [MQTT](#mqtt)
- [Home Assistant](#home-assistant)
- [Troubleshooting and limits](#troubleshooting-and-limits)

## Overview

This firmware turns the GeekMagic Pixel64x32 into a display you control yourself. It shows a clock and 1–4 lines of text, counts down timers, shows alerts, and takes every setting from a simple URL, so Home Assistant or any script can drive it.

Everything in this guide is controlled one of three ways:

- **The settings page** at `http://<panel-ip>/`, for everyday settings.
- **The HTTP API** at `http://<panel-ip>/api?...`, for anything, from a browser, a script or Home Assistant.
- **MQTT**, with the same commands as the HTTP API, through your broker.
- **The button**, for switching mode and turning the screen on or off.

| Item | Value |
| --- | --- |
| Chip | ESP32 (classic), 8 MB flash, no usable PSRAM |
| Panel | 64 × 32 LEDs, HUB75, 1/16 scan |
| Panel pins | R1 25, G1 26, B1 27, R2 14, G2 12, B2 13, A 23, B 19, C 5, D 17, LAT 4, OE 15, CLK 16 |
| Button | GPIO32 (module pad 8), shorts to ground when pressed |
| Source | PlatformIO project, this repo |

The pin table was recovered from GeekMagic's stock firmware, where it's identical in every release from V1.0.11 to V1.0.19.

## Building and flashing

You can skip building: download the ready-made `.bin` from this repo's **Releases** page and go straight to *Flash it* below. To build it yourself, use PlatformIO. Either way you upload it from a browser, with no cable or case opening.

**Build on Windows (PowerShell):**

```powershell
pip install platformio          # once
cd pixel64x32-custom-firmware
pio run                         # normal firmware
pio run -e probe                # button-finder build
```

If `pio` isn't recognized, use `python -m platformio run` instead. The result is `.pio\build\pixel64x32\firmware.bin` (probe build: `.pio\build\probe\firmware.bin`). In VS Code with the PlatformIO extension, the ✓ button in the status bar does the same. On Linux and macOS the commands are the same, with `/` in the paths.

**Flash it:**

1. Open `http://<panel-ip>/update`. This works on both the stock and the custom firmware.
2. Choose the `.bin` file and click **Update**. The panel shows `FIRMWARE UPDATING..`, then restarts.

**Version number:** the panel shows `git describe` at boot. Commit and tag after changes (`git commit -am "..."`, `git tag v0.7.1`); otherwise it shows the last tag plus `-dirty`.

**Going back to stock:** upload GeekMagic's `.bin` from [their GitHub repo](https://github.com/GeekMagicClock/pixel64x32) through the same `/update` page. If a bad build ever kills `/update`, recovery means serial access to the board and `esptool.py write_flash 0x10000 firmware.bin`.

## First setup, settings page and button

On first boot the panel creates its own Wi-Fi network for setup; after that, everything is on its settings page.

**Wi-Fi setup:**

1. The panel shows `CUSTOM FW <version>`, then `Join WiFi`.
2. Join the network **Pixel64x32-Setup** from a phone or PC. A setup page opens; if not, browse to `192.168.4.1`.
3. Pick your network and enter the password. The panel restarts, joins, and shows its IP for 2.5 s.
4. The setup network closes after 5 minutes if unused, then the panel retries.

Give the panel a fixed address with a DHCP reservation in your router; the firmware itself always uses DHCP.

**Settings page** (`http://<panel-ip>/`):

| Field | What it does |
| --- | --- |
| Mode | **Clock only** (one large clock) or **Lines** (1–4 lines) |
| Lines | 1, 2, 3 or 4 |
| Line 1–4 | Text, color, and type (Text or Clock) per line; text is greyed out for Clock lines |
| Brightness | 0–255 |
| Clock-only color | Color of the clock in Clock only mode |
| POSIX TZ | Time zone, e.g. `EST5EDT,M3.2.0,M11.1.0` (US Eastern, the default) |
| 12-hour | 12-hour clock with AM/PM |
| Show seconds | Adds seconds to every clock |

The page also links to **Firmware update** (`/update`), **Reboot** (`/reboot`) and **Reset WiFi** (`/wifireset`, which clears Wi-Fi and reopens the setup network).

**Button (GPIO32):**

| Action | Result |
| --- | --- |
| Click | Switches between Clock only and Lines |
| Hold about 1 s | Screen off / on |
| Hold while plugging in | Clears Wi-Fi and reopens the setup network |

If your unit's button doesn't respond, flash the probe build and press the button: the panel shows which GPIO changed.

## Modes and line layouts

The panel has two modes: **Clock only** shows one large centered clock; **Lines** splits the panel into 1–4 lines, each with its own content, color and type.

| Lines | Text sizes (top to bottom) | Row tops (px) | Characters per line |
| --- | --- | --- | --- |
| 1 | 16 px, centered vertically | 9 | about 5 |
| 2 | 12 px + 12 px | 2, 18 | about 10 |
| 3 | 12 px + 8 px + 8 px | 1, 14, 23 | about 10 |
| 4 | 8 px × 4 | 0, 8, 16, 24 | about 10 |

- **Fonts:** 8 px and 16 px use the panel library's built-in font (16 px is it at double size). 12 px uses the bold u8g2 `6x13B` font.
- **Fitting and scrolling:** text that fits is centered and stays still. Text that's too long scrolls right to left, each line on its own.
- **Line types:** **Text** shows the line's text; **Clock** shows the time in that line's size and color. Any line also shows a countdown while a timer is sent to it, or an alert, then goes back to its text or clock.
- **Hidden lines:** text for lines beyond the current line count is kept but not shown.
- **Symbols:** the 12 px font can draw Latin-1 symbols such as °; the 8 px and 16 px font can't. Use plain letters (`71F`) when a line may change size.

**Examples:**

- Clock on top, weather below: 2 lines, line 1 Clock, line 2 Text.
- Clock, weather, indoor temperature: 3 lines, line 1 Clock (12 px), lines 2 and 3 Text (8 px).

## Clock options

The clock gets its time from the internet (pool.ntp.org) and follows your time zone. Three settings apply to every clock on the panel: 12/24-hour, seconds, and the time zone.

| Size | 24-hour | 24-hour + seconds | 12-hour | 12-hour + seconds |
| --- | --- | --- | --- | --- |
| 8 px / 12 px | `09:05` | `09:05:30` | `9:05 PM` | `9:05:30 PM` (`12:34:56PM` at 10 o'clock and later) |
| 16 px | `09:05` | large `09:05`, small seconds at right | large `9:05`, small `PM` at right | large `9:05`, small `PM` above small seconds |

- **24-hour** keeps the leading zero; **12-hour** drops it and adds AM/PM.
- **Blinking colon:** without seconds, the colon blinks once a second.
- **16 px layout:** the full text doesn't fit in 64 px at 16 px, so the hour and minutes stay large with a narrow colon, and AM/PM and seconds go in a small column on the right. With a one-digit hour the clock is centered.
- **Before the time syncs** a clock line shows `sync...`.

**Time zone** uses a POSIX TZ string:

| Zone | TZ string |
| --- | --- |
| US Eastern | `EST5EDT,M3.2.0,M11.1.0` |
| US Central | `CST6CDT,M3.2.0,M11.1.0` |
| US Mountain | `MST7MDT,M3.2.0,M11.1.0` |
| US Pacific | `PST8PDT,M3.2.0,M11.1.0` |
| UTC | `UTC0` |

## HTTP API reference

Every change is a GET to `http://<panel-ip>/api?` with any mix of the parameters below, joined with `&`. The panel applies them at once and replies with its state as JSON. Only the parameters you send change.

| Parameter | Values | Effect | Saved |
| --- | --- | --- | --- |
| `mode` | 0, 1 | 0 = Clock only, 1 = Lines | Yes |
| `lines` | 1–4 | Number of lines | Yes |
| `l1`…`l4` | text | Text for that line (`text=` is the same as `l1`) | Yes |
| `c1`…`c4` | hex `rrggbb`, no `#` | Line color | Yes |
| `y1`…`y4` | 0, 1 | Line type: 0 = Text, 1 = Clock (`k1`…`k4` = 1/0 also work) | Yes |
| `sec` | 0, 1 | Show seconds on every clock | Yes |
| `brt` | 0–255 | Brightness | Yes |
| `h12` | 0, 1 | 12-hour clock | Yes |
| `screen` | 0, 1 | Screen off / on (brightness is kept) | No |
| `reboot` | 1 | Restarts the panel | — |
| `t1`…`t4` | Unix time (s) | Timer end time; 0 clears | No |
| `r1`…`r4` | seconds | Timer by time remaining; 0 clears | No |
| `n1`…`n4` | text | Timer label | No |
| `f1`…`f4` | 0, 1, N | Flash: 1 = until stopped, 0 = stop, N = for N seconds | No |
| `fp1`…`fp4` | 50–5000 | Flash speed, ms per on and per off step (default 500) | No |
| `alert`, `aline`, `acolor`, `adur`, `aflash`, `aclear` | see [Alerts](#alerts) | Temporary message on a line | No |

Time zone and the Clock-only color are set on the settings page, not through `/api`. Saved settings survive a restart; timers, flashing and alerts don't, and they don't wear the flash memory.

**Encoding:** spaces and symbols must be URL-encoded (`Door open` → `Door%20open`). Browsers do this for you; in Home Assistant use `| urlencode`.

**Examples:**

| Goal | URL after `/api?` |
| --- | --- |
| Dim | `brt=10` |
| Big clock | `mode=0` |
| Two lines: clock, then text | `mode=1&lines=2&y1=1&y2=0&l2=Hello` |
| Change one line's text | `l2=Hello%20there` |
| Red text on line 3 | `l3=Alert&c3=ff0000` |
| Clear a line | `l2=` |
| Clock with seconds | `sec=1` |
| 5-minute timer on line 2 | `r2=300&n2=Tea` |
| Fast red alert for 30 s | `alert=Door%20open&aline=3&adur=30&aflash=150` |
| Just read the state | *(no parameters)* |

**JSON reply** (shortened to one line of four):

```json
{
  "version": "v0.8.1",
  "mode": 1,
  "lines": 2,
  "seconds": false,
  "hour12": true,
  "screen": true,
  "lines_detail": [
    {"line": 1, "type": "clock", "text": "Hello", "end": 0, "remaining": 0, "label": "", "flash": false, "flash_ms": 500, "alert": false}
  ],
  "brightness": 60,
  "ip": "192.168.1.50",
  "mqtt": true
}
```

`end` and `remaining` describe a running timer; `flash` is `false`, `true` (until stopped) or seconds left; `alert` is `false` or the line's current alert.

**Other pages:** `/` settings, `/update` firmware upload, `/reboot` restart, `/wifireset` clear Wi-Fi.

## Timers and flashing

A timer takes over its line while it runs and the panel counts down by itself; flashing makes any line blink. Both are kept in memory only, so a restart clears them.

### Timers

Send either the end time (`t`) or the seconds left (`r`), plus an optional label (`n`):

| URL after `/api?` | Result |
| --- | --- |
| `r2=300&n2=Tea` | 5-minute timer on line 2, labeled Tea |
| `t2=1795935717&n2=Pasta` | Timer on line 2 ending at that Unix time |
| `t2=0` | Clears the timer on line 2 |

What the line shows:

| State | 8 px / 12 px line | 16 px line |
| --- | --- | --- |
| Running, under 1 h | `Pasta 4:32` (label trimmed to fit, time at right) | `4:32` |
| Running, 1 h or more | `Pasta 1:04:32` | `1h04` |
| Last 10 s | Time turns red | Time turns red |
| Reached zero | Blinks `DONE` in red for 10 s | Same |
| Cleared or done | Back to the line's text or clock | Same |

A 16 px line only fits about 5 characters, so it shows the time alone.

### Flashing

| URL after `/api?` | Result |
| --- | --- |
| `f3=1` | Line 3 flashes until stopped |
| `f3=0` | Stops flashing |
| `f3=30` | Flashes for 30 s, then stops |
| `f3=30&fp3=150` | Fast flash for 30 s |
| `f3=1&fp3=1000` | Slow blink, 1 s on and 1 s off |
| `fp3=300` | Changes the speed of a line already flashing |

- **Speed** (`fp`) is milliseconds per on step and per off step, limited to 50–5000, default 500. It's remembered per line until a restart.
- **Works on any line type:** text, clock, or a running timer.
- **Long text scrolls at half speed** while flashing, since it only moves during the on steps.
- **The text stays** after flashing stops. For a temporary message that hands the line back by itself, use an [alert](#alerts) instead.

## Alerts

An alert is a temporary message that takes over one line, then hands the line back to its normal text, clock or timer. Alerts live in memory only, so they never overwrite the line's saved text or wear the flash.

| Parameter | Values | Default |
| --- | --- | --- |
| `alert` | Alert text (URL-encoded) | required |
| `aline` | Line 1–4 | 1 |
| `acolor` | Hex `rrggbb`, no `#` | `ff0000` (red) |
| `adur` | Seconds to show; `0` = stays until cleared | `0` |
| `aflash` | Flash speed, ms per on and per off step (50–5000); `0` = steady | `0` |
| `aclear` | Line number, or `all`, to end alerts | — |

**Examples:**

| Goal | URL after `/api?` |
| --- | --- |
| Red, fast flash, line 2, ends after 30 s | `alert=Door%20open&aline=2&adur=30&aflash=150` |
| Yellow, steady, line 3, ends after 10 s | `alert=Laundry%20done&aline=3&acolor=ffc000&adur=10` |
| Red, fast flash, stays until cleared | `alert=Players%20Online!&aline=2&aflash=150` |
| End the alert on line 2 | `aclear=2` |
| End every alert | `aclear=all` |

- **Priority:** an alert shows over a running timer, and the timer keeps counting underneath.
- **New alert, same line:** it replaces the old one.
- **Several lines:** each line can hold its own alert at the same time; send one call per line.
- **Long text** scrolls, as normal text does.
- **Hidden lines:** an alert on a line beyond the current line count isn't shown.
- **The JSON** shows each line's alert under `lines_detail` as `alert`, with its text, seconds left (`null` when it stays until cleared) and flash speed.

From Home Assistant, with the general command:

```yaml
- action: rest_command.pixel64x32
  data:
    display: pixeldisplay2
    query: "alert={{ 'Players Online!' | urlencode }}&aline=2&adur=30&aflash=150"
```

## MQTT

MQTT takes exactly the same commands as the URL API: publish the part after `/api?` to the panel's command topic. It's off until you enter a broker on the settings page.

**Settings page (MQTT box):**

| Field | Notes |
| --- | --- |
| Broker host | IP or hostname of your broker; empty = MQTT off |
| Port | Default 1883 |
| User / Password | Leave empty for an open broker. A blank password field keeps the saved one |
| Base topic | Default `pixel64x32/<last 6 hex digits of the MAC>`, e.g. set `pixeldisplay1` |

The box shows the connection status and the exact command topic.

**Topics:**

| Topic | Direction | Payload |
| --- | --- | --- |
| `<base>/cmd` | You publish | Any API query, e.g. `alert=Door%20open&aline=2&adur=30&aflash=150` |
| `<base>/state` | Panel publishes, retained | The same JSON as `/api`, after every command and every 60 s |
| `<base>/status` | Panel publishes, retained | `online`, or `offline` (sent by the broker when the panel drops off) |

**Examples:**

```bash
mosquitto_pub -h 192.168.1.10 -t pixeldisplay1/cmd -m "brt=10"
mosquitto_pub -h 192.168.1.10 -t pixeldisplay1/cmd -m "alert=Players%20Online!&aline=3&adur=30&aflash=150"
mosquitto_sub -h 192.168.1.10 -t "pixeldisplay1/#" -v
```

From Home Assistant:

```yaml
- action: mqtt.publish
  data:
    topic: pixeldisplay1/cmd
    payload: "alert={{ 'Players Online!' | urlencode }}&aline=3&adur=30&aflash=150"
```

From Node-RED: an **mqtt out** node with topic `pixeldisplay1/cmd`, fed a message whose `msg.payload` is the query string.

- **Encoding:** URL-encode text as you would in a URL (`%20` or `+` for spaces).
- **Saving:** the same rules as HTTP. Text and settings are saved to flash; timers, flashing and alerts aren't.
- **Broker down:** the panel retries every 5 s, backing off to once a minute. Each attempt can pause the display for up to about 3 s while it waits for the broker.
- **HTTP still works** alongside MQTT; use either or both.

**Home Assistant discovery:** with Home Assistant's MQTT integration on the same broker, the panel appears by itself under Settings → Devices & services → MQTT, named after its base topic (e.g. `pixeldisplay1`). No YAML is needed.

| Entity | Type | Does |
| --- | --- | --- |
| Screen | Light | On/off and brightness |
| Mode | Select | Clock only / Lines |
| Lines | Number | 1–4 |
| Line 1–4 | Text | The line's text |
| Line 1–4 type | Select | Text / Clock |
| Show seconds | Switch | Seconds on every clock |
| 12-hour clock | Switch | 12-hour with AM/PM |
| Restart | Button | Restarts the panel |
| IP address | Sensor (diagnostic) | The panel's current IP |

Timers, flashing and alerts aren't entities; send them with `mqtt.publish` as above. If you change the base topic, the device is announced again under the new name; delete the old one in Home Assistant.

## Home Assistant

Home Assistant drives the panels through three REST commands. Each command reads the panel's IP from a Text helper, so moving a panel only means editing its helper. The ready-made YAML is in this folder.

### 1. Helpers

Create one Text helper per panel (Settings → Devices & services → Helpers → Create helper → Text):

| Helper | Entity | Value |
| --- | --- | --- |
| pixeldisplay1 | `input_text.pixeldisplay1` | `192.168.1.50` |
| pixeldisplay2 | `input_text.pixeldisplay2` | second panel's IP |

### 2. REST commands

In `configuration.yaml`, then restart Home Assistant once (file: [`home-assistant-rest-commands.yaml`](home-assistant-rest-commands.yaml)):

```yaml
rest_command:
  pixel64x32:
    url: "http://{{ states('input_text.' ~ display) }}/api?{{ query }}"
    method: get
    timeout: 5
  pixel64x32_timer:
    url: "http://{{ states('input_text.' ~ display) }}/api?t{{ line }}={{ end }}&n{{ line }}={{ label | urlencode }}"
    method: get
    timeout: 5
  pixel64x32_text:
    url: "http://{{ states('input_text.' ~ display) }}/api?y{{ line }}=0&l{{ line }}={{ text | urlencode }}&c{{ line }}={{ color }}"
    method: get
    timeout: 5
```

| Command | Takes | Use for |
| --- | --- | --- |
| `pixel64x32` | `display`, `query` | Anything the API supports |
| `pixel64x32_timer` | `display`, `line`, `end`, `label` | Countdown timers |
| `pixel64x32_text` | `display`, `line`, `text`, `color` | Text and color on a line (also sets it to Text) |

### 3. Using them in any automation or script

```yaml
- action: rest_command.pixel64x32
  data:
    display: pixeldisplay1
    query: "brt=10"
```

| Goal | `query:` |
| --- | --- |
| Dim after sunset | `brt=10` |
| Brighten at sunrise | `brt=70` |
| Big clock | `mode=0` |
| Fast red alert on line 3 for 30 s | `alert={{ 'Door open' \| urlencode }}&aline=3&adur=30&aflash=150` |

To send to both panels, repeat the action with `display: pixeldisplay2`, or loop over a list as the automations below do.

### 4. Ready-made automations

Each one has a `pixel_displays:` list near the top naming the panels it sends to, and skips a panel that's offline. Paste each file into a new automation (Edit in YAML).

| Automation | File | Line | Shows | Updates |
| --- | --- | --- | --- | --- |
| Alexa timer | [`home-assistant.yaml`](home-assistant.yaml) | 2 | Soonest Alexa timer, label capitalized, e.g. `Pasta 4:32` | Timer start, change, end; every 5 min |
| Weather | [`home-assistant-weather.yaml`](home-assistant-weather.yaml) | 2 | `Partly cloudy 45F`, colored by condition | Condition or temperature change; hourly |
| Indoor temperature | [`home-assistant-indoor.yaml`](home-assistant-indoor.yaml) | 3 | `Indoor 71F`: reddish orange heating, blue cooling, cream idle | Temperature or HVAC change; hourly |

The timer automation reads `sensor.kitchen_next_timer` and `sensor.living_room_next_timer` (Alexa Media Player). The indoor one reads `climate.thermostat`. Replace these with your own entities. Weather and timers share line 2: the timer takes over while it runs, then the weather returns.

**Saving flash:** text changes are saved to the panel's flash, so these send only on changes and at most hourly. Timers, flashing and alerts aren't saved, so they can update as often as needed.

## Troubleshooting and limits

Most problems are a setting or the network rather than the firmware; the JSON from `/api` (no parameters) is the quickest check.

| Symptom | Likely cause | Fix |
| --- | --- | --- |
| A line doesn't change | Line is a Clock, or beyond the line count | `y2=0` for Text; raise `lines` |
| Timer received but not shown | Old firmware (no `lines_detail` in JSON) | Upload v0.6 or later |
| Strange characters instead of ° | 8 px or 16 px font has no ° | Use a letter, e.g. `71F` |
| Connection refused after a short while | Another device has the same IP | Unplug the panel and ping its IP; if it still answers, find the device in your router's ARP table and your switch's MAC address table |
| `pio` not recognized | PlatformIO not on PATH | `python -m platformio run` |
| MQTT says not connected | Wrong host, port or login, or the broker isn't reachable from the panel's network | Check the MQTT box on the settings page; test with `mosquitto_sub` from another machine |
| Version shows `-dirty` | Uncommitted changes | `git commit -am "..."` and `git tag` |
| Panel black or garbled | Different panel driver chip | In `platformio.ini`, uncomment `-DPANEL_DRIVER=FM6126A` (or try `ICN2038S`, `FM6124`) |
| Ghosting or shifted pixels | Clock timing | In `displayInit()`, try `mx.clkphase = false;` or `mx.i2sspeed = HUB75_I2S_CFG::HZ_10M;` |
| Button does nothing | Button on a different GPIO on your unit | Flash the probe build to find it, then set `BUTTON_PIN` in `platformio.ini` |
| Home Assistant template error | Alexa Media Player format | Use the current `home-assistant.yaml`; it handles both formats |

**Limits:**

- **Flash wear:** line text and settings are written to flash on every change. Fine for updates every few minutes; for second-by-second data, use timers or alerts, which aren't saved.
- **Power:** 5 V USB, roughly 1–2 W with a few lines at brightness 60–70 and several watts at full white. Two AA cells can't run it directly.
- **Network:** the panel always uses DHCP and has no `.local` name; across VLANs, Home Assistant reaches it by the helper IPs.
- **Characters:** 12 px lines fit about 10 characters, 16 px about 5; anything longer scrolls.

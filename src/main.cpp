// Custom firmware for the GeekMagic Pixel64x32.
// Features: NTP clock, scrolling text, HTTP API, web OTA at /update
// (same path as stock, so you can always flash the vendor image back).

#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <Update.h>
#include <Preferences.h>
#include <WiFiManager.h>
#include <ESP32-HUB75-MatrixPanel-I2S-DMA.h>
#include <U8g2_for_Adafruit_GFX.h>
#include <PubSubClient.h>
#include <map>
#include <time.h>
#include "board.h"

static MatrixPanel_I2S_DMA *dma = nullptr;
static U8G2_FOR_ADAFRUIT_GFX u8f;            // 12 px font renderer on top of the panel
static WebServer server(80);
static Preferences prefs;

// Command arguments come from an HTTP request or an MQTT message. Both use the
// same names (query-string style), so every option works the same over either.
// MQTT client (defined here so the settings page can show its state)
static WiFiClient mqttNet;
static PubSubClient mqtt(mqttNet);
static String   mqBase;                 // base topic in use
static uint32_t mqLastTry = 0, mqLastState = 0, mqRetryMs = 5000;
static String macSuffix();
static void mqttSetup();
static void mqttPublishState();

static std::map<String, String> *mqttArgs = nullptr;   // set while handling an MQTT command
static bool argHas(const String &k) { return mqttArgs ? mqttArgs->count(k) > 0 : server.hasArg(k); }
static String argGet(const String &k) {
  if (mqttArgs) { auto it = mqttArgs->find(k); return it == mqttArgs->end() ? String() : it->second; }
  return server.arg(k);
}

// "Clock + line 1" from v0.1/v0.2 is gone: set line 1 to Clock in Lines mode instead.
enum Mode : uint8_t { MODE_CLOCK = 0, MODE_LINES = 1, MODE_COUNT };
enum LineType : uint8_t { LT_TEXT = 0, LT_CLOCK = 1, LT_TIMER = 2, LT_COUNT };   // LT_TIMER (v0.5) now behaves as text

struct Settings {
  uint8_t brightness = 60;
  uint8_t mode = MODE_LINES;
  bool    hour12 = false;
  bool    seconds = false;
  uint16_t color = 0;          // filled in at runtime (needs dma for color565)
  String  tz = "EST5EDT,M3.2.0,M11.1.0";
  uint8_t lines = 2;                         // 1-4 lines
  String  text[4] = {"Hello from custom firmware!", "Line 2", "Line 3", "Line 4"};
  uint8_t lineType[4] = {1, 0, 0, 0};       // LT_TEXT / LT_CLOCK / LT_TIMER per line
  uint16_t lineColor[4] = {0xFFFF, 0x07FF, 0xFFE0, 0xF81F};  // white, cyan, yellow, magenta
  // MQTT (off while host is empty)
  String   mqHost, mqUser, mqPass, mqTopic;     // empty topic = pixel64x32/<last 6 hex of MAC>
  uint16_t mqPort = 1883;
} cfg;

static bool screenOn = true;
static uint32_t rebootAt = 0;          // set by reboot=1

// Countdown timers, one slot per line, pushed by Home Assistant (or anything) via /api.
// Kept in RAM only: after a reboot the next HA update fills them again.
struct LineTimer { time_t end = 0; String label; };
static LineTimer timers[4];
// Flashing lines (RAM only): 0 = off, FLASH_FOREVER = until turned off, else millis() deadline.
static const uint32_t FLASH_FOREVER = 0xFFFFFFFF;
static uint32_t flashUntil[4] = {0, 0, 0, 0};
static uint16_t flashMs[4] = {500, 500, 500, 500};   // length of each on and off step

// Alerts (RAM only): temporary text that takes over a line, then hands it back.
struct LineAlert {
  bool     active = false;
  String   text;
  uint16_t color = 0xF800;      // red
  uint32_t until = 0;           // millis() deadline; 0 = stays until cleared
  uint16_t flashMs = 0;         // ms per on/off step; 0 = steady
  int16_t  scrollX = PANEL_W;
};
static LineAlert alerts[4];

static const int TIMER_DONE_HOLD = 10;     // blink DONE for 10 s after expiry, then clear
static int16_t scrollX[4] = {PANEL_W, PANEL_W, PANEL_W, PANEL_W};
static void resetScroll() { for (auto &x : scrollX) x = PANEL_W; }
static uint8_t validLines(int n) { return n < 1 ? 1 : (n > 4 ? 4 : n); }

// ---------------------------------------------------------------- settings
static void loadSettings() {
  prefs.begin("pix", true);
  cfg.brightness = prefs.getUChar("brt", cfg.brightness);
  cfg.mode       = prefs.getUChar("mode", cfg.mode) % MODE_COUNT;
  cfg.hour12     = prefs.getBool("h12", cfg.hour12);
  cfg.color      = prefs.getUShort("col", 0xFFE0);
  cfg.tz         = prefs.getString("tz", cfg.tz);
  cfg.lines      = validLines(prefs.getUChar("nl", cfg.lines));
  cfg.text[0]    = prefs.getString("txt", cfg.text[0]);   // key kept from v0.1.x
  for (int i = 1; i < 4; i++) cfg.text[i] = prefs.getString(("txt" + String(i)).c_str(), cfg.text[i]);
  for (int i = 0; i < 4; i++) cfg.lineColor[i] = prefs.getUShort(("lc" + String(i)).c_str(), cfg.lineColor[i]);
  for (int i = 0; i < 4; i++) {
    String n = String(i);
    if (prefs.isKey(("lt" + n).c_str())) cfg.lineType[i] = prefs.getUChar(("lt" + n).c_str()) % LT_COUNT;
    else if (prefs.isKey(("lk" + n).c_str())) cfg.lineType[i] = prefs.getBool(("lk" + n).c_str()) ? LT_CLOCK : LT_TEXT;  // v0.3 setting
  }
  cfg.seconds    = prefs.getBool("sec", cfg.seconds);
  cfg.mqHost     = prefs.getString("mqh", "");
  cfg.mqPort     = prefs.getUShort("mqp", 1883);
  cfg.mqUser     = prefs.getString("mqu", "");
  cfg.mqPass     = prefs.getString("mqw", "");
  cfg.mqTopic    = prefs.getString("mqt", "");
  prefs.end();
}

static void saveSettings() {
  prefs.begin("pix", false);
  prefs.putUChar("brt", cfg.brightness);
  prefs.putUChar("mode", cfg.mode);
  prefs.putBool("h12", cfg.hour12);
  prefs.putUShort("col", cfg.color);
  prefs.putString("tz", cfg.tz);
  prefs.putUChar("nl", cfg.lines);
  prefs.putString("txt", cfg.text[0]);
  for (int i = 1; i < 4; i++) prefs.putString(("txt" + String(i)).c_str(), cfg.text[i]);
  for (int i = 0; i < 4; i++) prefs.putUShort(("lc" + String(i)).c_str(), cfg.lineColor[i]);
  for (int i = 0; i < 4; i++) prefs.putUChar(("lt" + String(i)).c_str(), cfg.lineType[i]);
  prefs.putBool("sec", cfg.seconds);
  prefs.putString("mqh", cfg.mqHost);
  prefs.putUShort("mqp", cfg.mqPort);
  prefs.putString("mqu", cfg.mqUser);
  prefs.putString("mqw", cfg.mqPass);
  prefs.putString("mqt", cfg.mqTopic);
  prefs.end();
}

// ---------------------------------------------------------------- display
static void displayInit() {
  HUB75_I2S_CFG::i2s_pins pins = {PIN_R1, PIN_G1, PIN_B1, PIN_R2, PIN_G2, PIN_B2,
                                  PIN_A,  PIN_B,  PIN_C,  PIN_D,  PIN_E,
                                  PIN_LAT, PIN_OE, PIN_CLK};
  HUB75_I2S_CFG mx(PANEL_W, PANEL_H, PANEL_CHAIN, pins);
#ifdef PANEL_DRIVER
  mx.driver = HUB75_I2S_CFG::PANEL_DRIVER;
#endif
  dma = new MatrixPanel_I2S_DMA(mx);
  dma->begin();
  u8f.begin(*dma);
  u8f.setFont(u8g2_font_6x13B_tf);
  u8f.setFontMode(1);          // transparent background
  u8f.setFontDirection(0);
  dma->setBrightness8(cfg.brightness);
  dma->setTextWrap(false);
  dma->clearScreen();
}

// Boot/status screens: a title row plus a value, centered; defined after the text helpers below.
static void showStatus(const char *title, const char *value = nullptr, uint16_t c = 0x07FF);

// ---------------------------------------------------------------- button probe
#ifdef PROBE_BUTTON
// Free GPIOs not used by HUB75 / flash. 34-39 are input-only, no pull-ups.
static const int8_t candidates[] = {0, 2, 18, 21, 22, 32, 33, 34, 35, 36, 39};
static uint8_t baseline[sizeof(candidates)];

static void probeSetup() {
  for (size_t i = 0; i < sizeof(candidates); i++) {
    int p = candidates[i];
    pinMode(p, p >= 34 ? INPUT : INPUT_PULLUP);
  }
  delay(50);
  for (size_t i = 0; i < sizeof(candidates); i++) baseline[i] = digitalRead(candidates[i]);
  showStatus("BTN PROBE", "press btn", 0xFFE0);
}

static void probeLoop() {
  static uint32_t lastHit = 0;
  for (size_t i = 0; i < sizeof(candidates); i++) {
    int v = digitalRead(candidates[i]);
    if (v != baseline[i]) {
      char buf[16];
      snprintf(buf, sizeof(buf), "GPIO %d=%d", candidates[i], v);
      showStatus("BUTTON:", buf, 0x07E0);
      Serial.printf("[probe] GPIO%d changed to %d\n", candidates[i], v);
      lastHit = millis();
    }
  }
  if (lastHit && millis() - lastHit > 4000) { showStatus("BTN PROBE", "press btn", 0xFFE0); lastHit = 0; }
}
#endif

// ---------------------------------------------------------------- button
#if BUTTON_PIN >= 0
static void buttonLoop() {
  static bool last = true;
  static uint32_t downAt = 0;
  static bool longFired = false;
  bool now = digitalRead(BUTTON_PIN);      // active low
  if (last && !now) { downAt = millis(); longFired = false; }
  if (!now && !longFired && millis() - downAt > 1200) {
    longFired = true;
    screenOn = !screenOn;
    dma->setBrightness8(screenOn ? cfg.brightness : 0);
    mqttPublishState();
  }
  if (!last && now && !longFired && millis() - downAt > 30) {
    if (!screenOn) { screenOn = true; dma->setBrightness8(cfg.brightness); }
    else { cfg.mode = (cfg.mode + 1) % MODE_COUNT; saveSettings(); resetScroll(); }
    mqttPublishState();
  }
  last = now;
}
#endif

// ---------------------------------------------------------------- rendering
// Three text sizes. `y` is always the top of the row.
//   F8 : Adafruit GFX built-in 5x7 font, size 1  - 8 px row, 6 px/char, ~10 chars
//   F12: u8g2 6x13B (bold), cap 9, 10 above / 2 below baseline - 12 px row, 6 px/char, ~10 chars
//   F16: Adafruit GFX built-in font, size 2 - 16 px row (14 px glyphs), 12 px/char, ~5 chars
enum FontSz : uint8_t { F8, F12, F16 };
static const int F12_ASCENT = 10;        // baseline offset from row top for 6x13B

static int textWidth(const char *s, FontSz f) {
  if (f == F12) return u8f.getUTF8Width(s);
  int size = (f == F16) ? 2 : 1;
  return strlen(s) * 6 * size - size;   // no trailing gap after the last glyph
}

static void drawText(int x, int y, const char *s, FontSz f, uint16_t color) {
  if (f == F12) {
    u8f.setForegroundColor(color);
    u8f.drawUTF8(x, y + F12_ASCENT, s);
    return;
  }
  dma->setTextSize(f == F16 ? 2 : 1);
  dma->setTextColor(color);
  dma->setCursor(x, y);
  dma->print(s);
}

static void drawCentered(int y, const char *s, FontSz f, uint16_t color) {
  drawText((PANEL_W - textWidth(s, f)) / 2, y, s, f, color);
}

// Up to 3 centered rows of the 8 px font (10 characters each) at y = 2, 12, 22.
static void showRows(const char *r1, const char *r2, const char *r3, uint16_t c) {
  dma->clearScreen();
  const char *rows[3] = {r1, r2, r3};
  for (int i = 0; i < 3; i++) if (rows[i] && *rows[i]) drawCentered(2 + i * 10, rows[i], F8, c);
}

// A value too long for one row (an IP, a version, the setup network name) goes on
// two rows, split after the last '.' or before the last '-' that fits:
//   "192.168.60.21" -> "192.168." / "60.21"     "v0.8.0-dirty" -> "v0.8.0" / "-dirty"
static void showStatus(const char *title, const char *value, uint16_t c) {
  const int maxc = PANEL_W / 6;                        // 10 characters per row
  if (!value || !*value) { showRows(title, nullptr, nullptr, c); return; }
  String v = value;
  if ((int)v.length() <= maxc) { showRows(title, v.c_str(), nullptr, c); return; }
  int cut = -1;
  for (int i = maxc; i > 0; i--) {
    if (v[i - 1] == '.') { cut = i; break; }           // keep the dot on the first row
    if (i < (int)v.length() && v[i] == '-') { cut = i; break; }   // dash starts the second row
  }
  if (cut <= 0) cut = maxc;
  String a = v.substring(0, cut), b = v.substring(cut);
  if ((int)b.length() > maxc) b = b.substring(0, maxc);
  showRows(title, a.c_str(), b.c_str(), c);
}

// Clock in a row. 24 h shows a leading zero ("09:05"); 12 h doesn't ("9:05 PM").
//   F8 / F12: "HH:MM[:SS]" or "H:MM[:SS] PM", centered. If the 12 h text with
//             seconds is too wide (e.g. "12:34:56 PM"), the space is dropped.
//   F16: 24 h without seconds: "HH:MM" centered (59 px).
//        Otherwise large H:MM with a narrow colon, plus a small column on the
//        right: AM/PM on top, seconds on the bottom (63 px with 2-digit hours,
//        centered when the hour has one digit).
// Without seconds the colon blinks once a second.
static void drawClock(int y, FontSz f, uint16_t color) {
  struct tm t;
  if (!getLocalTime(&t, 0)) {
    drawCentered(y + (f == F16 ? 4 : (f == F12 ? 2 : 0)), "sync...", F8, color);
    return;
  }
  int h = t.tm_hour;
  const char *ampm = (h < 12) ? "AM" : "PM";
  if (cfg.hour12) { h %= 12; if (!h) h = 12; }
  bool colon = cfg.seconds || (t.tm_sec % 2) == 0;
  char buf[16];

  if (f == F16 && (cfg.seconds || cfg.hour12)) {
    char hb[3], mb[3], sb[3];
    snprintf(hb, sizeof(hb), cfg.hour12 ? "%d" : "%02d", h);
    snprintf(mb, sizeof(mb), "%02d", t.tm_min);
    snprintf(sb, sizeof(sb), "%02d", t.tm_sec);
    int nh = strlen(hb);
    int x = (nh == 1) ? 6 : 0;                 // 51 px wide with one hour digit
    for (int k = 0; k < nh; k++, x += 12) dma->drawChar(x, y, hb[k], color, color, 2);
    int cx = x - 1;                            // narrow colon, 2 px
    if (colon) { dma->fillRect(cx, y + 3, 2, 2, color); dma->fillRect(cx, y + 9, 2, 2, color); }
    x = cx + 4;
    for (int k = 0; k < 2; k++, x += 12) dma->drawChar(x, y, mb[k], color, color, 2);
    int sx = x + 1;                            // small column: 2 chars, 11 px
    if (cfg.hour12) {
      dma->drawChar(sx, y, ampm[0], color, color, 1);
      dma->drawChar(sx + 6, y, ampm[1], color, color, 1);
    }
    if (cfg.seconds) {
      dma->drawChar(sx, y + 7, sb[0], color, color, 1);
      dma->drawChar(sx + 6, y + 7, sb[1], color, color, 1);
    }
    return;
  }

  const char *hf = cfg.hour12 ? "%d" : "%02d";
  int n = snprintf(buf, sizeof(buf), hf, h);
  if (f != F16 && cfg.seconds) snprintf(buf + n, sizeof(buf) - n, ":%02d:%02d", t.tm_min, t.tm_sec);
  else snprintf(buf + n, sizeof(buf) - n, colon ? ":%02d" : " %02d", t.tm_min);
  if (cfg.hour12) {
    char withSpace[20];
    snprintf(withSpace, sizeof(withSpace), "%s %s", buf, ampm);
    if (textWidth(withSpace, f) <= PANEL_W) { drawCentered(y, withSpace, f, color); return; }
    strncat(buf, ampm, sizeof(buf) - strlen(buf) - 1);
  }
  drawCentered(y, buf, f, color);
}

// Plain text for line i. Centered if it fits, otherwise scrolls on its own.
// Text in a row: centered if it fits, otherwise scrolls using sx as its position.
static void drawFitOrScroll(const char *s, int y, FontSz f, uint16_t color, int16_t &sx) {
  if (!*s) return;
  int w = textWidth(s, f);
  if (w <= PANEL_W) { drawCentered(y, s, f, color); return; }
  drawText(sx, y, s, f, color);
  if (--sx < -w) sx = PANEL_W;
}

static void drawTextLine(int i, int y, FontSz f) {
  drawFitOrScroll(cfg.text[i].c_str(), y, f, cfg.lineColor[i], scrollX[i]);
}

// Countdown for line i:  "<label> M:SS"  (label trimmed to fit, time right-aligned).
//   >= 1 h  -> "H:MM:SS" (8/12 px) or "1h04" (16 px)
//   <= 10 s -> red
//   expired -> blinking "DONE", cleared after TIMER_DONE_HOLD or when HA clears it
// 16 px rows only fit ~5 chars, so they show the time alone.
static void drawTimerLine(int i, int y, FontSz f) {
  LineTimer &tm = timers[i];
  if (!tm.end) return;
  time_t now = time(nullptr);
  if (now < 1600000000) { drawCentered(y, "sync...", f == F16 ? F8 : f, cfg.lineColor[i]); return; }
  long rem = (long)(tm.end - now);
  if (rem < -TIMER_DONE_HOLD) { tm.end = 0; tm.label = ""; return; }

  char tbuf[12];
  uint16_t col = cfg.lineColor[i];
  if (rem <= 0) {
    if (now % 2) return;                                     // blink
    strcpy(tbuf, "DONE");
    col = dma->color565(255, 0, 0);
  } else {
    long h = rem / 3600, m = (rem / 60) % 60, sec = rem % 60;
    if (h && f == F16)  snprintf(tbuf, sizeof(tbuf), "%ldh%02ld", h, m);
    else if (h)         snprintf(tbuf, sizeof(tbuf), "%ld:%02ld:%02ld", h, m, sec);
    else                snprintf(tbuf, sizeof(tbuf), "%ld:%02ld", m, sec);
    if (rem <= 10) col = dma->color565(255, 0, 0);
  }

  int tw = textWidth(tbuf, f);
  if (f == F16 || !tm.label.length()) { drawCentered(y, tbuf, f, col); return; }

  // label on the left, trimmed until it fits beside the time with a 4 px gap
  String lbl = tm.label;
  int room = PANEL_W - tw - 4;
  while (lbl.length() && textWidth(lbl.c_str(), f) > room) lbl.remove(lbl.length() - 1);
  if (lbl.length()) drawText(0, y, lbl.c_str(), f, cfg.lineColor[i]);
  drawText(PANEL_W - tw, y, tbuf, f, col);
}

// A running timer takes over its line, whatever the line's type; when it ends
// (or is cleared) the line goes back to its text or clock.
static void drawLine(int i, int y, FontSz f) {
  if (flashUntil[i]) {                                   // flashMs on / flashMs off
    if (flashUntil[i] != FLASH_FOREVER && (int32_t)(millis() - flashUntil[i]) >= 0) flashUntil[i] = 0;
    else if ((millis() / flashMs[i]) & 1) return;
  }
  LineAlert &al = alerts[i];
  if (al.active && al.until && (int32_t)(millis() - al.until) >= 0) al.active = false;   // expired
  if (al.active) {
    if (al.flashMs && (millis() / al.flashMs) & 1) return;
    drawFitOrScroll(al.text.c_str(), y, f, al.color, al.scrollX);
    return;
  }
  if (timers[i].end) { drawTimerLine(i, y, f); if (timers[i].end) return; }
  if (cfg.lineType[i] == LT_CLOCK) drawClock(y, f, cfg.lineColor[i]);
  else drawTextLine(i, y, f);
}

// Layouts on the 64x32 panel (row tops):
//   1 line : 16 px, vertically centered           y = 9            (glyphs 9..22)
//   2 lines: 12 px, each centered in its half     y = 2, 18
//   3 lines: 12 px + 8 px + 8 px                  y = 1, 14, 23
//   4 lines: 8 px each                            y = 0, 8, 16, 24
static void drawLines() {
  switch (cfg.lines) {
    case 1: drawLine(0, 9, F16); break;
    case 2: drawLine(0, 2, F12); drawLine(1, 18, F12); break;
    case 3: drawLine(0, 1, F12); drawLine(1, 14, F8); drawLine(2, 23, F8); break;
    default: for (int i = 0; i < 4; i++) drawLine(i, i * 8, F8); break;
  }
}

static void render() {
  static uint32_t last = 0;
  uint32_t interval = (cfg.mode == MODE_CLOCK) ? 250 : 35;
  if (millis() - last < interval) return;
  last = millis();
  if (!screenOn) return;
  dma->clearScreen();   // single-buffered; fine for 64x32 text
  switch (cfg.mode) {
    case MODE_CLOCK: drawClock(9, F16, cfg.color); break;   // full-screen clock, centered
    case MODE_LINES: drawLines(); break;
  }
}

// ---------------------------------------------------------------- web
static const char INDEX_HTML[] PROGMEM = R"HTML(<!doctype html><html><head><meta name=viewport content="width=device-width">
<title>Pixel64x32</title><style>body{font-family:sans-serif;max-width:420px;margin:2em auto}input,select{width:100%;padding:6px;margin:4px 0 12px}</style></head><body>
<h2>Pixel64x32 custom</h2><p>Version: %VER%</p>
<form action=/save method=post>
Mode<select name=mode id=mode><option value=0>Clock only</option><option value=1>Lines</option></select>
Lines<select name=lines id=lines onchange=sh()><option value=1>1</option><option value=2>2</option><option value=3>3</option><option value=4>4</option></select>
%LINES%
<p style=font-size:.85em;color:#666>Any line shows a countdown while a timer is sent to it (e.g. from Home Assistant), then returns to its text or clock.</p>
Brightness (0-255)<input type=number name=brt min=0 max=255 value=%BRT%>
Clock-only color<input type=color name=col value="%COL%">
POSIX TZ<input name=tz value="%TZ%">
<label><input type=checkbox name=h12 style=width:auto %H12%> 12-hour</label><br>
<label><input type=checkbox name=sec style=width:auto %SEC%> Show seconds</label><br><br>
<fieldset><legend>MQTT (leave host empty to turn off)</legend>
Broker host<input name=mqh value="%MQH%" placeholder="e.g. 192.168.1.10">
Port<input type=number name=mqp value=%MQP%>
User<input name=mqu value="%MQU%" autocomplete=off>
Password<input type=password name=mqw placeholder="%MQW%" autocomplete=new-password>
Base topic<input name=mqt value="%MQT%" placeholder="%MQTD%">
<small>Status: %MQS%. Commands go to <b>%MQB%/cmd</b>, state on %MQB%/state.</small>
</fieldset><br>
<input type=submit value=Save></form>
<p><a href=/update>Firmware update</a> &middot; <a href=/reboot>Reboot</a> &middot; <a href=/wifireset>Reset WiFi</a></p>
<script>
document.getElementById('mode').value='%MODE%';document.getElementById('lines').value='%NL%';
function sh(){var n=+document.getElementById('lines').value;for(var i=1;i<=4;i++){document.getElementById('r'+i).style.display=i<=n?'':'none';
document.getElementsByName('l'+i)[0].disabled=document.getElementsByName('y'+i)[0].value=='1'}}sh();
</script></body></html>)HTML";

static const char UPDATE_HTML[] PROGMEM = R"HTML(<!doctype html><html><body style="font-family:sans-serif;max-width:420px;margin:2em auto">
<h2>Firmware update</h2><form method=post action=/update enctype=multipart/form-data>
<input type=file name=update accept=.bin><br><br><input type=submit value=Update></form>
<p>Any ESP32 app image works, including the stock GeekMagic .bin.</p></body></html>)HTML";

static String hexColor(uint16_t c) {
  uint8_t r = (c >> 11) << 3, g = ((c >> 5) & 0x3F) << 2, b = (c & 0x1F) << 3;
  char buf[8]; snprintf(buf, sizeof(buf), "#%02x%02x%02x", r, g, b); return buf;
}

static String htmlEscape(const String &s) {
  String o; for (char ch : s) { if (ch == '"') o += "&quot;"; else if (ch == '<') o += "&lt;"; else if (ch == '&') o += "&amp;"; else o += ch; } return o;
}

static void handleRoot() {
  String p = FPSTR(INDEX_HTML);
  p.replace("%VER%", FW_VERSION);
  String rows;
  for (int i = 0; i < 4; i++) {
    String n = String(i + 1);
    rows += "<div id=r" + n + ">Line " + n +
            "<div style=display:flex;gap:6px><input name=l" + n + " value=\"" + htmlEscape(cfg.text[i]) +
            "\"><input type=color name=c" + n + " value=\"" + hexColor(cfg.lineColor[i]) +
            "\" style=width:60px><select name=y" + n + " onchange=sh() style=width:90px>" +
            "<option value=0" + (cfg.lineType[i] == LT_TEXT ? " selected" : "") + ">Text</option>" +
            "<option value=1" + (cfg.lineType[i] == LT_CLOCK ? " selected" : "") + ">Clock</option>" +
            "</select></div></div>";
  }
  p.replace("%LINES%", rows);
  p.replace("%NL%", String(cfg.lines));
  p.replace("%BRT%", String(cfg.brightness));
  p.replace("%COL%", hexColor(cfg.color));
  p.replace("%TZ%", htmlEscape(cfg.tz));
  p.replace("%H12%", cfg.hour12 ? "checked" : "");
  p.replace("%SEC%", cfg.seconds ? "checked" : "");
  p.replace("%MQH%", htmlEscape(cfg.mqHost));
  p.replace("%MQP%", String(cfg.mqPort));
  p.replace("%MQU%", htmlEscape(cfg.mqUser));
  p.replace("%MQW%", cfg.mqPass.length() ? "(unchanged)" : "");
  String defTopic = String("pixel64x32/") + macSuffix();
  p.replace("%MQTD%", defTopic);
  p.replace("%MQT%", htmlEscape(cfg.mqTopic));
  p.replace("%MQS%", !cfg.mqHost.length() ? "off" : (mqtt.connected() ? "connected" : "not connected"));
  p.replace("%MQB%", htmlEscape(mqBase.length() ? mqBase : defTopic));
  p.replace("%MODE%", String(cfg.mode));
  server.send(200, "text/html", p);
}

static void applyTz() { setenv("TZ", cfg.tz.c_str(), 1); tzset(); }

static uint16_t parseColor(const String &s) {      // "#rrggbb" or "rrggbb"
  long v = strtol(s.c_str() + (s.startsWith("#") ? 1 : 0), nullptr, 16);
  return dma->color565((v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF);
}

// Shared by the form and the API: lines=1-4, l1..l4 text, c1..c4 colors,
// y1..y4 line type 0=text 1=clock 2=timer (k1..k4=1/0 still accepted: clock/text),
// sec=0|1 seconds, text= alias for l1.
// HTML forms omit unticked checkboxes, so the form passes fromForm=true and a
// missing sec means "off"; the API only changes what it names.
// Returns true if a saved setting changed.
static bool applyLineArgs(bool fromForm) {
  bool changed = false;
  for (int i = 0; i < 4; i++) {
    String n = String(i + 1);
    if (argHas("y" + n))      { cfg.lineType[i] = argGet("y" + n).toInt() % LT_COUNT; changed = true; }
    else if (argHas("k" + n)) { cfg.lineType[i] = argGet("k" + n).toInt() ? LT_CLOCK : LT_TEXT; changed = true; }
  }
  if (argHas("sec")) { cfg.seconds = fromForm || argGet("sec").toInt() != 0; changed = true; }
  else if (fromForm)        cfg.seconds = false;
  if (argHas("lines")) { cfg.lines = validLines(argGet("lines").toInt()); changed = true; }
  if (argHas("text"))  { cfg.text[0] = argGet("text"); changed = true; }
  for (int i = 0; i < 4; i++) {
    String n = String(i + 1);
    if (argHas("l" + n)) { cfg.text[i] = argGet("l" + n); changed = true; }
    if (argHas("c" + n)) { cfg.lineColor[i] = parseColor(argGet("c" + n)); changed = true; }
  }
  if (changed) resetScroll();
  return changed;
}

static void handleSave() {
  if (argHas("mode")) cfg.mode = argGet("mode").toInt() % MODE_COUNT;
  applyLineArgs(true);
  if (argHas("brt"))  cfg.brightness = constrain(argGet("brt").toInt(), 0, 255);
  if (argHas("tz"))   { cfg.tz = argGet("tz"); applyTz(); }
  if (argHas("col"))  cfg.color = parseColor(argGet("col"));
  cfg.hour12 = argHas("h12");
  bool mqChanged = false;
  if (argHas("mqh") && argGet("mqh") != cfg.mqHost)  { cfg.mqHost = argGet("mqh"); cfg.mqHost.trim(); mqChanged = true; }
  if (argHas("mqp")) { uint16_t p = constrain(argGet("mqp").toInt(), 1, 65535); if (p != cfg.mqPort) { cfg.mqPort = p; mqChanged = true; } }
  if (argHas("mqu") && argGet("mqu") != cfg.mqUser)  { cfg.mqUser = argGet("mqu"); mqChanged = true; }
  if (argHas("mqw") && argGet("mqw").length())       { cfg.mqPass = argGet("mqw"); mqChanged = true; }   // blank = keep
  if (argHas("mqt") && argGet("mqt") != cfg.mqTopic) { cfg.mqTopic = argGet("mqt"); cfg.mqTopic.trim(); mqChanged = true; }
  if (!cfg.mqUser.length()) cfg.mqPass = "";        // clearing the user clears the password too
  if (screenOn) dma->setBrightness8(cfg.brightness);
  saveSettings();
  if (mqChanged) mqttSetup();
  else mqttPublishState();
  server.sendHeader("Location", "/");
  server.send(303);
}

static String jsonEscape(const String &in) {
  String o;
  for (char ch : in) { if (ch == '"' || ch == '\\') o += '\\'; if ((uint8_t)ch >= 0x20) o += ch; }
  return o;
}

// Timer slots (not saved to flash):
//   t1..t4 = Unix time the timer ends (seconds; 0 or empty clears)
//   r1..r4 = alternatively, seconds remaining
//   n1..n4 = label, e.g. "Pasta"
static void applyTimerArgs() {
  for (int i = 0; i < 4; i++) {
    String n = String(i + 1);
    if (argHas("t" + n)) timers[i].end = (time_t)atoll(argGet("t" + n).c_str());
    if (argHas("r" + n)) {
      long r = argGet("r" + n).toInt();
      timers[i].end = r > 0 ? time(nullptr) + r : 0;
    }
    if (argHas("n" + n)) timers[i].label = argGet("n" + n);
    if (!timers[i].end && !argHas("n" + n)) timers[i].label = "";
  }
}

// Flashing (not saved): f1..f4 = 1 flash until turned off, 0 stop, N > 1 flash for N seconds
//                       fp1..fp4 = ms per on/off step, 50-5000 (default 500)
static void applyFlashArgs() {
  for (int i = 0; i < 4; i++) {
    String fp = "fp" + String(i + 1);
    if (argHas(fp)) flashMs[i] = constrain(argGet(fp).toInt(), 50, 5000);
    String k = "f" + String(i + 1);
    if (!argHas(k)) continue;
    long v = argGet(k).toInt();
    if (v <= 0)      flashUntil[i] = 0;
    else if (v == 1) flashUntil[i] = FLASH_FOREVER;
    else { uint32_t d = millis() + (uint32_t)v * 1000UL; flashUntil[i] = (d == 0 || d == FLASH_FOREVER) ? d + 2 : d; }
  }
}

static String alertJson(int i) {
  const LineAlert &a = alerts[i];
  if (!a.active) return "false";
  String j = "{\"text\":\"" + jsonEscape(a.text) + "\",\"remaining\":";
  j += a.until ? String((long)(a.until - millis()) / 1000) : String("null");
  j += ",\"flash_ms\":" + String(a.flashMs) + "}";
  return j;
}

// Alerts (not saved):
//   alert=<text>  aline=1-4 (default 1)  acolor=rrggbb (default ff0000)
//   adur=<seconds> (0 or omitted = stays until cleared)  aflash=<ms per step> (0 or omitted = steady)
//   aclear=<line>|all  ends alerts; the line returns to its text, clock or timer
static void applyAlertArgs() {
  if (argHas("aclear")) {
    String c = argGet("aclear");
    if (c == "all") { for (auto &a : alerts) a.active = false; }
    else { int n = c.toInt(); if (n >= 1 && n <= 4) alerts[n - 1].active = false; }
  }
  if (!argHas("alert")) return;
  int n = argHas("aline") ? argGet("aline").toInt() : 1;
  if (n < 1 || n > 4) return;
  LineAlert &a = alerts[n - 1];
  a.text    = argGet("alert");
  a.color   = argHas("acolor") ? parseColor(argGet("acolor")) : dma->color565(255, 0, 0);
  long dur  = argHas("adur") ? argGet("adur").toInt() : 0;
  a.until   = dur > 0 ? millis() + (uint32_t)dur * 1000UL : 0;
  if (dur > 0 && a.until == 0) a.until = 1;
  long fl   = argHas("aflash") ? argGet("aflash").toInt() : 0;
  a.flashMs = fl > 0 ? constrain(fl, 50, 5000) : 0;
  a.scrollX = PANEL_W;
  a.active  = true;
}

// ---------------------------------------------------------------- MQTT

static String macSuffix() {
  uint8_t m[6]; WiFi.macAddress(m);
  char b[7]; snprintf(b, sizeof(b), "%02x%02x%02x", m[3], m[4], m[5]);
  return b;
}

// Every command (HTTP /api or MQTT <base>/cmd). Returns nothing; saves only what needs saving.
static void applyCommand() {
  applyTimerArgs();
  applyFlashArgs();
  applyAlertArgs();
  bool save = applyLineArgs(false);
  if (argHas("brt"))  { cfg.brightness = constrain(argGet("brt").toInt(), 0, 255); if (screenOn) dma->setBrightness8(cfg.brightness); save = true; }
  if (argHas("mode")) { cfg.mode = argGet("mode").toInt() % MODE_COUNT; save = true; }
  if (argHas("h12"))  { cfg.hour12 = argGet("h12").toInt() != 0; save = true; }
  if (argHas("screen")) {                                  // after brt, so "screen=1&brt=80" uses the new level
    screenOn = argGet("screen").toInt() != 0;
    dma->setBrightness8(screenOn ? cfg.brightness : 0);
  }
  if (argHas("reboot") && argGet("reboot") == "1") rebootAt = millis() + 800;   // after the reply goes out
  if (save) saveSettings();          // timer/flash/alert/screen-only updates don't wear the flash
}

static String stateJson() {
  String tj = "[";
  for (int i = 0; i < 4; i++) {
    long rem = timers[i].end ? (long)(timers[i].end - time(nullptr)) : 0;
    tj += String(i ? "," : "") + "{\"line\":" + String(i + 1) +
          ",\"type\":\"" + (cfg.lineType[i] == LT_CLOCK ? "clock" : "text") +
          "\",\"end\":" + String((long)timers[i].end) + ",\"remaining\":" + String(rem) +
          ",\"text\":\"" + jsonEscape(cfg.text[i]) + "\"" +
          ",\"label\":\"" + jsonEscape(timers[i].label) + "\"" +
          ",\"flash\":" + (flashUntil[i] == 0 ? String("false") : flashUntil[i] == FLASH_FOREVER ? String("true")
                            : String((long)(flashUntil[i] - millis()) / 1000)) +
          ",\"flash_ms\":" + String(flashMs[i]) +
          ",\"alert\":" + alertJson(i) + "}";
  }
  tj += "]";
  return "{\"version\":\"" FW_VERSION "\",\"mode\":" + String(cfg.mode) +
         ",\"lines\":" + String(cfg.lines) + ",\"seconds\":" + String(cfg.seconds ? "true" : "false") +
         ",\"hour12\":" + String(cfg.hour12 ? "true" : "false") + ",\"screen\":" + String(screenOn ? "true" : "false") +
         ",\"lines_detail\":" + tj + ",\"brightness\":" + String(cfg.brightness) +
         ",\"ip\":\"" + WiFi.localIP().toString() + "\"" +
         ",\"mqtt\":" + String(mqtt.connected() ? "true" : "false") + "}";
}

static void mqttPublishState() {
  mqLastState = millis();
  if (mqtt.connected()) mqtt.publish((mqBase + "/state").c_str(), stateJson().c_str(), true);
}

static String urlDecode(const String &in) {
  String o; o.reserve(in.length());
  for (size_t i = 0; i < in.length(); i++) {
    char c = in[i];
    if (c == '+') o += ' ';
    else if (c == '%' && i + 2 < in.length() && isxdigit(in[i + 1]) && isxdigit(in[i + 2])) {
      char h[3] = {in[i + 1], in[i + 2], 0};
      o += (char)strtol(h, nullptr, 16);
      i += 2;
    } else o += c;
  }
  return o;
}

// "alert=Hi%20there&aline=2" -> {alert: "Hi there", aline: "2"}
static void parseQuery(const String &q, std::map<String, String> &out) {
  int start = 0;
  while (start < (int)q.length()) {
    int amp = q.indexOf('&', start);
    if (amp < 0) amp = q.length();
    String pair = q.substring(start, amp);
    int eq = pair.indexOf('=');
    if (pair.length()) {
      if (eq < 0) out[urlDecode(pair)] = "";
      else out[urlDecode(pair.substring(0, eq))] = urlDecode(pair.substring(eq + 1));
    }
    start = amp + 1;
  }
}

static void mqttCallback(char *topic, byte *payload, unsigned int len) {
  String q; q.reserve(len);
  for (unsigned int i = 0; i < len; i++) q += (char)payload[i];
  q.trim();
  if (q.startsWith("?")) q.remove(0, 1);
  std::map<String, String> args;
  parseQuery(q, args);
  mqttArgs = &args;
  applyCommand();
  mqttArgs = nullptr;
  mqttPublishState();
}

static void mqttSetup() {
  mqtt.disconnect();
  if (cfg.mqTopic.length()) mqBase = cfg.mqTopic;
  else mqBase = String("pixel64x32/") + macSuffix();
  while (mqBase.endsWith("/")) mqBase.remove(mqBase.length() - 1);
  mqtt.setServer(cfg.mqHost.c_str(), cfg.mqPort);   // keeps the pointer: cfg.mqHost must not change without calling this again
  mqtt.setCallback(mqttCallback);
  mqtt.setBufferSize(4096);                         // state JSON with 4 long lines + discovery configs
  mqtt.setSocketTimeout(2);
  mqttNet.setTimeout(2);
  mqLastTry = 0;
  mqRetryMs = 5000;
}

// Home Assistant MQTT discovery: one device with its entities, announced (retained)
// on homeassistant/<component>/pixel64x32_<mac>/<object>/config at every connect.
// Every entity commands through <base>/cmd with the same query strings as /api.
static void mqttPublishDiscovery() {
  String node = "pixel64x32_" + macSuffix();
  String devName;
  if (cfg.mqTopic.length()) devName = mqBase.substring(mqBase.lastIndexOf('/') + 1);
  else devName = "Pixel64x32 " + macSuffix();
  String dev = "\"dev\":{\"ids\":[\"" + node + "\"],\"name\":\"" + jsonEscape(devName) +
               "\",\"mdl\":\"Pixel64x32\",\"mf\":\"GeekMagic\",\"sw\":\"" FW_VERSION "\",\"cu\":\"http://" +
               WiFi.localIP().toString() + "/\"}";
  auto pub = [&](const char *comp, const String &obj, const String &body, bool state, bool cmd) {
    String topic = String("homeassistant/") + comp + "/" + node + "/" + obj + "/config";
    String j = "{\"~\":\"" + mqBase + "\",\"uniq_id\":\"" + node + "_" + obj + "\",\"avty_t\":\"~/status\"," + dev;
    if (state) j += ",\"stat_t\":\"~/state\"";
    if (cmd)   j += ",\"cmd_t\":\"~/cmd\"";
    j += "," + body + "}";
    mqtt.publish(topic.c_str(), j.c_str(), true);
    mqtt.loop();
  };

  pub("light", "screen", R"J("name":"Screen","schema":"template","command_on_template":"screen=1{% if brightness is defined %}&brt={{ brightness }}{% endif %}","command_off_template":"screen=0","state_template":"{{ 'on' if value_json.screen else 'off' }}","brightness_template":"{{ value_json.brightness }}")J", true, true);
  pub("select", "mode", R"J("name":"Mode","options":["Clock only","Lines"],"cmd_tpl":"mode={{ 0 if value == 'Clock only' else 1 }}","val_tpl":"{{ 'Clock only' if value_json.mode == 0 else 'Lines' }}")J", true, true);
  pub("number", "lines", R"J("name":"Lines","min":1,"max":4,"step":1,"mode":"box","cmd_tpl":"lines={{ value | int }}","val_tpl":"{{ value_json.lines }}")J", true, true);
  for (int i = 1; i <= 4; i++) {
    String n = String(i), k = String(i - 1);
    pub("text", "line" + n, "\"name\":\"Line " + n + "\",\"max\":255,\"cmd_tpl\":\"l" + n +
        "={{ value | urlencode }}\",\"val_tpl\":\"{{ value_json.lines_detail[" + k + "].text }}\"", true, true);
    pub("select", "line" + n + "_type", "\"name\":\"Line " + n + " type\",\"options\":[\"Text\",\"Clock\"],\"cmd_tpl\":\"y" + n +
        "={{ 1 if value == 'Clock' else 0 }}\",\"val_tpl\":\"{{ 'Clock' if value_json.lines_detail[" + k +
        "].type == 'clock' else 'Text' }}\"", true, true);
  }
  pub("switch", "seconds", R"J("name":"Show seconds","pl_on":"sec=1","pl_off":"sec=0","stat_on":"ON","stat_off":"OFF","val_tpl":"{{ 'ON' if value_json.seconds else 'OFF' }}")J", true, true);
  pub("switch", "hour12", R"J("name":"12-hour clock","pl_on":"h12=1","pl_off":"h12=0","stat_on":"ON","stat_off":"OFF","val_tpl":"{{ 'ON' if value_json.hour12 else 'OFF' }}")J", true, true);
  pub("button", "restart", R"J("name":"Restart","pl_prs":"reboot=1","dev_cla":"restart","ent_cat":"config")J", false, true);
  pub("sensor", "ip", R"J("name":"IP address","val_tpl":"{{ value_json.ip }}","ent_cat":"diagnostic")J", true, false);
}

// Topics: <base>/cmd (subscribe), <base>/state (retained JSON), <base>/status (online/offline, retained)
static void mqttLoop() {
  if (!cfg.mqHost.length() || WiFi.status() != WL_CONNECTED) return;
  if (!mqtt.connected()) {
    if (mqLastTry && millis() - mqLastTry < mqRetryMs) return;
    mqLastTry = millis();
    String id = "pixel64x32-" + macSuffix();
    String will = mqBase + "/status";
    bool ok = cfg.mqUser.length()
      ? mqtt.connect(id.c_str(), cfg.mqUser.c_str(), cfg.mqPass.c_str(), will.c_str(), 0, true, "offline")
      : mqtt.connect(id.c_str(), will.c_str(), 0, true, "offline");
    if (!ok) { mqRetryMs = mqRetryMs >= 30000 ? 60000 : mqRetryMs * 2; return; }   // back off up to 1 min
    mqRetryMs = 5000;
    mqtt.publish(will.c_str(), "online", true);
    mqtt.subscribe((mqBase + "/cmd").c_str());
    mqttPublishDiscovery();
    mqttPublishState();
  }
  mqtt.loop();
  if (millis() - mqLastState > 60000) mqttPublishState();   // keeps timer/alert countdowns fresh
}

// GET /api?mode=1&lines=2&y1=1&t2=1764400000&n2=Pasta&f3=30&brt=..   -> JSON state
static void handleApi() {
  applyCommand();
  server.send(200, "application/json", stateJson());
  mqttPublishState();
}

static void handleUpdateUpload() {
  HTTPUpload &up = server.upload();
  if (up.status == UPLOAD_FILE_START) {
    showStatus("FIRMWARE", "UPDATING..", 0xFFE0);
    if (!Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH)) Update.printError(Serial);
  } else if (up.status == UPLOAD_FILE_WRITE) {
    if (Update.write(up.buf, up.currentSize) != up.currentSize) Update.printError(Serial);
  } else if (up.status == UPLOAD_FILE_END) {
    if (!Update.end(true)) { Update.printError(Serial); showStatus("UPDATE", "ERROR", 0xF800); }
  }
}

static void webSetup() {
  server.on("/", HTTP_GET, handleRoot);
  server.on("/save", HTTP_POST, handleSave);
  server.on("/api", HTTP_GET, handleApi);
  server.on("/update", HTTP_GET, [] { server.send_P(200, "text/html", UPDATE_HTML); });
  server.on("/update", HTTP_POST, [] {
    bool ok = !Update.hasError();
    server.send(200, "text/plain", ok ? "OK, rebooting" : "FAIL");
    delay(500);
    if (ok) ESP.restart();
  }, handleUpdateUpload);
  server.on("/reboot", [] { server.send(200, "text/plain", "rebooting"); delay(300); ESP.restart(); });
  server.on("/wifireset", [] {
    server.send(200, "text/plain", "WiFi cleared, rebooting into AP 'Pixel64x32-Setup'");
    delay(300); WiFiManager wm; wm.resetSettings(); ESP.restart();
  });
  server.begin();
}

// ---------------------------------------------------------------- main
void setup() {
  Serial.begin(115200);
  loadSettings();
  displayInit();
  if (cfg.color == 0) cfg.color = dma->color565(255, 200, 0);
  showStatus("CUSTOM FW", FW_VERSION);
  delay(1200);

  WiFiManager wm;
  wm.setConfigPortalTimeout(300);
#if BUTTON_PIN >= 0
  pinMode(BUTTON_PIN, BUTTON_PIN >= 34 ? INPUT : INPUT_PULLUP);
  if (digitalRead(BUTTON_PIN) == LOW) wm.resetSettings();   // hold at boot = re-setup WiFi
#endif
  showStatus("WiFi AP:", "Pixel64x32", 0xFFE0);
  wm.setAPCallback([](WiFiManager *) { showStatus("Join WiFi", "Pixel64x32-Setup", 0xFFE0); });
  if (!wm.autoConnect("Pixel64x32-Setup")) ESP.restart();

  String ip = WiFi.localIP().toString();
  showStatus("IP address", ip.c_str(), 0x07E0);
  configTzTime(cfg.tz.c_str(), "pool.ntp.org", "time.nist.gov");
  webSetup();
  mqttSetup();
  delay(2500);

#ifdef PROBE_BUTTON
  probeSetup();
#endif
}

void loop() {
  server.handleClient();
  mqttLoop();
  if (rebootAt && (int32_t)(millis() - rebootAt) >= 0) ESP.restart();
#ifdef PROBE_BUTTON
  probeLoop();
  delay(10);
  return;
#endif
#if BUTTON_PIN >= 0
  buttonLoop();
#endif
  render();
}

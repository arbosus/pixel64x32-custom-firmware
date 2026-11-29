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
#include <time.h>
#include "board.h"

static MatrixPanel_I2S_DMA *dma = nullptr;
static WebServer server(80);
static Preferences prefs;

// "Clock + line 1" from v0.1/v0.2 is gone: set line 1 to Clock in Lines mode instead.
enum Mode : uint8_t { MODE_CLOCK = 0, MODE_LINES = 1, MODE_COUNT };

struct Settings {
  uint8_t brightness = 60;
  uint8_t mode = MODE_LINES;
  bool    hour12 = false;
  bool    seconds = false;
  uint16_t color = 0;          // filled in at runtime (needs dma for color565)
  String  tz = "EST5EDT,M3.2.0,M11.1.0";
  uint8_t lines = 2;                         // 1, 2 or 4 lines
  String  text[4] = {"Hello from custom firmware!", "Line 2", "Line 3", "Line 4"};
  bool    isClock[4] = {true, false, false, false};   // line shows the time instead of text
  uint16_t lineColor[4] = {0xFFFF, 0x07FF, 0xFFE0, 0xF81F};  // white, cyan, yellow, magenta
} cfg;

static bool screenOn = true;
static int16_t scrollX[4] = {PANEL_W, PANEL_W, PANEL_W, PANEL_W};
static void resetScroll() { for (auto &x : scrollX) x = PANEL_W; }
static uint8_t validLines(int n) { return n >= 4 ? 4 : (n >= 2 ? 2 : 1); }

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
  for (int i = 0; i < 4; i++) cfg.isClock[i] = prefs.getBool(("lk" + String(i)).c_str(), cfg.isClock[i]);
  cfg.seconds    = prefs.getBool("sec", cfg.seconds);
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
  for (int i = 0; i < 4; i++) prefs.putBool(("lk" + String(i)).c_str(), cfg.isClock[i]);
  prefs.putBool("sec", cfg.seconds);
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
  dma->setBrightness8(cfg.brightness);
  dma->setTextWrap(false);
  dma->clearScreen();
}

static void showStatus(const char *l1, const char *l2 = nullptr, uint16_t c = 0x07FF) {
  dma->clearScreen();
  dma->setTextSize(1);
  dma->setTextColor(c);
  dma->setCursor(1, 4);  dma->print(l1);
  if (l2) { dma->setCursor(1, 18); dma->print(l2); }
}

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
  }
  if (!last && now && !longFired && millis() - downAt > 30) {
    if (!screenOn) { screenOn = true; dma->setBrightness8(cfg.brightness); }
    else { cfg.mode = (cfg.mode + 1) % MODE_COUNT; saveSettings(); resetScroll(); }
  }
  last = now;
}
#endif

// ---------------------------------------------------------------- rendering
// Clock in a line slot. y = top of the glyphs, size 1 (8 px row) or 2 (16 px row).
//   size 1: "HH:MM" or "HH:MM:SS", centered (48 px max)
//   size 2: "HH:MM" centered (60 px); with seconds, HH:MM large with a narrow
//           colon plus small seconds bottom-aligned on the right = 63 px wide
// Without seconds the colon blinks once a second.
static void drawClock(int y, uint8_t size, uint16_t color) {
  struct tm t;
  if (!getLocalTime(&t, 0)) {
    dma->setTextSize(1); dma->setTextColor(color);
    dma->setCursor(11, y + (size == 2 ? 4 : 0)); dma->print("sync...");
    return;
  }
  int h = t.tm_hour;
  if (cfg.hour12) { h %= 12; if (!h) h = 12; }
  bool colon = cfg.seconds || (t.tm_sec % 2) == 0;
  char buf[12];

  if (size == 2 && cfg.seconds) {
    snprintf(buf, sizeof(buf), "%02d%02d%02d", h, t.tm_min, t.tm_sec);
    const int bigX[4] = {0, 12, 27, 39};
    for (int k = 0; k < 4; k++) dma->drawChar(bigX[k], y, buf[k], color, color, 2);
    dma->fillRect(23, y + 3, 2, 2, color);    // narrow colon
    dma->fillRect(23, y + 9, 2, 2, color);
    dma->drawChar(52, y + 7, buf[4], color, color, 1);   // seconds, bottom-aligned
    dma->drawChar(58, y + 7, buf[5], color, color, 1);
    return;
  }

  if (size == 1 && cfg.seconds) snprintf(buf, sizeof(buf), "%02d:%02d:%02d", h, t.tm_min, t.tm_sec);
  else snprintf(buf, sizeof(buf), colon ? "%02d:%02d" : "%02d %02d", h, t.tm_min);
  int w = strlen(buf) * 6 * size;
  dma->setTextSize(size);
  dma->setTextColor(color);
  dma->setCursor((PANEL_W - w + size) / 2, y);
  dma->print(buf);
}

// Draw text line i at row y. Centered if it fits, otherwise scrolls on its own.
static void drawLine(int i, int y, uint8_t size) {
  if (cfg.isClock[i]) { drawClock(y, size, cfg.lineColor[i]); return; }
  const String &s = cfg.text[i];
  if (!s.length()) return;
  int w = s.length() * 6 * size;
  dma->setTextSize(size);
  dma->setTextColor(cfg.lineColor[i]);
  if (w <= PANEL_W + size) {                 // trailing glyph gap doesn't count
    dma->setCursor((PANEL_W - w + size) / 2, y);
    dma->print(s);
    return;
  }
  dma->setCursor(scrollX[i], y);
  dma->print(s);
  if (--scrollX[i] < -w) scrollX[i] = PANEL_W;
}

// Layouts on the 64x32 panel (default font cell is 6x8 px per size step):
//   1 line : size 2 (16 px cell, 14 px glyph), ~5 chars, vertically centered
//   2 lines: size 2, one per 16 px half, ~5 chars each
//   4 lines: size 1, four 8 px rows, ~10 chars each
static void drawLines() {
  switch (cfg.lines) {
    case 1: drawLine(0, 9, 2); break;                       // (32 - 14) / 2
    case 2: drawLine(0, 1, 2); drawLine(1, 17, 2); break;   // centered in each half
    default: for (int i = 0; i < 4; i++) drawLine(i, i * 8, 1); break;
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
    case MODE_CLOCK: drawClock(9, 2, cfg.color); break;   // full-screen clock, centered
    case MODE_LINES: drawLines(); break;
  }
}

// ---------------------------------------------------------------- web
static const char INDEX_HTML[] PROGMEM = R"HTML(<!doctype html><html><head><meta name=viewport content="width=device-width">
<title>Pixel64x32</title><style>body{font-family:sans-serif;max-width:420px;margin:2em auto}input,select{width:100%;padding:6px;margin:4px 0 12px}</style></head><body>
<h2>Pixel64x32 custom</h2><p>Version: %VER%</p>
<form action=/save method=post>
Mode<select name=mode id=mode><option value=0>Clock only</option><option value=1>Lines</option></select>
Lines<select name=lines id=lines onchange=sh()><option value=1>1</option><option value=2>2</option><option value=4>4</option></select>
%LINES%
Brightness (0-255)<input type=number name=brt min=0 max=255 value=%BRT%>
Clock-only color<input type=color name=col value="%COL%">
POSIX TZ<input name=tz value="%TZ%">
<label><input type=checkbox name=h12 style=width:auto %H12%> 12-hour</label><br>
<label><input type=checkbox name=sec style=width:auto %SEC%> Show seconds</label><br><br>
<input type=submit value=Save></form>
<p><a href=/update>Firmware update</a> &middot; <a href=/reboot>Reboot</a> &middot; <a href=/wifireset>Reset WiFi</a></p>
<script>
document.getElementById('mode').value='%MODE%';document.getElementById('lines').value='%NL%';
function sh(){var n=+document.getElementById('lines').value;for(var i=1;i<=4;i++){document.getElementById('r'+i).style.display=i<=n?'':'none';
document.getElementsByName('l'+i)[0].disabled=document.getElementsByName('k'+i)[0].checked}}sh();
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
            "\" style=width:60px><label style=white-space:nowrap><input type=checkbox name=k" + n +
            " value=1 onchange=sh() style=width:auto" + (cfg.isClock[i] ? " checked" : "") +
            "> Clock</label></div></div>";
  }
  p.replace("%LINES%", rows);
  p.replace("%NL%", String(cfg.lines));
  p.replace("%BRT%", String(cfg.brightness));
  p.replace("%COL%", hexColor(cfg.color));
  p.replace("%TZ%", htmlEscape(cfg.tz));
  p.replace("%H12%", cfg.hour12 ? "checked" : "");
  p.replace("%SEC%", cfg.seconds ? "checked" : "");
  p.replace("%MODE%", String(cfg.mode));
  server.send(200, "text/html", p);
}

static void applyTz() { setenv("TZ", cfg.tz.c_str(), 1); tzset(); }

static uint16_t parseColor(const String &s) {      // "#rrggbb" or "rrggbb"
  long v = strtol(s.c_str() + (s.startsWith("#") ? 1 : 0), nullptr, 16);
  return dma->color565((v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF);
}

// Shared by the form and the API: lines=1|2|4, l1..l4 text, c1..c4 colors,
// k1..k4 = 1 makes that line a clock, sec=0|1 seconds, text= alias for l1.
// HTML forms omit unticked checkboxes, so the form passes fromForm=true and
// missing k*/sec mean "off"; the API only changes what it names.
static bool applyLineArgs(bool fromForm) {
  bool changed = false;
  for (int i = 0; i < 4; i++) {
    String k = "k" + String(i + 1);
    if (server.hasArg(k)) { cfg.isClock[i] = server.arg(k).toInt() != 0; changed = true; }
    else if (fromForm)    { cfg.isClock[i] = false; changed = true; }
  }
  if (server.hasArg("sec")) cfg.seconds = fromForm || server.arg("sec").toInt() != 0;
  else if (fromForm)        cfg.seconds = false;
  if (server.hasArg("lines")) { cfg.lines = validLines(server.arg("lines").toInt()); changed = true; }
  if (server.hasArg("text"))  { cfg.text[0] = server.arg("text"); changed = true; }
  for (int i = 0; i < 4; i++) {
    String n = String(i + 1);
    if (server.hasArg("l" + n)) { cfg.text[i] = server.arg("l" + n); changed = true; }
    if (server.hasArg("c" + n)) { cfg.lineColor[i] = parseColor(server.arg("c" + n)); changed = true; }
  }
  if (changed) resetScroll();
  return changed;
}

static void handleSave() {
  if (server.hasArg("mode")) cfg.mode = server.arg("mode").toInt() % MODE_COUNT;
  applyLineArgs(true);
  if (server.hasArg("brt"))  cfg.brightness = constrain(server.arg("brt").toInt(), 0, 255);
  if (server.hasArg("tz"))   { cfg.tz = server.arg("tz"); applyTz(); }
  if (server.hasArg("col"))  cfg.color = parseColor(server.arg("col"));
  cfg.hour12 = server.hasArg("h12");
  if (screenOn) dma->setBrightness8(cfg.brightness);
  saveSettings();
  server.sendHeader("Location", "/");
  server.send(303);
}

// GET /api?mode=1&lines=2&k1=1&sec=1&l2=...&c2=ff0000&brt=..   -> JSON state
static void handleApi() {
  applyLineArgs(false);
  if (server.hasArg("brt"))  { cfg.brightness = constrain(server.arg("brt").toInt(), 0, 255); dma->setBrightness8(cfg.brightness); }
  if (server.hasArg("mode")) cfg.mode = server.arg("mode").toInt() % MODE_COUNT;
  if (server.args()) saveSettings();
  String j = "{\"version\":\"" FW_VERSION "\",\"mode\":" + String(cfg.mode) +
             ",\"lines\":" + String(cfg.lines) + ",\"seconds\":" + String(cfg.seconds ? "true" : "false") +
             ",\"brightness\":" + String(cfg.brightness) + ",\"ip\":\"" + WiFi.localIP().toString() + "\"}";
  server.send(200, "application/json", j);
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
  wm.setAPCallback([](WiFiManager *) { showStatus("Join WiFi", "Pixel64x32-", 0xFFE0); });
  if (!wm.autoConnect("Pixel64x32-Setup")) ESP.restart();

  String ip = WiFi.localIP().toString();
  showStatus("IP:", ip.c_str(), 0x07E0);
  configTzTime(cfg.tz.c_str(), "pool.ntp.org", "time.nist.gov");
  webSetup();
  delay(2500);

#ifdef PROBE_BUTTON
  probeSetup();
#endif
}

void loop() {
  server.handleClient();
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

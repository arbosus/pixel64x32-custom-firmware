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

enum Mode : uint8_t { MODE_CLOCK = 0, MODE_TEXT = 1, MODE_CLOCK_TEXT = 2, MODE_COUNT };

struct Settings {
  uint8_t brightness = 60;
  uint8_t mode = MODE_CLOCK_TEXT;
  bool    hour12 = false;
  uint16_t color = 0;          // filled in at runtime (needs dma for color565)
  String  tz = "EST5EDT,M3.2.0,M11.1.0";
  String  text = "Hello from custom firmware!";
} cfg;

static bool screenOn = true;
static int16_t scrollX = PANEL_W;

// ---------------------------------------------------------------- settings
static void loadSettings() {
  prefs.begin("pix", true);
  cfg.brightness = prefs.getUChar("brt", cfg.brightness);
  cfg.mode       = prefs.getUChar("mode", cfg.mode) % MODE_COUNT;
  cfg.hour12     = prefs.getBool("h12", cfg.hour12);
  cfg.color      = prefs.getUShort("col", 0xFFE0);
  cfg.tz         = prefs.getString("tz", cfg.tz);
  cfg.text       = prefs.getString("txt", cfg.text);
  prefs.end();
}

static void saveSettings() {
  prefs.begin("pix", false);
  prefs.putUChar("brt", cfg.brightness);
  prefs.putUChar("mode", cfg.mode);
  prefs.putBool("h12", cfg.hour12);
  prefs.putUShort("col", cfg.color);
  prefs.putString("tz", cfg.tz);
  prefs.putString("txt", cfg.text);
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
  mx.clkphase = false;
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
    else { cfg.mode = (cfg.mode + 1) % MODE_COUNT; saveSettings(); scrollX = PANEL_W; }
  }
  last = now;
}
#endif

// ---------------------------------------------------------------- rendering
static void drawClock(int y, uint8_t size) {
  struct tm t;
  if (!getLocalTime(&t, 0)) { dma->setCursor(2, y); dma->setTextSize(1); dma->print("sync..."); return; }
  int h = t.tm_hour;
  if (cfg.hour12) { h %= 12; if (!h) h = 12; }
  char buf[8];
  bool colon = (t.tm_sec % 2) == 0;
  snprintf(buf, sizeof(buf), colon ? "%02d:%02d" : "%02d %02d", h, t.tm_min);
  dma->setTextSize(size);
  dma->setTextColor(cfg.color);
  int w = strlen(buf) * 6 * size;
  dma->setCursor((PANEL_W - w) / 2 + 1, y);
  dma->print(buf);
}

static void drawScroll(int y) {
  dma->setTextSize(1);
  dma->setTextColor(dma->color565(255, 255, 255));
  dma->setCursor(scrollX, y);
  dma->print(cfg.text);
  int w = cfg.text.length() * 6;
  if (--scrollX < -w) scrollX = PANEL_W;
}

static void render() {
  static uint32_t last = 0;
  uint32_t interval = (cfg.mode == MODE_CLOCK) ? 250 : 35;
  if (millis() - last < interval) return;
  last = millis();
  if (!screenOn) return;
  dma->clearScreen();   // single-buffered; fine for 64x32 text
  switch (cfg.mode) {
    case MODE_CLOCK:      drawClock(9, 2); break;
    case MODE_TEXT:       drawScroll(12); break;
    case MODE_CLOCK_TEXT: drawClock(2, 2); drawScroll(22); break;
  }
}

// ---------------------------------------------------------------- web
static const char INDEX_HTML[] PROGMEM = R"HTML(<!doctype html><html><head><meta name=viewport content="width=device-width">
<title>Pixel64x32</title><style>body{font-family:sans-serif;max-width:420px;margin:2em auto}input,select{width:100%;padding:6px;margin:4px 0 12px}</style></head><body>
<h2>Pixel64x32 custom</h2><p>Version: %VER%</p>
<form action=/save method=post>
Mode<select name=mode><option value=0>Clock</option><option value=1>Text</option><option value=2>Clock + text</option></select>
Text<input name=text value="%TEXT%">
Brightness (0-255)<input type=number name=brt min=0 max=255 value=%BRT%>
Clock color<input type=color name=col value="%COL%">
POSIX TZ<input name=tz value="%TZ%">
<label><input type=checkbox name=h12 style=width:auto %H12%> 12-hour</label><br><br>
<input type=submit value=Save></form>
<p><a href=/update>Firmware update</a> &middot; <a href=/reboot>Reboot</a> &middot; <a href=/wifireset>Reset WiFi</a></p>
<script>document.querySelector('select').value='%MODE%'</script></body></html>)HTML";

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
  p.replace("%TEXT%", htmlEscape(cfg.text));
  p.replace("%BRT%", String(cfg.brightness));
  p.replace("%COL%", hexColor(cfg.color));
  p.replace("%TZ%", htmlEscape(cfg.tz));
  p.replace("%H12%", cfg.hour12 ? "checked" : "");
  p.replace("%MODE%", String(cfg.mode));
  server.send(200, "text/html", p);
}

static void applyTz() { setenv("TZ", cfg.tz.c_str(), 1); tzset(); }

static void handleSave() {
  if (server.hasArg("mode")) cfg.mode = server.arg("mode").toInt() % MODE_COUNT;
  if (server.hasArg("text")) { cfg.text = server.arg("text"); scrollX = PANEL_W; }
  if (server.hasArg("brt"))  cfg.brightness = constrain(server.arg("brt").toInt(), 0, 255);
  if (server.hasArg("tz"))   { cfg.tz = server.arg("tz"); applyTz(); }
  if (server.hasArg("col")) {
    long v = strtol(server.arg("col").c_str() + 1, nullptr, 16);
    cfg.color = dma->color565((v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF);
  }
  cfg.hour12 = server.hasArg("h12");
  if (screenOn) dma->setBrightness8(cfg.brightness);
  saveSettings();
  server.sendHeader("Location", "/");
  server.send(303);
}

// GET /api?text=...&brt=..&mode=..   -> JSON state
static void handleApi() {
  if (server.hasArg("text")) { cfg.text = server.arg("text"); scrollX = PANEL_W; }
  if (server.hasArg("brt"))  { cfg.brightness = constrain(server.arg("brt").toInt(), 0, 255); dma->setBrightness8(cfg.brightness); }
  if (server.hasArg("mode")) cfg.mode = server.arg("mode").toInt() % MODE_COUNT;
  if (server.args()) saveSettings();
  String j = "{\"version\":\"" FW_VERSION "\",\"mode\":" + String(cfg.mode) +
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

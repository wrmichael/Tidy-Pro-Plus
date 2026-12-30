// =====================================================================
//  The Shelf for Heltec V4
//  Runs The Shelf's own web app on a Heltec WiFi LoRa 32 V4, with your
//  files on a microSD card. Other Shelves on the network see it in Messages.
// =====================================================================
#include "shelf.h"
#include <WiFi.h>
#include <ESPmDNS.h>
#include <DNSServer.h>
#include <new>
#include <esp_ota_ops.h>
#include <Preferences.h>
#include <SD.h>
#if defined(SHELF_MMC)
#include <SD_MMC.h>
#include <driver/gpio.h>
#define SDCARD SD_MMC      // the card is on the SD/MMC host, not SPI
#else
#define SDCARD SD
#endif
#include <SPI.h>
#include <FFat.h>
#include <LittleFS.h>
#include <Wire.h>
#include <U8g2lib.h>
#include <esp_heap_caps.h>
#include <esp_sleep.h>
#include <esp_task_wdt.h>
#include <esp_rom_sys.h>
#include <driver/rtc_io.h>
#include <sys/time.h>
#include <algorithm>
#include <esp_netif.h>
#include <dhcpserver/dhcpserver.h>

// ------------------------------------------------------------ globals
fs::FS* store = nullptr;
bool onSD = false;
volatile bool statsDirty = true;
uint64_t storeTotal = 0, storeUsed = 0;
SemaphoreHandle_t fsLock;
extern "C" void logFsLock() { if (fsLock) xSemaphoreTakeRecursive(fsLock, portMAX_DELAY); }     // serial log writer (p4_seriallog.cpp)
extern "C" void logFsUnlock() { if (fsLock) xSemaphoreGiveRecursive(fsLock); }

String hostName, apName, wifiSSID;
static String wifiPass;
// "Own Wi-Fi": the board runs its own network and The Shelf works on it (car, camping...).
static bool hotspotMode = false;          // chosen in settings
static bool firstSetup = false;           // nothing set up yet: setup page first
static String ownSSID, ownPass;
bool apActive = false, staOK = false;
static bool mdnsOK = false, ntpStarted = false;
static uint32_t apOffAt = 0;
volatile bool rebootSoon = false;
static uint32_t rebootAt = 0;
static const char* AP_PASS = "theshelf";

static AsyncWebServer server80(80), server8080(8080);
void* shelfHeapReserve = nullptr;   // emergency internal-RAM reserve (see setup/loop)
// TLS needs ~40KB of internal RAM in big pieces (16KB in + 16KB out buffers
// + cert workspace); with the 16KB emergency reserve held and the heap
// fragmented (Wayne log 2026-12-22: free 69KB, largest 26KB) every HTTPS
// fetch died "SSL - Memory allocation failed" - radio channels, Ham Clock,
// wiki/xkcd - while plain-http weather worked. Release the reserve before
// a TLS handshake; loop() re-arms it when free heap recovers (>80KB).
void shelfReleaseHeapReserve(const char* why) {
  if (shelfHeapReserve) { free(shelfHeapReserve); shelfHeapReserve = nullptr;
    Serial.printf("[shelf] released heap reserve for %s (free %u largest %u)\n", why,
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)); }
}
static DNSServer dns;
static Preferences prefs;
#if CONFIG_IDF_TARGET_ESP32
static SPIClass sdSPI(VSPI);       // plain ESP32: FSPI is the flash chip's own bus
#elif defined(SD_SHARES_LORA_SPI)
SPIClass sdSPI(FSPI);              // XIAO: the LoRa radio uses this bus too (coms.cpp)
#else
static SPIClass sdSPI(FSPI);
#endif
#if defined(SHELF_P4)
SET_LOOP_TASK_STACK_SIZE(16 * 1024);              // (the touch buttons draw from the loop task)
#include "p4_lcd.h"                                // the 7" panel shows this 128x64 picture 5x bigger, with touch buttons
void p4UiBegin(); bool p4UiTick(); void p4UiRedraw(); bool p4UiListOpen();   // p4_touchui.cpp
void spkTick();   // p4_speaker.cpp: deferred NVS writes from the (PSRAM-stacked) player task
static U8G2_P4 oled;
#else
static U8G2_SSD1306_128X64_NONAME_F_HW_I2C oled(U8G2_R0, OLED_RST, OLED_SCL, OLED_SDA);
#endif
static bool oledOK = false; static volatile bool screenOn = true;
static void mile(const char* m){ esp_rom_printf("[shelf %lu ms] %s\n",(unsigned long)millis(),m); }
static bool scrAutoSleep = true;                    // sleeps after 5 minutes; false: stays on, cycling clock and info pages
static int tzMin = -300;   // EST until NTP/DST says otherwise
// Local time is Indianapolis time (Wayne's board): POSIX TZ with US DST
// rules, so localtime_r() is EST/EDT, not UTC. configTime(0,0,...) used
// to pin TZ to UTC0, which made "local" in Ham Tools equal UTC.
void shelfSetTz() { setenv("TZ", "EST5EDT,M3.2.0/2,M11.1.0/2", 1); tzset(); }
int shelfTzMin() {
  time_t now = time(nullptr);
  if (now > 1700000000) { struct tm lt; localtime_r(&now, &lt); return lt.tm_isdst > 0 ? -240 : -300; }  // EDT/EST
  return tzMin;
}
static bool pwrSave = true;                         // power saving while nobody's using it (setting)
static volatile uint32_t lastWebAt = 0;             // the last web request, any kind
static bool slowNow = false;                        // running slow: 80 MHz, Wi-Fi napping between beacons                               // the browser's time zone, minutes east of UTC
// The screen is drawn by its own task on the other core (see screenTask), so everything that
// touches it takes this lock first.
static SemaphoreHandle_t oledLock = nullptr;
struct OledGuard { OledGuard() { if (oledLock) xSemaphoreTakeRecursive(oledLock, portMAX_DELAY); } ~OledGuard() { if (oledLock) xSemaphoreGiveRecursive(oledLock); } };
static void oledPower(int save) { if (oledOK) { OledGuard g; oled.setPowerSave(save); } }
static volatile uint32_t lastActivity = 0;
static int onlineShelves = 0;

String currentIP() { return staOK ? WiFi.localIP().toString() : WiFi.softAPIP().toString(); }

// Why the last try at joining the home Wi-Fi failed, in plain words (shown on the screen, the
// settings page and the serial log), so "it won't connect" says what actually went wrong.
static volatile uint8_t wifiWhyCode = 0;
static const char* wifiWhyText(uint8_t r) {
  switch (r) {
    case 0: return "";
    case WIFI_REASON_NO_AP_FOUND: return "Not found (5 GHz?)";
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_802_1X_AUTH_FAILED:
      return "Wrong password?";
    case WIFI_REASON_AUTH_EXPIRE:
    case WIFI_REASON_ASSOC_FAIL:
    case WIFI_REASON_ASSOC_EXPIRE: return "No answer";
    case WIFI_REASON_ASSOC_TOOMANY: return "Network full";
    case WIFI_REASON_BEACON_TIMEOUT: return "Signal lost";
    case WIFI_REASON_CONNECTION_FAIL: return "Refused";
    default: return "Couldn't join";
  }
}
static bool onPiHotspot() {
  // A Raspberry Pi hotspot (NetworkManager's "shared" network) hands out 10.42.0.x. Its Wi-Fi
  // chip buffers badly for clients that doze between beacons, so on one the board stays awake.
  IPAddress g = WiFi.gatewayIP();
  return staOK && g[0] == 10 && g[1] == 42;
}

// ------------------------------------------------------------ OLED
static bool oledInline = false;
static bool probeOLED(int sda = OLED_SDA, int scl = OLED_SCL) {
  if (OLED_RST != 255) { pinMode(OLED_RST, OUTPUT); digitalWrite(OLED_RST, LOW); delay(20); digitalWrite(OLED_RST, HIGH); delay(20); }
  Wire.begin(sda, scl);
  Wire.beginTransmission(OLED_ADDR);
  bool ok = Wire.endTransmission() == 0;
  Wire.end();
  return ok;
}

// The V4 powers its screen through a "Vext" switch: GPIO36 on the standard V4,
// GPIO40 on the V4-R8 (whose GPIO33-37 belong to its PSRAM, so they're never touched
// in the R8 build). Heltec's docs disagree on the switch's polarity, so try both.
static int vextPin = -1, vextOnLevel = LOW;      // what powers the screen (and the V4's GNSS connector)
static bool tryVext(int pin, int level) {
  pinMode(pin, OUTPUT); digitalWrite(pin, level); delay(60);
  bool ok = probeOLED();
  if (ok) { vextPin = pin; vextOnLevel = level; }
  return ok;
}

static void powerOLED() {
#if defined(SHELF_P4)
  p4lcd::setArea(24, 24, 5);        // the pages top left; touch buttons and the music player round them
  Serial.println("[shelf] 7-inch screen: starting");
  oledOK = p4lcd::begin();          // the 7" panel (MIPI-DSI) and its touch screen
  Serial.printf("[shelf] touch screen %s\n", p4lcd::touchBegin() ? "found" : "not found");
  Serial.printf("[shelf] 7-inch screen %s\n", oledOK ? "on" : "didn't start");
  if (oledOK) oled.begin();
  return;
#endif
#if defined(SHELF_XIAO)
  oledOK = probeOLED();             // a screen is optional here: no screen, no drawing
  if (!oledOK) return;
  oled.setBusClock(800000);
  oled.begin();
  oled.setContrast(200);
  return;
#endif
#if defined(SHELF_ESP32)
  oledOK = probeOLED();             // a screen is optional here: no screen, no drawing
#ifdef OLED_INLINE_VCC
  if (!oledOK) {
    // In line: the screen plugged straight onto 27 · 14 · 12 · GND (turned around), powered from
    // GPIO 12 (a screen like this draws ~10-20 mA, well within what a pin can give).
    gpio_set_drive_capability((gpio_num_t)OLED_INLINE_VCC, GPIO_DRIVE_CAP_3);
    pinMode(OLED_INLINE_VCC, OUTPUT); digitalWrite(OLED_INLINE_VCC, HIGH);
    delay(120);
    oledOK = probeOLED(OLED_INLINE_SDA, OLED_INLINE_SCL);
    if (oledOK) {
      u8x8_SetPin(oled.getU8x8(), U8X8_PIN_I2C_DATA, OLED_INLINE_SDA);
      u8x8_SetPin(oled.getU8x8(), U8X8_PIN_I2C_CLOCK, OLED_INLINE_SCL);
      Serial.println("[shelf] screen found on the in-line pins (SDA 27, SCL 14, power 12)");
      oledInline = true;
    } else {
      digitalWrite(OLED_INLINE_VCC, LOW); pinMode(OLED_INLINE_VCC, INPUT);   // nothing there
    }
  }
#endif
  if (!oledOK) return;
  oled.setBusClock(800000);         // 800 kHz: a whole frame in about 13 ms (400 kHz took 26)
  oled.begin();
  if (oledInline) oled.setDisplayRotation(U8G2_R2);   // it's plugged in turned around: turn the picture to match
  oled.setContrast(200);
  return;
#endif
#if defined(SHELF_V3)
  bool ok = tryVext(PIN_VEXT, LOW) || tryVext(PIN_VEXT, HIGH);   // V3: GPIO36, LOW = on
#elif CONFIG_SPIRAM_MODE_OCT
  bool ok = tryVext(PIN_VEXT_R8, LOW) || tryVext(PIN_VEXT_R8, HIGH);
#else
  // (no fallback to GPIO40 here: on the standard V4 that pin is the microSD clock)
  bool ok = tryVext(PIN_VEXT, LOW) || tryVext(PIN_VEXT, HIGH);
#endif
  (void)ok;
  oledOK = true;
  oled.setBusClock(800000);         // 800 kHz: a whole frame in about 13 ms (400 kHz took 26)
  oled.begin();
  oled.setContrast(200);
}

// ------------------------------------------------------------ battery
// VBAT is read on GPIO1 through a 390k/100k divider (x4.9) while ADC_CTRL (GPIO37)
// is held high. The R8 build doesn't touch GPIO37 (its PSRAM) and just reads GPIO1.
static float battV = -1;
static void readBattery() {
#if defined(SHELF_ESP32) || defined(SHELF_XIAO) || defined(SHELF_P4)
  return;                           // no battery divider on a pin (dev board / XIAO / P4 board)
#endif
  uint32_t mv = 0;
#if defined(SHELF_V3)
  // V3.0/3.1 connect the divider with ADC_CTRL LOW, V3.2 with HIGH. Unconnected, GPIO1
  // reads about 0 V, so read both ways and keep the higher one.
  for (int lvl = 0; lvl < 2; lvl++) {
    pinMode(PIN_ADC_CTRL, OUTPUT); digitalWrite(PIN_ADC_CTRL, lvl ? HIGH : LOW); delay(5);
    uint32_t s = 0;
    for (int i = 0; i < 8; i++) s += analogReadMilliVolts(PIN_VBAT);
    if (s > mv) mv = s;
  }
  pinMode(PIN_ADC_CTRL, INPUT);
#else
#if !CONFIG_SPIRAM_MODE_OCT
  pinMode(PIN_ADC_CTRL, OUTPUT); digitalWrite(PIN_ADC_CTRL, HIGH); delay(5);
#endif
  for (int i = 0; i < 8; i++) mv += analogReadMilliVolts(PIN_VBAT);
#if !CONFIG_SPIRAM_MODE_OCT
  digitalWrite(PIN_ADC_CTRL, LOW);
#endif
#endif
  float v = (mv / 8.0f) * 4.9f * 1.045f / 1000.0f;   // divider x4.9, calibration as in Meshtastic's heltec_v3/v4
  battV = (battV < 0 || fabsf(v - battV) > 0.5f) ? v : battV * 0.7f + v * 0.3f;
}
// -1 = no battery (running on USB)
static int batteryPercent() {
  if (battV < 2.8f || battV > 4.45f) return -1;
  static const float V[] = {4.20f, 4.10f, 4.00f, 3.90f, 3.80f, 3.70f, 3.60f, 3.50f, 3.40f, 3.30f};
  static const int P[] = {100, 90, 80, 65, 50, 35, 20, 10, 5, 0};
  if (battV >= V[0]) return 100;
  for (int i = 1; i < 10; i++)
    if (battV >= V[i]) return P[i] + (int)((battV - V[i]) / (V[i - 1] - V[i]) * (P[i - 1] - P[i]));
  return 0;
}

static void oledMsg(const char* a, const char* b = "", const char* c = "", const char* d = "") {
  if (!oledOK) return;
  OledGuard g;
  oled.clearBuffer();
  oled.setFont(u8g2_font_helvB10_tf); oled.drawStr(0, 12, a);
  oled.setFont(u8g2_font_6x10_tf);
  oled.drawStr(0, 30, b); oled.drawStr(0, 44, c); oled.drawStr(0, 58, d);
  oled.sendBuffer();
}

static String fmtShort(uint64_t b) {
  char buf[16];
  if (b >= 1000000000ULL) snprintf(buf, sizeof buf, "%.1fGB", b / 1e9);
  else if (b >= 1000000ULL) snprintf(buf, sizeof buf, "%.1fMB", b / 1e6);
  else snprintf(buf, sizeof buf, "%.0fKB", b / 1e3);
  return buf;
}

// Draws a line, scrolling it sideways if it's wider than the screen.
static bool scrolling = false;
static void drawLine(int y, const String& t) {
  int tw = oled.getStrWidth(t.c_str());
  if (tw <= 128) { oled.drawStr(0, y, t.c_str()); return; }
  scrolling = true;
  int span = tw + 30, off = (int)((millis() / 200) * 3 % span);
  oled.drawStr(-off, y, t.c_str());
  oled.drawStr(span - off, y, t.c_str());
}

// A little arrow into the top-right (up) or bottom-right corner, pointing at a button just past
// the screen's edge, with an optional label (4x6 font, baseline y) to its left.
static void arrowTo(bool up, const char* label, int y) {
  if (up) { oled.drawLine(122, 6, 127, 1); oled.drawHLine(124, 0, 4); oled.drawVLine(127, 0, 4); }
  else    { oled.drawLine(122, 57, 127, 62); oled.drawHLine(124, 63, 4); oled.drawVLine(127, 60, 4); }
  if (label) { oled.setFont(u8g2_font_4x6_tf); oled.drawStr(128 - 7 - oled.getStrWidth(label), y, label); }
}

static void drawStatusPage() {
  // top bar: name, storage, battery
  oled.setFont(u8g2_font_helvB08_tf); oled.drawStr(0, 9, "THE SHELF");
  int x = oled.getStrWidth("THE SHELF") + 3;
  oled.setFont(u8g2_font_5x7_tf);
  if (!oledInline) { oled.drawStr(x, 9, BOARD_SHORT); x += oled.getStrWidth(BOARD_SHORT) + 4; }   // in line: room for "BOOT"
  const char* st = onSD ? "SD" : (comsOn() ? "FL" : "FLASH");
  oled.drawStr(x, 9, st);
  int barEnd = x + oled.getStrWidth(st);
  if (comsOn()) {                                   // tiny antenna: 900MHz Coms is on
    x += oled.getStrWidth(st) + 4;
    oled.drawVLine(x + 3, 2, 7);
    oled.drawPixel(x + 1, 3); oled.drawPixel(x, 4); oled.drawPixel(x + 1, 5);
    oled.drawPixel(x + 5, 3); oled.drawPixel(x + 6, 4); oled.drawPixel(x + 5, 5);    barEnd = x + 7;
  }
  int pct = batteryPercent();
  oled.setFont(u8g2_font_4x6_tf);
  if (oledInline) {
    // the screen plugged in line sits right beside the buttons: BOOT is past its top-right corner
    arrowTo(true, barEnd + 4 < 128 - 7 - oled.getStrWidth("BOOT") ? "BOOT" : nullptr, 8);
  } else if (pct < 0) {
    oled.drawStr(128 - oled.getStrWidth("USB"), 8, "USB");
  } else {
    String t = String(pct) + "%";
    int tw = oled.getStrWidth(t.c_str());
    oled.drawStr(128 - tw, 8, t.c_str());
    int bx = 128 - tw - 16;                         // battery icon: 12x7 body + nub
    oled.drawFrame(bx, 2, 12, 7);
    oled.drawBox(bx + 12, 4, 2, 3);
    oled.drawBox(bx + 1, 3, (pct * 10 + 50) / 100, 5);
  }
  oled.drawHLine(0, 12, 128);

  oled.setFont(u8g2_font_6x10_tf);
  String bottom;
  if (staOK) {
    String h = hostName + ".local";                 // a long name: smaller letters, so it all fits
    if (oled.getStrWidth(h.c_str()) > 128) oled.setFont(u8g2_font_5x7_tf);
    oled.drawStr(0, 24, h.c_str());
    oled.setFont(u8g2_font_6x10_tf);
    String l2 = onlineShelves > 0 ? String(onlineShelves) + (onlineShelves == 1 ? " Shelf nearby" : " Shelves nearby")
                                  : String("Wi-Fi ") + WiFi.RSSI() + " dBm";
    if (comsLastAt && millis() - comsLastAt < 15000) l2 = comsLastLine;
    drawLine(35, l2);
    bottom = "IP " + WiFi.localIP().toString();
  } else if (apActive) {
    {   // the board's own network: its name is the board's name, so make it fit the width
      String w = (firstSetup ? "Join " : "WiFi ") + ownSSID;
      if (oled.getStrWidth(w.c_str()) > 128) oled.setFont(u8g2_font_5x7_tf);
      oled.drawStr(0, 24, w.c_str());
      oled.setFont(u8g2_font_6x10_tf);
    }
    String l2 = ownPass.length() >= 8 ? "Password: " + ownPass : String("Open network");
    if (!firstSetup && comsLastAt && millis() - comsLastAt < 15000) l2 = comsLastLine;
    drawLine(35, l2);
    bottom = (firstSetup ? "Setup " : "IP ") + WiFi.softAPIP().toString();
  } else {
    oled.drawStr(0, 24, "Connecting Wi-Fi...");
    oled.drawStr(0, 35, wifiSSID.c_str());
    bottom = wifiWhyCode ? String(wifiWhyText(wifiWhyCode)) : String(BOARD_NAME);   // why the last try failed, once it has
                                                    // (the version is drawn bottom right)
  }
  if (storeTotal) {
    int w = (int)((storeUsed * 62ULL) / storeTotal);
    oled.drawFrame(0, 39, 64, 7); oled.drawBox(1, 40, w, 5);
    oled.setFont(u8g2_font_5x7_tf);
    String fr = fmtShort(storeTotal - storeUsed) + " free";
    oled.drawStr(128 - oled.getStrWidth(fr.c_str()), 46, fr.c_str());
  }
  // what the two buttons do (EN/RST is a hardware reset: it restarts the board the moment it's pressed)
  const char* ver = "v" FW_VERSION;                 // the firmware version, small, bottom right
  if (oledInline) {                                 // EN is past the bottom-right corner
    oled.setFont(u8g2_font_4x6_tf);                 // (the button hints aren't drawn here: the row above is free)
    oled.drawStr(128 - oled.getStrWidth(ver), 53, ver);
    oled.setFont(u8g2_font_5x7_tf);                 // a bit smaller, to leave room for "EN restart"
    int bw = oled.getStrWidth(bottom.c_str());
    oled.drawStr(0, 62, bottom.c_str());
    oled.setFont(u8g2_font_4x6_tf);
    const char* l = bw + 4 < 128 - 7 - oled.getStrWidth("EN restart") ? "EN restart" : bw + 4 < 128 - 7 - oled.getStrWidth("EN") ? "EN" : nullptr;
    arrowTo(false, l, 62);
    return;
  }
  oled.setFont(u8g2_font_4x6_tf);
#if defined(SHELF_P4)
  const char* keys = "RST restart \xC2\xB7 tap 1x hold 2x next";
#elif defined(SHELF_ESP32)
  const char* keys = "EN restart \xC2\xB7 BOOT 1x hold 2x next";
#else
  const char* keys = "RST restart \xC2\xB7 PRG 1x hold 2x next";
#endif
  oled.drawUTF8((128 - oled.getUTF8Width(keys)) / 2, 53, keys);
  int vw = oled.getStrWidth(ver);
  oled.drawStr(128 - vw, 62, ver);
  oled.setFont(u8g2_font_6x10_tf);                  // a long address: smaller letters, so the version fits beside it
  if (oled.getStrWidth(bottom.c_str()) + 4 + vw > 128) oled.setFont(u8g2_font_5x7_tf);
  oled.drawStr(0, 62, bottom.c_str());
}
#include "screen_pages.h"
#if defined(SHELF_P4)
// for the touch buttons (p4_touchui.cpp)
void shelfUiNextPage() { screenWake(); nextPageNow = true; }
bool shelfUiHeld() { return pageHeld; }
void shelfUiToggleHold() { screenWake(); pageHeld = !pageHeld; holdNoteAt = millis() | 1; }
void shelfUiShowSlide(int which) { screenWake(); page = which == 0 ? P_HISTORY : P_COMIC; pageAt = millis(); pageLen = pageDuration(page); pageHeld = true; holdNoteAt = millis() | 1; }
void shelfUiStatusPage() { screenWake(); page = P_STATUS; pageAt = millis(); pageLen = pageDuration(P_STATUS); pageHeld = true; holdNoteAt = millis() | 1; }
bool shelfUiOnHamClock() { return page == P_HAMCLOCK; }   // tap on the card opens full Ham Clock
#endif

// ------------------------------------------------------------ storage
const char* sdMode = "";                   // V4 MMC: how the card came up ("4-bit, 40 MHz" ...)
bool sdOnAlt = false;                       // the card is on the second layout (GNSS connector free)
static void setupStorage() {
#if defined(SHELF_MMC)
  // 4-bit SD/MMC. Fastest first (40 MHz), then 20 MHz for longer jumpers, then 1-bit
  // (D0 only) in case the D1/D2/D3 wiring isn't right, so a card still works while you check it.
  static const int mmcPins[] = {SD_MMC_CLK, SD_MMC_CMD, SD_MMC_D0, SD_MMC_D1, SD_MMC_D2, SD_MMC_D3};
  SD_MMC.setPins(SD_MMC_CLK, SD_MMC_CMD, SD_MMC_D0, SD_MMC_D1, SD_MMC_D2, SD_MMC_D3);
  struct { bool oneBit; int khz; const char* what; } tries[] = {
    {false, SDMMC_FREQ_HIGHSPEED, "4-bit, 40 MHz"}, {false, SDMMC_FREQ_DEFAULT, "4-bit, 20 MHz"},
    {true, SDMMC_FREQ_DEFAULT, "1-bit, 20 MHz"}};
  for (auto& t : tries) {
    // the card's lines need pull-ups; most readers have them, the ESP32's own back them up
    for (int pin : mmcPins) gpio_pullup_en((gpio_num_t)pin);
    if (SD_MMC.begin("/sd", t.oneBit, false, t.khz, 10) && SD_MMC.cardType() != CARD_NONE) {
      for (int pin : mmcPins) gpio_pullup_en((gpio_num_t)pin);
      onSD = true;
      sdMode = t.what;                     // shown on the settings page
      Serial.printf("[shelf] microSD found on SD/MMC, %s\n", t.what);
#if defined(SHELF_P4)
      logBegin("shelf", "/sd");            // from here the serial port also goes into /sd/Logs
#endif
      break;
    }
    SD_MMC.end();
  }
#else
#ifdef SD_ALT_CS
  pinMode(SD_ALT_CS, INPUT_PULLUP);          // keeps a card on the other layout deselected meanwhile
#endif
#ifdef XIAO_LORA_NSS
  pinMode(XIAO_LORA_NSS, OUTPUT); digitalWrite(XIAO_LORA_NSS, HIGH);   // the radio keeps off the shared bus
#endif
  sdSPI.begin(SD_SCK, SD_MISO, SD_MOSI, SD_CS);
  // Bare microSD breakouts have no pull-up resistors. Without one the card's data-out line
  // floats while it's busy, and the board can misread "busy" or "write accepted", so writes
  // fail now and then. The ESP32's own pull-ups fix that (as a 10k resistor would).
  for (int pin : {SD_MISO, SD_MOSI, SD_CS}) gpio_pullup_en((gpio_num_t)pin);
#ifdef SD_CS_INLINE
  pinMode(SD_CS_INLINE, INPUT_PULLUP);   // keeps an in-line card deselected while the usual wiring is tried
#endif
  // 10 MHz: plenty for Wi-Fi speeds, and more margin than 20 MHz on jumpers and headers.
  if (SD.begin(SD_CS, sdSPI, 10000000, "/sd", 10)) onSD = true;
  else if (SD.begin(SD_CS, sdSPI, 4000000, "/sd", 10)) onSD = true;   // slower, for long wires
  if (onSD && SD.cardType() == CARD_NONE) { SD.end(); onSD = false; }
#ifdef SD_CS_INLINE
  // In-line wiring: the module plugged straight onto GND · 19 · 18 · 5 · 17 (one jumper for 3V3).
  // Same clock and data-out pins; data-in moves to GPIO 5 and chip-select to 17.
  if (!onSD) {
    SD.end(); sdSPI.end();
    sdSPI.begin(SD_SCK, SD_MISO, SD_MOSI_INLINE, SD_CS_INLINE);
    for (int pin : {SD_MISO, SD_MOSI_INLINE, SD_CS_INLINE}) gpio_pullup_en((gpio_num_t)pin);
    if (SD.begin(SD_CS_INLINE, sdSPI, 10000000, "/sd", 10)) onSD = true;
    else if (SD.begin(SD_CS_INLINE, sdSPI, 4000000, "/sd", 10)) onSD = true;
    if (onSD && SD.cardType() == CARD_NONE) { SD.end(); onSD = false; }
    if (onSD) Serial.println("[shelf] microSD found on the in-line wiring (MOSI 5, CS 17)");
  }
#endif
#ifdef SD_ALT_CS
  // Six wires to CS 4, MISO 6, CLK 47, MOSI 48 (leaves the GNSS connector free for the GPS kit)
  if (!onSD) {
    SD.end(); sdSPI.end();
    sdSPI.begin(SD_ALT_SCK, SD_ALT_MISO, SD_ALT_MOSI, SD_ALT_CS);
    for (int pin : {SD_ALT_MISO, SD_ALT_MOSI, SD_ALT_CS}) gpio_pullup_en((gpio_num_t)pin);
    if (SD.begin(SD_ALT_CS, sdSPI, 10000000, "/sd", 10)) onSD = true;
    else if (SD.begin(SD_ALT_CS, sdSPI, 4000000, "/sd", 10)) onSD = true;
    if (onSD && SD.cardType() == CARD_NONE) { SD.end(); onSD = false; }
    if (onSD) { sdOnAlt = true; Serial.println("[shelf] microSD found on CS 4, MISO 6, CLK 47, MOSI 48"); }
  }
#endif
#endif   // SHELF_MMC
  if (onSD) store = &SDCARD;
  else {
    oledMsg("THE SHELF " BOARD_SHORT, "No microSD found", "Using board flash", "(first boot formats)");
    if (!FFat.begin(true, "/ffat", 10, "ffat")) oledMsg("Storage error", "Flash format failed");
    store = &FFat;
  }
  for (auto c : CATEGORIES) mkdirs(String("/") + c);
  for (const char* d : {DATA_ROOT, DATA_ROOT "/drawings", DATA_ROOT "/portal-media", DATA_ROOT "/video-thumbs",
                        DATA_ROOT "/file-thumbs", DATA_ROOT "/album-art", PLAY_ROOT}) mkdirs(d);
  if (store->exists(TMP_ROOT)) removeAll(TMP_ROOT);
  mkdirs(TMP_ROOT);
}

static void refreshStats() {
  if (onSD) { storeTotal = SDCARD.totalBytes(); storeUsed = SDCARD.usedBytes(); }
  else { storeTotal = FFat.totalBytes(); storeUsed = FFat.usedBytes(); }
  statsDirty = false;
}

// ------------------------------------------------------------ Wi-Fi
MemSwitches mem;
static void startMDNS() {
  if (!mem.mdns) return;                    // switched off to save memory
  if (mdnsOK || !MDNS.begin(hostName.c_str())) return;
  MDNS.addService("http", "tcp", 80);
  MDNS.addService("http", "tcp", 8080);
  MDNS.addServiceTxt("http", "tcp", "app", "the-shelf");
  mdnsOK = true;
}
static void startAP() {
  if (apActive) return;
  // Safe mode (boot-loop guard): AP only, never AP_STA -- the STA side is
  // what was rebooting (3.6.66: counts to 3s connecting, then resets), and
  // AP_STA would quietly restart that same join in the background.
  WiFi.mode((wifiSSID.length() && !hotspotMode && !shelfSafeMode()) ? WIFI_AP_STA : WIFI_AP);
  // channel 1, visible, up to 8 phones/laptops at once
  WiFi.softAP(ownSSID.c_str(), ownPass.length() >= 8 ? ownPass.c_str() : nullptr, 1, 0, 8);
#ifdef AP_IP
  // this board's own Wi-Fi has a fixed address (phones get 10.1.1.100 and up)
  WiFi.softAPConfig(IPAddress(AP_IP), IPAddress(AP_IP), IPAddress(255, 255, 255, 0), IPAddress(AP_DHCP_START));
#endif
  if (firstSetup) {
    // First setup: act as a captive portal so the phone pops up the setup page.
    dns.start(53, "*", WiFi.softAPIP());
  } else {
    // Own Wi-Fi: hand out NO gateway and NO DNS server. Phones then mark the network
    // "No Internet Connection", stay joined for The Shelf (10.1.1.250 / name.local),
    // and keep using cellular data for everything else - texts, iMessage, apps.
    esp_netif_t* ap = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
    if (ap) {
      esp_netif_dhcps_stop(ap);
      dhcps_offer_t none = 0;
      esp_netif_dhcps_option(ap, ESP_NETIF_OP_SET, ESP_NETIF_ROUTER_SOLICITATION_ADDRESS, &none, sizeof(none));
      esp_netif_dhcps_option(ap, ESP_NETIF_OP_SET, ESP_NETIF_DOMAIN_NAME_SERVER, &none, sizeof(none));
      esp_netif_dhcps_start(ap);
    }
  }
  apActive = true;
  startMDNS();
  Serial.printf("[shelf] own Wi-Fi \"%s\" up at %s\n", ownSSID.c_str(), WiFi.softAPIP().toString().c_str());
}
static void stopAP() {
  if (!apActive) return;
  dns.stop(); WiFi.softAPdisconnect(true); WiFi.mode(WIFI_STA); apActive = false;
}
// Wi-Fi scan for the settings page, run from loop(): 0 idle, 1 asked for, 2 results ready.
static volatile int scanState = 0;
static uint32_t scanAskedAt = 0, scanDoneAt = 0;
static String scanResult = "[]";
static void wifiScanTick() {
  if (scanState != 1) return;
  if (!(WiFi.getMode() & WIFI_STA)) WiFi.mode(apActive ? WIFI_AP_STA : WIFI_STA);
  // short stops on each channel, so phones on the board's own Wi-Fi hardly notice
  int n = WiFi.scanNetworks(false, false, false, 120);
  String s = "[";
  for (int i = 0; i < n; i++) {
    if (i) s += ",";
    s += "{\"ssid\":\"" + jsonEsc(WiFi.SSID(i)) + "\",\"rssi\":" + WiFi.RSSI(i) + ",\"lock\":" + (WiFi.encryptionType(i) != WIFI_AUTH_OPEN ? 1 : 0) + "}";
  }
  WiFi.scanDelete();
  scanResult = s + "]";
  Serial.printf("[shelf] Wi-Fi scan: %d networks\n", n < 0 ? 0 : n);
  scanDoneAt = millis(); scanState = 2;
}
// ------------------------------------------------------------ deep sleep
// Almost everything off (Wi-Fi, LoRa and 2.4 GHz Coms, screen, LED) until the BOOT/PRG button is
// pressed, or a set time passes. Waking up is a normal start. (On a dev board the USB chip and the
// red power LED stay powered, so it never gets as low as the chip alone.)
#if defined(SHELF_P4)
#define WAKE_BUTTON "RST"                   // (the P4's BOOT button, GPIO 35, can't wake it from deep sleep)
#elif defined(SHELF_ESP32)
#define WAKE_BUTTON "BOOT"
#else
#define WAKE_BUTTON "PRG"
#endif
static uint32_t sleepAt = 0, sleepMinutes = 0;
static bool poweringOff = false;            // "Power off": deep sleep with everything it can switch off
static void goDeepSleep() {
  Serial.printf("[shelf] deep sleep %s\n", sleepMinutes ? (String("for ") + sleepMinutes + " min or until " WAKE_BUTTON).c_str() : "until " WAKE_BUTTON);
  if (poweringOff) oledMsg("Powered off", "Press " WAKE_BUTTON " to", "turn it back on");
  else if (sleepMinutes) oledMsg("Deep sleep", "Press " WAKE_BUTTON " to wake", (String("or in ") + sleepMinutes + " min").c_str());
  else oledMsg("Deep sleep", "Press " WAKE_BUTTON " to wake");
  delay(1500);
  oledPower(1);
  comsSleep();
  gpsSleep();
  ledOff();
  if (vextPin >= 0) {                        // the screen's power (and the GNSS connector's) off, and kept off
    digitalWrite(vextPin, vextOnLevel == LOW ? HIGH : LOW);
    gpio_hold_en((gpio_num_t)vextPin); gpio_deep_sleep_hold_en();
  }
#ifdef OLED_INLINE_VCC
  if (oledInline) { digitalWrite(OLED_INLINE_VCC, LOW); gpio_hold_en((gpio_num_t)OLED_INLINE_VCC); gpio_deep_sleep_hold_en(); }
#endif
  WiFi.disconnect(true); WiFi.mode(WIFI_OFF);
  if (onSD) SDCARD.end();
  Serial.flush();
#if !defined(SHELF_P4)
  rtc_gpio_pullup_en((gpio_num_t)PIN_BUTTON); rtc_gpio_pulldown_dis((gpio_num_t)PIN_BUTTON);
  esp_sleep_enable_ext0_wakeup((gpio_num_t)PIN_BUTTON, 0);
#endif
  if (sleepMinutes) esp_sleep_enable_timer_wakeup((uint64_t)sleepMinutes * 60ULL * 1000000ULL);
  esp_deep_sleep_start();
}

// ------------------------------------------------------------ keeping the home Wi-Fi
// The ESP32's own reconnecting sometimes gives up after a dropout (a router restart, a weak
// moment). If the home Wi-Fi has been gone for 30 seconds, join it again by hand, every 30 s;
// after 15 minutes without it (when it had been working), restart the board.
static bool staEverOK = false;
static uint32_t staLostAt = 0, staRetryAt = 0;
static void wifiWatch(uint32_t now) {
  if (shelfSafeMode()) return;   // safe mode: no STA retries, no Wi-Fi-lost restart
  if (staOK) { staEverOK = true; staLostAt = 0; return; }
  if (!wifiSSID.length() || hotspotMode || firstSetup) return;
  if (!staLostAt) { staLostAt = now | 1; staRetryAt = now + 30000; return; }
  if ((int32_t)(now - staRetryAt) >= 0) {
    staRetryAt = now + 30000;
    Serial.println("[shelf] joining the home Wi-Fi again");
    WiFi.disconnect(false, false);
    WiFi.begin(wifiSSID.c_str(), wifiPass.c_str());
  }
  if (staEverOK && now - staLostAt > 15UL * 60 * 1000) { oledMsg("Wi-Fi lost", "Restarting..."); delay(500); ESP.restart(); }
}

// ------------------------------------------------------------ power saving
// Nobody using the board (no web requests for 90 seconds, nothing streaming or updating):
// the CPU drops from 240 to 80 MHz, and on a home Wi-Fi the Wi-Fi radio sleeps between the
// router's beacons (not while Coms is on: boards talking over 2.4 GHz need it listening).
// The first request brings full speed straight back. On its own Wi-Fi the radio has to stay
// awake for the phones joined to it, so there it's the CPU only.
static bool wifiNap = false;
static void powerTick(uint32_t now) {
  bool busy = !pwrSave || now - lastWebAt < 90000 || streamsActive > 0 || otaPercent >= 0;
#if defined(SHELF_P4)
  // (the P4 runs at 360 MHz and doesn't do 240 / 80; it stays at full speed: the speaker needs it, and it's plugged in)
  if (busy && slowNow) slowNow = false; else if (!busy && !slowNow) slowNow = true;
#else
  if (busy && slowNow) {
    setCpuFrequencyMhz(240);
    slowNow = false;
  } else if (!busy && !slowNow) {
    setCpuFrequencyMhz(80);
    slowNow = true;
  }
#endif
  bool nap = slowNow && staOK && !apActive && !comsWifiOn() && !onPiHotspot();   // (Meshed Comms on 900 MHz only: the Wi-Fi can still nap)
  // napping: the radio sleeps between the router's beacons and wakes for every one, so it still
  // hears everything addressed to it; full speed again with the first request
  // (WIFI_PS_MAX_MODEM, which skips beacons, made the board miss the network's "who has this
  // address?" broadcasts, so after a while nobody could reach it until it was reset)
  if (nap != wifiNap) { WiFi.setSleep(nap ? WIFI_PS_MIN_MODEM : WIFI_PS_NONE); wifiNap = nap; }
  // Close to the router, it doesn't need to shout: on a home Wi-Fi with a strong signal the
  // transmitter drops from full power (19.5 dBm) to 13 dBm, which cuts the current (and heat) of
  // every packet sent. A weaker signal puts full power straight back. Its own Wi-Fi and 2.4 GHz
  // Coms keep full power: there, range is the point.
  static uint32_t txAt = 0; static bool txLow = false;
  if (now - txAt > 10000) {
    txAt = now;
    int rssi = staOK ? WiFi.RSSI() : -100;
    bool low = pwrSave && staOK && !apActive && !comsWifiOn() && !onPiHotspot() && rssi < 0 && (txLow ? rssi > -65 : rssi > -55);
    if (low != txLow) { WiFi.setTxPower(low ? WIFI_POWER_13dBm : WIFI_POWER_19_5dBm); txLow = low; }
  }
}
bool boardResting() { return slowNow; }
uint32_t msSinceWeb() { return millis() - lastWebAt; }
// A battery run flat hurts it: at 5% or less for two minutes (on battery, not USB: charging lifts
// it straight back up), the board says so and switches itself off like Power off does (Wi-Fi,
// radios, GPS, screen), waking every hour to look again and going straight back to sleep until
// it's charged past 10%. PRG starts it any time.
static uint32_t lowSince = 0;
static void lowBatteryTick(uint32_t now) {
  int pct = batteryPercent();
  if (pct < 0 || pct > 5) { lowSince = 0; return; }
  if (!lowSince) { lowSince = now | 1; return; }
  if (now - lowSince < 120000) return;
  oledMsg("Battery low (5%)", "Switching off", "Charge it, then press", WAKE_BUTTON " to start");
  delay(3000);
  poweringOff = true; sleepMinutes = 60; goDeepSleep();
}

// mDNS/NTP/home-IP NVS write are deferred to loop() (joinedTick): doing them
// inside setup()'s connect wait stacked flash writes + netif work onto the
// exact moment the hosted C6 link came up (~3 s in, where 3.6.66 rebooted).
static volatile bool joinedPending = false;
static uint32_t joinedAt = 0;
static void onJoined() {
  staOK = true; wifiWhyCode = 0;
  Serial.printf("[shelf] joined \"%s\" as %s\n", wifiSSID.c_str(), WiFi.localIP().toString().c_str());
  WiFi.setSleep(false); wifiNap = false;            // power saving looks again on the next loop
  joinedPending = true; joinedAt = millis();
}
static void joinedTick(uint32_t now) {
  if (!joinedPending || now - joinedAt < 2000) return;
  joinedPending = false;
  startMDNS();
  {                                                 // remember its address at home: the settings page links to it
    String ip = WiFi.localIP().toString();          // after switching from its own Wi-Fi back to the home one
    if (prefs.getString("homeip", "") != ip) prefs.putString("homeip", ip);
  }
  if (!ntpStarted) { configTzTime("EST5EDT,M3.2.0/2,M11.1.0/2", "pool.ntp.org", "time.google.com"); ntpStarted = true; }
}
static String sanitizeHost(String h) {
  h.toLowerCase(); String o;
  for (size_t i = 0; i < h.length() && o.length() < 24; i++) {
    char c = h[i];
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-') o += c;
    else if (c == ' ' || c == '_') o += '-';
  }
  while (o.startsWith("-")) o.remove(0, 1);
  while (o.endsWith("-")) o.remove(o.length() - 1);
  return o;
}

// GET /screenshot (also /api/board/screenshot): the panel as a 1024x600 BMP,
// for checking screens remotely through the read-only relay (Wayne, 2026-12-30).
// Snapshot copies the scanned-out buffer under drawLock into PSRAM, then streams
// RGB565->BGR24 bottom-up; the lock is never held while sending.
static bool handleScreenshot(AsyncWebServerRequest* r) {
#if defined(SHELF_P4)
  if (!p4lcd::realFb) { sendErr(r, 503, "Screen not up yet"); return true; }
  const size_t px = (size_t)p4lcd::W * p4lcd::H;
  auto snap = std::shared_ptr<uint16_t>(
      (uint16_t*)heap_caps_malloc(px * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT),
      [](uint16_t* q) { heap_caps_free(q); });
  if (!snap) { sendErr(r, 503, "No PSRAM for screenshot"); return true; }
  { std::lock_guard<std::recursive_mutex> g(p4lcd::drawLock());
    memcpy(snap.get(), p4lcd::realFb, px * 2); }
  struct Shot { std::shared_ptr<uint16_t> snap; size_t pos = 0; };
  auto st = std::make_shared<Shot>(); st->snap = snap;
  const uint32_t rowBytes = p4lcd::W * 3, imgBytes = rowBytes * p4lcd::H, total = 54 + imgBytes;
  auto fill = [st, total](uint8_t* out, size_t maxLen, size_t) -> size_t {
    size_t n = 0;
    while (n < maxLen && st->pos < total) {
      if (st->pos < 54) {                       // BMP + DIB header
        uint8_t h[54] = {0};
        h[0] = 'B'; h[1] = 'M';
        auto put32 = [&](int o, uint32_t v) { memcpy(h + o, &v, 4); };
        auto put16 = [&](int o, uint16_t v) { memcpy(h + o, &v, 2); };
        put32(2, total); put32(10, 54); put32(14, 40);
        put32(18, p4lcd::W); put32(22, p4lcd::H);   // positive height: bottom-up
        put16(26, 1); put16(28, 24); put32(34, p4lcd::W * 3 * p4lcd::H);
        size_t k = std::min(maxLen - n, 54 - st->pos);
        memcpy(out + n, h + st->pos, k); st->pos += k; n += k;
      } else {
        size_t off = st->pos - 54;              // byte offset in pixel data
        int row = p4lcd::H - 1 - (int)(off / (p4lcd::W * 3));
        int col = (int)((off % (p4lcd::W * 3)) / 3), ch = (int)(off % 3);
        uint16_t v = st->snap.get()[(size_t)row * p4lcd::W + col];
        uint8_t b = (uint8_t)((v & 0x1F) << 3), g = (uint8_t)(((v >> 5) & 0x3F) << 2), rr = (uint8_t)(((v >> 11) & 0x1F) << 3);
        out[n++] = ch == 0 ? b : ch == 1 ? g : rr;
        st->pos++;
      }
    }
    return n;
  };
  AsyncWebServerResponse* res = r->beginResponse("image/bmp", total, fill);
  res->addHeader("Cache-Control", "no-store");
  res->addHeader("Content-Disposition", "inline; filename=\"shelf.bmp\"");
  r->send(res);
  Serial.printf("[shelf] screenshot sent (%u bytes)\n", (unsigned)total);
  return true;
#else
  sendErr(r, 501, "Screenshot is P4-only");
  return true;
#endif
}

// Board settings for the little setup page at /board/
bool handleBoardApi(AsyncWebServerRequest* r, const String& url, WebRequestMethod m) {
  if ((url == "/screenshot" || url == "/api/board/screenshot") && m == HTTP_GET) return handleScreenshot(r);
  if (!url.startsWith("/api/board/")) return false;
  if (handleLocationApi(r, url, m)) return true;   // (its own GET and POST; api_tools.cpp)
  if (url == "/api/board/info") {
    String s = String("{\"board\":\"") + BOARD_NAME + "\",\"fw\":\"" FW_VERSION "\",\"storage\":\"" + (onSD ? "microSD card" : "board flash") +
      "\",\"total\":" + String((double)storeTotal, 0) + ",\"used\":" + String((double)storeUsed, 0) + ",\"host\":\"" + hostName +
      "\",\"ip\":\"" + currentIP() + "\",\"ssid\":\"" + jsonEsc(staOK ? WiFi.SSID() : String("")) + "\",\"rssi\":" + (staOK ? WiFi.RSSI() : 0) +
      ",\"ap\":" + (apActive ? "true" : "false") + ",\"apName\":\"" + jsonEsc(ownSSID) + "\",\"hotspot\":" + (hotspotMode ? "true" : "false") +
      ",\"setup\":" + (firstSetup ? "true" : "false") + ",\"homeSsid\":\"" + jsonEsc(wifiSSID) + "\",\"homeIp\":\"" + prefs.getString("homeip", "") + "\",\"wifiWhy\":\"" + (staOK ? "" : wifiWhyText(wifiWhyCode)) + "\",\"wifiWhyCode\":" + (staOK ? 0 : wifiWhyCode) + ",\"piHotspot\":" + (onPiHotspot() ? "true" : "false") + ",\"apOpen\":" + (ownPass.length() >= 8 ? "false" : "true") + ",\"apPass\":\"" + jsonEsc(ownPass) + "\"" +
      ",\"clients\":" + (apActive ? WiFi.softAPgetStationNum() : 0) + ",\"timeSet\":" + (time(nullptr) > 1700000000 ? "true" : "false") + ",\"tz\":" + shelfTzMin() + ",\"scrSleep\":" + (scrAutoSleep ? "true" : "false") + ",\"pwrSave\":" + (pwrSave ? "true" : "false") + ",\"cpuMhz\":" + getCpuFrequencyMhz() + ",\"temp\":" + String(shelfCpuTempC(), 1) +
      ",\"uptime\":" + (millis() / 1000) +
      ",\"sdPins\":\"" + String(sdOnAlt ? "CS 4, MISO 6, CLK 47, MOSI 48" : SD_PINS) + "\",\"sdMode\":\"" + String(sdMode) + "\",\"tcpWnd\":" + String((unsigned)CONFIG_LWIP_TCP_WND_DEFAULT) + ",\"gps\":" + (gpsAvailable() ? "true" : "false") + ",\"sdRetries\":" + String(sdRetries) + ",\"sdFailures\":" + String(sdFailures) + ",\"heap\":" + ESP.getFreeHeap() + ",\"maxBlock\":" + ESP.getMaxAllocHeap() + ",\"minHeap\":" + ESP.getMinFreeHeap() + ",\"psram\":" + ESP.getPsramSize() +
      ",\"mem\":{\"coms\":" + (mem.coms ? "true" : "false") + ",\"find\":" + (mem.find ? "true" : "false") + ",\"screen\":" + (mem.screen ? "true" : "false") +
      ",\"wx\":" + (mem.wx ? "true" : "false") + ",\"news\":" + (mem.news ? "true" : "false") + ",\"tags\":" + (mem.tags ? "true" : "false") + ",\"mdns\":" + (mem.mdns ? "true" : "false") + "}}";
    sendJson(r, 200, s); return true;
  }
  if (url == "/api/board/wifi/scan") {
    // The scan itself runs in loop() (wifiScanTick): it takes a few seconds, and doing it in
    // the web server's task stalled every page, including this one's answer.
    if (scanState == 2 && millis() - scanDoneAt < 30000) {
      String out = String("{\"scanning\":false,\"nets\":") + scanResult + "}";
      scanState = 0;                               // the next Find networks looks again
      sendJson(r, 200, out); return true;
    }
    if (scanState != 1) { scanState = 1; scanAskedAt = millis(); }
    sendJson(r, 200, "{\"scanning\":true}"); return true;
  }
  if (m != HTTP_POST) { sendErr(r, 405, "Use POST"); return true; }
  JsonDocument b(&psAlloc); parseBody(r, b);
  if (url == "/api/board/wifi") {
    String ssid = b["ssid"] | "", pass = b["pass"] | "";
    if (!ssid.length()) { sendErr(r, 400, "Pick a network"); return true; }
    prefs.putString("ssid", ssid); prefs.putString("pass", pass); prefs.putString("mode", "home");
    sendJson(r, 200, "{\"ok\":true}"); rebootSoon = true; return true;
  }
  if (url == "/api/board/wifi/forget") { prefs.remove("ssid"); prefs.remove("pass"); prefs.remove("mode"); sendJson(r, 200, "{\"ok\":true}"); rebootSoon = true; return true; }
  if (url == "/api/board/hotspot") {          // run on the board's own Wi-Fi
    String pw = b["pass"] | "";                // (the network's name is the board's name)
    if (pw.length() && (pw.length() < 8 || pw.length() > 63)) { sendErr(r, 400, "The password needs 8 to 63 characters (or leave it blank for an open network)."); return true; }
    prefs.putString("appass", pw); prefs.putString("mode", "hotspot");
    sendJson(r, 200, "{\"ok\":true}"); rebootSoon = true; return true;
  }
  if (url == "/api/board/home") {             // back to joining the home Wi-Fi
    if (!wifiSSID.length()) { sendErr(r, 400, "Pick your home Wi-Fi first with Find networks."); return true; }
    prefs.putString("mode", "home");
    sendJson(r, 200, "{\"ok\":true}"); rebootSoon = true; return true;
  }
  if (url == "/api/board/time") {             // no internet on its own Wi-Fi: take the time from the browser
    uint64_t ms = b["ms"] | 0ULL;
    if (time(nullptr) < 1700000000 && ms > 1700000000000ULL) {
      struct timeval tv = {(time_t)(ms / 1000), (suseconds_t)((ms % 1000) * 1000)};
      settimeofday(&tv, nullptr);
    }
    int tz = b["tz"] | 9999;
    if (tz >= -14 * 60 && tz <= 14 * 60 && tz != tzMin) { tzMin = tz; prefs.putInt("tz", tz); }
    sendJson(r, 200, String("{\"ok\":true,\"timeSet\":") + (time(nullptr) > 1700000000 ? "true" : "false") + "}"); return true;
  }
  if (url == "/api/board/showing") {          // {cat, name}: a picture is on screen in the slideshow
    String cat = b["cat"] | "", name = b["name"] | "";
    if (cat == "Pictures" && name.length() && name.length() < 120 && name.indexOf('/') < 0) screenShowing(cat, name);
    sendJson(r, 200, "{\"ok\":true}"); return true;
  }
  if (url == "/api/board/powersave") {        // {on:true}: slow down while nobody's using it
    pwrSave = b["on"] | true; prefs.putBool("pwrsave", pwrSave);
    sendJson(r, 200, String("{\"ok\":true,\"pwrSave\":") + (pwrSave ? "true" : "false") + "}"); return true;
  }
  if (url == "/api/board/memory") {           // {coms:false, ...}: what runs, from the next start
    static const char* const K[][2] = {{"coms","m_coms"},{"find","m_find"},{"screen","m_screen"},{"wx","m_wx"},{"news","m_news"},{"tags","m_tags"},{"mdns","m_mdns"}};
    for (auto& k : K) if (b[k[0]].is<bool>()) prefs.putBool(k[1], b[k[0]].as<bool>());
    sendJson(r, 200, "{\"ok\":true,\"restart\":true}"); return true;
  }
  if (url == "/api/board/screen") {           // {sleep:true}: the screen sleeps after 5 minutes; false: stays on
    scrAutoSleep = b["sleep"] | false; prefs.putBool("scrsleep", scrAutoSleep); screenWake();
    sendJson(r, 200, String("{\"ok\":true,\"scrSleep\":") + (scrAutoSleep ? "true" : "false") + "}"); return true;
  }
  if (url == "/api/board/settings") {
    String h = sanitizeHost(b["host"] | "");
    if (h.length() < 2) { sendErr(r, 400, "The name needs letters or numbers"); return true; }
    bool restart = h != hostName;
    if (restart) prefs.putString("host", h);
    sendJson(r, 200, String("{\"ok\":true,\"restart\":") + (restart ? "true" : "false") + "}");
    if (restart) rebootSoon = true;
    return true;
  }
  if (url == "/api/board/sleep") {           // deep sleep until the button, or for so many minutes
    long mins = b["minutes"] | 0L;
    if (mins < 0 || mins > 7L * 24 * 60) { sendErr(r, 400, "Pick up to a week."); return true; }
    sleepMinutes = (uint32_t)mins; sleepAt = millis() + 1500;
    sendJson(r, 200, String("{\"ok\":true,\"minutes\":") + mins + "}"); return true;
  }
  if (url == "/api/board/poweroff") {        // off until the button is pressed (or EN/RST, or the power plugged in again)
    poweringOff = true; sleepMinutes = 0; sleepAt = millis() + 1500;
    sendJson(r, 200, "{\"ok\":true}"); return true;
  }
  if (url == "/api/board/reboot") { sendJson(r, 200, "{\"ok\":true}"); rebootSoon = true; return true; }
  return false;
}

// ------------------------------------------------------------ web
static void sendWww(AsyncWebServerRequest* r, const char* path, const char* type) {
  String gz = String(path) + ".gz";
  if (!LittleFS.exists(gz)) {
    // The web app's flash area is empty or unreadable (usually an install that stopped early).
    // The firmware still runs, and its built-in /update page can put the web app back.
    r->send(500, "text/html; charset=utf-8",
      "<!doctype html><meta name=viewport content='width=device-width,initial-scale=1'>"
      "<body style='font:16px/1.5 system-ui,sans-serif;background:#241B2F;color:#F0E9E3;max-width:560px;margin:40px auto;padding:0 16px'>"
      "<h2 style='font-family:Georgia,serif'>The Shelf's web app isn't on this board</h2>"
      "<p>The firmware is running, but the part of the flash that holds the web app is empty. That usually means an install stopped before it finished.</p>"
      "<p><a style='color:#F2B441;font-weight:700' href='/update'>Open the update page</a> and use <b>Check for update</b> (needs internet) or "
      "<b>Update from a file</b> with this board's <code>-main.bin</code> from the installer page. Or reinstall over USB from the installer page.</p>");
    return;
  }
  AsyncWebServerResponse* res = r->beginResponse(LittleFS, gz, type);
  res->addHeader("Content-Encoding", "gzip");
  res->addHeader("Cache-Control", "no-cache");
  r->send(res);
}

class ShelfHandler : public AsyncWebHandler {
 public:
  bool canHandle(AsyncWebServerRequest* r) const override {
    const String& u = r->url();
    return u.startsWith("/api/") || u.startsWith("/shared/") || u.startsWith("/play/") || u.startsWith("/data-files/") ||
           u == "/" || u == "/index.html" || u == "/update" || u == "/smb" || u == "/upload-folder" || u == "/log" || u == "/speaker" || u == "/websdr" || u == "/books" || u == "/screenshot"
#if defined(SHELF_P4)
           || u == "/radio" || u == "/read" || u == "/media.css"   // p4_webmedia.cpp
#endif
#if defined(SHELF_MMC)
           || u.startsWith("/bigfiles-dl/")
#endif
           ;
  }
  bool isRequestHandlerTrivial() const override { return false; }

  void handleBody(AsyncWebServerRequest* r, uint8_t* data, size_t len, size_t index, size_t total) override {
    if (isOtaUpload(r->url())) { otaBody(r, data, len, index, total); return; }   // firmware updates go straight to flash
    if (isChunkUpload(r->url())) { chunkBody(r, data, len, index, total); return; }   // resumable upload chunks straight to the card
    if (isBigChunk(r->url())) { bigBody(r, data, len, index, total); return; }        // Big Transfer chunks go straight to the card
    if (isSpeedUpload(r->url())) { speedBody(r, data, len, index, total); return; }   // speed test: counted, not kept
    if (index == 0) {
      if (r->_tempObject) return;
      if (r->client() && total > 64 * 1024) r->client()->setRxTimeout(30);   // big pasted pictures / docs: don't drop on a slow card
      bool ram = total <= BODY_RAM_MAX;
      Body* b = (Body*)(ram ? malloc(sizeof(Body) + total) : cardBufAlloc(sizeof(Body) + UPLOAD_BUF));
      if (!b) return;
      memset(b, 0, sizeof(Body));
      b->magic = BODY_MAGIC; b->len = total; b->tooBig = total > BODY_MAX && !isCardFileUpload(r->url());   // card restores can be big
      if (!ram && !b->tooBig) {
        b->inFile = true;
        snprintf(b->path, sizeof b->path, TMP_ROOT "/b%08x.json", (unsigned)esp_random());
        r->_tempFile = store->open(b->path, FILE_WRITE);
        if (!r->_tempFile) b->tooBig = true;
      }
      r->_tempObject = b;
    }
    Body* b = bodyOf(r);
    if (!b || b->tooBig) return;
    size_t n0 = len;
    if (!b->inFile) { if (index + len <= b->len) memcpy(b->buf + index, data, len); }
    else if (r->_tempFile) {
      // collect 16 KB at a time (far faster on the card than ~1.4 KB pieces), retrying a refused block
      while (len) {
        size_t n = std::min(len, (size_t)UPLOAD_BUF - b->fill);
        memcpy(b->buf + b->fill, data, n); b->fill += n; data += n; len -= n;
        if (b->fill == UPLOAD_BUF) {
          if (!writeBlockRetry(r->_tempFile, b->path, (uint8_t*)b->buf, b->fill, b->synced)) { b->tooBig = true; r->_tempFile.close(); return; }
          b->fill = 0;
        }
      }
      if (index + n0 >= total) {
        if (!writeBlockRetry(r->_tempFile, b->path, (uint8_t*)b->buf, b->fill, b->synced)) b->tooBig = true;
        b->fill = 0;
        r->_tempFile.close();
      }
    }
  }

  void handleUpload(AsyncWebServerRequest* r, const String& fn, size_t index, uint8_t* data, size_t len, bool final) override {
    lastWebAt = millis();
    if (!canWrite(r) || lockBlocksUpload(r)) return;   // read-only, or a locked shelf: handleRequest answers 403
    handleUploadPart(r, fn, index, data, len, final);
  }

  void handleRequest(AsyncWebServerRequest* r) override {
    // (web requests no longer keep the screen awake: an open page polls all night)
    lastWebAt = millis();                   // someone's using it: full speed (see powerTick)
    uint32_t reqT0 = millis();
    if (r->client()) { r->client()->setRxTimeout(30); r->client()->setAckTimeout(10000); }   // stalled sockets die, not wedge
    struct SlowLog { uint32_t t0; const String* url; ~SlowLog() {
      uint32_t ms = millis() - t0;
      if (ms > 2000) Serial.printf("[shelf] slow web handler %s took %lu ms (heap %u)\n", url->c_str(), (unsigned long)ms, (unsigned)ESP.getFreeHeap());
    } } slowLog{reqT0, &r->url()};
    const String& url = r->url();
    WebRequestMethod m = (WebRequestMethod)r->method();
    if (m == HTTP_OPTIONS) { r->send(204); return; }
    Body* b = bodyOf(r);
    if (b && b->tooBig) { sendErr(r, 413, "That's too big for the board to take in one go."); cleanup(r); return; }
    if (handleAdminApi(r, url, m)) { cleanup(r); return; }
    if (handleLocksApi(r, url, m)) { cleanup(r); return; }
    if (lockGate(r, url, m)) { cleanup(r); return; }   // a locked folder: viewing password, and read-only
    // read-only mode: only looking, playing and chatting get through until write mode is unlocked
    if (!allowedWhenReadOnly(url, m) && !canWrite(r)) { sendReadOnly(r); cleanup(r); return; }
    // Internal-RAM guard: Wi-Fi, lwIP, FreeRTOS mutexes and newlib locks all live
    // there, and when it ran dry a lock allocation aborted the whole board
    // (2026-12-20, async_tcp in lock_init_generic). Refuse new web work with a
    // retryable 503 while internal RAM is critical, keeping a margin for the
    // system itself. Board info, the log and the update page stay available.
    // Upload chunks/status are exempt: they are small, resumable, and refusing
    // them mid-folder-upload (the old 40 KB threshold was above the board's
    // normal free heap, so every chunk got a 503 after its bytes were saved)
    // is what dropped folder uploads partway.
    if (ESP.getFreeHeap() < 24 * 1024 && ESP.getMaxAllocHeap() < 8 * 1024 &&
        url != "/api/board/info" && url != "/log" && url != "/api/log" && url != "/screenshot" && url != "/api/board/screenshot" &&
        url != "/api/upload-chunk" && url != "/api/upload-status" && url != "/upload-folder" &&
        url != "/update" && !url.startsWith("/api/board/update/") &&
        !url.startsWith("/shared/")) {   // playback streams are stream-capped; 503-ing them reads as "music broken"
      Serial.printf("[shelf] low internal heap (%u free, largest %u): 503 for %s\n",
                    ESP.getFreeHeap(), ESP.getMaxAllocHeap(), url.c_str());
      sendErr(r, 503, "The board is short of memory right now. Try again in a moment.");
      cleanup(r); return;
    }

    if (url == "/" || url == "/index.html") {
      if (firstSetup) { r->redirect("/board/"); return; }
      if (r->client()) recordVisitor(r->client()->remoteIP().toString());
      sendWww(r, "/index.html", "text/html; charset=utf-8");
      return;
    }
    try {
    if (serveContent(r, url)) return;
    bool done = handleSmbApi(r, url, m) || handleSpeedTestApi(r, url, m) || handleBigfilesApi(r, url, m) || handleGpsApi(r, url, m) || handleOtaApi(r, url, m) || handleBtApi(r, url, m) || handleThumbImportApi(r, url, m) || handleCardApi(r, url, m) || handleBoardApi(r, url, m) || handleComsApi(r, url, m) || handleMessagingApi(r, url, m) || handleFilesApi(r, url, m) || handleToolsApi(r, url, m);
    if (!done) sendErr(r, 404, "Not found");
    } catch (...) {
      // out of memory part-way through (a big list on a board without PSRAM): say so, keep running
      Serial.printf("[shelf] out of memory answering %s (free %u, largest block %u)\n", url.c_str(), ESP.getFreeHeap(), ESP.getMaxAllocHeap());
      sendErr(r, 503, "The board is short of memory right now. Try again in a moment.");
    }
    cleanup(r);
  }

 private:
  static void cleanup(AsyncWebServerRequest* r) {
    Body* b = bodyOf(r);
    if (b && b->inFile) { if (r->_tempFile) r->_tempFile.close(); store->remove(b->path); }
  }
};

static void setupServer(AsyncWebServer& s) {
  s.addHandler(new ShelfHandler());
  s.serveStatic("/", LittleFS, "/").setDefaultFile("index.html").setCacheControl("max-age=600");
  s.onNotFound([](AsyncWebServerRequest* r) {
    if (apActive) {
      String host = r->host(), ip = WiFi.softAPIP().toString(), u = r->url();
      // Own Wi-Fi never claims to have internet (no gateway, no DNS), so phones keep
      // their cellular data. Only first setup redirects stray requests to the setup page.
      if (firstSetup && host != ip && host != hostName + ".local") return r->redirect("http://" + ip + "/board/");
    }
    r->send(404, "text/plain", "Not found");
  });
  s.begin();
}

// ------------------------------------------------------------ button
// short press: wake the screen; when it's on, one press stops the pages turning (another starts them
// again), two quick presses show the next page.
// hold 6 s, then let go: forget Wi-Fi.  keep holding to 12 s: clear the admin password.
static uint32_t btnDownAt = 0, tapAt = 0; static bool btnDown = false;
static void handleButton() {
  bool down = digitalRead(PIN_BUTTON) == LOW; uint32_t now = millis();
#if defined(SHELF_P4)
  if (oledOK) down = down || p4UiTick();           // touch buttons; a finger on the pages = the button
#endif
  if (tapAt && !down && now - tapAt >= 450) {       // just the one press: keep this page on for 30 seconds
    tapAt = 0; pageHeld = !pageHeld; holdNoteAt = now | 1; screenWake();
  }
  if (down && !btnDown) { btnDown = true; btnDownAt = now; }
  uint32_t held = now - btnDownAt;
  if (down && held > 1500) {
    if (!screenOn) { screenOn = true; oledPower(0); }
    char b[32];
    if (held < 6000) {
      snprintf(b, sizeof b, "Keep holding %d s", 6 - (int)(held / 1000));
      oledMsg("Forget Wi-Fi?", b, "Let go to cancel");
    } else if (held < 12000) {
      snprintf(b, sizeof b, "Hold %d s: clear admin", 12 - (int)(held / 1000));
      oledMsg("Let go: forget Wi-Fi", b, "password + read-only");
    } else {
      oledMsg("Admin reset", "Admin password cleared", "Read-only is off", "Restarting...");
      adminClear(); delay(1500); ESP.restart();
    }
  }
  if (!down && btnDown) {
    btnDown = false; lastActivity = now;
    if (held >= 6000 && held < 12000) {
      oledMsg("Wi-Fi reset", "Forgetting network...", "Restarting in setup", "mode");
      prefs.remove("ssid"); prefs.remove("pass"); prefs.remove("mode");
#if defined(SHELF_ESP32)
      prefs.remove("apssid"); prefs.remove("appass");   // no screen: back to the default password theshelf, so you can always get in
#endif
      delay(1200); ESP.restart();
    }
    if (held < 800) {
      if (!screenOn) { screenOn = true; oledPower(0); }
      else if (tapAt && now - tapAt < 450) { tapAt = 0; nextPageNow = true; }   // two quick presses: next page
      else tapAt = now | 1;                                                    // one: wait to see if a second comes
    }
  }
}

// ------------------------------------------------------------ remote admin (900MHz Coms)
void screenWake() { lastActivity = millis(); if (!screenOn) { esp_rom_printf("[shelf %lu ms] screenWake: backlight on\n", (unsigned long)millis()); Serial.printf("[shelf] screenWake: backlight on\n"); screenOn = true; oledPower(0); } else oledPower(0); }
void screenSleep() { if (screenOn) { esp_rom_printf("[shelf %lu ms] screenSleep: backlight OFF idle %lu ms\n", (unsigned long)millis(), (unsigned long)(millis()-lastActivity)); Serial.printf("[shelf] screenSleep: backlight OFF idle %lu ms\n", (unsigned long)(millis()-lastActivity)); screenOn = false; oledPower(1); } }
bool screenIsOn() { return screenOn; }
int batteryPercentNow() { return batteryPercent(); }
static uint32_t rebootLaterAt = 0;

String remoteStatusJson() {
  String w = staOK ? "home: " + WiFi.SSID() : apActive ? (firstSetup ? String("setup: ") : String("own: ")) + ownSSID : String("connecting");
  // has to fit in one radio packet with the Coms fields (220 bytes), so names are cut short
  return String("{\"n\":\"") + jsonEsc(hostName.substring(0, 20)) + "\",\"b\":\"" BOARD_SHORT "\",\"fw\":\"" FW_VERSION "\",\"bat\":" + batteryPercent() +
         ",\"up\":" + (millis() / 1000) + ",\"ro\":" + (readOnlyOn() ? 1 : 0) + ",\"w\":\"" + jsonEsc(w.substring(0, 24)) + "\",\"ip\":\"" + currentIP() +
         "\",\"cl\":" + (apActive ? WiFi.softAPgetStationNum() : 0) + ",\"st\":\"" + (onSD ? "SD" : "FL") + "\",\"fm\":" + (uint32_t)((storeTotal - storeUsed) / 1000000ULL) +
         ",\"scr\":" + (screenOn ? 1 : 0) + "}";
}

// cmd: 2 read-only, 3 restart, 4 screen, 7 own Wi-Fi, 8 home Wi-Fi, 11 list a shelf
bool remoteBoardCommand(uint8_t cmd, const String& arg, String& out) {
  switch (cmd) {
    case 2: setReadOnly(arg == "1"); out = remoteStatusJson(); return true;
    case 3: out = "Restarting now. It's back on the mesh in about 20 seconds."; rebootLaterAt = millis() + 10000; return true;
    case 4: if (arg == "1") screenWake(); else screenSleep(); out = remoteStatusJson(); return true;
    case 7: prefs.putString("mode", "hotspot"); out = "Switching to its own Wi-Fi \"" + ownSSID + "\". Restarting."; rebootLaterAt = millis() + 10000; return true;
    case 8:
      if (!wifiSSID.length()) { out = "It has no home Wi-Fi saved. Pick one on its settings page."; return true; }
      prefs.putString("mode", "home"); out = "Joining \"" + wifiSSID + "\". Restarting."; rebootLaterAt = millis() + 10000; return true;
    case 11: {
      if (!isCategory(arg)) { out = "Pick a shelf."; return true; }
      std::vector<DirEnt> all; listDir("/" + arg, all);
      std::vector<String> names; int n = 0;
      for (auto& e : all) if (!e.dir && !e.name.startsWith(".")) { n++; if (names.size() < 60) names.push_back(e.name); }
      std::sort(names.begin(), names.end());
      out = String(n) + (n == 1 ? " file" : " files");
      for (size_t i = 0; i < names.size(); i++) {
        String nm = names[i]; int sl = nm.lastIndexOf('/'); if (sl >= 0) nm = nm.substring(sl + 1);
        if (out.length() + nm.length() + 3 > 200) { out += ", ..."; break; }
        out += (i ? ", " : ": ") + nm;
      }
      return true;
    }
  }
  return false;
}

// ------------------------------------------------------------ setup / loop
static void screenTask(void*);
// Out of memory for a moment (two things starting at once on a board without PSRAM): wait for
// the other tasks to give some back, instead of restarting the board straight away.
static void memoryWait() {
  static uint32_t since = 0;
  uint32_t now = millis();
  if (!since || now - since > 5000) since = now;
  if (now - since > 2500) { since = 0; Serial.printf("[shelf] out of memory (free %u, largest block %u)\n", ESP.getFreeHeap(), ESP.getMaxAllocHeap()); throw std::bad_alloc(); }
  vTaskDelay(pdMS_TO_TICKS(25));
}

// Boot-loop guard (3.6.66, after the 3.6.65 reboot cycle): count boots that
// never reached 60 s uptime. After 3 rapid boots, safe mode: no
// auto-visualizer, plain home, and (3.6.68) NO home-Wi-Fi auto-connect --
// 3.6.66 still rebooted at "Connecting 3s", and safe mode that retries the
// crashing join is no safe mode at all. Own Wi-Fi (AP) + web stay up so it
// can be updated/fixed. Cleared after 60 s healthy.
// Bare mode (3.6.68): the boot menu's "Safe Mode (no settings)" tile sets
// tidyboot/safeshelf for one boot: Shelf ignores saved settings/credentials
// (hotspot only) without erasing anything.
static bool s_safeMode = false, s_bareMode = false;
bool shelfSafeMode() { return s_safeMode; }
bool shelfBareMode() { return s_bareMode; }
static void bootGuardBegin() {
  { Preferences pr; if (pr.begin("tidyboot", false)) {
      if (pr.getInt("safeshelf", 0)) { s_bareMode = true; s_safeMode = true; pr.putInt("safeshelf", 0); }
      pr.end(); } }
  Preferences pr; if (!pr.begin("bootguard", false)) return;
  bool pending = pr.getBool("pending", false);
  int n = pending ? pr.getInt("rapid", 0) + 1 : 0;
  pr.putInt("rapid", n); pr.putBool("pending", true); pr.end();
  if (n >= 3) s_safeMode = true;
  esp_rom_printf("[shelf] boot guard: rapid boots=%d safeMode=%d bare=%d\n", n, (int)s_safeMode, (int)s_bareMode);
}
static void bootGuardTick(uint32_t now) {
  static bool cleared = false;
  if (cleared || now < 60000) return;
  cleared = true;
  Preferences pr; if (pr.begin("bootguard", false)) { pr.putInt("rapid", 0); pr.putBool("pending", false); pr.end(); }
  esp_rom_printf("[shelf] boot guard: 60s healthy, counter cleared\n");
}

void crashBegin(); void crashReport();   // crashlog.cpp (Tidy Pro Plus)
#if defined(SHELF_P4)
// TLS (mbedTLS) memory in PSRAM: the core is built with CONFIG_MBEDTLS_INTERNAL_MEM_ALLOC, so every HTTPS
// connection took its ~16 KB record buffers and handshake workspace from the P4's scarce internal RAM
// (heap_caps_malloc_extmem_enable doesn't apply: that allocator asks for internal RAM explicitly). With
// radio, game music and uploads running, internal RAM fragmented to a 16.9 KB largest block and HTTPS
// fetches failed ("SSL - Memory allocation failed") or hung in the handshake (2026-12-22). PSRAM first,
// internal only if PSRAM is full; the crypto drivers handle PSRAM buffers (IDF's EXTERNAL_MEM_ALLOC option).
#include <mbedtls/platform.h>
#include <esp_heap_caps.h>
static void* tlsCallocPsram(size_t n, size_t size) {
  void* p = heap_caps_calloc(n, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  return p ? p : heap_caps_calloc(n, size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}
static void tlsFreeAny(void* p) { heap_caps_free(p); }
#endif
void setup() {
#if defined(SHELF_P4)
  mbedtls_platform_set_calloc_free(tlsCallocPsram, tlsFreeAny);   // before anything opens a TLS connection
  // Internal RAM is the scarce resource on the P4 (hosted Wi-Fi SDIO queues,
  // lwIP, task stacks, SD DMA all live there; 32 MB of PSRAM sits idle).
  // The prebuilt sdkconfig prefers internal for every malloc <= 4096, so
  // Strings/JSON/HTTP buffers fragmented it until a mutex allocation aborted
  // async_tcp (2026-12-20, twice). Prefer PSRAM above 512 bytes instead:
  // explicit DMA/internal allocations are unaffected, small objects and
  // FreeRTOS queues/mutexes stay internal. Must run before display/storage/
  // Wi-Fi/server allocate anything.
  heap_caps_malloc_extmem_enable(512);
  // Emergency internal reserve, taken NOW while internal RAM is still plentiful
  // (the old loop() reserve armed only above 110 KB free, which the running
  // board never reached, so it never existed). Released in loop() only when
  // internal RAM is truly critical, so mutex/lock allocations can succeed.
  { extern void* shelfHeapReserve;
    shelfHeapReserve = heap_caps_malloc(16 * 1024, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT); }
  otaReserveStack();   // 3.6.70: OTA task stack, before internal RAM fragments
#endif


  bootGuardBegin();
  crashBegin();
  Serial.begin(115200);
  Serial.printf("\n[shelf] The Shelf %s for %s starting\n", FW_VERSION, BOARD_NAME);
  // Watchdog guard (seen on the P4: endless "task_wdt: esp_task_wdt_reset(...):
  // task not found" spam from ~8 s, flooding the log and starving the board).
  // Nothing in The Shelf feeds the loop-task watchdog, and the Arduino core's
  // loopTask only calls esp_task_wdt_reset() when its WDT flag is set -- so if
  // that flag is ever set without the task being subscribed, every loop()
  // iteration logs an error. Clearing it here (disableLoopWDT clears the flag
  // before unsubscribing) makes that impossible; core 0's idle WDT is disabled
  // below for the same reason (long web/card work).
  // disableLoopWDT() is a NO-OP unless the flag is already set (core 3.3.13
  // esp32-hal-misc.c), and nothing ever calls enableLoopWDT() -- yet on the P4
  // the flag ends up set without loopTask subscribed, so core loopTask calls
  // esp_task_wdt_reset() every iteration and logs "task not found" (~5 ms spam,
  // matching loop()'s delay(5)). Force the flag off directly, here and in loop().
  { extern bool loopTaskWDTEnabled; loopTaskWDTEnabled = false;
    esp_rom_printf("[shelf] The Shelf %s setup, loopTaskWDTEnabled=%d\n", FW_VERSION, (int)loopTaskWDTEnabled); }
#if defined(SHELF_FASTNET)
  // V4 MMC fast network (fastnet/): use the Wi-Fi buffer counts from its sdkconfig.h. Without
  // this, Arduino swaps in its own fixed counts (4 static + 32 dynamic RX) when Wi-Fi starts.
  WiFi.useStaticBuffers(true);
  Serial.printf("[shelf] fast network: TCP window %u, send buffer %u, Wi-Fi RX %u+%u\n", (unsigned)CONFIG_LWIP_TCP_WND_DEFAULT,
                (unsigned)CONFIG_LWIP_TCP_SND_BUF_DEFAULT, (unsigned)CONFIG_ESP32_WIFI_STATIC_RX_BUFFER_NUM, (unsigned)CONFIG_ESP32_WIFI_DYNAMIC_RX_BUFFER_NUM);
#endif
  std::set_new_handler(memoryWait);
#ifdef SHELF_DUALBOOT
  // dual boot: the next restart goes back to the boot menu (TidyBoot)
  if (const esp_partition_t* menu = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, "menu"))
    esp_ota_set_boot_partition(menu);
#endif
  oledLock = xSemaphoreCreateRecursiveMutex();
  gpio_deep_sleep_hold_dis();                 // let go of pins held through a power-off
#if defined(SHELF_ESP32)
  gpio_hold_dis((gpio_num_t)OLED_INLINE_VCC);
#elif defined(SHELF_XIAO) || defined(SHELF_P4)
  // (no Vext: GPIO 40 is the radio's BUSY line on the XIAO)
#elif CONFIG_SPIRAM_MODE_OCT
  gpio_hold_dis((gpio_num_t)PIN_VEXT_R8);
#else
  gpio_hold_dis((gpio_num_t)PIN_VEXT);
#endif
  // Unzipping a big game or listing a huge shelf can keep the web task busy for a while;
  // don't let core 0's idle watchdog reset the board over it.
  { // NOT disableCore0WDT(): that unsubscribes idle0 but IDF's idle_hook_cb still calls
    // esp_task_wdt_reset() every idle pass -> "task_wdt_reset(707): task not found" spam (P4, 3.6.26/27).
    // Keep idle0 subscribed, just make TWDT patient and non-panicking for long web/card work.
    esp_task_wdt_config_t wc = { 45000, (1u << 0), false };
    esp_err_t we = esp_task_wdt_reconfigure(&wc);
    esp_rom_printf("[shelf] task WDT reconfigure 45s idle0 no-panic: %d\n", (int)we); }
  pinMode(PIN_BUTTON, INPUT_PULLUP);
  fsLock = xSemaphoreCreateRecursiveMutex();
  mile("display begin"); powerOLED(); if(!oledOK){ delay(500); mile("display retry"); powerOLED(); } mile(oledOK?"display up":"display FAILED");
#if defined(SHELF_P4)
  if (oledOK) p4UiBegin();                          // touch buttons + the speaker's player
#endif
  oledMsg("THE SHELF", BOARD_NAME, "Starting...");
  ledBegin();

  readBattery();                                    // still flat after waking from a low-battery sleep? sleep on
  int bootPct = batteryPercent();
  if (bootPct >= 0 && bootPct < 10 && esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_TIMER) {
    oledMsg("Battery low", "Charge it, then press", WAKE_BUTTON " to start"); delay(2000);
    poweringOff = true; sleepMinutes = 60; goDeepSleep();
  }
  prefs.begin("shelf", false);
  uint64_t mac = ESP.getEfuseMac();
  char tag[5]; snprintf(tag, sizeof tag, "%02x%02x", (uint8_t)(mac >> 32), (uint8_t)(mac >> 40));
  String up = tag; up.toUpperCase();
  apName = "The-Shelf-" + up;
  // Bare mode ("Safe Mode (no settings)" in the boot menu): defaults for
  // everything, saved settings/credentials ignored but NOT erased.
  hostName = s_bareMode ? String(HOST_PREFIX) + tag : prefs.getString("host", String(HOST_PREFIX) + tag);
  wifiSSID = s_bareMode ? String("") : prefs.getString("ssid", "");
  wifiPass = s_bareMode ? String("") : prefs.getString("pass", "");
  hotspotMode = s_bareMode || prefs.getString("mode", DEFAULT_MODE) == "hotspot";
  // Its own Wi-Fi is always named after the board (shelf-v4-1a2b, shelf-esp32-b21c, or whatever
  // it's been renamed to), so every board on the air is its own network.
  ownSSID = hostName;
  ownPass = s_bareMode ? String(AP_PASS) : prefs.getString("appass", AP_PASS);
  tzMin = s_bareMode ? -300 : prefs.getInt("tz", -300); shelfSetTz();
  scrAutoSleep = s_bareMode ? true : prefs.getBool("scrsleep", true);
  pwrSave = s_bareMode ? true : prefs.getBool("pwrsave", true);
#if defined(SHELF_ESP32)
  mem.coms = prefs.getBool("m_coms", true);   mem.find = prefs.getBool("m_find", true);
  mem.screen = prefs.getBool("m_screen", true); mem.wx = prefs.getBool("m_wx", true);
  mem.news = prefs.getBool("m_news", true);   mem.tags = prefs.getBool("m_tags", true);
  mem.mdns = prefs.getBool("m_mdns", true);
#endif
  firstSetup = !s_bareMode && !hotspotMode && !wifiSSID.length();
  wxInit(); shelfTempInit();   // cache weather place/ZIP + temp offset here (internal stack); home-page draw must never open NVS on its PSRAM stack
  adminBegin();
  locksBegin();

  if (!LittleFS.begin(false, "/www", 10, "www")) oledMsg("Web app missing", "Re-flash from the", "installer page");
  mile("storage begin"); setupStorage(); mile("storage done");
  gpsBegin();                 // (after the card: they may share pins)
  refreshStats();

  WiFi.persistent(false);
  WiFi.setHostname(hostName.c_str());
  // Accept networks that still offer the older WPA (WPA1) next to WPA2. A Raspberry Pi's hotspot
  // (Pi OS Bookworm/Trixie, NetworkManager) does exactly that, and the ESP32 core's default
  // minimum (WPA2 only) made the board walk away from it without even trying the password.
  WiFi.setMinSecurity(WIFI_AUTH_WPA_PSK);
  // Look on every channel and pick the strongest copy of the network, instead of the first one heard.
  WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN);
  WiFi.setSortMethod(WIFI_CONNECT_AP_BY_SIGNAL);
  WiFi.onEvent([](WiFiEvent_t, WiFiEventInfo_t info) {
    // Event-task context (hosted C6): store the code only. No Serial, no
    // String work here -- the connect wait/loop logs it from loopTask.
    uint8_t r = info.wifi_sta_disconnected.reason;
    if (r == WIFI_REASON_ASSOC_LEAVE) return;      // (our own disconnect before a retry)
    wifiWhyCode = r;
  }, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
  mile("wifi begin");
  if (s_safeMode) {
    // Boot-loop guard / bare mode: never auto-join home Wi-Fi this boot.
    // Straight to own Wi-Fi + web (update/fix path), settings untouched.
    oledMsg(s_bareMode ? "Safe Mode" : "Safe mode", "Own Wi-Fi only", "Home Wi-Fi skipped", "Settings not erased");
    Serial.printf("[shelf] safe mode: skipping home Wi-Fi join (bare=%d)\n", (int)s_bareMode);
    delay(600);
  } else if (wifiSSID.length() && !hotspotMode) {
    // Hosted Wi-Fi (C6 over SDIO) needs internal DMA RAM; hand the emergency
    // reserve back first if internal RAM is already tight, log the numbers.
    uint32_t intFree = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    uint32_t intBig = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    Serial.printf("[shelf] wifi join \"%s\": internal free %u largest %u heap %u\n",
                  wifiSSID.c_str(), (unsigned)intFree, (unsigned)intBig, ESP.getFreeHeap());
    if (shelfHeapReserve && intFree < 96 * 1024) {
      free(shelfHeapReserve); shelfHeapReserve = nullptr;
      Serial.println("[shelf] released heap reserve before Wi-Fi join");
    }
    WiFi.mode(WIFI_STA); WiFi.setAutoReconnect(false);   // wifiWatch retries by hand; no reconnect storm
    WiFi.begin(wifiSSID.c_str(), wifiPass.c_str());
    uint32_t t0 = millis(); int shownSec = -1; uint8_t shownWhy = 0xFF;
    while (WiFi.status() != WL_CONNECTED && millis() - t0 < 15000) {
      int sec = (int)((millis() - t0) / 1000);
      if (sec != shownSec || wifiWhyCode != shownWhy) {   // redraw 1x/s, not every 400 ms present+msync
        shownSec = sec; shownWhy = wifiWhyCode;
        char b[16]; snprintf(b, sizeof b, "%ds", sec);
        oledMsg("Connecting", wifiSSID.c_str(), b, wifiWhyText(wifiWhyCode));
        Serial.printf("[shelf] connecting %ds status %d why %u heap %u\n", sec,
                      (int)WiFi.status(), (unsigned)wifiWhyCode, ESP.getFreeHeap());
      }
      delay(50);   // yield: hosted SDIO/event tasks get the core
    }
    if (WiFi.status() == WL_CONNECTED) onJoined();
    else {
      Serial.printf("[shelf] home Wi-Fi not joined (%s, reason %u); own Wi-Fi up, will keep looking\n",
                    wifiWhyText(wifiWhyCode), (unsigned)wifiWhyCode);
      WiFi.disconnect(false, false); delay(250);   // settle before AP_STA switch
    }
  }
  if (!staOK) startAP();   // own Wi-Fi, first setup, safe mode, or home Wi-Fi not found

  mile("server begin"); setupServer(server80);
  setupServer(server8080);
  ledWebUp();
  btBegin();                  // plain ESP32: hands Bluetooth's unused memory to the web server
  messagingBegin(mem.find);
  comsBegin(mem.coms);
  if (!s_bareMode) {                                // bare: no library housekeeping either
    moveOpusOffMusic();                             // Opus songs on Music: onto their own shelf
    moveEqslOutOfPictures();                        // eQSL cards: out of Pictures, onto their own shelf
    markMusicDirty();
  }
  lastActivity = millis();
  if (mem.screen) shelfTaskPsram(screenTask, "screen", 16384, 1, 0);   // draws only, no flash writes: PSRAM stack on P4
  else if (oledOK) { oledMsg("Screen off", "to save memory", "(board settings)"); delay(1500); oledPower(1); oledOK = false; }
  mile("setup done"); Serial.printf("[shelf] setup done at %lu ms, screen %s\n", (unsigned long)millis(), oledOK ? "on" : "off");
}

int onlinePeerCount();

void loop() {
  { extern bool loopTaskWDTEnabled; loopTaskWDTEnabled = false; }  // see setup(): never let core loopTask feed an unsubscribed WDT
  uint32_t now = millis();
  bootGuardTick(now);
  { static int told = 0; if ((told == 0 && now > 5000) || (told == 1 && now > 30000)) { told++; crashReport(); } }   // (twice: the USB console may reconnect late)
  if (apActive) dns.processNextRequest();
  joinedTick(now);
  if (!s_safeMode && !staOK && WiFi.status() == WL_CONNECTED) { onJoined(); apOffAt = now + 90000; }
  if (staOK && WiFi.status() != WL_CONNECTED) { staOK = false; Serial.println("[shelf] lost the home Wi-Fi"); }
  wifiWatch(now);
  if (apActive && apOffAt && now > apOffAt && staOK && !hotspotMode) { stopAP(); apOffAt = 0; }
  if (rebootSoon) { rebootSoon = false; rebootAt = now + 1500; }
  if (rebootLaterAt && (int32_t)(now - rebootLaterAt) >= 0) { rebootLaterAt = 0; rebootAt = now; }
  if (sleepAt && (int32_t)(now - sleepAt) >= 0) { sleepAt = 0; goDeepSleep(); }
  powerTick(now);
  gpsTick();
  wxHistoryTick();
  newsTick();
  dailyTick();
  alertTick();
  lowBatteryTick(now);
  if (rebootAt && now > rebootAt) { oledMsg("Restarting..."); delay(200); ESP.restart(); }

  handleButton();
  wifiScanTick();
  static uint32_t lastStats = 0;
  if (statsDirty || now - lastStats > 60000) { refreshStats(); lastStats = now; }
  musicMetaLoop();
#if defined(SHELF_P4)
  spkTick();
#endif
  btTick();
  { // Internal-heap watch + emergency reserve. A mutex allocation failing in
    // async_tcp aborted the board on 2026-12-20; holding a reserve block and
    // handing it back when internal RAM gets critical keeps the system (Wi-Fi,
    // lwIP, locks) alive while web work is refused by the handler guard.
    static uint32_t lastHeapLog = 0;
    uint32_t freeHeap = ESP.getFreeHeap();
    if (!shelfHeapReserve && freeHeap > 80 * 1024)
      shelfHeapReserve = heap_caps_malloc(16 * 1024, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    else if (shelfHeapReserve && (freeHeap < 20 * 1024 || ESP.getMaxAllocHeap() < 6 * 1024)) {
      free(shelfHeapReserve); shelfHeapReserve = nullptr;
      Serial.printf("[shelf] low internal heap: released reserve (%u free, largest %u, lowest %u)\n",
                    freeHeap, ESP.getMaxAllocHeap(), ESP.getMinFreeHeap());
    }
    shelfWebTick();
    if (now - lastHeapLog > 30000) { lastHeapLog = now;
      Serial.printf("[shelf] heap free %u, largest block %u, lowest %u, dma free %u largest %u, psram free %u, reserve %s, web streams %d\n",
                    freeHeap, ESP.getMaxAllocHeap(), ESP.getMinFreeHeap(),
                    (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA),
                    (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA),
                    (unsigned)ESP.getFreePsram(), shelfHeapReserve ? "held" : "released", streamsActive); }
  }

#if !defined(SHELF_P4)
  if (scrAutoSleep && screenOn && now - lastActivity > 300000 && !btnDown && !nowPlayingFresh()
     ) { esp_rom_printf("[shelf %lu ms] auto-sleep: idle %lu ms now %lu last %lu\n", (unsigned long)millis(), (unsigned long)(now - lastActivity), (unsigned long)now, (unsigned long)lastActivity); Serial.printf("[shelf] auto-sleep: idle %lu ms\n", (unsigned long)(now - lastActivity)); screenOn = false; oledPower(1); }
#endif
  static uint32_t lastDraw = 0;
  static uint32_t lastBatt = 0;
  if (lastBatt == 0 || now - lastBatt > 10000) { readBattery(); lastBatt = now; }
  static int otaShown = -1;
  if (otaPercent >= 0) {                                   // an update is being written: say so, don't unplug
    if (otaPercent != otaShown && now - lastDraw > 250) {
      char b[24]; snprintf(b, sizeof b, "%s %d%%", otaWhat == 'w' ? "Web app" : "Firmware", otaPercent);
      oledMsg("UPDATING", b, "Don't unplug"); otaShown = otaPercent; lastDraw = now;
    }
  } else otaShown = -1;                                     // (the pages are drawn by screenTask)
#if defined(SHELF_P4)
  { static uint32_t lastRedraw = 0;                 // black-screen recovery: repaint every 30 s
    if (oledOK && screenOn && now - lastRedraw > 30000) { lastRedraw = now; p4UiRedraw(); } }   // shadow-presented: identical pixels, no flicker
#endif
  delay(5);
}

// The screen's pages, drawn on core 0 by a task of their own: the web server, Meshed Comms and
// loop() all share core 1, and a busy moment there (a file transfer, a big shelf listing) used
// to make the second hand and the scrolling text stutter. ~30 frames a second while something
// moves, 4 a second otherwise.
static void screenTask(void*) {
  TickType_t wake = xTaskGetTickCount();
  for (;;) {
    if (oledOK && otaPercent < 0 && !btnDown
#if defined(SHELF_P4)
        && !p4UiListOpen()   // Songs/Radio own the whole screen; don't draw pages under them
#endif
       ) {
      onlineShelves = onlinePeerCount();
      OledGuard g;
      drawScreen();
    }
    vTaskDelayUntil(&wake, pdMS_TO_TICKS(scrolling ? 33 : 250));
    if (xTaskGetTickCount() - wake > pdMS_TO_TICKS(500)) wake = xTaskGetTickCount();   // (don't race to catch up after a stall)
  }
}

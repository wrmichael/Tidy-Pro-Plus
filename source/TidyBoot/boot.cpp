// TidyBoot - the boot menu for a dual-boot Heltec V4: The Shelf and TidyOS Pro on one board.
//
// It lives in the small "factory" slot, so the board always starts here. It:
//   1. installs an update waiting on the microSD card (or in The Shelf's internal storage):
//        /tidyos/update.bin + update.sha   -> the TidyOS Pro slot   (TidyOS Pro's own updater;
//                                              on the card, or in the board's storage with no card)
//        /.shelf/update-app.bin            -> The Shelf's slot       (The Shelf's own updater)
//   2. shows the menu on the OLED for 5 seconds, with the one used last already picked:
//        PRG short press = switch between The Shelf and TidyOS Pro
//        PRG held for 1 second = start the one picked now
//      and then starts the one picked (the last one used, unless you change it). Whatever
//      starts is remembered, so it's the one picked next time.
//   3. With only one of them installed, it starts that one straight away.
//
// Each system sets the board back to start here, so every restart (or power-on) comes back to
// this menu. Waking from deep sleep skips the countdown and goes straight back to the last one.
//
// ESP32-P4 7" board: a full-size touch menu instead (big tiles: tap one). Besides TidyOS Pro and The Shelf it
// lists every ESP32-P4 firmware file (.bin) in the Boot folder on the microSD card: tapping one copies it into a
// third slot ("extra", 3.7 MB) and runs it. It runs once: the next restart comes back here (as long as that
// program doesn't mark itself as good - most Arduino-made programs do, and stay; the web flasher's "Back to the
// boot menu" button brings the menu back without reinstalling anything). The countdown before it starts the
// last one used can be set from the menu: 3, 5, 10 or 30 seconds, or wait for a tap.
// Triple boot: the web flasher can also put Tidbit 2 (hardwaremack-prog/Tidbit) in the extra slot; it gets its own
// tile, and like TidyOS Pro and The Shelf it sends every restart back here.
#include <Arduino.h>
#include <Wire.h>
#include <U8g2lib.h>
#include <SPI.h>
#include <SD.h>
#include <SD_MMC.h>
#include <FFat.h>
#include <Preferences.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_sleep.h>
#include <esp_rom_sys.h>
#include "mbedtls/sha256.h"
#include "esp_idf_version.h"
#if ESP_IDF_VERSION_MAJOR >= 5            // mbedTLS 3 (core 3.x, the ESP32-P4): the "_ret" names are gone
  #define mbedtls_sha256_starts_ret mbedtls_sha256_starts
  #define mbedtls_sha256_update_ret mbedtls_sha256_update
  #define mbedtls_sha256_finish_ret mbedtls_sha256_finish
#endif
#include <string>
#include <vector>
#include <algorithm>

#if CONFIG_IDF_TARGET_ESP32P4 // Waveshare ESP32-P4-WIFI6-Touch-LCD-7B: no OLED, a 7" touch screen; BOOT button on GPIO 35
  #define TIDYOS_P4 1           // the menu shows on the 7" screen (a big copy of the OLED picture): tap a name
  #define PIN_PRG  35
  #define PIN_LED  -1
  #define PIN_VEXT -1
#elif defined(TIDYOS_XIAO)       // Seeed XIAO ESP32S3 + Wio-SX1262 (build.sh passes -DTIDYOS_XIAO)
  #define OLED_SDA 5            // a plug-in OLED on D4 / D5, if there is one
  #define OLED_SCL 6
  #define OLED_RST U8X8_PIN_NONE
  #define PIN_PRG  21           // the Wio-SX1262's button
  #define PIN_LED  -1           // (no LED to spare)
  #define PIN_VEXT -1           // (no Vext switch)
#else
#define OLED_SDA 17
#define OLED_SCL 18
#define OLED_RST 21
#define PIN_PRG  0
#define PIN_LED  35
#endif
#if defined(TIDYOS_XIAO) || defined(TIDYOS_P4)
#elif CONFIG_SPIRAM_MODE_OCT
  #define PIN_VEXT 40         // V4-R8
#else
  #define PIN_VEXT 36
#endif
#define COUNTDOWN_S 5

#ifdef TIDYOS_P4
#include "p4_lcd.h"                      // the 7" screen shows this OLED picture 7x bigger; touch picks
static U8G2_P4 oled;
static SPIClass sdSpi;
#else
static U8G2_SSD1306_128X64_NONAME_F_HW_I2C oled(U8G2_R0, OLED_RST, OLED_SCL, OLED_SDA);
static SPIClass sdSpi(FSPI);
#endif
static bool s_card = false, s_ffat = false;
static fs::FS * s_cardFs = &SD;          // the card: SPI (SD), or the V4 MMC's 4-bit reader (SD_MMC)
static const esp_partition_t * s_tidy = nullptr, * s_shelf = nullptr;

static bool hasApp(const esp_partition_t * p)
{
  if (!p) return false;
  uint8_t m = 0;
  esp_partition_read(p, 0, &m, 1);
  return m == 0xE9;               // an app image starts with 0xE9
}

#ifdef TIDYOS_P4
static const uint16_t P_BLACK = 0x0000, P_FACE = 0x2124, P_INK = p4lcd::FG, P_EDGE = 0x4A69, P_ACCENT = 0x1B5D,
                      P_DIM = 0x8C71, P_WARN = 0xFD20;
#define PF_TITLE u8g2_font_helvB24_tf
#define PF_BTN   u8g2_font_helvB18_tf
#define PF_INFO  u8g2_font_helvR14_tf
static void p4Bar(int pct)
{
  p4lcd::fill(112, 400, 800, 28, P_EDGE, false);
  p4lcd::fill(114, 402, 796, 24, P_BLACK, false);
  if (pct > 0) p4lcd::fill(114, 402, 796 * (pct > 100 ? 100 : pct) / 100, 24, P_ACCENT, false);
  p4lcd::flush(112, 400, 800, 28);
}
#endif

static void screen(const char * a, const char * b = "", const char * c = "", const char * d = "")
{
#ifdef TIDYOS_P4                        // the 7" screen: big text, not the OLED picture
  p4lcd::mirrorOn = false;
  p4lcd::fill(0, 0, p4lcd::W, p4lcd::H, P_BLACK);
  p4lcd::text(112, 150, a, PF_TITLE, P_INK, P_BLACK, 2, 800);
  p4lcd::text(112, 250, b, PF_BTN, P_INK, P_BLACK, 1, 800);
  p4lcd::text(112, 300, c, PF_INFO, P_DIM, P_BLACK, 1, 800);
  p4lcd::text(112, 340, d, PF_INFO, P_DIM, P_BLACK, 1, 800);
  return;
#endif
  oled.clearBuffer();
  oled.setFont(u8g2_font_6x12_tr);
  oled.drawStr(0, 11, a); oled.drawStr(0, 26, b); oled.drawStr(0, 41, c); oled.drawStr(0, 56, d);
  oled.sendBuffer();
}

static void startApp(const esp_partition_t * p, const char * name, bool shelfSafe = false)
{
  Serial.printf("[TidyBoot] starting %s%s\n", name, shelfSafe ? " (safe mode, no settings)" : "");
  Preferences pr;
  // safeshelf is one-shot: The Shelf reads+clears it at boot. Normal starts
  // clear it too, so a stale flag can never leak into an ordinary boot.
  if (pr.begin("tidyboot", false)) { pr.putString("last", p == s_shelf ? "shelf" : p == s_tidy ? "tidyos" : (std::string("x:") + name).c_str()); pr.putInt("safeshelf", shelfSafe ? 1 : 0); pr.end(); }
  screen("Starting", name);
  // otadata cleared first: if what starts never marks itself as good, the next restart finds no other choice
  // there and comes back to this menu (the "extra" slot's programs run once that way)
  if (const esp_partition_t * od = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_OTA, nullptr))
    esp_partition_erase_range(od, 0, od->size);
  esp_ota_set_boot_partition(p);
  delay(300);
  ESP.restart();
}

static bool mountCard(int cs, int miso, int clk, int mosi)
{
  sdSpi.begin(clk, miso, mosi, cs);
  for (int pin : { miso, mosi, cs }) gpio_pullup_en((gpio_num_t)pin);
  for (uint32_t hz : { 10000000u, 4000000u }) {
    if (SD.begin(cs, sdSpi, hz, "/sd", 2)) return true;
    SD.end();
  }
  sdSpi.end();
  return false;
}

// Heltec V4 MMC: a 4-bit SD/MMC reader on CLK 40, CMD 41, D0 42, D1 4, D2 38, D3 39 (The Shelf's -DSHELF_MMC wiring)
static bool mountMMC()
{
#if defined(TIDYOS_P4)                   // the board's own microSD slot (4-bit SD/MMC on the P4's fixed pins)
  SD_MMC.setPins(43, 44, 39, 40, 41, 42);
  if (SD_MMC.begin("/sd", false, false, SDMMC_FREQ_DEFAULT, 2) && SD_MMC.cardType() != CARD_NONE) return true;
  SD_MMC.end();
  if (SD_MMC.begin("/sd", true, false, SDMMC_FREQ_DEFAULT, 2) && SD_MMC.cardType() != CARD_NONE) return true;
  SD_MMC.end();
#elif !defined(TIDYOS_XIAO) && !defined(TIDYOS_V3) && !CONFIG_SPIRAM_MODE_OCT
  SD_MMC.setPins(40, 41, 42, 4, 38, 39);
  for (int pin : { 40, 41, 42, 4, 38, 39 }) gpio_pullup_en((gpio_num_t)pin);
  if (SD_MMC.begin("/sd", false, false, SDMMC_FREQ_DEFAULT, 2) && SD_MMC.cardType() != CARD_NONE) return true;
  SD_MMC.end();
  if (SD_MMC.begin("/sd", true, false, SDMMC_FREQ_DEFAULT, 2) && SD_MMC.cardType() != CARD_NONE) return true;
  SD_MMC.end();
#endif
  return false;
}

static std::string hexOf(const uint8_t * h)
{
  char b[65];
  for (int i = 0; i < 32; ++i) sprintf(b + i * 2, "%02x", h[i]);
  return std::string(b, 64);
}

// copies `f` into partition `p` with the OTA functions (checks the image as it goes)
static bool install(fs::File & f, const esp_partition_t * p, const char * name)
{
  size_t size = f.size();
  if (size < 65536 || size > p->size) { Serial.println("[TidyBoot] wrong size"); return false; }
  esp_ota_handle_t h;
  if (esp_ota_begin(p, size, &h) != ESP_OK) return false;
  static uint8_t buf[4096];
  size_t done = 0;
  int lastPct = -1;
  while (done < size) {
    int n = f.read(buf, std::min(sizeof(buf), size - done));
    if (n <= 0 || esp_ota_write(h, buf, n) != ESP_OK) { esp_ota_abort(h); return false; }
    done += n;
    if (PIN_LED >= 0) digitalWrite(PIN_LED, (millis() / 80) & 1);
    int pct = done * 100 / size;
#ifdef TIDYOS_P4
    if (lastPct < 0) screen("Installing", name, "", "Don't unplug it");
    if (pct != lastPct) { lastPct = pct; p4Bar(pct); }
#else
    if (pct != lastPct) { lastPct = pct; char b[24]; snprintf(b, sizeof(b), "%d%%", pct); screen("Installing", name, b, "Don't unplug it"); }
#endif
  }
  bool ok = esp_ota_end(h) == ESP_OK;
  if (PIN_LED >= 0) digitalWrite(PIN_LED, LOW);
  return ok;
}

static void note(const char * why)       // for TidyOS Pro to show after it starts (same as its old loader)
{
  if (s_card) { File l = s_cardFs->open("/tidyos/update.log", FILE_WRITE); if (l) { l.print(why); l.close(); return; } }
  Preferences p; if (p.begin("tidyload", false)) { p.putString("note", why); p.end(); }
}

static void tidyUpdate()
{
  if (!s_tidy) return;
  fs::FS * where = nullptr;
  if (s_card && s_cardFs->exists("/tidyos/update.bin")) where = s_cardFs;
  else if (s_ffat && FFat.exists("/tidyos/update.bin")) where = &FFat;
  if (!where) return;
  File f = where->open("/tidyos/update.bin", FILE_READ);
  if (!f) return;
  if (f.size() == 0) { f.close(); return; }           // emptied leftover
  std::string want;
  File s = where->open("/tidyos/update.sha", FILE_READ);
  if (s) { want = s.readString().c_str(); s.close(); }
  while (!want.empty() && (want.back() == '\n' || want.back() == '\r' || want.back() == ' ')) want.pop_back();
  screen("TidyOS Pro update", "Checking the file...");
  mbedtls_sha256_context c; uint8_t h[32]; static uint8_t buf[4096];
  mbedtls_sha256_init(&c); mbedtls_sha256_starts_ret(&c, 0);
  size_t n; while ((n = f.read(buf, sizeof(buf))) > 0) mbedtls_sha256_update_ret(&c, buf, n);
  mbedtls_sha256_finish_ret(&c, h);
  if (want.size() != 64 || hexOf(h) != want) {
    f.close();
    if (where == s_cardFs) s_cardFs->rename("/tidyos/update.bin", "/tidyos/update.bad"); else FFat.remove("/tidyos/update.bin");
    note("the update file was damaged - nothing changed");
    return;
  }
  f.seek(0);
  bool ok = install(f, s_tidy, "TidyOS Pro");
  f.close();
  where->remove("/tidyos/update.bin"); where->remove("/tidyos/update.sha"); where->remove("/tidyos/update.ver");
  note(ok ? "update installed" : "the update didn't go in - the old version is still there");
  if (ok || hasApp(s_tidy)) startApp(s_tidy, "TidyOS Pro");
}

static void shelfUpdate()
{
  if (!s_shelf) return;
  fs::FS * where = nullptr;
  if (s_card && s_cardFs->exists("/.shelf/update-app.bin")) where = s_cardFs;
  else if (s_ffat && FFat.exists("/.shelf/update-app.bin")) where = &FFat;
  if (!where) return;
  File f = where->open("/.shelf/update-app.bin", FILE_READ);
  uint8_t m = 0; f.read(&m, 1); f.seek(0);
  bool ok = m == 0xE9 && install(f, s_shelf, "The Shelf");
  f.close();
  where->remove("/.shelf/update-app.bin");
  if (ok || hasApp(s_shelf)) startApp(s_shelf, "The Shelf");
}

static void drawMenu(int sel, int secsLeft)
{
  oled.clearBuffer();
  oled.setFont(u8g2_font_6x12_tr);
  oled.drawStr(0, 10, "Start which one?");
  const char * names[2] = { "TidyOS Pro", "The Shelf" };
  for (int i = 0; i < 2; ++i) {
    int y = 16 + i * 16;
    if (i == sel) { oled.drawBox(0, y, 128, 15); oled.setDrawColor(0); }
    oled.setFont(u8g2_font_7x14B_tr);
    oled.drawStr(6, y + 12, names[i]);
    oled.setDrawColor(1);
  }
  oled.setFont(u8g2_font_5x8_tr);
#ifdef TIDYOS_P4
  char b[40]; snprintf(b, sizeof(b), "Tap one, or wait  %2ds", secsLeft);
#else
  char b[40]; snprintf(b, sizeof(b), "PRG: switch  hold: go  %2ds", secsLeft);
#endif
  oled.drawStr(0, 58, b);
  oled.drawFrame(0, 60, 128, 4);
  oled.drawBox(0, 60, 128 * secsLeft / COUNTDOWN_S, 4);
  oled.sendBuffer();
}

#ifdef TIDYOS_P4
// ---------------------------------------------------------------------------------------------------------------
// The ESP32-P4's touch menu: TidyOS Pro, The Shelf, and the .bin files in the card's Boot folder.
static const esp_partition_t * s_extra = nullptr;

struct Entry { std::string label, sub, file; int kind; size_t fileSize; time_t when; };   // kind 0 TidyOS, 1 Shelf, 2 file, 3 Tidbit 2, 4 Shelf Safe Mode
static std::vector<Entry> s_list;

// how long the app image inside a .bin file really is (a merged file has a lot more after it), and where it starts
struct BinInfo { size_t off = 0, len = 0; std::string why; };
static BinInfo checkBin(fs::File & f, size_t slot)
{
  BinInfo r;
  uint8_t h[24];
  f.seek(0);
  if (f.read(h, 24) != 24) { r.why = "it's empty"; return r; }
  if (h[0] != 0xE9 && f.size() > 0x10000 + 24) { f.seek(0x10000); f.read(h, 24); r.off = 0x10000; }   // a merged file: the app at 0x10000
  if (h[0] != 0xE9) { r.why = "it isn't a firmware file"; return r; }
  int chip = h[12] | h[13] << 8;
  if (chip != 0x12) { r.why = "it's made for a different chip, not the ESP32-P4"; return r; }
  size_t pos = 24;
  for (int s = 0; s < h[1]; ++s) {                       // each piece: 8 bytes (where it loads, how long), then the piece
    uint8_t sh[8];
    f.seek(r.off + pos);
    if (f.read(sh, 8) != 8) { r.why = "it's cut short"; return r; }
    pos += 8 + (sh[4] | sh[5] << 8 | sh[6] << 16 | (uint32_t)sh[7] << 24);
    if (r.off + pos > f.size()) { r.why = "it's cut short"; return r; }
  }
  pos = (pos + 1 + 15) & ~(size_t)15;                    // the checksum byte, rounded up to 16
  if (h[23]) pos += 32;                                  // and its SHA-256
  r.len = pos;
  if (r.off + r.len > f.size()) { r.why = "it's cut short"; return r; }
  if (r.len > slot) { char b[90]; snprintf(b, sizeof(b), "it's too big: %.1f MB (the slot holds %.1f MB)", r.len / 1048576.0, slot / 1048576.0); r.why = b; }
  return r;
}

static void findBins()
{
  if (!s_card || !s_extra) return;
  for (const char * dir : { "/Boot", "/boot", "/BOOT" }) {
    File d = s_cardFs->open(dir);
    if (!d || !d.isDirectory()) continue;
    for (File f = d.openNextFile(); f && s_list.size() < 40; f = d.openNextFile()) {
      std::string n = f.name();
      size_t sl = n.find_last_of('/'); if (sl != std::string::npos) n = n.substr(sl + 1);
      if (f.isDirectory() || n.empty() || n[0] == '.' || n.size() < 5) continue;
      std::string ext = n.substr(n.size() - 4); for (auto & c : ext) c = tolower(c);
      if (ext != ".bin") continue;
      char sub[80]; snprintf(sub, sizeof(sub), "From the SD card - %.1f MB - runs once, then back here", f.size() / 1048576.0);
      s_list.push_back({ n.substr(0, n.size() - 4), sub, std::string(dir) + "/" + n, 2, (size_t)f.size(), f.getLastWrite() });
    }
    break;
  }
}

static std::string partSha(const esp_partition_t * p)
{
  uint8_t h[32];
  if (esp_partition_get_sha256(p, h) != ESP_OK) return "";   // (also says no when there's no good app there)
  return hexOf(h);
}

static void runFile(const Entry & e)
{
  Preferences pr;
  std::string have, want = e.file + "|" + std::to_string(e.fileSize) + "|" + std::to_string((long long)e.when);
  if (pr.begin("tidyboot", true)) { have = pr.getString("xwhat", "").c_str(); std::string sha = pr.getString("xsha", "").c_str(); pr.end();
    if (have == want && !sha.empty() && partSha(s_extra) == sha) startApp(s_extra, e.label.c_str()); }   // already in the slot
  File f = s_cardFs->open(e.file.c_str(), FILE_READ);
  if (!f) { screen("Couldn't open", e.label.c_str(), "Is the card still in?"); delay(4000); ESP.restart(); }
  BinInfo bi = checkBin(f, s_extra->size);
  if (!bi.why.empty()) { f.close(); screen("Can't run that one", e.label.c_str(), ("Because " + bi.why + ".").c_str(), "Back to the menu in a moment..."); delay(6000); ESP.restart(); }
  Serial.printf("[TidyBoot] installing %s into the extra slot (%u bytes at %u)\n", e.file.c_str(), (unsigned)bi.len, (unsigned)bi.off);
  esp_ota_handle_t h;
  bool ok = esp_ota_begin(s_extra, bi.len, &h) == ESP_OK;
  static uint8_t buf[4096];
  size_t done = 0; int lastPct = -1;
  f.seek(bi.off);
  while (ok && done < bi.len) {
    int n = f.read(buf, std::min(sizeof(buf), bi.len - done));
    if (n <= 0 || esp_ota_write(h, buf, n) != ESP_OK) { esp_ota_abort(h); ok = false; break; }
    done += n;
    int pct = done * 100 / bi.len;
    if (lastPct < 0) screen("Installing", e.label.c_str(), "From the SD card into the extra slot", "Don't unplug it");
    if (pct != lastPct) { lastPct = pct; p4Bar(pct); }
  }
  f.close();
  if (ok) ok = esp_ota_end(h) == ESP_OK;                 // (checks the image)
  if (!ok) { if (pr.begin("tidyboot", false)) { pr.remove("xwhat"); pr.end(); }
             screen("That didn't go in", e.label.c_str(), "The file may be damaged.", "Back to the menu in a moment..."); delay(5000); ESP.restart(); }
  if (pr.begin("tidyboot", false)) { pr.putString("xwhat", want.c_str()); pr.putString("xsha", partSha(s_extra).c_str()); pr.end(); }
  startApp(s_extra, e.label.c_str());
}

// Tidbit 2 (hardwaremack-prog/Tidbit) in the extra slot, put there by the web flasher's triple boot: it carries
// this line near its start, so look for it in the slot's first megabyte
static bool hasTidbit2()
{
  if (!hasApp(s_extra)) return false;
  static const char mark[] = "TIDBIT2-APP-MARK:";
  const size_t ml = sizeof(mark) - 1, lim = std::min((size_t)0x100000, (size_t)s_extra->size);
  static uint8_t buf[4096 + 32];
  size_t keep = 0;
  for (size_t off = 0; off < lim; off += 4096) {
    if (esp_partition_read(s_extra, off, buf + keep, 4096) != ESP_OK) return false;
    size_t n = keep + 4096;
    for (size_t i = 0; i + ml <= n; ++i) if (buf[i] == 'T' && !memcmp(buf + i, mark, ml)) return true;
    keep = ml - 1;
    memmove(buf, buf + n - keep, keep);
  }
  return false;
}

static void runEntry(const Entry & e)
{
  if (e.kind == 0) startApp(s_tidy, "TidyOS Pro");
  else if (e.kind == 1) startApp(s_shelf, "The Shelf");
  else if (e.kind == 4) startApp(s_shelf, "The Shelf Safe Mode", true);
  else if (e.kind == 3) startApp(s_extra, "Tidbit 2");
  else runFile(e);
}

// ---- drawing
static const int ROWS = 5, L_X = 40, L_Y = 92, L_H = 80, TW_FULL = 944, TW_SCROLL = 832;
static const p4lcd::Btn bUp = { 892, 92, 92, 190 }, bDown = { 892, 298, 92, 190 }, bCount = { 664, 512, 320, 66 };
static const int CHOICES[] = { 3, 5, 10, 30, 0 };         // countdown seconds (0: wait for a tap)

static p4lcd::Btn tileRect(int row) { return { L_X, L_Y + row * L_H, (int)s_list.size() > ROWS ? TW_SCROLL : TW_FULL, L_H - 10 }; }
static void drawTile(int i, int top, int sel, bool pressed)
{
  int row = i - top;
  if (row < 0 || row >= ROWS || i >= (int)s_list.size()) return;
  p4lcd::Btn b = tileRect(row);
  uint16_t face = pressed ? P_INK : i == sel ? P_ACCENT : P_FACE, ink = pressed ? P_BLACK : P_INK;
  p4lcd::fill(b.x, b.y, b.w, b.h, i == sel ? P_INK : P_EDGE, false);
  p4lcd::fill(b.x + 3, b.y + 3, b.w - 6, b.h - 6, face, false);
  p4lcd::flush(b.x, b.y, b.w, b.h);
  p4lcd::text(b.x + 24, b.y + 10, s_list[i].label.c_str(), PF_BTN, ink, face, 1, b.w - 48);
  p4lcd::text(b.x + 24, b.y + 42, s_list[i].sub.c_str(), PF_INFO, pressed ? P_BLACK : P_DIM, face, 1, b.w - 48);
}
static void drawCountBtn(int cd, bool pressed)
{
  char t[40];
  if (cd) snprintf(t, sizeof(t), "Countdown: %d s", cd); else snprintf(t, sizeof(t), "Countdown: off");
  p4lcd::button(bCount, t, PF_BTN, pressed ? P_INK : P_FACE, pressed ? P_BLACK : P_INK, P_EDGE);
}
static void drawCount(int sel, int cd, int msLeft)
{
  p4lcd::fill(40, 512, 600, 66, P_BLACK, false);
  char t[120];
  if (cd) snprintf(t, sizeof(t), "Starting %s in %d s", s_list[sel].label.c_str(), (msLeft + 999) / 1000);
  else snprintf(t, sizeof(t), "Tap one to start it");
  p4lcd::text(40, 516, t, PF_BTN, P_INK, P_BLACK, 1, 600);
  if (cd) {
    p4lcd::fill(40, 556, 600, 14, P_EDGE, false);
    p4lcd::fill(42, 558, 596, 10, P_BLACK, false);
    p4lcd::fill(42, 558, 596 * msLeft / (cd * 1000), 10, P_ACCENT, false);
  }
  p4lcd::flush(40, 512, 600, 66);
}
static void drawAll(int top, int sel, int cd)
{
  p4lcd::fill(0, 0, p4lcd::W, p4lcd::H, P_BLACK);
  p4lcd::text(40, 22, "Start which one?", PF_TITLE, P_INK, P_BLACK, 1, 900);
  for (int i = top; i < top + ROWS; ++i) drawTile(i, top, sel, false);
  if ((int)s_list.size() > ROWS) {
    p4lcd::button(bUp, "Up", PF_BTN, top > 0 ? P_FACE : P_BLACK, top > 0 ? P_INK : P_EDGE, P_EDGE);
    p4lcd::button(bDown, "Down", PF_BTN, top + ROWS < (int)s_list.size() ? P_FACE : P_BLACK, top + ROWS < (int)s_list.size() ? P_INK : P_EDGE, P_EDGE);
  }
  drawCountBtn(cd, false);
}

static void p4Menu(const String & last)
{
  if (hasApp(s_tidy)) s_list.push_back({ "TidyOS Pro", "The desktop: apps, games, Builder, files and the web", "", 0, 0, 0 });
  if (hasApp(s_shelf)) s_list.push_back({ "The Shelf", "Files, music and messages for your home network", "", 1, 0, 0 });
  if (hasApp(s_shelf)) s_list.push_back({ "Safe Mode (no settings)", "The Shelf bare: own Wi-Fi only, settings ignored, nothing erased", "", 4, 0, 0 });
  if (hasTidbit2()) s_list.push_back({ "Tidbit 2", "Tidbit's pages, games and music on the big screen", "", 3, 0, 0 });
  findBins();
  if (s_list.empty()) { screen("Nothing to start", "", "Install from the TidyOS Pro web page,", "or put ESP32-P4 .bin files in a Boot folder on the card"); for (;;) delay(1000); }
  if (s_list.size() == 1 && s_list[0].kind != 2) runEntry(s_list[0]);   // only one system and no files: no need to ask

  int sel = 0;
  for (size_t i = 0; i < s_list.size(); ++i) {
    const Entry & e = s_list[i];
    if ((e.kind == 0 && last == "tidyos") || (e.kind == 1 && last == "shelf") || ((e.kind == 2 || e.kind == 3) && last == ("x:" + e.label).c_str())) sel = i;
  }
  Preferences pr;
  int cd = 5;
  if (pr.begin("tidyboot", true)) { cd = pr.getInt("countdown", 5); pr.end(); }
  int top = sel >= ROWS ? sel - ROWS + 1 : 0;
  drawAll(top, sel, cd);
  uint32_t t0 = millis(), downAt = 0;
  bool wasDown = digitalRead(PIN_PRG) == LOW, fingerWas = false;
  int pressed = -1;                     // -1 none, 0.. a tile, 100 up, 101 down, 102 countdown
  int lastShown = -1;
  for (;;) {
    int msLeft = cd ? cd * 1000 - (int)(millis() - t0) : 1;
    if (cd && msLeft <= 0) break;
    if (cd && msLeft / 100 != lastShown) { lastShown = msLeft / 100; drawCount(sel, cd, msLeft); }
    else if (!cd && lastShown != -2) { lastShown = -2; drawCount(sel, cd, 0); }
    // the BOOT button: a short press moves down the list, held for a second starts the one picked
    bool down = digitalRead(PIN_PRG) == LOW;
    if (down && !wasDown) downAt = millis();
    if (down && downAt && millis() - downAt > 1000) break;
    if (!down && wasDown && downAt && millis() - downAt < 1000) {
      int old = sel; sel = (sel + 1) % s_list.size(); t0 = millis();
      if (sel < top || sel >= top + ROWS) { top = sel < top ? sel : sel - ROWS + 1; drawAll(top, sel, cd); }
      else { drawTile(old, top, sel, false); drawTile(sel, top, sel, false); }
      lastShown = -1;
    }
    if (!down) downAt = 0;
    wasDown = down;
    // the touch screen: a tap starts a tile (when the finger lifts on it)
    int px, py;
    bool finger = p4lcd::touchPanel(px, py);
    if (finger && !fingerWas) {
      pressed = -1;
      for (int r = 0; r < ROWS && top + r < (int)s_list.size(); ++r) if (p4lcd::inBtn(tileRect(r), px, py)) pressed = top + r;
      if ((int)s_list.size() > ROWS && p4lcd::inBtn(bUp, px, py) && top > 0) pressed = 100;
      if ((int)s_list.size() > ROWS && p4lcd::inBtn(bDown, px, py) && top + ROWS < (int)s_list.size()) pressed = 101;
      if (p4lcd::inBtn(bCount, px, py)) pressed = 102;
      if (pressed >= 0 && pressed < 100) drawTile(pressed, top, sel, true);
      if (pressed == 102) drawCountBtn(cd, true);
    }
    if (!finger && fingerWas && pressed >= 0) {
      int p = pressed; pressed = -1;
      bool on = false;
      if (p < 100) on = p4lcd::inBtn(tileRect(p - top), px, py);
      else on = p4lcd::inBtn(p == 100 ? bUp : p == 101 ? bDown : bCount, px, py);
      if (p < 100) {
        if (on) { sel = p; drawTile(p, top, sel, true); runEntry(s_list[p]); }
        drawTile(p, top, sel, false);
      } else if (p == 100 && on) { top = std::max(0, top - ROWS); drawAll(top, sel, cd); }
      else if (p == 101 && on) { top = std::min((int)s_list.size() - ROWS, top + ROWS); drawAll(top, sel, cd); }
      else if (p == 102) {
        if (on) {
          int k = 0; while (k < 4 && CHOICES[k] != cd) ++k;
          cd = CHOICES[(k + 1) % 5];
          if (pr.begin("tidyboot", false)) { pr.putInt("countdown", cd); pr.end(); }
        }
        drawCountBtn(cd, false);
      }
      t0 = millis(); lastShown = -1;    // a touch starts the count again
    }
    fingerWas = finger;
    delay(15);
  }
  runEntry(s_list[sel]);
}
#endif

void setup()
{
  Serial.begin(115200);
  delay(50);
  Serial.println("\n[TidyBoot] boot menu");
  { extern bool loopTaskWDTEnabled; loopTaskWDTEnabled = false; esp_rom_printf("[tidyboot] boot menu 3.6.31 setup, loopTaskWDTEnabled=%d\n", (int)loopTaskWDTEnabled); }
  {                                   // why the chip started, for TidyOS: it always starts from here with a "restart"
    Preferences p;                    // (a brownout or crash would otherwise look like an ordinary restart there)
    if (p.begin("tidyboot", false)) { p.putInt("rr", (int)esp_reset_reason()); p.end(); }
  }
  if (PIN_LED >= 0) { pinMode(PIN_LED, OUTPUT); digitalWrite(PIN_LED, LOW); }
  pinMode(PIN_PRG, INPUT_PULLUP);
  if (PIN_VEXT >= 0) { pinMode(PIN_VEXT, OUTPUT); digitalWrite(PIN_VEXT, LOW); }   // screen power on
  delay(60);
#ifdef TIDYOS_P4
  p4lcd::begin(); p4lcd::touchBegin();
#endif
#ifdef TIDYOS_XIAO
  {                                   // an OLED plugged straight onto D2-D5 (TidyOS Pro's "Inline" setting): D2 + D3
    Preferences p;                    // power it, SCL is D4 and SDA D5 (see oledPower() in TidyOS Pro's oled.cpp)
    int in = 0;
    if (p.begin("tidyos", true)) { if (p.getBool("oledon", true) && !p.getBool("vga", true)) in = p.getInt("opins", 0); p.end(); }
    if (in == 1 || in == 2) {
      int gnd = in == 2 ? 4 : 3, vcc = in == 2 ? 3 : 4;
      for (int g : { gnd, vcc }) { pinMode(g, OUTPUT); digitalWrite(g, LOW); gpio_set_drive_capability((gpio_num_t)g, GPIO_DRIVE_CAP_3); }
      digitalWrite(vcc, HIGH);
      u8x8_SetPin_HW_I2C(oled.getU8x8(), OLED_RST, 5, 6);
      delay(100);
    }
  }
#endif
  oled.begin(); oled.setContrast(200);

  s_tidy  = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, "tidyos");
  s_shelf = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, "shelf");
#ifdef TIDYOS_P4
  s_extra = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, "extra");
#endif

  // updates first (the card in either wiring; The Shelf may keep its update in internal storage)
#if defined(TIDYOS_P4)
  if (mountMMC()) { s_card = true; s_cardFs = &SD_MMC; }
#elif defined(TIDYOS_XIAO)
  pinMode(41, OUTPUT); digitalWrite(41, HIGH);                       // the LoRa radio's chip select: off the shared bus
  s_card = mountCard(44, 8, 7, 9);                                    // CS D7, MISO D9, CLK D8, MOSI D10
#else
  s_card = mountCard(4, 6, 47, 48) || mountCard(42, 39, 40, 41);
  if (!s_card && mountMMC()) { s_card = true; s_cardFs = &SD_MMC; Serial.println("[TidyBoot] card on the 4-bit SD/MMC reader"); }
#endif
  s_ffat = FFat.begin(false, "/ffat", 2, "ffat");
  tidyUpdate();
  shelfUpdate();

  bool haveT = hasApp(s_tidy), haveS = hasApp(s_shelf);
#ifndef TIDYOS_P4                       // (the P4's menu also has the card's .bin files: it decides for itself)
  if (!haveT && !haveS) { screen("No system installed", "", "Install from the", "TidyOS Pro web page"); for (;;) delay(1000); }
  if (haveT != haveS) startApp(haveT ? s_tidy : s_shelf, haveT ? "TidyOS Pro" : "The Shelf");
#endif

  Preferences pr;
  String last = "tidyos", once = "";
  if (pr.begin("tidyboot", false)) { last = pr.getString("last", "tidyos"); once = pr.getString("once", ""); if (once.length()) pr.remove("once"); pr.end(); }
  if (once == "shelf" && haveS) startApp(s_shelf, "The Shelf");     // asked for from the other system ("Switch to ...")
  if (once == "shelf-safe" && haveS) startApp(s_shelf, "The Shelf Safe Mode", true);
  if (once == "tidyos" && haveT) startApp(s_tidy, "TidyOS Pro");
  int sel = last == "shelf" ? 1 : 0;
  if (esp_sleep_get_wakeup_cause() != ESP_SLEEP_WAKEUP_UNDEFINED && (sel ? haveS : haveT))   // woken from deep sleep: back to where it was
    startApp(sel ? s_shelf : s_tidy, sel ? "The Shelf" : "TidyOS Pro");
#ifdef TIDYOS_P4
  p4Menu(last);
#endif

  uint32_t t0 = millis(), downAt = 0;
  bool wasDown = digitalRead(PIN_PRG) == LOW;                        // still held from waking it: ignore until let go
  int shown = -1;
  for (;;) {
    int left = COUNTDOWN_S - (int)((millis() - t0) / 1000);
    if (left <= 0) break;
    bool down = digitalRead(PIN_PRG) == LOW;
    if (down && !wasDown) downAt = millis();
    if (down && downAt && millis() - downAt > 1000) break;            // held: start now
    if (!down && wasDown && downAt && millis() - downAt < 1000) { sel ^= 1; t0 = millis(); shown = -1; }   // pressed: switch, restart the count
    if (!down) downAt = 0;
    wasDown = down;
    if (left * 10 + sel != shown) { shown = left * 10 + sel; drawMenu(sel, left); }
#ifdef TIDYOS_P4
    {                                 // 7" touch screen: tap a name to start it (rows at 16-31 and 32-47 of the picture)
      int tx, ty;
      if (p4lcd::touch(tx, ty) && ty >= 14 && ty < 50) { int pick = ty < 32 ? 0 : 1; drawMenu(pick, left); startApp(pick ? s_shelf : s_tidy, pick ? "The Shelf" : "TidyOS Pro"); }
    }
#endif
    delay(15);
  }
  startApp(sel ? s_shelf : s_tidy, sel ? "The Shelf" : "TidyOS Pro");
}

void loop() {}

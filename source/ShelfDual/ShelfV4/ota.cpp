// The Shelf for Heltec V4 - update the firmware over Wi-Fi.
//
//   GET  /update                     the update page. It's built into the firmware, not the web
//                                    app, so it still works if a web-app update gets cut off.
//   GET  /api/board/update/info      version, which firmware this is, and where things live
//   POST /api/board/update/app       raw body = the new app (ShelfV4.ino.bin): written to the
//                                    spare app slot, which becomes the one that starts next
//   POST /api/board/update/www       raw body = the new web app image (the "www" partition)
//   POST /api/board/update/restart
//
// The page downloads both pieces from the installer site (or slices them out of an installer
// .bin you pick) and sends them here. Boards installed before 1.9.0 have one app slot, so the
// first update to 1.9.0 has to go over USB from the installer page.
#include "shelf.h"
#ifdef SHELF_DUALBOOT
  #define SHELF_OTA_BASE "https://wrmichael.github.io/Tidy-Pro-Plus/shelf/"   // dual-boot builds live with Tidy Pro Plus
#else
  #define SHELF_OTA_BASE "https://hardwaremack-prog.github.io/The-Shelf-Heltec-V4900mhzMesh/"
#endif
#include <Update.h>
#include <LittleFS.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include "esp_random.h"
#if CONFIG_IDF_TARGET_ESP32
#include <esp32/rom/miniz.h>
#elif CONFIG_IDF_TARGET_ESP32P4
#include "miniz.h"
#else
#include <esp32s3/rom/miniz.h>
#endif
#include <esp_ota_ops.h>
#include <esp_partition.h>

#if defined(SHELF_DUALBOOT) && defined(SHELF_P4)
  #define FW_ID "shelf-p4-dual"
#elif defined(SHELF_DUALBOOT) && defined(SHELF_MMC)
  #define FW_ID "shelf-v4-mmc-dual"
#elif defined(SHELF_DUALBOOT) && CONFIG_SPIRAM_MODE_OCT
  #define FW_ID "shelf-v4-r8-dual"
#elif defined(SHELF_DUALBOOT)
  #define FW_ID "shelf-v4-dual"
#elif defined(SHELF_ESP32)
  #define FW_ID "shelf-esp32"
#elif defined(SHELF_XIAO)
  #define FW_ID "shelf-xiao"
#elif defined(SHELF_V3)
  #define FW_ID "shelf-v3"
#elif defined(SHELF_MMC)
  #define FW_ID "shelf-v4-mmc"
#elif CONFIG_SPIRAM_MODE_OCT
  #define FW_ID "shelf-v4-r8"
#else
  #define FW_ID "shelf-v4"
#endif

volatile int otaPercent = -1;        // shown on the board's screen while an update is written
volatile char otaWhat = 0;           // 'a' app, 'w' web app

static const uint32_t OTA_MAGIC = 0x0E7A0E7A;
struct OtaReq { uint32_t magic; bool ok; char err[120]; };
static AsyncWebServerRequest* otaOwner = nullptr;

bool isOtaUpload(const String& url) { return url == "/api/board/update/app" || url == "/api/board/update/www"; }

static const esp_partition_t* wwwPart() { return esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, "www"); }

// A plain ESP32 has no room for a second copy of the firmware: the new one is saved on the
// microSD card and a small loader in the second slot (ShelfLoader/) installs it on restart.
#if defined(SHELF_DUALBOOT)
  // dual boot: the other app slot is TidyOS Pro's, so the new firmware is saved (on the card, or
  // in internal storage) and the boot menu installs it into The Shelf's own slot on restart
  #define OTA_VIA_CARD 1
  #define CARD_UPDATE "/.shelf/update-app.bin"
  static File cardFile;
  static uint8_t* cardBuf = nullptr; static size_t cardFill = 0; static uint32_t cardSynced = 0;
  static const esp_partition_t* shelfPart() { return esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, "shelf"); }
  static const esp_partition_t* loaderPart() { return esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, "menu"); }
#elif defined(SHELF_ESP32)
  #define OTA_VIA_CARD 1
  #define CARD_UPDATE "/.shelf/update-app.bin"
  static File cardFile;
  static uint8_t* cardBuf = nullptr; static size_t cardFill = 0; static uint32_t cardSynced = 0;
  static const esp_partition_t* shelfPart() { return esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, nullptr); }
  static const esp_partition_t* loaderPart() { return esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_1, nullptr); }
#endif
static bool toCard = false;

static void fail(OtaReq* q, const String& why) {
  if (!q->err[0]) strlcpy(q->err, why.c_str(), sizeof q->err);
  if (Update.isRunning()) Update.abort();
#ifdef OTA_VIA_CARD
  if (toCard) { if (cardFile) cardFile.close(); store->remove(CARD_UPDATE); }
#endif
  toCard = false;
  otaOwner = nullptr; otaPercent = -1;
}

#ifdef OTA_VIA_CARD
static bool cardBegin(OtaReq* q, size_t total) {
  const esp_partition_t* app = shelfPart();
  if (!loaderPart() || !app) { fail(q, "This board needs one USB install of 1.9.1 or later from the installer page first."); return false; }
#ifndef SHELF_DUALBOOT
  if (!onSD) { fail(q, "Fit the microSD card first: the update is saved there before it's installed."); return false; }
#endif
  if (total > app->size) { fail(q, "That firmware is too big for this board. Is it the right board's file?"); return false; }
  mkdirs("/.shelf"); store->remove(CARD_UPDATE);
  cardFile = store->open(CARD_UPDATE, FILE_WRITE);
  if (!cardBuf) cardBuf = (uint8_t*)malloc(8192);
  if (!cardFile || !cardBuf) { fail(q, "Couldn't save the update on the card."); return false; }
  cardFill = 0; cardSynced = 0; toCard = true;
  return true;
}
static void cardWrite(OtaReq* q, uint8_t* data, size_t len, size_t index, size_t total) {
  while (len) {                                                  // 8 KB at a time, retrying a refused block
    size_t n = std::min(len, (size_t)8192 - cardFill);
    memcpy(cardBuf + cardFill, data, n); cardFill += n; data += n; len -= n; index += n;
    if (cardFill == 8192 || index >= total) {
      if (!writeBlockRetry(cardFile, CARD_UPDATE, cardBuf, cardFill, cardSynced)) { fail(q, "The card didn't take the update. Try again, or try another card."); return; }
      cardFill = 0;
    }
  }
  otaPercent = total ? (int)(index * 100 / total) : 100;
  if (index < total) return;
  cardFile.close();
  File chk = store->open(CARD_UPDATE, FILE_READ); size_t got = chk ? chk.size() : 0; uint8_t m = 0; if (chk) { chk.read(&m, 1); chk.close(); }
  if (got != total || m != 0xE9) { fail(q, "The update didn't save properly on the card. Try again."); return; }
  // start in the loader next time: it installs the file and starts The Shelf again
  if (esp_ota_set_boot_partition(loaderPart()) != ESP_OK) { fail(q, "Couldn't hand over to the loader."); return; }
  q->ok = true; toCard = false; otaOwner = nullptr; otaPercent = -1;
}
#endif

void otaBody(AsyncWebServerRequest* r, uint8_t* data, size_t len, size_t index, size_t total) {
  OtaReq* q = (OtaReq*)r->_tempObject;
  if (index == 0) {
    if (q) return;
    q = (OtaReq*)calloc(1, sizeof(OtaReq));
    if (!q) return;
    q->magic = OTA_MAGIC; r->_tempObject = q;
    if (!canWrite(r)) { fail(q, "The Shelf is in read-only mode. Unlock write mode first."); return; }
    if (r->client()) r->client()->setRxTimeout(30);
    if (Update.isRunning()) Update.abort();                      // an earlier update that was cut off
    toCard = false;
    bool www = r->url().endsWith("/www");
    if (www) {
      const esp_partition_t* p = wwwPart();
      if (!p) { fail(q, "This board has no web app area. Install from the installer page over USB."); return; }
      if (total > p->size) { fail(q, "That web app image is too big for this board."); return; }
      LittleFS.end();                                            // it's about to be rewritten
      if (!Update.begin(total, U_SPIFFS)) { fail(q, String("Couldn't start: ") + Update.errorString()); return; }
    } else {
#ifdef OTA_VIA_CARD
      if (!cardBegin(q, total)) return;
#else
      const esp_partition_t* next = esp_ota_get_next_update_partition(nullptr);
      if (!next || next == esp_ota_get_running_partition()) {
        fail(q, "This board has one firmware slot. Install 1.9.0 or later once over USB from the installer page; after that it updates over Wi-Fi.");
        return;
      }
      if (total > next->size) { fail(q, "That firmware is too big for this board. Is it the right board's file?"); return; }
      if (!Update.begin(total, U_FLASH)) { fail(q, String("Couldn't start: ") + Update.errorString()); return; }
#endif
    }
    otaOwner = r; otaWhat = www ? 'w' : 'a'; otaPercent = 0;
    screenWake();
  }
  if (!q || q->err[0] || otaOwner != r) return;
#ifdef OTA_VIA_CARD
  if (toCard) { cardWrite(q, data, len, index, total); return; }
#endif
  if (Update.write(data, len) != len) { fail(q, String("Writing failed: ") + Update.errorString()); return; }
  otaPercent = total ? (int)((index + len) * 100 / total) : 100;
  if (index + len >= total) {
    if (!Update.end(true)) { fail(q, String("The new ") + (otaWhat == 'w' ? "web app" : "firmware") + " didn't check out: " + Update.errorString()); return; }
    q->ok = true; otaOwner = nullptr; otaPercent = -1;
  }
}

// ---------------------------------------------------------------- on-device update
// Settings > System (P4 touch screen): the board fetches ota/<id>.json from
// SHELF_OTA_BASE itself, then streams each .gz through the ROM inflate into
// the same places the web /update page sends them: www straight to its
// partition, the app to the card for the boot menu to install on restart.
// Runs on its own task (TLS needs the stack); the screen polls the status.
static volatile bool devBusy = false, devAvail = false;
static volatile int devPct = -1;
static char devStatus[128] = "Not checked yet.";
static char devLatest[24] = "";
static char devApp[64] = "", devWww[64] = "";
static uint32_t devAppSize = 0, devWwwSize = 0;
static bool devChecked = false;

bool otaDeviceBusy() { return devBusy; }
bool otaDeviceAvailable() { return devAvail; }
int otaDevicePercent() { return devPct; }
String otaDeviceStatus() { return String(devStatus); }
String otaDeviceLatest() { return String(devLatest); }
static void devSay(const String& s) {
  strlcpy(devStatus, s.c_str(), sizeof devStatus);
  Serial.printf("[ota] %s\n", devStatus);
}
static bool devNewer(const char* a, const char* b) {   // is a newer than b? ("1.22.23")
  int x[3] = {0,0,0}, y[3] = {0,0,0};
  sscanf(a, "%d.%d.%d", &x[0], &x[1], &x[2]);
  sscanf(b, "%d.%d.%d", &y[0], &y[1], &y[2]);
  for (int i = 0; i < 3; i++) if (x[i] != y[i]) return x[i] > y[i];
  return false;
}
static String devBust(const String& url) {
  // GitHub Pages/CDN caches ota/*.json and the same-named .gz files for
  // minutes: a check right after publish saw the old version until a
  // reboot (really, until the cache aged out) -- Wayne 2026-12-22.
  return url + "?t=" + String((unsigned)millis()) + "-" + String((unsigned)esp_random());
}
static bool devHttpBegin(HTTPClient& http, WiFiClientSecure& tls, const String& url) {
  http.setTimeout(20000);
  http.addHeader("Cache-Control", "no-cache");
  http.setUserAgent("TheShelf/" FW_VERSION " (on-device update)");
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
#if !defined(SHELF_P4)                                // P4: TLS memory comes from PSRAM, keep the reserve
  shelfReleaseHeapReserve("OTA TLS");
#endif
  tls.setInsecure(); tls.setHandshakeTimeout(15);
  return http.begin(tls, url);
}
static bool devCheck() {
  if (WiFi.status() != WL_CONNECTED) { devSay("Not on Wi-Fi - join a network first (Settings > Network)."); return false; }
  devSay("Checking for an update...");
  HTTPClient http; WiFiClientSecure tls;
  String url = devBust(String(SHELF_OTA_BASE) + "ota/" FW_ID ".json");
  if (!devHttpBegin(http, tls, url)) { devSay("Couldn't start the check."); return false; }
  int code = http.GET();
  if (code != 200) { http.end(); devSay("Check failed: the update site answered " + String(code) + "."); return false; }
  JsonDocument doc;
  DeserializationError e = deserializeJson(doc, http.getStream());
  http.end();
  if (e || !doc["version"].is<const char*>()) { devSay("Check failed: couldn't read the update list."); return false; }
  strlcpy(devLatest, doc["version"] | "", sizeof devLatest);
  strlcpy(devApp, doc["app"] | "", sizeof devApp);
  strlcpy(devWww, doc["www"] | "", sizeof devWww);
  devAppSize = doc["appSize"] | 0;
  devWwwSize = doc["wwwSize"] | 0;
  devChecked = true;
  devAvail = devNewer(devLatest, FW_VERSION);
  devSay(devAvail ? String("v") + devLatest + " is ready to install (this board: v" FW_VERSION ")."
                  : String("Up to date: v" FW_VERSION " is the newest."));
  return true;
}
// Stream one .gz from the update site, gunzip on the fly, hand each piece to
// sink(). Progress maps onto [lo,hi] of the whole install. Exact output size
// must match wantSize (from the JSON) or the piece is rejected.
typedef bool (*DevSink)(void* ctx, const uint8_t* data, size_t len);
static bool devFetchGz(const char* file, uint32_t wantSize, int lo, int hi,
                       DevSink sink, void* ctx, const char* what) {
  HTTPClient http; WiFiClientSecure tls;
  String url = devBust(String(SHELF_OTA_BASE) + "ota/" + file);
  if (!devHttpBegin(http, tls, url)) { devSay(String("Couldn't start downloading the ") + what + "."); return false; }
  int code = http.GET();
  if (code != 200) { http.end(); devSay(String("Download failed: the update site answered ") + code + " for the " + what + "."); return false; }
  WiFiClient* s = http.getStreamPtr();
  int total = http.getSize();                       // compressed bytes, may be -1
  tinfl_decompressor* d = (tinfl_decompressor*)heap_caps_malloc(sizeof(tinfl_decompressor), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  uint8_t* dict = (uint8_t*)heap_caps_malloc(TINFL_LZ_DICT_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  uint8_t* in = (uint8_t*)malloc(8192);
  bool ok = d && dict && in;
  if (!ok) devSay("Out of memory for the update.");
  size_t inAvail = 0, inPos = 0, dictOfs = 0;
  uint32_t got = 0, out = 0, lastData = millis();
  int hdr = 0;                                       // gzip header bytes still to skip
  bool hdrDone = false, streamDone = false;
  if (ok) tinfl_init(d);
  while (ok && !streamDone) {
    if (inAvail == 0) {
      int n = s->available();
      if (n <= 0) {
        if (!http.connected() && s->available() <= 0) { ok = false; devSay(String("The download dropped partway (") + what + "). Try again."); break; }
        if (millis() - lastData > 30000) { ok = false; devSay(String("The download stalled (") + what + "). Try again."); break; }
        delay(5); continue;
      }
      n = s->read(in, std::min(n, 8192));
      if (n <= 0) { delay(5); continue; }
      inAvail = n; inPos = 0; got += n; lastData = millis();
      if (!hdrDone) {                                // parse/skip the gzip header once
        if (got == (uint32_t)n) {                    // first chunk holds the header
          if (n < 18 || in[0] != 0x1f || in[1] != 0x8b || in[2] != 8) { ok = false; devSay(String("That ") + what + " download wasn't gzip."); break; }
          uint8_t flg = in[3]; size_t p = 10;
          if (flg & 4) { if (p + 2 > (size_t)n) { ok = false; break; } p += 2 + (in[p] | (in[p+1] << 8)); }
          if (flg & 8) { while (p < (size_t)n && in[p]) p++; p++; }
          if (flg & 16) { while (p < (size_t)n && in[p]) p++; p++; }
          if (flg & 2) p += 2;
          if (p >= (size_t)n) { ok = false; devSay("Bad gzip header."); break; }
          hdr = (int)p;
        }
        inPos += hdr; inAvail -= hdr; hdrDone = true;
        if (inAvail == 0) continue;
      }
      devPct = total > 0 ? lo + (int)((hi - lo) * (int64_t)got / total)
                         : lo + (int)((hi - lo) * (int64_t)out / (wantSize ? wantSize : 1));
      if (devPct > hi) devPct = hi;
    }
    size_t inBytes = inAvail, outBytes = TINFL_LZ_DICT_SIZE - dictOfs;
    tinfl_status st = tinfl_decompress(d, in + inPos, &inBytes, dict, dict + dictOfs, &outBytes,
                                       TINFL_FLAG_HAS_MORE_INPUT);
    inPos += inBytes; inAvail -= inBytes;
    if (outBytes) {
      if (!sink(ctx, dict + dictOfs, outBytes)) { ok = false; break; }
      out += outBytes;
      if (out > wantSize) { ok = false; devSay(String("The ") + what + " is bigger than the update list says. Stopped."); break; }
    }
    dictOfs = (dictOfs + outBytes) & (TINFL_LZ_DICT_SIZE - 1);
    if (st == TINFL_STATUS_DONE) streamDone = true;
    else if (st < 0) { ok = false; devSay(String("The ") + what + " download was corrupt. Try again."); }
    else if (st == TINFL_STATUS_NEEDS_MORE_INPUT && inAvail == 0) { /* loop reads more */ }
    else if (!inBytes && !outBytes) delay(1);
  }
  http.end();
  free(d); free(dict); free(in);
  if (ok && out != wantSize) { devSay(String("The ") + what + " download was incomplete (" + out + " of " + wantSize + " bytes). Try again."); ok = false; }
  return ok;
}
static bool devSinkWww(void*, const uint8_t* data, size_t len) {
  if (Update.write((uint8_t*)data, len) != len) { devSay(String("Writing the web app failed: ") + Update.errorString()); return false; }
  return true;
}
struct DevCardCtx { OtaReq q; size_t index; size_t total; };
static bool devSinkApp(void* c, const uint8_t* data, size_t len) {
  DevCardCtx* x = (DevCardCtx*)c;
#ifdef OTA_VIA_CARD
  FsGuard g;
  cardWrite(&x->q, (uint8_t*)data, len, x->index, x->total);
  x->index += len;
  if (x->q.err[0]) { devSay(x->q.err); return false; }
  return true;
#else
  (void)x; (void)data; (void)len;
  devSay("This board updates from the web page (/update).");
  return false;
#endif
}
static bool devInstall() {
  if (!devCheck()) return false;   // always fresh: a pre-publish check must not pin the old version
  if (!devApp[0] || !devAppSize) { devSay("The update list has no firmware for this board."); return false; }
  if (otaPercent >= 0) { devSay("A web update is already running."); return false; }
#ifdef OTA_VIA_CARD
  if (!loaderPart() || !shelfPart()) { devSay("This board needs one USB install first."); return false; }
  if (devAppSize > shelfPart()->size) { devSay("That firmware is too big for this board."); return false; }
#endif
  devPct = 0; otaWhat = 'w'; otaPercent = 0; screenWake();
  // web app first (straight to flash), then firmware to the card - same
  // order as the web /update page, so a cut-off still leaves a working board
  if (devWww[0] && devWwwSize) {
    const esp_partition_t* p = wwwPart();
    if (!p || devWwwSize > p->size) { devSay("The web app doesn't fit this board."); otaPercent = -1; devPct = -1; return false; }
    devSay(String("Downloading the web app (v") + devLatest + ")...");
    LittleFS.end();                                  // it's about to be rewritten
    if (!Update.begin(devWwwSize, U_SPIFFS)) { devSay(String("Couldn't start: ") + Update.errorString()); otaPercent = -1; devPct = -1; return false; }
    if (!devFetchGz(devWww, devWwwSize, 0, 40, devSinkWww, nullptr, "web app")) {
      Update.abort(); otaPercent = -1; devPct = -1; return false;
    }
    if (!Update.end(true)) { devSay(String("The new web app didn't check out: ") + Update.errorString()); otaPercent = -1; devPct = -1; return false; }
  }
  devSay(String("Downloading the firmware (v") + devLatest + ")...");
  otaWhat = 'a';
#ifdef OTA_VIA_CARD
  DevCardCtx ctx; memset(&ctx, 0, sizeof ctx); ctx.total = devAppSize;
  { FsGuard g; if (!cardBegin(&ctx.q, devAppSize)) { devSay(ctx.q.err[0] ? ctx.q.err : "Couldn't save the update on the card."); otaPercent = -1; devPct = -1; return false; } }
  bool ok = devFetchGz(devApp, devAppSize, 40, 100, devSinkApp, &ctx, "firmware");
  if (!ok || !ctx.q.ok) {
    if (ok) devSay("The firmware didn't save properly. Try again.");
    FsGuard g; if (cardFile) cardFile.close(); store->remove(CARD_UPDATE); toCard = false;
    otaPercent = -1; devPct = -1; return false;
  }
#else
  devSay("This board updates from the web page (/update).");
  otaPercent = -1; devPct = -1; return false;
#endif
  devPct = 100; otaPercent = -1;
  devSay(String("Installed v") + devLatest + " - restarting. The boot menu finishes the job.");
  delay(1500);
  ESP.restart();
  return true;
}
// 3.6.70: the OTA task's stack is reserved at boot, before internal RAM
// fragments. 3.6.68 moved screen/speaker/cardwriter stacks internal (PSRAM
// stacks assert on any flash write), leaving no contiguous 16 KB for
// xTaskCreate -- Wayne: "Couldn't start the update task" on 1.22.42.
// The stack must stay internal (OTA writes flash), so: allocate it early,
// create the task statically from that buffer, never free it.
static StackType_t* otaStack = nullptr;
static StaticTask_t otaTcb;
static volatile uint32_t devEndedAt = 0;
void otaReserveStack() {
  if (!otaStack) otaStack = (StackType_t*)heap_caps_malloc(16384, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  Serial.printf("[ota] stack reserve %s\n", otaStack ? "held (16 KB internal)" : "FAILED");
}
static void devTaskRun(void* arg) {
  bool install = arg != nullptr;
  if (install) devInstall(); else devCheck();
  Serial.printf("[ota] done, stack high-water free %u, internal free %u largest %u\n",
                (unsigned)uxTaskGetStackHighWaterMark(nullptr),
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
  devEndedAt = millis();
  devBusy = false;
}
// Task entry: devTaskRun's locals are destroyed before the task deletes itself (deleting inside leaked them).
static void devTask(void* arg) { devTaskRun(arg); vTaskDelete(nullptr); }
static void devStart(bool install) {
  if (devBusy) return;
  // static TCB/stack are reused: give the previous task a beat to finish deleting
  if (devEndedAt && millis() - devEndedAt < 500) delay(500 - (millis() - devEndedAt));
  devBusy = true;
  Serial.printf("[ota] start %s: internal free %u largest %u, reserve %s\n", install ? "install" : "check",
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                otaStack ? "held" : "none");
  if (otaStack && xTaskCreateStaticPinnedToCore(devTask, "ota-dev", 16384 / sizeof(StackType_t),
                  install ? (void*)1 : nullptr, 2, otaStack, &otaTcb, 0)) return;
  // No reserve (boot alloc failed): free the emergency heap reserve and retry
  // dynamic, then smaller. 12 KB is the floor -- TLS + gunzip need the room.
  { extern void* shelfHeapReserve;
    if (shelfHeapReserve) { free(shelfHeapReserve); shelfHeapReserve = nullptr;
      Serial.println("[ota] released heap reserve for update task"); } }
  for (uint32_t sz : {16384u, 12288u}) {
    if (xTaskCreatePinnedToCore(devTask, "ota-dev", sz, install ? (void*)1 : nullptr, 2, nullptr, 0) == pdPASS) {
      Serial.printf("[ota] dynamic task started, stack %u\n", (unsigned)sz); return;
    }
    Serial.printf("[ota] task create failed at stack %u (internal free %u largest %u)\n", (unsigned)sz,
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
  }
  devBusy = false; devSay("Couldn't start the update task (out of memory). Reboot and try again.");
}
void otaDeviceCheck() { devStart(false); }
void otaDeviceInstall() { devStart(true); }

static const char UPDATE_PAGE[] PROGMEM = R"HTML(<!doctype html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Update The Shelf</title>
<style>
:root{--ink:#241B2F;--surface:#322542;--text:#F0E9E3;--muted:#B7ABBA;--accent:#F2B441;--accent-ink:#2A1D0E;--divider:#4A3B5C;--bad:#E2725B;--good:#7FD49B;color-scheme:dark}
*{box-sizing:border-box}body{margin:0;background:var(--ink);color:var(--text);font:16px/1.5 -apple-system,BlinkMacSystemFont,'Segoe UI',system-ui,sans-serif}
.wrap{max-width:620px;margin:0 auto;padding:28px 16px 60px}h1{font-family:Georgia,serif;font-size:30px;margin:0 0 4px}
a{color:var(--accent)}.muted{color:var(--muted);font-size:14px}
.card{background:var(--surface);border:1px solid var(--divider);border-radius:16px;padding:18px;margin-top:16px}
.row{display:flex;justify-content:space-between;gap:12px;padding:4px 0}.row span:first-child{color:var(--muted)}
button{font:inherit;font-weight:700;border:0;border-radius:999px;padding:11px 20px;cursor:pointer;background:var(--accent);color:var(--accent-ink);margin:10px 8px 0 0}
button.sec{background:transparent;color:var(--text);border:1px solid var(--divider)}button:disabled{opacity:.45;cursor:default}
.bar{height:8px;border-radius:999px;background:var(--divider);overflow:hidden;margin:12px 0 6px}.bar div{height:100%;width:0;background:var(--accent);transition:width .2s}
#msg.bad{color:var(--bad)}#msg.good{color:var(--good)}
</style></head><body><div class="wrap">
<p class="muted"><a href="/board/">&larr; Settings</a> &middot; <a href="/">The Shelf</a></p>
<h1>Update The Shelf</h1>
<p class="muted">Puts new firmware on this board over Wi-Fi. Your files, settings, Wi-Fi and admin password stay as they are.</p>
<div class="card">
  <div class="row"><span>This board</span><span id="board">&hellip;</span></div>
  <div class="row"><span>Installed</span><span id="fw">&hellip;</span></div>
  <div class="row"><span>Newest</span><span id="latest">&mdash;</span></div>
  <button id="check">Check for update</button><button id="install" hidden></button>
  <p class="muted" style="margin:12px 0 0">This uses your browser's internet, so it works on the board's own Wi-Fi too when your phone or laptop has its own connection (cellular data, say). With no internet at all, use a file instead.</p>
</div>
<div class="card">
  <b>Update from a file</b>
  <p class="muted" style="margin:6px 0 0">Pick this board's <code>-main.bin</code> from the installer page (the same file the USB installer uses).</p>
  <button class="sec" id="pick">Choose file&hellip;</button><input type="file" id="file" accept=".bin,.gz" hidden>
</div>
<div class="card" id="prog" hidden><div id="msg"></div><div class="bar"><div id="fill"></div></div><div class="muted" id="sub"></div></div>
</div>
<script>
const BASE=')HTML" SHELF_OTA_BASE R"HTML(';
const $=id=>document.getElementById(id);let info=null,latest=null,busy=false;
const newer=(a,b)=>{a=a.split('.').map(Number);b=b.split('.').map(Number);for(let i=0;i<3;i++){if((a[i]||0)!==(b[i]||0))return (a[i]||0)>(b[i]||0)}return false};
function say(t,cls,frac,sub){$('prog').hidden=false;$('msg').textContent=t;$('msg').className=cls||'';if(frac!=null)$('fill').style.width=Math.round(frac*100)+'%';$('sub').textContent=sub||''}
function lock(on){busy=on;for(const b of document.querySelectorAll('button'))b.disabled=on}
async function loadInfo(){info=await fetch('/api/board/update/info',{cache:'no-store'}).then(r=>r.json());$('board').textContent=info.board+(info.id.endsWith('r8')?' (R8)':'');$('fw').textContent='v'+info.fw;
  if(!info.slots)say('This board was installed with an older layout, so this first update has to go over USB. Use the installer page once with this board plugged in; after that, updates work here.','bad')}
async function gunzip(buf){const b=new Uint8Array(buf);if(b[0]!==0x1f||b[1]!==0x8b)return b;return new Uint8Array(await new Response(new Blob([b]).stream().pipeThrough(new DecompressionStream('gzip'))).arrayBuffer())}
async function download(url,label,lo,hi){const r=await fetch(url,{cache:'no-store'});if(!r.ok)throw new Error("Couldn't download the "+label+' ('+r.status+')');
  const total=+r.headers.get('Content-Length')||0,rd=r.body.getReader(),parts=[];let got=0;
  for(;;){const {done,value}=await rd.read();if(done)break;parts.push(value);got+=value.length;if(total)say('Downloading the '+label+'…','',lo+(hi-lo)*got/total)}
  return gunzip(await new Blob(parts).arrayBuffer())}
function send(part,data,lo,hi,label){return new Promise((ok,no)=>{const x=new XMLHttpRequest();x.open('POST','/api/board/update/'+part);
  x.upload.onprogress=e=>{if(e.lengthComputable)say('Sending the '+label+' to the board…','',lo+(hi-lo)*e.loaded/e.total,Math.round(e.loaded/1024)+' of '+Math.round(e.total/1024)+' KB')};
  x.onload=()=>{let j={};try{j=JSON.parse(x.responseText)}catch(e){}x.status===200&&j.ok?ok():no(new Error(j.error||('The board said '+x.status)))};
  x.onerror=()=>no(new Error('The connection to the board dropped. Try again; the board is still running its old firmware.'));
  x.setRequestHeader('Content-Type','application/octet-stream');x.send(new Blob([data]))})}
async function flash(app,www,ver){
  if(app[0]!==0xE9)throw new Error("That isn't firmware for this board.");
  if(app.length>info.appMax)throw new Error('That firmware is too big for this board. Is it for a '+info.board+'?');
  // the web app first: it goes straight to flash, so it's back even if the firmware step can't run
  // (a plain ESP32 needs its microSD card for the firmware step)
  if(www)await send('www',www,.35,.6,'web app');
  await send('app',app,.6,.98,'firmware');
  say('Restarting the board…','',.99);await fetch('/api/board/update/restart',{method:'POST'}).catch(()=>{});
  const t0=Date.now();await new Promise(r=>setTimeout(r,6000));
  while(Date.now()-t0<120000){try{const i=await fetch('/api/board/update/info',{cache:'no-store'}).then(r=>r.json());
    say('Updated to v'+i.fw+'. Opening The Shelf…','good',1);setTimeout(()=>location.href='/',2500);return}catch(e){await new Promise(r=>setTimeout(r,2000))}}
  say('The board is restarting. If this page doesn’t come back, open The Shelf again in a minute.','',1)}
$('check').onclick=async()=>{if(busy)return;lock(true);try{say('Checking…','',0);
  latest=await fetch(BASE+'ota/'+info.id+'.json',{cache:'no-store'}).then(r=>{if(!r.ok)throw new Error('No update found for this board ('+r.status+')');return r.json()});
  $('latest').textContent='v'+latest.version;const up=newer(latest.version,info.fw);
  $('install').hidden=false;$('install').textContent=up?'Install v'+latest.version:'Reinstall v'+latest.version;
  say(up?'v'+latest.version+' is ready to install.':'This board is up to date.',up?'good':'',0)}
  catch(e){say(/Failed to fetch|NetworkError|Load failed/i.test(e.message)?"Couldn't reach the internet from this browser. Turn on cellular data (or use Update from a file).":e.message,'bad')}
  finally{lock(false)}};
$('install').onclick=async()=>{if(busy||!latest)return;
  const same=latest.version===info.fw;
  if(!confirm(same?'Are you sure? v'+latest.version+' is the SAME version already running. Reinstall it and restart the board?'
                   :'Are you sure? Install v'+latest.version+' and restart the board?'))return;
  lock(true);try{
  const app=await download(BASE+'ota/'+latest.app,'firmware',0,.2),www=await download(BASE+'ota/'+latest.www,'web app',.2,.35);
  if(latest.appSize&&app.length!==latest.appSize)throw new Error('The firmware download was incomplete. Try again.');
  if(latest.wwwSize&&www.length!==latest.wwwSize)throw new Error('The web app download was incomplete. Try again.');
  await flash(app,www,latest.version)}catch(e){say(e.message,'bad');lock(false)}};
$('pick').onclick=()=>$('file').click();
$('file').onchange=async()=>{const f=$('file').files[0];$('file').value='';if(!f||busy)return;lock(true);try{
  say('Reading '+f.name+'…','',.05);const b=await gunzip(await f.arrayBuffer());let app,www=null;
  if(b[0]===0xE9&&b.length<=info.appMax){app=b}
  else{
    // the installer's -main.bin starts at 0xE000; a full image starts at 0
    const base=[0,0xE000].find(o=>b.length>=info.wwwOffset-o+info.wwwSize&&b[info.appOffset-o]===0xE9);
    if(base===undefined)throw new Error("That file isn't this board's installer image (the -main.bin from the installer page).");
    const A=info.appOffset-base,W=info.wwwOffset-base;
    let end=W;while(end>A&&b[end-1]===0xFF)end--;end=Math.min(W,A+Math.ceil((end-A)/4096)*4096);
    app=b.slice(A,end);www=b.slice(W,W+info.wwwSize)}
  if(!confirm('Install '+f.name+' on this board?'))throw new Error('Cancelled.');
  await flash(app,www)}catch(e){say(e.message,'bad');lock(false)}};
loadInfo().catch(()=>say("Couldn't read the board's details.",'bad'));
</script></body></html>)HTML";

bool handleOtaApi(AsyncWebServerRequest* r, const String& url, WebRequestMethod m) {
  if (url == "/update") {
    AsyncWebServerResponse* res = r->beginResponse_P(200, "text/html; charset=utf-8", (const uint8_t*)UPDATE_PAGE, strlen_P(UPDATE_PAGE));
    res->addHeader("Cache-Control", "no-cache");
    r->send(res);
    return true;
  }
  if (!url.startsWith("/api/board/update/")) return false;
  if (url == "/api/board/update/info") {
    const esp_partition_t* run = esp_ota_get_running_partition();
    const esp_partition_t* next = esp_ota_get_next_update_partition(nullptr);
#ifdef SHELF_DUALBOOT
    const esp_partition_t* app0 = shelfPart();          // (ota_0 is TidyOS Pro's slot on a dual-boot board)
#else
    const esp_partition_t* app0 = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, nullptr);
#endif
    const esp_partition_t* w = wwwPart();
    bool slots = next && next != run;
#ifdef OTA_VIA_CARD
    next = shelfPart(); slots = loaderPart() && next;      // the update goes to the card, then over The Shelf
#endif
    sendJson(r, 200, String("{\"fw\":\"" FW_VERSION "\",\"id\":\"" FW_ID "\",\"board\":\"" BOARD_NAME "\",\"slots\":") + (slots ? "true" : "false") +
                     ",\"running\":\"" + (run ? run->label : "?") + "\",\"appOffset\":" + (app0 ? app0->address : 0x10000) +
                     ",\"appMax\":" + (slots ? next->size : (run ? run->size : 0)) +
                     ",\"wwwOffset\":" + (w ? w->address : 0) + ",\"wwwSize\":" + (w ? w->size : 0) + "}");
    return true;
  }
  if (m != HTTP_POST) { sendErr(r, 405, "Use POST"); return true; }
  if (url == "/api/board/update/restart") { sendJson(r, 200, "{\"ok\":true}"); rebootSoon = true; return true; }
  if (isOtaUpload(url)) {
    OtaReq* q = (OtaReq*)r->_tempObject;
    if (!q || q->magic != OTA_MAGIC) { sendErr(r, 400, "Nothing was sent."); return true; }
    if (!q->ok) { sendErr(r, 500, q->err[0] ? String(q->err) : String("The update was cut off. Try again.")); return true; }
    sendJson(r, 200, "{\"ok\":true}");
    return true;
  }
  sendErr(r, 404, "Not found");
  return true;
}

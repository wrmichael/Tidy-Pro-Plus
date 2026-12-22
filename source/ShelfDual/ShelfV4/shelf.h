// The Shelf for Heltec V4 - shared declarations
#pragma once
#include <Arduino.h>
#include <FS.h>
#include <ArduinoJson.h>
#include <ESPAsyncWebServer.h>
#include <vector>
#include "board.h"
#include <functional>

// ---------------------------------------------------------------- storage
extern fs::FS* store;          // microSD card, or the board's own flash
extern bool onSD;
extern volatile bool statsDirty;
extern uint64_t storeTotal, storeUsed;

// Shelves live at the root of the card (so the card reads like a normal
// drive in a PC). Everything else The Shelf keeps is under /.shelf.
#define NUM_CATEGORIES 9
// the two shelves of songs (Music, and Music (Opus) for .opus files): artists, album art, the tag scan
inline bool isSongShelf(const String& c) { return c == "Music" || c == "Opus"; }
void moveOpusOffMusic();   // api_files.cpp: at start-up, .opus songs on Music go to their own shelf
void moveEqslOutOfPictures(); // api_files.cpp: at start-up, eQSL cards in Pictures/eQSL go to the eQSL shelf
extern const char* const CATEGORIES[NUM_CATEGORIES];
bool isCategory(const String& c);
#define DATA_ROOT   "/.shelf/data"
#define PLAY_ROOT   "/.shelf/play"
#define TMP_ROOT    "/.shelf/tmp"

String sanitizeFilename(String name);
String extOf(const String& name);
String fileKind(const String& name);
String humanSize(uint64_t bytes);
String jsonEsc(const String& s);
String uuid4();
String md5hex(const String& s);
String fnvHex(const String& s);
bool isValidId(const String& id);
uint64_t nowMs();
bool mkdirs(const String& path);
bool removeAll(const String& path);
bool copyFile(const String& from, const String& to);
bool moveFile(const String& from, const String& to);
String uniqueName(const String& dir, const String& name);
// One pass over a folder straight from the FAT driver: names, sizes and dates without opening
// each file (opening each one searches the folder again, which crawls with hundreds of songs).
struct DirEnt { String name; uint64_t size; uint64_t mtimeMs; bool dir; };
bool listDir(const String& path, std::vector<DirEnt>& out, size_t max = 20000);
String fatPath(const String& path);
bool shelfSafeMode();   // boot-loop guard / boot-menu safe mode: no auto-viz, no home-Wi-Fi join (main.cpp)
bool shelfBareMode();   // boot menu "Safe Mode (no settings)": saved settings ignored, not erased
// Just the names in a folder, sorted, for quick "does this thumbnail exist" checks.
std::vector<String> dirNames(const String& path);
std::vector<uint64_t> dirHashes(const String& path);          // art/thumbnail folders, as numbers
void forEachEntry(const String& path, const std::function<bool(const char*, uint64_t, bool)>& fn);
bool hasHash(const std::vector<uint64_t>& h, const String& hex16);
bool hasName(const std::vector<String>& sortedNames, const String& name);
const char* mimeFor(const String& path);

// ---------------------------------------------------------------- PSRAM-first JSON
struct SpiRamAllocator : ArduinoJson::Allocator {
  void* allocate(size_t n) override;
  void deallocate(void* p) override;
  void* reallocate(void* p, size_t n) override;
};
extern SpiRamAllocator psAlloc;
void shelfReleaseHeapReserve(const char* why);  // main.cpp: free 16KB reserve so TLS can allocate (3.6.86)
bool loadJsonFile(const String& path, JsonDocument& doc);
bool saveJsonFile(const String& path, JsonDocument& doc);

// ---------------------------------------------------------------- request bodies
// JSON bodies are kept in RAM when small and spooled to a temp file when big
// (pasted pictures, docs with images, drawings, chat pictures).
struct Body {                 // malloc'd as one block (the request frees it with free())
  uint32_t magic;
  bool inFile, tooBig;
  size_t len;
  char path[48];
  size_t fill;                // big bodies: bytes waiting in buf for the card
  uint32_t synced;            // big bodies: bytes safely on the card
  char buf[1];                // small bodies live here; big ones use it as a 16 KB write buffer
};
#define BODY_MAGIC   0x5348424fu
#define UPLOAD_MAGIC 0x5348554cu
#define BODY_RAM_MAX (16 * 1024)
#define BODY_MAX     (30u * 1024u * 1024u)
Body* bodyOf(AsyncWebServerRequest* r);
bool parseBody(AsyncWebServerRequest* r, JsonDocument& doc, JsonDocument* filter = nullptr);
bool bodyValidObject(AsyncWebServerRequest* r);
bool bodyContains(AsyncWebServerRequest* r, const char* needle);
size_t bodyLen(AsyncWebServerRequest* r);
// Decodes a "data:image/...;base64,..." string value of `key` straight to a file.
bool bodyDataUrlToFile(AsyncWebServerRequest* r, const char* key, const String& outPath,
                       size_t maxBytes, String* mimeOut = nullptr);
// Writes the JSON object body to `outPath` with extra "key":value pairs appended
// at the end (later keys win when the browser reads it back).
bool bodyWriteWithTail(AsyncWebServerRequest* r, const String& outPath, const String& tail);
// Same, as raw bytes from another JSON file that ends with '}'.
bool fileWriteWithTail(const String& inPath, const String& outPath, const String& tail);

struct UploadCtx {           // multipart uploads (also freed with free())
  uint32_t magic;
  uint8_t err;               // 1 bad category, 2 write failed, 3 not allowed
  bool media;                // a picture/video pasted onto the Home board
  char cat[16];
  char saved[160];
  char mediaType[8];
  int count;
  char full[224];            // full path of the file being written
  uint32_t synced;           // bytes safely on the card so far
  uint8_t retries;           // blocks that needed a second try
  size_t fill;               // bytes waiting in buf (written to the card in big blocks)
  uint32_t bytes;            // bytes received for current file (progress log)
  uint32_t lastLogMB;
  uint8_t buf[1];            // UPLOAD_BUF bytes (flexible size, same block)
};
#if defined(SHELF_P4)
#define UPLOAD_BUF (8 * 1024)   // P4: internal DMA RAM is the scarce resource; 8 KB blocks halve the pin per upload
#else
#define UPLOAD_BUF (16 * 1024)
#endif
// Task with its stack in PSRAM (P4 only). ONLY for tasks that never write flash
// (NVS/OTA/LittleFS/FFat): a flash write disables the cache PSRAM sits behind.
// Plain xTaskCreate stacks are always internal RAM (IDF), which is how the
// speaker (32 KB) + screen + serial log + card writer ate ~52 KB of it.
#if defined(SHELF_P4)
#include <esp_heap_caps.h>
#include <freertos/idf_additions.h>
static inline BaseType_t shelfTaskPsram(TaskFunction_t fn, const char* name, uint32_t stack,
                                        UBaseType_t prio, BaseType_t core) {
  // 3.6.68: INTERNAL stack despite the name. A flash/NVS write on either core
  // asserts esp_task_stack_is_sane_cache_disabled() if the OTHER core's
  // current task has a PSRAM stack (Wayne serial log: Core0 SP=0x48294730
  // while home pages scrolled to weather). "This task never writes flash"
  // was not enough -- it only has to be running when another task does.
  (void)0;
  return xTaskCreatePinnedToCore(fn, name, stack, nullptr, prio, nullptr, core);
}
#else
static inline BaseType_t shelfTaskPsram(TaskFunction_t fn, const char* name, uint32_t stack,
                                        UBaseType_t prio, BaseType_t core) {
  return xTaskCreatePinnedToCore(fn, name, stack, nullptr, prio, nullptr, core);
}
#endif
// Buffers whose contents get written to the card. On the V4 MMC they're kept in internal RAM:
// the SD/MMC host's DMA can't read PSRAM (where big mallocs land), and from PSRAM the driver
// writes one 512-byte sector at a time, which is far slower.
void* cardBufAlloc(size_t n);
// Writes one block to a file being saved and makes it stick; if the card refuses it, reopens
// the file and writes the block again where it belongs (up to 3 more times).
bool writeBlockRetry(File& f, const char* path, const uint8_t* buf, size_t n, uint32_t& synced);
extern volatile uint32_t sdRetries, sdFailures;   // shown on the settings page

// ---------------------------------------------------------------- responses
void sendJson(AsyncWebServerRequest* r, int code, const String& body);
// Sends a finished body straight out of one buffer. (The library's own stream response sends
// by removing one byte at a time from the front of its buffer, which took minutes for a long
// song list and froze the board.)
void sendBody(AsyncWebServerRequest* r, int code, const char* type, String&& body);
// A Print that appends to a String, for building big replies with printf.
struct StrOut : public Print {
  String& s;
  explicit StrOut(String& str) : s(str) {}
  size_t write(uint8_t c) override { s += (char)c; return 1; }
  size_t write(const uint8_t* b, size_t n) override { s.concat((const char*)b, n); return n; }
};
void sendErr(AsyncWebServerRequest* r, int code, const String& msg);
void sendDoc(AsyncWebServerRequest* r, JsonDocument& doc, int code = 200);
void sendFileRanged(AsyncWebServerRequest* r, const String& path, bool download = false, bool immutable = false);
// Album art and thumbnails: their links carry this number, which changes whenever any of them
// changes, so browsers can keep the pictures for good and still see a new one (api_files.cpp).
uint32_t artGen();
void bumpArtGen();
void sendJsonFile(AsyncWebServerRequest* r, const String& path);
// Streams "[" a "," b "," ... "]" from files; each file optionally gets its final
// byte replaced by `tails[i]` (used to add "read":true to chat messages).
void sendJsonArrayOfFiles(AsyncWebServerRequest* r, std::vector<String>* paths, std::vector<String>* tails = nullptr);

// ---------------------------------------------------------------- feature modules
bool handleFilesApi(AsyncWebServerRequest* r, const String& url, WebRequestMethod m);
bool handleToolsApi(AsyncWebServerRequest* r, const String& url, WebRequestMethod m);
bool handleLocationApi(AsyncWebServerRequest* r, const String& url, WebRequestMethod m);
bool handleMessagingApi(AsyncWebServerRequest* r, const String& url, WebRequestMethod m);
bool handleBoardApi(AsyncWebServerRequest* r, const String& url, WebRequestMethod m);
bool handleCardApi(AsyncWebServerRequest* r, const String& url, WebRequestMethod m);   // microSD backup/restore
bool isCardFileUpload(const String& url);
// bt.cpp: Bluetooth headsets (plain ESP32 only; empty elsewhere)
void btBegin();
extern volatile int musicReaders;   // music_meta.cpp
extern volatile int streamsActive;  // util.cpp: big files (videos, songs) being sent right now
void shelfWebTick();                // util.cpp: reap idle web streams (loop task)
void btTick();
bool btActive();
bool handleBtApi(AsyncWebServerRequest* r, const String& url, WebRequestMethod m);
// ota.cpp: firmware updates over Wi-Fi
bool isOtaUpload(const String& url);
void otaBody(AsyncWebServerRequest* r, uint8_t* data, size_t len, size_t index, size_t total);
bool handleOtaApi(AsyncWebServerRequest* r, const String& url, WebRequestMethod m);
// ota.cpp: on-device update (Settings > System on the P4 touch screen): the board itself
// fetches the OTA JSON + .gz pieces from SHELF_OTA_BASE, gunzips and installs them.
void otaReserveStack();                // ota.cpp: grab the OTA task stack at boot (3.6.70)
void otaDeviceCheck();                 // start a check on its own task (no-op if busy)
void otaDeviceInstall();               // check (if needed) + download + install + restart
bool otaDeviceBusy();
bool otaDeviceAvailable();             // a newer version was found by the last check
int otaDevicePercent();                // -1 idle, else 0..100 across both pieces
String otaDeviceStatus();              // one line for the screen
String otaDeviceLatest();              // newest version seen, "" until checked
// speedtest.cpp: the settings page's speed test (Wi-Fi in and out, and the card on its own)
bool isSpeedUpload(const String& url);
void speedBody(AsyncWebServerRequest* r, uint8_t* data, size_t len, size_t index, size_t total);
bool handleSpeedTestApi(AsyncWebServerRequest* r, const String& url, WebRequestMethod m);
// cardpipe.cpp (V4 MMC): saving to the card on a task of its own, so Wi-Fi never waits on it
#define PIPE_BIG   0
#define PIPE_SPEED 1
int  pipeOpen(uint8_t target, const char* id, uint64_t off);   // a slot, or -1 (then write directly)
bool pipeFeed(int slot, const uint8_t* data, size_t len);
bool pipeEnd(int slot, bool markDone, uint64_t chunkOff);
bool pipeFinish(int slot, uint32_t timeoutMs);                  // waits for its blocks; frees the slot
bool pipeTrim();                // gives the card writer's internal RAM back if it's idle
void pipeStatsReset();          // speed test: what the card writer did (empty JSON off the V4 MMC)
String pipeStatsJson();
// bigfiles.cpp: Big Transfer (Heltec V4 MMC only; elsewhere these do nothing)
bool isChunkUpload(const String& url);
void chunkBody(AsyncWebServerRequest* r, uint8_t* data, size_t len, size_t index, size_t total);
bool isBigChunk(const String& url);
void bigBody(AsyncWebServerRequest* r, uint8_t* data, size_t len, size_t index, size_t total);
bool handleBigfilesApi(AsyncWebServerRequest* r, const String& url, WebRequestMethod m);
bool handleThumbImportApi(AsyncWebServerRequest* r, const String& url, WebRequestMethod m);   // thumb_import.cpp
bool handleSmbApi(AsyncWebServerRequest* r, const String& url, WebRequestMethod m);   // smb_shelf.cpp: Windows share
extern volatile int otaPercent;
void ledBegin();   // led.cpp: the board's LED as a status light (ESP32 blue, Heltec white)
void ledWebUp();
void ledOff();
void comsSleep();   // coms.cpp: radios off before a deep sleep
extern volatile char otaWhat;
void handleUploadPart(AsyncWebServerRequest* r, const String& filename, size_t index, uint8_t* data, size_t len, bool final);
void filesUploadDone(AsyncWebServerRequest* r);
void portalMediaDone(AsyncWebServerRequest* r);
bool serveContent(AsyncWebServerRequest* r, const String& url);   // /shared /play /data-files

void messagingBegin(bool search = true);   // search: false = no Shelf finder task (memory switch)
void comsBegin(bool on = true);            // on: false = Meshed Comms off for good (memory switch)
bool handleComsApi(AsyncWebServerRequest* r, const String& url, WebRequestMethod m);
bool comsOn();
bool comsWifiOn();      // Meshed Comms using 2.4 GHz (the Wi-Fi radio has to keep listening)
bool boardResting();    // power saving has slowed the board down (nobody using it)
uint32_t msSinceWeb();  // how long since the last web request
extern String comsLastLine; extern uint32_t comsLastAt;
void messagingLoop();
void musicMetaLoop();
void markMusicDirty();
// Memory switches (plain ESP32): what runs, chosen in the settings page, read at start-up
struct MemSwitches { bool coms = true, find = true, screen = true, wx = true, news = true, tags = true, mdns = true; };
extern MemSwitches mem;
void recordVisitor(const String& ip);
int  countCategory(const String& cat);
void invalidateCounts();

// ---------------------------------------------------------------- admin password, read-only, remote admin
void adminBegin();
bool handleAdminApi(AsyncWebServerRequest* r, const String& url, WebRequestMethod m);
bool adminIsSet();
bool readOnlyOn();
void setReadOnly(bool on);
void adminClear();
bool canWrite(AsyncWebServerRequest* r);
bool adminUnlocked(AsyncWebServerRequest* r);
// locks.cpp: folder locks (a read-only viewing password for chosen shelves and tools)
void locksBegin();
bool handleLocksApi(AsyncWebServerRequest* r, const String& url, WebRequestMethod m);
bool lockGate(AsyncWebServerRequest* r, const String& url, WebRequestMethod m);
bool lockBlocksUpload(AsyncWebServerRequest* r);
bool allowedWhenReadOnly(const String& url, WebRequestMethod m);
void sendReadOnly(AsyncWebServerRequest* r);
uint32_t meshNodeId();
void adminDeriveKey(const String& password, uint32_t node, uint8_t out[32]);
void hmac8(const uint8_t key[32], const uint8_t* data, size_t len, uint8_t out[8]);
const uint8_t* adminKey();
bool adminLockedOut();
void adminNoteFail();
void adminNoteOk();
uint32_t adminLastCounter(uint32_t from);
void adminSetCounter(uint32_t from, uint32_t c);
uint32_t adminNextOwnCounter(uint32_t atLeast);
// main.cpp: what a remote admin sees and can do
String remoteStatusJson();
bool remoteBoardCommand(uint8_t cmd, const String& arg, String& out);
int batteryPercentNow();
void screenWake();
void screenShowing(const String& cat, const String& file);
// api_tools.cpp: outside temperature for the screen (where the board is comes from the Home page's weather)
#define WX_HOURS 96
void wxRemember(double lat, double lon);
bool wxLocation(float& lat, float& lon);
String wxZipCode();                       // saved weather ZIP ("" = none)
String wxPlaceName();
bool wxSetZip(const String& zip);         // validate + geocode in a task, save as manual location
int wxHistoryCopy(float* out, int max, uint32_t* startUtc);   // hourly °F, oldest first
bool wxOutside(float& tempF, uint32_t& ageMin);   // current outside °F (Open-Meteo, cached); false = none yet
void wxInit();                            // preload cached place/ZIP in setup (internal stack); draw never opens NVS
void wxHistoryTick();
void wxFromGps(double lat, double lon);
// the top news headlines, for the screen
#define NEWS_MAX 12
#define NEWS_LEN 140
void newsTick();
int newsCopy(char out[][NEWS_LEN], int max, char* src, size_t srcMax);
int shelfTzMin();
void shelfSetTz();   // America/Indiana/Indianapolis (EST5EDT) for localtime
// daily slides: Today in History (Wikipedia onthisday) + xkcd comic of the day (CC BY-NC, PG-filtered)
#define HIST_MAX 4
#define HIST_LEN 220
void dailyTick();
int historyCopy(char out[][HIST_LEN], int max);
bool comicCopy(char* title, size_t tMax, char* alt, size_t aMax, int* num);
// Sunday comic (api_tools.cpp): a public-domain Little Nemo Sunday page from
// Wikimedia Commons, rotated weekly, cached at /.shelf/sunday-comic.jpg.
void sundayComicStart();                       // fetch this week's page if stale (own task)
bool sundayComicBusy();
bool sundayComicReady(char* title, size_t tMax);   // cached image present; title = Commons file name
// weather alerts (NWS api.weather.gov) + RainViewer radar frames (PNG tiles, attribution on screen)
void alertTick();
bool alertCopy(char* event, size_t eMax, char* headline, size_t hMax, char* severity, size_t sMax);
bool alertNew(); void alertAck();
void radarStart(); int radarCount(); bool radarFrame(int i, const uint8_t** buf, size_t* len, uint32_t* when);
bool radarBase(const uint8_t** buf, size_t* len, int* cx, int* cy);   // basemap tile + location px in tile
// gps.cpp: Heltec's GPS kit on the V4's GNSS connector
extern bool sdOnAlt;                                    // the card is on CS 4 / MISO 6 / CLK 47 / MOSI 48
void gpsBegin(); void gpsTick(); void gpsSleep();
bool gpsAvailable(); bool gpsFix(); bool gpsRunning(); bool gpsTalking();
bool gpsScreen(double& lat, double& lon, float& altM, float& kmh, int& sats, int& view);
bool handleGpsApi(AsyncWebServerRequest* r, const String& url, WebRequestMethod m);
const char* wxStatusText();   // something opened from a shelf: show its name on the screen
float shelfCpuTempC();        // CPU die temperature °C (approx, offset applied); NAN if unavailable
float shelfTempOffsetC();     // user calibration offset, °C (cached; draw-safe)
void shelfTempInit();         // preload offset in setup (internal stack)
void shelfSetTempOffsetC(float off);
void screenSleep();
bool screenIsOn();

// ---------------------------------------------------------------- device / Wi-Fi
extern String hostName, apName, wifiSSID;
extern bool apActive, staOK;
extern volatile bool rebootSoon;
String currentIP();
extern SemaphoreHandle_t fsLock;     // background tasks vs. web requests
struct FsGuard { FsGuard() { xSemaphoreTakeRecursive(fsLock, portMAX_DELAY); } ~FsGuard() { xSemaphoreGiveRecursive(fsLock); } };

// TidyOS core: theme, settings, storage helpers, shared declarations
#pragma once
#include <esp_heap_caps.h>
// Memory that ordinary data can use. (ESP.getFreeHeap() also counts the 32-bit-only part of
// instruction RAM, which strings, lists and buffers can't use, so it reads too high.)
inline uint32_t ramFree()    { return heap_caps_get_free_size(MALLOC_CAP_8BIT); }
inline uint32_t ramInternal() { return heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT); }   // the chip's own RAM: all Wi-Fi and Bluetooth can use (PSRAM doesn't help them)
inline uint32_t ramBiggest() { return heap_caps_get_largest_free_block(MALLOC_CAP_8BIT); }
inline uint32_t ramLowest()  { return heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT); }

#include <Arduino.h>
#include <string>
#include <vector>
#include <functional>
#include "fabgl.h"
#include "fabui.h"
#include "config.h"

using fabgl::RGB888;

// ---------------------------------------------------------------- theme
struct Theme {
  RGB888 desk;        // desktop background
  RGB888 deskText;    // icon labels on desktop
  RGB888 win;         // window / text area background
  RGB888 face;        // buttons, bars
  RGB888 shadow;      // dark lines
  RGB888 text;        // normal text
  RGB888 accent;      // title bars, selection, "Saved" light
  RGB888 accentText;  // text on accent
  RGB888 good;        // positive (paid, done)
  RGB888 warn;        // negative (due, errors)
};
extern Theme T;
extern int  gColors;        // 4, 8 or 16 colours actually running
extern bool gSDMounted;
extern bool gFlashMounted;
bool internalFSInfo(int64_t & total, int64_t & used);   // the board's own storage (no SD card)
void storageChanged();                               // after deleting / adding files: the taskbar's free space now
bool internalIsShared();                                 // V4: the 7.4 MB area shared with The Shelf

void themeSetup(fabgl::BitmappedDisplayController * dc, int colors);
fabgl::uiStyle * themeStyle();

// ---------------------------------------------------------------- settings (NVS)
struct Settings {
  String ssid;
  String pass;
  String proxy;       // "192.168.1.50:8088"  (browser helper on The Shelf / a Pi)
  String home;        // browser home page
  int    tzHours10;   // UTC offset * 10   (e.g. -50 for Detroit EST)
  bool   dst;
  int    colors;      // 0 = auto, else 16 / 8 / 4
  String btNames;     // ';' separated names of paired keyboards / mice
  String printer;     // last network printer address (ipp://...)
  bool   fileShare;   // file sharing web page on
  bool   sdOn;        // use the microSD card (off by default: saves ~23 KB of RAM)
  bool   meshOn;      // Coms wireless mesh (ESP-NOW) on (off by default)
  bool   mesh900;     // ...and over 900 MHz LoRa too, on a V4 (on by default)
  bool   ledOn;       // status light on (on by default, like TidyOS 3.6.1)
  bool shelfOn = false;   // Shelf messages over Wi-Fi (start-up switch)
  bool gpsOn = true;      // look for a GPS module on 39-42 at start-up (start-up switch)
  bool btOn = true;       // XIAO: Bluetooth keyboard + mouse (start-up switch; off gives Wi-Fi the memory and the radio)
  bool oledOn = true;     // the board's own OLED screen (a V3 can switch it off at start-up to save ~10 KB)
  bool oledSleep = true;  // the board's OLED goes off after 5 minutes without a button press
#ifdef TIDYOS_VGA_OUT
  bool vgaOn = true;      // XIAO: send the desktop to a VGA monitor too (start-up switch)
#endif
#ifdef TIDYOS_XIAO
  int oledPins = 0;       // how the OLED is connected: 0 wired (3V3, GND, SDA D4, SCL D5), 1 inline on D2-D5 (GND VCC SCL SDA), 2 inline (VCC GND SCL SDA)
#endif
  bool newsOn = true;     // the news headlines on the desktop panel
  bool cpuGraph = true;   // the CPU history box by the clock
  bool eco = false;       // power saving (off unless switched on): slower CPU and Wi-Fi naps after 2 quiet minutes
  bool tidyPanel = false; // the desktop's right-hand panel: TidyOS's (world time, affirmation, stocks, System Info) or Pro's (field conditions)
  bool shotFlash = false; // screenshots to the board's storage even with the SD card in
  bool tidyBands = false; // Tidy: shade every other row
  bool hotspot = false;   // keep the TidyOS hotspot running (devices join TidyOS directly)
  bool hotspotCell = false; // hotspot: let phones keep their own (cellular) internet; off = devices treat the hotspot as their network, so 10.1.1.250 always opens
  bool tidyFreeze = false;// Tidy: keep row 1 at the top
  bool alarmOn = false;   // Clock: alarm set
  int  alarmMin = 420;    // Clock: alarm time, minutes after midnight
  int  alarmPresets[4] = { 360, 390, 420, 480 };   // Clock: saved alarm times
  int  worldCity = 0;     // Clock: world time city
  String storeUrl;        // Git-Store relay address
  int    neatFont;    // Neat Lite font family (index)
  int    neatSize;    // Neat Lite font size (index within the family)
};
extern Settings gSet;

// ---------------------------------------------------------------- VGA monitor (XIAO ESP32S3: vga_s3.cpp)
#ifdef TIDYOS_VGA_OUT
#ifdef TIDYOS_XIAO
// The gate: an inline OLED and the VGA monitor both need D2 + D3, so only one of them can be on.
const char * vgaBlocked();                               // why VGA can't be switched on now (nullptr = it can)
void oledCycle();                                        // OFF -> Wired -> Inline -> Inline V -> OFF (the inline ones only with VGA off)
const char * oledChoice();                               // what it's set to, for the switch
const char * oledChoiceNote();
#endif
void vgaS3SetOn(bool on);                            // start / stop the signal (pins released when off)
bool vgaS3On();
void vgaS3Palette(const RGB888 * pal, int colors);   // the screen's palette and mode (2, 4 or 8 colours)
void vgaS3Mouse(int x, int y);                       // where to draw the pointer on the monitor
#else
inline void vgaS3SetOn(bool) {}
inline bool vgaS3On() { return false; }
inline void vgaS3Palette(const RGB888 *, int) {}
inline void vgaS3Mouse(int, int) {}
#endif
void settingsLoad();
int  batteryPct();       // battery %, or -1 on USB (no battery)
void batteryRead();
void settingsReset();
void settingsSave();
bool ramFreeForJoin();
bool ramForMedia();                        // core.cpp: room for the music/picture server (Optimizes if short)                     // core.cpp: free memory before joining Wi-Fi from the hotspot

// ---------------------------------------------------------------- storage
// Where TidyOS keeps its own data files ("/SD/tidyos" or "/flash")
std::string dataPath(const char * name);
std::string fitFlashName(const std::string & path);  // shortens a too-long name on the flash (31 chars max)
std::string flashFolder(const char * name);
std::string toLatin1(const char * s);       // a UTF-8 name as TidyOS's fonts show it
bool makeFolder(const std::string & path);    // works on the flash too (no real folders there)
bool removeFolder(const std::string & path);
bool ecoActive();                          // power saving: resting right now
bool ecoWifiNaps();                        // ... and the Wi-Fi radio is napping between beacons
void ecoPoll();                            // called often by the screen task
void ecoTouch();                           // a key, a click, a move: wide awake
std::string picturesDir();                // where Pictures and Doodle open and save
std::string documentsDir();               // default folder for user documents
bool  sdTurnOn();                          // mount the card now (and from now on); false if not found
void  sdTurnOff();                         // unmount it now (and from now on); files go to internal flash
bool  readFileStr(const char * path, std::string & out, size_t maxLen = 48 * 1024);
bool  writeFileStr(const char * path, const std::string & data);
struct RSink;
// Streams a file out through a 256-byte buffer: writes "<path>.tmp" then swaps it in, so a
// failed save (card full, pulled out) leaves the old file alone.
bool  writeFileWith(const char * path, const std::function<void(RSink &)> & fill);
long  fileSize(const char * path);              // -1 if it doesn't exist
const char * fileExt(const char * path);  // lower-case extension without dot, or ""

// ---------------------------------------------------------------- app launching
void openCalculator();
void openNeat(const char * path = nullptr);
void openTidy(const char * path = nullptr);
void openReady();
void openSteady();
void openBrowser(const char * url = nullptr);
void openFiles();
void openSettings();
void openSystem();
void openAbout();               // clicking the TidyOS logo on the bar
void openMessages();
void openGames();
RGB888 themePal(int i);          // the screen palette (index 0 = black, 1 = white ...)
void openPing();
// TidyOS Pro field tools (rf_apps.cpp)
void openRfSweep();
void openMeterTraffic();
void openSiteSurvey();
void openRfExposure();
void openBandWatch();
void openTestSignal();          // Test Signal: send 900 MHz test packets, or hear them and count them           // Band Watch + Band Hits: 900 MHz activity history and the signals picked up
void openGps();
void openClone();
void openWifiScan();
void openShelfSwitch();
void openDoodle();
void openPictures(const char * file);
void openMusic();
void openScan();
void openShot();
void openClock();
void openLatch();
void openHtmlGames();
void openHtmlPrograms();
void openGitStore();
std::string boardHost();    // "tidyos-a1b2c3": its network name, http://tidyos-a1b2c3.local
std::string boardId();      // "TidyOS-A1B2C3": this board's own name (from its MAC address)
std::string askFile(const char * title, const char * okText, const char * defName, const std::string & startDir);   // file picker dialog
void openFilesAt(const char * dir);
void alarmTick();
extern volatile bool gShotReq;          // Print Screen key
void openSwitches();
void openRugged();

extern fabgl::uiApp * gApp;
extern volatile uint64_t gNetRx, gNetTx;     // TidyOS network traffic since start (bytes)
extern volatile bool gOpenTaskMgr;
extern volatile bool gRestartReq;
extern volatile bool gSleepReq;
extern const char * gSDWiring;              // which microSD wiring was found           // Ctrl+Shift+Esc pressed

// Helpers used by every app window
Point clientOrigin(fabgl::uiFrame * f);   // top-left of the client area in window coords
fabgl::uiLabel * makeSavedLight(fabgl::uiWindow * parent, int x, int y);
void setSavedLight(fabgl::uiLabel * l, bool saved);
void bringToFront(fabgl::uiFrame * f);       // also brings it back from the taskbar
void taskbarMinimize(fabgl::uiFrame * f);   // hide it; a button on the taskbar brings it back
void taskbarForget(fabgl::uiFrame * f);     // it closed
bool msgWanted();                        // Shelf messages or the mesh switched on
std::string fmtMoney(double v);

// The Shelf on the ESP32-P4 7" board: the touch screen.
//   top left:  the usual 128x64 screen pages, 5x bigger (a tap there works like the PRG button)
//   right:     Next page, Hold page / Turn pages, Web address, Screen off
//   bottom:    the music player for the speaker: Songs, Prev, Play / Pause, Next, Stop, Vol -, Vol +, Shuffle
//   Songs:     a list of the MP3, Opus, WAV and MIDI files on the Music and MIDI shelves (and one folder down)
#if defined(SHELF_P4)
#include "shelf.h"
#include "p4_lcd.h"
#include "p4_speaker.h"
#include "p4_frame.h"
#include "p4_eqsl.h"
#include <algorithm>
#include <WiFi.h>
#include <Preferences.h>
#include <math.h>

void shelfUiNextPage();                             // main.cpp
void shelfUiToggleHold();
bool shelfUiHeld();
void shelfUiStatusPage();

using p4lcd::Btn;
struct Theme { const char* name; uint16_t bg, plate, face, ink, edge, accent, dim, warn; };
static const Theme THEMES[] = {
  {"Midnight Teal", 0x0841,0x10A2,0x2124,0xE7DF,0x3A6B,0x07E8,0x8C71,0xFD20},
  {"Gold Shack",    0x10A0,0x2120,0x3320,0xFFE8,0x8C60,0xFD20,0xAD75,0xF800},
  {"Vice Sunset",   0x2010,0x3018,0x4820,0xFFFF,0xF81F,0x07FF,0xC618,0xFFE0},
  {"Forest",        0x0820,0x1040,0x1C63,0xE7F0,0x3A6B,0x2FE8,0x8D71,0xFD20},
  {"Crimson",       0x2000,0x3000,0x4800,0xFFDF,0xA000,0xF800,0xC618,0xFFE0},
  {"Mono Ice",      0x0000,0x1082,0x2104,0xFFFF,0x8410,0x07FF,0xA514,0xFFE0},
  {"Candy",         0xF81F,0xF83F,0xFB5F,0xFFFF,0xFFFF,0x07FF,0xFFE0,0xFFE0},
};
static const int NTHEMES = sizeof(THEMES)/sizeof(THEMES[0]);
static int themeIdx = 0;
static uint16_t BLACK, PLATE, FACE, INK, EDGE, ACCENT, DIM, WARN;
static void applyTheme(int i, bool save) {
  themeIdx = ((i % NTHEMES) + NTHEMES) % NTHEMES;
  const Theme& t = THEMES[themeIdx];
  BLACK=t.bg; PLATE=t.plate; FACE=t.face; INK=t.ink; EDGE=t.edge; ACCENT=t.accent; DIM=t.dim; WARN=t.warn;
  if (save) { Preferences pr; if (pr.begin("shelfui", false)) { pr.putInt("theme", themeIdx); pr.end(); } }
  Serial.printf("[shelf] theme %s\n", t.name);
}
#define F_BTN u8g2_font_helvB18_tf
#define F_TITLE u8g2_font_helvB24_tf
#define F_INFO u8g2_font_helvR18_tf

// ---- the main screen
static const Btn bNext = { 692, 14, 308, 36 }, bHold = { 692, 54, 308, 36 }, bWeb = { 692, 94, 308, 36 }, bOff = { 692, 134, 308, 36 }, bSaver = { 692, 174, 308, 36 }, bSet = { 692, 214, 308, 36 }, bRadio = { 692, 254, 308, 36 }, bBooksMain = { 692, 294, 308, 36 };
static const int PY = 368;                                       // the music panel
static Btn bm[8];                                                // Songs Prev Play Next Stop Vol- Vol+ Shuffle
enum { M_SONGS, M_PREV, M_PLAY, M_NEXT, M_STOP, M_VDN, M_VUP, M_SHUF };
// ---- the song list
static const int ROWS = 8, RY = 64, RH = 58;
static const Btn bUp = { 860, 64, 140, 110 }, bDown = { 860, 184, 140, 110 }, bAll = { 860, 304, 140, 70 }, bShufAll = { 860, 384, 140, 70 },
                 bClose = { 860, 464, 140, 64 };

static bool listOpen = false;
static std::vector<String> songs;                                // full paths
static int listTop = 0;
static bool heldShown = false;
static uint32_t shownChanged = 0, shownSec = 0xFFFFFFFF;
static int shownVol = -1;
static bool shownPaused = false, shownShuf = false, shownActive = false;

static const char* mLabel(int i) {
  switch (i) {
    case M_SONGS: return "Songs";
    case M_PREV: return "Prev";
    case M_PLAY: return spkActive() && !spkPaused() ? "Pause" : "Play";
    case M_NEXT: return "Next";
    case M_STOP: return "Stop";
    case M_VDN: return "Vol -";
    case M_VUP: return "Vol +";
    default: return "Shuffle";
  }
}
static uint16_t mFace(int i) { return (i == M_SHUF && spkShuffle()) || (i == M_PLAY && spkActive() && !spkPaused()) ? ACCENT : FACE; }
static void drawM(int i, bool pressed = false) { p4lcd::button(bm[i], mLabel(i), F_BTN, pressed ? INK : mFace(i), pressed ? BLACK : INK, EDGE); }
static void drawSide(const Btn& b, bool pressed = false) {
  const char* t = &b == &bBooksMain ? "Books / Audiobooks" : &b == &bNext ? "Next page" : &b == &bHold ? (shelfUiHeld() ? "Turn pages" : "Hold page") : &b == &bWeb ? "Web address" : &b == &bRadio ? "Radio / SWL" : &b == &bSaver ? "Screen saver" : &b == &bSet ? "Settings" : "Screen off";
  uint16_t face = &b == &bHold && shelfUiHeld() ? ACCENT : FACE;
  p4lcd::button(b, t, F_BTN, pressed ? INK : face, pressed ? BLACK : INK, EDGE);
}

static String mmss(uint32_t ms) { char b[16]; uint32_t s = ms / 1000; snprintf(b, sizeof b, "%u:%02u", (unsigned)(s / 60), (unsigned)(s % 60)); return b; }

static void drawViz() {   // audio-reactive bars under the side buttons
  uint8_t lv[16]; spkVizLevels(lv);
  p4lcd::fill(692, 342, 308, 22, BLACK, false);
  for (int i = 0; i < 16; i++) {
    int h = 2 + lv[i] * 20 / 255;
    uint16_t c = i < 6 ? ACCENT : i < 11 ? 0x2D7F : 0xFD20;
    p4lcd::fill(696 + i * 19, 364 - h, 14, h, spkActive() && !spkPaused() ? c : EDGE, false);
  }
  p4lcd::flush(692, 342, 308, 22);
  p4lcd::text(880, 344, spkMuted() ? "SPK OFF" : "SPK ON", u8g2_font_6x10_tf, spkMuted() ? WARN : ACCENT, BLACK);
}
static void drawTitle() {
  p4lcd::fill(30, PY + 10, 964, 40, PLATE);
  String t = spkTitle(), e = spkError();
  if (!spkOk()) { p4lcd::text(36, PY + 14, "Speaker", F_TITLE, DIM, PLATE, 1, 950); return; }
  if (t.length()) p4lcd::text(36, PY + 14, t.c_str(), F_TITLE, INK, PLATE, 1, 950);
  else if (e.length()) p4lcd::text(36, PY + 14, ("Can't play that one: " + e).c_str(), F_TITLE, WARN, PLATE, 1, 950);
  else p4lcd::text(36, PY + 14, "Music", F_TITLE, DIM, PLATE, 1, 950);
}
static void drawInfo() {
  p4lcd::fill(30, PY + 56, 964, 34, PLATE);
  String s;
  if (!spkOk()) s = spkStatus();
  else if (spkActive()) {
    uint32_t pos, len; spkTime(pos, len);
    s = mmss(pos) + (len ? " / " + mmss(len) : String("")) + (spkPaused() ? "   (paused)" : "") + "     Song " + (spkIndex() + 1) + " of " + spkCount() +
        "     Volume " + spkVol() + "%";
  } else s = "Tap Songs to pick music from the Music and MIDI shelves.     Volume " + String(spkVol()) + "%";
  p4lcd::text(36, PY + 60, s.c_str(), F_INFO, spkOk() ? INK : WARN, PLATE, 1, 950);
  if (spkActive()) { uint32_t pos, len; spkTime(pos, len);
    p4lcd::fill(36, PY + 96, 952, 6, EDGE, false);
    if (len) p4lcd::fill(36, PY + 96, (int)(952ULL * pos / len), 6, ACCENT, false);
    p4lcd::flush(36, PY + 96, 952, 6); }
}

static void drawMain() {
  std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock());   // whole screen at once (3.6.31):
  // mirror task must not interleave and blank it when playback starts
  p4lcd::fill(0, 0, p4lcd::W, p4lcd::H, BLACK);
  p4lcd::frameAround();
  p4lcd::lastValid = false;                                    // the screen pages come back on the next draw
  drawSide(bNext); drawSide(bHold); drawSide(bWeb); drawSide(bOff); drawSide(bSaver); drawSide(bSet); drawSide(bRadio); drawSide(bBooksMain); drawViz();
  heldShown = shelfUiHeld();
  p4lcd::fill(18, PY, 988, 220, PLATE);
  for (int i = 0; i < 8; i++) drawM(i);
  drawTitle(); drawInfo();
  shownChanged = spkChanged(); shownVol = spkVol(); shownPaused = spkPaused(); shownShuf = spkShuffle(); shownActive = spkActive();
}

// ---- the song list
static String shownName(const String& p) {                       // "Music/Band/Song.mp3" -> "Band / Song"
  String n = p.substring(1); int sl = n.indexOf('/'); n = n.substring(sl + 1);
  int d = n.lastIndexOf('.'); if (d > 0) n = n.substring(0, d);
  n.replace("/", " / ");
  return n;
}
static void scanSongsDir(const String& dir, int depth) {          // Artist/Album/track.mp3 and deeper
  std::vector<DirEnt> v; listDir(dir, v, 3000);
  for (auto& e : v) {
    if (e.name.startsWith(".")) continue;
    String p = dir + "/" + e.name;
    if (e.dir) { if (depth < 3) scanSongsDir(p, depth + 1); }
    else { String e2 = e.name; e2.toLowerCase();
      if (spkCanPlay(e.name) || e2.endsWith(".flac") || e2.endsWith(".m4a") || e2.endsWith(".ogg") ||
          e2.endsWith(".opus") || e2.endsWith(".aac")) songs.push_back(p); }
    if (songs.size() > 8000) return;
  }
}
static void scanSongs() {
  songs.clear();
  FsGuard g;
  for (const char* shelf : { "/Music", "/MIDI", "/Opus" }) {
    size_t before = songs.size(); scanSongsDir(shelf, 0);
    Serial.printf("[shelf] Songs scan %s: %u songs\n", shelf, (unsigned)(songs.size() - before));
    esp_rom_printf("[shelf touch %lu ms] Songs scan %s: %u\n", (unsigned long)millis(), shelf, (unsigned)(songs.size() - before));
  }
  std::sort(songs.begin(), songs.end(), [](const String& a, const String& b) { return strcasecmp(shownName(a).c_str(), shownName(b).c_str()) < 0; });
}
static Btn rowBtn(int r) { return { 24, RY + r * RH, 816, RH - 8 }; }
static void drawRow(int r, bool pressed = false) {
  Btn b = rowBtn(r);
  int i = listTop + r;
  if (i >= (int)songs.size()) { p4lcd::fill(b.x, b.y, b.w, b.h, BLACK); return; }
  String t = songs[i].substring(songs[i].lastIndexOf('/') + 1); int d = t.lastIndexOf('.'); if (d > 0) t = t.substring(0, d);
  bool cur = spkActive() && t == spkTitle();
  uint16_t face = pressed ? INK : cur ? ACCENT : FACE;
  p4lcd::fill(b.x, b.y, b.w, b.h, EDGE, false);
  p4lcd::fill(b.x + 2, b.y + 2, b.w - 4, b.h - 4, face);
  p4lcd::text(b.x + 16, b.y + 12, shownName(songs[i]).c_str(), F_BTN, pressed ? BLACK : INK, face, 1, b.w - 32);
}
static void drawList() {
  std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock());   // whole screen at once: the
  // screen-pages task (mirror) must not interleave and blank/corrupt the list (3.6.30)
  esp_rom_printf("[shelf touch %lu ms] Songs drawList begin: %u songs top %d screenOn %d bl %d mirror %d\n",
                 (unsigned long)millis(), (unsigned)songs.size(), listTop, (int)screenIsOn(), p4lcd::blPct, (int)p4lcd::mirrorOn);
  if (screenIsOn()) p4lcd::backlight(100);
  p4lcd::fill(0, 0, p4lcd::W, p4lcd::H, BLACK);
  String h = "Songs: " + String(songs.size());
  if (songs.size() > ROWS) h += "     (" + String(listTop + 1) + "-" + String(std::min<int>(listTop + ROWS, songs.size())) + ")";
  p4lcd::text(24, 14, h.c_str(), F_TITLE, INK, BLACK);
  for (int r = 0; r < ROWS; r++) drawRow(r);
  if (songs.empty()) {
    p4lcd::text(40, 120, "No songs yet.", F_TITLE, INK, BLACK);
    p4lcd::text(40, 180, "Put music on the Music shelf (web /upload-folder)", F_INFO, DIM, BLACK);
    p4lcd::text(40, 216, "(from its web page), then tap Songs again.", F_INFO, DIM, BLACK);
  }
  p4lcd::button(bUp, "Up", F_BTN, FACE, INK, EDGE);
  p4lcd::button(bDown, "Down", F_BTN, FACE, INK, EDGE);
  p4lcd::button(bAll, "Play all", F_BTN, FACE, INK, EDGE);
  p4lcd::button(bShufAll, "Shuffle", F_BTN, FACE, INK, EDGE);
  p4lcd::button(bClose, "Close", F_BTN, FACE, INK, EDGE);
  p4lcd::text(24, 548, "Tap a song to play it (the rest follow).", F_INFO, DIM, BLACK);
  esp_rom_printf("[shelf touch %lu ms] Songs drawList done\n", (unsigned long)millis());
}
static void openList() {
  esp_rom_printf("[shelf touch %lu ms] Songs openList begin screenOn %d bl %d\n",
                 (unsigned long)millis(), (int)screenIsOn(), p4lcd::blPct);
  screenWake(); p4lcd::backlight(100);
  { std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock()); p4lcd::mirrorOn = false; }
  listOpen = true;
  p4lcd::fill(0, 0, p4lcd::W, p4lcd::H, BLACK);
  p4lcd::text(24, 14, "Looking for songs...", F_TITLE, INK, BLACK);
  scanSongs();
  esp_rom_printf("[shelf touch %lu ms] Songs scan done: %u songs\n", (unsigned long)millis(), (unsigned)songs.size());
  listTop = 0;
  String t = spkTitle();                                         // start at the song that's on
  if (t.length()) for (size_t i = 0; i < songs.size(); i++) if (songs[i].indexOf("/" + t + ".") >= 0) { listTop = i / ROWS * ROWS; break; }
  drawList();
}
static void closeList() {
  listOpen = false;
  { std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock()); p4lcd::mirrorOn = true; }
  screenWake(); p4lcd::backlight(100);
  drawMain();
}
static void playSongs(int index, bool shuffle) {   // Play all / Shuffle / row (3.6.31)
  std::vector<String> playable;
  int first = 0;
  for (size_t i = 0; i < songs.size(); i++) if (spkCanPlay(songs[i])) {
    if ((int)i == index) first = playable.size();
    playable.push_back(songs[i]);
  }
  esp_rom_printf("[shelf touch %lu ms] playSongs index %d shuffle %d: %u of %u playable\n",
                 (unsigned long)millis(), index, (int)shuffle, (unsigned)playable.size(), (unsigned)songs.size());
  Serial.printf("[shelf] Play all: %u playable of %u songs\n", (unsigned)playable.size(), (unsigned)songs.size());
  if (playable.empty()) {   // e.g. only Opus-converted uploads: say so, stay in list, no blank
    drawList();
    std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock());
    p4lcd::fill(24, 500, 816, 44, WARN);
    p4lcd::text(36, 508, "Speaker plays MP3/Opus/WAV/MIDI. These are web-only.", F_INFO, BLACK, WARN, 1, 792);
    p4lcd::text(36, 548, "Use /upload-folder for originals. Tap Close.", F_INFO, WARN, BLACK, 1, 792);
    return;
  }
  spkPlayList(playable, shuffle ? -1 : first, shuffle);
  closeList();
}

// ---- radio / SWL screen: direct MP3 streams from broadcasters who publish them
// (SomaFM, BBC World Service). WebSDR's author has not sanctioned third-party
// clients, so no WebSDR protocol here. KiwiSDR independent clients are an
// established thing; Wayne's own PC relay (kiwi-relay.py) makes one personal
// connection, identifies as AC9HP, respects the owner's slot/time limits, and
// re-serves WAV on his LAN for this screen to tune. Broadcastify: bookmark only.
struct Station { const char* name; const char* url; };
static const Station STATIONS[] = {
  {"BBC World Service", "https://stream.live.vc.bbcmedia.co.uk/bbc_world_service"},
  {"SomaFM Groove Salad", "https://ice1.somafm.com/groovesalad-128-mp3"},
  {"SomaFM Drone Zone", "https://ice1.somafm.com/dronezone-128-mp3"},
  {"SomaFM Lush", "https://ice1.somafm.com/lush-128-mp3"},
  {"SomaFM Secret Agent", "https://ice1.somafm.com/secretagent-128-mp3"},
  {"SomaFM Sonic Universe", "https://ice1.somafm.com/sonicuniverse-128-mp3"},
  {"SomaFM Illinois St Lounge", "https://ice1.somafm.com/illstreet-128-mp3"},
  {"SomaFM Deep Space One", "https://ice1.somafm.com/deepspaceone-128-mp3"},
  {"SomaFM Mission Control", "https://ice1.somafm.com/missioncontrol-128-mp3"},
  {"SomaFM Fluid", "https://ice1.somafm.com/fluid-128-mp3"},
  {"SomaFM ThistleRadio", "https://ice1.somafm.com/thistle-128-mp3"},
  {"SomaFM Metal Detector", "https://ice1.somafm.com/metal-128-mp3"},
  {"SomaFM Left Coast 70s", "https://ice1.somafm.com/seventies-128-mp3"},
};
static const int NST = sizeof(STATIONS) / sizeof(STATIONS[0]);
static bool radioOpen = false, kiwiOpen = false;
static int radioTop = 0;
static const Btn bStop2 = { 860, 384, 140, 70 }, bKiwi = { 860, 304, 140, 70 };
static void drawRadio() {
  std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock());
  p4lcd::fill(0, 0, p4lcd::W, p4lcd::H, BLACK);
  p4lcd::text(24, 14, "Radio / SWL", F_TITLE, INK, BLACK);
  for (int i = 0; i < 6; i++) {
    Btn b = rowBtn(i);
    int idx = radioTop + i;
    p4lcd::fill(b.x, b.y, b.w, b.h, EDGE, false);
    p4lcd::fill(b.x + 2, b.y + 2, b.w - 4, b.h - 4, FACE);
    if (idx < NST) p4lcd::text(b.x + 16, b.y + 12, STATIONS[idx].name, F_BTN, INK, FACE, 1, b.w - 32);
  }
  p4lcd::text(24, 420, "Direct streams only. WebSDR: no third-party clients sanctioned -", F_INFO, DIM, BLACK);
  p4lcd::text(24, 452, "use websdr.org in a browser. KiwiSDR: via your PC relay (right).", F_INFO, DIM, BLACK);
  p4lcd::text(24, 492, "Scanner: Broadcastify terms likewise; use their app/site.", F_INFO, DIM, BLACK);
  p4lcd::button(bUp, "Up", F_BTN, FACE, INK, EDGE);
  p4lcd::button(bDown, "Down", F_BTN, FACE, INK, EDGE);
  p4lcd::button(bKiwi, "KiwiSDR", F_BTN, FACE, INK, EDGE);
  p4lcd::button(bClose, "Close", F_BTN, FACE, INK, EDGE);
  p4lcd::button(bStop2, "Stop", F_BTN, FACE, INK, EDGE);
}

// ---- KiwiSDR via PC relay (config at /websdr)
static Preferences kiwiPref;
String kiwiCfg(const char* k, const char* dflt) {
  if (!kiwiPref.begin("kiwi", true)) return dflt;
  String v = kiwiPref.getString(k, dflt); kiwiPref.end(); return v;
}
void kiwiCfgSet(const char* k, const String& v) {
  if (kiwiPref.begin("kiwi", false)) { kiwiPref.putString(k, v); kiwiPref.end(); }
}
struct KiwiStation { const char* name; const char* host; int port; };
static const KiwiStation KIWI_STATIONS[] = {
  {"AB9MQ Carlock IL","ab9mq.hopto.org",8073},{"K9MQ NW Indiana","sdr.k9mq.com",8073},
  {"NA5B Washington DC","na5b.com",8073},{"N8GA Cable OH","hill.n8ga.org",8073},
  {"KFS Half Moon Bay CA","69.27.184.58",8073},{"KPH Point Reyes CA","kphsdr.com",8073},
  {"WA2ZKD Rochester NY","jimlill.com",8073},{"W1CLM Champaign IL","kiwisdr.moxley.us",8073},
};
static const int NKIWI = sizeof(KIWI_STATIONS)/sizeof(KIWI_STATIONS[0]);
static int kiwiStation = 0;
static double kiwiFreq = 7100.0;                       // kHz
static int kiwiMode = 1, kiwiBw = 2;                   // LSB, 2400
static const char* KIWI_MODES[] = {"am", "lsb", "usb", "cw"};
static const int KIWI_BWS[] = {500, 1800, 2400, 4500, 9000};
static const Btn kbF[6] = {{24,180,150,70},{190,180,150,70},{356,180,150,70},{522,180,150,70},{688,180,150,70},{854,180,150,70}};
static const Btn kbMode = {24,280,220,70}, kbBw = {270,280,220,70}, kbPlay = {516,280,220,70}, kbStop = {762,280,242,70}, kbStation = {24,368,620,56};
static void drawKiwi() {
  std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock());
  p4lcd::fill(0, 0, p4lcd::W, p4lcd::H, BLACK);
  p4lcd::text(24, 14, "KiwiSDR via PC relay", F_TITLE, INK, BLACK);
  char b[96];
  snprintf(b, sizeof b, "%.1f kHz   %s   BW %d Hz", kiwiFreq, KIWI_MODES[kiwiMode], KIWI_BWS[kiwiBw]);
  p4lcd::text(24, 80, b, F_TITLE, ACCENT, BLACK);
  String relay = kiwiCfg("relay", ""), host = kiwiCfg("host", "ab9mq.hopto.org");
  String cfg = String("Direct: ") + KIWI_STATIONS[kiwiStation].host + "  (relay fallback at /websdr)"; (void)relay; (void)host;
  p4lcd::text(24, 128, cfg.c_str(), F_INFO, relay.length() ? DIM : WARN, BLACK, 1, 980);
  const char* fl[6] = {"-100", "-10", "-1", "+1", "+10", "+100"};
  for (int i = 0; i < 6; i++) p4lcd::button(kbF[i], fl[i], F_BTN, FACE, INK, EDGE);
  p4lcd::button(kbMode, "Mode", F_BTN, FACE, INK, EDGE);
  p4lcd::button(kbBw, "Bandwidth", F_BTN, FACE, INK, EDGE);
  p4lcd::button(kbPlay, "Play", F_BTN, ACCENT, BLACK, EDGE);
  p4lcd::button(kbStop, "Stop", F_BTN, FACE, INK, EDGE);
  p4lcd::button(kbStation, (String("Station: ") + KIWI_STATIONS[kiwiStation].name + "  >").c_str(), F_BTN, FACE, INK, EDGE);
  p4lcd::text(24, 440, "Direct from Shelf (no relay). One personal connection via your PC, identified as AC9HP. Default Kiwi: AB9MQ (Illinois).", F_INFO, DIM, BLACK, 1, 980);
  p4lcd::text(24, 472, "Respect the receiver owner's slot and time limits; Stop frees it.", F_INFO, DIM, BLACK);
  p4lcd::button(bClose, "Close", F_BTN, FACE, INK, EDGE);
}
static String kiwiQuery() {
  char b[256];
  snprintf(b, sizeof b, "host=%s&port=%s&freq=%.1f&mode=%s&bw=%d&user=AC9HP",
           kiwiCfg("host", "ab9mq.hopto.org").c_str(), kiwiCfg("port", "8073").c_str(), kiwiFreq,
           KIWI_MODES[kiwiMode], KIWI_BWS[kiwiBw]);
  return b;
}
static void kiwiTune() { spkKiwiTune(kiwiFreq, kiwiMode, KIWI_BWS[kiwiBw]); }
static void kiwiPlay() {
  spkKiwiTune(kiwiFreq, kiwiMode, KIWI_BWS[kiwiBw]);
  String url = String("kiwi://") + KIWI_STATIONS[kiwiStation].host + ":" + KIWI_STATIONS[kiwiStation].port;
  char t[80]; snprintf(t, sizeof t, "KiwiSDR %s %.1f kHz %s", KIWI_STATIONS[kiwiStation].name, kiwiFreq, KIWI_MODES[kiwiMode]);
  Serial.printf("[kiwi] direct play %s\n", url.c_str());
  spkPlayUrl(url, t);
}

// ---- screen saver: full-screen music-synced animation, touch to exit
static bool saverOpen = false;
static void drawSaver() {
  std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock());
  uint8_t lv[16]; spkVizLevels(lv);
  p4lcd::fill(0, 0, p4lcd::W, p4lcd::H, BLACK, false);
  uint32_t now = millis();
  for (int i = 0; i < 48; i++) {
    float base = lv[i * 16 / 48] / 255.0f;
    float wave = 0.35f + 0.65f * base + 0.18f * sinf(now / 280.0f + i * 0.55f);
    int h = 24 + (int)(340 * wave * wave);
    if (h > 420) h = 420;
    uint16_t c = i % 3 == 0 ? ACCENT : i % 3 == 1 ? 0x2D7F : 0xFD20;
    p4lcd::fill(32 + i * 20, 470 - h, 14, h, spkActive() && !spkPaused() ? c : EDGE, false);
  }
  p4lcd::flush(0, 40, p4lcd::W, 440);
  int tw = p4lcd::textW("AC9HP", F_TITLE, 3);
  p4lcd::textGold((p4lcd::W - tw) / 2, 56, "AC9HP", F_TITLE, BLACK, 3);
  String t = spkTitle();
  if (t.length()) p4lcd::text((p4lcd::W - p4lcd::textW(t.c_str(), F_TITLE)) / 2, 500, t.c_str(), F_TITLE, INK, BLACK, 1, 980);
  else p4lcd::text(24, 500, "Screen saver - tap to exit", F_INFO, DIM, BLACK);
}


// ---- settings: Wi-Fi (on-screen keyboard), themes, photo frame
static bool setOpen = false, kbOpen = false, frameOpen = false;
static String kbBuf, kbTitle; static int kbField = 0;   // 0 ssid, 1 pass
static bool kbShift = false;
static String setSsid, setPass, setEqCall, setEqPass;
static const Btn sbSsid={24,70,476,54}, sbPass={524,70,476,54}, sbEqCall={24,132,476,54},
                 sbEqPass={524,132,476,54}, sbSave={24,194,310,56}, sbForget={358,194,310,56},
                 sbTheme={692,194,308,56}, sbFrame={24,258,310,56}, sbEqFrame={358,258,310,56},
                 sbEqDl={692,258,308,56}, sbHot={24,322,476,56}, sbBooks={524,322,476,56};
static void drawSettings() {
  std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock());
  p4lcd::fill(0,0,p4lcd::W,p4lcd::H,BLACK);
  p4lcd::text(24,14,"Settings",F_TITLE,INK,BLACK);
  String ip = WiFi.status()==WL_CONNECTED ? WiFi.localIP().toString() : String("not connected");
  p4lcd::text(400,20,("Wi-Fi: "+ip).c_str(),F_INFO,DIM,BLACK);
  auto row=[&](const Btn& b,const String& t){ p4lcd::fill(b.x,b.y,b.w,b.h,EDGE,false);
    p4lcd::fill(b.x+2,b.y+2,b.w-4,b.h-4,FACE); p4lcd::text(b.x+16,b.y+16,t.c_str(),F_BTN,INK,FACE,1,b.w-32); };
  row(sbSsid,"Wi-Fi: "+(setSsid.length()?setSsid:String("(tap to set)")));
  row(sbPass,"Wi-Fi pass: "+(setPass.length()?String("********"):String("(tap to set)")));
  row(sbEqCall,"eQSL call: "+(setEqCall.length()?setEqCall:String("(tap to set)")));
  row(sbEqPass,"eQSL pass: "+(setEqPass.length()?String("********"):String("(tap to set)")));
  p4lcd::button(sbSave,"Save + restart",F_BTN,ACCENT,BLACK,EDGE);
  p4lcd::button(sbForget,"Forget Wi-Fi",F_BTN,FACE,INK,EDGE);
  p4lcd::button(sbTheme,(String("Theme: ")+THEMES[themeIdx].name).c_str(),F_BTN,FACE,INK,EDGE);
  p4lcd::button(sbFrame,"Photo Frame",F_BTN,FACE,INK,EDGE);
  p4lcd::button(sbEqFrame,"eQSL Frame",F_BTN,FACE,INK,EDGE);
  p4lcd::button(sbEqDl,eqslDownloading()?"Stop eQSL dl":"Download eQSL",F_BTN,FACE,INK,EDGE);
  p4lcd::button(sbHot,"Hotspot mode",F_BTN,FACE,INK,EDGE);
  p4lcd::button(sbBooks,"Books (LibriVox/Gutenberg)",F_BTN,FACE,INK,EDGE);
  p4lcd::text(24,396,eqslStatus().c_str(),F_INFO,DIM,BLACK,1,980);
  p4lcd::text(24,428,"eQSL: own cards, paced slower than 6/min per eQSL spec, resumable.",F_INFO,DIM,BLACK);
  p4lcd::text(24,460,"Photo Frame: JPEG + MJPEG from Pictures/Videos; sidecar .mp3 = audio.",F_INFO,DIM,BLACK);
  p4lcd::button(bClose,"Close",F_BTN,FACE,INK,EDGE);
}
static const char* KB_ROWS[4] = {"1234567890-","qwertyuiop","asdfghjkl","zxcvbnm.,"};
static void drawKeyboard() {
  std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock());
  p4lcd::fill(0,0,p4lcd::W,p4lcd::H,BLACK);
  p4lcd::text(24,14,kbTitle.c_str(),F_TITLE,INK,BLACK);
  p4lcd::fill(24,64,976,56,PLATE);
  String shown = (kbField==1||kbField==3) ? String("********").substring(0,std::min<size_t>(kbBuf.length(),8)) : kbBuf;
  p4lcd::text(36,76,(shown+"_").c_str(),F_TITLE,INK,PLATE,1,950);
  for (int r=0;r<4;r++) {
    int n=strlen(KB_ROWS[r]);
    for (int i=0;i<n;i++) {
      char c=KB_ROWS[r][i]; if (kbShift && c>='a' && c<='z') c-=32;
      Btn b={24+i*92+(r==3?46:0),140+r*78,84,68};
      char lab[2]={c,0}; p4lcd::button(b,lab,F_BTN,FACE,INK,EDGE);
    }
  }
  p4lcd::button({24,452,150,64},"Shift",F_BTN,kbShift?ACCENT:FACE,kbShift?BLACK:INK,EDGE);
  p4lcd::button({190,452,360,64},"Space",F_BTN,FACE,INK,EDGE);
  p4lcd::button({566,452,150,64},"Del",F_BTN,FACE,INK,EDGE);
  p4lcd::button({732,452,130,64},"OK",F_BTN,ACCENT,BLACK,EDGE);
  p4lcd::button({878,452,122,64},"Cancel",F_BTN,FACE,INK,EDGE);
}
static int kbHit(int x,int y) {  // char, or -2 shift -3 space -4 del -5 ok -6 cancel
  for (int r=0;r<4;r++){ int n=strlen(KB_ROWS[r]);
    for (int i=0;i<n;i++){ Btn b={24+i*92+(r==3?46:0),140+r*78,84,68};
      if (p4lcd::inBtn(b,x,y)){ char c=KB_ROWS[r][i]; if(kbShift&&c>='a'&&c<='z')c-=32; return c; } } }
  if (p4lcd::inBtn({24,452,150,64},x,y)) return -2;
  if (p4lcd::inBtn({190,452,360,64},x,y)) return ' ';
  if (p4lcd::inBtn({566,452,150,64},x,y)) return -4;
  if (p4lcd::inBtn({732,452,130,64},x,y)) return -5;
  if (p4lcd::inBtn({878,452,122,64},x,y)) return -6;
  return -1;
}
// photo frame state
static std::vector<String> frameFiles; static MjpegPlayer frameVid;
static bool frameIsVideo=false; static uint32_t frameNextAt=0;
static void frameScanDir(const String& dir,int depth){
  std::vector<DirEnt> v; listDir(dir,v,3000);
  for(auto& e:v){ if(e.name.startsWith("."))continue; String p=dir+"/"+e.name;
    if(e.dir){ if(depth<2) frameScanDir(p,depth+1); }
    else { String e2=e.name; e2.toLowerCase();
      if(e2.endsWith(".jpg")||e2.endsWith(".jpeg")||e2.endsWith(".mjpeg")||e2.endsWith(".mjpg")||e2.endsWith(".avi"))
        frameFiles.push_back(p); } }
}
static void frameNext() {
  frameVid.close(); frameIsVideo=false;
  if (frameFiles.empty()) { drawSettings(); return; }
  String p = frameFiles[esp_random()%frameFiles.size()];
  String e=p; e.toLowerCase();
  Serial.printf("[frame] %s\n",p.c_str());
  if (e.endsWith(".jpg")||e.endsWith(".jpeg")) {
    if (!frameShowJpegFile(p)) { frameNextAt=millis()+500; return; }
    frameNextAt=millis()+6000;
  } else {
    if (!frameVid.open(p) || !frameVid.nextFrame()) { frameNextAt=millis()+500; return; }
    frameIsVideo=true; frameNextAt=millis()+100;
    String side=p.substring(0,p.lastIndexOf('.'))+".mp3";
    if (store->exists(side)) spkPlayList({side},0,false);   // sidecar audio
  }
}
static void frameStart(bool eqslOnly = false) {
  frameFiles.clear(); FsGuard g;
  if (eqslOnly) frameScanDir("/Pictures/eQSL",0);
  else { frameScanDir("/Pictures",0); frameScanDir("/Videos",0); }
  Serial.printf("[frame] %u files\n",(unsigned)frameFiles.size());
  if (frameFiles.empty()) { drawSettings();
    std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock());
    p4lcd::text(24,500,"No JPEG/MJPEG in Pictures or Videos yet.",F_INFO,WARN,BLACK); return; }
  frameOpen=true; { std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock()); p4lcd::mirrorOn=false; }
  frameNext();
}

// ---- books: Gutenberg reader + LibriVox play/resume (download via /books web page)
static bool booksOpen=false, readerOpen=false;
static std::vector<String> bookPaths; static std::vector<bool> bookIsLv;
static String readerFile; static uint32_t readerOff=0;
static String readerChunk(uint32_t off, int n) {
  FsGuard g; File f = store->open(readerFile, "r"); if (!f) return "";
  f.seek(off); String out; out.reserve(n);
  while ((int)out.length() < n && f.available()) out += (char)f.read();
  return out;
}
static void drawBooks() {
  bookPaths.clear(); bookIsLv.clear();
  std::vector<DirEnt> v;
  if (listDir("/Books/LibriVox", v)) for (auto& e : v) if (e.dir) { bookPaths.push_back("/Books/LibriVox/"+e.name); bookIsLv.push_back(true); }
  v.clear();
  if (listDir("/Books/Gutenberg", v)) for (auto& e : v) if (!e.dir && e.name.endsWith(".txt")) { bookPaths.push_back("/Books/Gutenberg/"+e.name); bookIsLv.push_back(false); }
  std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock());
  p4lcd::fill(0,0,p4lcd::W,p4lcd::H,BLACK);
  p4lcd::text(24,14,"Books",F_TITLE,INK,BLACK);
  p4lcd::text(300,20,"download more at /books on the web page",F_INFO,DIM,BLACK);
  if (bookPaths.empty()) p4lcd::text(24,90,"No books yet. Open /books in a browser to search LibriVox / Gutenberg.",F_INFO,WARN,BLACK,1,980);
  for (size_t i = 0; i < bookPaths.size() && i < 7; i++) {
    Btn b = {24, 70 + (int)i * 64, 976, 56};
    String name = bookPaths[i].substring(bookPaths[i].lastIndexOf('/') + 1);
    p4lcd::button(b, ((bookIsLv[i] ? "[audio] " : "[read] ") + name).c_str(), F_BTN, FACE, INK, EDGE);
  }
  p4lcd::button(bClose,"Close",F_BTN,FACE,INK,EDGE);
}
static const Btn rbPrev={24,516,200,64}, rbNext={244,516,200,64}, rbRead={464,516,300,64};
static void drawReader() {
  String chunk = readerChunk(readerOff, 2400);
  std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock());
  p4lcd::fill(0,0,p4lcd::W,p4lcd::H,BLACK);
  String name = readerFile.substring(readerFile.lastIndexOf('/') + 1);
  p4lcd::text(24,10,name.c_str(),F_BTN,ACCENT,BLACK,1,760);
  p4lcd::text(820,10,("@" + String(readerOff)).c_str(),F_INFO,DIM,BLACK);
  int y = 52; String line;
  auto flush = [&]() { if (line.length()) { p4lcd::text(24,y,line.c_str(),F_INFO,INK,BLACK,1,980); y += 26; line = ""; } };
  for (size_t i = 0; i < chunk.length() && y < 500; i++) {
    char c = chunk[i];
    if (c == '\n') { flush(); continue; }
    if (c == '\r' || (uint8_t)c < 32) continue;
    line += c;
    if (line.length() >= 64) { int sp = line.lastIndexOf(' '); if (sp > 30) { String rest = line.substring(sp+1); line = line.substring(0,sp); flush(); line = rest; } else flush(); }
  }
  flush();
  p4lcd::button(rbPrev,"Prev page",F_BTN,FACE,INK,EDGE);
  p4lcd::button(rbNext,"Next page",F_BTN,FACE,INK,EDGE);
  p4lcd::button(rbRead,"Read aloud (relay TTS)",F_BTN,FACE,INK,EDGE);
  p4lcd::button(bClose,"Close",F_BTN,FACE,INK,EDGE);
}
static void readerSave() { Preferences pr; if (pr.begin("reader",false)) { pr.putString("file",readerFile); pr.putUInt("off",readerOff); pr.end(); } }
static void booksPlayLv(const String& dir) {
  std::vector<DirEnt> v; std::vector<String> paths;
  if (listDir(dir, v)) { std::sort(v.begin(), v.end(), [](const DirEnt& a, const DirEnt& b){ return a.name < b.name; });
    for (auto& e : v) if (!e.dir && spkCanPlay(e.name)) paths.push_back(dir + "/" + e.name); }
  if (paths.empty()) return;
  Preferences pr; int idx = 0; uint32_t pos = 0;
  if (pr.begin("lvresume", true)) { if (pr.getString("dir","") == dir) { idx = pr.getInt("idx",0); pos = pr.getUInt("pos",0); } pr.end(); }
  if (idx < 0 || idx >= (int)paths.size()) { idx = 0; pos = 0; }
  spkPlayListAt(paths, idx, pos);
}

// ---- touches
static int pressedId = -1;                                       // what the finger went down on
static bool fingerOnPage = false, swallow = false;
enum { ID_NEXT = 100, ID_HOLD, ID_WEB, ID_OFF, ID_UP, ID_DOWN, ID_ALL, ID_SHUFALL, ID_CLOSE, ID_RADIO, ID_MUTE, ID_SAVER, ID_SET, ID_SSID, ID_PASS, ID_SAVE, ID_FORGET, ID_THEME, ID_FRAME, ID_HOT, ID_EQCALL, ID_EQPASS, ID_EQFRAME, ID_EQDL, ID_KIWI, ID_KSTATION, ID_KMODE, ID_KBW, ID_KPLAY, ID_BOOKS, ID_RPREV, ID_RNEXT, ID_RREAD, ID_KF = 150, ID_ROW = 200, ID_BROW = 300 };
static int hit(int x, int y) {
  if (kbOpen || frameOpen) return -1;
  if (readerOpen) {
    if (p4lcd::inBtn(bClose,x,y)) return ID_CLOSE;
    if (p4lcd::inBtn(rbPrev,x,y)) return ID_RPREV;
    if (p4lcd::inBtn(rbNext,x,y)) return ID_RNEXT;
    if (p4lcd::inBtn(rbRead,x,y)) return ID_RREAD;
    return -1;
  }
  if (booksOpen) {
    if (p4lcd::inBtn(bClose,x,y)) return ID_CLOSE;
    for (size_t i = 0; i < bookPaths.size() && i < 7; i++)
      if (p4lcd::inBtn({24, 70 + (int)i * 64, 976, 56}, x, y)) return ID_BROW + (int)i;
    return -1;
  }
  if (setOpen) {
    if (p4lcd::inBtn(bClose,x,y)) return ID_CLOSE;
    if (p4lcd::inBtn(sbSsid,x,y)) return ID_SSID;
    if (p4lcd::inBtn(sbPass,x,y)) return ID_PASS;
    if (p4lcd::inBtn(sbSave,x,y)) return ID_SAVE;
    if (p4lcd::inBtn(sbForget,x,y)) return ID_FORGET;
    if (p4lcd::inBtn(sbTheme,x,y)) return ID_THEME;
    if (p4lcd::inBtn(sbFrame,x,y)) return ID_FRAME;
    if (p4lcd::inBtn(sbHot,x,y)) return ID_HOT;
    if (p4lcd::inBtn(sbEqCall,x,y)) return ID_EQCALL;
    if (p4lcd::inBtn(sbEqPass,x,y)) return ID_EQPASS;
    if (p4lcd::inBtn(sbEqFrame,x,y)) return ID_EQFRAME;
    if (p4lcd::inBtn(sbEqDl,x,y)) return ID_EQDL;
    if (p4lcd::inBtn(sbBooks,x,y)) return ID_BOOKS;
    return -1;
  }
  if (kiwiOpen) {
    if (p4lcd::inBtn(bClose, x, y)) return ID_CLOSE;
    for (int i = 0; i < 6; i++) if (p4lcd::inBtn(kbF[i], x, y)) return ID_KF + i;
    if (p4lcd::inBtn(kbMode, x, y)) return ID_KMODE;
    if (p4lcd::inBtn(kbBw, x, y)) return ID_KBW;
    if (p4lcd::inBtn(kbStation, x, y)) return ID_KSTATION;
    if (p4lcd::inBtn(kbPlay, x, y)) return ID_KPLAY;
    if (p4lcd::inBtn(kbStop, x, y)) return M_STOP;
    return -1;
  }
  if (radioOpen) {
    if (p4lcd::inBtn(bClose, x, y)) return ID_CLOSE;
    if (p4lcd::inBtn(bStop2, x, y)) return M_STOP;
    if (p4lcd::inBtn(bUp, x, y)) return ID_UP;
    if (p4lcd::inBtn(bDown, x, y)) return ID_DOWN;
    if (p4lcd::inBtn(bKiwi, x, y)) return ID_KIWI;
    for (int r = 0; r < 6 && radioTop + r < NST; r++) if (p4lcd::inBtn(rowBtn(r), x, y)) return ID_ROW + r;
    return -1;
  }
  if (listOpen) {
    if (p4lcd::inBtn(bUp, x, y)) return ID_UP;
    if (p4lcd::inBtn(bDown, x, y)) return ID_DOWN;
    if (p4lcd::inBtn(bAll, x, y)) return ID_ALL;
    if (p4lcd::inBtn(bShufAll, x, y)) return ID_SHUFALL;
    if (p4lcd::inBtn(bClose, x, y)) return ID_CLOSE;
    for (int r = 0; r < ROWS; r++) if (listTop + r < (int)songs.size() && p4lcd::inBtn(rowBtn(r), x, y)) return ID_ROW + r;
    return -1;
  }
  if (p4lcd::inBtn(bNext, x, y)) return ID_NEXT;
  if (p4lcd::inBtn(bHold, x, y)) return ID_HOLD;
  if (p4lcd::inBtn(bWeb, x, y)) return ID_WEB;
  if (p4lcd::inBtn(bOff, x, y)) return ID_OFF;
  if (p4lcd::inBtn(bSaver, x, y)) return ID_SAVER;
  if (p4lcd::inBtn(bSet, x, y)) return ID_SET;
  if (p4lcd::inBtn(bRadio, x, y)) return ID_RADIO;
  if (p4lcd::inBtn(bBooksMain, x, y)) return ID_BOOKS;
  if (x >= 692 && x < 1000 && y >= 342 && y < 364) return ID_MUTE;
  for (int i = 0; i < 8; i++) if (p4lcd::inBtn(bm[i], x, y)) return i;
  return -1;
}
static void drawId(int id, bool pressed) {
  if (id < 0) return;
  if (id < 8) drawM(id, pressed);
  else if (id == ID_NEXT) drawSide(bNext, pressed);
  else if (id == ID_HOLD) drawSide(bHold, pressed);
  else if (id == ID_WEB) drawSide(bWeb, pressed);
  else if (id == ID_OFF) drawSide(bOff, pressed);
  else if (id == ID_RADIO) drawSide(bRadio, pressed);
  else if (id == ID_SAVER) drawSide(bSaver, pressed);
  else if (id == ID_SET) drawSide(bSet, pressed);
  else if (id == ID_BOOKS) drawSide(bBooksMain, pressed);
  else if (id == ID_MUTE) drawViz();
  else if (setOpen || kbOpen || booksOpen || readerOpen || kiwiOpen || radioOpen) { /* overlay screens redraw whole after act */ }
  else if (id >= ID_ROW) drawRow(id - ID_ROW, pressed);
  else {
    const Btn& b = id == ID_UP ? bUp : id == ID_DOWN ? bDown : id == ID_ALL ? bAll : id == ID_SHUFALL ? bShufAll : bClose;
    const char* t = id == ID_UP ? "Up" : id == ID_DOWN ? "Down" : id == ID_ALL ? "Play all" : id == ID_SHUFALL ? "Shuffle" : "Close";
    p4lcd::button(b, t, F_BTN, pressed ? INK : FACE, pressed ? BLACK : INK, EDGE);
  }
}
static const char* idName(int id) {
  switch (id) {
    case M_SONGS: return "Songs"; case M_PREV: return "Prev"; case M_PLAY: return "Play/Pause";
    case M_NEXT: return "Next"; case M_STOP: return "Stop"; case M_VDN: return "Vol-";
    case M_VUP: return "Vol+"; case M_SHUF: return "Shuffle";
    case ID_NEXT: return "Next page"; case ID_HOLD: return "Hold page";
    case ID_WEB: return "Web address"; case ID_OFF: return "Screen off";
    case ID_RADIO: return "Radio"; case ID_SAVER: return "Screen saver";
    case ID_SET: return "Settings"; case ID_THEME: return "Theme"; case ID_FRAME: return "Photo Frame";
    case ID_SSID: return "Wi-Fi name"; case ID_PASS: return "Wi-Fi pass"; case ID_SAVE: return "Save Wi-Fi"; case ID_FORGET: return "Forget Wi-Fi"; case ID_HOT: return "Hotspot"; case ID_EQCALL: return "eQSL call"; case ID_EQPASS: return "eQSL pass"; case ID_EQFRAME: return "eQSL Frame"; case ID_EQDL: return "Download eQSL"; case ID_BOOKS: return "Books"; case ID_KIWI: return "KiwiSDR"; case ID_KSTATION: return "Kiwi station"; case ID_KMODE: return "Kiwi mode"; case ID_KBW: return "Kiwi BW"; case ID_KPLAY: return "Kiwi play"; case ID_MUTE: return "Speaker on/off";
    case ID_UP: return "List Up"; case ID_DOWN: return "List Down";
    case ID_ALL: return "Play all"; case ID_SHUFALL: return "Shuffle all"; case ID_CLOSE: return "Close";
    default: return id >= ID_ROW ? "Row" : id >= ID_KF ? "Kiwi freq" : "none";
  }
}
static void act(int id) {
  switch (id) {
    case M_SONGS: openList(); return;
    case M_PREV: spkPrev(); break;
    case M_PLAY: if (!spkActive() && spkCount() == 0) { openList(); return; } spkToggle(); break;
    case M_NEXT: spkNext(); break;
    case M_STOP: spkStop(); break;
    case M_VDN: spkSetVol(spkVol() - 5); break;
    case M_VUP: spkSetVol(spkVol() + 5); break;
    case M_SHUF: spkSetShuffle(!spkShuffle()); break;
    case ID_NEXT: shelfUiNextPage(); break;
    case ID_HOLD: shelfUiToggleHold(); break;
    case ID_WEB: shelfUiStatusPage(); break;
    case ID_OFF: screenSleep(); break;
    case ID_RADIO: radioOpen = true; { std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock()); p4lcd::mirrorOn = false; } drawRadio(); return;
    case ID_MUTE: spkSetMuted(!spkMuted()); drawViz(); return;
    case ID_UP: if (radioOpen) { radioTop = std::max(0, radioTop - 6); drawRadio(); return; }
                if (listTop > 0) { listTop = std::max(0, listTop - ROWS); drawList(); return; } break;
    case ID_DOWN: if (radioOpen) { radioTop = std::min(std::max(0, NST - 6), radioTop + 6); drawRadio(); return; }
                  if (listTop + ROWS < (int)songs.size()) { listTop += ROWS; drawList(); return; } break;
    case ID_SET: { Preferences pr; if(pr.begin("shelf",true)){ setSsid=pr.getString("ssid",""); setPass=pr.getString("pass",""); pr.end(); }
                   { Preferences e; if(e.begin("eqsl",true)){ setEqCall=e.getString("call",""); setEqPass=e.getString("pass",""); e.end(); } }
                   setOpen=true; { std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock()); p4lcd::mirrorOn=false; } drawSettings(); return; }
    case ID_SSID: kbField=0; kbBuf=setSsid; kbTitle="Wi-Fi name"; kbOpen=true; drawKeyboard(); return;
    case ID_PASS: kbField=1; kbBuf=setPass; kbTitle="Wi-Fi password"; kbOpen=true; drawKeyboard(); return;
    case ID_SAVE: { Preferences pr; if(pr.begin("shelf",false)){ pr.putString("ssid",setSsid); pr.putString("pass",setPass); pr.putString("mode","home"); pr.end(); }
                    Serial.println("[shelf] Wi-Fi saved from settings, restarting"); delay(300); ESP.restart(); return; }
    case ID_FORGET: { Preferences pr; if(pr.begin("shelf",false)){ pr.remove("ssid"); pr.remove("pass"); pr.end(); } setSsid=""; setPass=""; drawSettings(); return; }
    case ID_HOT: { Preferences pr; if(pr.begin("shelf",false)){ pr.putString("mode","hotspot"); pr.end(); } delay(300); ESP.restart(); return; }
    case ID_THEME: applyTheme(themeIdx+1,true); drawSettings(); return;
    case ID_FRAME: frameStart(); return;
    case ID_EQFRAME: frameStart(true); return;
    case ID_EQCALL: kbField=2; kbBuf=setEqCall; kbTitle="eQSL callsign"; kbOpen=true; drawKeyboard(); return;
    case ID_EQPASS: kbField=3; kbBuf=setEqPass; kbTitle="eQSL password"; kbOpen=true; drawKeyboard(); return;
    case ID_EQDL: { Preferences e; if(e.begin("eqsl",false)){ e.putString("call",setEqCall); e.putString("pass",setEqPass); e.end(); }
                    eqslStartDownload(); drawSettings(); return; }
    case ID_BOOKS: booksOpen = true; drawBooks(); return;
    case ID_RPREV: readerOff = readerOff > 1600 ? readerOff - 1600 : 0; readerSave(); drawReader(); return;
    case ID_RNEXT: readerOff += 1600; readerSave(); drawReader(); return;
    case ID_RREAD: { String relay = kiwiCfg("relay", "");
      if (relay.length()) { String t = readerChunk(readerOff, 600);
        String enc; const char* hex = "0123456789ABCDEF";
        for (size_t i = 0; i < t.length(); i++) { char c = t[i];
          if (isalnum((uint8_t)c)) enc += c; else { enc += '%'; enc += hex[(uint8_t)c>>4]; enc += hex[(uint8_t)c&15]; } }
        spkPlayUrl("http://" + relay + ":8766/tts.wav?text=" + enc, "Read aloud");
      } else { std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock());
        p4lcd::text(24,486,"Set the PC relay IP on /websdr first (TTS runs on the PC).",F_INFO,WARN,BLACK); }
      return; }
    case ID_SAVER: saverOpen = true; { std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock()); p4lcd::mirrorOn = false; } drawSaver(); return;
    case ID_KIWI: kiwiOpen = true; drawKiwi(); return;
    case ID_KMODE: kiwiMode = (kiwiMode + 1) % 4; kiwiTune(); drawKiwi(); return;
    case ID_KBW: kiwiBw = (kiwiBw + 1) % 5; kiwiTune(); drawKiwi(); return;
    case ID_KSTATION: kiwiStation = (kiwiStation + 1) % NKIWI; kiwiCfgSet("host", KIWI_STATIONS[kiwiStation].host); if (spkActive()) kiwiPlay(); drawKiwi(); return;
    case ID_KPLAY: kiwiPlay(); drawKiwi(); return;
    case ID_ALL: playSongs(0, false); return;
    case ID_SHUFALL: playSongs(-1, true); return;
    case ID_CLOSE: if (readerOpen) { readerOpen=false; readerSave(); drawBooks(); return; }
                   if (booksOpen) { booksOpen=false; if (setOpen) drawSettings(); else { std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock()); p4lcd::mirrorOn=true; drawMain(); } return; }
                   if (setOpen) { setOpen=false; { std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock()); p4lcd::mirrorOn=true; } screenWake(); p4lcd::backlight(100); drawMain(); return; }
                   if (kiwiOpen) { kiwiOpen = false; drawRadio(); return; }
                   if (radioOpen) { radioOpen = false; { std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock()); p4lcd::mirrorOn = true; } screenWake(); p4lcd::backlight(100); drawMain(); return; } closeList(); return;
    default:
      if (id >= ID_KF && id < ID_ROW) { static const double d[6] = {-100,-10,-1,1,10,100};
        kiwiFreq += d[id - ID_KF]; if (kiwiFreq < 10) kiwiFreq = 10; if (kiwiFreq > 30000) kiwiFreq = 30000;
        kiwiTune(); drawKiwi(); return; }
      if (id >= ID_BROW) { int i = id - ID_BROW;
        if (i < (int)bookPaths.size()) {
          if (bookIsLv[i]) { booksPlayLv(bookPaths[i]); booksOpen=false; setOpen=false;
            { std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock()); p4lcd::mirrorOn=true; } drawMain(); }
          else { readerFile = bookPaths[i]; readerOff = 0;
            Preferences pr; if (pr.begin("reader",true)) { if (pr.getString("file","") == readerFile) readerOff = pr.getUInt("off",0); pr.end(); }
            readerOpen = true; drawReader(); }
        } return; }
      if (id >= ID_ROW && radioOpen) { int idx = radioTop + id - ID_ROW;
        spkPlayUrl(STATIONS[idx].url, STATIONS[idx].name);
        radioOpen = false; { std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock()); p4lcd::mirrorOn = true; } screenWake(); p4lcd::backlight(100); drawMain(); return; }
      if (id >= ID_ROW) { playSongs(listTop + id - ID_ROW, spkShuffle()); return; }
  }
}

// Full redraw (called periodically from loop): recovers the picture if the
// frame buffer was cleared/corrupted or the mirror cache went stale, which
// otherwise leaves a black screen with the backlight on.
void p4UiRedraw() {
  esp_rom_printf("[shelf touch %lu ms] periodic redraw, list %d screenOn %d\n",
                 (unsigned long)millis(), (int)listOpen, (int)screenIsOn());
  if (frameOpen) return;
  if (kbOpen) { drawKeyboard(); return; }
  if (readerOpen) { drawReader(); return; }
  if (booksOpen) { drawBooks(); return; }
  if (setOpen) { drawSettings(); return; }
  if (saverOpen) { drawSaver(); return; }
  if (kiwiOpen) { drawKiwi(); return; }
  if (radioOpen) { drawRadio(); return; }
  if (listOpen) { drawList(); return; }
  drawMain();
}

static void drawSplash() {   // AC9HP in gold Audiowide (RigDeck splash), audiowave bars
  std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock());
  p4lcd::fill(0, 0, p4lcd::W, p4lcd::H, BLACK);
  static const int HGT[36] = {10,20,32,50,74,104,138,168,190,168,138,104,74,50,32,20,10,24,
                              42,68,98,132,162,184,162,132,98,68,42,24,14,26,46,74,50,22};
  for (int i = 0; i < 36; i++) {
    int h = HGT[i] / 2, x = 112 + i * 23;
    uint16_t c = i % 3 == 0 ? ACCENT : i % 3 == 1 ? 0x2D7F : 0xFD20;
    p4lcd::fill(x, 128 - h / 2, 13, h, c, false);
    p4lcd::fill(x, 512 - h / 2, 13, h, c, false);
  }
  p4lcd::flush(0, 60, p4lcd::W, 130); p4lcd::flush(0, 450, p4lcd::W, 130);
  int tw = p4lcd::textW("AC9HP", F_TITLE, 4);
  p4lcd::textGold((p4lcd::W - tw) / 2, 190, "AC9HP", F_TITLE, BLACK, 4);
  const char* sub = "T H E   S H E L F";
  p4lcd::text((p4lcd::W - p4lcd::textW(sub, F_TITLE)) / 2, 372, sub, F_TITLE, DIM, BLACK);
  const char* cred = "Tidy-Pro-Plus by Charles KD8WKY (hardwaremack-prog)";
  p4lcd::text((p4lcd::W - p4lcd::textW(cred, F_INFO)) / 2, 420, cred, F_INFO, DIM, BLACK);
  Serial.println("[shelf] AC9HP gold splash");
  delay(2000);
}
void p4UiBegin() {
  { Preferences pr; int t=0; if(pr.begin("shelfui",true)){ t=pr.getInt("theme",0); pr.end(); } applyTheme(t,false); }
  for (int i = 0; i < 8; i++) bm[i] = { 30 + i * 122, PY + 108, 112, 98 };
  drawSplash();
  Serial.println("[shelf] touch buttons: drawing");
  drawMain();
  Serial.println("[shelf] touch buttons: up; starting the speaker");
  // the speaker starts on its own task: if the codec doesn't answer, the screen and the rest carry on
  xTaskCreatePinnedToCore([](void *) { spkBegin(); Serial.printf("[shelf] %s\n", spkStatus().c_str()); vTaskDelete(nullptr); },
                          "spkstart", 6144, nullptr, 2, nullptr, 1);
}

// Called every few ms from the button code. True while a finger that went down on the screen pages
// is still down: that works just like holding the PRG button.
bool p4UiTick() {
  static uint32_t lastPoll = 0, lastInfo = 0, lastSaver = 0;
  if (saverOpen && millis() - lastSaver >= 100) { lastSaver = millis(); drawSaver(); }
  if (frameOpen && (int32_t)(millis() - frameNextAt) >= 0) {
    if (frameIsVideo) { if (frameVid.nextFrame()) frameNextAt = millis() + 100; else frameNext(); }
    else frameNext();
  }
  static bool down = false;
  static int fx = 0, fy = 0;
  uint32_t now = millis();
  if (now - lastPoll >= 20) {
    lastPoll = now;
    int x, y;
    bool d = p4lcd::touchPanel(x, y);
    if (d) { fx = x; fy = y; }
    if (d && !down) {                                            // finger down
      Serial.printf("[shelf touch] down raw %d,%d mapped %d,%d screenOn %d list %d\n", p4lcd::gtRawX, p4lcd::gtRawY, x, y, (int)screenIsOn(), (int)listOpen);
      esp_rom_printf("[shelf touch %lu ms] down raw %d,%d mapped %d,%d n %d screenOn %d list %d\n",
                     (unsigned long)millis(), p4lcd::gtRawX, p4lcd::gtRawY, x, y, p4lcd::gtN,
                     (int)screenIsOn(), (int)listOpen);
      if (kbOpen) { int k = kbHit(x, y);
        if (k == -2) kbShift = !kbShift;
        else if (k == -4) { if (kbBuf.length()) kbBuf.remove(kbBuf.length()-1); }
        else if (k == -5) { if (kbField==0) setSsid=kbBuf; else if (kbField==1) setPass=kbBuf;
                            else if (kbField==2) setEqCall=kbBuf; else setEqPass=kbBuf;
                            kbOpen=false; drawSettings(); swallow=true; }
        else if (k == -6) { kbOpen=false; drawSettings(); swallow=true; }
        else if (k > 0 && kbBuf.length() < 63) kbBuf += (char)k;
        if (kbOpen) drawKeyboard();
      }
      else if (frameOpen) { frameOpen=false; frameVid.close(); swallow=true;
        { std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock()); p4lcd::mirrorOn=true; }
        screenWake(); p4lcd::backlight(100); drawMain(); }
      else if (saverOpen) { saverOpen = false; swallow = true; { std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock()); p4lcd::mirrorOn = true; } screenWake(); p4lcd::backlight(100); drawMain(); }
      else if (!screenIsOn()) { screenWake(); p4lcd::backlight(100); swallow = true; if (listOpen) drawList(); else if (kiwiOpen) drawKiwi(); else if (radioOpen) drawRadio(); }
      else if (!listOpen && !radioOpen && !setOpen && !kbOpen && !booksOpen && !readerOpen && !kiwiOpen && !saverOpen && !frameOpen && x >= p4lcd::X0 - 6 && x < p4lcd::X0 + 128 * p4lcd::SCALE + 6 && y >= p4lcd::Y0 - 6 && y < p4lcd::Y0 + 64 * p4lcd::SCALE + 6) { fingerOnPage = true; screenWake(); }
      else { screenWake(); pressedId = hit(x, y);
             esp_rom_printf("[shelf touch %lu ms] pressed id %d (%s)\n", (unsigned long)millis(), pressedId, idName(pressedId));
             drawId(pressedId, true); }
    }
    if (!d && down) {                                            // finger up
      int id = pressedId; pressedId = -1;
      esp_rom_printf("[shelf touch %lu ms] up at %d,%d id %d (%s) hit %d screenOn %d\n",
                     (unsigned long)millis(), fx, fy, id, idName(id), hit(fx, fy), (int)screenIsOn());
      if (id >= 0) {
        drawId(id, false);
        if (hit(fx, fy) == id) {
          esp_rom_printf("[shelf touch %lu ms] act %d (%s) begin\n", (unsigned long)millis(), id, idName(id));
          Serial.printf("[shelf touch] act %d (%s) begin\n", id, idName(id));
          act(id);
          if (id != ID_OFF) {                                    // repaint whole screen after every button:
            screenWake(); p4lcd::backlight(100);                 // never end an act asleep (radio blank, 3.6.31)
            if (frameOpen) {} else if (kbOpen) drawKeyboard(); else if (setOpen) drawSettings(); else if (saverOpen) drawSaver(); else if (kiwiOpen) drawKiwi(); else if (radioOpen) drawRadio(); else if (listOpen) drawList(); else drawMain();
          }
          esp_rom_printf("[shelf touch %lu ms] act %d (%s) done, screenOn %d list %d bl %d\n",
                         (unsigned long)millis(), id, idName(id), (int)screenIsOn(), (int)listOpen, p4lcd::blPct);
          Serial.printf("[shelf touch] act %d (%s) done, screenOn %d list %d\n", id, idName(id), (int)screenIsOn(), (int)listOpen);
        }
      }
      fingerOnPage = false; swallow = false;
    }
    down = d;
  }
  if ((listOpen || radioOpen) && now - lastInfo >= 1000) { lastInfo = now; screenWake(); }
  if (!listOpen && !radioOpen && !setOpen && !kbOpen && !booksOpen && !readerOpen && !kiwiOpen && !saverOpen && !frameOpen && now - lastInfo >= 200) {                      // keep the player and buttons up to date
    lastInfo = now;
    uint32_t pos, len; spkTime(pos, len);
    if (spkChanged() != shownChanged) {
      shownChanged = spkChanged();
      drawTitle();
      if (spkPaused() != shownPaused || spkActive() != shownActive) { shownPaused = spkPaused(); shownActive = spkActive(); drawM(M_PLAY); }
      if (spkShuffle() != shownShuf) { shownShuf = spkShuffle(); drawM(M_SHUF); }
      shownSec = 0xFFFFFFFF;
    }
    if (pos / 1000 != shownSec || spkVol() != shownVol) { shownSec = pos / 1000; shownVol = spkVol(); drawInfo(); }
    if (shelfUiHeld() != heldShown && pressedId != ID_HOLD) { heldShown = shelfUiHeld(); drawSide(bHold); }
    drawViz();
  }
  return fingerOnPage && !swallow;
}
bool p4UiListOpen() { return listOpen || radioOpen; }
#endif

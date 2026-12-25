// The Shelf on the ESP32-P4 7" board: the touch screen.
//   top left:  the usual 128x64 screen pages, 5x bigger (a tap there works like the PRG button)
//   right:     Apps, Next page, Hold page / Turn pages, Web address, Screen off,
//              Visualizer, Photo Slide, Settings (Radio/SWL + Books live in Apps)
//   bottom:    the music player for the speaker: Songs, Prev, Play / Pause, Next, Stop, Vol -, Vol +, Shuffle
//   Songs:     a list of the MP3, Opus, WAV and MIDI files on the Music and MIDI shelves (and one folder down)
#if defined(SHELF_P4)
#include "shelf.h"
#include "p4_lcd.h"
#include "p4_speaker.h"
#include "p4_books.h"
#include "p4_frame.h"
#include "p4_eqsl.h"
#include "p4_digi.h"
#include "p4_ham.h"
#include "p4_games.h"
#include "p4_cwtrain.h"
#include <random>
#include <algorithm>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <Preferences.h>
#include <nvs_flash.h>
#include <math.h>

void shelfUiNextPage();                             // main.cpp
void shelfUiToggleHold();
bool shelfUiHeld(); bool shelfUiOnHamClock();
void shelfUiStatusPage();
void shelfUiShowSlide(int which);   // 0 history, 1 comic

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
// 8 side buttons filling 12..329 (viz strip at 342): Radio/SWL and Books
// were removed from the front page - both are still in the Apps launcher.
static const Btn bApps = { 692, 12, 308, 37 }, bNext = { 692, 52, 308, 37 }, bHold = { 692, 92, 308, 37 }, bWeb = { 692, 132, 308, 37 }, bOff = { 692, 172, 308, 37 }, bSaver = { 692, 212, 308, 37 }, bPhotoSlide = { 692, 252, 308, 37 }, bSet = { 692, 292, 308, 37 };
static const int PY = 368;                                       // the music panel
static Btn bm[8];                                                // Songs Prev Play Next Stop Vol- Vol+ Shuffle
enum { M_SONGS, M_PREV, M_PLAY, M_NEXT, M_STOP, M_VDN, M_VUP, M_SHUF };
// ---- the song list
static const int ROWS = 8, RY = 64, RH = 58;
static const Btn bUp = { 860, 64, 140, 110 }, bDown = { 860, 184, 140, 110 }, bAll = { 860, 304, 140, 70 }, bShufAll = { 860, 384, 140, 70 },
                 bClose = { 860, 464, 140, 64 };

static bool listOpen = false;
static bool appsOpen = false;   // app launcher grid (stays under child screens; Close returns to it)
static int appMenu = 0;         // launcher submenu: 0 Apps, 1 Media, 2 Ham Tools, 3 Daily, 4 Games, 5 Radio
static int hamOpen = -1;        // HamKind screen open, or -1
static bool logOpen = false;    // logbook screen
static bool morseOpen = false;  // Morse trainer screen
static void drawHam(); static void drawLog(); static void drawMorse();
static void drawLauncher();
static bool mediaOpen = false, mediaView = false;
static void drawMedia();
static std::vector<String> songs;                                // current view (full paths)
static std::vector<String> allSongs;                             // everything scanned
static int listTop = 0;
// Songs views: 0 all, 1 artists, 2 albums, 3 filtered (category/search)
static int songView = 0;
static String songFilter;                                        // category name or search text
static std::vector<std::pair<String,int>> songCats;
static String songSearch;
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
  const char* t = &b == &bApps ? "Apps" : &b == &bNext ? "Next page" : &b == &bHold ? (shelfUiHeld() ? "Turn pages" : "Hold page") : &b == &bWeb ? "Web address" : &b == &bSaver ? "Visualizer" : &b == &bPhotoSlide ? "Photo Slide" : &b == &bSet ? "Settings" : "Screen off";
  uint16_t face = &b == &bApps ? ACCENT : &b == &bHold && shelfUiHeld() ? ACCENT : FACE;
  p4lcd::button(b, t, F_BTN, pressed ? INK : face, pressed || &b == &bApps ? BLACK : INK, EDGE);
}

static String mmss(uint32_t ms) { char b[16]; uint32_t s = ms / 1000; snprintf(b, sizeof b, "%u:%02u", (unsigned)(s / 60), (unsigned)(s % 60)); return b; }

static void drawViz() {   // audio-reactive bars under the side buttons
  p4lcd::Batch batch;
  uint8_t lv[16]; spkVizLevels(lv);
  p4lcd::fill(692, 342, 308, 22, BLACK, false);
  for (int i = 0; i < 12; i++) {   // bars stop before the SPK label (was a dashed line under Settings)
    int h = 2 + lv[i] * 20 / 255;
    uint16_t c = i < 5 ? ACCENT : i < 9 ? 0x2D7F : 0xFD20;
    p4lcd::fill(696 + i * 15, 364 - h, 11, h, spkActive() && !spkPaused() ? c : EDGE, false);
  }
  p4lcd::flush(692, 342, 308, 22);
  p4lcd::text(880, 344, spkMuted() ? "SPK OFF" : "SPK ON", u8g2_font_6x10_tf, spkMuted() ? WARN : ACCENT, BLACK);
}
static void drawTitle() {
  p4lcd::Batch batch;
  p4lcd::fill(30, PY + 10, 964, 40, PLATE);
  String t = spkTitle(), e = spkError();
  if (!spkOk()) { p4lcd::text(36, PY + 14, "Speaker", F_TITLE, DIM, PLATE, 1, 950); return; }
  if (t.length()) p4lcd::text(36, PY + 14, t.c_str(), F_TITLE, INK, PLATE, 1, 950);
  else if (e.length()) p4lcd::text(36, PY + 14, ("Can't play that one: " + e).c_str(), F_TITLE, WARN, PLATE, 1, 950);
  else p4lcd::text(36, PY + 14, "Music", F_TITLE, DIM, PLATE, 1, 950);
}
static void drawInfo() {
  p4lcd::Batch batch;
  p4lcd::fill(30, PY + 56, 964, 34, PLATE);
  String s;
  if (!spkOk()) s = spkStatus();
  else if (spkActive()) {
    uint32_t pos, len; spkTime(pos, len);
    String e = spkError();
    s = mmss(pos) + (len ? " / " + mmss(len) : String("")) + (spkPaused() ? "   (paused)" : "") + "     Song " + (spkIndex() + 1) + " of " + spkCount() +
        "     Volume " + spkVol() + "%" +
        (e.length() ? "     " + e : spkOpening() ? String("     Opening...") : String(""));
  } else s = "Tap Songs to pick music from the Music and MIDI shelves.     Volume " + String(spkVol()) + "%";
  p4lcd::text(36, PY + 60, s.c_str(), F_INFO, spkOk() ? INK : WARN, PLATE, 1, 950);
  if (spkActive()) { uint32_t pos, len; spkTime(pos, len);
    p4lcd::fill(36, PY + 96, 952, 6, EDGE, false);
    if (len) p4lcd::fill(36, PY + 96, (int)(952ULL * pos / len), 6, ACCENT, false);
    p4lcd::flush(36, PY + 96, 952, 6); }
}

static void drawWait(const char* msg) {   // busy box, presented at once
  p4lcd::Batch batch;
  p4lcd::fill(262, 220, 500, 150, EDGE, false);
  p4lcd::fill(266, 224, 492, 142, PLATE, false);
  p4lcd::flush(262, 220, 500, 150);
  const char* h = "Please wait...";
  p4lcd::text((p4lcd::W - p4lcd::textW(h, F_TITLE)) / 2, 246, h, F_TITLE, ACCENT, PLATE);
  p4lcd::text((p4lcd::W - p4lcd::textW(msg, F_INFO)) / 2, 302, msg, F_INFO, INK, PLATE, 1, 470);
}
static void drawMain() {
  p4lcd::Batch batch;   // compose in shadow, present once (no flicker)   // whole screen at once (3.6.31):
  // mirror task must not interleave and blank it when playback starts
  // Fill around the page area only (3.6.36): clearing the whole screen then
  // redrawing buttons/Music/page piece by piece was the visible flicker, and
  // erasing the page made it flash black until the page task repainted it.
  { int px = p4lcd::X0 - 6, py = p4lcd::Y0 - 6, pw = 128 * p4lcd::SCALE + 12, ph = 64 * p4lcd::SCALE + 12;
    p4lcd::fill(0, 0, p4lcd::W, py, BLACK, false);
    p4lcd::fill(0, py + ph, p4lcd::W, p4lcd::H - py - ph, BLACK, false);
    p4lcd::fill(0, py, px, ph, BLACK, false);
    p4lcd::fill(px + pw, py, p4lcd::W - px - pw, ph, BLACK, false);
    p4lcd::flush(0, 0, p4lcd::W, p4lcd::H); }
  p4lcd::frameAround();
  p4lcd::invalidatePage();                                     // page repaints (batched) on next draw
  drawSide(bApps); drawSide(bNext); drawSide(bHold); drawSide(bWeb); drawSide(bOff); drawSide(bSaver); drawSide(bPhotoSlide); drawSide(bSet); drawViz();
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
          e2.endsWith(".opus") || e2.endsWith(".aac")) allSongs.push_back(p); }
    if (allSongs.size() > 8000) return;
  }
}
static void applySongView();
static void scanSongs() {
  allSongs.clear(); songs.clear();
  FsGuard g;
  for (const char* shelf : { "/Music", "/MIDI", "/Opus" }) {
    size_t before = allSongs.size(); scanSongsDir(shelf, 0);
    Serial.printf("[shelf] Songs scan %s: %u songs\n", shelf, (unsigned)(allSongs.size() - before));
    esp_rom_printf("[shelf touch %lu ms] Songs scan %s: %u\n", (unsigned long)millis(), shelf, (unsigned)(allSongs.size() - before));
  }
  std::sort(allSongs.begin(), allSongs.end(), [](const String& a, const String& b) { return strcasecmp(shownName(a).c_str(), shownName(b).c_str()) < 0; });
  applySongView();
}
// Category of a song path: artist = first folder under the shelf,
// album = second. Loose files group under "(loose songs)"/"(no album)".
static String songCatOf(const String& p, int kind) {   // kind 1 artist, 2 album
  String n = p.substring(1); int sl = n.indexOf('/'); n = n.substring(sl + 1);
  std::vector<String> parts; int at = 0;
  while (true) { int i = n.indexOf('/', at); if (i < 0) { parts.push_back(n.substring(at)); break; } parts.push_back(n.substring(at, i)); at = i + 1; }
  if (kind == 1) return parts.size() >= 2 ? parts[0] : String("(loose songs)");
  return parts.size() >= 3 ? parts[1] : String("(no album)");
}
static void applySongView() {
  songs.clear(); songCats.clear(); listTop = 0;
  if (songView == 1 || songView == 2) {
    for (auto& p : allSongs) {
      String c = songCatOf(p, songView);
      bool found = false;
      for (auto& pr : songCats) if (pr.first == c) { pr.second++; found = true; break; }
      if (!found) songCats.push_back({c, 1});
    }
    std::sort(songCats.begin(), songCats.end(),
              [](const std::pair<String,int>& a, const std::pair<String,int>& b) { return strcasecmp(a.first.c_str(), b.first.c_str()) < 0; });
    return;
  }
  for (auto& p : allSongs) {
    if (songView == 3) {
      if (songSearch.length()) {
        String hay = shownName(p); hay.toLowerCase(); String q = songSearch; q.toLowerCase();
        if (hay.indexOf(q) < 0) continue;
      } else if (songCatOf(p, songFilter.startsWith("Album: ") ? 2 : 1) !=
                 songFilter.substring(songFilter.indexOf(' ') + 1)) continue;
    }
    songs.push_back(p);
  }
}
static Btn rowBtn(int r) { return { 24, RY + r * RH, 760, RH - 8 }; }
static void drawRow(int r, bool pressed = false) {
  Btn b = rowBtn(r);
  int i = listTop + r;
  if (songView == 1 || songView == 2) {
    if (i >= (int)songCats.size()) { p4lcd::fill(b.x, b.y, b.w, b.h, BLACK); return; }
    uint16_t face = pressed ? INK : FACE;
    p4lcd::fill(b.x, b.y, b.w, b.h, EDGE, false);
    p4lcd::fill(b.x + 2, b.y + 2, b.w - 4, b.h - 4, face);
    p4lcd::text(b.x + 16, b.y + 12, songCats[i].first.c_str(), F_BTN, pressed ? BLACK : INK, face, 1, b.w - 140);
    String cnt = String(songCats[i].second) + (songCats[i].second == 1 ? " song" : " songs");
    p4lcd::text(b.x + b.w - 16 - p4lcd::textW(cnt.c_str(), F_INFO), b.y + 16, cnt.c_str(), F_INFO, pressed ? BLACK : DIM, face);
    return;
  }
  if (i >= (int)songs.size()) { p4lcd::fill(b.x, b.y, b.w, b.h, BLACK); return; }
  String t = songs[i].substring(songs[i].lastIndexOf('/') + 1); int d = t.lastIndexOf('.'); if (d > 0) t = t.substring(0, d);
  bool cur = spkActive() && t == spkTitle();
  uint16_t face = pressed ? INK : cur ? ACCENT : FACE;
  p4lcd::fill(b.x, b.y, b.w, b.h, EDGE, false);
  p4lcd::fill(b.x + 2, b.y + 2, b.w - 4, b.h - 4, face);
  p4lcd::text(b.x + 16, b.y + 12, shownName(songs[i]).c_str(), F_BTN, pressed ? BLACK : INK, face, 1, b.w - 32);
}
static void drawList() {
  p4lcd::Batch batch;   // compose in shadow, present once (no flicker)   // whole screen at once: the
  // screen-pages task (mirror) must not interleave and blank/corrupt the list (3.6.30)
  esp_rom_printf("[shelf touch %lu ms] Songs drawList begin: %u songs top %d screenOn %d bl %d mirror %d\n",
                 (unsigned long)millis(), (unsigned)songs.size(), listTop, (int)screenIsOn(), p4lcd::blPct, (int)p4lcd::mirrorOn);
  if (screenIsOn()) p4lcd::backlight(100);
  p4lcd::fill(0, 0, p4lcd::W, p4lcd::H, BLACK);
  int total = (songView == 1 || songView == 2) ? (int)songCats.size() : (int)songs.size();
  String h = songView == 1 ? "Artists: " + String(total)
           : songView == 2 ? "Albums: " + String(total)
           : songView == 3 ? songFilter + "  (" + String(total) + ")"
           : "Songs: " + String(total);
  if (total > ROWS) h += "  (" + String(listTop + 1) + "-" + String(std::min<int>(listTop + ROWS, total)) + ")";
  p4lcd::text(24, 14, h.c_str(), F_TITLE, INK, BLACK, 1, 368);
  { const char* chips[4] = {"All", "Artists", "Albums", "Search"};
    for (int i = 0; i < 4; i++) {
      Btn cb = {400 + i * 152, 8, 144, 44};
      bool on = (i == 0 && songView == 0) || (i == 1 && songView == 1) ||
                (i == 2 && songView == 2) || (i == 3 && songView == 3 && songSearch.length());
      p4lcd::button(cb, chips[i], F_BTN, on ? ACCENT : FACE, on ? BLACK : INK, EDGE);
    } }
  { const char* az[9] = {"#", "ABC", "DEF", "GHI", "JKL", "MNO", "PQRS", "TUV", "WXYZ"};
    for (int i = 0; i < 9; i++)
      p4lcd::button({792, RY + i * 52, 56, 46}, az[i], u8g2_font_6x10_tf, FACE, INK, EDGE); }
  for (int r = 0; r < ROWS; r++) drawRow(r);
  if (total == 0 && songView == 3) {
    p4lcd::text(40, 120, "Nothing matches.", F_TITLE, INK, BLACK);
    p4lcd::text(40, 180, "Tap All to see every song again.", F_INFO, DIM, BLACK);
  } else if (songs.empty() && songView == 0) {
    p4lcd::text(40, 120, "No songs yet.", F_TITLE, INK, BLACK);
    p4lcd::text(40, 180, "Put music on the Music shelf (web /upload-folder)", F_INFO, DIM, BLACK);
    p4lcd::text(40, 216, "(from its web page), then tap Songs again.", F_INFO, DIM, BLACK);
  }
  p4lcd::button(bUp, "Up", F_BTN, FACE, INK, EDGE);
  p4lcd::button(bDown, "Down", F_BTN, FACE, INK, EDGE);
  p4lcd::button(bAll, "Play all", F_BTN, FACE, INK, EDGE);
  p4lcd::button(bShufAll, "Shuffle", F_BTN, FACE, INK, EDGE);
  p4lcd::button(bClose, "Close", F_BTN, FACE, INK, EDGE);
  p4lcd::text(24, 548, songView == 1 || songView == 2 ? "Tap a name to see its songs. A-Z rail jumps; tap again for next letter."
                      : "Tap a song to play it (the rest follow). A-Z rail jumps; tap again for next letter.", F_INFO, DIM, BLACK, 1, 820);
  esp_rom_printf("[shelf touch %lu ms] Songs drawList done\n", (unsigned long)millis());
}
static void openList() {
  esp_rom_printf("[shelf touch %lu ms] Songs openList begin screenOn %d bl %d\n",
                 (unsigned long)millis(), (int)screenIsOn(), p4lcd::blPct);
  screenWake(); p4lcd::backlight(100);
  { std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock()); p4lcd::mirrorOn = false; }
  listOpen = true;
  { p4lcd::Batch batch; p4lcd::fill(0, 0, p4lcd::W, p4lcd::H, BLACK); }
  drawWait("Looking for songs...");
  songView = 0; songFilter = ""; songSearch = "";
  scanSongs();
  esp_rom_printf("[shelf touch %lu ms] Songs scan done: %u songs\n", (unsigned long)millis(), (unsigned)songs.size());
  listTop = 0;
  String t = spkTitle();                                         // start at the song that's on
  if (t.length()) for (size_t i = 0; i < songs.size(); i++) if (songs[i].indexOf("/" + t + ".") >= 0) { listTop = i / ROWS * ROWS; break; }
  drawList();
}
static void closeList() {
  listOpen = false;
  // Hand the song paths back: allSongs + songs duplicate a String per track in
  // internal RAM (~2,000 tracks), and keeping them for the whole boot shrank
  // the margin the web server needs (2026-12-20 async_tcp abort). The speaker
  // keeps its own playlist copy, so playback is unaffected; reopening rescans.
  { std::vector<String> empty; songs.swap(empty); }
  { std::vector<String> empty; allSongs.swap(empty); }
  { std::vector<std::pair<String,int>> empty; songCats.swap(empty); }
  screenWake(); p4lcd::backlight(100);
  if (appsOpen) { drawLauncher(); return; }
  { std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock()); p4lcd::mirrorOn = true; }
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
  drawList();   // stay in Music; Close exits manually (main has Play/Pause)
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
static uint32_t radioShownVer = 0;
static int radioCat = 0;   // 0 = built-in SWL list, then Radio Browser categories
static String radioSearchTerm;
struct RadioCat { const char* name; const char* tag; };   // tag "" = most popular
static const RadioCat RADIO_CATS[] = {
  {"Channels (SD/GitHub)", nullptr}, {"Indiana", "state:Indiana"}, {"Popular", ""},
  {"News", "news"}, {"Talk", "talk"}, {"Public Radio", "public radio"}, {"NPR", "npr"},
  {"Ham Radio", "name:Amateur Radio"}, {"Shortwave", "shortwave"}, {"Weather", "weather"},
  {"Sports", "sports"}, {"Classical", "classical"}, {"Jazz", "jazz"}, {"Blues", "blues"},
  {"Rock", "rock"}, {"Classic Rock", "classic rock"}, {"Metal", "metal"}, {"Pop", "pop"},
  {"Country", "country"}, {"Oldies", "oldies"}, {"70s", "70s"}, {"80s", "80s"}, {"90s", "90s"},
  {"Dance", "dance"}, {"Electronic", "electronic"}, {"Ambient", "ambient"},
  {"Hip Hop", "hip hop"}, {"R&B Soul", "soul"}, {"Reggae", "reggae"}, {"Folk", "folk"},
  {"Bluegrass", "bluegrass"}, {"Christian", "christian"}, {"Gospel", "gospel"},
  {"Latin", "latin"}, {"World", "world music"}, {"Comedy", "comedy"}, {"College", "college"},
  {"SomaFM", "name:SomaFM"}, {"BBC", "name:BBC"},
};
static const int NRADIOCATS = sizeof(RADIO_CATS) / sizeof(RADIO_CATS[0]);
static const Btn radioSearchBtn = {24, 516, 200, 64}, radioCatBtn = {240, 516, 300, 64},
                 radioUpdateBtn = {556, 516, 200, 64};
static int radioCount() {
  if (radioCat == 0 && !radioSearchTerm.length()) {
    int n = radioChannelCount();
    return n ? n : NST;   // SD/GitHub channels file, else built-in list
  }
  return radioStationCount();
}
static const Btn bStop2 = { 860, 384, 140, 70 }, bKiwi = { 860, 304, 140, 70 };
static void vizLoadSettings();   // defined with the visualizer state below
static int vizMeterStyle = 0;    // 0 cream, 1 black, 2 green glow (NVS shelfui/meterstyle)
// Old AM/FM receiver-style analog meter: backlit dial, dB scale, needle with
// spring ballistics (overshoot/settle). Dial face cached; only needle redraws.
static float meterPos = 0, meterVel = 0; static uint32_t meterLastMs = 0;
static uint16_t* meterCache = nullptr; static String meterCacheKey;
static const Btn meterBox = { 24, 414, 812, 96 };
static void drawRadioMeter() {
  if (!p4lcd::fb) return;
  static bool meterLoaded = false; if (!meterLoaded) { meterLoaded = true; vizLoadSettings(); }
  p4lcd::Batch batch;
  String title = spkActive() ? spkTitle() : String("");
  char key[96]; snprintf(key, sizeof key, "%d|%s|%d", vizMeterStyle, title.c_str(), (int)spkActive());
  if (!meterCache) meterCache = (uint16_t*)heap_caps_malloc((size_t)meterBox.w * meterBox.h * 2,
                                                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (meterCache && meterCacheKey != key) {
    meterCacheKey = key;
    // dial face by style: 0 cream backlit, 1 black/white, 2 green glow
    uint16_t faceTop = vizMeterStyle == 0 ? p4lcd::rgb(250, 238, 205)
                     : vizMeterStyle == 1 ? p4lcd::rgb(28, 28, 34) : p4lcd::rgb(8, 34, 22);
    uint16_t faceBot = vizMeterStyle == 0 ? p4lcd::rgb(232, 205, 150)
                     : vizMeterStyle == 1 ? p4lcd::rgb(12, 12, 16) : p4lcd::rgb(4, 20, 14);
    uint16_t ink = vizMeterStyle == 0 ? p4lcd::rgb(40, 30, 18)
                 : vizMeterStyle == 1 ? 0xFFFF : p4lcd::rgb(120, 255, 170);
    p4lcd::gradV(meterBox.x, meterBox.y, meterBox.w, meterBox.h, faceTop, faceBot);
    p4lcd::fill(meterBox.x, meterBox.y, meterBox.w, 3, EDGE, false);
    p4lcd::fill(meterBox.x, meterBox.y + meterBox.h - 3, meterBox.w, 3, EDGE, false);
    int px = meterBox.x + meterBox.w / 2, py = meterBox.y + meterBox.h - 8;
    const char* labs[7] = {"-20", "-10", "-7", "-5", "-3", "0", "+3"};
    for (int i = 0; i <= 24; i++) {   // arc ticks, red zone past 0 dB
      float u = i / 24.0f, a = (-50 + u * 100) * 0.0174533f;
      float r1 = 76, r0 = i % 4 == 0 ? 62 : 68;
      uint16_t c = u > 0.83f ? 0xF800 : ink;
      p4lcd::lineAA(px + sinf(a) * r0, py - cosf(a) * r0, px + sinf(a) * r1, py - cosf(a) * r1,
                    c, i % 4 == 0 ? 2.5f : 1.5f);
      if (i % 4 == 0) {
        const char* lb = labs[i / 4];
        p4lcd::text(px + (int)(sinf(a) * 50) - p4lcd::textW(lb, u8g2_font_helvR14_tf) / 2,
                    py - (int)(cosf(a) * 50) - 8, lb, u8g2_font_helvR14_tf, c,
                    vizMeterStyle == 0 ? p4lcd::rgb(246, 228, 185) : faceTop);
      }
    }
    p4lcd::text(meterBox.x + 18, meterBox.y + 10, "SIGNAL", F_INFO, ink,
                vizMeterStyle == 0 ? p4lcd::rgb(248, 234, 195) : faceTop);
    p4lcd::text(meterBox.x + 18, meterBox.y + 40, title.length() ? title.c_str() : "tune a station",
                F_INFO, ink, vizMeterStyle == 0 ? p4lcd::rgb(244, 224, 178) : faceTop, 1, 300);
    if (spkActive()) {   // stereo lamp
      p4lcd::discAA(meterBox.x + meterBox.w - 120, meterBox.y + 22, 7, 0xF800);
      p4lcd::text(meterBox.x + meterBox.w - 104, meterBox.y + 12, "STEREO", F_INFO, ink,
                  vizMeterStyle == 0 ? p4lcd::rgb(248, 234, 195) : faceTop);
    }
    // tuning strip along the bottom, like a slide-rule dial
    for (int i = 0; i <= 40; i++) {
      int x = meterBox.x + 30 + i * (meterBox.w - 60) / 40;
      p4lcd::fill(x, meterBox.y + meterBox.h - 16, 2, i % 5 == 0 ? 10 : 6, ink, false);
    }
    p4lcd::text(meterBox.x + 30, meterBox.y + meterBox.h - 34, "88", u8g2_font_helvR14_tf, ink, faceBot);
    p4lcd::text(meterBox.x + meterBox.w - 62, meterBox.y + meterBox.h - 34, "108 MHz",
                u8g2_font_helvR14_tf, ink, faceBot);
    for (int j = 0; j < meterBox.h; j++)
      memcpy(meterCache + (size_t)j * meterBox.w,
             p4lcd::fb + (size_t)(meterBox.y + j) * p4lcd::W + meterBox.x, meterBox.w * 2);
  }
  if (meterCache)
    for (int j = 0; j < meterBox.h; j++)
      memcpy(p4lcd::fb + (size_t)(meterBox.y + j) * p4lcd::W + meterBox.x,
             meterCache + (size_t)j * meterBox.w, meterBox.w * 2);
  // needle ballistics: spring + damping gives the analog overshoot/settle
  uint32_t now = millis();
  float dt = meterLastMs ? (now - meterLastMs) / 1000.0f : 0.033f;
  if (dt > 0.1f) dt = 0.1f;
  meterLastMs = now;
  uint8_t lv[16]; spkVizLevels(lv);
  int avg = 0, mx = 0; for (int i = 0; i < 16; i++) { avg += lv[i]; if (lv[i] > mx) mx = lv[i]; }
  float target = spkActive() && !spkPaused() ? (avg / 16 * 0.6f + mx * 0.4f) / 255.0f : 0;
  target = powf(target, 0.65f); if (target > 1.04f) target = 1.04f;
  meterVel += ((target - meterPos) * 110.0f - meterVel * 9.5f) * dt;
  meterPos += meterVel * dt;
  if (meterPos < -0.03f) { meterPos = -0.03f; meterVel = 0; }
  int px = meterBox.x + meterBox.w / 2, py = meterBox.y + meterBox.h - 8;
  float a = (-50 + meterPos * 100) * 0.0174533f;
  uint16_t needle = vizMeterStyle == 2 ? p4lcd::rgb(160, 255, 190) : 0xF800;
  p4lcd::lineAA(px - sinf(a) * 14, py + cosf(a) * 14, px + sinf(a) * 80, py - cosf(a) * 80, needle, 3);
  p4lcd::discAA(px, py, 9, 0x39E7);
  p4lcd::discAA(px, py, 5, 0xFFFF);
  p4lcd::flush(meterBox.x, meterBox.y, meterBox.w, meterBox.h);
}
static void drawRadio() {
  p4lcd::Batch batch;   // compose in shadow, present once (no flicker)
  p4lcd::mirrorOn = false;
  p4lcd::fill(0, 0, p4lcd::W, p4lcd::H, BLACK);
  p4lcd::text(24, 14, "Internet Radio", F_TITLE, INK, BLACK);
  int nChan = radioChannelCount(), nSt = radioStationCount();
  bool builtin = radioCat == 0 && !radioSearchTerm.length() && nChan == 0;
  bool chanFile = radioCat == 0 && !radioSearchTerm.length() && nChan > 0;
  int total = builtin ? NST : chanFile ? nChan : nSt;
  if (radioTop >= total && total > 0) radioTop = (total - 1) / 6 * 6;
  String sub = radioSearchTerm.length() ? "Search: " + radioSearchTerm
                                        : String(RADIO_CATS[radioCat].name);
  sub += "  -  " + String(total) + " stations";
  if (radioBusy()) sub += "  -  fetching...";
  else if (radioStatus().length()) sub += "  -  " + radioStatus();   // 3.6.86: was hidden when builtin (SD empty), so a failed fetch just vanished
  p4lcd::text(340, 22, sub.c_str(), F_INFO, DIM, BLACK, 1, 660);
  for (int i = 0; i < 6; i++) {
    Btn b = rowBtn(i);
    int idx = radioTop + i;
    p4lcd::fill(b.x, b.y, b.w, b.h, EDGE, false);
    p4lcd::fill(b.x + 2, b.y + 2, b.w - 4, b.h - 4, FACE);
    if (idx < total) {
      RadioStation rs{}; if (!builtin) { if (chanFile) radioChannelAt(idx, rs); else radioStationAt(idx, rs); }
      String name = builtin ? String(STATIONS[idx].name) : String(rs.name);
      String info = builtin ? String() : String(rs.info);
      bool cur = spkActive() && name == spkTitle();
      if (cur) p4lcd::fill(b.x + 2, b.y + 2, b.w - 4, b.h - 4, ACCENT);
      p4lcd::text(b.x + 16, b.y + 12, name.c_str(), F_BTN, cur ? BLACK : INK, cur ? ACCENT : FACE, 1, b.w - 180);
      if (info.length())
        p4lcd::text(b.x + b.w - 16 - p4lcd::textW(info.c_str(), F_INFO), b.y + 16, info.c_str(),
                    F_INFO, cur ? BLACK : DIM, cur ? ACCENT : FACE, 1, 160);
    } else if (i == 0 && !radioBusy()) {
      p4lcd::text(b.x + 16, b.y + 12, builtin ? "No stations" : "No stations found - try Search or another category",
                  F_BTN, WARN, FACE, 1, b.w - 32);
    }
  }
  drawRadioMeter();   // analog SIGNAL dial (needle animates in p4UiTick)
  char pg[64];
  snprintf(pg, sizeof pg, "Page %d of %d", total ? radioTop / 6 + 1 : 1, total ? (total + 5) / 6 : 1);
  p4lcd::text(860, 424, pg, u8g2_font_helvR14_tf, DIM, BLACK, 1, 140);
  p4lcd::button(bUp, "Prev page", F_BTN, FACE, INK, EDGE);
  p4lcd::button(bDown, "Next page", F_BTN, FACE, INK, EDGE);
  p4lcd::button(bKiwi, "KiwiSDR", F_BTN, FACE, INK, EDGE);
  p4lcd::button(bStop2, "Stop", F_BTN, FACE, INK, EDGE);
  p4lcd::button(radioSearchBtn, "Search", F_BTN, ACCENT, BLACK, EDGE);
  p4lcd::button(radioCatBtn, (String("Category: ") + (radioSearchTerm.length() ? "Search" : RADIO_CATS[radioCat].name) + "  >").c_str(),
                F_BTN, FACE, INK, EDGE);
  p4lcd::button(radioUpdateBtn, "Update Channels", F_BTN, ACCENT, BLACK, EDGE);
  p4lcd::button(bClose, "Close", F_BTN, FACE, INK, EDGE);
  radioShownVer = radioVersion();
}


// ---- Local Stations: FM reference page (no playback; data SD/GitHub,
// built-in Clarksville IN / Louisville KY list until Update downloads).
static bool localOpen = false;
static int localTop = 0;
struct LocalBuiltin { const char* freq; const char* call; const char* format; const char* city; };
static const LocalBuiltin LOCAL_BUILTIN[] = {
  {"88.1","WNAS","High school","New Albany, IN"},
  {"88.5","WJIE","Christian Contemporary","Okolona, KY"},
  {"89.3","WFPL","NPR / Public Radio","Louisville, KY"},
  {"90.5","WUOL","Classical","Louisville, KY"},
  {"90.9","WKUE","NPR / Public Radio","Elizabethtown, KY"},
  {"91.9","WFPK","Adult Album Alternative","Louisville, KY"},
  {"93.1","WTFX","Urban / Hip Hop (Real 93.1)","Clarksville, IN"},
  {"93.9","WLCL","Sports (93.9 The Ville)","Sellersburg, IN"},
  {"94.3","WULF","Country","Hardinsburg, KY"},
  {"94.7","WLGK","Worship","New Albany, IN"},
  {"95.7","WQMF","Rock","Louisville, KY"},
  {"96.5","WGZB","Urban / Hip Hop (B96.5)","Lanesville, IN"},
  {"97.5","WAMZ","Country","Louisville, KY"},
  {"98.3","WQXE","Hot Adult Contemporary","Elizabethtown, KY"},
  {"98.9","WNRW","CHR / Top 40 (98.9 Kiss FM)","Prospect, KY"},
  {"99.7","WDJX","CHR / Top 40","Louisville, KY"},
  {"100.5","WSDF","Adult Hits","Louisville, KY"},
  {"101.3","WMJM","Urban AC (Magic 101.3)","Jeffersontown, KY"},
  {"102.3","WXMA","Soft AC (102.3 The Rose)","Louisville, KY"},
  {"103.1","WQNU","Country (Q103.1)","Lyndon, KY"},
  {"103.5","WAKY-FM","Classic Hits","Radcliff, KY"},
  {"103.9","WRKA","Classic Country","Louisville, KY"},
  {"104.3","WAYI","Christian Contemporary (WAY-FM)","Louisville, KY"},
  {"105.1","WGHL","Alternative (Alt 105.1)","Shepherdsville, KY"},
  {"105.5","WLVK","Country","Fort Knox, KY"},
  {"105.9","WAYK","Christian Contemporary (WAY-FM)","Valley Station, KY"},
  {"106.9","WVEZ","Hot AC (Mix 106.9)","St. Matthews, KY"},
  {"107.7","WSFR","Classic Rock (107.7 The Eagle)","Corydon, IN"},
};
static const int NLOCAL = sizeof(LOCAL_BUILTIN) / sizeof(LOCAL_BUILTIN[0]);
static const Btn localUpdateBtn = {24, 516, 240, 64};
static void drawLocal() {
  p4lcd::Batch batch;
  p4lcd::mirrorOn = false;
  p4lcd::fill(0, 0, p4lcd::W, p4lcd::H, BLACK);
  p4lcd::text(24, 14, "Local Stations - FM", F_TITLE, INK, BLACK);
  auto st = localFmStations();
  int total = st.empty() ? NLOCAL : (int)st.size();
  if (localTop >= total && total > 0) localTop = (total - 1) / 10 * 10;
  String sub = (st.empty() ? String("Clarksville IN / Louisville KY (built-in)") : localFmArea())
             + "  -  " + String(total) + " stations  -  reference only";
  if (radioBusy()) sub += "  -  fetching...";
  p4lcd::text(24, 58, sub.c_str(), F_INFO, DIM, BLACK, 1, 976);
  for (int i = 0; i < 10; i++) {
    int idx = localTop + i; if (idx >= total) break;
    int y = 92 + i * 42;
    if (i % 2 == 0) p4lcd::fill(24, y - 4, 976, 40, FACE, false);
    String freq = st.empty() ? LOCAL_BUILTIN[idx].freq : st[idx].freq;
    String call = st.empty() ? LOCAL_BUILTIN[idx].call : st[idx].call;
    String fmt  = st.empty() ? LOCAL_BUILTIN[idx].format : st[idx].format;
    String city = st.empty() ? LOCAL_BUILTIN[idx].city : st[idx].city;
    p4lcd::text(40, y, (freq + " FM").c_str(), F_BTN, ACCENT, i % 2 == 0 ? FACE : BLACK);
    p4lcd::text(180, y, call.c_str(), F_BTN, INK, i % 2 == 0 ? FACE : BLACK, 1, 150);
    p4lcd::text(340, y, fmt.c_str(), F_INFO, INK, i % 2 == 0 ? FACE : BLACK, 1, 400);
    p4lcd::text(760, y, city.c_str(), F_INFO, DIM, i % 2 == 0 ? FACE : BLACK, 1, 230);
  }
  char pg[64]; snprintf(pg, sizeof pg, "Page %d of %d", total ? localTop / 10 + 1 : 1, total ? (total + 9) / 10 : 1);
  p4lcd::text(860, 424, pg, u8g2_font_helvR14_tf, DIM, BLACK, 1, 140);
  p4lcd::button(bUp, "Prev page", F_BTN, FACE, INK, EDGE);
  p4lcd::button(bDown, "Next page", F_BTN, FACE, INK, EDGE);
  p4lcd::button(localUpdateBtn, "Update list", F_BTN, ACCENT, BLACK, EDGE);
  p4lcd::button(bClose, "Close", F_BTN, FACE, INK, EDGE);
  radioShownVer = radioVersion();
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
static const Btn kbMode = {24,280,220,70}, kbBw = {270,280,220,70}, kbPlay = {516,280,220,70}, kbStop = {762,280,242,70}, kbStation = {24,368,420,56}, kbBand = {460,368,192,56}, kbDigi = {668,368,336,56};
// Ham band presets for the Band button: tap cycles 160m -> 10m, jumping to a
// usual SSB/CW spot with the customary sideband (LSB below 10 MHz, USB above;
// 30m is CW/data only, so it lands on CW). Fine tune with the +/- buttons.
struct KiwiBand { const char* name; double freq; int mode; int bw; double lo, hi; };
static const KiwiBand KIWI_BANDS[] = {
  {"160m", 1900.0, 1, 2, 1800, 2000}, {"80m", 3850.0, 1, 2, 3500, 4000},
  {"60m", 5330.5, 2, 2, 5330, 5405},  {"40m", 7200.0, 1, 2, 7000, 7300},
  {"30m", 10120.0, 3, 0, 10100, 10150}, {"20m", 14250.0, 2, 2, 14000, 14350},
  {"17m", 18130.0, 2, 2, 18068, 18168}, {"15m", 21300.0, 2, 2, 21000, 21450},
  {"12m", 24950.0, 2, 2, 24890, 24990}, {"10m", 28400.0, 2, 2, 28000, 29700},
};
static const int NKBAND = sizeof(KIWI_BANDS) / sizeof(KIWI_BANDS[0]);
static int kiwiBand = 3;                       // 40m, matches the 7100 start freq
static int kiwiBandOf(double f) {              // band containing f, or -1
  for (int i = 0; i < NKBAND; i++) if (f >= KIWI_BANDS[i].lo && f <= KIWI_BANDS[i].hi) return i;
  return -1;
}
static void drawKiwi() {
  p4lcd::Batch batch;   // compose in shadow, present once (no flicker)
  p4lcd::fill(0, 0, p4lcd::W, p4lcd::H, BLACK);
  p4lcd::text(24, 14, "SDR - KiwiSDR", F_TITLE, INK, BLACK);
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
  { int cur = kiwiBandOf(kiwiFreq); if (cur >= 0) kiwiBand = cur;
    p4lcd::button(kbBand, (String("Band: ") + (cur >= 0 ? KIWI_BANDS[cur].name : "--") + "  >").c_str(), F_BTN, FACE, INK, EDGE); }
  p4lcd::button(kbDigi, "Digi decoder", F_BTN, ACCENT, BLACK, EDGE);
  p4lcd::text(24, 440, (String("Direct from Shelf (no relay). One personal connection, identified as ") + kiwiCfg("call", "AC9HP") + " (Settings).").c_str(), F_INFO, DIM, BLACK, 1, 980);
  p4lcd::text(24, 472, "Respect the receiver owner's slot and time limits; Stop frees it.", F_INFO, DIM, BLACK);
  p4lcd::button(bClose, "Close", F_BTN, FACE, INK, EDGE);
}
static String kiwiQuery() {
  char b[256];
  snprintf(b, sizeof b, "host=%s&port=%s&freq=%.1f&mode=%s&bw=%d&user=%s",
           kiwiCfg("host", "ab9mq.hopto.org").c_str(), kiwiCfg("port", "8073").c_str(), kiwiFreq,
           KIWI_MODES[kiwiMode], KIWI_BWS[kiwiBw], kiwiCfg("call", "AC9HP").c_str());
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

// ---- digi decoder screen: FT8/FT4/PSK31/RTTY/CW from Kiwi audio
static bool digiOpen = false;
static int digiBand = 1;   // 40m, matches the 7100 kHz Kiwi start freq (synced from kiwiFreq on open)
static const char* DIGI_BANDS[8] = {"80m","40m","30m","20m","17m","15m","12m","10m"};
// standard HF watering holes, kHz (dial)
static const double DIGI_FREQ[DIGI_NMODES][8] = {
  {3573, 7074, 10136, 14074, 18100, 21074, 24915, 28074},        // FT8
  {3575, 7047.5, 10140, 14080, 18104, 21140, 24919, 28180},      // FT4
  {3580, 7035, 10142, 14070, 18100, 21080, 24920, 28120},        // PSK31
  {3580, 7040, 10130, 14080, 18100, 21080, 24920, 28100},        // RTTY
  {3550, 7030, 10120, 14030, 18080, 21030, 24910, 28030},        // CW
};
static int digiBandOfFreq(double f) {                // DIGI_BANDS index containing f, or -1
  int k = kiwiBandOf(f); if (k < 0) return -1;
  for (int i = 0; i < 8; i++) if (!strcmp(DIGI_BANDS[i], KIWI_BANDS[k].name)) return i;
  return -1;
}
static void digiSyncFromKiwi() { int d = digiBandOfFreq(kiwiFreq); if (d >= 0) digiBand = d; }
static void digiTune(bool play) {
  int m = digiMode();
  kiwiFreq = DIGI_FREQ[m][digiBand];
  kiwiMode = (m == DIGI_CW) ? 3 : 2;                 // CW / USB
  kiwiBw = (m == DIGI_CW) ? 0 : (m == DIGI_FT8 || m == DIGI_FT4) ? 3 : 2;
  int k = kiwiBandOf(kiwiFreq); if (k >= 0) kiwiBand = k;
  digiSetActive(true);
  // Already on the Kiwi: retune live. Reconnecting (old way) raced the old
  // session's slot - the new one got too_busy/no audio and never came back.
  if (play && spkActive() && spkIsKiwi() && !spkPaused()) { kiwiTune(); Serial.printf("[digi] live retune %.1f kHz\n", kiwiFreq); }
  else if (play) kiwiPlay(); else kiwiTune();
}
static void drawDigi() {
  // Skip the 600 ms repaint when nothing visible changed: a full-screen
  // present that often tears against the DPI scanout (ghost/double text).
  // presentGen tells us another screen drew since (force repaint then).
  static uint32_t lastHash = 0, lastGen = 0xFFFFFFFF;
  {
    String key = digiStatus() + "|" + digiText();
    uint32_t h = 2166136261u ^ (uint32_t)(digiMode() * 131 + digiBand * 17 + (int)kiwiFreq);
    for (size_t i = 0; i < key.length(); i++) h = (h ^ (uint8_t)key[i]) * 16777619u;
    h ^= digiWaterfall(nullptr) * 2654435761u;   // waterfall scroll forces repaint (gen only, no copy)
    if (h == lastHash && p4lcd::presentGen == lastGen) return;
    lastHash = h;
  }
  p4lcd::Batch batch;
  p4lcd::mirrorOn = false;
  p4lcd::fill(0, 0, p4lcd::W, p4lcd::H, BLACK);
  p4lcd::text(24, 12, "Digi decoder", F_TITLE, INK, BLACK);
  char b[128];
  digiSyncFromKiwi();   // label always follows the actual Kiwi freq
  snprintf(b, sizeof b, "%s  %s  %.1f kHz %s", digiModeName(digiMode()), DIGI_BANDS[digiBand], kiwiFreq, KIWI_MODES[kiwiMode]);
  p4lcd::text(330, 18, b, F_BTN, ACCENT, BLACK, 1, 670);
  for (int i = 0; i < DIGI_NMODES; i++) {
    Btn bb = {24 + i * 160, 58, 148, 52};
    bool on = digiMode() == i;
    p4lcd::button(bb, digiModeName(i), F_BTN, on ? ACCENT : FACE, on ? BLACK : INK, EDGE);
  }
  p4lcd::button({836, 58, 164, 52}, (String("Band ") + DIGI_BANDS[digiBand] + " >").c_str(), F_BTN, FACE, INK, EDGE);
  // RigDeck-style waterfall: 512 cols x 96 rows over 0..3000 Hz, 1 px rows,
  // 256-colour LUT (black-blue-cyan-yellow-white), noise-floor auto-level
  // in p4_digi. Blitted straight into the shadow fb through the LUT.
  {
    // slot progress bar (FT8/FT4): fills across the slot, decode at the end
    if (digiMode() == DIGI_FT8 || digiMode() == DIGI_FT4) {
      float slot = digiMode() == DIGI_FT8 ? 15.0f : 7.5f;
      struct timeval tv; gettimeofday(&tv, nullptr);
      float into = (float)fmod(tv.tv_sec + tv.tv_usec / 1e6, slot);
      p4lcd::fill(24, 112, 976, 4, PLATE, false);
      p4lcd::fill(24, 112, (int)(976 * into / slot), 4, ACCENT, false);
    }
    static uint16_t lut[256]; static bool lutReady = false;
    if (!lutReady) {
      static const uint8_t stops[5][3] = {{0,0,0},{10,20,110},{20,150,190},{240,220,60},{255,255,255}};
      for (int i = 0; i < 256; i++) {
        float x = i / 255.0f * 3.999f; int k = (int)x; float f = x - k; int rgb[3];
        for (int c = 0; c < 3; c++) rgb[c] = (int)(stops[k][c] + (stops[k+1][c] - stops[k][c]) * f);
        lut[i] = p4lcd::rgb(rgb[0], rgb[1], rgb[2]);
      }
      lutReady = true;
    }
    static uint8_t* wf = nullptr;
    if (!wf) wf = (uint8_t*)heap_caps_malloc(DIGI_SPEC_COLS * DIGI_WF_ROWS, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (wf && p4lcd::fb) {
      digiWaterfall(wf);
      const int WX = 24, WY = 118, WW = 976;
      for (int r = 0; r < DIGI_WF_ROWS; r++) {
        uint16_t* row = p4lcd::fb + (size_t)(WY + r) * p4lcd::W + WX;
        const uint8_t* src = wf + r * DIGI_SPEC_COLS;
        for (int x = 0; x < WW; x++) row[x] = lut[src[x * DIGI_SPEC_COLS / WW]];
      }
      // faint gridlines every 500 Hz
      for (int hz = 500; hz < 3000; hz += 500) {
        int gx = WX + hz * WW / 3000;
        for (int r = 0; r < DIGI_WF_ROWS; r++) {
          uint16_t& px = p4lcd::fb[(size_t)(WY + r) * p4lcd::W + gx];
          px = (uint16_t)((px & 0xF7DE) >> 1) + 0x18C3;   // dim + grey-blue tint
        }
      }
      p4lcd::flush(WX, WY, WW, DIGI_WF_ROWS);
      // frequency axis
      for (int hz = 0; hz <= 3000; hz += 500) {
        char lb[8]; snprintf(lb, sizeof lb, "%d", hz);
        int lx = WX + hz * WW / 3000 - (hz == 0 ? 0 : hz == 3000 ? 34 : 17);
        p4lcd::text(lx, WY + DIGI_WF_ROWS + 2, lb, u8g2_font_6x10_tf, DIM, BLACK, 1, 60);
      }
    }
  }
  p4lcd::text(24, 238, digiStatus().c_str(), F_INFO, DIM, BLACK, 1, 976);
  // decoded text, last lines
  String txt = digiText();
  if (digiMode() == DIGI_FT8 || digiMode() == DIGI_FT4)
    txt = "FT8/FT4 LDPC decode: messages print at each slot end.\n" + txt;
  if (!txt.length()) txt = spkActive() ? "Listening... (FT8/FT4 messages, PSK/RTTY/CW text print here)" : "Tap a mode/band to start the Kiwi, then watch here.";
  // wrap to ~88 chars, show last 11 lines
  std::vector<String> lines; String cur;
  for (size_t i = 0; i <= txt.length(); i++) {
    char c = i < txt.length() ? txt[i] : '\n';
    if (c == '\n' || cur.length() >= 88) { lines.push_back(cur); cur = ""; if (c != '\n') cur += c; }
    else if (c >= 32) cur += c;
  }
  int start = lines.size() > 11 ? lines.size() - 11 : 0;
  int y = 268;
  for (size_t i = start; i < lines.size(); i++) { p4lcd::text(24, y, lines[i].c_str(), u8g2_font_6x10_tf, INK, BLACK, 1, 976); y += 21; }
  p4lcd::button({24, 516, 200, 56}, "Clear", F_BTN, FACE, INK, EDGE);
  p4lcd::button({240, 516, 260, 56}, spkActive() ? "Retune Kiwi" : "Start Kiwi", F_BTN, ACCENT, BLACK, EDGE);
  p4lcd::button({836, 516, 164, 56}, "Close", F_BTN, FACE, INK, EDGE);
  lastGen = p4lcd::presentGen + 1;   // +1: Batch end presents once on scope exit
}

// ---- visualizer (screen saver): demoscene effects, cycling, music-reactive.
// Tap centre exits back to the app underneath; bottom arrows switch effect;
// top-right Photos toggle puts random Pictures photos behind the effect.
// (tap-and-hold isn't a thing here; effects cycle every 18 s, name shown at bottom)
static bool saverOpen = false;
static int saverPick() { Preferences pr; int v = -1; if (pr.begin("shelfui", true)) { v = pr.getInt("saver", -1); pr.end(); } return v; }
static uint32_t saverOpenedAt = 0;
static const char* SAVER_NAMES[] = {"Music Bars","3D Tunnel","Flowers","Vortex","Geometry","Plasma","Starfield","Lissajous","Radial Bars","Wave Ribbon","Kaleidoscope","Matrix Rain","AC9HP Cube","Lava Flow","Voice Scope","Voice Spectrum","Voice Pulse","Voice Particles","Aurora Ribbons","Spectrum Wave","Particle Flow","Radial Spectrum","Voice Wave","Time Vortex","Roller Coaster"};
static const int NSAVER = 25;
static const int SAVER_VOICE0 = 14;   // modes 14-17 + 22 react to the room mic, not playback
static bool vizVoiceMode(int mode) { return (mode >= 14 && mode <= 17) || mode == 22; }
// Downloadable visualizer presets: /Visualizers/*.viz on SD, key=value lines:
//   name=Neon Tunnel / mode=tunnel|bars|flowers|vortex|geometry|plasma|stars|lissajous|radial|ribbon|kaleido|matrix|cube|lava
//   palette=0..7  speed=0.2..3.0
// Hosted in the GitHub repo (visualizers/ + index.txt); Settings saver row
// long list cycles built-ins, arrows in the saver step through built-ins
// AND SD presets. Download task fetches the index + files to SD.
struct VizPreset { String name; int mode; int pal; float speed; };
static std::vector<VizPreset> vizPresets;
static int vizIndex = -1;              // -1 = cycle/pick logic, else index into builtins+presets
static volatile bool vizDlBusy = false;
static String vizDlStatus;
static void vizScan() {
  vizPresets.clear();
  std::vector<DirEnt> v; FsGuard g;
  if (!listDir("/Visualizers", v, 200)) return;
  for (auto& e : v) {
    String ln = e.name; ln.toLowerCase();
    if (e.dir || !ln.endsWith(".viz")) continue;
    File f = store->open("/Visualizers/" + e.name, "r"); if (!f) continue;
    VizPreset pr; pr.name = e.name.substring(0, e.name.length() - 4); pr.mode = 5; pr.pal = 0; pr.speed = 1;
    while (f.available()) {
      String line = f.readStringUntil('\n'); line.trim();
      int eq = line.indexOf('='); if (eq < 0) continue;
      String k = line.substring(0, eq), val = line.substring(eq + 1); k.trim(); val.trim(); k.toLowerCase();
      if (k == "name") pr.name = val;
      else if (k == "palette") pr.pal = val.toInt() & 7;
      else if (k == "speed") { pr.speed = val.toFloat(); if (pr.speed < 0.2f) pr.speed = 0.2f; if (pr.speed > 3) pr.speed = 3; }
      else if (k == "mode") { val.toLowerCase();
        const char* keys[NSAVER] = {"bars","tunnel","flowers","vortex","geometry","plasma","stars","lissajous","radial","ribbon","kaleido","matrix","cube","lava","vscope","vspectrum","vpulse","vparticles","aurora","wave","flow","radialspec","vwave","vortex2","coaster"};
        for (int i = 0; i < NSAVER; i++) if (val == keys[i]) pr.mode = i; }
    }
    f.close();
    if (pr.name == "SPARC Cube") pr.name = "AC9HP Cube";   // renamed 3.6.43
    vizPresets.push_back(pr);
    if (vizPresets.size() >= 64) break;
  }
}
static int vizTotal() { return NSAVER + (int)vizPresets.size(); }
// Fetch .viz presets hosted in the GitHub repo into /Visualizers on SD.
static String vizFetch(const String& path) {
  WiFiClientSecure c; c.setInsecure(); c.setTimeout(10000);
  if (!c.connect("raw.githubusercontent.com", 443)) return "";
  c.printf("GET /wrmichael/Tidy-Pro-Plus/main/visualizers/%s HTTP/1.0\r\nHost: raw.githubusercontent.com\r\nUser-Agent: TheShelf/1.22\r\n\r\n", path.c_str());
  String line = c.readStringUntil('\n');
  if (line.indexOf(" 200") < 0) return "";
  while (c.connected()) { line = c.readStringUntil('\n'); if (line.length() <= 1) break; }
  String body; uint32_t last = millis();
  while ((c.connected() || c.available()) && millis() - last < 8000 && body.length() < 8192) {
    while (c.available()) { body += (char)c.read(); last = millis(); }
    delay(5);
  }
  return body;
}
static void vizDlTaskRun(void* arg) {
  vizDlBusy = true; vizDlStatus = "downloading visualizers...";
  String idx = vizFetch("index.txt");
  int got = 0;
  if (idx.length()) {
    { FsGuard g; if (store) store->mkdir("/Visualizers"); }
    int at = 0;
    while (at < (int)idx.length()) {
      int nl = idx.indexOf('\n', at); if (nl < 0) nl = idx.length();
      String fn = idx.substring(at, nl); fn.trim(); at = nl + 1;
      String low = fn; low.toLowerCase();
      if (!low.endsWith(".viz") || fn.indexOf('/') >= 0 || fn.indexOf("..") >= 0) continue;
      String body = vizFetch(fn);
      if (!body.length()) continue;
      FsGuard g; File f = store ? store->open("/Visualizers/" + fn, FILE_WRITE) : File();
      if (f) { f.print(body); f.close(); got++; }
    }
  }
  vizDlStatus = got ? String("downloaded ") + got + " visualizers" : "visualizer download failed";
  Serial.printf("[viz] %s\n", vizDlStatus.c_str());
  vizScan(); vizDlBusy = false;
}
// Task entry: vizDlTaskRun's locals are destroyed before the task deletes itself (deleting inside leaked them).
static void vizDlTask(void* arg) { vizDlTaskRun(arg); vTaskDelete(nullptr); }
static void vizMaybeDownload() {
  if (!vizPresets.empty() || vizDlBusy || WiFi.status() != WL_CONNECTED) return;
  xTaskCreatePinnedToCore(vizDlTask, "vizdl", 12288, nullptr, 1, nullptr, 0);
}
// Visualizer photo background (toggle in the visualizer UI, top right):
// a random JPEG from /Pictures (recursive), dimmed, cached in PSRAM and
// restored under the effect each frame; a new random photo every 15 s.
// Persisted as shelfui/vizphoto, default OFF. Plasma blends with the photo
// (it would otherwise paint over it opaquely); other effects draw over it.
static const Btn bVizPhoto = { 812, 8, 204, 48 };
static bool vizPhotoOn = false, vizPhotoLoaded = false;
static uint16_t* vizBg = nullptr;                 // dimmed 1024x600 RGB565, PSRAM
static uint32_t vizBgNextAt = 0;                  // when to pick the next photo
static String vizBgName;
static std::vector<String> vizPhotoFiles;
static bool vizPhotoScanned = false;
static uint32_t vizPhotoScannedAt = 0;
static bool vizPhotoEnabled() {
  if (!vizPhotoLoaded) { vizPhotoLoaded = true;
    Preferences pr; if (pr.begin("shelfui", true)) { vizPhotoOn = pr.getBool("vizphoto", false); pr.end(); } }
  return vizPhotoOn;
}
static bool frameShowPhotoFile(const String& path);
static void vizPhotoScanDir(const String& dir, int depth) {
  std::vector<DirEnt> v; listDir(dir, v, 3000);
  for (auto& e : v) {
    if (e.name.startsWith(".")) continue;
    if (e.dir && dir == "/Pictures" && e.name.equalsIgnoreCase("eQSL")) continue;   // cards are not photographs
    String p = dir + "/" + e.name;
    if (e.dir) { if (depth < 2) vizPhotoScanDir(p, depth + 1); }
    else { String e2 = e.name; e2.toLowerCase();
      if (e2.endsWith(".jpg") || e2.endsWith(".jpeg") || e2.endsWith(".png")) vizPhotoFiles.push_back(p); }
    if (vizPhotoFiles.size() > 2000) return;
  }
}
static void vizPhotoScan() {
  vizPhotoFiles.clear();
  { FsGuard g; vizPhotoScanDir("/Pictures", 0); }
  vizPhotoScanned = true; vizPhotoScannedAt = millis();
  Serial.printf("[viz] photo background: %u JPEGs in Pictures\n", (unsigned)vizPhotoFiles.size());
}
static uint16_t vizDim(uint16_t c) {              // ~45% brightness, so the effect pops
  return (uint16_t)(((((c >> 11) & 31) * 45 / 100) << 11) |
                    ((((c >> 5) & 63) * 45 / 100) << 5) |
                    ((c & 31) * 45 / 100));
}
// Decode one random photo into the cache. Called from drawSaver inside its
// Batch, so frameShowJpegFile's full-screen flush only records the dirty box
// and the undimmed photo is never presented on its own. On failure the old
// background (or black) stays and we retry at the next 15 s slot.
static void vizPhotoMaybeLoad() {
  if (!vizPhotoEnabled() || (int32_t)(millis() - vizBgNextAt) < 0) return;
  vizBgNextAt = millis() + 15000;
  if (!vizPhotoScanned) vizPhotoScan();
  if (vizPhotoFiles.empty()) { vizPhotoScanned = false; return; }   // rescan next slot (uploads)
  if (!vizBg) vizBg = (uint16_t*)heap_caps_malloc((size_t)p4lcd::W * p4lcd::H * 2,
                                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!vizBg || !p4lcd::fb) { Serial.println("[viz] photo background: no PSRAM for cache"); return; }
  for (int tries = 0; tries < 3; tries++) {
    int i = esp_random() % vizPhotoFiles.size();
    if (vizPhotoFiles[i] == vizBgName && vizPhotoFiles.size() > 1) i = (i + 1) % vizPhotoFiles.size();
    String p = vizPhotoFiles[i];
    if (!frameShowPhotoFile(p)) continue;          // undecodable: try another
    for (size_t px = 0; px < (size_t)p4lcd::W * p4lcd::H; px++) vizBg[px] = vizDim(p4lcd::fb[px]);
    vizBgName = p;
    Serial.printf("[viz] photo background: %s\n", p.c_str());
    return;
  }
  Serial.println("[viz] photo background: no decodable JPEG this round");
}
static void vizPhotoFree() {
  if (vizBg) { free(vizBg); vizBg = nullptr; }
  vizBgName = ""; vizBgNextAt = 0;
}
static void vizPhotoToggle();                     // below drawSaver (it redraws)
// Open the visualizer (manual button/tile, or auto from an audio app).
// Manual opens rescan photos/presets and may fetch .viz presets; auto opens
// reuse a <5 min photo scan and throttle preset downloads to 10 min, so a
// track change doesn't hit SD/network every song.
static void drawSaver();
static float vizMicLvl = 0; static int vizMicPeak = 0;   // voice visualizers, defined with drawSaver below
// 3.6.63 smooth-animation state: eased levels, integrated time (the old
// t = now * (0.7+lvl) jumped phase whenever the level changed), user
// controls (RigDeck-style sliders/knob overlay) and fps accounting.
static float vizGain = 1.0f, vizSpeedMul = 1.0f, vizSmooth = 0.5f;   // targets
static float vizGainS = 1.0f, vizSpeedS = 1.0f, vizSmoothS = 0.5f;   // eased/shown
static int vizPalUser = 0; static float vizKnobAng = 0;               // palette knob
static bool vizCtlOpen = false; static int vizCtlDrag = -1;           // overlay + dragged control
static bool vizShowGain = true, vizShowSpeed = true, vizShowSmooth = true, vizShowPal = true;
static int vizPickCache = -2;                                         // saverPick() cached (was NVS read/frame)
static float vizT = 0, vizLvlS = 0, vizLvS[16] = {0}, vizLvPeak[16] = {0};
static uint32_t vizLastFrameMs = 0, vizFpsWindowAt = 0; static int vizFpsFrames = 0, vizFpsShown = 0;
static float vizRenderMs = 0, vizPresentMs = 0; static int vizLastMode = -1;
static void vizLoadSettings() {
  Preferences pr; if (!pr.begin("shelfui", true)) return;
  vizGain = vizGainS = pr.getFloat("vizgain", 1.0f);
  vizSpeedMul = vizSpeedS = pr.getFloat("vizspeed", 1.0f);
  vizSmooth = vizSmoothS = pr.getFloat("vizsmooth", 0.5f);
  vizPalUser = pr.getInt("vizpal", 0) & 7;
  vizShowGain = pr.getBool("vizshg", true); vizShowSpeed = pr.getBool("vizshs", true);
  vizShowSmooth = pr.getBool("vizshm", true); vizShowPal = pr.getBool("vizshp", true);
  vizMeterStyle = pr.getInt("meterstyle", 0) % 3;
  pr.end();
  vizKnobAng = vizPalUser * 0.785f;
}
static void vizSaveSettings() {
  Preferences pr; if (!pr.begin("shelfui", false)) return;
  pr.putFloat("vizgain", vizGain); pr.putFloat("vizspeed", vizSpeedMul);
  pr.putFloat("vizsmooth", vizSmooth); pr.putInt("vizpal", vizPalUser);
  pr.putBool("vizshg", vizShowGain); pr.putBool("vizshs", vizShowSpeed);
  pr.putBool("vizshm", vizShowSmooth); pr.putBool("vizshp", vizShowPal);
  pr.putInt("meterstyle", vizMeterStyle);
  pr.end();
}
static void openSaver(bool manual = false) {
  saverOpen = true; saverOpenedAt = 0; vizIndex = -1;
  vizLoadSettings(); vizPickCache = saverPick();
  vizLastFrameMs = 0; vizFpsWindowAt = 0; vizFpsFrames = 0; vizLastMode = -1;
  spkMicBegin();   // voice visualizers (modes 14-17) react to the room
  vizMicLvl = 0; vizMicPeak = 0;
  vizScan();
  static uint32_t lastDlTry = 0;
  if (manual || !lastDlTry || millis() - lastDlTry > 600000) { lastDlTry = millis(); vizMaybeDownload(); }
  if (manual || !vizPhotoScanned || millis() - vizPhotoScannedAt > 300000) vizPhotoScanned = false;
  vizBgNextAt = 0;                                // fresh random photo on open
  { std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock()); p4lcd::mirrorOn = false; }
  drawSaver();
}
static int saverPalOff = 0;
// Voice visualizers (modes 14-17): live room mic via ES7210. Samples are
// polled in drawSaver (30 fps); level is smoothed, onsets (clap / voice
// attack) trigger pulse/particle bursts. Mic is begun in openSaver and
// drained on close/switch-away so no stale audio or clap state leaks into
// the Voice screen's clap commands.
static int16_t vizMicBuf[512];
// vizMicPeak 0..100 (-1 = mic not answering), vizMicLvl smoothed 0..1 (declared above openSaver)
static float vizMicBand[20] = {0};  // Goertzel band levels 0..1 (Voice Spectrum)
static bool vizMicOnset = false;
static void vizMicPoll(bool bands = true) {
  int peak = 0;
  int n = spkMicSamples(vizMicBuf, 512, &peak);
  if (n < 0) { vizMicPeak = -1; vizMicLvl *= 0.9f; vizMicOnset = false; return; }
  vizMicPeak = peak;
  float target = peak / 100.0f;
  vizMicOnset = target > vizMicLvl + 0.28f && target > 0.35f;
  vizMicLvl += (target - vizMicLvl) * (target > vizMicLvl ? 0.65f : 0.12f);
  if (bands && n >= 256) {   // 20 log bands 90 Hz..6 kHz, Goertzel on the newest 512
    // Window + coefficients precomputed once (was 10k cosf + 20 powf per frame).
    static float coeff[20], win[512]; static bool init = false;
    if (!init) { init = true;
      for (int b = 0; b < 20; b++) {
        float freq = 90.0f * powf(6000.0f / 90.0f, b / 19.0f);
        coeff[b] = 2.0f * cosf(2.0f * (float)M_PI * freq / 44100.0f);
      }
      for (int i = 0; i < 512; i++) win[i] = 0.5f - 0.5f * cosf(2.0f * (float)M_PI * i / 512);
    }
    int start = n > 512 ? n - 512 : 0, cnt = n - start;
    for (int b = 0; b < 20; b++) {
      float s0 = 0, s1 = 0, s2 = 0;
      for (int i = 0; i < cnt; i++) {
        s0 = vizMicBuf[start + i] * win[i * 512 / cnt] + coeff[b] * s1 - s2;
        s2 = s1; s1 = s0;
      }
      float power = s1 * s1 + s2 * s2 - coeff[b] * s1 * s2;
      float mag = sqrtf(power > 0 ? power : 0) / (cnt * 90.0f);
      if (mag > 1) mag = 1;
      vizMicBand[b] += (mag - vizMicBand[b]) * (mag > vizMicBand[b] ? 0.7f : 0.18f);
    }
  }
}
// Smooth palette gradient (256-entry LUT rebuilt when palette offset changes):
// hi-res modes sample this instead of banding through 8 flat colours.
static uint16_t vizGrad[256]; static int vizGradPal = -99;
static const uint16_t* vizGradient(int palOff) {
  if (vizGradPal == palOff) return vizGrad;
  vizGradPal = palOff;
  static const uint16_t P[] = {0x07E8,0x2D7F,0xF81F,0xFD20,0x2FE8,0xFFE0,0xA2FF,0xF800};
  for (int i = 0; i < 256; i++) {
    float fi = i / 32.0f + palOff;
    int i0 = ((int)fi % 8 + 8) % 8;
    vizGrad[i] = p4lcd::blend565(P[(i0 + 1) % 8], P[i0], (int)((fi - (int)fi) * 255));
  }
  return vizGrad;
}
// Catmull-Rom interpolation of the 16 smoothed bands to a smooth curve value.
static float vizBandAt(float u) {   // u 0..1 across the bands
  float x = u * 15.0f; int i = (int)x; float f = x - i;
  auto at = [](int k) { return vizLvS[k < 0 ? 0 : k > 15 ? 15 : k] / 255.0f; };
  float p0 = at(i - 1), p1 = at(i), p2 = at(i + 1), p3 = at(i + 2);
  float v = 0.5f * ((2 * p1) + (-p0 + p2) * f + (2 * p0 - 5 * p1 + 4 * p2 - p3) * f * f +
                    (-p0 + 3 * p1 - 3 * p2 + p3) * f * f * f);
  return v < 0 ? 0 : v > 1.15f ? 1.15f : v;
}
static uint16_t saverPal(int i, float lvl) { i += saverPalOff;
  static const uint16_t P[] = {0x07E8,0x2D7F,0xF81F,0xFD20,0x2FE8,0xFFE0,0xA2FF,0xF800};
  return P[((i % 8) + 8) % 8];
}
// RigDeck-style control overlay: eased sliders + palette knob over the effect.
static const Btn bVizCtl = { 8, 8, 190, 48 };
struct VizCtl { const char* label; float* target; float* shown; float lo, hi; bool* show; };
static VizCtl vizCtls[3] = {
  {"Sensitivity", &vizGain, &vizGainS, 0.2f, 2.5f, &vizShowGain},
  {"Speed", &vizSpeedMul, &vizSpeedS, 0.2f, 2.5f, &vizShowSpeed},
  {"Smoothing", &vizSmooth, &vizSmoothS, 0.0f, 1.0f, &vizShowSmooth},
};
static int vizCtlRows() { int n = 0; for (auto& c : vizCtls) if (*c.show) n++; return n; }
static Btn vizCtlPanel() { return { 212, 150, 600, 84 + vizCtlRows() * 76 + (vizShowPal ? 0 : 0) }; }
static void drawVizControls(float dt) {
  // ease shown values toward targets (the smooth RigDeck feel)
  float k = 1.0f - expf(-dt * 14.0f);
  for (auto& c : vizCtls) *c.shown += (*c.target - *c.shown) * k;
  float wantAng = vizPalUser * 0.785f;
  float da = wantAng - vizKnobAng;
  while (da > 3.14159f) da -= 6.28318f; while (da < -3.14159f) da += 6.28318f;
  vizKnobAng += da * k;
  if (!vizCtlOpen) return;
  Btn pn = vizCtlPanel();
  // translucent dark panel with rounded corners + accent edge
  for (int y = pn.y; y < pn.y + pn.h; y++) {
    if (y < 0 || y >= p4lcd::H) continue;
    uint16_t* row = p4lcd::fb + (size_t)y * p4lcd::W;
    for (int x = pn.x; x < pn.x + pn.w; x++) row[x] = p4lcd::blend565(0x1082, row[x], 215);
  }
  p4lcd::ringAA(pn.x + 14, pn.y + 14, 13, ACCENT, 2);
  p4lcd::text(pn.x + 24, pn.y + 12, "Visualizer controls", F_BTN, INK, 0x1082);
  p4lcd::text(pn.x + pn.w - 150, pn.y + 16, "tap outside: hide", u8g2_font_helvR14_tf, DIM, 0x1082);
  int row = 0;
  for (int i = 0; i < 3; i++) {
    if (!*vizCtls[i].show) continue;
    int y = pn.y + 66 + row * 76; row++;
    int tx = pn.x + 190, tw = pn.w - 300;
    p4lcd::text(pn.x + 24, y - 8, vizCtls[i].label, F_INFO, INK, 0x1082);
    char vb[16]; snprintf(vb, sizeof vb, "%.2f", *vizCtls[i].target);
    p4lcd::text(tx + tw + 16, y - 8, vb, F_INFO, ACCENT, 0x1082);
    float u = (*vizCtls[i].shown - vizCtls[i].lo) / (vizCtls[i].hi - vizCtls[i].lo);
    u = u < 0 ? 0 : u > 1 ? 1 : u;
    p4lcd::roundRect(tx, y + 2, tw, 12, 6, 0x39E7);                       // track
    if (u > 0.01f) p4lcd::roundRect(tx, y + 2, (int)(tw * u), 12, 6, ACCENT);  // fill
    int hx = tx + (int)(tw * u);
    p4lcd::discAA(hx, y + 8, 17, 0xFFFF);                                  // thumb + glow
    p4lcd::discAA(hx, y + 8, 12, ACCENT);
    p4lcd::discAA(hx - 4, y + 3, 4, 0xFFFF);
  }
  if (vizShowPal) {   // palette knob, right of the sliders
    int kx = pn.x + pn.w - 62, ky = pn.y + 66 + (vizCtlRows() ? (vizCtlRows() - 1) * 38 : 0);
    for (int i = 0; i < 8; i++) { float a = i * 0.785f - 2.356f;
      p4lcd::discAA(kx + cosf(a) * 44, ky + sinf(a) * 44, i == vizPalUser ? 5 : 3,
                    i == vizPalUser ? ACCENT : DIM); }
    p4lcd::discAA(kx, ky, 34, 0x39E7);
    p4lcd::discAA(kx, ky, 29, 0x2124);
    float a = vizKnobAng - 2.356f;
    p4lcd::lineAA(kx, ky, kx + cosf(a) * 26, ky + sinf(a) * 26, ACCENT, 5);
    p4lcd::discAA(kx, ky, 7, 0xFFFF);
    p4lcd::text(kx - 34, ky + 50, "Palette", u8g2_font_helvR14_tf, INK, 0x1082);
  }
  p4lcd::flush(pn.x, pn.y, pn.w, pn.h);
}
// Handle a touch in the controls overlay. Returns true if consumed.
static bool vizCtlTouch(int x, int y, bool downEdge) {
  if (!vizCtlOpen) {
    if (downEdge && p4lcd::inBtn(bVizCtl, x, y)) { vizCtlOpen = true; return true; }
    return false;
  }
  Btn pn = vizCtlPanel();
  if (vizShowPal) {
    int kx = pn.x + pn.w - 62, ky = pn.y + 66 + (vizCtlRows() ? (vizCtlRows() - 1) * 38 : 0);
    int dx = x - kx, dy = y - ky;
    if (dx * dx + dy * dy < 52 * 52) {
      if (downEdge) { vizPalUser = (vizPalUser + 1) & 7; vizCtlDrag = 3; }
      return true;
    }
  }
  int row = 0;
  for (int i = 0; i < 3; i++) {
    if (!*vizCtls[i].show) continue;
    int y0 = pn.y + 66 + row * 76; row++;
    int tx = pn.x + 190, tw = pn.w - 300;
    if (y > y0 - 26 && y < y0 + 42 && x > tx - 30 && x < tx + tw + 30) {
      float u = (float)(x - tx) / tw; u = u < 0 ? 0 : u > 1 ? 1 : u;
      *vizCtls[i].target = vizCtls[i].lo + u * (vizCtls[i].hi - vizCtls[i].lo);
      vizCtlDrag = i;
      return true;
    }
  }
  if (downEdge && !p4lcd::inBtn(pn, x, y)) { vizCtlOpen = false; vizSaveSettings(); return true; }
  return p4lcd::inBtn(pn, x, y);
}
static void drawSaver() {
  uint32_t frameStart = millis();
  // 3.6.72: draw straight into the panel buffer (Batch holds drawLock the
  // whole frame, so no other screen can interleave). Skips the 1.2 MB
  // shadow->panel memcpy that capped even light modes at ~12 fps.
  p4lcd::waitVsync(20);
  p4lcd::setDirect(true);
  struct DirectOff { ~DirectOff() { p4lcd::setDirect(false); } } directOff;
  p4lcd::Batch batch;   // present (writeback) once at frame end
  vizPhotoMaybeLoad();  // inside the Batch: the photo decode never presents alone
  uint8_t lv[16]; spkVizLevels(lv);
  int avg = 0; for (int i = 0; i < 16; i++) avg += lv[i]; avg /= 16;
  uint32_t now = millis();
  if (!saverOpenedAt) saverOpenedAt = now;
  float dt = vizLastFrameMs ? (now - vizLastFrameMs) / 1000.0f : 0.016f;
  if (dt < 0.004f) dt = 0.004f; if (dt > 0.05f) dt = 0.05f;
  vizLastFrameMs = now;
  // never blank: with no music (or silent levels) synthesize a gentle wave
  if (avg < 12) for (int i = 0; i < 16; i++) lv[i] = 90 + (int)(70 * sinf(now / 420.0f + i * 0.7f));
  float lvl = 0.35f + 0.65f * (avg / 255.0f);
  int pick = vizPickCache;
  int total = vizTotal();
  int sel = vizIndex >= 0 ? vizIndex % total
        : pick >= 0 && pick < NSAVER ? pick : (int)((now - saverOpenedAt) / 18000) % total;
  int mode = sel < NSAVER ? sel : vizPresets[sel - NSAVER].mode;
  if (vizVoiceMode(mode)) {            // voice modes: room mic drives levels
    vizMicPoll(mode == 15 || mode == 16 || mode == 22);
    lvl = 0.15f + 0.85f * vizMicLvl;
    for (int i = 0; i < 16; i++)
      lv[i] = (uint8_t)(vizMicBand[i * 20 / 16] * 255);
  }
  int palOff = (sel < NSAVER ? 0 : vizPresets[sel - NSAVER].pal) + vizPalUser;
  float spd = (sel < NSAVER ? 1.0f : vizPresets[sel - NSAVER].speed) * vizSpeedS;
  // Eased levels: fast attack, slow release; rate from the Smoothing slider.
  float rel = 2.0f + (1.0f - vizSmoothS) * 10.0f;          // release /s
  float kUp = 1.0f - expf(-dt * 30.0f), kDn = 1.0f - expf(-dt * rel);
  for (int i = 0; i < 16; i++) {
    float target = lv[i] * vizGainS; if (target > 255) target = 255;
    vizLvS[i] += (target - vizLvS[i]) * (target > vizLvS[i] ? kUp : kDn);
    if (vizLvS[i] > vizLvPeak[i]) vizLvPeak[i] = vizLvS[i];
    else vizLvPeak[i] -= dt * 160.0f; if (vizLvPeak[i] < vizLvS[i]) vizLvPeak[i] = vizLvS[i];
    lv[i] = (uint8_t)vizLvS[i];
  }
  float lvlT = lvl * vizGainS; if (lvlT > 1.3f) lvlT = 1.3f;
  vizLvlS += (lvlT - vizLvlS) * (lvlT > vizLvlS ? kUp : kDn);
  lvl = vizLvlS;
  vizT += dt * (0.7f + lvl) * spd;    // integrated time: no phase jumps
  float t = vizT;
  saverPalOff = palOff;
  if (mode != vizLastMode) {
    if (vizLastMode >= 0)
      Serial.printf("[viz] mode %s fps %d render %.1fms present %.1fms\n",
                    SAVER_NAMES[vizLastMode], vizFpsShown, vizRenderMs, vizPresentMs);
    vizLastMode = mode; vizFpsWindowAt = now; vizFpsFrames = 0;
  }
  const int CX = 512, CY = 280;
  if (vizPhotoEnabled() && vizBg && p4lcd::fb)
    memcpy(p4lcd::fb, vizBg, (size_t)p4lcd::W * p4lcd::H * 2);   // photo background
  else if (mode != 24)   // coaster gradient covers 0..548 itself (3.6.69)
    p4lcd::fill(0, 0, p4lcd::W, p4lcd::H, BLACK, false);
  switch (mode) {
    case 0: { // music bars: interpolated, gradient, falling peak caps + callsign
      const uint16_t* grad = vizGradient(palOff);
      for (int i = 0; i < 64; i++) {
        float base = vizBandAt(i / 63.0f);
        float wave = 0.18f + 0.82f * base + 0.05f * sinf(t * 3.5f + i * 0.55f);
        int h = 24 + (int)(400 * wave * wave); if (h > 440) h = 440;
        int x = 24 + i * 15;
        for (int y = 470 - h; y < 470; y += 4) {   // gradient column, 4px bands
          int hh = 470 - y < 4 ? 470 - y : 4;
          p4lcd::fill(x, y, 11, hh, grad[(i * 3 + (470 - y) / 3) & 255], false);
        }
        float pk = vizLvPeak[i * 16 / 64] / 255.0f;
        int ph = 24 + (int)(400 * (0.18f + 0.82f * pk) * (0.18f + 0.82f * pk));
        if (ph > 440) ph = 440;
        p4lcd::fill(x, 470 - ph - 3, 11, 3, 0xFFFF, false);   // peak cap
      }
      p4lcd::flush(0, 40, p4lcd::W, 440);
      int tw = p4lcd::textW("AC9HP", F_TITLE, 3);
      p4lcd::textGold((p4lcd::W - tw) / 2, 56, "AC9HP", F_TITLE, BLACK, 3);
      break; }
    case 1: { // 3D tunnel: rings rushing out, centre wandering
      int ox = CX + (int)(120 * sinf(t * 0.6f)), oy = CY + (int)(70 * cosf(t * 0.45f));
      for (int i = 14; i >= 1; i--) {
        float z = fmodf(i / 14.0f + t * 0.22f, 1.0f);
        float r = 12 + z * z * 520;
        int cx = ox + (int)((CX - ox) * z), cy = oy + (int)((CY - oy) * z);
        p4lcd::ringAA(cx, cy, r, saverPal(i + (int)(t * 2), lvl), 3 + z * (6 + lvl * 10));
      }
      for (int k = 0; k < 12; k++) { float a = k * 0.524f + t * 0.3f;
        p4lcd::lineAA(ox + cosf(a) * 20, oy + sinf(a) * 20, ox + cosf(a) * 560, oy + sinf(a) * 560, EDGE, 2); }
      break; }
    case 2: { // flowers: rotating petal discs, breathing with the music
      for (int f = 0; f < 3; f++) {
        int cx = 256 + f * 256, cy = CY + (int)(40 * sinf(t + f * 2.1f));
        float R = 90 + 50 * lvl + 20 * sinf(t * 1.3f + f);
        for (int k = 0; k < 8; k++) { float a = t * (f % 2 ? -0.7f : 0.7f) + k * 0.785f;
          p4lcd::discAA(cx + cosf(a) * R * 0.62f, cy + sinf(a) * R * 0.62f, R * 0.42f, saverPal(f * 2 + k / 2, lvl)); }
        p4lcd::discAA(cx, cy, R * 0.34f, 0xFD20);
        p4lcd::discAA(cx, cy, R * 0.16f, 0xFFE0);
      }
      break; }
    case 3: { // vortex: spiral arms of dots swirling in
      for (int arm = 0; arm < 5; arm++)
        for (int i = 0; i < 46; i++) {
          float z = i / 46.0f;
          float a = arm * 1.257f + z * 7.0f - t * 1.6f;
          float r = 16 + z * (430 + lvl * 120);
          p4lcd::discAA(CX + cosf(a) * r, CY + sinf(a) * r * 0.62f, 2 + z * 7, saverPal(arm + i / 8, lvl));
        }
      p4lcd::discAA(CX, CY, 14 + lvl * 22, 0xFFFF);
      break; }
    case 4: { // geometry: nested rotating polygons
      for (int poly = 0; poly < 6; poly++) {
        int n = 3 + poly; float R = 60 + poly * 52 + lvl * 40;
        float rot = t * (poly % 2 ? -0.5f : 0.5f) + poly * 0.4f;
        for (int k = 0; k < n; k++) {
          float a0 = rot + k * 6.283f / n, a1 = rot + (k + 1) * 6.283f / n;
          p4lcd::lineAA(CX + cosf(a0) * R, CY + sinf(a0) * R * 0.72f,
                        CX + cosf(a1) * R, CY + sinf(a1) * R * 0.72f, saverPal(poly, lvl), 4);
        }
      }
      break; }
    case 5: { // plasma: sine interference via LUTs, 2px cells (hi-res)
      static int8_t sinL[1024]; static uint8_t* distL = nullptr; static bool pinit = false;
      if (!pinit) { pinit = true;
        distL = (uint8_t*)heap_caps_malloc(512 * 278, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        for (int i = 0; i < 1024; i++) sinL[i] = (int8_t)(sinf(i * 6.28318f / 1024) * 127);
        if (distL) for (int y = 0; y < 278; y++) for (int x = 0; x < 512; x++) {
          float dx = x - 256, dy = y - 140;
          distL[y * 512 + x] = (uint8_t)(sqrtf(dx * dx + dy * dy) * 0.9f);
        }
      }
      const uint16_t* grad = vizGradient(palOff);
      bool photo = vizPhotoEnabled() && vizBg;
      int ph1 = (int)(t * 277), ph2 = (int)(t * 212), ph3 = (int)(t * 163), ph4 = (int)(t * 358);
      if (p4lcd::fb) for (int y = 0; y < 278; y++) {
        uint16_t* row0 = p4lcd::fb + (size_t)(y * 2) * p4lcd::W;
        uint16_t* row1 = row0 + p4lcd::W;
        int sy = sinL[(y * 34 - ph2) & 1023];
        for (int x = 0; x < 512; x++) {
          int v = sinL[(x * 26 + ph1) & 1023] + sy + sinL[((x + y) * 15 + ph3) & 1023]
                + sinL[((distL ? distL[y * 512 + x] : 0) * 4 - ph4) & 1023];   // -508..508
          uint16_t pc = grad[((v >> 2) + 128 + (int)(lvl * 40)) & 255];
          if (photo) pc = p4lcd::blend565(pc, vizBg[(size_t)(y * 2) * p4lcd::W + x * 2], 150);
          row0[x * 2] = row0[x * 2 + 1] = pc;
          row1[x * 2] = row1[x * 2 + 1] = pc;
        }
      }
      break; }
    case 6: { // starfield: stars rushing past, speed with the music
      static float sx[140], sy[140], sz[140]; static bool init = false;
      if (!init) { init = true; for (int i = 0; i < 140; i++) { sx[i] = (esp_random() % 2000 - 1000) / 1000.0f; sy[i] = (esp_random() % 2000 - 1000) / 1000.0f; sz[i] = (esp_random() % 1000) / 1000.0f + 0.05f; } }
      for (int i = 0; i < 140; i++) {
        sz[i] -= dt * (0.25f + lvl * 0.9f);
        if (sz[i] < 0.05f) { sz[i] = 1.0f; sx[i] = (esp_random() % 2000 - 1000) / 1000.0f; sy[i] = (esp_random() % 2000 - 1000) / 1000.0f; }
        int x = CX + (int)(sx[i] / sz[i] * 300), y = CY + (int)(sy[i] / sz[i] * 300);
        if (x < 0 || x >= p4lcd::W || y < 0 || y >= p4lcd::H) continue;
        float r = (1 - sz[i]) * 4 + 0.6f;
        p4lcd::discAA(x, y, r, saverPal(i / 18, lvl));
        p4lcd::lineAA(x, y, CX + (int)(sx[i] / (sz[i] + 0.06f) * 300), CY + (int)(sy[i] / (sz[i] + 0.06f) * 300), EDGE, 1.5f);
      }
      break; }
    case 8: { // radial bars around a pulsing core
      for (int i = 0; i < 64; i++) {
        float a = i / 64.0f * 6.283f + t * 0.25f;
        float base = lv[i * 16 / 64] / 255.0f;
        float r0 = 70 + lvl * 30, r1 = r0 + 40 + base * 240;
        p4lcd::lineAA(CX + cosf(a) * r0, CY + sinf(a) * r0 * 0.72f,
                      CX + cosf(a) * r1, CY + sinf(a) * r1 * 0.72f, saverPal(i / 8, lvl), 5);
      }
      p4lcd::discAA(CX, CY, 34 + lvl * 26, saverPal(3, lvl));
      p4lcd::discAA(CX, CY, 16 + lvl * 12, 0xFFFF);
      break; }
    case 9: { // wave ribbon: layered sine ribbons from levels
      for (int rib = 0; rib < 5; rib++) {
        float px = 0, py = 0;
        for (int x = 0; x <= 1024; x += 8) {
          float base = lv[(x / 64) % 16] / 255.0f;
          float y = CY + sinf(x * 0.008f + t * (1.4f + rib * 0.23f) + rib * 1.1f) * (60 + base * 150) + (rib - 2) * 26;
          if (x) p4lcd::lineAA(px, py, x, y, saverPal(rib + x / 256, lvl), 3.5f);
          px = x; py = y;
        }
      }
      break; }
    case 10: { // kaleidoscope: mirrored rotating wedges
      for (int k = 0; k < 12; k++) {
        float a = k * 0.524f + t * 0.4f;
        for (int i = 0; i < 9; i++) {
          float r = 40 + i * 48 + lvl * 30 * sinf(t * 2 + i);
          float aa = a + 0.35f * sinf(t + i * 0.8f);
          p4lcd::discAA(CX + cosf(aa) * r, CY + sinf(aa) * r * 0.7f, 6 + i * 2.2f, saverPal(k / 2 + i / 3, lvl));
        }
      }
      break; }
    case 11: { // matrix rain, speed with music
      static float colY[64]; static bool minit = false;
      if (!minit) { minit = true; for (int i = 0; i < 64; i++) colY[i] = esp_random() % 600; }
      for (int i = 0; i < 64; i++) {
        colY[i] += dt * (60 + lvl * 270 + (i % 5) * 30);
        if (colY[i] > 640) colY[i] = -(esp_random() % 200);
        for (int j = 0; j < 12; j++) {
          int y = (int)colY[i] - j * 18; if (y < 0 || y > 556) continue;
          uint16_t c = j == 0 ? 0xFFFF : saverPal(3, lvl);
          p4lcd::fill(20 + i * 15, y, 9, 12, c, false);
        }
      }
      p4lcd::flush(0, 0, p4lcd::W, 556);
      break; }
    case 12: { // AC9HP Cube: spinning liquid cube in Sun/SPARC colours
      // (purple/blue/teal/magenta/orange/indigo), AC9HP in Audiowide (the
      // aw118 splash atlas) on five faces, the -X face blank. Glyph alpha
      // is sampled in face UV space and projected with the cube, so the
      // lettering spins/foreshortens with each side.
      struct CubeFace { float n[3], r[3], u[3]; uint8_t cr, cg, cb; bool blank; };
      static const CubeFace FACES[6] = {
        {{0,0,1},  {1,0,0},  {0,1,0},  106,46,181,  false},   // front purple
        {{-1,0,0}, {0,0,1},  {0,1,0},  190,40,120,  true},    // left magenta, BLANK
        {{1,0,0},  {0,0,-1}, {0,1,0},  29,90,170,   false},   // right blue
        {{0,0,-1}, {-1,0,0}, {0,1,0},  242,130,24,  false},   // back orange
        {{0,1,0},  {1,0,0},  {0,0,-1}, 0,165,165,   false},   // top teal
        {{0,-1,0}, {1,0,0},  {0,0,1},  52,42,140,   false},   // bottom indigo
      };
      float a = t * 0.85f, b = 0.55f + 0.28f * sinf(t * 0.6f), cz2 = 0.12f * sinf(t * 0.45f);
      float ca = cosf(a), sa = sinf(a), cb = cosf(b), sb = sinf(b), cc = cosf(cz2), sc = sinf(cz2);
      auto rot = [&](const float p[3], float o[3]) {
        float x = p[0] * ca + p[2] * sa, z = -p[0] * sa + p[2] * ca;      // spin Y
        float y = p[1] * cb - z * sb; z = p[1] * sb + z * cb;             // tilt X
        o[0] = x * cc - y * sc; o[1] = x * sc + y * cc; o[2] = z;         // sway Z
      };
      float focal = 780 + 90 * lvl;   // cube stays inside the 600px height at peak level
      auto proj = [&](const float p[3], float& sx, float& sy) {
        float o[3]; rot(p, o);
        float f = focal / (5.4f - o[2]);
        sx = CX + o[0] * f; sy = CY - o[1] * f;
      };
      // liquid orbit rings behind the cube
      for (int ring = 0; ring < 2; ring++) {
        float rx = 335 - ring * 42, ry = 112 - ring * 18, tilt = -0.32f + ring * 0.55f;
        uint16_t rc = ring ? p4lcd::rgb(242,130,24) : p4lcd::rgb(0,165,165);
        float px = 0, py = 0;
        for (int i = 0; i <= 56; i++) {
          float th = i / 56.0f * 6.283f + t * (ring ? -0.5f : 0.7f);
          float ex = cosf(th) * rx, ey = sinf(th) * ry;
          float x = CX + ex * cosf(tilt) - ey * sinf(tilt);
          float y = CY + ex * sinf(tilt) + ey * cosf(tilt);
          if (i) p4lcd::lineAA(px, py, x, y, rc, 3);
          px = x; py = y;
        }
      }
      float faceZ[6];
      int order[6], nVis = 0;
      for (int i = 0; i < 6; i++) {
        float o[3]; rot(FACES[i].n, o); faceZ[i] = o[2];
        if (o[2] > 0.02f) order[nVis++] = i;               // backface cull
      }
      std::sort(order, order + nVis, [&](int i, int j) { return faceZ[i] < faceZ[j]; });
      for (int oi = 0; oi < nVis; oi++) {
        const CubeFace& fc = FACES[order[oi]];
        float px[4], py[4];
        const float uv[4][2] = {{-1,-1},{1,-1},{1,1},{-1,1}};
        for (int k = 0; k < 4; k++) {
          float p[3] = {fc.n[0] + fc.r[0] * uv[k][0] + fc.u[0] * uv[k][1],
                        fc.n[1] + fc.r[1] * uv[k][0] + fc.u[1] * uv[k][1],
                        fc.n[2] + fc.r[2] * uv[k][0] + fc.u[2] * uv[k][1]};
          proj(p, px[k], py[k]);
        }
        // liquid fill: scanline quad, vertical gradient + moving diagonal sheen
        float minY = std::min(std::min(py[0], py[1]), std::min(py[2], py[3]));
        float maxY = std::max(std::max(py[0], py[1]), std::max(py[2], py[3]));
        float shade = 0.45f + 0.55f * faceZ[order[oi]];
        if (p4lcd::fb) for (int y = std::max(0, (int)ceilf(minY)); y <= std::min(p4lcd::H - 1, (int)floorf(maxY)); y++) {
          float xs[4]; int nx = 0;
          for (int e = 0; e < 4; e++) {
            int f2 = (e + 1) % 4;
            if ((py[e] <= y && py[f2] > y) || (py[f2] <= y && py[e] > y))
              xs[nx++] = px[e] + (y - py[e]) * (px[f2] - px[e]) / (py[f2] - py[e]);
          }
          if (nx < 2) continue;
          float x0 = xs[0], x1 = xs[0];
          for (int i = 1; i < nx; i++) { x0 = std::min(x0, xs[i]); x1 = std::max(x1, xs[i]); }
          float grad = shade * (0.72f + 0.5f * (1 - (y - minY) / std::max(1.0f, maxY - minY)));
          uint16_t* row = p4lcd::fb + (size_t)y * p4lcd::W;
          for (int x = std::max(0, (int)ceilf(x0)); x <= std::min(p4lcd::W - 1, (int)floorf(x1)); x++) {
            int ph = (x + y * 2 + (int)(now / 5)) % 380;
            int sheen = ph < 80 ? (80 - ph) : ph > 300 ? (ph - 300) : 0;
            int alpha = std::min(115, sheen * 2);
            int r = std::min(255, (int)(fc.cr * grad)), g = std::min(255, (int)(fc.cg * grad)),
                bl = std::min(255, (int)(fc.cb * grad));
            r += (255 - r) * alpha / 255; g += (255 - g) * alpha / 255; bl += (255 - bl) * alpha / 255;
            row[x] = p4lcd::rgb(r, g, bl);
          }
        }
        for (int e = 0; e < 4; e++) {
          int f2 = (e + 1) % 4;
          p4lcd::lineAA(px[e], py[e], px[f2], py[f2], p4lcd::rgb(210,235,255), 3);
        }
        if (fc.blank || !p4lcd::fb) continue;              // the blank side
        // AC9HP in Audiowide: sample the aw118 alpha masks (stride 3) in
        // face UV space; dark shadow pass, then metallic gold by glyph row.
        {
          const char* word = "AC9HP";
          float totalAdv = 0;
          for (int ch = 0; ch < 5; ch++) { const p4lcd::AAGlyph* g = p4lcd::aaGlyph(&p4lcd::aw118, word[ch]); if (g) totalAdv += g->adv; }
          for (int pass = 0; pass < 2; pass++) {
            float pen = 0;
            for (int ch = 0; ch < 5; ch++) {
              const p4lcd::AAGlyph* g = p4lcd::aaGlyph(&p4lcd::aw118, word[ch]);
              if (!g) continue;
              const uint8_t* alpha = p4lcd::aw118.alpha + g->off;
              for (int j = 0; j < g->h; j += 3) {
                uint16_t tc = pass ? p4lcd::rgb(255 - j, 214 - j / 2, 90)
                                   : p4lcd::rgb(18, 10, 42);
                for (int i = 0; i < g->w; i += 3) {
                  int a8 = alpha[j * g->w + i];
                  if (a8 < 24) continue;
                  float u = -0.81f + (pen + g->xo + i) / totalAdv * 1.62f + (pass ? 0 : 0.014f);
                  float v = 0.24f - (float)j / g->h * 0.48f - (pass ? 0 : 0.014f);
                  float pp[3] = {fc.n[0] * 1.01f + fc.r[0] * u + fc.u[0] * v,
                                 fc.n[1] * 1.01f + fc.r[1] * u + fc.u[1] * v,
                                 fc.n[2] * 1.01f + fc.r[2] * u + fc.u[2] * v};
                  float sx, sy; proj(pp, sx, sy);
                  int aa = pass ? a8 : a8 * 3 / 4;
                  p4lcd::pxBlend((int)sx, (int)sy, tc, aa);
                  p4lcd::pxBlend((int)sx + 1, (int)sy, tc, aa);
                  p4lcd::pxBlend((int)sx, (int)sy + 1, tc, aa);
                  p4lcd::pxBlend((int)sx + 1, (int)sy + 1, tc, aa);
                }
              }
              pen += g->adv;
            }
          }
        }
      }
      break; }
    case 13: { // Lava Flow: metaball blobs rising/wobbling, molten ramp.
      // 4px cells written straight to fb; field = sum r^2/d^2, colour by
      // intensity through deep purple -> red -> orange -> yellow -> white.
      static const struct { float x, ph, rate, r; } BLOBS[8] = {
        {140, 0.0f, 26, 120}, {300, 2.1f, 19, 88}, {450, 4.0f, 31, 140},
        {590, 1.2f, 22, 96}, {720, 3.3f, 28, 126}, {850, 5.1f, 18, 84},
        {950, 0.7f, 24, 110}, {210, 5.8f, 34, 70}};
      float bx[8], by[8], br[8];
      for (int i = 0; i < 8; i++) {
        bx[i] = BLOBS[i].x + 46 * sinf(t * 0.35f + BLOBS[i].ph);
        float rise = fmodf(t * BLOBS[i].rate * (0.7f + lvl * 0.7f) + BLOBS[i].ph * 130, 820);
        by[i] = 660 - rise + 16 * sinf(t * 0.8f + BLOBS[i].ph * 2);
        br[i] = BLOBS[i].r * (0.85f + 0.35f * lvl + 0.08f * sinf(t * 1.1f + BLOBS[i].ph));
      }
      static const struct { float at; uint8_t r, g, b; } RAMP[] = {
        {0.00f, 12, 2, 26}, {0.32f, 92, 4, 44}, {0.52f, 196, 34, 2},
        {0.72f, 255, 112, 0}, {0.88f, 255, 198, 58}, {1.00f, 255, 252, 226}};
      static uint16_t rampL[256]; static bool rinit = false;
      if (!rinit) { rinit = true;
        for (int n = 0; n < 256; n++) {
          float v = n / 255.0f; uint16_t c = p4lcd::rgb(255, 252, 226);
          for (int i = 1; i < 6; i++) if (v <= RAMP[i].at) {
            float k = (v - RAMP[i - 1].at) / (RAMP[i].at - RAMP[i - 1].at);
            c = p4lcd::rgb((int)(RAMP[i - 1].r + (RAMP[i].r - RAMP[i - 1].r) * k),
                           (int)(RAMP[i - 1].g + (RAMP[i].g - RAMP[i - 1].g) * k),
                           (int)(RAMP[i - 1].b + (RAMP[i].b - RAMP[i - 1].b) * k));
            break;
          }
          rampL[n] = c;
        }
      }
      auto ramp = [&](float v) -> uint16_t {
        int n = (int)(v * 255); return rampL[n < 0 ? 0 : n > 255 ? 255 : n];
      };
      const int CS = 6;   // 3.6.72: 6px cells (was 4) + far-blob skip
      if (p4lcd::fb) for (int y = 0; y < 556 / CS; y++) {
        float py = y * CS + 2;
        for (int x = 0; x < p4lcd::W / CS; x++) {
          float px = x * CS + 2, field = 0;
          for (int i = 0; i < 8; i++) {
            float dx = px - bx[i]; if (dx > 340 || dx < -340) continue;
            float dy = (py - by[i]) * 1.12f; if (dy > 340 || dy < -340) continue;
            field += br[i] * br[i] / (dx * dx + dy * dy + 900);
          }
          float v = (field - 0.42f) / 1.5f;
          v = v < 0 ? 0 : v > 1 ? 1 : v;
          uint16_t pc = ramp(v * v * (3 - 2 * v));               // smoothstep
          if (vizPhotoEnabled() && vizBg)
            pc = p4lcd::blend565(pc, vizBg[(size_t)(y * CS + 2) * p4lcd::W + x * CS + 2], 165);
          uint32_t pc32 = ((uint32_t)pc << 16) | pc;
          for (int j = 0; j < CS && y * CS + j < 556; j++) {
            uint16_t* row = p4lcd::fb + (size_t)(y * CS + j) * p4lcd::W + x * CS;
            *(uint32_t*)row = pc32; *(uint32_t*)(row + 2) = pc32; row[4] = pc; row[5] = pc;
          }
        }
      }
      break; }
    case 14: { // Voice Scope: live mic waveform, glowing trace + level meter.
      for (int gy = 0; gy < 5; gy++)
        p4lcd::lineAA(32, 78 + gy * 100, 992, 78 + gy * 100, p4lcd::blend565(EDGE, BLACK, 90), 1.5f);
      const uint16_t* grad = vizGradient(palOff);
      float py = CY;
      for (int i = 0; i < 512; i += 2) {   // 3.6.72: every 2nd sample
        int x = 32 + i * 960 / 511;
        float y = CY - vizMicBuf[i] / 32768.0f * 230 * (1.0f + vizMicLvl) * vizGainS;
        if (y < 60) y = 60; if (y > 540) y = 540;
        int y0 = (int)(py < y ? py : y), y1 = (int)(py < y ? y : py);
        uint16_t c = grad[(i / 2) & 255];
        p4lcd::fill(x - 1, y0 - 3, 4, y1 - y0 + 7, p4lcd::blend565(c, BLACK, 70), false);  // glow
        p4lcd::fill(x, y0, 2, y1 - y0 + 2, c, false);                                     // trace
        py = y;
      }
      p4lcd::flush(0, 40, p4lcd::W, 520);
      p4lcd::fill(32, 548, 960, 10, PLATE, false);
      p4lcd::fill(32, 548, (int)(960 * vizMicLvl), 10,
                  vizMicLvl > 0.85f ? (uint16_t)0xF800 : saverPal(2, lvl), false);
      break; }
    case 15: { // Voice Spectrum: 20 Goertzel bands from the mic, mirrored.
      const uint16_t* grad = vizGradient(palOff);
      for (int b = 0; b < 20; b++) {
        float v = vizMicBand[b] * vizGainS; if (v > 1) v = 1;
        int h = 8 + (int)(v * 430);
        int x = 42 + b * 47;
        for (int s = 0; s < h; s += 4) {
          int hh = h - s < 4 ? h - s : 4;
          p4lcd::fill(x, 540 - s - hh, 38, hh, grad[(b * 11 + s / 3) & 255], false);
        }
        p4lcd::discAA(x + 19, 540 - h - 14, 5, 0xFFFF);
      }
      p4lcd::flush(0, 40, p4lcd::W, 520);
      break; }
    case 16: { // Voice Pulse: rings expand with voice level, burst on onset.
      static float ringR[6] = {0}, ringV[6] = {0};
      static int ringNext = 0;
      if (vizMicOnset || (vizMicLvl > 0.18f && (int)(t * 4) != (int)((t - 0.033f) * 4))) {
        ringR[ringNext] = 30 + vizMicLvl * 60;
        ringV[ringNext] = 90 + vizMicLvl * 320;
        ringNext = (ringNext + 1) % 6;
      }
      for (int i = 0; i < 6; i++) {
        if (ringV[i] <= 0) continue;
        ringR[i] += ringV[i] * dt;
        ringV[i] *= 0.985f;
        int fade = 255 - (int)(ringR[i] * 0.42f);
        if (fade < 24 || ringR[i] > 560) { ringV[i] = 0; continue; }
        p4lcd::ringAA(CX, CY, ringR[i], p4lcd::blend565(saverPal(i, lvl), BLACK, fade), 5);
        p4lcd::ringAA(CX, CY, ringR[i] * 0.72f, p4lcd::blend565(saverPal(i + 3, lvl), BLACK, fade * 3 / 4), 3);
      }
      float core = 34 + vizMicLvl * 130 + 6 * sinf(t * 3);
      p4lcd::discAA(CX, CY, core, p4lcd::blend565(saverPal(1, lvl), BLACK, 150));
      p4lcd::discAA(CX, CY, core * 0.62f, saverPal(3, lvl));
      p4lcd::discAA(CX, CY, core * 0.3f, 0xFFFF);
      for (int i = 0; i < 48; i++) {   // radial ticks breathe with the voice
        float a = i / 48.0f * 6.283f + t * 0.25f;
        float r0 = core + 26, r1 = r0 + 14 + vizMicBand[i * 20 / 48] * 90;
        p4lcd::lineAA(CX + cosf(a) * r0, CY + sinf(a) * r0,
                      CX + cosf(a) * r1, CY + sinf(a) * r1, saverPal(i / 8, lvl), 3.5f);
      }
      break; }
    case 17: { // Voice Particles: embers rise faster/brighter as you speak.
      struct VP { float x, y, vx, vy, life; uint8_t hue; };
      static VP parts[110];   // 3.6.72: was 160
      static bool seeded = false;
      if (!seeded) { seeded = true; for (auto& p : parts) p.life = 0; }
      int emit = vizMicOnset ? 26 : (int)(vizMicLvl * 9);
      for (auto& p : parts) {
        if (p.life <= 0) {
          if (emit-- <= 0) continue;
          p.x = 80 + (esp_random() % 864);
          p.y = 545;
          p.vx = ((int)(esp_random() % 41) - 20) * 1.6f;
          p.vy = -(60 + vizMicLvl * 260 + (esp_random() % 70));
          p.life = 1.6f + (esp_random() % 100) / 60.0f;
          p.hue = esp_random() % 8;
        }
        p.life -= dt;
        p.x += (p.vx + 26 * sinf(t * 2.2f + p.y * 0.02f)) * dt;
        p.y += p.vy * dt;
        p.vy *= 0.995f;
        if (p.y < 40) p.life = 0;
        if (p.life > 0) {
          float fade = p.life > 1 ? 1 : p.life;
          p4lcd::discAA(p.x, p.y, 3 + vizMicLvl * 6 * fade,
                        p4lcd::blend565(saverPal(p.hue, lvl), BLACK, (int)(60 + 195 * fade)));
        }
      }
      p4lcd::fill(32, 548, 960, 10, PLATE, false);
      p4lcd::fill(32, 548, (int)(960 * vizMicLvl), 10, saverPal(5, lvl), false);
      break; }
    case 18: { // Aurora Ribbons: layered glowing sine curtains, gradient alpha
      const uint16_t* grad = vizGradient(palOff);
      for (int i = 0; i < 90; i++) {   // starfield backdrop, gentle twinkle
        int sx = (i * 197 + 61) % 1024, sy = (i * 131 + 37) % 500;
        int tw = 60 + (int)(50 * sinf(t * 2 + i * 1.7f));
        p4lcd::pxBlend(sx, sy, 0xFFFF, tw);
        p4lcd::pxBlend(sx + 1, sy, 0xFFFF, tw / 2);
      }
      for (int rib = 0; rib < 4; rib++) {
        uint16_t base = grad[(rib * 52 + (int)(t * 14)) & 255];
        float amp = 46 + rib * 22 + lvl * 90;
        float yBase = 150 + rib * 78;
        for (int x = 0; x < 1024; x += 4) {   // 3.6.72: 4px columns (was 2)
          float u = x / 1024.0f;
          float band = vizBandAt(u);
          float yc = yBase + sinf(u * 6.28f * (1.1f + rib * 0.35f) + t * (0.9f + rib * 0.22f)) * amp
                   + sinf(u * 17.0f - t * 1.7f + rib * 2.0f) * 16
                   - band * 70;
          int thick = 26 + (int)(band * 90) + rib * 8;
          int y0 = (int)yc - thick / 3;
          for (int j = 0; j < thick; j += 2) {   // vertical alpha falloff = glow
            int y = y0 + j; if (y < 0 || y >= 556) continue;
            float f = 1.0f - (float)j / thick;
            int a = (int)(f * f * (120 + lvl * 110));
            uint16_t* row = p4lcd::fb + (size_t)y * p4lcd::W + x;
            uint16_t c = p4lcd::blend565(base, row[0], a > 255 ? 255 : a);
            uint32_t c32 = ((uint32_t)c << 16) | c;
            *(uint32_t*)row = c32; *(uint32_t*)(row + 2) = c32;
            if (y + 1 < 556) { uint16_t* r2 = row + p4lcd::W; *(uint32_t*)r2 = c32; *(uint32_t*)(r2 + 2) = c32; }
          }
        }
      }
      p4lcd::flush(0, 0, p4lcd::W, 556);
      break; }
    case 19: { // Spectrum Wave: smooth filled curve, gradient + glowing edge
      const uint16_t* grad = vizGradient(palOff);
      const int base = 512;
      float px = 0, py = base;
      for (int x = 0; x < 1024; x += 6) {   // 3.6.72: 6px columns (was 3)
        float v = vizBandAt(x / 1023.0f);
        float y = base - 30 - v * v * 400 - lvl * 26 * sinf(x * 0.01f + t * 3);
        if (y < 56) y = 56;
        int yi = (int)y;
        for (int yy = yi; yy < base; yy += 8) {   // gradient fill under curve
          int hh = base - yy < 8 ? base - yy : 8;
          uint16_t c = grad[(x / 4 + (base - yy) / 3) & 255];
          int a = 60 + (base - yy) * 180 / 460; if (a > 240) a = 240;
          for (int j = 0; j < hh; j++) {
            uint16_t* row = p4lcd::fb + (size_t)(yy + j) * p4lcd::W + x;
            uint16_t cc = p4lcd::blend565(c, row[0], a);
            uint32_t c32 = ((uint32_t)cc << 16) | cc;
            *(uint32_t*)row = c32; *(uint32_t*)(row + 2) = c32; if (x + 5 < 1024) { row[4] = cc; row[5] = cc; }
          }
        }
        if (x) {
          p4lcd::lineAA(px, py, x, y, p4lcd::blend565(grad[(x / 4) & 255], BLACK, 90), 9);  // glow
          p4lcd::lineAA(px, py, x, y, 0xFFFF, 2.5f);                                        // edge
        }
        px = x; py = y;
      }
      p4lcd::fill(0, base, p4lcd::W, 3, EDGE, false);
      p4lcd::flush(0, 40, p4lcd::W, 520);
      break; }
    case 20: { // Particle Flow: embers with fading trails, music-driven
      struct FP { float x, y, vx, vy, life; uint8_t hue; float hx[7], hy[7]; };
      static FP parts[100]; static bool seeded = false;   // 3.6.72: 100 (was 150)
      if (!seeded) { seeded = true; for (auto& q : parts) q.life = 0; }
      const uint16_t* grad = vizGradient(palOff);
      int emit = (int)(lvl * 14) + 2;
      for (auto& q : parts) {
        if (q.life <= 0) {
          if (emit-- <= 0) continue;
          q.x = 60 + (esp_random() % 904); q.y = 548;
          q.vx = ((int)(esp_random() % 61) - 30) * 2.2f;
          q.vy = -(70 + lvl * 300 + (esp_random() % 90));
          q.life = 1.8f + (esp_random() % 100) / 55.0f;
          q.hue = esp_random() % 256;
          for (int k = 0; k < 7; k++) { q.hx[k] = q.x; q.hy[k] = q.y; }
        }
        for (int k = 6; k > 0; k--) { q.hx[k] = q.hx[k - 1]; q.hy[k] = q.hy[k - 1]; }
        q.hx[0] = q.x; q.hy[0] = q.y;
        q.life -= dt;
        q.x += (q.vx + 34 * sinf(t * 2.4f + q.y * 0.018f + q.hue)) * dt;
        q.y += q.vy * dt;
        q.vy *= (1.0f - dt * 0.25f);
        if (q.y < 36 || q.x < 8 || q.x > 1016) q.life = 0;
        if (q.life <= 0) continue;
        float fade = q.life > 1 ? 1 : q.life;
        uint16_t c = grad[(q.hue + (int)(t * 30)) & 255];
        for (int k = 6; k >= 2; k -= 2)   // trail: 3 segments (3.6.72, was 6)
          p4lcd::lineAA(q.hx[k], q.hy[k], q.hx[k - 2], q.hy[k - 2],
                        p4lcd::blend565(c, BLACK, (int)((7 - k) * 26 * fade)), 1.0f + (7 - k) * 0.55f);
        p4lcd::discAA(q.x, q.y, 5 + lvl * 6 * fade, p4lcd::blend565(c, BLACK, 110));  // glow
        p4lcd::discAA(q.x, q.y, 2.6f + lvl * 3 * fade, 0xFFFF);                        // core
      }
      break; }
    case 21: { // Radial Spectrum: interpolated spokes, gradient, pulsing core
      const uint16_t* grad = vizGradient(palOff);
      for (int ring = 1; ring <= 3; ring++)
        p4lcd::ringAA(CX, CY, ring * 82, p4lcd::blend565(EDGE, BLACK, 70), 1.5f);
      for (int i = 0; i < 96; i++) {
        float u = i / 96.0f;
        float v = vizBandAt(u < 0.5f ? u * 2 : 2 - u * 2);   // mirror for symmetry
        float a = u * 6.28318f + t * 0.22f;
        float r0 = 64 + lvl * 26, r1 = r0 + 26 + v * v * 300;
        float ca = cosf(a), sa = sinf(a);
        for (int seg = 0; seg < 4; seg++) {   // gradient along the spoke
          float ra = r0 + (r1 - r0) * seg / 4, rb = r0 + (r1 - r0) * (seg + 1) / 4;
          p4lcd::lineAA(CX + ca * ra, CY + sa * ra * 0.78f, CX + ca * rb, CY + sa * rb * 0.78f,
                        grad[(i * 2 + seg * 22) & 255], 6.5f - seg * 0.8f);
        }
        p4lcd::discAA(CX + ca * r1, CY + sa * r1 * 0.78f, 3.2f, 0xFFFF);
      }
      float core = 30 + lvl * 44 + 5 * sinf(t * 3.2f);
      p4lcd::discAA(CX, CY, core * 1.5f, p4lcd::blend565(grad[(int)(t * 40) & 255], BLACK, 60));
      p4lcd::discAA(CX, CY, core, grad[(int)(t * 40 + 60) & 255]);
      p4lcd::discAA(CX, CY, core * 0.45f, 0xFFFF);
      break; }
    case 22: { // Voice Wave: mic waveform ribbon over Goertzel spectrum
      const uint16_t* grad = vizGradient(palOff);
      for (int b = 0; b < 20; b++) {   // spectrum underlay
        float v = vizMicBand[b] * vizGainS; if (v > 1) v = 1;
        int h = 6 + (int)(v * 190), x = 42 + b * 47;
        for (int s = 0; s < h; s += 4) {
          int hh = h - s < 4 ? h - s : 4;
          p4lcd::fill(x, 548 - s - hh, 38, hh,
                      p4lcd::blend565(grad[(b * 11 + s / 3) & 255], BLACK, 130), false);
        }
      }
      float px = 32, py = 250;
      for (int x = 32; x < 992; x += 8) {   // smoothed waveform ribbon (3.6.72)
        int i0 = (x - 32) * 511 / 960;
        float acc = 0; for (int k = 0; k < 4; k++) acc += vizMicBuf[i0 + k < 512 ? i0 + k : 511];
        float y = 250 - acc / 4 / 32768.0f * 190 * (1.0f + vizMicLvl) * vizGainS;
        if (y < 56) y = 56; if (y > 470) y = 470;
        if (x > 32) {
          p4lcd::lineAA(px, py, x, y, p4lcd::blend565(grad[(x / 4) & 255], BLACK, 80), 11);
          p4lcd::lineAA(px, py, x, y, grad[(x / 4 + 40) & 255], 4);
          p4lcd::lineAA(px, py, x, y, 0xFFFF, 1.6f);
        }
        px = x; py = y;
      }
      p4lcd::fill(32, 548, 960, 10, PLATE, false);
      p4lcd::fill(32, 548, (int)(960 * vizMicLvl), 10, saverPal(5, lvl), false);
      p4lcd::flush(0, 40, p4lcd::W, 520);
      break; }
    case 23: { // Time Vortex: swirling blue/purple tunnel, streaking stars (inspired-by, no logos)
      const uint16_t* grad = vizGradient(palOff);
      float sway = sinf(t * 0.55f) * 58, bob = cosf(t * 0.42f) * 32;
      int ox = CX + (int)sway, oy = CY + (int)bob;
      // deep-space backdrop glow
      // one backdrop glow disc (3.6.69: r300+r190 discs were ~390k px/frame)
      p4lcd::discAA(ox, oy, 230 + lvl * 70, p4lcd::blend565(grad[(int)(t * 20 + 70) & 255], BLACK, 34));
      // rotating tunnel rings, rushing outward, hue cycling blue->purple->pink
      for (int i = 13; i >= 1; i--) {
        float z = fmodf(i / 13.0f + t * (0.16f + lvl * 0.14f), 1.0f);
        float r = 10 + z * z * 470;
        int cx = ox + (int)((CX - ox) * z * z), cy = oy + (int)((CY - oy) * z * z);
        uint16_t c = grad[(int)(z * 200 + t * 36) & 255];
        int a = 40 + (int)(z * 200 * (0.55f + lvl * 0.45f)); if (a > 255) a = 255;
        p4lcd::ringAA(cx, cy, r, p4lcd::blend565(c, BLACK, a), 2 + z * (5 + lvl * 9));
        // spiral arm ticks on the ring: the swirl
        for (int k = 0; k < 6; k++) {
          float ang = k * 1.047f + t * (1.4f - z) + z * 5.2f;
          float ca = cosf(ang), sa = sinf(ang);
          p4lcd::lineAA(cx + ca * r * 0.94f, cy + sa * r * 0.94f,
                        cx + ca * r * 1.10f, cy + sa * r * 1.10f,
                        p4lcd::blend565(0xFFFF, BLACK, (int)(z * 190)), 2 + z * 5);
        }
      }
      // streaking stars spiralling past the camera
      struct VS { float ang, z, spin; };
      static VS stars[120]; static bool vseed = false;
      if (!vseed) { vseed = true; for (auto& s : stars) { s.ang = (esp_random() % 628) / 100.0f; s.z = (esp_random() % 100) / 100.0f; s.spin = 0.6f + (esp_random() % 80) / 100.0f; } }
      for (auto& s : stars) {
        s.z += dt * (0.22f + lvl * 0.55f) * spd;
        s.ang += dt * s.spin * (0.5f + s.z * 1.6f);
        if (s.z >= 1.0f) { s.z -= 1.0f; s.ang = (esp_random() % 628) / 100.0f; }
        float r0 = 14 + s.z * s.z * 600;
        float r1 = 14 + (s.z + 0.045f + lvl * 0.05f) * (s.z + 0.045f + lvl * 0.05f) * 600;
        float ca = cosf(s.ang), sa = sinf(s.ang);
        int cx = ox + (int)((CX - ox) * s.z * s.z), cy = oy + (int)((CY - oy) * s.z * s.z);
        int a = 50 + (int)(s.z * 205);
        p4lcd::lineAA(cx + ca * r0, cy + sa * r0 * 0.82f, cx + ca * r1, cy + sa * r1 * 0.82f,
                      p4lcd::blend565(0xFFFF, BLACK, a), 1.2f + s.z * 3.2f);
      }
      p4lcd::discAA(ox, oy, 16 + lvl * 30, p4lcd::blend565(grad[(int)(t * 30 + 120) & 255], BLACK, 150));
      p4lcd::discAA(ox, oy, 7 + lvl * 13, 0xFFFF);
      break; }
    case 24: { // Roller Coaster: first-person track through colour tunnels (3.6.65 projection redo)
      // Old version swung the vanishing point +-300px (rails converged at the
      // screen edge = big triangle wedge), drew 8px hue bands as "sky", and
      // tunnel rings r=620 off-centre. Now: VP stays near centre, track is
      // centred at the bottom, sleepers are short ties between the rails.
      const uint16_t* grad = vizGradient(palOff);
      float bank = sinf(t * 0.5f);                       // -1..1 turn direction
      float dip = sinf(t * 0.83f + 1.2f);                // hills
      const float vx = CX + bank * 130;                  // vanishing point, near centre
      const float vy = CY - 46 + dip * 52;               // hills move it up/down
      const float railBot = 548, railHalf = 235;
      float roll = bank * 0.16f;                         // track banking tilt near camera
      // smooth sky -> horizon glow -> dark ground (2px rows, no hue stripes)
      uint16_t skyTop = p4lcd::blend565(grad[(int)(t * 6) & 255], BLACK, 30);
      uint16_t horizon = p4lcd::blend565(grad[(int)(t * 6 + 90) & 255], BLACK, 95);
      // 4px gradient rows written directly (3.6.69: was 274 fill() calls,
      // each taking drawLock; the black full-screen fill before the switch
      // is also skipped for this mode -- gradient covers 0..548).
      for (int y = 0; y < 548; y += 4) {
        uint16_t c;
        if (y < vy) c = p4lcd::blend565(horizon, skyTop, (int)(y * 255 / (vy > 1 ? vy : 1)));
        else { float f = (y - vy) / (548 - vy); c = p4lcd::blend565(BLACK, horizon, (int)((1 - f) * 120)); }
        uint32_t c32 = ((uint32_t)c << 16) | c;
        int hh = 548 - y < 4 ? 548 - y : 4;
        for (int j = 0; j < hh; j++) {
          uint32_t* row = (uint32_t*)(p4lcd::fb + (size_t)(y + j) * p4lcd::W);
          for (int i = 0; i < p4lcd::W / 2; i++) row[i] = c32;
        }
      }
      // colour tunnel rings centred on the track axis, expanding toward viewer
      for (int i = 7; i >= 1; i--) {
        float z = fmodf(i / 7.0f + t * (0.13f + lvl * 0.12f) * spd, 1.0f);
        float zz = z * z;
        float r = 24 + zz * 430;
        float cx = vx + (CX - vx) * zz, cy = vy + (CY + 30 - vy) * zz;
        uint16_t c = grad[(int)(i * 28 + t * 44) & 255];
        int a = 55 + (int)(z * 175); if (a > 255) a = 255;
        p4lcd::ringAA(cx, cy, r, p4lcd::blend565(c, BLACK, a), 3 + z * (5 + lvl * 5));
      }
      // track geometry at depth d (0 = vanishing point, 1 = camera):
      // centre lerps VP->screen centre, half-width and y grow with d^2.4 so
      // near sleepers are wider and spaced further apart (perspective).
      auto trackPt = [&](float d, float side, float& x, float& y, float& half) {
        float dd = powf(d, 2.4f);
        half = 5 + railHalf * dd;
        float cx = vx + (CX - vx) * dd;
        x = cx + side * half;
        y = vy + (railBot - vy) * dd + side * roll * half * dd;
      };
      // sleepers: short cross-ties between the rails only (+small overhang)
      for (int i = 0; i < 16; i++) {
        float d = fmodf(i / 16.0f + t * (0.30f + lvl * 0.35f) * spd, 1.0f);
        if (d < 0.04f) continue;
        float x0, y0, x1, y1, half;
        trackPt(d, -1.12f, x0, y0, half); trackPt(d, 1.12f, x1, y1, half);
        float dd = powf(d, 2.4f);
        p4lcd::lineAA(x0, y0, x1, y1,
                      p4lcd::blend565(grad[(i * 12 + (int)(t * 40)) & 255], BLACK, 80 + (int)(dd * 160)),
                      1.5f + dd * 8);
      }
      // twin steel rails converging to the vanishing point
      for (int side = -1; side <= 1; side += 2) {
        float px = vx, py = vy, ph;
        for (int i = 1; i <= 20; i++) {
          float x, y, half; trackPt(i / 20.0f, side, x, y, half);
          float dd = powf(i / 20.0f, 2.4f);
          p4lcd::lineAA(px, py, x, y, p4lcd::blend565(0xFFFF, BLACK, 130), 2 + dd * 7);
          p4lcd::lineAA(px, py, x, y, 0xFFFF, 1 + dd * 2.6f);
          px = x; py = y; ph = half;
        }
      }
      // side light posts just outside the rails, whipping past
      for (int i = 0; i < 8; i++) {
        float d = fmodf(i / 8.0f + t * (0.30f + lvl * 0.35f) * spd, 1.0f);
        if (d < 0.05f) continue;
        float dd = powf(d, 2.4f);
        float lx, ly, rx, ry, half;
        trackPt(d, -1.55f, lx, ly, half); trackPt(d, 1.55f, rx, ry, half);
        float h = 5 + 105 * dd;
        uint16_t c = grad[(i * 25 + (int)(t * 60)) & 255];
        p4lcd::lineAA(lx, ly, lx, ly - h, p4lcd::blend565(c, BLACK, 190), 2 + dd * 4);
        p4lcd::lineAA(rx, ry, rx, ry - h, p4lcd::blend565(c, BLACK, 190), 2 + dd * 4);
        p4lcd::discAA(lx, ly - h, 2 + dd * 6, 0xFFFF);
        p4lcd::discAA(rx, ry - h, 2 + dd * 6, 0xFFFF);
      }
      p4lcd::flush(0, 0, p4lcd::W, 548);
      break; }
    default: { // lissajous ribbons
      for (int rib = 0; rib < 3; rib++) {
        float px = 0, py = 0;
        for (int i = 0; i <= 220; i++) {
          float a = i / 220.0f * 6.283f;
          float x = CX + sinf(a * (3 + rib) + t * 1.2f) * (380 + lvl * 60);
          float y = CY + sinf(a * (2 + rib) + t * 0.9f + rib) * 210;
          if (i) p4lcd::lineAA(px, py, x, y, saverPal(rib * 2 + i / 40, lvl), 3.5f);
          px = x; py = y;
        }
      }
      break; }
  }
  bool pon = vizPhotoEnabled();
  // Footer strip cached in PSRAM: AA text/buttons redraw only when the text
  // changes (was: full footer + String allocs + spkTitle() every frame).
  static uint16_t* footCache = nullptr; static String footShown; static int footSel = -1;
  static uint32_t footCheckedAt = 0;
  if (!footCache) footCache = (uint16_t*)heap_caps_malloc((size_t)p4lcd::W * 52 * 2,
                                                          MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  bool footStale = sel != footSel || now - footCheckedAt > 1000;
  if (footStale) {
    footCheckedAt = now;
    String title = spkTitle();
    String foot = String(sel < NSAVER ? SAVER_NAMES[mode] : vizPresets[sel - NSAVER].name.c_str()) +
                  "  (" + String(sel + 1) + "/" + String(total) + ")" +
                  (vizVoiceMode(mode)
                     ? (vizMicPeak < 0 ? String("  -  mic not answering")
                                       : String("  -  talk or clap - tap centre to exit"))
                     : (title.length() ? "  -  " + title : "  -  tap centre to exit")) +
                  (pon && vizPhotoScanned && vizPhotoFiles.empty() ? "  -  no photos in Pictures" : "");
    if (foot != footShown || sel != footSel) {
      footShown = foot; footSel = sel;
      p4lcd::fill(0, 548, p4lcd::W, 52, BLACK, false);
      p4lcd::text((p4lcd::W - p4lcd::textW(foot.c_str(), F_INFO)) / 2, 564, foot.c_str(), F_INFO, DIM, BLACK, 1, 760);
      p4lcd::button({8, 548, 84, 48}, "<", F_TITLE, FACE, INK, EDGE);
      p4lcd::button({932, 548, 84, 48}, ">", F_TITLE, FACE, INK, EDGE);
      if (footCache && p4lcd::fb)
        memcpy(footCache, p4lcd::fb + (size_t)548 * p4lcd::W, (size_t)p4lcd::W * 52 * 2);
    }
  }
  if (footCache && p4lcd::fb)
    memcpy(p4lcd::fb + (size_t)548 * p4lcd::W, footCache, (size_t)p4lcd::W * 52 * 2);
  p4lcd::button(bVizPhoto, pon ? "Photos: ON" : "Photos: OFF", F_BTN,
                pon ? ACCENT : FACE, pon ? BLACK : INK, EDGE);          // photo background toggle
  p4lcd::button(bVizCtl, vizCtlOpen ? "Controls: ON" : "Controls", F_BTN,
                vizCtlOpen ? ACCENT : FACE, vizCtlOpen ? BLACK : INK, EDGE);
  drawVizControls(dt);   // eased sliders/knob overlay (dismissible)
  // fps accounting: counter top-left + per-mode log line on switch/5 s
  vizFpsFrames++;
  if (now - vizFpsWindowAt >= 2000) {
    vizFpsShown = vizFpsFrames * 1000 / (now - vizFpsWindowAt);
    vizFpsWindowAt = now; vizFpsFrames = 0;
    Serial.printf("[viz] %s %d fps render %.1fms present %.1fms\n",
                  SAVER_NAMES[mode], vizFpsShown, vizRenderMs, vizPresentMs);
  }
  char fpsBuf[24]; snprintf(fpsBuf, sizeof fpsBuf, "%d fps", vizFpsShown);
  p4lcd::text(14, 62, fpsBuf, u8g2_font_helvR14_tf, DIM, BLACK);
  vizRenderMs = vizRenderMs * 0.9f + (millis() - frameStart) * 0.1f;
  p4lcd::flush(0, 0, p4lcd::W, p4lcd::H);   // whole frame presented once (batch)
  // Present in blanking: wait for vsync so the copy doesn't tear mid-scan.
  // (No-op until the first vsync callback lands; 20 ms timeout fallback.)
  uint32_t presStart = millis();
  p4lcd::waitVsync(20);
  vizPresentMs = vizPresentMs * 0.9f + (millis() - presStart) * 0.1f;
}
static void vizPhotoToggle() {
  vizPhotoOn = !vizPhotoEnabled(); vizPhotoLoaded = true;
  Preferences pr; if (pr.begin("shelfui", false)) { pr.putBool("vizphoto", vizPhotoOn); pr.end(); }
  vizBgNextAt = 0; vizPhotoScanned = false;       // rescan + fresh photo at once
  if (!vizPhotoOn) vizPhotoFree();
  Serial.printf("[viz] photo background %s\n", vizPhotoOn ? "ON" : "OFF");
  drawSaver();
}

// ---- settings: category menu -> subpages (Back returns to the menu).
// Every control below has ONE named Btn used by both drawSettings() and
// hit(), so the drawn box and the touch box can never drift apart.
static bool setOpen = false, kbOpen = false, frameOpen = false;
static int setPage = 0;   // 0 menu, 1 Network, 2 Display, 3 Audio, 4 Accounts, 5 News/Wx, 6 System
static const char* SET_CATS[6] = {"Network / Wi-Fi", "Display / Theme / Visualizer", "Audio / Speaker",
                                  "Accounts", "News / Weather alerts", "System"};
static const char* SET_SUBS[6] = {"Wi-Fi name, password, hotspot", "Theme, screen saver, photo frame, books",
                                  "Speaker on/off and volume", "eQSL login, KiwiSDR + DX cluster callsigns",
                                  "Weather alert alarm, news categories", "Firmware update, Reboot, Reset, Master Reset"};
static uint32_t resetArmAt = 0, rebootArmAt = 0, updArmAt = 0;
static String kbBuf, kbTitle; static int kbField = 0;   // 0 ssid, 1 pass, 2 eqsl call, 3 eqsl pass, 4/5 books, 6 kiwi call, 7 song search, 8 eqsl QTH nickname
static bool kbShift = false, kbSym = false;
static String setSsid, setPass, setEqCall, setEqPass, setEqQth;
// menu tiles (2 x 3) and the shared Back/Close box
static const Btn sbCat[6] = {{24,64,476,104},{524,64,476,104},{24,184,476,104},
                             {524,184,476,104},{24,304,476,104},{524,304,476,104}};
static const Btn sbBack = {24,524,200,56};              // subpage: Back; menu: Close (same box)
// Network
static const Btn sbSsid={24,64,976,56}, sbPass={24,136,976,56},
                 sbSave={24,208,310,64}, sbForget={358,208,310,64}, sbHot={692,208,308,64};
// Display
static const Btn sbTheme={24,64,476,64}, sbSaverPick={524,64,476,64},
                 sbFrame={24,144,476,64}, sbBooks={524,144,476,64};
static const Btn sbVizStyle={24,224,976,64};
static const Btn sbTempDn={24,384,476,64}, sbTempUp={524,384,476,64};
static const Btn sbVizRow[6] = {{24,64,476,64},{524,64,476,64},{24,144,476,64},
                                {524,144,476,64},{24,224,476,64},{524,224,476,64}};
// Audio
static const Btn sbMute={24,64,476,64}, sbVolDn={524,64,228,64}, sbVolUp={768,64,232,64}, sbTtsAcc={24,320,600,64};
static const char* const TTS_ACC[][2] = {{"en","US English"},{"en-GB","British English"},{"en-AU","Australian English"},{"en-IN","Indian English"}};
// Accounts
static const Btn sbEqCall={24,64,476,64}, sbEqPass={524,64,476,64},
                 sbEqQth={24,144,476,64}, sbKiwiCall={524,144,476,64},
                 sbEqFrame={24,224,476,64}, sbEqDl={524,224,232,64}, sbEqRedl={768,224,232,64},
                 sbDxHost={24,304,476,64}, sbDxPort={524,304,228,64}, sbDxCall={768,304,232,64};
static uint32_t eqRedlArmAt = 0;   // tap-again confirm for re-download-all
// News / Weather
static const Btn sbWxAlert={24,64,976,64}, sbNewsCats={24,144,976,64}, sbWxZip={24,224,976,64};
// System
static const Btn sbReboot={24,64,310,72}, sbReset={358,64,310,72}, sbMaster={692,64,308,72};
static const Btn sbUpdCheck={24,160,476,64}, sbUpdInstall={524,160,476,64};
static void drawSettings() {
  p4lcd::Batch batch;   // compose in shadow, present once (no flicker)
  p4lcd::fill(0,0,p4lcd::W,p4lcd::H,BLACK);
  auto row=[&](const Btn& b,const String& t){ p4lcd::fill(b.x,b.y,b.w,b.h,EDGE,false);
    p4lcd::fill(b.x+2,b.y+2,b.w-4,b.h-4,FACE); p4lcd::text(b.x+16,b.y+(b.h-24)/2,t.c_str(),F_BTN,INK,FACE,1,b.w-32); };
  if (setPage == 0) {                                   // ---- category menu
    p4lcd::text(24,14,"Settings",F_TITLE,INK,BLACK);
    String ip = WiFi.status()==WL_CONNECTED ? WiFi.localIP().toString() : String("not connected");
    p4lcd::text(400,20,("Wi-Fi: "+ip).c_str(),F_INFO,DIM,BLACK);
    for (int i = 0; i < 6; i++) {
      const Btn& b = sbCat[i];
      p4lcd::fill(b.x,b.y,b.w,b.h,EDGE,false);
      p4lcd::fill(b.x+2,b.y+2,b.w-4,b.h-4,FACE);
      p4lcd::text(b.x+20,b.y+18,SET_CATS[i],F_TITLE,INK,FACE,1,b.w-40);
      p4lcd::text(b.x+20,b.y+64,SET_SUBS[i],F_INFO,DIM,FACE,1,b.w-40);
    }
    p4lcd::text(24,440,"Tap a category. Nothing here changes until you tap a control inside it.",F_INFO,DIM,BLACK,1,976);
    p4lcd::button(sbBack,"Close",F_BTN,FACE,INK,EDGE);
    return;
  }
  p4lcd::text(24,14,(String("Settings - ")+(setPage == 7 ? "Visualizer / Meter style" : SET_CATS[setPage-1])).c_str(),F_TITLE,INK,BLACK,1,976);
  switch (setPage) {
    case 1: {                                           // Network / Wi-Fi
      String ip = WiFi.status()==WL_CONNECTED ? WiFi.localIP().toString() : String("not connected");
      p4lcd::text(700,20,("Wi-Fi: "+ip).c_str(),F_INFO,DIM,BLACK,1,300);
      row(sbSsid,"Wi-Fi: "+(setSsid.length()?setSsid:String("(tap to set)")));
      row(sbPass,"Wi-Fi pass: "+(setPass.length()?String("********"):String("(tap to set)")));
      p4lcd::button(sbSave,"Save + restart",F_BTN,ACCENT,BLACK,EDGE);
      p4lcd::button(sbForget,"Forget Wi-Fi",F_BTN,FACE,INK,EDGE);
      p4lcd::button(sbHot,"Hotspot mode",F_BTN,FACE,INK,EDGE);
      p4lcd::text(24,308,"Save + restart joins the Wi-Fi above after restarting.",F_INFO,DIM,BLACK,1,976);
      p4lcd::text(24,344,"Hotspot mode restarts as its own access point (for first setup).",F_INFO,DIM,BLACK,1,976);
      break; }
    case 2: {                                           // Display / Theme / Visualizer
      p4lcd::button(sbTheme,(String("Theme: ")+THEMES[themeIdx].name+" >").c_str(),F_BTN,FACE,INK,EDGE);
      int sp = saverPick();
      p4lcd::button(sbSaverPick,(String("Visualizer: ")+(sp<0||sp>=NSAVER?"Cycle all":SAVER_NAMES[sp])+" >").c_str(),F_BTN,FACE,INK,EDGE);
      p4lcd::button(sbFrame,"Photo Frame",F_BTN,FACE,INK,EDGE);
      p4lcd::button(sbBooks,"Books (LibriVox/Gutenberg)",F_BTN,FACE,INK,EDGE);
      p4lcd::button(sbVizStyle,"Visualizer / Meter style  >",F_BTN,ACCENT,BLACK,EDGE);
      p4lcd::text(24,308,"Theme and screen saver apply at once and are remembered.",F_INFO,DIM,BLACK,1,976);
      p4lcd::text(24,344,"CPU die temp calibration offset (outside temp comes from the weather service):",F_INFO,DIM,BLACK,1,976);
      { char tb[64]; snprintf(tb, sizeof tb, "Offset %+.1f C   -", shelfTempOffsetC());
        p4lcd::button(sbTempDn,tb,F_BTN,FACE,INK,EDGE);
        snprintf(tb, sizeof tb, "Offset %+.1f C   +", shelfTempOffsetC());
        p4lcd::button(sbTempUp,tb,F_BTN,FACE,INK,EDGE); }
      break; }
    case 7: {                                           // Visualizer / Meter style
      static const char* METERS[3] = {"Cream dial", "Black dial", "Green glow"};
      auto tog = [&](const Btn& b, const char* label, bool on) {
        p4lcd::button(b, (String(label) + (on ? ": ON" : ": OFF")).c_str(), F_BTN,
                      on ? ACCENT : FACE, on ? BLACK : INK, EDGE); };
      p4lcd::button(sbVizRow[0], (String("Palette: ") + (vizPalUser + 1) + " of 8  >").c_str(), F_BTN, FACE, INK, EDGE);
      p4lcd::button(sbVizRow[1], (String("Meter style: ") + METERS[vizMeterStyle % 3] + "  >").c_str(), F_BTN, FACE, INK, EDGE);
      tog(sbVizRow[2], "Show Sensitivity", vizShowGain);
      tog(sbVizRow[3], "Show Speed", vizShowSpeed);
      tog(sbVizRow[4], "Show Smoothing", vizShowSmooth);
      tog(sbVizRow[5], "Show Palette knob", vizShowPal);
      p4lcd::text(24,308,"Live preview (palette + meter style). Controls appear on the visualizer:",F_INFO,DIM,BLACK,1,976);
      p4lcd::text(24,340,"tap Controls there; sliders/knob are remembered.",F_INFO,DIM,BLACK,1,976);
      break; }
    case 3: {                                           // Audio / Speaker
      bool muted = spkMuted();
      p4lcd::button(sbMute,muted?"Speaker: OFF":"Speaker: ON",F_BTN,muted?FACE:ACCENT,muted?INK:BLACK,EDGE);
      p4lcd::button(sbVolDn,"Vol -",F_BTN,FACE,INK,EDGE);
      p4lcd::button(sbVolUp,"Vol +",F_BTN,FACE,INK,EDGE);
      p4lcd::text(24,168,(String("Volume ")+spkVol()+"%").c_str(),F_TITLE,INK,BLACK);
      p4lcd::text(24,228,spkStatus().c_str(),F_INFO,DIM,BLACK,1,976);
      p4lcd::text(24,268,"Same speaker controls as the main screen; remembered across restarts.",F_INFO,DIM,BLACK,1,976);
      { String acc = "en"; Preferences pr; if (pr.begin("shelfui", true)) { acc = pr.getString("ttsacc", "en"); pr.end(); }
        const char* nm = TTS_ACC[0][1]; for (auto& a : TTS_ACC) if (acc == a[0]) nm = a[1];
        p4lcd::button(sbTtsAcc,(String("Read aloud voice: ")+nm).c_str(),F_BTN,FACE,INK,EDGE);
        p4lcd::text(24,396,"Books > Read aloud. Tap to change the accent (online voice; no speed setting).",F_INFO,DIM,BLACK,1,976); }
      break; }
    case 4: {                                           // Accounts
      row(sbEqCall,"eQSL call: "+(setEqCall.length()?setEqCall:String("(tap to set)")));
      row(sbEqPass,"eQSL pass: "+(setEqPass.length()?String(setEqPass.length())+" chars (tap to change)":String("(tap to set)")));
      row(sbEqQth,"eQSL QTH nickname: "+(setEqQth.length()?setEqQth:String("(optional)")));
      row(sbKiwiCall,"Kiwi callsign: "+kiwiCfg("call","AC9HP"));
      p4lcd::button(sbEqFrame,"eQSL Frame",F_BTN,FACE,INK,EDGE);
      p4lcd::button(sbEqDl,eqslDownloading()?"Stop eQSL dl":"Download eQSL",F_BTN,FACE,INK,EDGE);
      { bool rArm = eqRedlArmAt && millis() - eqRedlArmAt < 8000;
        p4lcd::button(sbEqRedl,eqslDownloading()?"...":(rArm?"Tap again: RE-DL ALL":"Re-download all"),F_BTN,rArm?WARN:FACE,rArm?BLACK:INK,EDGE); }
      { String h = dxCfgHost();
        row(sbDxHost,"DX host: "+(h.length()?h:String("(blank = DXSummit)")));
        row(sbDxPort,"Port: "+String(dxCfgPort()));
        row(sbDxCall,"Call: "+dxCfgCall()); }
      p4lcd::text(24,384,eqslStatus().c_str(),F_INFO,DIM,BLACK,1,976);
      p4lcd::text(24,420,"DX cluster telnet node for DX Spots; blank host uses DXSummit (also the fallback).",F_INFO,DIM,BLACK,1,976);
      p4lcd::text(24,456,"QTH nickname only if several eQSL accounts share your callsign.",F_INFO,DIM,BLACK,1,976);
      break; }
    case 5: {                                           // News / Weather alerts
      Preferences pr; bool al = true;
      if (pr.begin("shelfui", true)) { al = pr.getBool("wxalert", true); pr.end(); }
      p4lcd::button(sbWxAlert,al?"Wx alert alarm: ON":"Wx alert alarm: OFF (ignore)",F_BTN,al?ACCENT:FACE,al?BLACK:INK,EDGE);
      p4lcd::button(sbNewsCats,"Exclude news categories",F_BTN,FACE,INK,EDGE);
      { String z = wxZipCode();
        p4lcd::button(sbWxZip,(z.length() ? "Weather ZIP code: " + z + "  (tap to change)"
                                          : String("Weather ZIP code: not set  (tap to set)")).c_str(),
                      F_BTN,FACE,INK,EDGE); }
      { String pl = wxPlaceName();
        p4lcd::text(24,308,(pl.length() ? "Weather location: " + pl
                                        : String("Weather location: automatic (browser / internet address)")).c_str(),
                    F_INFO,DIM,BLACK,1,976); }
      p4lcd::text(24,344,"ON: a severe-weather alert sounds the alarm and opens Weather.",F_INFO,DIM,BLACK,1,976);
      p4lcd::text(24,380,"Excluded news categories apply at the next headline fetch.",F_INFO,DIM,BLACK,1,976);
      break; }
    default: {                                          // 6: System
      bool rArm = rebootArmAt && millis() - rebootArmAt < 6000;
      bool sArm = resetArmAt && millis() - resetArmAt < 6000;
      p4lcd::button(sbReboot,rArm?"Tap again: REBOOT":"Reboot",F_BTN,rArm?WARN:FACE,rArm?BLACK:INK,EDGE);
      p4lcd::button(sbReset,sArm?"Tap again: RESET":"Reset settings",F_BTN,sArm?WARN:FACE,sArm?BLACK:INK,EDGE);
      p4lcd::button(sbMaster,"Master Reset",F_BTN,WARN,BLACK,EDGE);
      bool updBusy = otaDeviceBusy(), updAvail = otaDeviceAvailable();
      String updLatest = otaDeviceLatest();
      p4lcd::button(sbUpdCheck,updBusy?"Working...":"Check for update",F_BTN,FACE,INK,EDGE);
      bool uArm = updArmAt && millis() - updArmAt < 8000 && !updBusy;
      String updLabel = uArm ? (updAvail ? String("Tap again: INSTALL v") + updLatest
                                         : String("Tap again: REINSTALL same version"))
                             : (updAvail ? String("Install v") + updLatest
                                         : (updLatest.length() ? String("Reinstall") : String("Install update")));
      p4lcd::button(sbUpdInstall,updLabel.c_str(),
                    F_BTN,uArm?WARN:(updAvail?ACCENT:FACE),(uArm||updAvail)?BLACK:INK,EDGE);
      p4lcd::text(24,240,uArm?(updAvail?("Are you sure? Install v"+updLatest+" and restart? Tap again to confirm.")
                                        :String("Are you sure? That is the SAME version already running. Tap again to reinstall.")).c_str()
                              :(String("Firmware v")+FW_VERSION+" - "+otaDeviceStatus()).c_str(),
                  F_INFO,uArm?WARN:(updAvail?ACCENT:DIM),BLACK,1,976);
      int updPct = otaDevicePercent();
      if (updPct >= 0) {
        p4lcd::fill(24,280,976,22,EDGE,false);
        p4lcd::fill(26,282,972*std::min(updPct,100)/100,18,ACCENT);
        char pb[64]; snprintf(pb,sizeof pb,"%d%% - don't unplug; it restarts by itself when done",updPct);
        p4lcd::text(24,312,pb,F_INFO,WARN,BLACK,1,976);
      }
      p4lcd::text(24,356,"Reboot: restart only. Reset settings: erase Wi-Fi, themes, passwords",F_INFO,DIM,BLACK,1,976);
      p4lcd::text(24,392,"and callsigns, then restart. Both keep every file on the SD card.",F_INFO,DIM,BLACK,1,976);
      p4lcd::text(24,440,"Master Reset erases settings AND all SD files, behind three warnings.",F_INFO,WARN,BLACK,1,976);
      break; }
  }
  p4lcd::button(sbBack,"< Back",F_BTN,FACE,INK,EDGE);
}
// ---- master reset: erase ALL settings (whole NVS) + every file on the
// card/flash, behind three separate full-screen warning confirmations.
static int masterStep = 0;                       // 0 closed, 1..3 warning screens
static const Btn mbCancel = {24, 492, 460, 72}, mbYes = {540, 492, 460, 72};
static void drawMasterReset() {
  p4lcd::Batch batch;
  p4lcd::fill(0, 0, p4lcd::W, p4lcd::H, 0x2000);
  char h[64]; snprintf(h, sizeof h, "MASTER RESET  -  warning %d of 3", masterStep);
  p4lcd::text(24, 20, h, F_TITLE, WARN, 0x2000);
  const char* lines[3][5] = {
    {"This erases EVERYTHING on this Shelf:", "all settings, Wi-Fi, passwords, themes, callsigns,", "AND every file on the SD card (music, books,", "photos, videos, eQSL cards, logs).", "Nothing is backed up. This cannot be undone."},
    {"Are you sure? Your whole library goes:", "every song, audiobook, book, picture and video", "on the card will be deleted, along with all", "settings and saved passwords.", "Tap Cancel now to keep everything."},
    {"FINAL WARNING.", "Tap ERASE EVERYTHING and the card is wiped", "and all settings are erased, then the Shelf", "restarts like new. There is no undo.", "Last chance - Cancel keeps everything."},
  };
  for (int i = 0; i < 5; i++) p4lcd::text(24, 110 + i * 52, lines[masterStep - 1][i], F_TITLE, INK, 0x2000, 1, 980);
  p4lcd::button(mbCancel, "Cancel - keep everything", F_BTN, ACCENT, BLACK, EDGE);
  p4lcd::button(mbYes, masterStep < 3 ? "I understand, continue" : "ERASE EVERYTHING", F_BTN, WARN, BLACK, EDGE);
}
static int masterWipeDir(const String& path, int depth) {   // returns files deleted
  int n = 0;
  std::vector<String> dirs;
  File d = store->open(path);
  if (!d || !d.isDirectory()) return 0;
  for (File f = d.openNextFile(); f; f = d.openNextFile()) {
    String name = f.name(); bool isDir = f.isDirectory(); f.close();
    if (name == "." || name == "..") continue;
    String full = (path == "/" ? String("/") : path + "/") + name;
    if (isDir) dirs.push_back(full);
    else if (store->remove(full)) n++;
  }
  d.close();
  if (depth < 12) for (auto& sub : dirs) { n += masterWipeDir(sub, depth + 1); store->rmdir(sub); }
  return n;
}
static void masterResetNow() {
  drawWait("Master reset: erasing everything...");
  spkStop(); eqslStopDownload();
  int files = 0;
  { FsGuard g; if (store) files = masterWipeDir("/", 0); }
  Serial.printf("[shelf] master reset: %d files deleted\n", files);
  nvs_flash_erase();                             // every settings namespace + Wi-Fi
  nvs_flash_init();
  drawWait("Erased. Restarting like new...");
  delay(600); ESP.restart();
}
static const char* KB_ROWS[4] = {"1234567890-","qwertyuiop","asdfghjkl","zxcvbnm.,"};
static const char* KB_SYM[4] = {"!@#$%^&*()","-_=+[]{};:","'\"<>,.?/|","`~\\"};
static void drawKeyboard() {
  p4lcd::Batch batch;   // compose in shadow, present once (no flicker)
  p4lcd::fill(0,0,p4lcd::W,p4lcd::H,BLACK);
  p4lcd::text(24,14,kbTitle.c_str(),F_TITLE,INK,BLACK);
  p4lcd::fill(24,64,976,56,PLATE);
  bool pw = (kbField==1||kbField==3);
  String shown = kbBuf;
  if (pw) { shown = ""; for (size_t i = 0; i < kbBuf.length() && i < 40; i++) shown += '*'; }
  p4lcd::text(36,76,(shown+"_").c_str(),F_TITLE,INK,PLATE,1,950);
  if (pw) { char nb[32]; snprintf(nb, sizeof nb, "%u chars", (unsigned)kbBuf.length());
            p4lcd::text(880,76,nb,F_INFO,DIM,PLATE,1,120); }
  for (int r=0;r<4;r++) {
    const char* rowStr = kbSym ? KB_SYM[r] : KB_ROWS[r];
    int n=strlen(rowStr);
    for (int i=0;i<n;i++) {
      char c=rowStr[i]; if (!kbSym && kbShift && c>='a' && c<='z') c-=32;
      Btn b={24+i*92+(r==3?46:0),140+r*78,84,68};
      char lab[2]={c,0}; p4lcd::button(b,lab,F_BTN,FACE,INK,EDGE);
    }
  }
  p4lcd::button({24,452,120,64},"Shift",F_BTN,kbShift?ACCENT:FACE,kbShift?BLACK:INK,EDGE);
  p4lcd::button({156,452,120,64},kbSym?"ABC":"Sym !#",F_BTN,kbSym?ACCENT:FACE,kbSym?BLACK:INK,EDGE);
  p4lcd::button({288,452,268,64},"Space",F_BTN,FACE,INK,EDGE);
  p4lcd::button({566,452,150,64},"Del",F_BTN,FACE,INK,EDGE);
  p4lcd::button({732,452,130,64},"OK",F_BTN,ACCENT,BLACK,EDGE);
  p4lcd::button({878,452,122,64},"Cancel",F_BTN,FACE,INK,EDGE);
}
static int kbHit(int x,int y) {  // char, or -2 shift -4 del -5 ok -6 cancel -7 symbols
  for (int r=0;r<4;r++){ const char* rowStr = kbSym ? KB_SYM[r] : KB_ROWS[r]; int n=strlen(rowStr);
    for (int i=0;i<n;i++){ Btn b={24+i*92+(r==3?46:0),140+r*78,84,68};
      if (p4lcd::inBtn(b,x,y)){ char c=rowStr[i]; if(!kbSym&&kbShift&&c>='a'&&c<='z')c-=32; return c; } } }
  if (p4lcd::inBtn({24,452,120,64},x,y)) return -2;
  if (p4lcd::inBtn({156,452,120,64},x,y)) return -7;
  if (p4lcd::inBtn({288,452,268,64},x,y)) return ' ';
  if (p4lcd::inBtn({566,452,150,64},x,y)) return -4;
  if (p4lcd::inBtn({732,452,130,64},x,y)) return -5;
  if (p4lcd::inBtn({878,452,122,64},x,y)) return -6;
  return -1;
}
// photo frame state
static std::vector<String> frameFiles; static MjpegPlayer frameVid;
static bool frameIsVideo=false; static uint32_t frameNextAt=0; static uint32_t frameFrameMs=100;
static void frameScanDir(const String& dir,int depth,bool photosOnly=false){
  std::vector<DirEnt> v; listDir(dir,v,3000);
  for(auto& e:v){ if(e.name.startsWith("."))continue; String p=dir+"/"+e.name;
    if(e.dir && dir=="/Pictures" && e.name.equalsIgnoreCase("eQSL")) continue;   // cards live on the eQSL shelf, never in a photo show
    if(e.dir){ if(depth<2) frameScanDir(p,depth+1,photosOnly); }
    else { String e2=e.name; e2.toLowerCase();
      if(e2.endsWith(".jpg")||e2.endsWith(".jpeg")||e2.endsWith(".png")||
         (!photosOnly&&(e2.endsWith(".mjpeg")||e2.endsWith(".mjpg")||e2.endsWith(".avi"))))
        frameFiles.push_back(p); } }
}
static bool drawPngTile(const uint8_t* png, size_t len, int dx, int dy, int scale, bool fit = false);
static bool frameShowPhotoFile(const String& path){
  String e=path; e.toLowerCase();
  if(!e.endsWith(".png")) return frameShowJpegFile(path);
  FsGuard g; File f=store->open(path,"r"); if(!f) return false;
  size_t n=f.size(); if(!n||n>8*1024*1024){f.close();Serial.printf("[frame] png too big %s %u\n",path.c_str(),(unsigned)n);return false;}
  uint8_t* b=(uint8_t*)heap_caps_malloc(n,MALLOC_CAP_SPIRAM); if(!b){f.close();return false;}
  size_t got=f.read(b,n); f.close();
  { std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock()); p4lcd::fill(0,0,p4lcd::W,p4lcd::H,0); }
  bool ok=got==n && drawPngTile(b,n,0,0,1,true);   // scale to fit whole card, letterboxed (was fixed 2x at origin: cropped right/bottom)
  free(b); Serial.printf("[frame] png %s %s\n",path.c_str(),ok?"ok":"FAIL (needs 8-bit <=1024px)");
  return ok;
}
// Photos the P4 cannot decode (web shrink used to make AVIF; fixed to JPEG
// in the www app 3.6.43). Counted so Photo Slide/Photos can say why a
// Pictures folder that looks full on the web page shows nothing here.
static int unsupportedPhotoCount() {
  FsGuard g; int n = 0;
  std::vector<String> dirs = {"/Pictures"};
  for (size_t d = 0; d < dirs.size() && d < 40; d++) {
    std::vector<DirEnt> v; listDir(dirs[d], v, 3000);
    for (auto& e : v) { if (e.name.startsWith(".")) continue;
      if (e.dir && dirs[d] == "/Pictures" && e.name.equalsIgnoreCase("eQSL")) continue;   // cards counted on their own shelf
      if (e.dir) { if (dirs.size() < 40) dirs.push_back(dirs[d] + "/" + e.name); }
      else { String e2 = e.name; e2.toLowerCase();
        if (e2.endsWith(".avif") || e2.endsWith(".webp") || e2.endsWith(".heic") || e2.endsWith(".heif")) n++; } }
  }
  return n;
}
static void frameNext() {
  frameVid.close(); frameIsVideo=false;
  if (frameFiles.empty()) { frameOpen=false;
    if (setOpen) drawSettings(); else if (appsOpen) drawLauncher();
    else { std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock()); p4lcd::mirrorOn=true; drawMain(); }
    return; }
  String p = frameFiles[esp_random()%frameFiles.size()];
  String e=p; e.toLowerCase();
  Serial.printf("[frame] %s\n",p.c_str());
  if (e.endsWith(".jpg")||e.endsWith(".jpeg")||e.endsWith(".png")) {
    if (!frameShowPhotoFile(p)) { frameNextAt=millis()+500; return; }
    frameNextAt=millis()+6000;
  } else {
    if (!frameVid.open(p) || !frameVid.nextFrame()) { frameNextAt=millis()+500; return; }
    frameIsVideo=true; frameFrameMs = e.indexOf(".15fps.") >= 0 ? 66 : 100; frameNextAt=millis()+frameFrameMs;
    String side=p.substring(0,p.lastIndexOf('.'))+".mp3";
    if (store->exists(side)) spkPlayList({side},0,false);   // sidecar audio
  }
}
// eqslOnly: eQSL cards only, from the eQSL shelf. Otherwise photographs
// only (JPG/PNG from Pictures - no cards, no videos/sidecar audio, so music
// keeps playing under it). Photo Frame used to mix in /Videos MJPEGs;
// Wayne: "went to photo frame and it played a video. hmm." Videos live in
// the Videos app only. photosOnly kept for the front-page Photo Slide.
static void frameStart(bool eqslOnly = false, bool photosOnly = false) {
  (void)photosOnly;
  frameFiles.clear(); FsGuard g;
  if (eqslOnly) frameScanDir("/eQSL",0,true);
  else frameScanDir("/Pictures",0,true);
  int unsup = frameFiles.empty() && !eqslOnly ? unsupportedPhotoCount() : 0;
  Serial.printf("[frame] %u files (%d AVIF/WebP/HEIC not displayable)\n",(unsigned)frameFiles.size(),unsup);
  if (frameFiles.empty()) { if (setOpen) drawSettings(); else if (appsOpen) drawLauncher();
    else { std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock()); p4lcd::mirrorOn=true; drawMain(); }
    std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock());
    String msg = eqslOnly ? "No eQSL cards yet - download them in Settings, Accounts."
                       : unsup ? String(unsup) + " AVIF/WebP/HEIC photo(s) cannot display here - convert in web page: Pictures, Shrink."
                       : "No JPG/PNG photos in Pictures yet.";
    // Banner sits in a strip reserved on each screen, never over its buttons:
    // Apps: between the tile grid (ends 466) and Close (534); Settings: right
    // of Back/Close; main: over the music title, clear of the music buttons.
    int bx = setOpen ? 240 : appsOpen ? 24 : 30;
    int by = appsOpen ? 478 : setOpen ? 524 : PY + 10;
    int bw = setOpen ? 760 : appsOpen ? 976 : 964;
    int bh = appsOpen ? 48 : setOpen ? 56 : 40;
    p4lcd::fill(bx,by,bw,bh,WARN);
    p4lcd::text(bx+12,by+(bh-24)/2,msg.c_str(),F_INFO,BLACK,WARN,1,bw-24); return; }
  frameOpen=true; { std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock()); p4lcd::mirrorOn=false; }
  frameNext();
}

// ---- books: Gutenberg reader + LibriVox play/resume (download via /books web page)
static bool booksOpen=false, readerOpen=false;
static bool bookResults=false; static int bookSearchKind=0; static String bookQuery;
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
  p4lcd::Batch batch;
  p4lcd::fill(0,0,p4lcd::W,p4lcd::H,BLACK);
  p4lcd::text(24,14,"Books",F_TITLE,INK,BLACK);
  p4lcd::button({300,10,330,56},"Search LibriVox",F_BTN,ACCENT,BLACK,EDGE);
  p4lcd::button({646,10,354,56},"Search Gutenberg",F_BTN,FACE,INK,EDGE);
  p4lcd::text(24,72,booksStatus().c_str(),F_INFO,DIM,BLACK,1,980);
  if (bookResults) {
    int n = booksSearchCount();
    if (n < 0) p4lcd::text(24,120,("Searching " + String(bookSearchKind ? "Gutenberg" : "LibriVox") + " for " + bookQuery + "...").c_str(),F_INFO,WARN,BLACK,1,980);
    else if (!n) p4lcd::text(24,120,"No results. Try a shorter title (LibriVox matches title start).",F_INFO,WARN,BLACK,1,980);
    for (int i = 0; i < n && i < 6; i++) {
      String id, title, author, extra;
      if (!booksSearchResult(i, id, title, author, extra)) break;
      Btn b = {24, 108 + i * 68, 816, 60};  // 816: clear of Close
      p4lcd::button(b, (title + " - " + author + " (" + extra + ")  [tap: download]").c_str(), F_BTN, FACE, INK, EDGE);
    }
    p4lcd::button({24,516,260,64},"My books",F_BTN,FACE,INK,EDGE);
  } else {
    if (bookPaths.empty()) p4lcd::text(24,120,"No books yet - search above, or use /books in a browser.",F_INFO,WARN,BLACK,1,980);
    for (size_t i = 0; i < bookPaths.size() && i < 6; i++) {
      Btn b = {24, 108 + (int)i * 68, 816, 60};
      String name = bookPaths[i].substring(bookPaths[i].lastIndexOf('/') + 1);
      p4lcd::button(b, ((bookIsLv[i] ? "[audio] " : "[read] ") + name).c_str(), F_BTN, FACE, INK, EDGE);
    }
  }
  p4lcd::button(bClose,"Close",F_BTN,FACE,INK,EDGE);
}
static const Btn rbPrev={24,516,180,64}, rbNext={220,516,180,64}, rbRead={416,516,236,64}, rbStart={668,516,140,64}, rbClose={824,516,176,64};
static String readerMsg;              // banner in the reserved strip, never over text/buttons
static uint32_t readerNextOff = 0;    // byte offset just past the page shown
static std::vector<uint32_t> readerHistory;
// Wrap by measured pixel width (the old 64-char rule clipped long lines
// and left short ones ragged), reflowing the book's hard line breaks:
// single newline = space, blank line = paragraph break.
struct ReaderLine { String text; uint32_t endOff; };   // endOff: chunk offset past this line
static std::vector<ReaderLine> readerWrap(const String& chunk, int maxW) {
  std::vector<ReaderLine> out;
  String line; uint32_t lineEnd = 0;
  auto flush = [&]() {
    if (line.length()) { out.push_back({line, lineEnd}); line = ""; }
  };
  size_t i = 0;
  while (i < chunk.length()) {
    char c = chunk[i];
    if (c == '\n' || c == '\r') {
      int nl = 0;
      while (i < chunk.length() && (chunk[i] == '\n' || chunk[i] == '\r' || chunk[i] == ' ' || chunk[i] == '\t')) {
        if (chunk[i] == '\n') nl++;
        i++;
      }
      if (nl >= 2) { flush(); out.push_back({"", (uint32_t)i}); }
      continue;
    }
    if (c == ' ' || c == '\t' || (uint8_t)c < 32) { i++; continue; }
    size_t j = i;
    while (j < chunk.length() && chunk[j] != ' ' && chunk[j] != '\t' &&
           chunk[j] != '\n' && chunk[j] != '\r' && (uint8_t)chunk[j] >= 32) j++;
    String word = chunk.substring(i, j);
    // A single word wider than the screen: split it by characters.
    while (p4lcd::textW(word.c_str(), F_INFO) > maxW && word.length() > 1) {
      int fit = (int)word.length() - 1;
      while (fit > 1 && p4lcd::textW(word.substring(0, fit).c_str(), F_INFO) > maxW) fit--;
      flush();
      out.push_back({word.substring(0, fit), (uint32_t)(i + fit)});
      i += fit; word = chunk.substring(i, j);
    }
    String cand = line.length() ? line + " " + word : word;
    if (line.length() && p4lcd::textW(cand.c_str(), F_INFO) > maxW) {
      flush();
      line = word;
    } else line = cand;
    lineEnd = (uint32_t)j;
    i = j;
    if (out.size() > 40) break;
  }
  flush();
  return out;
}
// ---- Read aloud (2026-12-24): reads the page shown, highlights the piece being spoken, turns pages by
// itself, and remembers where it got to in each book (Stop / Continue / Restart).
struct RaChunk { uint32_t s, e; };            // byte range in the book of one spoken piece
static std::vector<RaChunk> raChunks;          // the pieces queued for the page being read
static bool raOn = false;                      // reading aloud now
static int raShown = -2;                       // piece highlighted at the last draw
static uint32_t raEndsSeen = 0, raStartedAt = 0, raStartArmAt = 0;
static uint32_t raPos = UINT32_MAX;            // where reading aloud got to in this book (UINT32_MAX: nowhere yet)
static int raCur() { if (!raOn) return -1; int i = spkListIndex(); return i >= 0 && i < (int)raChunks.size() ? i : -1; }
static void drawReader() {
  String chunk = readerChunk(readerOff, 6000);
  auto lines = readerWrap(chunk, 976);
  p4lcd::Batch batch;
  p4lcd::fill(0,0,p4lcd::W,p4lcd::H,BLACK);
  String name = readerFile.substring(readerFile.lastIndexOf('/') + 1);
  p4lcd::text(24,10,name.c_str(),F_BTN,ACCENT,BLACK,1,700);
  p4lcd::text(1000 - p4lcd::textW(("@"+String(readerOff)).c_str(),F_INFO),12,("@" + String(readerOff)).c_str(),F_INFO,DIM,BLACK);
  const int LINES = 15;   // y 52..457; banner strip 464..508; buttons 516..
  int shown = 0;
  readerNextOff = readerOff + chunk.length();
  int cur = raCur(); raShown = cur;
  uint32_t hs = cur >= 0 ? raChunks[cur].s : 0, he = cur >= 0 ? raChunks[cur].e : 0, prevEnd = 0;
  for (auto& l : lines) {
    if (shown >= LINES) { readerNextOff = readerOff + l.endOff - (uint32_t)l.text.length(); break; }
    uint32_t ls = readerOff + prevEnd, le = readerOff + l.endOff; prevEnd = l.endOff;
    bool hl = cur >= 0 && l.text.length() && ls < he && le > hs;   // a line of the piece being spoken
    if (hl) p4lcd::fill(8, 52 + shown * 27 + 2, 8, 22, ACCENT);
    if (l.text.length()) p4lcd::text(24, 52 + shown * 27, l.text.c_str(), F_INFO, hl ? ACCENT : INK, BLACK, 1, 976);
    shown++;
    readerNextOff = readerOff + l.endOff;
  }
  if (chunk.isEmpty())
    p4lcd::text(24, 100, "(end of book, or the file could not be opened)", F_INFO, WARN, BLACK, 1, 976);
  if (readerMsg.length()) {
    p4lcd::fill(24, 464, 976, 44, WARN, false);
    p4lcd::text(36, 472, readerMsg.c_str(), F_INFO, BLACK, WARN, 1, 952);
    p4lcd::flush(24, 464, 976, 44);
  }
  p4lcd::button(rbPrev,"Prev page",F_BTN,FACE,INK,EDGE);
  p4lcd::button(rbNext,"Next page",F_BTN,FACE,INK,EDGE);
  bool canContinue = raPos != UINT32_MAX && raPos >= readerOff && raPos < readerNextOff;
  p4lcd::button(rbRead, raOn ? "Stop reading" : canContinue ? "Continue" : "Read aloud", F_BTN, raOn ? ACCENT : FACE, raOn ? BLACK : INK, EDGE);
  p4lcd::button(rbStart, raStartArmAt ? "Sure?" : "Restart", F_BTN, raStartArmAt ? WARN : FACE, raStartArmAt ? BLACK : INK, EDGE);
  p4lcd::button(rbClose,"Close",F_BTN,FACE,INK,EDGE);
}
// Each book keeps its own page and read-aloud spot (NVS keys <= 15 chars: 'o'/'a' + 8 hex of a hash of
// the path); "file"/"off" stay for the last book, as before.
static String readerKey(char kind) {
  uint32_t h = 2166136261u; for (size_t i = 0; i < readerFile.length(); i++) { h ^= (uint8_t)readerFile[i]; h *= 16777619u; }
  char k[12]; snprintf(k, sizeof k, "%c%08x", kind, (unsigned)h); return k;
}
static void readerSave() { Preferences pr; if (pr.begin("reader",false)) { pr.putString("file",readerFile); pr.putUInt("off",readerOff);
  pr.putUInt(readerKey('o').c_str(), readerOff); pr.putUInt(readerKey('a').c_str(), raPos); pr.end(); } }
static void readerLoad() {
  readerOff = 0; raPos = UINT32_MAX;
  Preferences pr; if (!pr.begin("reader", true)) return;
  String ko = readerKey('o'), ka = readerKey('a');
  if (pr.isKey(ko.c_str())) readerOff = pr.getUInt(ko.c_str(), 0);
  else if (pr.getString("file","") == readerFile) readerOff = pr.getUInt("off",0);
  if (pr.isKey(ka.c_str())) raPos = pr.getUInt(ka.c_str(), UINT32_MAX);
  pr.end();
}
static String raAccent() { String v = "en"; Preferences pr; if (pr.begin("shelfui", true)) { v = pr.getString("ttsacc", "en"); pr.end(); } return v; }
// Speak the page shown from byte 'from': pieces of up to ~170 spoken characters (the TTS limit is 200),
// cut after a sentence where there is one, else at a space. Google Translate's public translate_tts
// endpoint returns MP3; tl picks the accent (en, en-GB, en-AU, en-IN). It has no speed control.
static bool raStart(uint32_t from) {
  if (from < readerOff || from >= readerNextOff) from = readerOff;
  String raw = readerChunk(from, (int)(readerNextOff - from));
  raChunks.clear(); std::vector<String> urls;
  String tl = raAccent();
  const char* hex = "0123456789ABCDEF";
  size_t i = 0;
  while (i < raw.length() && urls.size() < 40) {
    String clean; bool lastSpace = true; size_t j = i, cutRaw = 0, cutClean = 0, spRaw = 0, spClean = 0;
    while (j < raw.length() && clean.length() < 170) {
      char c = raw[j++];
      if (c == '_' || c == '*' || c == '#') continue;
      if ((uint8_t)c < 32 || c == '\t') c = ' ';
      if (c == ' ' && lastSpace) continue;
      clean += c; lastSpace = c == ' ';
      if (c == ' ') {
        spRaw = j; spClean = clean.length();
        if (clean.length() >= 2 && strchr(".!?", clean[clean.length() - 2])) { cutRaw = j; cutClean = clean.length(); }
      }
    }
    if (j < raw.length()) {                      // more on this page: cut at a good place
      if (cutRaw && cutClean >= 60) { j = cutRaw; clean.remove(cutClean); }
      else if (spRaw) { j = spRaw; clean.remove(spClean); }
    }
    clean.trim();
    if (clean.length()) {
      String enc;
      for (size_t k = 0; k < clean.length(); k++) {
        uint8_t c = clean[k];
        if (isalnum(c) || c == '.' || c == ',' || c == '\'' || c == '-' || c == '!' || c == '?') enc += (char)c;
        else { enc += '%'; enc += hex[c >> 4]; enc += hex[c & 15]; }
      }
      urls.push_back("https://translate.googleapis.com/translate_tts?ie=UTF-8&client=tw-ob&tl=" + tl + "&q=" + enc);
      raChunks.push_back({from + (uint32_t)i, from + (uint32_t)j});
    }
    i = j;
  }
  if (urls.empty()) return false;
  spkPlayUrls(urls, "Read aloud");
  raOn = true; raEndsSeen = spkListEnds(); raStartedAt = millis() | 1;
  raPos = raChunks[0].s; readerSave();
  return true;
}
static void raStop(const char* msg) {           // remember the piece being spoken, stop the speech
  int cur = raCur(); if (cur >= 0) raPos = raChunks[cur].s;
  bool was = raOn; raOn = false; raStartedAt = 0;
  if (was && spkActive() && spkTitle() == "Read aloud") spkStop();
  if (was) readerSave();
  if (msg) readerMsg = msg;
}
static bool raResumeAfter = false;               // page turned by hand while reading: carry on reading there
static void raTick() {                           // loop: highlight, turn pages, notice a stop from elsewhere
  if (!raOn) return;
  if (spkListEnds() != raEndsSeen) {             // the page has been read
    raEndsSeen = spkListEnds(); raOn = false;
    if (!readerOpen) { readerSave(); return; }
    if (readerNextOff > readerOff) {
      readerHistory.push_back(readerOff); readerOff = readerNextOff;
      drawReader();                              // lays out the new page (readerNextOff)
      if (!raStart(readerOff)) { raPos = UINT32_MAX; readerMsg = "End of the book."; readerSave(); }
    } else { raPos = UINT32_MAX; readerMsg = "End of the book."; readerSave(); }
    drawReader();
    return;
  }
  if (millis() - raStartedAt > 4000 && (!spkActive() || spkTitle() != "Read aloud")) {   // stopped elsewhere
    raOn = false; readerSave(); readerMsg = "Read aloud stopped - tap Continue to carry on.";
    if (readerOpen) drawReader();
    return;
  }
  int cur = raCur();
  if (cur >= 0 && cur != raShown) { raPos = raChunks[cur].s; if (readerOpen) drawReader(); }
}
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


// ---- app launcher: icon grid sub-screen (Books/Music/Photos/Videos/Movies/WebSDR/SWL/...)
struct AppTile { const char* label; const char* sub; uint16_t color; int icon; int act; };
// act: 0-16 existing apps, 100-104 HamKind, 105 Morse trainer, 106 Logbook, 200+menu submenu
static const AppTile MENU_TOP[] = {
  {"Media", "Music/books/photos", 0xF81F, 0, 201}, {"Radio", "SWL + stations", 0xFFE0, 6, 205},
  {"Ham Tools", "Ham apps", 0x07E8, 5, 202},
  {"Daily", "Weather/news/comic", 0xFD20, 14, 203}, {"Games", "31 games, 2 pages", 0xFD20, 60, 204},
  {"Settings", "Wi-Fi/theme", 0x8C71, 10, 10}, {"Voice", "Mic / clap", 0x07FF, 11, 11},
};
static const AppTile MENU_RADIO[] = {
  {"Radio", "Internet stations", 0xFFE0, 6, 6}, {"SWL", "Shortwave", 0x07E8, 5, 17},
  {"SDR", "Kiwi + Digi", 0x07FF, 5, 5}, {"Local Stations", "FM reference", 0xFD20, 6, 18},
};
static const AppTile MENU_GAMES[] = {
  {"Snake", "Eat and grow", 0x07E8, 30, 300}, {"Breakout", "Brick wall", 0xF800, 31, 301},
  {"2048", "Slide and merge", 0xFFE0, 32, 302}, {"Minesweeper", "Dig / flag", 0xC618, 33, 303},
  {"Memory Pairs", "Match 12 pairs", 0xF81F, 34, 304}, {"Callsign Copy", "Morse copy", 0x07FF, 35, 305},
  {"Maze Muncher", "Pellets + ghosts", 0xFFE0, 36, 306}, {"Asteroids", "Blast the rocks", 0xC618, 37, 307},
  {"Deep Delve", "Dungeon crawl", 0x8B45, 38, 308}, {"Invaders", "Defend the base", 0x07E0, 39, 309},
  {"Pong", "Beat the AI", 0xFFFF, 40, 310}, {"Simon Says", "Tone memory", 0xF81F, 41, 311},
  {"Falling Blocks", "Stack + clear", 0x07FF, 42, 312}, {"Frog Hop", "Cross traffic", 0x07E0, 43, 313},
  {"Missile Cmd", "Save the cities", 0xFD20, 44, 314}, {"Blackjack", "Hit or stand", 0xF800, 45, 315},
  {"Lunar Lander", "Touch down soft", 0xC618, 46, 316}, {"Lights Out", "All dark wins", 0xFFE0, 47, 317},
  {"Connect Four", "Four in a row", 0xF800, 48, 318}, {"Whack-a-Pig", "45 second frenzy", 0xF81F, 49, 319},
  {"Centipede", "Shoot the bug", 0x07E0, 50, 320}, {"Star Defender", "Diving foes", 0xF81F, 51, 321},
  {"Sokoban", "Push the crates", 0xFD20, 52, 322}, {"Reversi", "Flip the discs", 0x07E0, 53, 323},
  {"Tic-Tac-Toe", "Unbeatable AI", 0x07FF, 54, 324}, {"Dice Yahtzee", "13 rounds", 0xFFFF, 55, 325},
  {"Hangman", "Ham words", 0xC618, 56, 326}, {"Flappy", "Mind the pipes", 0xFFE0, 57, 327},
  {"Bomber", "Blast the arena", 0xFD20, 58, 328}, {"Doodle Hop", "Climb forever", 0xF81F, 59, 329},
  {"Pig Hop", "Fly the river", 0xFDB8, 61, 330},
};
static int gamesPage = 0;   // Games submenu paging: 20 tiles/page, Close returns to same page
static const int GAMES_PER_PAGE = 20;
static const AppTile MENU_MEDIA[] = {
  {"Music", "Songs", 0xF81F, 0, 0}, {"Books", "Audiobooks", 0xFD20, 1, 1},
  {"Photos", "Pictures", 0x07FF, 2, 2}, {"Videos", "MJPEG", 0x2FE8, 3, 3},
  {"Movies", "Videos lib", 0xF800, 4, 4}, {"Photo Frame", "Random show", 0xA2FF, 8, 8},
  {"Visualizer", "Audio viz", 0x5D7F, 9, 9},
};
static const AppTile MENU_HAM[] = {
  {"eQSL", "Cards frame", 0xC618, 7, 7}, {"Ham Clock", "Propagation", 0xFD20, 14, 100},
  {"DX Spots", "DX cluster", 0x2FE8, 5, 101}, {"POTA/SOTA", "Activators", 0x07E8, 5, 102},
  {"APRS", "Nearby stations", 0xFFE0, 5, 103}, {"Satellite", "ISS + freqs", 0x07FF, 5, 104},
  {"Morse Trainer", "Koch / key", 0xF81F, 15, 105}, {"Logbook", "ADIF on card", 0xFD20, 1, 106},
};
static const AppTile MENU_DAILY[] = {
  {"Weather", "NOAA + radar", 0x2D7F, 12, 12}, {"News", "AP headlines", 0xFFE0, 13, 13},
  {"History", "On this day", 0xFD20, 14, 14}, {"Joke", "of the Day", 0xC618, 15, 15},
  {"Comic", "Sunday cartoon", 0xFD20, 16, 16},
};
static const AppTile* menuTiles(int menu, int* n) {
  switch (menu) {
    case 1: *n = sizeof(MENU_MEDIA) / sizeof(AppTile); return MENU_MEDIA;
    case 2: *n = sizeof(MENU_HAM) / sizeof(AppTile); return MENU_HAM;
    case 3: *n = sizeof(MENU_DAILY) / sizeof(AppTile); return MENU_DAILY;
    case 4: *n = sizeof(MENU_GAMES) / sizeof(AppTile); return MENU_GAMES;
    case 5: *n = sizeof(MENU_RADIO) / sizeof(AppTile); return MENU_RADIO;
    default: *n = sizeof(MENU_TOP) / sizeof(AppTile); return MENU_TOP;
  }
}
static const char* menuName(int menu) {
  return menu == 1 ? "Media" : menu == 2 ? "Ham Tools" : menu == 3 ? "Daily" : menu == 4 ? "Games" : menu == 5 ? "Radio" : "Apps";
}
static const int NAPPS = 20;   // most tiles in any menu (touch ID range)
static Btn appTileBtn(int i) { return { 24 + (i % 5) * 196, 56 + (i / 5) * 104, 184, 98 }; }  // 5 cols, grid ends 466: banner strip 478, Close 534
static const Btn appClose = {860, 534, 140, 56};
static void drawAppIcon(int i, int cx, int cy, uint16_t c) {
  using namespace p4lcd;
  switch (i) {
    case 0: discAA(cx - 12, cy + 14, 9, c); lineAA(cx - 3, cy + 12, cx - 3, cy - 20, c, 5); lineAA(cx - 3, cy - 20, cx + 17, cy - 14, c, 5); discAA(cx + 14, cy + 17, 8, c); lineAA(cx + 20, cy + 15, cx + 20, cy - 12, c, 4); break; // music
    case 1: fill(cx - 22, cy - 20, 24, 48, c, false); fill(cx + 2, cy - 20, 24, 48, c, false); fill(cx - 2, cy - 20, 4, 48, BLACK, false); break; // book
    case 2: fill(cx - 26, cy - 19, 60, 44, c, false); discAA(cx - 12, cy - 7, 6, BLACK); lineAA(cx - 24, cy + 17, cx - 3, cy - 2, BLACK, 5); lineAA(cx - 3, cy - 2, cx + 10, cy + 10, BLACK, 5); lineAA(cx + 10, cy + 10, cx + 24, cy - 3, BLACK, 5); break; // photo
    case 3: case 4: ringAA(cx, cy, 23, c, 5); for (int k = 0; k < 22; k++) fill(cx - 7 + k, cy - 12 + k * 14 / 22, 2, 28 - k * 28 / 22, c, false); break; // play
    case 5: lineAA(cx, cy + 22, cx, cy - 17, c, 5); discAA(cx, cy - 20, 4, c); ringAA(cx, cy - 20, 12, c, 4); ringAA(cx, cy - 20, 20, c, 4); lineAA(cx - 14, cy + 22, cx + 14, cy + 22, c, 5); break; // antenna
    case 6: fill(cx - 26, cy - 12, 60, 38, c, false); lineAA(cx - 20, cy - 12, cx + 20, cy - 29, c, 4); discAA(cx - 12, cy + 4, 8, BLACK); fill(cx + 3, cy - 5, 20, 5, BLACK, false); fill(cx + 3, cy + 3, 20, 5, BLACK, false); break; // radio
    case 7: fill(cx - 27, cy - 17, 64, 42, c, false); lineAA(cx - 27, cy - 17, cx, cy + 3, BLACK, 4); lineAA(cx + 27, cy - 17, cx, cy + 3, BLACK, 4); break; // envelope
    case 8: ringAA(cx, cy, 22, c, 5); discAA(cx, cy, 7, c); for (int k = 0; k < 8; k++) { float a = k * 0.785f; lineAA(cx + 12 * cosf(a), cy + 12 * sinf(a), cx + 20 * cosf(a), cy + 20 * sinf(a), c, 4); } break; // frame/sun
    case 9: for (int k = 0; k < 7; k++) { int h = 14 + (k % 3) * 14; fill(cx - 26 + k * 10, cy + 20 - h, 6, h, c, false); } break; // saver bars
    case 10: ringAA(cx, cy, 17, c, 8); discAA(cx, cy, 6, c); for (int k = 0; k < 6; k++) { float a = k * 1.047f; lineAA(cx + 17 * cosf(a), cy + 17 * sinf(a), cx + 26 * cosf(a), cy + 26 * sinf(a), c, 7); } break; // gear
    case 12: discAA(cx - 10, cy - 10, 11, 0xFD20); discAA(cx + 3, cy + 7, 14, c); discAA(cx + 19, cy + 8, 11, c); fill(cx - 10, cy + 7, 44, 14, c, false); break; // weather
    case 13: fill(cx - 24, cy - 19, 46, 44, c, false); fill(cx + 15, cy - 12, 12, 36, c, false); fill(cx - 19, cy - 14, 34, 6, BLACK, false); fill(cx - 19, cy - 3, 34, 4, BLACK, false); fill(cx - 19, cy + 5, 24, 4, BLACK, false); break; // news
    case 14: ringAA(cx, cy, 21, c, 5); lineAA(cx, cy, cx, cy - 14, c, 5); lineAA(cx, cy, cx + 10, cy + 5, c, 5); break; // history clock
    case 15: roundRect(cx - 26, cy - 20, 52, 34, 12, c); fill(cx - 8, cy + 12, 14, 12, c, false); discAA(cx - 13, cy - 3, 4, BLACK); discAA(cx, cy - 3, 4, BLACK); discAA(cx + 13, cy - 3, 4, BLACK); break; // joke speech bubble
    case 16: fill(cx - 28, cy - 20, 56, 40, c, false); lineAA(cx, cy - 20, cx, cy + 20, BLACK, 4); lineAA(cx - 28, cy, cx + 28, cy, BLACK, 4); discAA(cx - 14, cy - 10, 5, BLACK); break; // comic panels
    case 20: fill(cx - 26, cy + 8, 34, 11, c, false); fill(cx + 8, cy - 12, 11, 20, c, false); discAA(cx + 24, cy - 14, 7, 0xF800); break; // snake
    case 21: fill(cx - 26, cy - 24, 24, 11, c, false); fill(cx + 2, cy - 24, 24, 11, c, false); fill(cx - 13, cy - 9, 24, 11, c, false); discAA(cx + 6, cy + 12, 7, c); fill(cx - 22, cy + 22, 44, 8, c, false); break; // breakout
    case 22: roundRect(cx - 26, cy - 26, 24, 24, 5, c); roundRect(cx + 2, cy - 26, 24, 24, 5, c); roundRect(cx - 26, cy + 2, 24, 24, 5, c); roundRect(cx + 2, cy + 2, 24, 24, 5, 0xFFE0); break; // 2048
    case 23: discAA(cx, cy, 15, c); for (int i = 0; i < 8; i++) { float a = i * 0.785f; lineAA(cx + cosf(a) * 15, cy + sinf(a) * 15, cx + cosf(a) * 26, cy + sinf(a) * 26, c, 5); } break; // mine
    case 24: roundRect(cx - 28, cy - 24, 24, 34, 5, c); roundRect(cx + 4, cy - 24, 24, 34, 5, c); text(cx - 22, cy - 14, "A", u8g2_font_helvB18_tf, BLACK, c); text(cx + 10, cy - 14, "A", u8g2_font_helvB18_tf, BLACK, c); break; // pairs
    case 25: fill(cx - 26, cy - 5, 10, 10, c, false); fill(cx - 10, cy - 5, 22, 10, c, false); fill(cx + 18, cy - 5, 10, 10, c, false); fill(cx - 18, cy + 10, 22, 10, c, false); break; // morse
    case 30: lineAA(cx-26,cy+16,cx-6,cy+16,c,10); lineAA(cx-6,cy+16,cx-6,cy-4,c,10); lineAA(cx-6,cy-4,cx+14,cy-4,c,10); discAA(cx+19,cy-4,8,c); discAA(cx+22,cy-7,2,BLACK); lineAA(cx+27,cy-4,cx+33,cy-8,0xF800,3); discAA(cx-24,cy-16,7,0xF800); lineAA(cx-24,cy-23,cx-21,cy-29,0x07E0,3); break; // snake+apple
    case 31: for(int r=0;r<3;r++)for(int k=0;k<4;k++)fill(cx-28+k*15,cy-24+r*11,13,9,(r==0?0xF800:r==1?0xFD20:0xFFE0),false); discAA(cx+8,cy+8,6,0xFFFF); fill(cx-24,cy+20,48,7,c,false); break; // breakout
    case 32: roundRect(cx-27,cy-27,25,25,5,0xFFE0); roundRect(cx+2,cy-27,25,25,5,0xFD20); roundRect(cx-27,cy+2,25,25,5,c); roundRect(cx+2,cy+2,25,25,5,0xF800); text(cx-20,cy-22,"2",F_BTN,BLACK,0xFFE0); text(cx+9,cy-22,"4",F_BTN,BLACK,0xFD20); text(cx-21,cy+7,"8",F_BTN,BLACK,c); break; // 2048
    case 33: discAA(cx-8,cy+4,16,0x2945); for(int i=0;i<8;i++){float a=i*0.785f;lineAA(cx-8+cosf(a)*14,cy+4+sinf(a)*14,cx-8+cosf(a)*23,cy+4+sinf(a)*23,0x2945,5);} discAA(cx-14,cy-3,4,0xFFFF); lineAA(cx+18,cy+22,cx+18,cy-22,0xFFFF,4); fill(cx+18,cy-22,16,11,0xF800,false); break; // mine+flag
    case 34: roundRect(cx-28,cy-24,24,36,5,c); roundRect(cx+4,cy-24,24,36,5,0xFFE0); text(cx-21,cy-15,"?",F_TITLE,BLACK,c); discAA(cx+16,cy-6,7,0xF800); lineAA(cx+16,cy+1,cx+16,cy+8,0xF800,4); break; // memory cards
    case 35: fill(cx-28,cy+18,56,7,0x8B45,false); lineAA(cx-18,cy+18,cx+12,cy+2,c,6); discAA(cx+17,cy,9,0x2945); discAA(cx-20,cy-18,5,c); fill(cx-10,cy-23,20,9,c,false); discAA(cx+16,cy-18,5,c); break; // morse key
    case 36: discWedge(cx-8,cy,21,1,0,0.855f,0xFFE0); discAA(cx+22,cy,4,0xFFFF); discAA(cx+33,cy,4,0xFFFF); break; // muncher: hard-edged plain yellow sector (3.6.75, no AA outline) + pellets
    case 37: lineAA(cx,cy-24,cx-13,cy+16,0xFFFF,4); lineAA(cx,cy-24,cx+13,cy+16,0xFFFF,4); lineAA(cx-8,cy+6,cx+8,cy+6,0xFFFF,4); lineAA(cx,cy+16,cx,cy+26,0xFD20,6); lineAA(cx-34,cy-18,cx-24,cy-26,c,3); lineAA(cx-24,cy-26,cx-14,cy-16,c,3); lineAA(cx-14,cy-16,cx-20,cy-5,c,3); lineAA(cx-20,cy-5,cx-32,cy-8,c,3); lineAA(cx-32,cy-8,cx-34,cy-18,c,3); lineAA(cx+17,cy+10,cx+27,cy+5,c,3); lineAA(cx+27,cy+5,cx+34,cy+15,c,3); lineAA(cx+34,cy+15,cx+24,cy+23,c,3); lineAA(cx+24,cy+23,cx+16,cy+18,c,3); lineAA(cx+16,cy+18,cx+17,cy+10,c,3); break; // asteroids ship+jagged rocks
    case 38: fill(cx-20,cy-24,40,50,0x8B45,false); discAA(cx,cy-24,20,0x8B45); fill(cx-13,cy-17,26,43,BLACK,false); discAA(cx,cy-17,13,BLACK); discAA(cx+8,cy+6,3,0xFFE0); lineAA(cx+26,cy+22,cx+26,cy-2,0x8B45,5); discAA(cx+26,cy-10,8,0xFD20); discAA(cx+26,cy-12,4,0xFFE0); break; // delve door+torch
    case 39: fill(cx-20,cy-20,10,8,c,false); fill(cx+10,cy-20,10,8,c,false); fill(cx-26,cy-10,52,10,c,false); fill(cx-20,cy,40,9,c,false); fill(cx-26,cy+11,14,9,c,false); fill(cx+12,cy+11,14,9,c,false); fill(cx-14,cy-7,8,6,BLACK,false); fill(cx+6,cy-7,8,6,BLACK,false); break; // invader alien
    case 40: fill(cx-30,cy-16,7,34,0xFFFF,false); fill(cx+23,cy-16,7,34,0xFFFF,false); discAA(cx+4,cy-4,6,c); for(int k=0;k<5;k++)fill(cx-2,cy-26+k*13,4,7,0x8410,false); break; // pong
    case 41: fill(cx-26,cy-26,24,24,0x07E0,false); fill(cx+2,cy-26,24,24,0xF800,false); fill(cx-26,cy+2,24,24,0xFFE0,false); fill(cx+2,cy+2,24,24,0x001F,false); discAA(cx,cy,7,0xFFFF); break; // simon pads
    case 42: fill(cx-24,cy-24,15,15,0x07FF,false); fill(cx-8,cy-24,15,15,0x07FF,false); fill(cx-8,cy-8,15,15,0x07FF,false); fill(cx+8,cy-8,15,15,0xF81F,false); fill(cx-24,cy+10,15,15,0xFFE0,false); fill(cx-8,cy+10,15,15,0x07E0,false); fill(cx+8,cy+10,15,15,0xF800,false); break; // falling blocks
    case 43: discAA(cx,cy+6,20,0x07E0); discAA(cx-12,cy-14,8,0x07E0); discAA(cx+12,cy-14,8,0x07E0); discAA(cx-12,cy-15,4,0xFFFF); discAA(cx+12,cy-15,4,0xFFFF); discAA(cx-12,cy-15,2,BLACK); discAA(cx+12,cy-15,2,BLACK); lineAA(cx-10,cy+10,cx+10,cy+10,BLACK,4); discAA(cx-18,cy+12,5,0xF81F); discAA(cx+18,cy+12,5,0xF81F); break; // frog
    case 44: fill(cx-28,cy+12,14,14,c,false); fill(cx-11,cy+4,14,22,c,false); fill(cx+6,cy+12,14,14,c,false); lineAA(cx-24,cy-24,cx+8,cy+2,0xFFFF,4); discAA(cx+13,cy+5,10,0xFD20); discAA(cx+13,cy+5,5,0xFFE0); lineAA(cx+24,cy-22,cx+2,cy-2,0xF800,3); break; // missile cmd
    case 45: roundRect(cx-28,cy-24,26,38,5,0xFFFF); roundRect(cx+2,cy-24,26,38,5,0xFFFF); text(cx-23,cy-20,"A",F_BTN,0xF800,0xFFFF); text(cx+7,cy-20,"K",F_BTN,BLACK,0xFFFF); discAA(cx-15,cy+4,5,0xF800); break; // blackjack
    case 46: fill(cx-13,cy-24,26,24,0xC618,false); discAA(cx,cy-24,13,0xC618); fill(cx-6,cy-18,12,10,0x07FF,false); lineAA(cx-13,cy-2,cx-24,cy+16,0xC618,5); lineAA(cx+13,cy-2,cx+24,cy+16,0xC618,5); fill(cx-30,cy+16,14,5,0xC618,false); fill(cx+16,cy+16,14,5,0xC618,false); lineAA(cx,cy,cx,cy+14,0xFD20,7); fill(cx-34,cy+24,68,5,0x8410,false); break; // lander
    case 47: for(int r=0;r<3;r++)for(int k=0;k<3;k++)roundRect(cx-27+k*19,cy-27+r*19,16,16,4,((r*3+k)%2)?0xFFE0:0x2945); break; // lights out
    case 48: fill(cx-28,cy-26,56,50,0x001F,false); for(int r=0;r<3;r++)for(int k=0;k<4;k++)discAA(cx-19+k*13,cy-16+r*15,5,(r+k)%3==0?0xF800:(r+k)%3==1?0xFFE0:0x2945); break; // connect four
    case 49: discAA(cx-16,cy-16,8,0xF81F); discAA(cx+16,cy-16,8,0xF81F); discAA(cx,cy,23,0xFDB8); discAA(cx-9,cy-8,3,BLACK); discAA(cx+9,cy-8,3,BLACK); roundRect(cx-11,cy+1,22,14,7,0xF81F); discAA(cx-5,cy+8,2.5f,BLACK); discAA(cx+5,cy+8,2.5f,BLACK); lineAA(cx+20,cy-26,cx+30,cy-12,0x8B45,6); fill(cx+22,cy-30,16,10,0xF800,false); break; // whack-a-pig
    case 50: for(int k=0;k<5;k++)discAA(cx-24+k*12,cy-10+(k%2)*8,8,0x07E0); discAA(cx+28,cy-12,3,BLACK); fill(cx-24,cy+12,20,7,0xF800,false); fill(cx-17,cy+19,6,9,0xFFFF,false); fill(cx+8,cy+14,18,7,0xF81F,false); fill(cx+14,cy+21,6,8,0xFFFF,false); break; // centipede
    case 51: lineAA(cx,cy+4,cx-20,cy+24,c,7); lineAA(cx,cy+4,cx+20,cy+24,c,7); lineAA(cx,cy-16,cx,cy+16,0xFFFF,9); discAA(cx,cy-20,6,0xF800); lineAA(cx-24,cy-24,cx-14,cy-12,0xFFE0,4); lineAA(cx+24,cy-24,cx+14,cy-12,0xFFE0,4); break; // star defender
    case 52: fill(cx-22,cy-20,40,40,0xFD20,false); lineAA(cx-22,cy-20,cx+18,cy+20,0x8B45,5); lineAA(cx+18,cy-20,cx-22,cy+20,0x8B45,5); lineAA(cx+14,cy+24,cx+30,cy+24,0x07E0,6); lineAA(cx+24,cy+17,cx+31,cy+24,0x07E0,6); lineAA(cx+24,cy+31,cx+31,cy+24,0x07E0,6); break; // sokoban crate
    case 53: fill(cx-28,cy-28,56,56,0x07E0,false); lineAA(cx,cy-28,cx,cy+28,BLACK,3); lineAA(cx-28,cy,cx+28,cy,BLACK,3); discAA(cx-14,cy-14,10,BLACK); discAA(cx+14,cy-14,10,0xFFFF); discAA(cx-14,cy+14,10,0xFFFF); discAA(cx+14,cy+14,10,BLACK); break; // reversi
    case 54: lineAA(cx-10,cy-27,cx-10,cy+27,c,5); lineAA(cx+10,cy-27,cx+10,cy+27,c,5); lineAA(cx-27,cy-10,cx+27,cy-10,c,5); lineAA(cx-27,cy+10,cx+27,cy+10,c,5); lineAA(cx-24,cy-24,cx-14,cy-14,0xF800,5); lineAA(cx-14,cy-24,cx-24,cy-14,0xF800,5); ringAA(cx+20,cy+20,7,0x07FF,5); break; // tic-tac-toe
    case 55: roundRect(cx-30,cy-22,28,28,6,0xFFFF); roundRect(cx+4,cy-6,28,28,6,0xFFFF); discAA(cx-23,cy-15,3.5f,BLACK); discAA(cx-9,cy-15,3.5f,BLACK); discAA(cx-16,cy-8,3.5f,0xF800); discAA(cx-23,cy-1,3.5f,BLACK); discAA(cx-9,cy-1,3.5f,BLACK); discAA(cx+11,cy+1,3.5f,BLACK); discAA(cx+25,cy+15,3.5f,BLACK); discAA(cx+18,cy+8,3.5f,0xF800); break; // dice
    case 56: lineAA(cx-24,cy+26,cx+10,cy+26,c,6); lineAA(cx-18,cy+26,cx-18,cy-26,c,6); lineAA(cx-18,cy-26,cx+14,cy-26,c,6); lineAA(cx+14,cy-26,cx+14,cy-16,c,4); ringAA(cx+14,cy-8,8,0xFFE0,5); lineAA(cx+14,cy,cx+14,cy+16,0xFFE0,5); lineAA(cx+14,cy+6,cx+4,cy+12,0xFFE0,4); lineAA(cx+14,cy+6,cx+24,cy+12,0xFFE0,4); break; // hangman
    case 57: fill(cx+16,cy-28,18,34,0x07E0,false); fill(cx+16,cy+12,18,16,0x07E0,false); fill(cx+13,cy-28,24,8,0x05A0,false); fill(cx+13,cy+6,24,8,0x05A0,false); discAA(cx-14,cy-2,15,0xFFE0); discAA(cx-20,cy+2,8,0xFD20); discAA(cx-8,cy-8,4,0xFFFF); discAA(cx-7,cy-8,2,BLACK); lineAA(cx+1,cy-2,cx+10,cy+1,0xF800,6); break; // flappy
    case 58: discAA(cx-4,cy+6,20,0x2945); discAA(cx-11,cy-2,6,0x9CD3); fill(cx+8,cy-18,12,9,0x8410,false); lineAA(cx+14,cy-18,cx+24,cy-26,0xFD20,4); discAA(cx+27,cy-27,5,0xFFE0); lineAA(cx+27,cy-34,cx+27,cy-20,0xFD20,3); lineAA(cx+20,cy-27,cx+34,cy-27,0xFD20,3); break; // bomber
    case 59: fill(cx-30,cy+20,34,7,0x07E0,false); fill(cx+2,cy-2,34,7,0x07E0,false); fill(cx-26,cy-24,30,7,0x07E0,false); discAA(cx-12,cy+4,11,0xF81F); discAA(cx-16,cy,3,0xFFFF); discAA(cx-15,cy,1.6f,BLACK); lineAA(cx-2,cy+4,cx+7,cy+1,0xFD20,6); break; // doodle hop
    case 61: triAA(cx-6,cy-8,cx-34,cy-28,cx-16,cy+4,0xFFFF); triAA(cx+4,cy-10,cx+30,cy-30,cx+16,cy+2,0xE7DF); ringAA(cx-25,cy-2,5,0xF81F,2.5f); roundRect(cx-23,cy-12,42,25,12,0xFDB8); fill(cx-15,cy+11,7,8,0xF81F,false); fill(cx+7,cy+11,7,8,0xF81F,false); discAA(cx+17,cy-5,13,0xFDB8); triAA(cx+9,cy-15,cx+14,cy-25,cx+19,cy-13,0xF81F); roundRect(cx+24,cy-7,13,10,5,0xF81F); discAA(cx+28,cy-2,1.8f,BLACK); discAA(cx+33,cy-2,1.8f,BLACK); discAA(cx+18,cy-9,2.6f,BLACK); break; // pig hop: flying pig
    case 60: roundRect(cx-32,cy-18,64,38,16,c); fill(cx-24,cy-4,20,7,BLACK,false); fill(cx-17,cy-11,7,20,BLACK,false); discAA(cx+14,cy-8,5,0xF800); discAA(cx+24,cy+2,5,0xFFE0); discAA(cx+8,cy+6,5,0x07E0); break; // gamepad
    default: roundRect(cx - 8, cy - 24, 20, 38, 10, c); ringAA(cx, cy - 2, 17, c, 4); lineAA(cx, cy + 15, cx, cy + 26, c, 5); lineAA(cx - 12, cy + 26, cx + 12, cy + 26, c, 5); break; // mic
  }
}
static void drawAppTile(int i, bool pressed = false) {
  int n; const AppTile* tiles = menuTiles(appMenu, &n);
  int off = appMenu == 4 ? gamesPage * GAMES_PER_PAGE : 0;
  if (i < 0 || off + i >= n) return;
  i += off;
  Btn b = appTileBtn(i - off);
  uint16_t face = pressed ? INK : FACE;
  p4lcd::roundRect(b.x, b.y, b.w, b.h, 18, EDGE);
  p4lcd::roundRect(b.x + 2, b.y + 2, b.w - 4, b.h - 4, 16, face);
  drawAppIcon(tiles[i].icon, b.x + b.w / 2, b.y + 30, pressed ? BLACK : tiles[i].color);
  p4lcd::flush(b.x, b.y, b.w, 56);
  int tw = p4lcd::textW(tiles[i].label, F_INFO);
  p4lcd::text(b.x + (b.w - tw) / 2, b.y + 54, tiles[i].label, F_INFO, pressed ? BLACK : INK, face, 1, b.w - 12);
  tw = p4lcd::textW(tiles[i].sub, u8g2_font_6x10_tf);
  p4lcd::text(b.x + (b.w - tw) / 2, b.y + 78, tiles[i].sub, u8g2_font_6x10_tf, pressed ? BLACK : DIM, face, 1, b.w - 12);
}
static void drawLauncher() {
  p4lcd::Batch batch;   // compose in shadow, present once (no flicker)
  p4lcd::mirrorOn = false;
  p4lcd::fill(0, 0, p4lcd::W, p4lcd::H, BLACK);
  p4lcd::text(24, 14, menuName(appMenu), F_TITLE, INK, BLACK);
  p4lcd::text(300, 22, appMenu ? "Close returns to Apps" : "tap a group - Close returns here from each app", F_INFO, DIM, BLACK);
  int n; menuTiles(appMenu, &n);
  int pages = appMenu == 4 ? (n + GAMES_PER_PAGE - 1) / GAMES_PER_PAGE : 1;
  if (gamesPage >= pages) gamesPage = pages - 1;
  int shown = appMenu == 4 ? min(GAMES_PER_PAGE, n - gamesPage * GAMES_PER_PAGE) : n;
  for (int i = 0; i < shown; i++) drawAppTile(i);
  if (pages > 1) {
    p4lcd::button({24, 534, 150, 56}, "< Prev", F_BTN, FACE, INK, EDGE);
    p4lcd::button({190, 534, 150, 56}, "Next >", F_BTN, FACE, INK, EDGE);
    char pb[32]; snprintf(pb, sizeof pb, "Page %d of %d", gamesPage + 1, pages);
    p4lcd::text(370, 550, pb, F_INFO, DIM, BLACK);
  }
  p4lcd::button(appClose, appMenu ? "Back" : "Close", F_BTN, FACE, INK, EDGE);
}


// ---- Ham Tools screens: live feed lines (p4_ham.cpp), Refresh + Close to Ham Tools
// Layout (1024x600): title/clock 8..44, status 48..72, content 80..488,
// footer/attribution 492..512, buttons 516..580. Nothing draws into the
// footer or button rows (the old Close sat at 860,464 over the content,
// the map footer at y508 under the buttons, and table rows used a 23px
// font on a 22px pitch, so everything overlapped/clipped).
static const char* HAM_TITLES[] = {"Ham Clock / Propagation", "DX Spots", "POTA / SOTA", "APRS Nearby", "Satellite"};
static const Btn hamRefresh = {24, 516, 180, 64};
static const Btn hamModeBtn = {220, 516, 180, 64};   // APRS/Satellite Map/List toggle
static const Btn hamClose = {824, 516, 176, 64};
static bool hamMapMode = false;
static uint32_t hamShownVer = 0;
#define HAM_SMALL u8g2_font_6x10_tf   // small16 atlas, 19px tall: fits 24px rows
static void hamTableHead(const char* c1, int x1, const char* c2, int x2r,
                         const char* c3, int x3, const char* c4, int x4) {
  p4lcd::fill(24, 80, 976, 28, PLATE, false);
  p4lcd::text(x1, 83, c1, F_BTN, ACCENT, PLATE);
  if (c2) p4lcd::text(x2r - p4lcd::textW(c2, F_BTN), 83, c2, F_BTN, ACCENT, PLATE);
  if (c3) p4lcd::text(x3, 83, c3, F_BTN, ACCENT, PLATE);
  if (c4) p4lcd::text(x4, 83, c4, F_BTN, ACCENT, PLATE);
  p4lcd::flush(24, 80, 976, 28);
}

// Greyline world map for Ham Clock (3.6.86, Wayne: "no map clock").
// Coarse continent polygons (lon,lat), day/night from solar position,
// home marker Indianapolis. Drawn in 4px cells; no tiles/network needed.
static const int16_t MAP_NA[] = {-168,66,-140,70,-125,71,-110,68,-95,69,-85,66,-80,62,-78,58,-65,50,-55,47,-60,42,-70,42,-74,39,-76,35,-80,32,-81,26,-84,30,-89,29,-94,29,-97,26,-97,22,-94,18,-90,14,-83,9,-78,7,-83,15,-87,21,-90,21,-97,16,-105,20,-110,24,-114,29,-117,33,-122,37,-124,46,-130,54,-150,60,-165,60};
static const int16_t MAP_SA[] = {-78,7,-72,12,-64,10,-52,5,-44,-3,-35,-8,-39,-13,-40,-22,-48,-26,-52,-33,-58,-39,-65,-41,-65,-47,-68,-52,-71,-54,-74,-50,-73,-44,-73,-37,-71,-30,-70,-20,-70,-18,-75,-15,-79,-8,-80,-4,-77,1,-77,4};
static const int16_t MAP_AF[] = {-6,35,10,37,20,32,30,31,34,28,38,22,43,12,51,12,48,5,42,-2,40,-10,36,-20,33,-27,28,-33,20,-35,17,-30,13,-20,12,-15,9,-5,8,4,-13,8,-17,15,-16,23,-10,31};
static const int16_t MAP_EU[] = {-9,37,-9,43,-2,49,0,51,5,53,8,55,8,57,18,56,21,60,25,60,30,70,45,68,60,69,40,65,30,60,28,50,23,40,19,42,12,44,8,44,3,43,0,39,-2,37};
static const int16_t MAP_AS[] = {30,70,60,69,90,75,120,73,150,70,178,66,170,60,158,52,142,50,140,40,129,33,122,30,115,23,108,12,104,6,100,8,98,16,92,16,89,22,80,15,77,8,72,20,66,25,57,27,50,29,48,30,44,38,36,36,30,41,28,50,30,60};
static const int16_t MAP_AU[] = {113,-22,114,-28,115,-34,118,-35,124,-33,130,-32,135,-35,138,-36,140,-38,145,-38,150,-37,153,-32,153,-27,151,-24,149,-20,146,-19,142,-11,142,-17,136,-15,136,-12,132,-11,126,-14,122,-17,118,-20,114,-22};
static const int16_t MAP_GL[] = {-58,64,-52,60,-44,60,-40,63,-32,68,-22,70,-20,76,-30,82,-50,80,-58,76,-55,70};
static bool mapLand(float lon, float lat) {
  const int16_t* polys[] = {MAP_NA, MAP_SA, MAP_AF, MAP_EU, MAP_AS, MAP_AU, MAP_GL};
  const int ns[] = {(int)sizeof(MAP_NA)/4,(int)sizeof(MAP_SA)/4,(int)sizeof(MAP_AF)/4,(int)sizeof(MAP_EU)/4,(int)sizeof(MAP_AS)/4,(int)sizeof(MAP_AU)/4,(int)sizeof(MAP_GL)/4};
  for (int k = 0; k < 7; k++) {
    bool in = false; const int16_t* q = polys[k]; int n = ns[k];
    for (int i = 0, j = n - 1; i < n; j = i++) {
      float xi = q[2*i], yi = q[2*i+1], xj = q[2*j], yj = q[2*j+1];
      if ((yi > lat) != (yj > lat) && lon < (xj - xi) * (lat - yi) / (yj - yi) + xi) in = !in;
    }
    if (in) return true;
  }
  return false;
}
static void drawGreyline(int x0, int y0, int w, int h) {
  time_t now = time(nullptr); struct tm ut; gmtime_r(&now, &ut);
  int doy = ut.tm_yday + 1;
  float decl = -23.44f * cosf(2 * M_PI * (doy + 10) / 365.0f) * M_PI / 180.0f;
  float utcH = ut.tm_hour + ut.tm_min / 60.0f;
  float sunLon = 180.0f - utcH * 15.0f; if (sunLon < -180) sunLon += 360;
  for (int py = 0; py < h; py += 4) {
    float lat = 90.0f - (py + 2) * 180.0f / h;
    float latR = lat * M_PI / 180.0f;
    for (int px = 0; px < w; px += 4) {
      float lon = -180.0f + (px + 2) * 360.0f / w;
      float ha = (lon - sunLon) * M_PI / 180.0f;
      float cosZ = sinf(latR) * sinf(decl) + cosf(latR) * cosf(decl) * cosf(ha);
      bool land = mapLand(lon, lat);
      uint16_t c = land ? (cosZ > 0.05f ? 0x4A69 : cosZ > -0.08f ? 0x39A6 : 0x2145)
                        : (cosZ > 0.05f ? 0x0A4D : cosZ > -0.08f ? 0x082B : 0x0410);
      p4lcd::fill(x0 + px, y0 + py, 4, 4, c, false);
    }
  }
  // Equator + home (Indianapolis) + subsolar point
  p4lcd::fill(x0, y0 + h / 2, w, 1, 0x4208, false);
  int hx = x0 + (int)((-86.16f + 180) / 360.0f * w), hy = y0 + (int)((90 - 39.77f) / 180.0f * h);
  p4lcd::discAA(hx, hy, 5, 0xF800); p4lcd::ringAA(hx, hy, 8, 0xFFFF, 2);
  int sx = x0 + (int)((sunLon + 180) / 360.0f * w);
  int sy = y0 + (int)((90 - decl * 180.0f / M_PI) / 180.0f * h);
  p4lcd::discAA(sx, sy, 6, 0xFFE0); p4lcd::ringAA(sx, sy, 9, 0xFD20, 2);
  p4lcd::fill(x0, y0, w, 2, EDGE, false); p4lcd::fill(x0, y0 + h - 2, w, 2, EDGE, false);
  p4lcd::fill(x0, y0, 2, h, EDGE, false); p4lcd::fill(x0 + w - 2, y0, 2, h, EDGE, false);
}
static void drawHam() {
  if (hamOpen < 0) return;
  p4lcd::Batch batch;
  p4lcd::mirrorOn = false;
  p4lcd::fill(0, 0, p4lcd::W, p4lcd::H, BLACK);
  p4lcd::text(24, 10, HAM_TITLES[hamOpen], F_TITLE, INK, BLACK, 1, 560);
  time_t now = time(nullptr); struct tm lt, ut;
  localtime_r(&now, &lt); gmtime_r(&now, &ut);   // TZ = EST5EDT (main.cpp)
  char clk[64];
  snprintf(clk, sizeof clk, "%02d:%02d %s   %02d:%02d UTC",
           lt.tm_hour, lt.tm_min, lt.tm_isdst > 0 ? "EDT" : "EST", ut.tm_hour, ut.tm_min);
  p4lcd::text(1000 - p4lcd::textW(clk, F_INFO), 14, clk, F_INFO, ACCENT, BLACK);
  String stuck = hamStuckNote(hamOpen);
  String st = hamBusy(hamOpen) ? (stuck.length() ? "fetch overdue" : "fetching...") : hamStatus(hamOpen);
  if (hamOpen == HAM_DX && !hamBusy(hamOpen)) st += "  -  auto-updates every minute";
  if ((hamOpen == HAM_APRS || hamOpen == HAM_SAT) && !hamBusy(hamOpen)) st += "  -  auto-updates while open";
  p4lcd::text(24, 50, st.c_str(), HAM_SMALL, DIM, BLACK, 1, 976);
  auto lines = hamLines(hamOpen);
  String footer;
  if (hamOpen != HAM_CLOCK && lines.empty() && hamActivators().empty() && hamDxSpots().empty())
    p4lcd::text(24, 100, stuck.length() ? stuck.c_str() : hamBusy(hamOpen) ? "Fetching live data..." : "No data yet - tap Refresh.", F_INFO, WARN, BLACK, 1, 976);
  else if (hamOpen == HAM_CLOCK) {
    drawGreyline(24, 80, 640, 320);
    int y = 88;
    if (lines.empty()) {
      p4lcd::text(688, y, hamBusy(hamOpen) ? "Fetching NOAA..." : "No solar data yet", F_INFO, WARN, BLACK, 1, 312);
      p4lcd::text(688, y + 30, "tap Refresh", F_INFO, DIM, BLACK, 1, 312);
    }
    for (size_t i = 0; i < lines.size() && lines[i].length() && y < 220; i++, y += 34)
      p4lcd::text(688, y, lines[i].c_str(), F_INFO, INK, BLACK, 1, 312);
    p4lcd::text(688, 250, clk, F_BTN, ACCENT, BLACK, 1, 312);
    p4lcd::text(688, 292, "Greyline map", F_BTN, INK, BLACK);
    p4lcd::text(688, 326, "red dot = home (Indy)", HAM_SMALL, DIM, BLACK, 1, 312);
    p4lcd::text(688, 350, "yellow = subsolar point", HAM_SMALL, DIM, BLACK, 1, 312);
    auto outlook = hamBandOutlook();
    const uint16_t COL[4] = {0xF800, 0xFFE0, 0x07E0, 0x05E0};
    if (!outlook.empty()) {
      p4lcd::text(24, 408, "Band outlook (estimate, daytime)", F_BTN, ACCENT, BLACK);
      for (size_t i = 0; i < outlook.size() && i < 9; i++) {
        int tx = 24 + (int)i * 109;
        uint16_t c = COL[outlook[i].level < 0 ? 0 : outlook[i].level > 3 ? 3 : outlook[i].level];
        p4lcd::fill(tx, 440, 104, 48, c, false);
        p4lcd::text(tx + 8, 444, outlook[i].band.c_str(), F_BTN, 0x0000, c);
        for (int seg = 0; seg < 4; seg++)
          p4lcd::fill(tx + 8 + seg * 22, 468, 18, 10, seg <= outlook[i].level ? 0x0000 : 0x2104, false);
      }
    }
    footer = "Green = Good/Excellent   Yellow = Fair   Red = Poor      Source: NOAA SWPC";
  } else if (hamOpen == HAM_DX && !hamDxSpots().empty()) {
    hamTableHead("DX", 32, "Freq kHz", 392, "Spotter", 424, "Info", 624);
    auto spots = hamDxSpots();
    for (size_t i = 0; i < spots.size() && i < 15; i++) {
      int ry = 112 + (int)i * 24;
      uint16_t bg = i % 2 ? PLATE : BLACK;
      if (i % 2) p4lcd::fill(24, ry - 2, 976, 24, PLATE, false);
      p4lcd::text(32, ry, spots[i].dx.c_str(), HAM_SMALL, INK, bg, 1, 176);
      p4lcd::text(392 - p4lcd::textW(spots[i].freq.c_str(), HAM_SMALL), ry,
                  spots[i].freq.c_str(), HAM_SMALL, ACCENT, bg, 1, 150);
      p4lcd::text(424, ry, spots[i].de.c_str(), HAM_SMALL, DIM, bg, 1, 184);
      p4lcd::text(624, ry, spots[i].info.c_str(), HAM_SMALL, INK, bg, 1, 368);
    }
    footer = "Source: DX cluster / DXSummit (dxsummit.fi) - newest first";
  } else if (hamOpen == HAM_POTA && !hamActivators().empty()) {
    hamTableHead("Call", 112, "Freq MHz", 572, "Mode", 596, "Park / Summit", 700);
    p4lcd::text(32, 83, "P/S", F_BTN, ACCENT, PLATE);
    auto rows = hamActivators();
    for (size_t i = 0; i < rows.size() && i < 15; i++) {
      int ry = 112 + (int)i * 24;
      uint16_t bg = i % 2 ? PLATE : BLACK;
      if (i % 2) p4lcd::fill(24, ry - 2, 976, 24, PLATE, false);
      p4lcd::text(32, ry, rows[i].prog == "POTA" ? "POTA" : "SOTA", HAM_SMALL,
                  rows[i].prog == "POTA" ? ACCENT : WARN, bg, 1, 72);
      p4lcd::text(112, ry, rows[i].call.c_str(), HAM_SMALL, INK, bg, 1, 150);
      p4lcd::text(272, ry, rows[i].ref.c_str(), HAM_SMALL, DIM, bg, 1, 170);
      p4lcd::text(572 - p4lcd::textW(rows[i].freq.c_str(), HAM_SMALL), ry,
                  rows[i].freq.c_str(), HAM_SMALL, ACCENT, bg, 1, 120);
      p4lcd::text(596, ry, rows[i].mode.c_str(), HAM_SMALL, INK, bg, 1, 92);
      p4lcd::text(700, ry, rows[i].info.c_str(), HAM_SMALL, DIM, bg, 1, 292);
    }
    footer = "Sources: pota.app, SOTAwatch (api-db2.sota.org.uk)";
  } else if ((hamOpen == HAM_APRS || hamOpen == HAM_SAT) && hamMapMode) {
    // Map viewport 24,80 976x408; footer below it, buttons below that.
    int zoom; double ox, oy; float clat, clon;
    bool haveMap = hamOpen == HAM_APRS ? aprsMapInfo(&zoom, &ox, &oy, &clat, &clon)
                                       : issMapInfo(&zoom, &ox, &oy);
    p4lcd::fill(24, 80, 976, 408, PLATE, false);
    int tilesDrawn = 0;
    if (haveMap) {
      for (int i = 0; i < 8; i++) {
        const uint8_t* buf; size_t len; int tx, ty;
        bool haveTile = hamOpen == HAM_APRS ? aprsMapTile(i, &buf, &len, &tx, &ty)
                                            : issMapTile(i, &buf, &len, &tx, &ty);
        if (haveTile && drawPngTile(buf, len, 24 + (int)(tx * 256 - ox), 80 + (int)(ty * 256 - oy), 1))
          tilesDrawn++;
      }
    }
    // Mask tile overflow outside the viewport, restore header/footer areas.
    p4lcd::fill(0, 0, p4lcd::W, 80, BLACK, false);
    p4lcd::fill(0, 488, p4lcd::W, p4lcd::H - 488, BLACK, false);
    p4lcd::fill(0, 80, 24, 408, BLACK, false);
    p4lcd::fill(1000, 80, 24, 408, BLACK, false);
    p4lcd::text(24, 10, HAM_TITLES[hamOpen], F_TITLE, INK, BLACK, 1, 560);
    p4lcd::text(1000 - p4lcd::textW(clk, F_INFO), 14, clk, F_INFO, ACCENT, BLACK);
    p4lcd::text(24, 50, st.c_str(), HAM_SMALL, DIM, BLACK, 1, 976);
    // Border around the map.
    p4lcd::fill(24, 80, 976, 2, EDGE, false); p4lcd::fill(24, 486, 976, 2, EDGE, false);
    p4lcd::fill(24, 80, 2, 408, EDGE, false); p4lcd::fill(998, 80, 2, 408, EDGE, false);
    if (!tilesDrawn)
      p4lcd::text(48, 240, hamBusy(hamOpen) ? "Loading basemap tiles (cached on SD in /Maps)..."
                                            : "Basemap tiles could not be downloaded - check Wi-Fi, tap Refresh.",
                  F_INFO, WARN, PLATE, 1, 928);
    auto stations = hamOpen == HAM_APRS ? aprsStations() : std::vector<AprsStation>();
    if (hamOpen == HAM_SAT) {
      IssPos iss = issPosition();
      if (iss.valid) stations.push_back({"ISS", iss.lat, iss.lon, 0, 0, ""});
    }
    int onMap = 0;
    struct Rect { int x, y, w, h; };
    std::vector<Rect> placed;
    for (auto& a : stations) {
      double wx = (a.lon + 180.0) / 360.0 * (256 << zoom);
      double r = a.lat * M_PI / 180.0;
      double wy = (1.0 - log(tan(r) + 1.0 / cos(r)) / M_PI) / 2.0 * (256 << zoom);
      int sx = 24 + (int)(wx - ox), sy = 80 + (int)(wy - oy);
      if (sx < 32 || sx > 992 || sy < 88 || sy > 480) continue;
      onMap++;
      p4lcd::discAA(sx, sy, 6, 0xF800);
      p4lcd::ringAA(sx, sy, 6, 0xFFFF, 2);
      // Declutter: one label per spot, skipped if it would overlap a
      // label already placed (dense APRS areas were unreadable).
      int lw = p4lcd::textW(a.call.c_str(), HAM_SMALL);
      int lx = sx + 10, ly = sy - 10;
      if (lx + lw > 992) lx = sx - 10 - lw;
      if (ly < 84) ly = sy + 10;
      if (ly > 462) ly = sy - 30;
      bool clash = false;
      for (auto& p : placed)
        if (lx - 3 < p.x + p.w && lx + lw + 3 > p.x && ly - 3 < p.y + p.h && ly + 22 > p.y) clash = true;
      if (!clash) {
        placed.push_back({lx - 3, ly - 3, lw + 6, 25});
        p4lcd::fill(lx - 3, ly - 3, lw + 6, 25, 0xFFFF, false);
        p4lcd::text(lx, ly, a.call.c_str(), HAM_SMALL, 0x0000, 0xFFFF, 1, lw + 2);
      }
    }
    if (hamOpen == HAM_APRS) { p4lcd::discAA(512, 284, 6, WARN); p4lcd::ringAA(512, 284, 12, WARN, 2); }
    char b[192];
    if (hamOpen == HAM_SAT) {
      IssPos iss = issPosition();
      snprintf(b, sizeof b, "ISS lat %.2f lon %.2f  alt %.0f km  %.0f km/h  %s  -  (c) OpenStreetMap contributors",
               iss.lat, iss.lon, iss.altKm, iss.velKmh, iss.visibility.c_str());
    } else {
      snprintf(b, sizeof b, "%d stations, %d on map  -  (c) OpenStreetMap contributors, tiles cached on SD in /Maps",
               (int)stations.size(), onMap);
    }
    footer = b;
  } else if (hamOpen == HAM_APRS && !aprsStations().empty()) {
    hamTableHead("Station", 32, "Distance", 392, "Bearing", 424, "Comment", 564);
    auto stations = aprsStations();
    for (size_t i = 0; i < stations.size() && i < 15; i++) {
      int ry = 112 + (int)i * 24;
      uint16_t bg = i % 2 ? PLATE : BLACK;
      if (i % 2) p4lcd::fill(24, ry - 2, 976, 24, PLATE, false);
      p4lcd::text(32, ry, stations[i].call.c_str(), HAM_SMALL, INK, bg, 1, 200);
      char b[32]; snprintf(b, sizeof b, "%.1f km", stations[i].distKm);
      p4lcd::text(392 - p4lcd::textW(b, HAM_SMALL), ry, b, HAM_SMALL, ACCENT, bg);
      snprintf(b, sizeof b, "%d deg", stations[i].bearing);
      p4lcd::text(424, ry, b, HAM_SMALL, DIM, bg, 1, 128);
      p4lcd::text(564, ry, stations[i].comment.c_str(), HAM_SMALL, INK, bg, 1, 428);
    }
    footer = "APRS-IS read-only, newest first - tap Map for the basemap";
  } else {
    for (size_t i = 0; i < lines.size() && i < 16; i++)
      p4lcd::text(24, 84 + (int)i * 24, lines[i].c_str(), HAM_SMALL, INK, BLACK, 1, 976);
  }
  if (footer.length()) p4lcd::text(24, 492, footer.c_str(), HAM_SMALL, DIM, BLACK, 1, 976);
  p4lcd::button(hamRefresh, "Refresh", F_BTN, FACE, INK, EDGE);
  if (hamOpen == HAM_APRS || hamOpen == HAM_SAT)
    p4lcd::button(hamModeBtn, hamMapMode ? "List" : "Map", F_BTN, ACCENT, BLACK, EDGE);
  p4lcd::button(hamClose, "Close", F_BTN, FACE, INK, EDGE);
  hamShownVer = hamVersion(hamOpen);
}

// ---- Logbook: ADIF at /Logbook/log.adi, quick add (callsign keyboard, band/mode cycle)
static const char* LOG_BANDS[] = {"160m","80m","60m","40m","30m","20m","17m","15m","12m","10m","6m","2m","70cm"};
static const char* LOG_MODES[] = {"CW","SSB","FT8","FT4","PSK31","RTTY","FM","AM"};
static int logBand = 5, logMode = 0;
static String logMsg;
static const Btn logBandBtn = {24, 516, 170, 64}, logModeBtn = {210, 516, 170, 64}, logAddBtn = {396, 516, 280, 64};
static void drawLog() {
  p4lcd::Batch batch;
  p4lcd::mirrorOn = false;
  p4lcd::fill(0, 0, p4lcd::W, p4lcd::H, BLACK);
  char h[80]; snprintf(h, sizeof h, "Logbook  (%d QSOs, ADIF on card)", logCount());
  p4lcd::text(24, 12, h, F_TITLE, INK, BLACK);
  auto rows = logRecent(14);
  if (rows.empty())
    p4lcd::text(24, 100, "No QSOs logged yet. Pick band/mode, tap Log QSO, type the callsign.", F_INFO, WARN, BLACK, 1, 976);
  for (size_t i = 0; i < rows.size(); i++)
    p4lcd::text(24, 84 + (int)i * 28, rows[i].c_str(), u8g2_font_helvR14_tf, INK, BLACK, 1, 976);
  if (logMsg.length()) p4lcd::text(24, 484, logMsg.c_str(), F_INFO, ACCENT, BLACK, 1, 976);
  p4lcd::button(logBandBtn, (String("Band ") + LOG_BANDS[logBand]).c_str(), F_BTN, FACE, INK, EDGE);
  p4lcd::button(logModeBtn, (String("Mode ") + LOG_MODES[logMode]).c_str(), F_BTN, FACE, INK, EDGE);
  p4lcd::button(logAddBtn, "Log QSO...", F_BTN, ACCENT, BLACK, EDGE);
  p4lcd::button(bClose, "Close", F_BTN, FACE, INK, EDGE);
}

// ---- Morse trainer (RigDeck-style: Koch ICR, groups/words/calls/QSO, straight key)
static int morseMode = 0;   // 0 ICR, 1 Groups, 2 Words, 3 Callsigns, 4 QSO, 5 Key
static const char* MORSE_MODES[] = {"Koch ICR", "Groups", "Words", "Callsigns", "QSO", "Straight Key"};
static int morseWpm = 20, morseEff = 12;
static cwt::Icr morseIcr;
static bool morseLoaded = false;
static std::mt19937 morseRng;
static String morseText, morseMsg;
static bool morseRevealed = false;
static char morseAsked = 0, morseLast = 0;
static uint32_t morseAskedAt = 0;
static int morseRight = 0, morseTotal = 0;
static cwt::KeyDecoder morseKey;
static const Btn morseModeBtn = {24, 516, 210, 64}, morsePlayBtn = {246, 516, 150, 64},
                 morseNextBtn = {408, 516, 150, 64}, morseRevealBtn = {570, 516, 170, 64},
                 morseWpmBtn = {752, 516, 96, 64};
static const Btn morseKeyPad = {24, 250, 700, 210};
static void morseSave() {
  Preferences pr;
  if (pr.begin("cwtrain", false)) {
    pr.putInt("n", morseIcr.n); pr.putString("stats", morseIcr.save().c_str());
    pr.putInt("wpm", morseWpm); pr.putInt("eff", morseEff); pr.end();
  }
}
static void morseLoad() {
  if (morseLoaded) return;
  morseLoaded = true;
  morseRng.seed(esp_random());
  Preferences pr;
  if (pr.begin("cwtrain", true)) {
    morseIcr.n = pr.getInt("n", 2);
    morseIcr.load(pr.getString("stats", "").c_str());
    morseWpm = pr.getInt("wpm", 20); morseEff = pr.getInt("eff", 12);
    pr.end();
  }
}
static void morsePlayText(const String& s) {
  spkToneSegments(cwt::play(s.c_str(), morseWpm, morseEff), 600);
}
static void morseNext() {
  morseRevealed = false; morseMsg = "";
  switch (morseMode) {
    case 0: {
      morseAsked = morseIcr.pick(morseRng, morseLast);
      morseLast = morseAsked;
      morseText = String(morseAsked);
      morsePlayText(morseText);
      auto segs = cwt::play(morseText.c_str(), morseWpm, morseEff);
      int ms = 0; for (int s : segs) ms += s < 0 ? -s : s;
      morseAskedAt = millis() + ms;
      break; }
    case 1: morseText = cwt::groups(morseIcr.set(), 5, 5, morseRng).c_str(); morsePlayText(morseText); break;
    case 2: morseText = cwt::words(morseRng() % 2, 8, morseRng).c_str(); morsePlayText(morseText); break;
    case 3: { std::string s; for (int i = 0; i < 4; i++) { if (i) s += ' '; s += cwt::callsign(morseRng); }
              morseText = s.c_str(); morsePlayText(morseText); break; }
    case 4: morseText = cwt::qso(morseRng() % 3, morseRng).c_str(); morsePlayText(morseText); break;
    default: break;
  }
}
static Btn morseAnsBtn(int i) { return {24 + (i % 8) * 98, 240 + (i / 8) * 72, 90, 64}; }
static void drawMorse() {
  p4lcd::Batch batch;
  p4lcd::mirrorOn = false;
  p4lcd::fill(0, 0, p4lcd::W, p4lcd::H, BLACK);
  p4lcd::text(24, 12, "Morse Trainer", F_TITLE, INK, BLACK);
  char info[128];
  snprintf(info, sizeof info, "%s   %d WPM (eff %d)   Koch %d chars   score %d/%d",
           MORSE_MODES[morseMode], morseWpm, morseEff, morseIcr.n, morseRight, morseTotal);
  p4lcd::text(24, 56, info, F_INFO, DIM, BLACK);
  if (morseMsg.length()) p4lcd::text(24, 92, morseMsg.c_str(), F_INFO, ACCENT, BLACK, 1, 976);
  if (morseMode == 0) {
    p4lcd::text(24, 140, "Listen, then tap the character you heard:", F_INFO, INK, BLACK);
    p4lcd::text(24, 176, (String("In play: ") + morseIcr.set().c_str()).c_str(), F_INFO, DIM, BLACK, 1, 976);
    std::string set = morseIcr.set();
    for (size_t i = 0; i < set.size() && i < 24; i++) {
      char s[2] = {set[i], 0};
      p4lcd::button(morseAnsBtn((int)i), s, F_BTN, FACE, INK, EDGE);
    }
  } else if (morseMode == 5) {
    p4lcd::text(24, 140, "Hold the pad to key. Decoded text:", F_INFO, INK, BLACK);
    String txt = morseKey.text().c_str();
    if (txt.length() > 90) txt = txt.substring(txt.length() - 90);
    p4lcd::text(24, 176, txt.length() ? txt.c_str() : "(nothing yet)", F_INFO, ACCENT, BLACK, 1, 976);
    int w = morseKey.wpm();
    if (w) { char b[48]; snprintf(b, sizeof b, "sending about %d WPM", w);
             p4lcd::text(24, 212, b, F_INFO, DIM, BLACK); }
    p4lcd::roundRect(morseKeyPad.x, morseKeyPad.y, morseKeyPad.w, morseKeyPad.h, 24, EDGE);
    p4lcd::roundRect(morseKeyPad.x + 3, morseKeyPad.y + 3, morseKeyPad.w - 6, morseKeyPad.h - 6, 21, FACE);
    p4lcd::text(morseKeyPad.x + 250, morseKeyPad.y + 88, "KEY", F_TITLE, INK, FACE);
  } else {
    p4lcd::text(24, 140, "Copy what you hear, then Reveal to check:", F_INFO, INK, BLACK);
    if (morseRevealed) {
      // wrap at word boundaries
      String s = morseText; int y = 190;
      while (s.length() && y < 470) {
        String line = s;
        if (s.length() > 58) { int sp = s.lastIndexOf(' ', 58); if (sp > 20) { line = s.substring(0, sp); s = s.substring(sp + 1); } else { line = s.substring(0, 58); s = s.substring(58); } }
        else s = "";
        p4lcd::text(24, y, line.c_str(), F_INFO, ACCENT, BLACK, 1, 976);
        y += 34;
      }
    } else p4lcd::text(24, 190, "(hidden - tap Reveal when ready)", F_INFO, DIM, BLACK);
  }
  p4lcd::button(morseModeBtn, "Mode >", F_BTN, FACE, INK, EDGE);
  p4lcd::button(morsePlayBtn, morseMode == 5 ? "Clear" : "Play", F_BTN, FACE, INK, EDGE);
  p4lcd::button(morseNextBtn, "Next", F_BTN, ACCENT, BLACK, EDGE);
  p4lcd::button(morseRevealBtn, "Reveal", F_BTN, FACE, INK, EDGE);
  char wb[16]; snprintf(wb, sizeof wb, "%d wpm", morseWpm);
  p4lcd::button(morseWpmBtn, wb, F_BTN, FACE, INK, EDGE);
  p4lcd::button(bClose, "Close", F_BTN, FACE, INK, EDGE);
}
static void morseAnswer(char c) {
  if (morseMode != 0 || !morseAsked) return;
  bool ok = c == morseAsked;
  int ms = (int)(millis() - morseAskedAt);
  if (ms < 0) ms = 0;
  char added = morseIcr.answer(morseAsked, ok, ms);
  morseTotal++; if (ok) morseRight++;
  morseMsg = ok ? String("Correct: ") + morseAsked + " (" + cwt::code(morseAsked) + ")"
                : String("That was ") + morseAsked + " (" + cwt::code(morseAsked) + "), you tapped " + c;
  if (added) morseMsg += String("  New character added: ") + added;
  morseSave();
  morseAsked = 0;
  drawMorse();
}

// ---- media library: Photos / Videos / Movies (Movies = the Videos library)
static int mediaKind = 1, mediaTop = 0;   // 0 photos, 1 videos/movies
static std::vector<String> mediaFiles;
static int mediaUnsup = 0;
static MjpegPlayer mediaVid; static uint32_t mediaNextAt = 0; static uint32_t mediaFrameMs = 100;
static void mediaScanDir(const String& dir, int depth) {
  std::vector<DirEnt> v; listDir(dir, v, 3000);
  for (auto& e : v) { if (e.name.startsWith(".")) continue; String p = dir + "/" + e.name;
    if (e.dir && dir == "/Pictures" && e.name.equalsIgnoreCase("eQSL")) continue;   // cards are not photographs
    if (e.dir) { if (depth < 2) mediaScanDir(p, depth + 1); }
    else { String e2 = e.name; e2.toLowerCase();
      bool ok = mediaKind == 0 ? (e2.endsWith(".jpg") || e2.endsWith(".jpeg") || e2.endsWith(".png"))
                               : (e2.endsWith(".mjpeg") || e2.endsWith(".mjpg") || e2.endsWith(".avi") || e2.endsWith(".mp4") || e2.endsWith(".mov"));
      if (ok) mediaFiles.push_back(p); } }
}
static void drawMedia() {
  p4lcd::Batch batch;   // compose in shadow, present once (no flicker)
  p4lcd::mirrorOn = false;
  p4lcd::fill(0, 0, p4lcd::W, p4lcd::H, BLACK);
  String h = String(mediaKind == 0 ? "Photos: " : "Videos / Movies: ") + mediaFiles.size();
  if ((int)mediaFiles.size() > 7) h += "  (" + String(mediaTop + 1) + "-" + String(std::min<int>(mediaTop + 7, mediaFiles.size())) + ")";
  p4lcd::text(24, 14, h.c_str(), F_TITLE, INK, BLACK);
  if (mediaFiles.empty())
    p4lcd::text(24, 90, mediaKind == 0 && mediaUnsup ? (String(mediaUnsup) + " AVIF/WebP/HEIC photo(s) in Pictures cannot display on this screen. Convert them in place in the web page: Pictures, then Shrink.").c_str()
              : mediaKind == 0 ? "No JPG/PNG in Pictures yet (upload via web page)." : "No MJPEG/AVI in Videos or Movies yet (upload via web page).", F_INFO, WARN, BLACK, 1, 980);
  for (int r = 0; r < 7; r++) {
    int i = mediaTop + r; if (i >= (int)mediaFiles.size()) break;
    Btn b = {24, 70 + r * 64, 816, 56};
    String name = mediaFiles[i]; int sl = name.indexOf('/', 1); if (sl > 0) name = name.substring(sl + 1);
    p4lcd::button(b, name.c_str(), F_BTN, FACE, INK, EDGE);
  }
  p4lcd::button(bUp, "Up", F_BTN, FACE, INK, EDGE);
  p4lcd::button(bDown, "Down", F_BTN, FACE, INK, EDGE);
  p4lcd::button(bClose, "Close", F_BTN, FACE, INK, EDGE);
  p4lcd::text(24, 548, mediaKind == 0 ? "Tap a photo to view it; tap again to come back."
                                      : "Tap to play (MJPEG/AVI + sidecar audio). MOV/MP4 convert on web upload. Tap to stop.", F_INFO, DIM, BLACK, 1, 980);
}
static void openMedia(int kind) {
  mediaKind = kind; mediaFiles.clear(); mediaTop = 0; mediaView = false;
  { FsGuard g;
    if (kind == 0) mediaScanDir("/Pictures", 0);
    else { mediaScanDir("/Videos", 0); mediaScanDir("/Movies", 0); } }
  std::sort(mediaFiles.begin(), mediaFiles.end());
  mediaUnsup = (kind == 0 && mediaFiles.empty()) ? unsupportedPhotoCount() : 0;
  Serial.printf("[media] kind %d: %u files (%d AVIF/WebP/HEIC not displayable)\n", kind, (unsigned)mediaFiles.size(), mediaUnsup);
  mediaOpen = true; drawMedia();
}
static void mediaPlay(int i) {
  if (i < 0 || i >= (int)mediaFiles.size()) return;
  String p = mediaFiles[i], e = p; e.toLowerCase();
  Serial.printf("[media] play %s\n", p.c_str());
  if (mediaKind == 0) {
    if (frameShowPhotoFile(p)) mediaView = true;
    else { drawMedia();
      std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock());
      p4lcd::fill(24, 500, 816, 44, WARN);
      p4lcd::text(36, 508, "Could not display that photo (unsupported JPEG). Shrink it in the web page.", F_INFO, BLACK, WARN, 1, 792); }
    return;
  }
  if (e.endsWith(".mp4") || e.endsWith(".mov")) { drawMedia();
    std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock());
    p4lcd::fill(24, 500, 816, 44, WARN);
    p4lcd::text(36, 508, "MOV/MP4 cannot play on the board - re-upload via the web page (Shrink on) to convert.", F_INFO, BLACK, WARN, 1, 792);
    return; }
  if (!mediaVid.open(p) || !mediaVid.nextFrame()) { mediaVid.close(); drawMedia(); return; }
  mediaView = true; mediaFrameMs = e.indexOf(".15fps.") >= 0 ? 66 : 100; mediaNextAt = millis() + mediaFrameMs;
  String base = p.substring(0, p.lastIndexOf('.'));
  for (const char* ext : {".mp3", ".wav", ".opus"})   // .wav = web-converted MOV/MP4 audio
    if (store->exists(base + ext)) { spkPlayList({base + ext}, 0, false); break; }
}


// ---- voice: mic level + clap commands (no speech model on board; claps are reliable)
static bool voiceOpen = false;
static int voiceLevel = 0; static String voiceMsg;
static void drawVoice() {
  p4lcd::Batch batch;   // compose in shadow, present once (no flicker)
  p4lcd::mirrorOn = false;
  p4lcd::fill(0, 0, p4lcd::W, p4lcd::H, BLACK);
  p4lcd::text(24, 14, "Voice / Mic", F_TITLE, INK, BLACK);
  p4lcd::text(300, 22, "dual mics via ES7210 - clap commands", F_INFO, DIM, BLACK);
  // level meter
  p4lcd::roundRect(124, 180, 776, 54, 16, EDGE);
  int w = voiceLevel < 0 ? 0 : 764 * voiceLevel / 100;
  if (w > 0) p4lcd::roundRect(130, 186, w, 42, 12, voiceLevel > 65 ? WARN : ACCENT);
  p4lcd::fill(124 + 776 * 65 / 100, 172, 4, 70, WARN, false); p4lcd::flush(620, 172, 12, 70);
  String lv = voiceLevel < 0 ? "Mic not answering (ES7210)" : "Level " + String(voiceLevel) + "%  (clap past the red line)";
  p4lcd::text((p4lcd::W - p4lcd::textW(lv.c_str(), F_BTN)) / 2, 260, lv.c_str(), F_BTN, voiceLevel < 0 ? WARN : INK, BLACK);
  p4lcd::text(124, 330, "Clap once:  next track / next page", F_TITLE, INK, BLACK);
  p4lcd::text(124, 384, "Clap twice:  play / pause", F_TITLE, INK, BLACK);
  if (voiceMsg.length())
    p4lcd::text((p4lcd::W - p4lcd::textW(voiceMsg.c_str(), F_TITLE)) / 2, 462, voiceMsg.c_str(), F_TITLE, ACCENT, BLACK);
  p4lcd::button(bClose, "Close", F_BTN, FACE, INK, EDGE);
}
static void voiceTick() {
  static uint32_t lastPoll = 0, clapAt = 0, quietSince = 0;
  static int claps = 0; static bool loud = false;
  if (!voiceOpen || millis() - lastPoll < 40) return;
  lastPoll = millis();
  int lv = spkMicLevel();
  if (lv != voiceLevel) { voiceLevel = lv; drawVoice(); }
  uint32_t now = millis();
  if (lv > 65 && !loud) { loud = true; quietSince = 0;
    if (now - clapAt < 700) claps++; else claps = 1;
    clapAt = now;
  } else if (lv < 35) { loud = false; if (!quietSince) quietSince = now; }
  if (claps && now - clapAt > 750) {   // clap sequence finished
    if (claps >= 2) { spkToggle(); voiceMsg = spkPaused() ? "Paused" : "Playing"; }
    else if (spkActive()) { spkNext(); voiceMsg = "Next track"; }
    else { shelfUiNextPage(); voiceMsg = "Next page"; }
    Serial.printf("[voice] %d clap(s): %s\n", claps, voiceMsg.c_str());
    claps = 0; drawVoice();
  }
}


// ---- weather app: NOAA radio stream, NWS alerts, animated RainViewer radar
static bool wxOpen = false, newsOpen = false, newsCatsOpen = false;
static int radarIdx = 0; static uint32_t radarNextAt = 0;
// minimal PNG decoder (8-bit, color types 0/2/3/4/6) via ROM miniz inflate
#include <miniz.h>
static bool drawPngTile(const uint8_t* png, size_t len, int dx, int dy, int scale, bool fit) {
  // Generic PNG: colour types 0/2/3/4/6, bit depths 1/2/4/8/16, interlaced
  // or not. The old decoder rejected bitDepth != 8 outright, so palette
  // tiles optimised to 1/2/4 bits (common for light basemaps) drew
  // nothing at all -- blank map, dots only.
  if (len < 8 || memcmp(png, "\x89PNG\r\n\x1a\n", 8)) return false;
  int w = 0, h = 0, bitDepth = 0, colorType = 0, interlace = 0;
  uint8_t pal[256][3]; int palN = 0; uint8_t trns[256]; int trnsN = 0;
  static uint8_t* idat = nullptr; static size_t idatCap = 0;
  size_t idatLen = 0;
  for (size_t at = 8; at + 12 <= len;) {
    uint32_t n = png[at] << 24 | png[at+1] << 16 | png[at+2] << 8 | png[at+3];
    const uint8_t* type = png + at + 4; const uint8_t* data = png + at + 8;
    if (at + 12 + n > len) break;
    if (!memcmp(type, "IHDR", 4) && n >= 13) {
      w = data[0] << 24 | data[1] << 16 | data[2] << 8 | data[3];
      h = data[4] << 24 | data[5] << 16 | data[6] << 8 | data[7];
      bitDepth = data[8]; colorType = data[9]; interlace = data[12];
    } else if (!memcmp(type, "PLTE", 4)) { palN = std::min<int>(n / 3, 256); memcpy(pal, data, palN * 3); }
    else if (!memcmp(type, "tRNS", 4)) { trnsN = std::min<int>(n, 256); memcpy(trns, data, trnsN); }
    else if (!memcmp(type, "IDAT", 4)) {
      if (idatLen + n > idatCap) { free(idat); idatCap = idatLen + n + 65536; idat = (uint8_t*)heap_caps_malloc(idatCap, MALLOC_CAP_SPIRAM); if (!idat) return false; }
      memcpy(idat + idatLen, data, n); idatLen += n;
    } else if (!memcmp(type, "IEND", 4)) break;
    at += 12 + n;
  }
  int ch = colorType == 0 ? 1 : colorType == 2 ? 3 : colorType == 3 ? 1 : colorType == 4 ? 2 : colorType == 6 ? 4 : 0;
  if (!w || !h || w > 1024 || h > 1024 || !ch ||
      !(bitDepth == 1 || bitDepth == 2 || bitDepth == 4 || bitDepth == 8 || bitDepth == 16) ||
      (colorType == 3 && bitDepth == 16) || interlace > 1) {
    Serial.printf("[png] unsupported %dx%d depth %d type %d interlace %d\n", w, h, bitDepth, colorType, interlace);
    return false;
  }
  int bitsPerPx = ch * bitDepth;
  auto rowBytes = [&](int pw) { return (pw * bitsPerPx + 7) / 8; };
  // Adam7 passes: x0,y0,dx,dy
  static const int PASS[7][4] = {{0,0,8,8},{4,0,8,8},{0,4,4,8},{2,0,4,4},{0,2,2,4},{1,0,2,2},{0,1,1,2}};
  size_t rawLen = 0;
  if (!interlace) rawLen = (size_t)h * (1 + rowBytes(w));
  else for (auto& p : PASS) {
    int pw = (w - p[0] + p[2] - 1) / p[2], ph = (h - p[1] + p[3] - 1) / p[3];
    if (pw > 0 && ph > 0) rawLen += (size_t)ph * (1 + rowBytes(pw));
  }
  uint8_t* raw = (uint8_t*)heap_caps_malloc(rawLen, MALLOC_CAP_SPIRAM);
  uint8_t* rgba = (uint8_t*)heap_caps_calloc((size_t)w * h, 4, MALLOC_CAP_SPIRAM);
  if (!raw || !rgba) { free(raw); free(rgba); return false; }
  size_t zr = tinfl_decompress_mem_to_mem(raw, rawLen, idat, idatLen, 1 | 4);
  if (zr != rawLen) {
    Serial.printf("[png] inflate %u/%u (%dx%d d%d t%d i%d)\n", (unsigned)zr, (unsigned)rawLen, w, h, bitDepth, colorType, interlace);
    free(raw); free(rgba); return false;
  }
  int filterBpp = std::max(1, bitsPerPx / 8);
  auto sample = [&](const uint8_t* row, int px, int c) -> int {
    int bit = px * bitsPerPx + c * bitDepth;
    if (bitDepth == 8) return row[bit / 8];
    if (bitDepth == 16) return row[bit / 8];            // high byte
    int shift = 8 - bitDepth - (bit % 8);
    int v = (row[bit / 8] >> shift) & ((1 << bitDepth) - 1);
    return v * 255 / ((1 << bitDepth) - 1);              // scale to 8-bit (palette index fixed below)
  };
  size_t at = 0;
  int npass = interlace ? 7 : 1;
  for (int pi = 0; pi < npass; pi++) {
    int x0 = interlace ? PASS[pi][0] : 0, y0 = interlace ? PASS[pi][1] : 0;
    int sx = interlace ? PASS[pi][2] : 1, sy = interlace ? PASS[pi][3] : 1;
    int pw = (w - x0 + sx - 1) / sx, ph = (h - y0 + sy - 1) / sy;
    if (pw <= 0 || ph <= 0) continue;
    int stride = rowBytes(pw);
    for (int y = 0; y < ph; y++) {
      uint8_t* row = raw + at; at += 1 + stride;
      int filter = row[0]; uint8_t* px = row + 1;
      uint8_t* prev = y ? row - stride : nullptr;   // previous row's pixels (filter byte before them)
      for (int i = 0; i < stride; i++) {
        int a = i >= filterBpp ? px[i - filterBpp] : 0, b = prev ? prev[i] : 0;
        int c = (prev && i >= filterBpp) ? prev[i - filterBpp] : 0;
        int v = px[i];
        switch (filter) {
          case 1: v += a; break;
          case 2: v += b; break;
          case 3: v += (a + b) / 2; break;
          case 4: { int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
                    v += (pa <= pb && pa <= pc) ? a : pb <= pc ? b : c; break; }
        }
        px[i] = v & 255;
      }
      for (int x = 0; x < pw; x++) {
        int X = x0 + x * sx, Y = y0 + y * sy;
        uint8_t* o = rgba + ((size_t)Y * w + X) * 4;
        if (colorType == 3) {
          int idx = bitDepth == 8 ? px[x] : sample(px, x, 0) * ((1 << bitDepth) - 1) / 255;
          if (idx < palN) { o[0] = pal[idx][0]; o[1] = pal[idx][1]; o[2] = pal[idx][2]; }
          o[3] = idx < trnsN ? trns[idx] : 255;
        } else if (colorType == 0) {
          o[0] = o[1] = o[2] = sample(px, x, 0); o[3] = 255;
        } else if (colorType == 4) {
          o[0] = o[1] = o[2] = sample(px, x, 0); o[3] = sample(px, x, 1);
        } else {
          o[0] = sample(px, x, 0); o[1] = sample(px, x, 1); o[2] = sample(px, x, 2);
          o[3] = ch == 4 ? sample(px, x, 3) : 255;
        }
      }
    }
  }
  free(raw);
  std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock());
  auto put = [&](int X, int Y, const uint8_t* p) {
    if (X < 0 || X >= p4lcd::W || Y < 0 || Y >= p4lcd::H || p[3] < 24) return;
    uint16_t col = p4lcd::rgb(p[0], p[1], p[2]);
    uint16_t& dst = p4lcd::fb[(size_t)Y * p4lcd::W + X];
    if (p[3] >= 250) dst = col;
    else {
      int a = p[3];
      int r = (((col >> 11) & 31) * a + ((dst >> 11) & 31) * (255 - a)) / 255;
      int g = (((col >> 5) & 63) * a + ((dst >> 5) & 63) * (255 - a)) / 255;
      int b = ((col & 31) * a + (dst & 31) * (255 - a)) / 255;
      dst = (r << 11) | (g << 5) | b;
    }
  };
  if (fit) {
    float sc = std::min((float)(p4lcd::W - 16) / w, (float)(p4lcd::H - 16) / h);
    int dw = std::max(1, (int)(w * sc)), dh = std::max(1, (int)(h * sc));
    int ox = (p4lcd::W - dw) / 2, oy = (p4lcd::H - dh) / 2;
    for (int Y = 0; Y < dh; Y++)
      for (int X = 0; X < dw; X++)
        put(ox + X, oy + Y, rgba + ((size_t)(Y * h / dh) * w + X * w / dw) * 4);
    p4lcd::flush(0, 0, p4lcd::W, p4lcd::H);
  } else {
    for (int y = 0; y < h; y++)
      for (int x = 0; x < w; x++) {
        const uint8_t* p = rgba + ((size_t)y * w + x) * 4;
        for (int yy = 0; yy < scale; yy++)
          for (int xx = 0; xx < scale; xx++)
            put(dx + x * scale + xx, dy + y * scale + yy, p);
      }
    p4lcd::flush(dx, dy, w * scale, h * scale);
  }
  free(rgba);
  return true;
}
static const Btn wxNoaa = {24, 76, 460, 64}, wxRadarBtn = {524, 76, 476, 64}, wxStop = {24, 156, 220, 56};
static void drawWeather() {
  p4lcd::Batch batch;   // compose in shadow, present once (no flicker)
  p4lcd::mirrorOn = false;
  p4lcd::fill(0, 0, p4lcd::W, p4lcd::H, BLACK);
  p4lcd::text(24, 14, "Weather", F_TITLE, INK, BLACK);
  char ev[80], head[240], sev[24];
  bool hasAlert = alertCopy(ev, sizeof ev, head, sizeof head, sev, sizeof sev);
  p4lcd::button(wxNoaa, "NOAA Radio Indianapolis KEC74", F_BTN, FACE, INK, EDGE);
  p4lcd::button(wxRadarBtn, "Radar (animated)", F_BTN, FACE, INK, EDGE);
  p4lcd::button(wxStop, "Stop audio", F_BTN, FACE, INK, EDGE);
  if (hasAlert) {
    p4lcd::fill(264, 156, 736, 56, WARN);
    p4lcd::text(280, 164, (String(ev) + " (" + sev + ")").c_str(), F_BTN, BLACK, WARN, 1, 700);
  } else p4lcd::text(264, 172, "No active NWS alerts for your area.", F_INFO, DIM, BLACK);
  int n = radarCount();
  if (n > 0) {
    const uint8_t* buf; size_t len; uint32_t when;
    p4lcd::fill(256, 228, 512, 340, PLATE, false);
    const uint8_t* bb; size_t bl; int cx = 128, cy = 128;
    if (radarBase(&bb, &bl, &cx, &cy))
      drawPngTile(bb, bl, 256, 228, 2);     // basemap first
    if (radarFrame(radarIdx % n, &buf, &len, &when))
      drawPngTile(buf, len, 256, 228, 2);   // RainViewer precip over it, alpha-blended
    int mx = 256 + cx * 2, my = 228 + cy * 2;
    if (my < 560) { p4lcd::discAA(mx, my, 6, WARN); p4lcd::ringAA(mx, my, 12, WARN, 2); }
    char b[64]; struct tm t; time_t lt = when + (time_t)shelfTzMin() * 60; gmtime_r(&lt, &t);
    snprintf(b, sizeof b, "Radar %d/%d  %d:%02d %s  -  RainViewer / OpenStreetMap / CARTO", radarIdx % n + 1, n,
             t.tm_hour % 12 ? t.tm_hour % 12 : 12, t.tm_min, t.tm_hour < 12 ? "AM" : "PM");
    p4lcd::text((p4lcd::W - p4lcd::textW(b, F_INFO)) / 2, 540, b, F_INFO, DIM, BLACK);
  } else {
    p4lcd::text(24, 300, "Tap Radar to load animated RainViewer frames for your area.", F_INFO, DIM, BLACK);
    p4lcd::text(24, 340, "NOAA stream is a volunteer wxradio.org relay - not for life-safety alerts.", F_INFO, DIM, BLACK);
  }
  p4lcd::button(bClose, "Close", F_BTN, FACE, INK, EDGE);
}
// ---- news app: AP headlines (NPR/BBC fallback), categories excluded in Settings
static char newsItems[NEWS_MAX][NEWS_LEN]; static int newsItemN = 0; static char newsSrcName[24] = "";
static int newsSel = -1;
static void drawNews() {
  newsItemN = newsCopy(newsItems, NEWS_MAX, newsSrcName, sizeof newsSrcName);
  std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock());
  p4lcd::mirrorOn = false;
  p4lcd::fill(0, 0, p4lcd::W, p4lcd::H, BLACK);
  p4lcd::text(24, 14, (String("News - ") + (newsSrcName[0] ? newsSrcName : "headlines")).c_str(), F_TITLE, INK, BLACK);
  if (!newsItemN) p4lcd::text(24, 90, "Getting headlines (AP via Flipboard RSS, NPR/BBC fallback)...", F_INFO, DIM, BLACK);
  if (newsSel >= 0 && newsSel < newsItemN) {
    // reader view: headline big (full story on the web)
    String t = newsItems[newsSel]; int y = 110; String line, word;
    auto flush = [&]() { if (line.length()) { p4lcd::text(40, y, line.c_str(), F_TITLE, INK, BLACK, 1, 944); y += 44; line = ""; } };
    for (size_t i = 0; i <= t.length(); i++) {
      if (i == t.length() || t[i] == ' ') {
        String cand = line.length() ? line + " " + word : word;
        if (p4lcd::textW(cand.c_str(), F_TITLE) > 944 && line.length()) { flush(); line = word; } else line = cand;
        word = "";
      } else word += t[i];
    }
    flush();
    p4lcd::text(40, y + 30, "Full story: apnews.com (headlines via AP's Flipboard RSS).", F_INFO, DIM, BLACK);
    p4lcd::button({24, 516, 220, 64}, "Back", F_BTN, FACE, INK, EDGE);
  } else {
    for (int i = 0; i < newsItemN && i < 7; i++) {
      Btn b = {24, 70 + i * 64, 816, 56};  // 816: clear of Close
      p4lcd::button(b, newsItems[i], F_BTN, FACE, INK, EDGE);
    }
  }
  p4lcd::button(bClose, "Close", F_BTN, FACE, INK, EDGE);
}
static const char* NEWS_CATS[7] = {"Politics","Sports","Business","Entertainment","Health/Science","World","US/Local"};
static void drawNewsCats() {
  Preferences pr; int excl = 0;
  if (pr.begin("shelfui", true)) { excl = pr.getInt("newscat", 0); pr.end(); }
  p4lcd::Batch batch;
  p4lcd::mirrorOn = false;
  p4lcd::fill(0, 0, p4lcd::W, p4lcd::H, BLACK);
  p4lcd::text(24, 14, "Exclude news categories", F_TITLE, INK, BLACK);
  for (int i = 0; i < 7; i++) {
    Btn b = {24, 70 + i * 62, 700, 54};
    bool off = excl & (1 << i);
    p4lcd::button(b, (String(NEWS_CATS[i]) + (off ? "   -   EXCLUDED" : "   -   shown")).c_str(),
                  F_BTN, off ? WARN : FACE, off ? BLACK : INK, EDGE);
  }
  p4lcd::text(24, 512, "Tap to toggle. Applies at next headline fetch.", F_INFO, DIM, BLACK);
  p4lcd::button(bClose, "Close", F_BTN, FACE, INK, EDGE);
}


// ---- History / Joke of the Day / Comic: own screens, Close back to Apps
// (they used to jump to the main-page carousel slide, stranding the user
// on the main screen; Wayne 2026-12-20).
static int dailyOpen = 0;   // 0 none, 1 History, 2 Joke, 3 Comic
static uint32_t dailyDrawnAt = 0;
static int wrapDaily(int x, int y, int maxW, const String& s, const uint8_t* f, uint16_t c, int lh, int maxY) {
  String line, word;
  auto flush = [&]() { if (line.length() && y < maxY) { p4lcd::text(x, y, line.c_str(), f, c, BLACK, 1, maxW); y += lh; line = ""; } };
  for (size_t i = 0; i <= s.length(); i++) {
    if (i == s.length() || s[i] == ' ') {
      String cand = line.length() ? line + " " + word : word;
      if (p4lcd::textW(cand.c_str(), f) > maxW && line.length()) { flush(); line = word; } else line = cand;
      word = "";
    } else word += s[i];
  }
  flush(); return y;
}
static void drawDaily() {
  dailyDrawnAt = millis();
  if (dailyOpen == 3) {   // Comic: the Sunday page artwork itself
    char title[128];
    if (sundayComicReady(title, sizeof title) && frameShowPhotoFile("/.shelf/sunday-comic.jpg")) {
      std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock());
      p4lcd::mirrorOn = false;
      p4lcd::fill(0, 0, p4lcd::W, 64, BLACK);
      p4lcd::text(24, 14, "Sunday Comic", F_TITLE, INK, BLACK);
      p4lcd::text(320, 24, title, F_INFO, DIM, BLACK, 1, 520);
      p4lcd::button({860, 8, 140, 52}, "Close", F_BTN, FACE, INK, EDGE);
      p4lcd::text(24, 566, "Little Nemo in Slumberland - Winsor McCay, public domain via Wikimedia Commons. New page every Sunday.", F_INFO, DIM, BLACK, 1, 976);
      return;
    }
  }
  p4lcd::Batch batch;
  p4lcd::mirrorOn = false;
  p4lcd::fill(0, 0, p4lcd::W, p4lcd::H, BLACK);
  if (dailyOpen == 1) {
    time_t lt = time(nullptr) + (time_t)shelfTzMin() * 60; struct tm tmv; gmtime_r(&lt, &tmv);
    static const char* MON[12] = {"January","February","March","April","May","June","July","August","September","October","November","December"};
    char b[64]; snprintf(b, sizeof b, "On This Day - %s %d", MON[tmv.tm_mon], tmv.tm_mday);
    p4lcd::text(24, 14, b, F_TITLE, INK, BLACK);
    static char ev[HIST_MAX][HIST_LEN]; int n = historyCopy(ev, HIST_MAX);
    if (!n) p4lcd::text(24, 110, "Getting history (Wikipedia onthisday)...", F_INFO, DIM, BLACK);
    int y = 84;
    for (int i = 0; i < n && y < 520; i++) {
      p4lcd::discAA(40, y + 12, 5, i % 2 ? WARN : ACCENT);
      y = wrapDaily(64, y, 920, ev[i], F_INFO, INK, 27, 540) + 12;
    }
  } else if (dailyOpen == 2) {
    p4lcd::text(24, 14, "Joke of the Day", F_TITLE, INK, BLACK);
    char title[96], alt[320]; int num = 0;
    if (!comicCopy(title, sizeof title, alt, sizeof alt, &num))
      p4lcd::text(24, 110, "Getting today's joke (xkcd)...", F_INFO, DIM, BLACK);
    else {
      char b[32]; snprintf(b, sizeof b, "xkcd #%d", num);
      p4lcd::text(24, 64, b, F_INFO, WARN, BLACK);
      int y = wrapDaily(40, 110, 944, title, F_TITLE, INK, 40, 300);
      wrapDaily(40, y + 20, 944, alt, F_INFO, DIM, 27, 520);
      p4lcd::text(24, 556, "xkcd.com - CC BY-NC 2.5 (title + alt text; art on the web)", F_INFO, DIM, BLACK);
    }
  } else {
    p4lcd::text(24, 14, "Sunday Comic", F_TITLE, INK, BLACK);
    p4lcd::text(24, 110, sundayComicBusy() ? "Fetching this Sunday's cartoon page (Little Nemo, Wikimedia Commons)..."
                                           : "No Sunday page cached yet - check Wi-Fi, then reopen Comic.", F_INFO, DIM, BLACK, 1, 976);
  }
  p4lcd::button(bClose, "Close", F_BTN, FACE, INK, EDGE);
}

// ---- touches
static int pressedId = -1;                                       // what the finger went down on
static int pressX = -1, pressY = -1;                             // where it went down (release-hit tolerance)
static bool fingerOnPage = false, swallow = false;
// Touch ID map (keep ranges disjoint; range IDs are base+index):
//   0-7 music buttons (M_*), 20-25 settings categories, 26 settings Back,
//   27 Photo Slide, 28 eQSL QTH nickname, 100-149 singletons, 150-155 Kiwi freq steps,
//   160-164 digi modes, 200-207 song/radio rows, 300-322 book rows+search,
//   400-416 app tiles, 500-520 media/news rows (+20 = news back).
//   New singletons: use 28-99. (ID_RADIO/ID_BOOKS keep their values even
//   though Radio/Books left the front page: Books is still a Settings
//   control, and renumbering the 100s would churn every ID after them.)
enum { ID_SETCAT = 20, ID_SETBACK = 26, ID_PHOTOSLIDE = 27, ID_EQQTH = 28, ID_UPDCHECK = 29, ID_UPDINSTALL = 30, ID_EQREDL = 31, ID_WXZIP = 32, ID_HAMREF = 33, ID_LOGBAND = 34, ID_LOGMODE = 35, ID_LOGADD = 36, ID_RSTART = 37, ID_TTSACC = 38, ID_MORSEMODE = 40, ID_MORSEPLAY = 41, ID_MORSENEXT = 42, ID_MORSEREVEAL = 43, ID_MORSEWPM = 44, ID_DXHOST = 45, ID_DXPORT = 46, ID_DXCALL = 47, ID_APRSMODE = 48, ID_RADIOSEARCH = 49, ID_RADIOCAT = 50, ID_RADIOUPDATE = 51, ID_LOCALUPDATE = 61, ID_VIZSTYLE = 52, ID_VIZROW = 53, ID_TEMPDN = 59, ID_TEMPUP = 60, ID_NEXT = 100, ID_HOLD, ID_WEB, ID_OFF, ID_UP, ID_DOWN, ID_ALL, ID_SHUFALL, ID_CLOSE, ID_RADIO, ID_MUTE, ID_SAVER, ID_SET, ID_SSID, ID_PASS, ID_SAVE, ID_FORGET, ID_THEME, ID_FRAME, ID_HOT, ID_EQCALL, ID_EQPASS, ID_EQFRAME, ID_EQDL, ID_KIWI, ID_KSTATION, ID_KMODE, ID_KBW, ID_KPLAY, ID_BOOKS, ID_RPREV, ID_RNEXT, ID_RREAD, ID_APPS, ID_WXNOAA, ID_WXRADAR, ID_WXSTOP, ID_WXALERT, ID_NEWSCATS, ID_KCALL, ID_SAVERPICK, ID_RESET, ID_DIGI, ID_DIGIBAND, ID_DIGICLEAR, ID_KBAND, ID_MASTER, ID_MASTERYES, ID_MASTERNO, ID_REBOOT = 149, ID_DIGIMODE = 160, ID_KF = 150, ID_ROW = 200, ID_BROW = 300, ID_APP = 400, ID_MROW = 500, ID_SONGCHIP = 600, ID_AZ = 610, ID_GAME = 700 };
// ID audit guards: every range must stay disjoint from its neighbours, so a
// future ID inserted in the 100s (shifting the rest) fails the build instead
// of silently aliasing another control (Download eQSL vs Master Reset).
static_assert(M_SHUF < ID_SETCAT && ID_SETCAT + 6 <= ID_SETBACK && ID_PHOTOSLIDE < ID_EQQTH && ID_EQREDL < ID_NEXT, "touch ID ranges overlap");
static_assert(ID_NEXT <= ID_EQDL && ID_EQDL < ID_MASTER && ID_MASTER < ID_REBOOT && ID_REBOOT < ID_KF, "touch ID ranges overlap");
static_assert(ID_KF + 6 <= ID_DIGIMODE && ID_DIGIMODE + DIGI_NMODES <= ID_ROW, "touch ID ranges overlap");
static_assert(ID_ROW + ROWS <= ID_BROW && ID_BROW + 23 <= ID_APP && ID_APP + NAPPS <= ID_MROW, "touch ID ranges overlap");
static_assert(ID_MROW + 21 <= ID_SONGCHIP && ID_SONGCHIP + 4 <= ID_AZ && ID_AZ + 9 < ID_GAME && ID_GAME + 256 < 1000, "touch ID ranges overlap");
static int hit(int x, int y) {
  if (gameIsOpen() && !masterStep) { int gc = gameHit(x, y); return gc < 0 ? -1 : ID_GAME + gc; }
  if (masterStep) {
    if (p4lcd::inBtn(mbCancel, x, y)) return ID_MASTERNO;
    if (p4lcd::inBtn(mbYes, x, y)) return ID_MASTERYES;
    return -1;
  }
  if (kbOpen || frameOpen) return -1;
  if (readerOpen) {
    if (p4lcd::inBtn(rbClose,x,y)) return ID_CLOSE;
    if (p4lcd::inBtn(rbPrev,x,y)) return ID_RPREV;
    if (p4lcd::inBtn(rbNext,x,y)) return ID_RNEXT;
    if (p4lcd::inBtn(rbRead,x,y)) return ID_RREAD;
    if (p4lcd::inBtn(rbStart,x,y)) return ID_RSTART;
    return -1;
  }
  if (booksOpen) {
    if (p4lcd::inBtn(bClose,x,y)) return ID_CLOSE;
    if (p4lcd::inBtn({300,10,330,56},x,y)) return ID_BROW + 20;   // search LibriVox
    if (p4lcd::inBtn({646,10,354,56},x,y)) return ID_BROW + 21;   // search Gutenberg
    if (bookResults) {
      if (p4lcd::inBtn({24,516,260,64},x,y)) return ID_BROW + 22; // my books
      int n = booksSearchCount();
      for (int i = 0; i < n && i < 6; i++)
        if (p4lcd::inBtn({24, 108 + i * 68, 816, 60}, x, y)) return ID_BROW + i;
    } else {
      for (size_t i = 0; i < bookPaths.size() && i < 6; i++)
        if (p4lcd::inBtn({24, 108 + (int)i * 68, 816, 60}, x, y)) return ID_BROW + (int)i;
    }
    return -1;
  }
  if (digiOpen) {
    if (p4lcd::inBtn({836, 516, 164, 56}, x, y)) return ID_CLOSE;
    for (int i = 0; i < DIGI_NMODES; i++) if (p4lcd::inBtn({24 + i * 160, 58, 148, 52}, x, y)) return ID_DIGIMODE + i;
    if (p4lcd::inBtn({836, 58, 164, 52}, x, y)) return ID_DIGIBAND;
    if (p4lcd::inBtn({24, 516, 200, 56}, x, y)) return ID_DIGICLEAR;
    if (p4lcd::inBtn({240, 516, 260, 56}, x, y)) return ID_KPLAY;
    return -1;
  }
  if (kiwiOpen) {
    if (p4lcd::inBtn(bClose, x, y)) return ID_CLOSE;
    if (p4lcd::inBtn(kbDigi, x, y)) return ID_DIGI;
    for (int i = 0; i < 6; i++) if (p4lcd::inBtn(kbF[i], x, y)) return ID_KF + i;
    if (p4lcd::inBtn(kbMode, x, y)) return ID_KMODE;
    if (p4lcd::inBtn(kbBw, x, y)) return ID_KBW;
    if (p4lcd::inBtn(kbStation, x, y)) return ID_KSTATION;
    if (p4lcd::inBtn(kbBand, x, y)) return ID_KBAND;
    if (p4lcd::inBtn(kbPlay, x, y)) return ID_KPLAY;
    if (p4lcd::inBtn(kbStop, x, y)) return M_STOP;
    return -1;
  }
  if (localOpen) {
    if (p4lcd::inBtn(bClose, x, y)) return ID_CLOSE;
    if (p4lcd::inBtn(bUp, x, y)) return ID_UP;
    if (p4lcd::inBtn(bDown, x, y)) return ID_DOWN;
    if (p4lcd::inBtn(localUpdateBtn, x, y)) return ID_LOCALUPDATE;
    return -1;
  }
  if (radioOpen) {
    if (p4lcd::inBtn(bClose, x, y)) return ID_CLOSE;
    if (p4lcd::inBtn(bStop2, x, y)) return M_STOP;
    if (p4lcd::inBtn(bUp, x, y)) return ID_UP;
    if (p4lcd::inBtn(bDown, x, y)) return ID_DOWN;
    if (p4lcd::inBtn(bKiwi, x, y)) return ID_KIWI;
    if (p4lcd::inBtn(radioSearchBtn, x, y)) return ID_RADIOSEARCH;
    if (p4lcd::inBtn(radioCatBtn, x, y)) return ID_RADIOCAT;
    if (p4lcd::inBtn(radioUpdateBtn, x, y)) return ID_RADIOUPDATE;
    for (int r = 0; r < 6 && radioTop + r < radioCount(); r++) if (p4lcd::inBtn(rowBtn(r), x, y)) return ID_ROW + r;
    return -1;
  }
  if (listOpen) {
    // Hit areas audited against drawList geometry (2026-12-20: "touch seems
    // wrong"): drawn rects matched, but the 6-10 px gaps between rows,
    // chips, A-Z rail and side buttons were dead zones, and a tap that
    // drifted a few px before lift-off was dropped. Expand each hit rect
    // to fill its gap (drawn size unchanged); nearest control wins.
    auto hitPad = [&](Btn b, int pad) {
      return x >= b.x - pad && x < b.x + b.w + pad && y >= b.y - pad && y < b.y + b.h + pad;
    };
    if (hitPad(bUp, 5)) return ID_UP;
    if (hitPad(bDown, 5)) return ID_DOWN;
    if (hitPad(bAll, 5)) return ID_ALL;
    if (hitPad(bShufAll, 5)) return ID_SHUFALL;
    if (hitPad(bClose, 5)) return ID_CLOSE;
    for (int i = 0; i < 4; i++) if (hitPad({400 + i * 152, 8, 144, 44}, 4)) return ID_SONGCHIP + i;
    for (int i = 0; i < 9; i++) if (hitPad({792, RY + i * 52, 56, 46}, 3)) return ID_AZ + i;
    int total = (songView == 1 || songView == 2) ? (int)songCats.size() : (int)songs.size();
    for (int r = 0; r < ROWS; r++) {
      Btn b = rowBtn(r); b.h = RH;                    // full row pitch, no dead gap
      if (listTop + r < total && p4lcd::inBtn(b, x, y)) return ID_ROW + r;
    }
    return -1;
  }
  if (newsCatsOpen) {
    if (p4lcd::inBtn(bClose, x, y)) return ID_CLOSE;
    for (int i = 0; i < 7; i++) if (p4lcd::inBtn({24, 70 + i * 62, 700, 54}, x, y)) return ID_MROW + i;
    return -1;
  }
  if (newsOpen) {
    if (p4lcd::inBtn(bClose, x, y)) return ID_CLOSE;
    if (newsSel >= 0 && p4lcd::inBtn({24, 516, 220, 64}, x, y)) return ID_MROW + 20;
    if (newsSel < 0) for (int i = 0; i < newsItemN && i < 7; i++)
      if (p4lcd::inBtn({24, 70 + i * 64, 816, 56}, x, y)) return ID_MROW + i;
    return -1;
  }
  if (wxOpen) {
    if (p4lcd::inBtn(bClose, x, y)) return ID_CLOSE;
    if (p4lcd::inBtn(wxNoaa, x, y)) return ID_WXNOAA;
    if (p4lcd::inBtn(wxRadarBtn, x, y)) return ID_WXRADAR;
    if (p4lcd::inBtn(wxStop, x, y)) return ID_WXSTOP;
    return -1;
  }
  if (voiceOpen) {
    if (p4lcd::inBtn(bClose, x, y)) return ID_CLOSE;
    return -1;
  }
  if (dailyOpen) {
    if (p4lcd::inBtn(dailyOpen == 3 ? Btn{860, 8, 140, 52} : bClose, x, y)) return ID_CLOSE;
    return -1;
  }
  if (hamOpen >= 0) {
    if (p4lcd::inBtn(hamClose, x, y)) return ID_CLOSE;
    if (p4lcd::inBtn(hamRefresh, x, y)) return ID_HAMREF;
    if ((hamOpen == HAM_APRS || hamOpen == HAM_SAT) && p4lcd::inBtn(hamModeBtn, x, y)) return ID_APRSMODE;
    return -1;
  }
  if (logOpen) {
    if (p4lcd::inBtn(bClose, x, y)) return ID_CLOSE;
    if (p4lcd::inBtn(logBandBtn, x, y)) return ID_LOGBAND;
    if (p4lcd::inBtn(logModeBtn, x, y)) return ID_LOGMODE;
    if (p4lcd::inBtn(logAddBtn, x, y)) return ID_LOGADD;
    return -1;
  }
  if (morseOpen) {
    if (p4lcd::inBtn(bClose, x, y)) return ID_CLOSE;
    if (p4lcd::inBtn(morseModeBtn, x, y)) return ID_MORSEMODE;
    if (p4lcd::inBtn(morsePlayBtn, x, y)) return ID_MORSEPLAY;
    if (p4lcd::inBtn(morseNextBtn, x, y)) return ID_MORSENEXT;
    if (p4lcd::inBtn(morseRevealBtn, x, y)) return ID_MORSEREVEAL;
    if (p4lcd::inBtn(morseWpmBtn, x, y)) return ID_MORSEWPM;
    if (morseMode == 0) {
      std::string set = morseIcr.set();
      for (size_t i = 0; i < set.size() && i < 24; i++)
        if (p4lcd::inBtn(morseAnsBtn((int)i), x, y)) return ID_MROW + (int)i;
    }
    return -1;
  }
  if (mediaOpen) {
    if (p4lcd::inBtn(bClose, x, y)) return ID_CLOSE;
    if (p4lcd::inBtn(bUp, x, y)) return ID_UP;
    if (p4lcd::inBtn(bDown, x, y)) return ID_DOWN;
    for (int r = 0; r < 7 && mediaTop + r < (int)mediaFiles.size(); r++)
      if (p4lcd::inBtn({24, 70 + r * 64, 816, 56}, x, y)) return ID_MROW + r;
    return -1;
  }
  if (setOpen) {   // after every child overlay (news cats, weather alert, books...)
    if (setPage == 0) {
      if (p4lcd::inBtn(sbBack,x,y)) return ID_CLOSE;
      for (int i = 0; i < 6; i++) if (p4lcd::inBtn(sbCat[i],x,y)) return ID_SETCAT + i;
      return -1;
    }
    if (p4lcd::inBtn(sbBack,x,y)) return ID_SETBACK;
    switch (setPage) {
      case 1:
        if (p4lcd::inBtn(sbSsid,x,y)) return ID_SSID;
        if (p4lcd::inBtn(sbPass,x,y)) return ID_PASS;
        if (p4lcd::inBtn(sbSave,x,y)) return ID_SAVE;
        if (p4lcd::inBtn(sbForget,x,y)) return ID_FORGET;
        if (p4lcd::inBtn(sbHot,x,y)) return ID_HOT;
        break;
      case 2:
        if (p4lcd::inBtn(sbTheme,x,y)) return ID_THEME;
        if (p4lcd::inBtn(sbSaverPick,x,y)) return ID_SAVERPICK;
        if (p4lcd::inBtn(sbFrame,x,y)) return ID_FRAME;
        if (p4lcd::inBtn(sbBooks,x,y)) return ID_BOOKS;
        if (p4lcd::inBtn(sbVizStyle,x,y)) return ID_VIZSTYLE;
        if (p4lcd::inBtn(sbTempDn,x,y)) return ID_TEMPDN;
        if (p4lcd::inBtn(sbTempUp,x,y)) return ID_TEMPUP;
        break;
      case 7:
        for (int i = 0; i < 6; i++) if (p4lcd::inBtn(sbVizRow[i],x,y)) return ID_VIZROW + i;
        break;
      case 3:
        if (p4lcd::inBtn(sbMute,x,y)) return ID_MUTE;
        if (p4lcd::inBtn(sbVolDn,x,y)) return M_VDN;
        if (p4lcd::inBtn(sbVolUp,x,y)) return M_VUP;
        if (p4lcd::inBtn(sbTtsAcc,x,y)) return ID_TTSACC;
        break;
      case 4:
        if (p4lcd::inBtn(sbEqCall,x,y)) return ID_EQCALL;
        if (p4lcd::inBtn(sbEqPass,x,y)) return ID_EQPASS;
        if (p4lcd::inBtn(sbEqQth,x,y)) return ID_EQQTH;
        if (p4lcd::inBtn(sbKiwiCall,x,y)) return ID_KCALL;
        if (p4lcd::inBtn(sbEqFrame,x,y)) return ID_EQFRAME;
        if (p4lcd::inBtn(sbEqDl,x,y)) return ID_EQDL;
        if (p4lcd::inBtn(sbEqRedl,x,y)) return ID_EQREDL;
        if (p4lcd::inBtn(sbDxHost,x,y)) return ID_DXHOST;
        if (p4lcd::inBtn(sbDxPort,x,y)) return ID_DXPORT;
        if (p4lcd::inBtn(sbDxCall,x,y)) return ID_DXCALL;
        break;
      case 5:
        if (p4lcd::inBtn(sbWxAlert,x,y)) return ID_WXALERT;
        if (p4lcd::inBtn(sbNewsCats,x,y)) return ID_NEWSCATS;
        if (p4lcd::inBtn(sbWxZip,x,y)) return ID_WXZIP;
        break;
      default:   // 6 System
        if (p4lcd::inBtn(sbReboot,x,y)) return ID_REBOOT;
        if (p4lcd::inBtn(sbReset,x,y)) return ID_RESET;
        if (p4lcd::inBtn(sbMaster,x,y)) return ID_MASTER;
        if (p4lcd::inBtn(sbUpdCheck,x,y)) return ID_UPDCHECK;
        if (p4lcd::inBtn(sbUpdInstall,x,y)) return ID_UPDINSTALL;
        break;
    }
    return -1;
  }
  if (appsOpen) {
    if (p4lcd::inBtn(appClose, x, y)) return ID_CLOSE;
    if (appMenu == 4) {   // Games paging (IDs just past the tile range)
      if (p4lcd::inBtn({24, 534, 150, 56}, x, y)) return ID_APP + NAPPS;
      if (p4lcd::inBtn({190, 534, 150, 56}, x, y)) return ID_APP + NAPPS + 1;
    }
    int n; menuTiles(appMenu, &n);
    int shown = appMenu == 4 ? min(GAMES_PER_PAGE, n - gamesPage * GAMES_PER_PAGE) : n;
    for (int i = 0; i < shown; i++) if (p4lcd::inBtn(appTileBtn(i), x, y)) return ID_APP + i;
    return -1;
  }
  if (p4lcd::inBtn(bApps, x, y)) return ID_APPS;
  if (p4lcd::inBtn(bNext, x, y)) return ID_NEXT;
  if (p4lcd::inBtn(bHold, x, y)) return ID_HOLD;
  if (p4lcd::inBtn(bWeb, x, y)) return ID_WEB;
  if (p4lcd::inBtn(bOff, x, y)) return ID_OFF;
  if (p4lcd::inBtn(bSaver, x, y)) return ID_SAVER;
  if (p4lcd::inBtn(bPhotoSlide, x, y)) return ID_PHOTOSLIDE;
  if (p4lcd::inBtn(bSet, x, y)) return ID_SET;
  if (x >= 692 && x < 1000 && y >= 342 && y < 364) return ID_MUTE;
  for (int i = 0; i < 8; i++) if (p4lcd::inBtn(bm[i], x, y)) return i;
  return -1;
}
static void drawId(int id, bool pressed) {
  if (id < 0) return;
  // App tiles only while the launcher itself is the top screen (child apps
  // keep appsOpen set underneath them).
  bool childOpen = setOpen || kbOpen || booksOpen || readerOpen || kiwiOpen || radioOpen || listOpen ||
                   mediaOpen || digiOpen || newsCatsOpen || newsOpen || wxOpen || voiceOpen || dailyOpen || saverOpen || masterStep ||
                   hamOpen >= 0 || logOpen || morseOpen || gameIsOpen();
  if (id >= ID_APP && id < ID_APP + NAPPS && appsOpen && !childOpen) { drawAppTile(id - ID_APP, pressed); return; }
  if (listOpen && id >= ID_ROW && id < ID_ROW + ROWS) { drawRow(id - ID_ROW, pressed); return; }
  if (childOpen || appsOpen) return;   // overlays redraw whole after act; no main-screen paint-over
  if (id < 8) drawM(id, pressed);
  else if (id == ID_APPS) drawSide(bApps, pressed);
  else if (id == ID_NEXT) drawSide(bNext, pressed);
  else if (id == ID_HOLD) drawSide(bHold, pressed);
  else if (id == ID_WEB) drawSide(bWeb, pressed);
  else if (id == ID_OFF) drawSide(bOff, pressed);
  else if (id == ID_SAVER) drawSide(bSaver, pressed);
  else if (id == ID_PHOTOSLIDE) drawSide(bPhotoSlide, pressed);
  else if (id == ID_SET) drawSide(bSet, pressed);
  else if (id == ID_MUTE) drawViz();
  else if (id >= ID_ROW && id < ID_ROW + ROWS) drawRow(id - ID_ROW, pressed);
  else {
    const Btn& b = id == ID_UP ? bUp : id == ID_DOWN ? bDown : id == ID_ALL ? bAll : id == ID_SHUFALL ? bShufAll : bClose;
    const char* t = id == ID_UP ? "Up" : id == ID_DOWN ? "Down" : id == ID_ALL ? "Play all" : id == ID_SHUFALL ? "Shuffle" : "Close";
    p4lcd::button(b, t, F_BTN, pressed ? INK : FACE, pressed ? BLACK : INK, EDGE);
  }
}
static const char* idName(int id) {
  if (id >= ID_DIGIMODE && id < ID_DIGIMODE + DIGI_NMODES) return digiModeName(id - ID_DIGIMODE);
  if (id >= ID_SETCAT && id < ID_SETCAT + 6) return SET_CATS[id - ID_SETCAT];
  switch (id) {
    case M_SONGS: return "Songs"; case M_PREV: return "Prev"; case M_PLAY: return "Play/Pause";
    case M_NEXT: return "Next"; case M_STOP: return "Stop"; case M_VDN: return "Vol-";
    case M_VUP: return "Vol+"; case M_SHUF: return "Shuffle";
    case ID_APPS: return "Apps"; case ID_NEXT: return "Next page"; case ID_HOLD: return "Hold page";
    case ID_WEB: return "Web address"; case ID_OFF: return "Screen off";
    case ID_RADIO: return "Radio"; case ID_SAVER: return "Visualizer";
    case ID_PHOTOSLIDE: return "Photo Slide";
    case ID_RPREV: return "Reader prev"; case ID_RNEXT: return "Reader next"; case ID_RREAD: return "Read aloud"; case ID_RSTART: return "Read aloud restart"; case ID_TTSACC: return "Read aloud voice";
    case ID_WXNOAA: return "NOAA radio"; case ID_WXRADAR: return "Radar"; case ID_WXSTOP: return "Wx stop audio";
    case ID_SET: return "Settings"; case ID_THEME: return "Theme"; case ID_FRAME: return "Photo Frame";
    case ID_SSID: return "Wi-Fi name"; case ID_PASS: return "Wi-Fi pass"; case ID_SAVE: return "Save Wi-Fi"; case ID_FORGET: return "Forget Wi-Fi"; case ID_HOT: return "Hotspot"; case ID_EQCALL: return "eQSL call"; case ID_EQPASS: return "eQSL pass"; case ID_EQQTH: return "eQSL QTH nickname"; case ID_EQFRAME: return "eQSL Frame"; case ID_EQDL: return "Download eQSL"; case ID_EQREDL: return "Re-download eQSL"; case ID_BOOKS: return "Books"; case ID_KIWI: return "KiwiSDR"; case ID_KSTATION: return "Kiwi station"; case ID_KMODE: return "Kiwi mode"; case ID_KBW: return "Kiwi BW"; case ID_KPLAY: return "Kiwi play"; case ID_MUTE: return "Speaker on/off";
    case ID_RESET: return "Reset"; case ID_KCALL: return "Kiwi callsign"; case ID_SAVERPICK: return "Saver picker"; case ID_MASTER: return "Master Reset"; case ID_MASTERYES: return "Master confirm"; case ID_MASTERNO: return "Master cancel"; case ID_REBOOT: return "Reboot"; case ID_KBAND: return "Kiwi band"; case ID_DIGI: return "Digi"; case ID_DIGIBAND: return "Digi band"; case ID_DIGICLEAR: return "Digi clear";
    case ID_SETBACK: return "Settings back"; case ID_UPDCHECK: return "Check for update"; case ID_UPDINSTALL: return "Install update"; case ID_WXALERT: return "Wx alert alarm"; case ID_NEWSCATS: return "News categories"; case ID_WXZIP: return "Weather ZIP code"; case ID_DXHOST: return "DX cluster host"; case ID_DXPORT: return "DX cluster port"; case ID_DXCALL: return "DX cluster callsign"; case ID_APRSMODE: return "Map/List"; case ID_RADIOSEARCH: return "Radio search"; case ID_RADIOCAT: return "Radio category"; case ID_RADIOUPDATE: return "Update Channels";
    case ID_UP: return "List Up"; case ID_DOWN: return "List Down";
    case ID_ALL: return "Play all"; case ID_SHUFALL: return "Shuffle all"; case ID_CLOSE: return "Close";
    default: return id >= ID_GAME && id < ID_GAME + 256 ? "Game" : id >= ID_SONGCHIP && id < ID_SONGCHIP + 4 ? "Songs view" : id >= ID_AZ && id < ID_AZ + 9 ? "A-Z jump" : id >= ID_MROW && id <= ID_MROW + 20 ? "Media row" : id >= ID_APP && id < ID_APP + NAPPS ? "App tile" : id >= ID_BROW && id <= ID_BROW + 22 ? "Book row" : id >= ID_ROW && id < ID_ROW + ROWS ? "Row" : id >= ID_KF && id < ID_KF + 6 ? "Kiwi freq" : "none";
  }
}
static void act(int id) {
  if (id >= ID_GAME && id < ID_GAME + 256) {
    int gc = id - ID_GAME;
    if (gc == 1) { gameClose(); drawLauncher(); }   // Close: back to Games submenu
    else gameAct(gc);
    return;
  }
  if (id >= ID_SETCAT && id < ID_SETCAT + 6) {
    setPage = id - ID_SETCAT + 1; rebootArmAt = resetArmAt = updArmAt = 0; drawSettings(); return;
  }
  switch (id) {
    case ID_SETBACK: setPage = setPage == 7 ? 2 : 0; rebootArmAt = resetArmAt = updArmAt = 0; drawSettings(); return;
    case ID_VIZSTYLE: vizLoadSettings(); setPage = 7; drawSettings(); return;
    case ID_TEMPDN: shelfSetTempOffsetC(shelfTempOffsetC() - 0.5f); drawSettings(); return;
    case ID_TEMPUP: shelfSetTempOffsetC(shelfTempOffsetC() + 0.5f); drawSettings(); return;
    case ID_VIZROW: case ID_VIZROW+1: case ID_VIZROW+2: case ID_VIZROW+3: case ID_VIZROW+4: case ID_VIZROW+5: {
      int r = id - ID_VIZROW;
      if (r == 0) vizPalUser = (vizPalUser + 1) & 7;
      else if (r == 1) { vizMeterStyle = (vizMeterStyle + 1) % 3; meterCacheKey = ""; }
      else if (r == 2) vizShowGain = !vizShowGain;
      else if (r == 3) vizShowSpeed = !vizShowSpeed;
      else if (r == 4) vizShowSmooth = !vizShowSmooth;
      else vizShowPal = !vizShowPal;
      vizSaveSettings(); drawSettings(); return; }
    case M_SONGS: openList(); return;
    case M_PREV: spkPrev(); break;
    case M_PLAY: if (!spkActive() && spkCount() == 0) { openList(); return; } spkToggle(); break;
    case M_NEXT: spkNext(); break;
    case M_STOP: spkStop(); break;
    case M_VDN: spkSetVol(spkVol() - 5); break;
    case M_VUP: spkSetVol(spkVol() + 5); break;
    case M_SHUF: spkSetShuffle(!spkShuffle()); break;
    case ID_APPS: appsOpen = true; appMenu = 0; drawLauncher(); return;
    case ID_HAMREF: if (hamOpen >= 0) { hamStart(hamOpen, true); drawHam(); } return;
    case ID_APRSMODE: hamMapMode = !hamMapMode; drawHam(); return;
    case ID_LOGBAND: logBand = (logBand + 1) % 13; drawLog(); return;
    case ID_LOGMODE: logMode = (logMode + 1) % 8; drawLog(); return;
    case ID_LOGADD: kbField = 10; kbBuf = ""; kbTitle = "Log QSO - callsign"; kbSym = true; kbOpen = true; drawKeyboard(); return;
    case ID_MORSEMODE: spkToneStop(); morseMode = (morseMode + 1) % 6; morseMsg = ""; morseRevealed = false;
                       if (morseMode == 5) { morseKey.setWpm(morseWpm); drawMorse(); } else { morseNext(); drawMorse(); } return;
    case ID_MORSEPLAY: if (morseMode == 5) { spkToneStop(); morseKey.clear(); drawMorse(); }
                       else if (morseText.length()) morsePlayText(morseText); return;
    case ID_MORSENEXT: if (morseMode == 5) drawMorse(); else { morseNext(); drawMorse(); } return;
    case ID_MORSEREVEAL: morseRevealed = true; drawMorse(); return;
    case ID_MORSEWPM: morseWpm = morseWpm >= 35 ? 10 : morseWpm + 5;
                      morseEff = morseWpm > 15 ? morseWpm - 8 : morseWpm;
                      morseKey.setWpm(morseWpm); morseSave(); drawMorse(); return;
    case ID_UPDCHECK: updArmAt = 0; otaDeviceCheck(); drawSettings(); return;
    case ID_UPDINSTALL:
      // Are-you-sure arm, like Reboot/Reset: first tap only arms (the
      // button + status line say what will happen, incl. same-version
      // reinstall); a second tap within 8 s actually installs.
      if (otaDeviceBusy()) { updArmAt = 0; drawSettings(); return; }
      if (updArmAt && millis() - updArmAt < 8000) {
        updArmAt = 0; spkStop(); eqslStopDownload(); otaDeviceInstall();
      } else updArmAt = millis();
      drawSettings(); return;
    case ID_MASTER: masterStep = 1; drawMasterReset(); return;
    case ID_MASTERNO: masterStep = 0; drawSettings(); return;
    case ID_MASTERYES: if (masterStep < 3) { masterStep++; drawMasterReset(); } else masterResetNow(); return;
    case ID_REBOOT:
      if (rebootArmAt && millis() - rebootArmAt < 6000) {
        drawWait("Rebooting...");
        Serial.println("[shelf] reboot from Settings");
        spkStop(); eqslStopDownload();
        delay(400); ESP.restart();
      }
      rebootArmAt = millis(); drawSettings(); return;
    case ID_RESET:
      if (resetArmAt && millis() - resetArmAt < 6000) {
        drawWait("Resetting settings...");
        // erase NVS (Wi-Fi, themes, eQSL, callsign, saver, volume); SD untouched
        Preferences pr; const char* ns[] = {"shelf","shelfui","eqsl","kiwi","p4spk","reader","lvresume","p4board"};
        for (auto n : ns) if (pr.begin(n, false)) { pr.clear(); pr.end(); }
        delay(300); ESP.restart();
      }
      resetArmAt = millis(); drawSettings(); return;
    case ID_KCALL: kbField=6; kbBuf=kiwiCfg("call","AC9HP"); kbTitle="KiwiSDR callsign"; kbSym=false; kbOpen=true; drawKeyboard(); return;
    case ID_DXHOST: kbField=11; kbBuf=dxCfgHost(); kbTitle="DX cluster host (blank = DXSummit)"; kbSym=false; kbOpen=true; drawKeyboard(); return;
    case ID_DXPORT: kbField=12; kbBuf=String(dxCfgPort()); kbTitle="DX cluster port"; kbSym=true; kbOpen=true; drawKeyboard(); return;
    case ID_DXCALL: kbField=13; kbBuf=dxCfgCall(); kbTitle="DX cluster callsign"; kbSym=false; kbOpen=true; drawKeyboard(); return;
    case ID_SAVERPICK: { int sp=saverPick()+1; if (sp>=NSAVER) sp=-1; vizPickCache = sp;
      Preferences pr; if (pr.begin("shelfui",false)) { pr.putInt("saver",sp); pr.end(); } drawSettings(); return; }
    case ID_DIGI: digiOpen=true; digiSetActive(true); digiSyncFromKiwi();
      if (!(spkActive() && spkIsKiwi())) { int m = digiMode(); kiwiFreq = DIGI_FREQ[m][digiBand];
        kiwiMode = (m == DIGI_CW) ? 3 : 2; kiwiBw = (m == DIGI_CW) ? 0 : (m == DIGI_FT8 || m == DIGI_FT4) ? 3 : 2; }
      drawDigi(); return;
    case ID_DIGIBAND: digiBand=(digiBand+1)%8; digiTune(true); drawDigi(); return;
    case ID_DIGICLEAR: digiClear(); drawDigi(); return;
    case ID_WXNOAA: spkPlayUrl("http://wxradio.dyndns.org:8000/kec74indianapolis", "NOAA KEC74 Indianapolis"); drawWeather(); return;
    case ID_WXRADAR: radarStart(); radarIdx = 0; drawWeather(); return;
    case ID_WXSTOP: spkStop(); drawWeather(); return;
    case ID_WXALERT: { Preferences pr; if (pr.begin("shelfui", false)) { pr.putBool("wxalert", !pr.getBool("wxalert", true)); pr.end(); } drawSettings(); return; }
    case ID_NEWSCATS: newsCatsOpen = true; drawNewsCats(); return;
    case ID_WXZIP: kbField=9; kbBuf=wxZipCode(); kbTitle="Weather ZIP code (5 digits)"; kbSym=true; kbOpen=true; drawKeyboard(); return;
    case ID_NEXT: shelfUiNextPage(); break;
    case ID_HOLD: shelfUiToggleHold(); break;
    case ID_WEB: shelfUiStatusPage(); break;
    case ID_OFF: screenSleep(); break;
    case ID_RADIO: radioOpen = true; radioLoadChannels(); { std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock()); p4lcd::mirrorOn = false; } drawRadio(); return;
    case ID_RADIOSEARCH: kbField = 14; kbBuf = radioSearchTerm; kbTitle = "Search internet radio stations"; kbSym = false; kbOpen = true; drawKeyboard(); return;
    case ID_RADIOCAT: radioSearchTerm = ""; radioCat = (radioCat + 1) % NRADIOCATS; radioTop = 0;
      if (RADIO_CATS[radioCat].tag) radioFetchTag(RADIO_CATS[radioCat].tag);
      else radioLoadChannels();
      drawRadio(); return;
    case ID_RADIOUPDATE: radioSearchTerm = ""; radioCat = 0; radioTop = 0; radioUpdateChannels(); drawRadio(); return;
    case ID_LOCALUPDATE: localFmUpdate(); drawLocal(); return;
    case ID_TTSACC: { Preferences pr; if (pr.begin("shelfui", false)) { String acc = pr.getString("ttsacc", "en"); int k = 0;
        for (int i = 0; i < 4; i++) if (acc == TTS_ACC[i][0]) k = i;
        pr.putString("ttsacc", TTS_ACC[(k + 1) % 4][0]); pr.end(); } drawSettings(); return; }
    case ID_MUTE: spkSetMuted(!spkMuted()); if (setOpen) drawSettings(); else drawViz(); return;
    case ID_UP: if (localOpen) { localTop = std::max(0, localTop - 10); drawLocal(); return; }
                if (mediaOpen) { mediaTop = std::max(0, mediaTop - 7); drawMedia(); return; }
                if (radioOpen) { radioTop = std::max(0, radioTop - 6); drawRadio(); return; }
                if (listTop > 0) { listTop = std::max(0, listTop - ROWS); drawList(); return; } break;
    case ID_DOWN: if (localOpen) { int t = localFmStations().empty() ? NLOCAL : (int)localFmStations().size(); if (localTop + 10 < t) localTop += 10; drawLocal(); return; }
                  if (mediaOpen) { if (mediaTop + 7 < (int)mediaFiles.size()) mediaTop += 7; drawMedia(); return; }
                  if (radioOpen) { int t = radioCount(); if (radioTop + 6 < t) radioTop += 6; drawRadio(); return; }
                  { int total = (songView == 1 || songView == 2) ? (int)songCats.size() : (int)songs.size();
                    if (listTop + ROWS < total) { listTop += ROWS; drawList(); return; } } break;
    case ID_SET: { Preferences pr; if(pr.begin("shelf",true)){ setSsid=pr.getString("ssid",""); setPass=pr.getString("pass",""); pr.end(); }
                   { Preferences e; if(e.begin("eqsl",true)){ setEqCall=e.getString("call",""); setEqPass=e.getString("pass",""); setEqQth=e.getString("qth",""); e.end(); } }
                   setOpen=true; setPage=0; rebootArmAt=resetArmAt=0; { std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock()); p4lcd::mirrorOn=false; } drawSettings(); return; }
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
    case ID_EQQTH: kbField=8; kbBuf=setEqQth; kbTitle="eQSL QTH nickname"; kbOpen=true; drawKeyboard(); return;
    case ID_EQDL: { Preferences e; if(e.begin("eqsl",false)){ e.putString("call",setEqCall); e.putString("pass",setEqPass); e.putString("qth",setEqQth); e.end(); }
                    eqslStartDownload(false); drawSettings(); return; }
    case ID_EQREDL: {
                    if (eqslDownloading()) { drawSettings(); return; }
                    if (!eqRedlArmAt || millis() - eqRedlArmAt >= 8000) { eqRedlArmAt = millis(); drawSettings(); return; }
                    eqRedlArmAt = 0;
                    Preferences e; if(e.begin("eqsl",false)){ e.putString("call",setEqCall); e.putString("pass",setEqPass); e.putString("qth",setEqQth); e.end(); }
                    eqslStartDownload(true); drawSettings(); return; }
    case ID_BOOKS: booksOpen = true; drawBooks(); return;
    case ID_RPREV:
      raResumeAfter = raOn; raStop(nullptr); raStartArmAt = 0;
      if (!readerHistory.empty()) { readerOff = readerHistory.back(); readerHistory.pop_back(); }
      else readerOff = readerOff > 1600 ? readerOff - 1600 : 0;
      readerMsg = ""; readerSave(); drawReader();
      if (raResumeAfter && raStart(readerOff)) drawReader();
      return;
    case ID_RNEXT:
      raResumeAfter = raOn; raStop(nullptr); raStartArmAt = 0;
      if (readerNextOff > readerOff) { readerHistory.push_back(readerOff); readerOff = readerNextOff; }
      readerMsg = ""; readerSave(); drawReader();
      if (raResumeAfter && raStart(readerOff)) drawReader();
      return;
    case ID_RREAD: {
      if (raOn) { raStop("Stopped - tap Continue to carry on from here."); drawReader(); return; }
      raStartArmAt = 0;
      bool cont = raPos != UINT32_MAX && raPos >= readerOff && raPos < readerNextOff;
      if (!raStart(cont ? raPos : readerOff)) { readerMsg = "Nothing to read on this page."; drawReader(); return; }
      readerMsg = cont ? "Carrying on - pages turn by themselves." : "Reading aloud - pages turn by themselves.";
      drawReader(); return; }
    case ID_RSTART:
      if (!raStartArmAt || millis() - raStartArmAt > 5000) {
        raStartArmAt = millis() | 1; readerMsg = "Tap Sure? to go back to the start of the book and read it aloud."; drawReader(); return; }
      raStartArmAt = 0; raStop(nullptr); readerOff = 0; readerHistory.clear(); raPos = UINT32_MAX; readerMsg = "";
      drawReader();                               // lays out page 1
      readerMsg = raStart(0) ? "Reading from the start." : "Nothing to read.";
      drawReader(); return;
    case ID_SAVER: openSaver(true); return;   // Visualizer (front page)
    case ID_PHOTOSLIDE: frameStart(false, true); return;   // Photo Slide (front page)
    case ID_KIWI: kiwiOpen = true; drawKiwi(); return;
    case ID_KMODE: kiwiMode = (kiwiMode + 1) % 4; kiwiTune(); drawKiwi(); return;
    case ID_KBW: kiwiBw = (kiwiBw + 1) % 5; kiwiTune(); drawKiwi(); return;
    case ID_KBAND: { int cur = kiwiBandOf(kiwiFreq); kiwiBand = ((cur >= 0 ? cur : kiwiBand) + 1) % NKBAND;
        kiwiFreq = KIWI_BANDS[kiwiBand].freq; kiwiMode = KIWI_BANDS[kiwiBand].mode; kiwiBw = KIWI_BANDS[kiwiBand].bw;
        Serial.printf("[kiwi] band %s %.1f kHz %s\n", KIWI_BANDS[kiwiBand].name, kiwiFreq, KIWI_MODES[kiwiMode]);
        digiSyncFromKiwi(); kiwiTune(); drawKiwi(); return; }
    case ID_KSTATION: kiwiStation = (kiwiStation + 1) % NKIWI; kiwiCfgSet("host", KIWI_STATIONS[kiwiStation].host); if (spkActive()) kiwiPlay(); drawKiwi(); return;
    case ID_KPLAY: if (digiOpen) { digiTune(true); drawDigi(); } else { kiwiPlay(); drawKiwi(); } return;
    case ID_ALL: if (songView == 1 || songView == 2) { songView = 0; songFilter = ""; songSearch = ""; applySongView(); } playSongs(0, false); return;
    case ID_SHUFALL: if (songView == 1 || songView == 2) { songView = 0; songFilter = ""; songSearch = ""; applySongView(); } playSongs(-1, true); return;
    case ID_CLOSE: if (gameIsOpen()) { gameClose(); drawLauncher(); return; }
                   if (digiOpen) { digiOpen=false; digiSetActive(false); drawKiwi(); return; }
                   if (readerOpen) { raStop(nullptr); raStartArmAt=0; readerOpen=false; readerMsg=""; readerSave(); drawBooks(); return; }
                   if (newsCatsOpen) { newsCatsOpen=false; drawSettings(); return; }
                   if (hamOpen >= 0) { hamOpen = -1; if (appsOpen) drawLauncher(); else drawMain(); return; }
                   if (logOpen) { logOpen = false; if (appsOpen) drawLauncher(); else drawMain(); return; }
                   if (morseOpen) { morseOpen = false; spkToneStop(); spkKeyTone(false); if (appsOpen) drawLauncher(); else drawMain(); return; }
                   if (dailyOpen) { dailyOpen=0; if (appsOpen) drawLauncher(); else { std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock()); p4lcd::mirrorOn=true; drawMain(); } return; }
                   if (newsOpen) { newsOpen=false; newsSel=-1; if (setOpen) drawSettings(); else if (appsOpen) drawLauncher(); else { std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock()); p4lcd::mirrorOn=true; drawMain(); } return; }
                   if (wxOpen) { wxOpen=false; if (setOpen) drawSettings(); else if (appsOpen) drawLauncher(); else { std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock()); p4lcd::mirrorOn=true; drawMain(); } return; }
                   if (voiceOpen) { voiceOpen=false; if (setOpen) drawSettings(); else if (appsOpen) drawLauncher(); else { std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock()); p4lcd::mirrorOn=true; drawMain(); } return; }
                   if (mediaOpen) { mediaOpen=false; mediaView=false; mediaVid.close(); if (setOpen) drawSettings(); else if (appsOpen) drawLauncher(); else { std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock()); p4lcd::mirrorOn=true; drawMain(); } return; }
                   if (booksOpen) { booksOpen=false; if (setOpen) drawSettings(); else if (appsOpen) drawLauncher(); else { std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock()); p4lcd::mirrorOn=true; drawMain(); } return; }
                   if (setOpen) { setOpen=false; setPage=0; rebootArmAt=resetArmAt=0; screenWake(); p4lcd::backlight(100); if (appsOpen) drawLauncher(); else { std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock()); p4lcd::mirrorOn=true; drawMain(); } return; }
                   if (kiwiOpen) { kiwiOpen = false; if (radioOpen) drawRadio(); else if (appsOpen) drawLauncher(); else drawRadio(); return; }
                   if (localOpen) { localOpen = false; if (appsOpen) drawLauncher(); else drawMain(); return; }
                   if (radioOpen) { radioOpen = false; screenWake(); p4lcd::backlight(100); if (appsOpen) drawLauncher(); else { std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock()); p4lcd::mirrorOn = true; drawMain(); } return; }
                   if (listOpen) { closeList(); return; }
                   if (appsOpen && appMenu) { appMenu = 0; drawLauncher(); return; }
                   if (appsOpen) { appsOpen = false; { std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock()); p4lcd::mirrorOn = true; } screenWake(); p4lcd::backlight(100); drawMain(); return; }
                   closeList(); return;
    default:
      if (id >= ID_DIGIMODE && id < ID_DIGIMODE + DIGI_NMODES) {
        digiSetMode(id - ID_DIGIMODE); digiClear(); digiTune(true); drawDigi(); return; }
      if (id >= ID_MROW && id <= ID_MROW + 23) {
        if (morseOpen) { std::string set = morseIcr.set(); int i = id - ID_MROW;
                         if (i < (int)set.size()) morseAnswer(set[i]); return; }
        if (newsCatsOpen) { int i = id - ID_MROW; Preferences pr;
          if (pr.begin("shelfui", false)) { pr.putInt("newscat", pr.getInt("newscat", 0) ^ (1 << i)); pr.end(); }
          drawNewsCats(); return; }
        if (newsOpen) { newsSel = (id - ID_MROW == 20) ? -1 : id - ID_MROW; drawNews(); return; }
        mediaPlay(mediaTop + id - ID_MROW); return; }
      if (id == ID_APP + NAPPS || id == ID_APP + NAPPS + 1) {   // Games Prev/Next page
        int n; menuTiles(4, &n);
        int pages = (n + GAMES_PER_PAGE - 1) / GAMES_PER_PAGE;
        gamesPage = (gamesPage + (id == ID_APP + NAPPS ? pages - 1 : 1)) % pages;
        drawLauncher(); return;
      }
      if (id >= ID_APP && id < ID_APP + NAPPS) {
        int n; const AppTile* tiles = menuTiles(appMenu, &n);
        int i = id - ID_APP + (appMenu == 4 ? gamesPage * GAMES_PER_PAGE : 0);
        if (i >= n) return;
        int a = tiles[i].act;
        if (a >= 300 && a < 300 + GAME_KINDS) { gameOpen(a - 300); return; }   // game tile
        if (a >= 200 && a <= 205) { appMenu = a - 200; drawLauncher(); return; }        // submenu
        if (a >= 100 && a <= 104) { hamOpen = a - 100; hamStart(hamOpen); drawHam(); return; }
        if (a == 105) { morseLoad(); morseOpen = true; morseNext(); drawMorse(); return; }
        if (a == 106) { logOpen = true; logMsg = ""; drawLog(); return; }
        switch (a) {
          case 0: openList(); return;                                   // Music
          case 1: booksOpen = true; drawBooks(); return;                // Books
          case 2: openMedia(0); return;                                 // Photos
          case 3: case 4: openMedia(1); return;                         // Videos / Movies (same library)
          case 5: kiwiOpen = true; drawKiwi(); return;                  // KiwiSDR / WebSDR
          case 6: radioOpen = true; radioSearchTerm = ""; radioCat = 0; radioTop = 0;
                  radioLoadChannels(); drawRadio(); return;             // Radio: internet stations
          case 17: radioOpen = true; radioSearchTerm = ""; radioCat = 8; radioTop = 0;
                   radioFetchTag(RADIO_CATS[radioCat].tag); drawRadio(); return;  // SWL: shortwave
          case 18: localOpen = true; localTop = 0; localFmLoad(); drawLocal(); return;  // Local Stations FM reference
          case 7: frameStart(true); return;                             // eQSL frame
          case 8: frameStart(); return;                                 // Photo Frame
          case 9: openSaver(true); return;                              // Visualizer
          case 10: act(ID_SET); return;                                 // Settings
          case 11: voiceOpen = true; voiceMsg = ""; spkMicBegin(); drawVoice(); return;
          case 12: wxOpen = true; drawWeather(); return;
          case 13: newsOpen = true; newsSel = -1; drawNews(); return;
          case 14: dailyOpen = 1; drawDaily(); return;   // History: own screen, Close back to Apps
          case 15: dailyOpen = 2; drawDaily(); return;   // Joke of the Day (xkcd)
          case 16: default: dailyOpen = 3; sundayComicStart(); drawDaily(); return;   // Comic: Sunday cartoon page
        } }
      if (id >= ID_KF && id < ID_KF + 6) { static const double d[6] = {-100,-10,-1,1,10,100};
        kiwiFreq += d[id - ID_KF]; if (kiwiFreq < 10) kiwiFreq = 10; if (kiwiFreq > 30000) kiwiFreq = 30000;
        digiSyncFromKiwi(); kiwiTune(); drawKiwi(); return; }
      if (id >= ID_BROW && id < ID_APP) { int i = id - ID_BROW;
        if (i == 20 || i == 21) { bookSearchKind = i - 20; kbField = 4 + bookSearchKind; kbBuf = bookQuery;
          kbTitle = bookSearchKind ? "Gutenberg search" : "LibriVox search (title start)";
          kbOpen = true; drawKeyboard(); return; }
        if (i == 22) { bookResults = false; drawBooks(); return; }
        if (bookResults) { String bid, t, a, e;
          if (booksSearchResult(i, bid, t, a, e)) { drawWait("Starting download..."); booksDownloadStart(bookSearchKind, bid); }
          drawBooks(); return; }
        if (i < (int)bookPaths.size()) {
          if (bookIsLv[i]) { drawWait("Starting audiobook..."); booksPlayLv(bookPaths[i]); drawBooks(); }   // stay in Books
          else { raStop(nullptr); raStartArmAt = 0; readerFile = bookPaths[i]; readerLoad();
            readerOpen = true; readerMsg = ""; readerHistory.clear(); drawReader(); }
        } return; }
      if (id >= ID_ROW && id < ID_ROW + ROWS && radioOpen) { int idx = radioTop + id - ID_ROW;
        if (radioCat == 0 && !radioSearchTerm.length()) {
          RadioStation rs{};
          if (radioChannelCount() > 0) { if (radioChannelAt(idx, rs)) spkPlayUrl(rs.url, rs.name); }
          else if (idx < NST) spkPlayUrl(STATIONS[idx].url, STATIONS[idx].name);
        } else {
          RadioStation rs{};
          if (radioStationAt(idx, rs)) spkPlayUrl(rs.url, rs.name);
        }
        drawRadio(); return; }   // stay in Radio; Close exits manually
      if (id >= ID_SONGCHIP && id < ID_SONGCHIP + 4) {
        int chip = id - ID_SONGCHIP;
        if (chip == 3) { kbField = 7; kbBuf = songSearch; kbTitle = "Search songs (artist, album or title)";
          kbSym = false; kbOpen = true; drawKeyboard(); return; }
        songView = chip; songFilter = ""; songSearch = ""; applySongView(); drawList(); return; }
      if (id >= ID_AZ && id < ID_AZ + 9) {
        static const char* groups[9] = {"#", "ABC", "DEF", "GHI", "JKL", "MNO", "PQRS", "TUV", "WXYZ"};
        static int lastGroup = -1, lastLetter = 0; static uint32_t lastAt = 0;
        int g = id - ID_AZ;
        int glen = strlen(groups[g]);
        int letter = (g == lastGroup && millis() - lastAt < 4000) ? (lastLetter + 1) % glen : 0;
        lastGroup = g; lastLetter = letter; lastAt = millis();
        char want = groups[g][letter];
        int total = (songView == 1 || songView == 2) ? (int)songCats.size() : (int)songs.size();
        for (int i = 0; i < total; i++) {
          String nm = (songView == 1 || songView == 2) ? songCats[i].first : shownName(songs[i]);
          char c = nm.length() ? toupper((uint8_t)nm[0]) : '#';
          if (c < 'A' || c > 'Z') c = '#';
          if (c >= want) { listTop = std::min(i, std::max(0, total - ROWS)); break; }
          if (i == total - 1) listTop = std::max(0, total - ROWS);
        }
        Serial.printf("[shelf] A-Z jump %c -> top %d of %d\n", want, listTop, total);
        drawList(); return; }
      if (id >= ID_ROW && id < ID_ROW + ROWS) {
        if (songView == 1 || songView == 2) {
          int i = listTop + id - ID_ROW;
          if (i < (int)songCats.size()) {
            songFilter = String(songView == 1 ? "Artist: " : "Album: ") + songCats[i].first;
            songSearch = ""; songView = 3; applySongView(); drawList();
          }
          return;
        }
        playSongs(listTop + id - ID_ROW, spkShuffle()); return; }
  }
}

// Full redraw (called periodically from loop): recovers the picture if the
// frame buffer was cleared/corrupted or the mirror cache went stale, which
// otherwise leaves a black screen with the backlight on.
// Draw whichever screen is actually on top, in the same priority hit()
// routes touches. Child screens keep appsOpen/setOpen set underneath them,
// so testing the launcher (or Settings) before a child paints the menu over
// the child while touches still go to the child: its tiles look live but
// only the child's Close/Refresh spots respond (3.6.55 POTA/SOTA "lockup":
// the 30 s periodic redraw fell through to drawLauncher() over Ham Tools,
// which was missing here along with Logbook/Morse/Daily/Master Reset).
// Every redraw/return path must go through this one list; when a screen is
// added, add it here and to hit() together.
static void drawTopScreen() {
  if (frameOpen || mediaView) return;   // photo/video owns the panel; tick repaints it
  if (masterStep) { drawMasterReset(); return; }
  if (kbOpen) { drawKeyboard(); return; }
  if (saverOpen) { drawSaver(); return; }   // visualizer overlays the app under it
  if (readerOpen) { drawReader(); return; }
  if (booksOpen) { drawBooks(); return; }
  if (digiOpen) { drawDigi(); return; }
  if (kiwiOpen) { drawKiwi(); return; }
  if (localOpen) { drawLocal(); return; }
  if (radioOpen) { drawRadio(); return; }
  if (listOpen) { drawList(); return; }
  if (newsCatsOpen) { drawNewsCats(); return; }
  if (newsOpen) { drawNews(); return; }
  if (wxOpen) { drawWeather(); return; }
  if (voiceOpen) { drawVoice(); return; }
  if (dailyOpen) { drawDaily(); return; }
  if (gameIsOpen()) { gameDraw(); return; }
  if (hamOpen >= 0) { drawHam(); return; }
  if (logOpen) { drawLog(); return; }
  if (morseOpen) { drawMorse(); return; }
  if (mediaOpen) { drawMedia(); return; }
  if (setOpen) { std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock()); p4lcd::mirrorOn = false; drawSettings(); return; }
  if (appsOpen) { drawLauncher(); return; }
  { std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock()); p4lcd::mirrorOn = true; }
  drawMain();
}
void p4UiRedraw() {
  esp_rom_printf("[shelf touch %lu ms] periodic redraw, list %d screenOn %d\n",
                 (unsigned long)millis(), (int)listOpen, (int)screenIsOn());
  drawTopScreen();
}

static void drawSplash() {   // AC9HP in gold Audiowide (RigDeck splash), audiowave bars
  { p4lcd::Batch batch;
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
  int tw = p4lcd::textW("KD8WKY", F_TITLE, 4);
  p4lcd::textGold((p4lcd::W - tw) / 2, 180, "KD8WKY", F_TITLE, BLACK, 4);
  const char* sub = "T H E   S H E L F";
  p4lcd::text((p4lcd::W - p4lcd::textW(sub, F_TITLE)) / 2, 340, sub, F_TITLE, DIM, BLACK);
  const char* cred = "By Charles KD8WKY";
  p4lcd::text((p4lcd::W - p4lcd::textW(cred, F_TITLE)) / 2, 392, cred, F_TITLE, INK, BLACK);
  const char* cred2 = "Additional enhancements by AC9HP";
  p4lcd::text((p4lcd::W - p4lcd::textW(cred2, F_INFO)) / 2, 440, cred2, F_INFO, DIM, BLACK);
  Serial.println("[shelf] KD8WKY gold splash");
  }   // present before the pause
  delay(2000);
}
// Startup touch calibration: "Touch in 3 seconds to calibrate" with a
// countdown; no touch = skip (existing calibration kept). A touch opens
// the 3-target setup (same targets/keys as TidyOS Pro: NVS "p4board"
// tcal/tsw/tx0/tx1/ty0/ty1), saved on success and loaded at once.
static bool waitRawTap(int& rx, int& ry, uint32_t timeoutMs) {
  uint32_t t0 = millis(); long sx = 0, sy = 0; int cnt = 0; bool down = false;
  while (millis() - t0 < timeoutMs) {
    int x, y; bool d = p4lcd::touchPanel(x, y);
    if (d) { down = true; if (cnt < 40 && p4lcd::gtRawX >= 0) { sx += p4lcd::gtRawX; sy += p4lcd::gtRawY; cnt++; } }
    else if (down) { if (cnt) { rx = sx / cnt; ry = sy / cnt; return true; } down = false; }
    delay(15);
  }
  return false;
}
static void drawCalTarget(int cx, int cy, uint16_t c) {
  p4lcd::Batch batch;
  p4lcd::ringAA(cx, cy, 26, c, 3); p4lcd::ringAA(cx, cy, 15, c, 3); p4lcd::discAA(cx, cy, 4, c);
  p4lcd::fill(cx - 40, cy - 1, 81, 3, c, false); p4lcd::fill(cx - 1, cy - 40, 3, 81, c, false);
  p4lcd::flush(cx - 44, cy - 44, 89, 89);
}
static void touchCalibrateStartup() {
  if (!p4lcd::gtAddr) return;
  // offer screen with countdown
  uint32_t t0 = millis(); int shownSec = -1; bool touched = false;
  while (millis() - t0 < 3000) {
    int left = 3 - (int)((millis() - t0) / 1000);
    if (left != shownSec) {
      shownSec = left;
      p4lcd::Batch batch;
      p4lcd::fill(0, 0, p4lcd::W, p4lcd::H, BLACK);
      const char* h = "Touch in 3 seconds to calibrate";
      p4lcd::text((p4lcd::W - p4lcd::textW(h, F_TITLE)) / 2, 220, h, F_TITLE, INK, BLACK);
      char b[48]; snprintf(b, sizeof b, "Skipping in %d...", left);
      p4lcd::text((p4lcd::W - p4lcd::textW(b, F_INFO)) / 2, 300, b, F_INFO, DIM, BLACK);
      const char* s = p4lcd::cal.ok ? "Saved calibration is kept if you skip."
                                    : "No saved calibration yet - touch to set it up.";
      p4lcd::text((p4lcd::W - p4lcd::textW(s, F_INFO)) / 2, 340, s, F_INFO, DIM, BLACK);
    }
    int x, y;
    if (p4lcd::touchPanel(x, y)) { touched = true; break; }
    delay(20);
  }
  if (!touched) { Serial.println("[shelf] touch calibration skipped (timeout)"); return; }
  // wait for lift-off so the offer tap isn't target 1
  { int x, y; uint32_t t = millis(); while (p4lcd::touchPanel(x, y) && millis() - t < 3000) delay(20); }
  const int tx[3] = {p4lcd::CX0, p4lcd::CX1, p4lcd::CX0};
  const int ty[3] = {p4lcd::CY0, p4lcd::CY0, p4lcd::CY1};
  for (int tries = 0; tries < 3; tries++) {
    { p4lcd::Batch batch;
      p4lcd::fill(0, 0, p4lcd::W, p4lcd::H, BLACK);
      const char* h = "Touch calibration";
      p4lcd::text((p4lcd::W - p4lcd::textW(h, F_TITLE)) / 2, 240, h, F_TITLE, INK, BLACK);
      const char* s = tries ? "That didn't line up - once more"
                            : "Tap the middle of each target as it appears";
      p4lcd::text((p4lcd::W - p4lcd::textW(s, F_INFO)) / 2, 320, s, F_INFO, DIM, BLACK); }
    delay(900);
    int rx[3], ry[3]; bool ok = true;
    for (int i = 0; i < 3 && ok; i++) {
      { p4lcd::Batch batch; p4lcd::fill(0, 0, p4lcd::W, p4lcd::H, BLACK); }
      drawCalTarget(tx[i], ty[i], WARN);
      ok = waitRawTap(rx[i], ry[i], 60000);
      Serial.printf("[shelf] touch cal target %d (%d,%d): raw %d,%d\n", i + 1, tx[i], ty[i], ok ? rx[i] : -1, ok ? ry[i] : -1);
    }
    if (!ok) { Serial.println("[shelf] touch calibration timed out, keeping old"); return; }
    int dx1 = rx[1] - rx[0], dy1 = ry[1] - ry[0];
    bool sw = abs(dy1) > abs(dx1);
    p4lcd::Cal c; c.swap = sw;
    c.x0 = sw ? ry[0] : rx[0]; c.x1 = sw ? ry[1] : rx[1];
    c.y0 = sw ? rx[0] : ry[0]; c.y1 = sw ? rx[2] : ry[2];
    if (abs(c.x1 - c.x0) < 100 || abs(c.y1 - c.y0) < 60) continue;
    c.ok = true; p4lcd::cal = c;
    Preferences p;
    if (p.begin("p4board", false)) {
      p.putInt("tcal", 1); p.putInt("tsw", c.swap);
      p.putInt("tx0", c.x0); p.putInt("tx1", c.x1);
      p.putInt("ty0", c.y0); p.putInt("ty1", c.y1);
      p.end();
    }
    Serial.printf("[shelf] touch calibration saved: %s x %d..%d y %d..%d\n",
                  c.swap ? "axes swapped" : "axes straight", c.x0, c.x1, c.y0, c.y1);
    { p4lcd::Batch batch;
      p4lcd::fill(0, 0, p4lcd::W, p4lcd::H, BLACK);
      const char* h = "Touch is set up";
      p4lcd::text((p4lcd::W - p4lcd::textW(h, F_TITLE)) / 2, 260, h, F_TITLE, ACCENT, BLACK); }
    delay(1200);
    return;
  }
  Serial.println("[shelf] touch calibration failed, keeping old");
}
void p4UiBegin() {
  { Preferences pr; int t=0; if(!shelfBareMode() && pr.begin("shelfui",true)){ t=pr.getInt("theme",0); pr.end(); } applyTheme(t,false); }
  for (int i = 0; i < 8; i++) bm[i] = { 30 + i * 122, PY + 108, 112, 98 };
  drawSplash();
  touchCalibrateStartup();
  Serial.println("[shelf] touch buttons: drawing");
  drawMain();
  Serial.println("[shelf] touch buttons: up; starting the speaker");
  // the speaker starts on its own task: if the codec doesn't answer, the screen and the rest carry on
  xTaskCreatePinnedToCore([](void *) { spkBegin(); Serial.printf("[shelf] %s\n", spkStatus().c_str()); vTaskDelete(nullptr); },
                          "spkstart", 6144, nullptr, 2, nullptr, 1);
}

// ---- auto visualizer: audio apps bring the visualizer up on their own ----
// Music (main panel / Songs list), SWL/Radio, Books audio (LibriVox + reader
// read-aloud), SDR/Kiwi and Weather NOAA: a few seconds after a track/station
// starts playing (and 4 s with no touch, so tuning/browsing isn't yanked
// away), the visualizer opens over the app. Tap centre closes it back to
// that app (arrows switch effect, Photos toggle is top right) and it stays
// away for that track/station - the next track/station brings it back.
// NEVER over the digi decoder, and not over Settings/keyboard/Apps launcher/
// News/Voice/Media/Photo Slide/screen-off, nor while paused/muted/stopped.
// Setting: NVS shelfui/autoviz, default ON. A Settings toggle can either
// write that key (picked up here within 5 s) or call p4AutoVizSetEnabled().
static bool autoVizOn = true, autoVizLoaded = false;
static uint32_t autoVizCheckedAt = 0, autoVizArmAt = 0, autoVizLastTouchAt = 0;
static String autoVizPendingKey, autoVizSuppressedKey;
bool p4AutoVizEnabled() { return autoVizOn; }     // cached; refreshed in tick/setter
void p4AutoVizSetEnabled(bool on) {
  autoVizOn = on; autoVizLoaded = true; autoVizCheckedAt = millis();
  Preferences pr; if (pr.begin("shelfui", false)) { pr.putBool("autoviz", on); pr.end(); }
  autoVizPendingKey = "";
  if (on) autoVizSuppressedKey = "";              // turning it on takes effect now
  Serial.printf("[viz] auto visualizer %s\n", on ? "ON" : "OFF");
}
static void autoVizRefresh() {
  uint32_t now = millis();
  if (autoVizLoaded && now - autoVizCheckedAt < 5000) return;
  autoVizCheckedAt = now; autoVizLoaded = true;
  Preferences pr; if (pr.begin("shelfui", true)) { autoVizOn = pr.getBool("autoviz", true); pr.end(); }
}
// Identity of what's playing: title + playlist position (next/prev/shuffle/
// chapter changes count), plus Kiwi station/freq/mode/BW (retuning counts as
// a new station). Volume/pause/shuffle toggles do NOT change it. "" = silent.
static String autoVizAudioKey() {
  if (!spkActive() || spkPaused() || spkMuted()) return "";
  String k = spkTitle() + "|" + String(spkIndex()) + "/" + String(spkCount());
  if (spkIsKiwi()) {
    char b[80];
    snprintf(b, sizeof b, "|kiwi %s %.1f %d %d", KIWI_STATIONS[kiwiStation].host, kiwiFreq, kiwiMode, kiwiBw);
    k += b;
  }
  return k;
}
static void autoVizSuppressCurrent() {
  String k = autoVizAudioKey();
  if (k.length()) autoVizSuppressedKey = k;
  autoVizPendingKey = "";
}
// Topmost screen decides. Child apps stay open under the launcher/settings
// flags, so audio children are tested before those; digi (over Kiwi) first.
static bool autoVizEligible() {
  if (saverOpen || frameOpen || mediaView || !screenIsOn()) return false;
  if (masterStep || kbOpen || digiOpen) return false;          // never digi
  if (readerOpen) return false;                                 // a page being read along with (Read aloud highlights it)
  if (booksOpen || kiwiOpen || radioOpen || listOpen || wxOpen) return true;
  if (setOpen || newsCatsOpen || newsOpen || voiceOpen || mediaOpen || appsOpen) return false;
  if (hamOpen >= 0 || logOpen || morseOpen || dailyOpen || gameIsOpen()) return false;   // reading/training/entry screens, not audio apps
  return true;                                                  // main screen
}
static void autoVizTick() {
  if (shelfSafeMode()) return;   // boot-loop guard: plain home only
  autoVizRefresh();
  if (!spkActive()) { autoVizPendingKey = ""; autoVizSuppressedKey = ""; return; }
  if (!autoVizOn || saverOpen) { autoVizPendingKey = ""; return; }
  String key = autoVizAudioKey();
  if (!key.length() || key == autoVizSuppressedKey || !autoVizEligible()) {
    autoVizPendingKey = ""; return;   // paused/muted/suppressed/wrong screen: re-arm on return
  }
  uint32_t now = millis();
  if (key != autoVizPendingKey) { autoVizPendingKey = key; autoVizArmAt = now; return; }
  if (now - autoVizArmAt >= 4000 && now - autoVizLastTouchAt >= 4000) {
    Serial.printf("[viz] auto visualizer over audio app: %s\n", spkTitle().c_str());
    autoVizPendingKey = "";
    openSaver();
  }
}
// Tap centre in the visualizer: back to the app underneath (not just main/
// launcher), and don't auto-reopen for this track/station.
static void closeSaverToApp() {
  saverOpen = false; vizCtlOpen = false; vizCtlDrag = -1;
  spkMicDrain();   // voice visualizers: no stale mic audio into clap commands
  autoVizSuppressCurrent();
  vizPhotoFree();
  screenWake(); p4lcd::backlight(100);
  drawTopScreen();   // saverOpen is false now, so this repaints the app under it
}

// Called every few ms from the button code. True while a finger that went down on the screen pages
// is still down: that works just like holding the PRG button.
bool p4UiTick() {
  static uint32_t lastPoll = 0, lastInfo = 0, lastSaver = 0;
  if (saverOpen && millis() - lastSaver >= 16) { lastSaver = millis(); drawSaver(); }   // 60 fps target, vsync-paced in drawSaver
  voiceTick();
  gameTick();
  if (radioOpen && !saverOpen && !kbOpen) {   // analog meter needle ~30 fps
    static uint32_t lastMeter = 0;
    if (millis() - lastMeter >= 33) { lastMeter = millis(); drawRadioMeter(); }
  }
  if (setOpen && setPage == 7 && !kbOpen) {   // live style preview strip
    static uint32_t lastPrev = 0;
    if (millis() - lastPrev >= 33) {
      lastPrev = millis();
      p4lcd::Batch batch;
      p4lcd::fill(24, 384, 976, 124, BLACK, false);
      const uint16_t* grad = vizGradient(vizPalUser);
      float tt = millis() / 1000.0f;
      for (int rib = 0; rib < 3; rib++)
        for (int x = 24; x < 640; x += 3) {
          float u = (x - 24) / 616.0f;
          float y = 446 + sinf(u * 9 + tt * (1.2f + rib * 0.4f) + rib * 2.1f) * (26 + rib * 10);
          p4lcd::discAA(x, y, 7 - rib, p4lcd::blend565(grad[(rib * 52 + x / 3) & 255], BLACK, 150));
        }
      // mini meter in the chosen style
      uint16_t face = vizMeterStyle == 0 ? p4lcd::rgb(246, 228, 185)
                    : vizMeterStyle == 1 ? p4lcd::rgb(24, 24, 30) : p4lcd::rgb(8, 34, 22);
      p4lcd::roundRect(664, 392, 336, 108, 10, face);
      int px = 832, py = 492;
      for (int i = 0; i <= 12; i++) {
        float a = (-50 + i * 100.0f / 12) * 0.0174533f;
        p4lcd::lineAA(px + sinf(a) * 62, py - cosf(a) * 62, px + sinf(a) * 76, py - cosf(a) * 76,
                      i > 10 ? (uint16_t)0xF800 : (vizMeterStyle == 0 ? (uint16_t)0x2945 : (uint16_t)0xFFFF), 2);
      }
      float na = (-50 + (0.55f + 0.4f * sinf(tt * 2.3f)) * 100) * 0.0174533f;
      p4lcd::lineAA(px, py, px + sinf(na) * 80, py - cosf(na) * 80, 0xF800, 3);
      p4lcd::discAA(px, py, 8, 0x39E7);
      p4lcd::flush(24, 384, 976, 124);
    }
  }
  if (digiOpen) { static uint32_t digiRedraw=0; if (millis()-digiRedraw>200) { digiRedraw=millis(); drawDigi(); } }
  if (booksOpen && !readerOpen && !kbOpen) {
    static uint32_t bookRedrawAt = 0; static int lastCount = -99; static String lastStatus;
    int c = booksSearchCount();
    if (millis() - bookRedrawAt > 1500 && (c != lastCount || booksStatus() != lastStatus)) {
      bookRedrawAt = millis(); lastCount = c; lastStatus = booksStatus(); drawBooks();
    }
  }
  if (setOpen && setPage == 6 && !kbOpen && !masterStep) {
    static uint32_t updRedrawAt = 0; static String updLastStatus; static int updLastPct = -2;
    if (millis() - updRedrawAt > 400 &&
        (otaDeviceBusy() || otaDeviceStatus() != updLastStatus || otaDevicePercent() != updLastPct)) {
      updRedrawAt = millis(); updLastStatus = otaDeviceStatus(); updLastPct = otaDevicePercent();
      drawSettings();
    }
  }
  if (hamOpen >= 0 && (hamVersion(hamOpen) != hamShownVer)) drawHam();
  raTick();
  if (localOpen && radioVersion() != radioShownVer) drawLocal();
  if (radioOpen && radioVersion() != radioShownVer) drawRadio();
  if (hamOpen == HAM_DX || hamOpen == HAM_APRS || hamOpen == HAM_SAT) {   // auto-update while open
    static uint32_t lastHamAuto = 0;
    if (millis() - lastHamAuto >= 5000) { lastHamAuto = millis(); hamStart(hamOpen); }
  }
  if (morseOpen && morseMode == 5) {   // flush key decoder gaps into text
    static size_t keyLen = 0;
    morseKey.tick(millis());
    if (morseKey.text().size() != keyLen && !swallow) { keyLen = morseKey.text().size(); drawMorse(); }
  }
  if (dailyOpen && millis() - dailyDrawnAt > 3000) {   // redraw only while waiting for data to land
    bool waiting = false;
    if (dailyOpen == 1) { static char ev[1][HIST_LEN]; waiting = historyCopy(ev, 1) == 0; }
    else if (dailyOpen == 2) { char ti[8], al[8]; int num = 0; waiting = !comicCopy(ti, sizeof ti, al, sizeof al, &num); }
    else { char ti[8]; waiting = !sundayComicReady(ti, sizeof ti); }
    if (waiting) drawDaily(); else dailyDrawnAt = millis();
  }
  if (wxOpen && radarCount() > 1 && (int32_t)(millis() - radarNextAt) > 0) {
    radarNextAt = millis() + 800; radarIdx++; drawWeather();
  }
  if (alertNew()) {
    alertAck(); spkAlarm();
    char ev[80], head[240], sev[24];
    if (alertCopy(ev, sizeof ev, head, sizeof head, sev, sizeof sev))
      Serial.printf("[wx] alert alarm: %s\n", ev);
    autoVizSuppressCurrent();       // never cover a fresh weather alert with the visualizer
    wxOpen = true; drawWeather();   // bring the alert on screen
  }
  if (mediaView && mediaKind == 1 && (int32_t)(millis() - mediaNextAt) >= 0) {
    // Frame schedule from the previous due time (not from now), dropping
    // frames when decode/SD falls behind so audio stays in sync. Web
    // conversions are 15 fps (.15fps. in the name); older files are 10.
    int skips = 0;
    while (mediaView && (int32_t)(millis() - mediaNextAt) > 300 && skips < 30) {
      if (!mediaVid.nextFrame(false)) { mediaView = false; mediaVid.close(); drawMedia(); break; }
      mediaNextAt += mediaFrameMs; skips++;
    }
    if (mediaView) {
      if (mediaVid.nextFrame()) {
        mediaNextAt += mediaFrameMs;
        if ((int32_t)(millis() - mediaNextAt) > 1000) mediaNextAt = millis() + mediaFrameMs;
      } else { mediaView = false; mediaVid.close(); drawMedia(); }
    }
  }
  if (frameOpen && (int32_t)(millis() - frameNextAt) >= 0) {
    if (frameIsVideo) { if (frameVid.nextFrame()) frameNextAt = millis() + frameFrameMs; else frameNext(); }
    else frameNext();
  }
  static bool down = false;
  static int fx = 0, fy = 0;
  uint32_t now = millis();
  if (now - lastPoll >= (saverOpen || radioOpen || gameIsOpen() ? 8 : 20)) {   // smooth slider drags
    lastPoll = now;
    int x, y;
    bool d = p4lcd::touchPanel(x, y);
    if (d) { fx = x; fy = y; autoVizLastTouchAt = now; }   // auto-viz waits for 4 s idle
    if (d && !down) {                                            // finger down
      if (!gameIsOpen()) {   // 3.6.69: touch log spam itself cost ms per tap in games
        Serial.printf("[shelf touch] down raw %d,%d mapped %d,%d screenOn %d list %d\n", p4lcd::gtRawX, p4lcd::gtRawY, x, y, (int)screenIsOn(), (int)listOpen);
        esp_rom_printf("[shelf touch %lu ms] down raw %d,%d mapped %d,%d n %d screenOn %d list %d\n",
                       (unsigned long)millis(), p4lcd::gtRawX, p4lcd::gtRawY, x, y, p4lcd::gtN,
                       (int)screenIsOn(), (int)listOpen);
      }
      if (kbOpen) { int k = kbHit(x, y);
        if (k == -2) kbShift = !kbShift;
        else if (k == -7) kbSym = !kbSym;
        else if (k == -4) { if (kbBuf.length()) kbBuf.remove(kbBuf.length()-1); }
        else if (k == -5) { kbOpen=false; swallow=true;
                            if (kbField==14) { radioSearchTerm = kbBuf; radioSearchTerm.trim(); radioTop = 0;
                              if (radioSearchTerm.length()) radioFetchSearch(radioSearchTerm);
                              else if (RADIO_CATS[radioCat].tag) radioFetchTag(RADIO_CATS[radioCat].tag);
                              drawRadio(); }
                            else if (kbField==11) { String h=kbBuf; h.trim(); h.replace(" ",""); dxCfgSetHost(h); drawSettings(); }
                            else if (kbField==12) { int port=kbBuf.toInt(); if (port>0 && port<65536) dxCfgSetPort(port); drawSettings(); }
                            else if (kbField==13) { String c=kbBuf; c.trim(); c.toUpperCase();
                              String clean; for (size_t i=0;i<c.length();i++) if (isalnum((uint8_t)c[i])||c[i]=='-'||c[i]=='/') clean+=c[i];
                              if (clean.length()) dxCfgSetCall(clean); drawSettings(); }
                            else if (kbField==6) { String c=kbBuf; c.trim(); c.toUpperCase();
                              String clean; for (size_t i=0;i<c.length();i++) if (isalnum((uint8_t)c[i])||c[i]=='-'||c[i]=='/') clean+=c[i];
                              if (clean.length()) kiwiCfgSet("call", clean); drawSettings(); }
                            else if (kbField==9) { if (!wxSetZip(kbBuf)) Serial.println("[shelf] weather ZIP rejected (need 5 digits)");
                              drawSettings(); }
                            else if (kbField==10) { String c=kbBuf; c.trim(); c.toUpperCase();
                              String clean; for (size_t i=0;i<c.length();i++) if (isalnum((uint8_t)c[i])||c[i]=='/') clean+=c[i];
                              bool ok = clean.length() && logAdd(clean, LOG_BANDS[logBand], LOG_MODES[logMode],
                                                                 logMode == 0 || logMode == 2 || logMode == 3 ? "599" : "59");
                              logMsg = ok ? "Logged " + clean + " " + LOG_BANDS[logBand] + " " + LOG_MODES[logMode]
                                          : "Log failed - check the card";
                              drawLog(); }
                            else if (kbField==8) { setEqQth=kbBuf; setEqQth.trim();
                              Preferences e; if (e.begin("eqsl",false)) { e.putString("qth",setEqQth); e.end(); }
                              drawSettings(); }
                            else if (kbField==7) { songSearch=kbBuf; songSearch.trim(); songFilter="Search: "+songSearch;
                              songView = songSearch.length() ? 3 : 0; applySongView(); drawList(); }
                            else if (kbField>=4) { bookQuery=kbBuf; bookResults=true;
                              drawWait("Searching catalog..."); booksSearchStart(bookSearchKind, bookQuery); drawBooks(); }
                            else { if (kbField==0) setSsid=kbBuf; else if (kbField==1) setPass=kbBuf;
                                   else if (kbField==2) setEqCall=kbBuf; else setEqPass=kbBuf;
                                   if (kbField==2 || kbField==3) { Preferences e;
                                     if (e.begin("eqsl",false)) { e.putString("call",setEqCall); e.putString("pass",setEqPass); e.putString("qth",setEqQth); e.end(); } }
                                   drawSettings(); } }
        else if (k == -6) { kbOpen=false; swallow=true;
                            if (kbField==7) drawList();
                            else if (kbField==14) drawRadio();
                            else if (kbField==10) drawLog();
                            else if (kbField==4||kbField==5) drawBooks(); else drawSettings(); }
        else if (k > 0 && kbBuf.length() < 63) { kbBuf += (char)k; if (kbShift && k >= 'A' && k <= 'Z') kbShift = false; }  // shift = next letter only
        if (kbOpen) drawKeyboard();
      }
      else if (morseOpen && morseMode == 5 && p4lcd::inBtn(morseKeyPad, x, y)) {
        swallow = true; screenWake();
        morseKey.down(millis()); spkKeyTone(true, 600);
      }
      else if (mediaView) { mediaView=false; mediaVid.close(); if (mediaKind == 1) spkStop(); swallow=true;
        screenWake(); p4lcd::backlight(100); drawMedia(); }
      else if (frameOpen) { frameOpen=false; frameVid.close(); swallow=true;
        autoVizSuppressCurrent();   // chose Photo Slide/Frame: no auto-viz for this track on return
        screenWake(); p4lcd::backlight(100);
        if (setOpen) drawSettings(); else if (appsOpen) drawLauncher();
        else { std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock()); p4lcd::mirrorOn=true; drawMain(); } }
      else if (saverOpen && vizCtlTouch(x, y, true)) { swallow = true; screenWake(); }
      else if (saverOpen && y > 530 && (x < 110 || x > 914)) {   // prev/next visualizer arrows
        swallow = true; screenWake();
        int total = vizTotal();
        int cur = vizIndex >= 0 ? vizIndex : 0;
        vizIndex = (cur + (x > 914 ? 1 : total - 1)) % total;
        drawSaver();
      }
      else if (saverOpen && p4lcd::inBtn(bVizPhoto, x, y)) {   // photo background toggle
        swallow = true; screenWake(); vizPhotoToggle();
      }
      else if (saverOpen) { swallow = true; closeSaverToApp(); }   // tap centre: back to the app
      else if (!screenIsOn()) { screenWake(); p4lcd::backlight(100); swallow = true; if (listOpen) drawList(); else if (digiOpen) drawDigi(); else if (kiwiOpen) drawKiwi(); else if (radioOpen) drawRadio(); }
      else if (!masterStep && !listOpen && !radioOpen && !setOpen && !kbOpen && !booksOpen && !readerOpen && !kiwiOpen && !digiOpen && !saverOpen && !frameOpen && !appsOpen && !mediaOpen && !voiceOpen && !wxOpen && !newsOpen && !newsCatsOpen && !dailyOpen && hamOpen < 0 && !logOpen && !morseOpen && !gameIsOpen() && x >= p4lcd::X0 - 6 && x < p4lcd::X0 + 128 * p4lcd::SCALE + 6 && y >= p4lcd::Y0 - 6 && y < p4lcd::Y0 + 64 * p4lcd::SCALE + 6) {
        if (shelfUiOnHamClock()) {   // Ham Clock card: tap opens the full screen
          swallow = true; screenWake(); p4lcd::backlight(100);
          hamOpen = HAM_CLOCK; hamStart(hamOpen); drawHam();
        } else { fingerOnPage = true; screenWake(); }
      }
      else { screenWake(); pressedId = hit(x, y); pressX = x; pressY = y;
             if (gameIsOpen() && pressedId >= ID_GAME && pressedId < ID_GAME + 256) {
               // Fast path (3.6.69): games act on finger DOWN, not up --
               // Wayne's log showed 60-110ms act cost stacked on up-wait.
               int gid = pressedId; pressedId = -1; swallow = true;
               uint32_t t0 = millis(); act(gid);
               if (millis() - t0 > 150)
                 esp_rom_printf("[shelf touch] slow game act %d %lu ms\n", gid, (unsigned long)(millis() - t0));
             } else {
               esp_rom_printf("[shelf touch %lu ms] pressed id %d (%s)\n", (unsigned long)millis(), pressedId, idName(pressedId));
               drawId(pressedId, true);
             } }
    }
    if (d && down && saverOpen && vizCtlDrag >= 0) vizCtlTouch(x, y, false);   // slider drag
    if (!d && down) {                                            // finger up
      if (vizCtlDrag >= 0) { vizCtlDrag = -1; vizSaveSettings(); }
      if (morseOpen && morseMode == 5 && swallow) {
        morseKey.up(millis()); spkKeyTone(false); swallow = false; drawMorse();
      }
      int id = pressedId; pressedId = -1;
      // Release-hit tolerance (3.6.69): corner taps can press just outside
      // a button (pressed id -1) and release inside it (hit Close) -- that
      // tap used to do nothing. Accept the release hit when the press was
      // nearby. swallow=true (frame/media/saver consumed the down) must
      // NOT fall through to the button underneath.
      int pdx = pressX >= 0 ? fx - pressX : 999, pdy = pressY >= 0 ? fy - pressY : 999;
      bool nearPress = pdx * pdx + pdy * pdy <= 72 * 72;
      if (id < 0 && !swallow && nearPress) {
        int rh = hit(fx, fy);
        if (rh >= 0) id = rh;
      }
      pressX = pressY = -1;
      if (!gameIsOpen())
        esp_rom_printf("[shelf touch %lu ms] up at %d,%d id %d (%s) hit %d screenOn %d\n",
                       (unsigned long)millis(), fx, fy, id, idName(id), hit(fx, fy), (int)screenIsOn());
      if (id >= 0) {
        drawId(id, false);
        if (hit(fx, fy) == id || listOpen || nearPress) {   // song page / finger drift: where the finger went down is the tap
          esp_rom_printf("[shelf touch %lu ms] act %d (%s) begin\n", (unsigned long)millis(), id, idName(id));
          Serial.printf("[shelf touch] act %d (%s) begin\n", id, idName(id));
          uint32_t genBefore = p4lcd::presentGen;
          if (id == ID_SAVE || id == ID_HOT) drawWait("Restarting...");
          else if (id == ID_EQDL) drawWait("Starting eQSL download...");
          else if (id == ID_FRAME || id == ID_EQFRAME || id == ID_PHOTOSLIDE) drawWait("Scanning pictures...");
          else if (appMenu == 1 && id >= ID_APP && (id - ID_APP == 2 || id - ID_APP == 3 || id - ID_APP == 4)) drawWait("Scanning media...");
          else if (mediaOpen && id >= ID_MROW && id < ID_MROW + 7) drawWait("Loading photo...");
          else if (id == ID_KPLAY || id == ID_DIGIBAND || (id >= ID_DIGIMODE && id < ID_DIGIMODE + DIGI_NMODES)) drawWait("Connecting to KiwiSDR...");
          else if (radioOpen && id >= ID_ROW) drawWait("Connecting to station...");
          act(id);
          if (id != ID_OFF) {
            screenWake(); p4lcd::backlight(100);                 // never end an act asleep (radio blank, 3.6.31)
            // 3.6.36: no unconditional full repaint (that was a flicker on every
            // tap). Act handlers draw their own screen; only repaint when the
            // act presented nothing (e.g. Vol, Next page, Hold).
            if (p4lcd::presentGen == genBefore && !frameOpen && !mediaView) {
              if (gameIsOpen()) gameDraw(); else if (kbOpen) drawKeyboard(); else if (hamOpen >= 0) drawHam(); else if (logOpen) drawLog(); else if (morseOpen) drawMorse(); else if (readerOpen) drawReader(); else if (booksOpen) drawBooks(); else if (newsCatsOpen) drawNewsCats(); else if (newsOpen) drawNews(); else if (dailyOpen) drawDaily(); else if (wxOpen) drawWeather(); else if (voiceOpen) drawVoice(); else if (mediaOpen) drawMedia(); else if (digiOpen) drawDigi(); else if (kiwiOpen) drawKiwi(); else if (radioOpen) drawRadio(); else if (listOpen) drawList(); else if (saverOpen) drawSaver(); else if (setOpen) drawSettings(); else if (appsOpen) drawLauncher();
              else { drawSide(bHold); drawTitle(); drawInfo(); drawM(M_PLAY); drawM(M_SHUF); }
            }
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
  autoVizTick();   // after touch poll, so a finger down now counts as activity
  if ((listOpen || radioOpen) && now - lastInfo >= 1000) { lastInfo = now; screenWake(); }
  if (!listOpen && !radioOpen && !setOpen && !kbOpen && !booksOpen && !readerOpen && !kiwiOpen && !digiOpen && !saverOpen && !frameOpen && !appsOpen && !mediaOpen && !voiceOpen && !wxOpen && !newsOpen && !newsCatsOpen && !dailyOpen && hamOpen < 0 && !logOpen && !morseOpen && !gameIsOpen() && now - lastInfo >= 200) {                      // keep the player and buttons up to date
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
bool p4UiListOpen() { return gameIsOpen() || hamOpen >= 0 || logOpen || morseOpen || masterStep || listOpen || radioOpen || setOpen || kbOpen || booksOpen || readerOpen || kiwiOpen || digiOpen || saverOpen || frameOpen || appsOpen || mediaOpen || voiceOpen || wxOpen || newsOpen || newsCatsOpen || dailyOpen; }
#endif

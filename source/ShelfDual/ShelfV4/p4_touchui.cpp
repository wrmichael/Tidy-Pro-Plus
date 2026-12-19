// The Shelf on the ESP32-P4 7" board: the touch screen.
//   top left:  the usual 128x64 screen pages, 5x bigger (a tap there works like the PRG button)
//   right:     Next page, Hold page / Turn pages, Web address, Screen off
//   bottom:    the music player for the speaker: Songs, Prev, Play / Pause, Next, Stop, Vol -, Vol +, Shuffle
//   Songs:     a list of the MP3, WAV and MIDI files on the Music and MIDI shelves (and one folder down)
#if defined(SHELF_P4)
#include "shelf.h"
#include "p4_lcd.h"
#include "p4_speaker.h"
#include <algorithm>

void shelfUiNextPage();                             // main.cpp
void shelfUiToggleHold();
bool shelfUiHeld();
void shelfUiStatusPage();

using p4lcd::Btn;
static const uint16_t BLACK = 0x0841, PLATE = 0x10A2, FACE = 0x2124, INK = p4lcd::FG, EDGE = 0x3A6B,
                      ACCENT = 0x07E8, DIM = 0x8C71, WARN = 0xFD20;   // dark navy/teal home screen
#define F_BTN u8g2_font_helvB18_tf
#define F_TITLE u8g2_font_helvB24_tf
#define F_INFO u8g2_font_helvR18_tf

// ---- the main screen
static const Btn bNext = { 692, 18, 308, 62 }, bHold = { 692, 88, 308, 62 }, bWeb = { 692, 158, 308, 62 }, bOff = { 692, 228, 308, 62 }, bRadio = { 692, 298, 308, 40 };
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
  const char* t = &b == &bNext ? "Next page" : &b == &bHold ? (shelfUiHeld() ? "Turn pages" : "Hold page") : &b == &bWeb ? "Web address" : &b == &bRadio ? "Radio / SWL" : "Screen off";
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
  drawSide(bNext); drawSide(bHold); drawSide(bWeb); drawSide(bOff); drawSide(bRadio); drawViz();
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
    p4lcd::text(36, 508, "Speaker plays MP3/WAV/MIDI. These are web-only (Opus etc).", F_INFO, BLACK, WARN, 1, 792);
    p4lcd::text(36, 548, "Use /upload-folder for original MP3s. Tap Close.", F_INFO, WARN, BLACK, 1, 792);
    return;
  }
  spkPlayList(playable, shuffle ? -1 : first, shuffle);
  closeList();
}

// ---- radio / SWL screen: allowed public streams play on the speaker;
// WebSDR (KiwiSDR) and scanner feeds (Broadcastify) don't allow third-party
// device streaming, so those are bookmarks/notes here, not audio.
struct Station { const char* name; const char* url; };
static const Station STATIONS[] = {
  {"SomaFM Groove Salad", "https://ice1.somafm.com/groovesalad-128-mp3"},
  {"SomaFM Drone Zone", "https://ice1.somafm.com/dronezone-128-mp3"},
  {"SomaFM Lush", "https://ice1.somafm.com/lush-128-mp3"},
  {"SomaFM Secret Agent", "https://ice1.somafm.com/secretagent-128-mp3"},
  {"SomaFM Sonic Universe", "https://ice1.somafm.com/sonicuniverse-128-mp3"},
  {"SomaFM Illinois St Lounge", "https://ice1.somafm.com/illstreet-128-mp3"},
};
static bool radioOpen = false;
static const Btn bStop2 = { 860, 384, 140, 70 };
static void drawRadio() {
  std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock());
  p4lcd::fill(0, 0, p4lcd::W, p4lcd::H, BLACK);
  p4lcd::text(24, 14, "Radio / SWL", F_TITLE, INK, BLACK);
  for (int i = 0; i < 6; i++) {
    Btn b = rowBtn(i);
    p4lcd::fill(b.x, b.y, b.w, b.h, EDGE, false);
    p4lcd::fill(b.x + 2, b.y + 2, b.w - 4, b.h - 4, FACE);
    p4lcd::text(b.x + 16, b.y + 12, STATIONS[i].name, F_BTN, INK, FACE, 1, b.w - 32);
  }
  p4lcd::text(24, 420, "WebSDR / KiwiSDR: open kiwisdr.com on a phone or computer", F_INFO, DIM, BLACK);
  p4lcd::text(24, 452, "(its terms don't allow streaming inside other devices).", F_INFO, DIM, BLACK);
  p4lcd::text(24, 492, "Scanner feeds: Broadcastify terms likewise; use their app/site.", F_INFO, DIM, BLACK);
  p4lcd::button(bClose, "Close", F_BTN, FACE, INK, EDGE);
  p4lcd::button(bStop2, "Stop", F_BTN, FACE, INK, EDGE);
}

// ---- touches
static int pressedId = -1;                                       // what the finger went down on
static bool fingerOnPage = false, swallow = false;
enum { ID_NEXT = 100, ID_HOLD, ID_WEB, ID_OFF, ID_UP, ID_DOWN, ID_ALL, ID_SHUFALL, ID_CLOSE, ID_RADIO, ID_MUTE, ID_ROW = 200 };
static int hit(int x, int y) {
  if (radioOpen) {
    if (p4lcd::inBtn(bClose, x, y)) return ID_CLOSE;
    if (p4lcd::inBtn(bStop2, x, y)) return M_STOP;
    for (int r = 0; r < 6; r++) if (p4lcd::inBtn(rowBtn(r), x, y)) return ID_ROW + r;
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
  if (p4lcd::inBtn(bRadio, x, y)) return ID_RADIO;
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
  else if (id == ID_MUTE) drawViz();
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
    case ID_RADIO: return "Radio"; case ID_MUTE: return "Speaker on/off";
    case ID_UP: return "List Up"; case ID_DOWN: return "List Down";
    case ID_ALL: return "Play all"; case ID_SHUFALL: return "Shuffle all"; case ID_CLOSE: return "Close";
    default: return id >= ID_ROW ? "Song row" : "none";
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
    case ID_UP: if (listTop > 0) { listTop = std::max(0, listTop - ROWS); drawList(); return; } break;
    case ID_DOWN: if (listTop + ROWS < (int)songs.size()) { listTop += ROWS; drawList(); return; } break;
    case ID_ALL: playSongs(0, false); return;
    case ID_SHUFALL: playSongs(-1, true); return;
    case ID_CLOSE: if (radioOpen) { radioOpen = false; { std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock()); p4lcd::mirrorOn = true; } screenWake(); p4lcd::backlight(100); drawMain(); return; } closeList(); return;
    default:
      if (id >= ID_ROW && radioOpen) { spkPlayUrl(STATIONS[id - ID_ROW].url, STATIONS[id - ID_ROW].name);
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
  Serial.println("[shelf] AC9HP gold splash");
  delay(2000);
}
void p4UiBegin() {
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
  static uint32_t lastPoll = 0, lastInfo = 0;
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
      if (!screenIsOn()) { screenWake(); p4lcd::backlight(100); swallow = true; if (listOpen) drawList(); else if (radioOpen) drawRadio(); }
      else if (!listOpen && !radioOpen && x >= p4lcd::X0 - 6 && x < p4lcd::X0 + 128 * p4lcd::SCALE + 6 && y >= p4lcd::Y0 - 6 && y < p4lcd::Y0 + 64 * p4lcd::SCALE + 6) { fingerOnPage = true; screenWake(); }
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
            if (radioOpen) drawRadio(); else if (listOpen) drawList(); else drawMain();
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
  if (!listOpen && !radioOpen && now - lastInfo >= 200) {                      // keep the player and buttons up to date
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

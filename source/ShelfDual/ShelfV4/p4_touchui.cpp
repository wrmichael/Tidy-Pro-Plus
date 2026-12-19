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
static const uint16_t BLACK = 0x0000, PLATE = p4lcd::BG, FACE = 0x2124, INK = p4lcd::FG, EDGE = 0x4A69,
                      ACCENT = 0x1B5D, DIM = 0x8C71, WARN = 0xFD20;
#define F_BTN u8g2_font_helvB18_tf
#define F_TITLE u8g2_font_helvB24_tf
#define F_INFO u8g2_font_helvR18_tf

// ---- the main screen
static const Btn bNext = { 692, 18, 308, 70 }, bHold = { 692, 101, 308, 70 }, bWeb = { 692, 184, 308, 70 }, bOff = { 692, 267, 308, 70 };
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
  const char* t = &b == &bNext ? "Next page" : &b == &bHold ? (shelfUiHeld() ? "Turn pages" : "Hold page") : &b == &bWeb ? "Web address" : "Screen off";
  uint16_t face = &b == &bHold && shelfUiHeld() ? ACCENT : FACE;
  p4lcd::button(b, t, F_BTN, pressed ? INK : face, pressed ? BLACK : INK, EDGE);
}

static String mmss(uint32_t ms) { char b[16]; uint32_t s = ms / 1000; snprintf(b, sizeof b, "%u:%02u", (unsigned)(s / 60), (unsigned)(s % 60)); return b; }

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
}

static void drawMain() {
  {
    std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock());
    p4lcd::fill(0, 0, p4lcd::W, p4lcd::H, BLACK);
    p4lcd::frameAround();
    p4lcd::lastValid = false;                                    // the screen pages come back on the next draw
  }
  drawSide(bNext); drawSide(bHold); drawSide(bWeb); drawSide(bOff);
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
static void scanSongs() {
  songs.clear();
  FsGuard g;
  for (const char* shelf : { "/Music", "/MIDI" }) {
    std::vector<DirEnt> top; listDir(shelf, top, 3000);
    for (auto& e : top) {
      if (e.name.startsWith(".")) continue;
      String p = String(shelf) + "/" + e.name;
      if (!e.dir) { if (spkCanPlay(e.name)) songs.push_back(p); continue; }
      std::vector<DirEnt> sub; listDir(p, sub, 3000);              // one folder down (albums)
      for (auto& s : sub) if (!s.dir && !s.name.startsWith(".") && spkCanPlay(s.name)) songs.push_back(p + "/" + s.name);
      if (songs.size() > 4000) break;
    }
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
  p4lcd::fill(0, 0, p4lcd::W, p4lcd::H, BLACK);
  String h = "Songs: " + String(songs.size());
  if (songs.size() > ROWS) h += "     (" + String(listTop + 1) + "-" + String(std::min<int>(listTop + ROWS, songs.size())) + ")";
  p4lcd::text(24, 14, h.c_str(), F_TITLE, INK, BLACK);
  for (int r = 0; r < ROWS; r++) drawRow(r);
  if (songs.empty()) {
    p4lcd::text(40, 120, "No songs yet.", F_TITLE, INK, BLACK);
    p4lcd::text(40, 180, "Put MP3, WAV or MIDI files on the Music or MIDI shelf", F_INFO, DIM, BLACK);
    p4lcd::text(40, 216, "(from its web page), then tap Songs again.", F_INFO, DIM, BLACK);
  }
  p4lcd::button(bUp, "Up", F_BTN, FACE, INK, EDGE);
  p4lcd::button(bDown, "Down", F_BTN, FACE, INK, EDGE);
  p4lcd::button(bAll, "Play all", F_BTN, FACE, INK, EDGE);
  p4lcd::button(bShufAll, "Shuffle", F_BTN, FACE, INK, EDGE);
  p4lcd::button(bClose, "Close", F_BTN, FACE, INK, EDGE);
  p4lcd::text(24, 548, "Tap a song to play it (the rest follow).", F_INFO, DIM, BLACK);
}
static void openList() {
  { std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock()); p4lcd::mirrorOn = false; }
  listOpen = true;
  p4lcd::fill(0, 0, p4lcd::W, p4lcd::H, BLACK);
  p4lcd::text(24, 14, "Looking for songs...", F_TITLE, INK, BLACK);
  scanSongs();
  listTop = 0;
  String t = spkTitle();                                         // start at the song that's on
  if (t.length()) for (size_t i = 0; i < songs.size(); i++) if (songs[i].indexOf("/" + t + ".") >= 0) { listTop = i / ROWS * ROWS; break; }
  drawList();
}
static void closeList() {
  listOpen = false;
  p4lcd::mirrorOn = true;
  drawMain();
}

// ---- touches
static int pressedId = -1;                                       // what the finger went down on
static bool fingerOnPage = false, swallow = false;
enum { ID_NEXT = 100, ID_HOLD, ID_WEB, ID_OFF, ID_UP, ID_DOWN, ID_ALL, ID_SHUFALL, ID_CLOSE, ID_ROW = 200 };
static int hit(int x, int y) {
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
  else if (id >= ID_ROW) drawRow(id - ID_ROW, pressed);
  else {
    const Btn& b = id == ID_UP ? bUp : id == ID_DOWN ? bDown : id == ID_ALL ? bAll : id == ID_SHUFALL ? bShufAll : bClose;
    const char* t = id == ID_UP ? "Up" : id == ID_DOWN ? "Down" : id == ID_ALL ? "Play all" : id == ID_SHUFALL ? "Shuffle" : "Close";
    p4lcd::button(b, t, F_BTN, pressed ? INK : FACE, pressed ? BLACK : INK, EDGE);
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
    case ID_UP: if (listTop > 0) { listTop = std::max(0, listTop - ROWS); drawList(); return; } break;
    case ID_DOWN: if (listTop + ROWS < (int)songs.size()) { listTop += ROWS; drawList(); return; } break;
    case ID_ALL: spkPlayList(songs, 0, false); closeList(); return;
    case ID_SHUFALL: spkPlayList(songs, -1, true); closeList(); return;
    case ID_CLOSE: closeList(); return;
    default:
      if (id >= ID_ROW) { spkPlayList(songs, listTop + id - ID_ROW, spkShuffle()); closeList(); return; }
  }
}

// Full redraw (called periodically from loop): recovers the picture if the
// frame buffer was cleared/corrupted or the mirror cache went stale, which
// otherwise leaves a black screen with the backlight on.
void p4UiRedraw() {
  if (listOpen) { drawList(); return; }
  drawMain();
}

void p4UiBegin() {
  for (int i = 0; i < 8; i++) bm[i] = { 30 + i * 122, PY + 108, 112, 98 };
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
      if (!screenIsOn()) { screenWake(); swallow = true; }
      else if (!listOpen && x >= p4lcd::X0 - 6 && x < p4lcd::X0 + 128 * p4lcd::SCALE + 6 && y >= p4lcd::Y0 - 6 && y < p4lcd::Y0 + 64 * p4lcd::SCALE + 6) fingerOnPage = true;
      else { screenWake(); pressedId = hit(x, y); drawId(pressedId, true); }
    }
    if (!d && down) {                                            // finger up
      int id = pressedId; pressedId = -1;
      if (id >= 0) {
        drawId(id, false);
        if (hit(fx, fy) == id) act(id);
      }
      fingerOnPage = false; swallow = false;
    }
    down = d;
  }
  if (!listOpen && now - lastInfo >= 200) {                      // keep the player and buttons up to date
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
  }
  return fingerOnPage && !swallow;
}
#endif

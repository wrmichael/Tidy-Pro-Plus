// Games for The Shelf (Apps > Games). See p4_games.h.
// Layout (1024x600): title/score 8..56, play area 64..500, buttons
// Restart/Aux bottom-left, Close bottom-right (same box as other screens).
// Direction pad on the right for Snake/2048; Breakout paddle follows a
// finger held in the play area (polled in gameTick).
#if defined(SHELF_P4)
#include "p4_games.h"
#include "p4_lcd.h"
#include "p4_speaker.h"
#include "p4_cwtrain.h"
#include "shelf.h"   // store/onSD/FsGuard for Delve saves+scores
#include <Preferences.h>
#include <math.h>
#include <random>
#include <string>

#define F_BTN u8g2_font_helvB18_tf
#define F_TITLE u8g2_font_helvB24_tf
#define F_INFO u8g2_font_helvR18_tf
#define F_SMALL u8g2_font_6x10_tf

static const uint16_t BLACK = 0x0000;
static const uint16_t BG = 0x0841, PLATE = 0x10A2, FACE = 0x2124, INK = 0xE7DF,
                      EDGE = 0x3A6B, ACCENT = 0x07E8, DIM = 0x8C71, WARN = 0xFD20;
static const p4lcd::Btn bRestart = {24, 516, 180, 64}, bAux = {220, 516, 200, 64}, bAux2 = {436, 516, 180, 64},
                       bCloseG = {860, 516, 140, 64}, bMusic = {632, 516, 212, 64};
// direction pad (Snake / 2048)
static const p4lcd::Btn padBtn[4] = {{856, 116, 96, 84}, {748, 208, 96, 84},
                                     {964 - 96, 208, 96, 84}, {856, 300, 96, 84}};  // up left right down
static const char* GAME_NAMES[GAME_KINDS] = {"Snake", "Breakout", "2048",
  "Minesweeper", "Memory Pairs", "Callsign Copy", "Maze Muncher", "Asteroids",
  "Deep Delve", "Invaders", "Pong", "Simon Says", "Falling Blocks", "Frog Hop",
  "Missile Cmd", "Blackjack", "Lunar Lander", "Lights Out", "Connect Four",
  "Whack-a-Pig", "Centipede", "Star Defender", "Sokoban", "Reversi",
  "Tic-Tac-Toe", "Dice Yahtzee", "Hangman", "Flappy", "Bomber", "Doodle Hop", "Pig Hop", "Truck Haul"};

static int gKind = -1;
static bool gOver = false, gWon = false, gPaused = false;
static int gScore = 0, gBest[GAME_KINDS] = {0};
static int gTapX = 0, gTapY = 0;
static String gMsg;
static std::mt19937 gRng;
static bool gRngSeeded = false;

static void loadBest() {
  Preferences pr;
  if (pr.begin("games", true)) {
    for (int i = 0; i < GAME_KINDS; i++) gBest[i] = pr.getInt(GAME_NAMES[i], 0);
    pr.end();
  }
}
static void saveBest() {
  if (gScore <= gBest[gKind]) return;
  gBest[gKind] = gScore;
  Preferences pr;
  if (pr.begin("games", false)) { pr.putInt(GAME_NAMES[gKind], gScore); pr.end(); }
}
static int rnd(int n) { return n > 0 ? (int)(esp_random() % (uint32_t)n) : 0; }

// ---- Shared game screens (3.6.88, Wayne: every game gets splash /
// score / end screens, better graphics). Deep Delve already has its
// own richer set; the other 30 share this framework. State is a few
// statics + one small SD file per game (top 5) - no heap churn, no
// PSRAM stacks, draw opens no NVS (best preloaded in gameOpen).
enum { GS_SPLASH = 0, GS_PLAY, GS_END, GS_SCORES };
static int gScreen = GS_SPLASH;
static bool gEndRecorded = false, gNewBest = false;
static uint32_t gOverAt = 0;
static int gPrevBest = 0;
static bool tkHasSave = false; static int tkSavedScore = 0;  // Truck Haul save (preloaded, draw opens no NVS)
struct GameMeta { const char* tag; const char* how; uint16_t accent; };
static const GameMeta GAME_META[GAME_KINDS] = {
  {"Eat, grow, don't bite yourself", "Drag or pad to steer. Walls and tail are fatal.", 0x07E8},
  {"Smash the wall, mind the ball", "Hold a finger to move the paddle.", 0xFD20},
  {"Slide, merge, reach 2048", "Pad or drag to slide every tile.", 0xFBE0},
  {"18 mines hide in the field", "Tap to dig. Flag mode marks suspects.", 0xF800},
  {"Find all 12 pairs", "Tap two cards. Fewer moves, more points.", 0xF81F},
  {"Copy the callsign by ear", "Listen to the Morse, tap the match.", 0x07FF},
  {"Pellets, ghosts, power dots", "Drag or pad. Eat a power dot, hunt ghosts.", 0xFFE0},
  {"Blast the rocks, dodge the rest", "Pad turns and thrusts. Fire button shoots.", 0xC618},
  {"A dungeon crawl by AC9HP", "Find the stairs. Mind the mice.", 0xFD20},
  {"They're coming down", "Pad moves, Fire shoots. Don't let them land.", 0x07E0},
  {"First to seven", "Pad moves your paddle. Beat the AI.", 0xFFFF},
  {"Watch, listen, repeat", "Tap the pads back in order.", 0xA2FF},
  {"Stack, clear, survive", "Pad moves/rotates. Drop slams it down.", 0x2D7F},
  {"Five frogs to get home", "Pad hops. Roads and rivers both kill.", 0x07E0},
  {"Save the cities", "Tap the sky to intercept incoming fire.", 0xFD20},
  {"Beat the dealer to 21", "Hit or Stand. Chips are your score.", 0x07E8},
  {"Land soft on the pad", "Pad fires thrusters. Fuel is limited.", 0xC618},
  {"Turn every light out", "Tapping flips neighbours too.", 0xFFE0},
  {"Four in a row wins", "Tap a column to drop your disc.", 0xF800},
  {"Whack the pigs, fast", "Tap pigs as they pop up. 30 seconds.", 0xFBB6},
  {"The centipede descends", "Pad moves, Fire shoots the segments.", 0x07E0},
  {"Defend the stars", "Pad moves, Fire shoots. Dodge return fire.", 0x07FF},
  {"Push every crate home", "Pad walks. Crates only push, never pull.", 0xFD20},
  {"Flip the board your colour", "Tap a legal square to flip a line.", 0x07E8},
  {"Three in a row", "Tap a square. The AI rarely blunders.", 0xFFFF},
  {"13 rounds of dice", "Roll, hold dice, pick a category.", 0xF81F},
  {"Guess the word, save the man", "Tap letters. Seven misses ends it.", 0xC618},
  {"Thread the pipes", "Tap or Flap to climb. Gravity does the rest.", 0xFFE0},
  {"Bomb the baddies, dodge blasts", "Pad moves, Bomb drops. Mind your own fuse.", 0xF800},
  {"Bounce ever higher", "Hold a finger: ball steers toward it.", 0x07FF},
  {"A flying pig crosses over", "Pad hops, Fly skips rows. Hawks hunt you.", 0xFBB6},
  {"Haul freight, blast bandits", "Bandits chase from behind: OIL/SMOKE them. SAVE keeps your haul.", 0xFD20},
};
static bool gsSD() { return onSD && store; }
static String gsScorePath() {
  String n = GAME_NAMES[gKind]; n.replace(" ", "_");
  return "/Games/scores/" + n + ".txt";
}
static int gsScores(int out[5]) {
  if (!gsSD()) return 0;
  String in; { FsGuard g; File f = store->open(gsScorePath());
    if (!f) return 0; in = f.readString(); f.close(); }
  int n = 0, pos = 0;
  while (n < 5 && pos < (int)in.length()) {
    int nl = in.indexOf('\n', pos); if (nl < 0) nl = in.length();
    int v = in.substring(pos, nl).toInt(); if (v > 0) out[n++] = v;
    pos = nl + 1;
  }
  return n;
}
static void gsRecordScore() {
  if (gEndRecorded) return; gEndRecorded = true;
  gNewBest = gScore > gPrevBest && gScore > 0;
  if (!gsSD() || gScore <= 0) return;
  int list[6]; int n = gsScores(list); list[n++] = gScore;
  for (int i = 0; i < n; i++) for (int j = i + 1; j < n; j++)
    if (list[j] > list[i]) { int t = list[i]; list[i] = list[j]; list[j] = t; }
  if (n > 5) n = 5;
  String out; for (int i = 0; i < n; i++) out += String(list[i]) + "\n";
  FsGuard g; store->mkdir("/Games"); store->mkdir("/Games/scores");
  File f = store->open(gsScorePath(), FILE_WRITE);
  if (f) { f.print(out); f.close(); }
}
// Procedural motif art per game: cheap shapes, consistent style.
static void gsMotif(int cx, int cy, uint16_t a) {
  using namespace p4lcd;
  switch (gKind) {
    case GAME_SNAKE: for (int i = 0; i < 6; i++) roundRect(cx - 90 + i * 30, cy - 14 + (i % 2) * 22, 26, 26, 8, i == 5 ? 0xFFE0 : a);
      discAA(cx + 120, cy + 8, 13, 0xF800); break;
    case GAME_BREAKOUT: { const uint16_t c[3] = {0xF800, 0xFD20, 0xFFE0};
      for (int r = 0; r < 3; r++) for (int i = 0; i < 5; i++) roundRect(cx - 110 + i * 46, cy - 46 + r * 26, 40, 20, 5, c[r]);
      roundRect(cx - 55, cy + 44, 110, 14, 7, a); discAA(cx + 30, cy + 24, 10, 0xFFFF); } break;
    case GAME_2048: { const char* t[4] = {"2", "4", "8", "16"};
      for (int i = 0; i < 4; i++) { roundRect(cx - 118 + i * 62, cy - 30, 56, 56, 10, i == 3 ? a : FACE);
        text(cx - 118 + i * 62 + (56 - textW(t[i], F_BTN)) / 2, cy - 16, t[i], F_BTN, INK, i == 3 ? a : FACE); } } break;
    case GAME_MINES: discAA(cx, cy, 30, 0x2124); ringAA(cx, cy, 30, a, 3);
      for (int i = 0; i < 8; i++) { float an = i * 0.785f; lineAA(cx + cosf(an) * 30, cy + sinf(an) * 30, cx + cosf(an) * 48, cy + sinf(an) * 48, a, 5); }
      discAA(cx - 10, cy - 12, 7, 0xFFFF); break;
    case GAME_MEMORY: for (int i = 0; i < 3; i++) { roundRect(cx - 100 + i * 72, cy - 42, 60, 84, 10, i == 1 ? a : FACE);
      text(cx - 100 + i * 72 + 18, cy - 14, i == 1 ? "A" : "?", F_TITLE, i == 1 ? BLACK : DIM, i == 1 ? a : FACE); } break;
    case GAME_CALLSIGN: { const int w[5] = {14, 44, 14, 44, 14}; int x = cx - 90;
      for (int i = 0; i < 5; i++) { roundRect(x, cy - 16, w[i], 32, 8, a); x += w[i] + 16; } } break;
    case GAME_MAZE: discWedge(cx - 40, cy, 42, 1, 0, 0.55f, 0xFFE0);
      for (int i = 0; i < 3; i++) discAA(cx + 30 + i * 42, cy, 8, 0xFFFF);
      roundRect(cx + 96, cy - 34, 44, 58, 20, 0xF800); discAA(cx + 108, cy - 12, 6, 0xFFFF); discAA(cx + 128, cy - 12, 6, 0xFFFF); break;
    case GAME_ASTEROIDS: case GAME_GALAGA: case GAME_INVADERS: case GAME_CENTIPEDE:
      triAA(cx, cy - 52, cx - 34, cy + 40, cx + 34, cy + 40, a);
      triAA(cx, cy + 52, cx - 14, cy + 30, cx + 14, cy + 30, 0xFD20);
      discAA(cx - 110, cy - 30, 16, DIM); discAA(cx + 115, cy + 6, 22, DIM); discAA(cx + 90, cy - 44, 9, DIM); break;
    case GAME_PONG: roundRect(cx - 130, cy - 44, 16, 88, 8, a); roundRect(cx + 114, cy - 20, 16, 88, 8, INK);
      discAA(cx + 20, cy - 10, 13, 0xFFFF);
      for (int i = 0; i < 5; i++) fill(cx - 3, cy - 60 + i * 28, 6, 16, DIM, false); break;
    case GAME_SIMON: { const uint16_t c[4] = {0x07E0, 0xF800, 0xFFE0, 0x2D7F};
      for (int i = 0; i < 4; i++) roundRect(cx - 78 + (i % 2) * 82, cy - 78 + (i / 2) * 82, 74, 74, 16, c[i]); } break;
    case GAME_TETRIS: { const uint16_t c[4] = {0x07FF, 0xFFE0, 0xA2FF, 0x07E0};
      const int xy[4][2] = {{-66, 6}, {-22, 6}, {22, 6}, {-22, -38}};
      for (int i = 0; i < 4; i++) roundRect(cx + xy[i][0], cy + xy[i][1], 40, 40, 6, c[i]); } break;
    case GAME_FROGGER: case GAME_WHACK: case GAME_PIGHOP: {
      uint16_t body = gKind == GAME_FROGGER ? 0x07E0 : 0xFBB6;
      discAA(cx, cy + 6, 46, body); discAA(cx - 26, cy - 34, 17, body); discAA(cx + 26, cy - 34, 17, body);
      discAA(cx - 26, cy - 36, 8, 0xFFFF); discAA(cx + 26, cy - 36, 8, 0xFFFF);
      discAA(cx - 26, cy - 36, 4, BLACK); discAA(cx + 26, cy - 36, 4, BLACK);
      if (gKind != GAME_FROGGER) { discAA(cx, cy + 14, 17, 0xF8D2);
        discAA(cx - 7, cy + 14, 4, 0xC000); discAA(cx + 7, cy + 14, 4, 0xC000); }
      if (gKind == GAME_PIGHOP) { triAA(cx - 44, cy - 6, cx - 118, cy - 52, cx - 96, cy + 12, 0xFFFF);
        triAA(cx + 44, cy - 6, cx + 118, cy - 52, cx + 96, cy + 12, 0xFFFF); } } break;
    case GAME_MISSILE: for (int i = 0; i < 4; i++) roundRect(cx - 120 + i * 66, cy + 18, 52, 34, 4, FACE);
      lineAA(cx - 90, cy - 56, cx - 30, cy + 10, 0xF800, 4); discAA(cx - 30, cy + 10, 18, 0xFD20);
      lineAA(cx + 40, cy + 16, cx + 86, cy - 40, a, 4); discAA(cx + 86, cy - 40, 12, 0xFFE0); break;
    case GAME_BLACKJACK: roundRect(cx - 92, cy - 58, 84, 116, 10, 0xFFFF);
      roundRect(cx + 8, cy - 58, 84, 116, 10, 0xFFFF);
      text(cx - 74, cy - 40, "A", F_TITLE, BLACK, 0xFFFF);
      text(cx + 26, cy - 40, "K", F_TITLE, 0xF800, 0xFFFF); break;
    case GAME_LANDER: triAA(cx, cy - 56, cx - 36, cy + 22, cx + 36, cy + 22, a);
      lineAA(cx - 24, cy + 22, cx - 44, cy + 52, INK, 5); lineAA(cx + 24, cy + 22, cx + 44, cy + 52, INK, 5);
      fill(cx - 90, cy + 54, 180, 8, DIM, false); discAA(cx + 110, cy - 44, 16, 0xC618); break;
    case GAME_LIGHTS: for (int i = 0; i < 9; i++)
      discAA(cx - 52 + (i % 3) * 52, cy - 52 + (i / 3) * 52, 20, (i % 2) ? FACE : a); break;
    case GAME_CONNECT4: roundRect(cx - 92, cy - 62, 184, 124, 12, 0x2D7F);
      for (int r = 0; r < 3; r++) for (int i = 0; i < 4; i++)
        discAA(cx - 63 + i * 42, cy - 36 + r * 38, 16, (r + i) % 3 == 0 ? 0xF800 : (r + i) % 3 == 1 ? 0xFFE0 : ::BG); break;
    case GAME_SOKOBAN: roundRect(cx - 44, cy - 44, 88, 88, 8, 0xB5A0);
      lineAA(cx - 44, cy - 44, cx + 44, cy + 44, 0x6B40, 6); lineAA(cx + 44, cy - 44, cx - 44, cy + 44, 0x6B40, 6);
      ringAA(cx + 96, cy + 30, 24, a, 4); break;
    case GAME_REVERSI: roundRect(cx - 70, cy - 70, 140, 140, 10, 0x04A0);
      discAA(cx - 34, cy - 34, 26, BLACK); discAA(cx + 34, cy - 34, 26, 0xFFFF);
      discAA(cx - 34, cy + 34, 26, 0xFFFF); discAA(cx + 34, cy + 34, 26, BLACK); break;
    case GAME_TICTAC: lineAA(cx - 30, cy - 66, cx - 30, cy + 66, DIM, 6);
      lineAA(cx + 30, cy - 66, cx + 30, cy + 66, DIM, 6);
      lineAA(cx - 66, cy - 30, cx + 66, cy - 30, DIM, 6);
      lineAA(cx - 66, cy + 30, cx + 66, cy + 30, DIM, 6);
      lineAA(cx - 52, cy - 52, cx - 8, cy - 8, a, 8); lineAA(cx - 8, cy - 52, cx - 52, cy - 8, a, 8);
      ringAA(cx + 30, cy + 30, 20, 0xF800, 7); break;
    case GAME_YAHTZEE: for (int d = 0; d < 2; d++) { int x = cx - 86 + d * 92;
        roundRect(x, cy - 42, 84, 84, 14, 0xFFFF);
        const int px[5] = {20, 64, 42, 20, 64}, py[5] = {20, 20, 42, 64, 64};
        for (int i = 0; i < (d ? 3 : 5); i++) discAA(x + px[i], cy - 42 + py[i], 9, d ? 0xF800 : BLACK); } break;
    case GAME_HANGMAN: lineAA(cx - 70, cy + 62, cx - 70, cy - 62, INK, 7);
      lineAA(cx - 70, cy - 62, cx + 40, cy - 62, INK, 7);
      lineAA(cx + 40, cy - 62, cx + 40, cy - 30, a, 5);
      ringAA(cx + 40, cy - 8, 21, a, 6);
      lineAA(cx + 40, cy + 14, cx + 40, cy + 52, a, 7); break;
    case GAME_FLAPPY: discAA(cx - 30, cy, 40, 0xFFE0); triAA(cx + 2, cy - 8, cx + 52, cy + 6, cx + 2, cy + 20, 0xFD20);
      discAA(cx - 14, cy - 16, 10, 0xFFFF); discAA(cx - 12, cy - 16, 5, BLACK);
      fill(cx + 96, cy - 80, 44, 96, 0x07E0, false); fill(cx + 96, cy + 34, 44, 70, 0x07E0, false); break;
    case GAME_BOMBER: discAA(cx, cy + 12, 44, 0x2124); ringAA(cx, cy + 12, 44, a, 3);
      lineAA(cx + 18, cy - 24, cx + 44, cy - 52, 0xFD20, 6); discAA(cx + 50, cy - 56, 11, 0xFFE0);
      discAA(cx - 14, cy - 2, 8, 0xFFFF); break;
    case GAME_DOODLE: discAA(cx, cy - 26, 34, a); discAA(cx - 12, cy - 36, 7, 0xFFFF);
      discAA(cx + 12, cy - 36, 7, 0xFFFF); discAA(cx - 12, cy - 36, 3, BLACK); discAA(cx + 12, cy - 36, 3, BLACK);
      roundRect(cx - 120, cy + 30, 96, 16, 8, 0x07E0); roundRect(cx + 30, cy + 58, 96, 16, 8, 0x07E0); break;
    case GAME_TRUCK: roundRect(cx - 130, cy - 42, 170, 72, 8, 0xE7DF);
      for (int i = 0; i < 4; i++) fill(cx - 112 + i * 42, cy - 42, 4, 72, 0xC618, false);
      text(cx - 88, cy - 16, "AC9HP", F_BTN, 0x001F, 0xE7DF);
      roundRect(cx + 42, cy - 28, 74, 58, 10, a);
      fill(cx + 82, cy - 20, 26, 24, 0xBFFF, false);
      fill(cx + 112, cy + 2, 10, 18, 0x2945, false);
      discAA(cx - 92, cy + 36, 17, BLACK); discAA(cx - 92, cy + 36, 7, 0xC618);
      discAA(cx - 48, cy + 36, 17, BLACK); discAA(cx - 48, cy + 36, 7, 0xC618);
      discAA(cx + 78, cy + 36, 17, BLACK); discAA(cx + 78, cy + 36, 7, 0xC618);
      fill(cx - 140, cy + 52, 280, 6, DIM, false); break;
    default: discAA(cx, cy, 44, a); break;
  }
}
static void gsBackdrop(uint16_t a) {
  using namespace p4lcd;
  gradV(0, 0, W, H, 0x1082, 0x0008);
  for (int i = 0; i < 40; i++) {   // deterministic starfield
    int x = (i * 2654435761u >> 8) % W, y = (i * 40503u >> 4) % H;
    discAA(x, y, (i % 3) + 1, i % 5 ? DIM : a);
  }
  roundRect(10, 10, W - 20, H - 20, 22, a);
  roundRect(14, 14, W - 28, H - 28, 20, 0x0008);
  gradV(14, 14, W - 28, H - 28, 0x1082, 0x0008);
}
static void gsCenter(int y, const char* t, const uint8_t* f, uint16_t c, int scale = 1) {
  p4lcd::text((1024 - p4lcd::textW(t, f, scale)) / 2, y, t, f, c, 0x0008, scale);
}
static const p4lcd::Btn gsBtnPlay = {312, 428, 400, 72}, gsBtnScores = {212, 516, 280, 64},
                        gsBtnQuit = {532, 516, 280, 64}, gsBtnBack = {362, 516, 300, 64};
static void gsDrawSplash() {
  using namespace p4lcd;
  Batch batch; mirrorOn = false;
  uint16_t a = GAME_META[gKind].accent;
  gsBackdrop(a);
  int scale = textW(GAME_NAMES[gKind], F_TITLE, 2) < 940 ? 2 : 1;
  textGold((1024 - textW(GAME_NAMES[gKind], F_TITLE, scale)) / 2, 44, GAME_NAMES[gKind], F_TITLE, 0x0008, scale);
  gsCenter(scale == 2 ? 150 : 110, GAME_META[gKind].tag, F_INFO, a);
  gsMotif(512, 258, a);
  gsCenter(356, GAME_META[gKind].how, F_INFO, INK);
  char b[64]; snprintf(b, sizeof b, "Best %d", gBest[gKind]);
  gsCenter(392, b, F_BTN, 0xFFE0);
  if (gKind == GAME_TRUCK && tkHasSave) {
    char cb[48]; snprintf(cb, sizeof cb, "CONTINUE %d", tkSavedScore);
    button({202, 428, 300, 72}, cb, F_BTN, a, BLACK, EDGE);
    button({522, 428, 300, 72}, "NEW HAUL", F_BTN, FACE, INK, EDGE);
  } else button(gsBtnPlay, "PLAY", F_TITLE, a, BLACK, EDGE);
  button(gsBtnScores, "Scores", F_BTN, FACE, INK, EDGE);
  button(gsBtnQuit, "Close", F_BTN, FACE, INK, EDGE);
  flush(0, 0, W, H);
}
static void gsDrawScores() {
  using namespace p4lcd;
  Batch batch; mirrorOn = false;
  uint16_t a = GAME_META[gKind].accent;
  gsBackdrop(a);
  textGold((1024 - textW("HIGH SCORES", F_TITLE, 1)) / 2, 48, "HIGH SCORES", F_TITLE, 0x0008, 1);
  gsCenter(112, GAME_NAMES[gKind], F_BTN, a);
  roundRect(262, 160, 500, 320, 18, FACE);
  int list[5]; int n = gsScores(list);
  if (!gsSD()) gsCenter(230, "No SD card - best only", F_INFO, WARN);
  else if (!n) gsCenter(230, "No scores yet. Be the first!", F_INFO, DIM);
  for (int i = 0; i < n; i++) {
    char b[48]; snprintf(b, sizeof b, "%d.   %d", i + 1, list[i]);
    text(362, 192 + i * 54, b, F_TITLE, i == 0 ? 0xFFE0 : INK, FACE);
  }
  char b[64]; snprintf(b, sizeof b, "Best %d", gBest[gKind]);
  gsCenter(492 - 54, b, F_INFO, DIM);
  button(gsBtnBack, "Back", F_BTN, FACE, INK, EDGE);
  flush(0, 0, W, H);
}
static void gsDrawEnd() {
  using namespace p4lcd;
  Batch batch; mirrorOn = false;
  uint16_t a = GAME_META[gKind].accent;
  gsBackdrop(a);
  const char* head = gWon ? "YOU WIN!" : "GAME OVER";
  textGold((1024 - textW(head, F_TITLE, 2)) / 2, 40, head, F_TITLE, 0x0008, 2);
  gsMotif(512, 208, a);
  if (gMsg.length()) gsCenter(292, gMsg.c_str(), F_INFO, gWon ? ACCENT : WARN);
  char b[96];
  snprintf(b, sizeof b, "Score %d", gScore);
  gsCenter(330, b, F_TITLE, INK);
  if (gNewBest) gsCenter(386, "NEW BEST!", F_BTN, 0xFFE0);
  else { snprintf(b, sizeof b, "Best %d", gBest[gKind]); gsCenter(386, b, F_BTN, DIM); }
  button(gsBtnPlay, "PLAY AGAIN", F_TITLE, a, BLACK, EDGE);
  button(gsBtnScores, "Scores", F_BTN, FACE, INK, EDGE);
  button(gsBtnQuit, "Menu", F_BTN, FACE, INK, EDGE);
  flush(0, 0, W, H);
}


// ---------- Snake: 32x18 grid, cell 24 ----------
static const int SN_W = 32, SN_H = 18, SN_CELL = 24, SN_X = 24, SN_Y = 64;
static uint16_t snSeg[SN_W * SN_H];
static int snLen = 0, snHead = 0, snDir = 2, snNextDir = 2, snFood = 0;
static uint32_t snStepAt = 0;
static uint16_t snPrev[SN_W * SN_H]; static int snPrevLen = 0, snPrevHead = 0;
static uint32_t snStepMs = 160, snFrameAt = 0;
static bool snAt(int cell) {
  for (int i = 0; i < snLen; i++) if (snSeg[(snHead - i + SN_W * SN_H) % (SN_W * SN_H)] == cell) return true;
  return false;
}
static void snPlaceFood() {
  do { snFood = rnd(SN_W * SN_H); } while (snAt(snFood));
}
static void snReset() {
  snLen = 4; snHead = 3; snDir = snNextDir = 2;
  for (int i = 0; i < 4; i++) snSeg[i] = 9 * SN_W + (12 + i);
  snPlaceFood(); snStepAt = millis() + 160; snPrevLen = snLen; snPrevHead = snHead; memcpy(snPrev, snSeg, sizeof snSeg);
}
static void snStep() {
  memcpy(snPrev, snSeg, sizeof snSeg); snPrevLen = snLen; snPrevHead = snHead;
  static const int DX[4] = {0, -1, 1, 0}, DY[4] = {-1, 0, 0, 1};
  snDir = snNextDir;
  int head = snSeg[snHead];
  int x = head % SN_W + DX[snDir], y = head / SN_W + DY[snDir];
  if (x < 0 || x >= SN_W || y < 0 || y >= SN_H || snAt(y * SN_W + x)) {
    gOver = true; gMsg = "Game over - tap Restart"; saveBest(); return;
  }
  snHead = (snHead + 1) % (SN_W * SN_H);
  snSeg[snHead] = y * SN_W + x;
  if (snSeg[snHead] == snFood) { if (snLen < SN_W * SN_H) snLen++; gScore += 10; snPlaceFood(); }
}

// ---------- Breakout ----------
static const int BR_COLS = 10, BR_ROWS = 5;
static uint8_t brBrick[BR_ROWS][BR_COLS];
static float brBallX, brBallY, brVX, brVY, brPaddleX;
static int brLives = 3, brLeft = 0;
static uint32_t brFrameAt = 0;
static void brResetBall() {
  brBallX = 512; brBallY = 420; brVX = 3.2f; brVY = -4.2f; brPaddleX = 512;
}
static void brReset() {
  brLeft = 0;
  for (int r = 0; r < BR_ROWS; r++)
    for (int c = 0; c < BR_COLS; c++) { brBrick[r][c] = 1; brLeft++; }
  brLives = 3; brResetBall(); brFrameAt = millis();
}
static void brStep() {
  brBallX += brVX; brBallY += brVY;
  if (brBallX < 36) { brBallX = 36; brVX = fabsf(brVX); }
  if (brBallX > 988) { brBallX = 988; brVX = -fabsf(brVX); }
  if (brBallY < 76) { brBallY = 76; brVY = fabsf(brVY); }
  // bricks: x 44..980 (10 x 92 + gaps), y 96..96+5*34
  int bc = (int)((brBallX - 44) / 94), brow = (int)((brBallY - 96) / 34);
  if (bc >= 0 && bc < BR_COLS && brow >= 0 && brow < BR_ROWS && brBrick[brow][bc]) {
    brBrick[brow][bc] = 0; brLeft--; gScore += 10 * (BR_ROWS - brow);
    brVY = -brVY;
    if (!brLeft) { gOver = true; gWon = true; gMsg = "Wall cleared - you win!"; saveBest(); return; }
  }
  // paddle y 468..484, width 150
  if (brVY > 0 && brBallY > 456 && brBallY < 486 && fabsf(brBallX - brPaddleX) < 82) {
    brVY = -fabsf(brVY) * 1.02f;
    brVX += (brBallX - brPaddleX) / 28.0f;
    if (brVX > 7) brVX = 7; if (brVX < -7) brVX = -7;
    brBallY = 456;
  }
  if (brBallY > 512) {
    if (--brLives <= 0) { gOver = true; gMsg = "Game over - tap Restart"; saveBest(); }
    else { gMsg = String(brLives) + " ball(s) left"; brResetBall(); }
  }
}

// ---------- 2048 ----------
static int t2Cell[16];
static void t2Spawn() {
  int empty[16], n = 0;
  for (int i = 0; i < 16; i++) if (!t2Cell[i]) empty[n++] = i;
  if (n) t2Cell[empty[rnd(n)]] = rnd(10) ? 2 : 4;
}
static void t2Reset() {
  for (int i = 0; i < 16; i++) t2Cell[i] = 0;
  t2Spawn(); t2Spawn();
}
static bool t2Move(int dir) {   // 0 up 1 left 2 right 3 down
  bool moved = false;
  for (int line = 0; line < 4; line++) {
    int idx[4];
    for (int k = 0; k < 4; k++) {
      int r = dir == 0 ? k : dir == 3 ? 3 - k : line;
      int c = dir == 1 ? k : dir == 2 ? 3 - k : line;
      idx[k] = r * 4 + c;
    }
    int vals[4], n = 0;
    for (int k = 0; k < 4; k++) if (t2Cell[idx[k]]) vals[n++] = t2Cell[idx[k]];
    int out[4] = {0, 0, 0, 0}; int m = 0;
    for (int k = 0; k < n; k++) {
      if (k + 1 < n && vals[k] == vals[k + 1]) { out[m++] = vals[k] * 2; gScore += vals[k] * 2; k++; }
      else out[m++] = vals[k];
    }
    for (int k = 0; k < 4; k++) if (t2Cell[idx[k]] != out[k]) { t2Cell[idx[k]] = out[k]; moved = true; }
  }
  if (moved) {
    t2Spawn();
    for (int i = 0; i < 16; i++) if (t2Cell[i] == 2048 && !gWon) { gWon = true; gMsg = "2048! Keep going or Restart"; }
    bool any = false;
    for (int i = 0; i < 16 && !any; i++) {
      if (!t2Cell[i]) any = true;
      if (i % 4 < 3 && t2Cell[i] == t2Cell[i + 1]) any = true;
      if (i < 12 && t2Cell[i] == t2Cell[i + 4]) any = true;
    }
    if (!any) { gOver = true; gMsg = "No moves left - tap Restart"; saveBest(); }
  }
  return moved;
}

// ---------- Minesweeper: 14x8, cell 52, 18 mines ----------
static const int MS_W = 14, MS_H = 8, MS_CELL = 52, MS_X = 24, MS_Y = 72, MS_MINES = 18;
static uint8_t msMine[MS_W * MS_H], msShown[MS_W * MS_H], msFlag[MS_W * MS_H];
static bool msFlagMode = false, msPlaced = false;
static int msRevealed = 0, msFlags = 0;
static uint32_t msStartAt = 0;
static int msNear(int i) {
  int x = i % MS_W, y = i / MS_W, n = 0;
  for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
    int nx = x + dx, ny = y + dy;
    if (nx >= 0 && nx < MS_W && ny >= 0 && ny < MS_H && msMine[ny * MS_W + nx]) n++;
  }
  return n;
}
static void msReset() {
  memset(msMine, 0, sizeof msMine); memset(msShown, 0, sizeof msShown); memset(msFlag, 0, sizeof msFlag);
  msPlaced = false; msFlagMode = false; msRevealed = 0; msFlags = 0; msStartAt = millis();
}
static void msPlace(int safe) {
  int placed = 0;
  while (placed < MS_MINES) {
    int i = rnd(MS_W * MS_H);
    int dx = abs(i % MS_W - safe % MS_W), dy = abs(i / MS_W - safe / MS_W);
    if (msMine[i] || (dx <= 1 && dy <= 1)) continue;
    msMine[i] = 1; placed++;
  }
  msPlaced = true;
}
static void msReveal(int i) {
  if (msShown[i] || msFlag[i]) return;
  // iterative flood fill
  static uint16_t stack[MS_W * MS_H]; int sp = 0;
  stack[sp++] = i;
  while (sp) {
    int c = stack[--sp];
    if (msShown[c] || msFlag[c]) continue;
    msShown[c] = 1; msRevealed++;
    if (msNear(c) == 0) {
      int x = c % MS_W, y = c / MS_W;
      for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
        int nx = x + dx, ny = y + dy;
        if (nx >= 0 && nx < MS_W && ny >= 0 && ny < MS_H && !msShown[ny * MS_W + nx])
          stack[sp++] = ny * MS_W + nx;
      }
    }
  }
}
static void msTap(int i) {
  if (gOver) return;
  if (msFlagMode) {
    if (!msShown[i]) { msFlag[i] = !msFlag[i]; msFlags += msFlag[i] ? 1 : -1; }
    return;
  }
  if (msFlag[i] || msShown[i]) return;
  if (!msPlaced) msPlace(i);
  if (msMine[i]) {
    msShown[i] = 1; gOver = true; gMsg = "Boom! Tap Restart";
    gScore = msRevealed; saveBest(); return;
  }
  msReveal(i);
  gScore = msRevealed;
  if (msRevealed >= MS_W * MS_H - MS_MINES) {
    gOver = true; gWon = true;
    gScore = 1000 - (int)((millis() - msStartAt) / 1000);
    if (gScore < 100) gScore = 100;
    gMsg = "Field cleared - you win!"; saveBest();
  }
}

// ---------- Memory Pairs: 6x4 ----------
static const int MP_COLS = 6, MP_ROWS = 4;
static uint8_t mpCard[24], mpState[24];   // state 0 down 1 up 2 matched
static int mpFirst = -1, mpSecond = -1, mpMoves = 0, mpMatched = 0;
static uint32_t mpFlipAt = 0;
static void mpReset() {
  for (int i = 0; i < 24; i++) { mpCard[i] = i / 2; mpState[i] = 0; }
  for (int i = 23; i > 0; i--) { int j = rnd(i + 1); uint8_t t = mpCard[i]; mpCard[i] = mpCard[j]; mpCard[j] = t; }
  mpFirst = mpSecond = -1; mpMoves = 0; mpMatched = 0; mpFlipAt = 0;
}
static void mpTap(int i) {
  if (gOver || mpState[i] || mpSecond >= 0) return;
  mpState[i] = 1;
  if (mpFirst < 0) { mpFirst = i; return; }
  mpSecond = i; mpMoves++;
  if (mpCard[mpFirst] == mpCard[mpSecond]) {
    mpState[mpFirst] = mpState[mpSecond] = 2;
    mpMatched++; gScore = mpMatched * 100 - mpMoves * 5;
    mpFirst = mpSecond = -1;
    if (mpMatched == 12) { gOver = true; gWon = true; gMsg = "All pairs found!"; saveBest(); }
  } else mpFlipAt = millis() + 800;
}

// ---------- Callsign Copy ----------
static String ccAnswer, ccChoice[4];
static int ccStreak = 0;
static void ccPlay() {
  if (!ccAnswer.length()) return;
  Serial.printf("[games] callsign copy play muted %d\n", (int)spkMuted());
  if (spkMuted()) gMsg = "Speaker is muted - unmute (SPK) to hear the call";
  spkToneSegments(cwt::play(ccAnswer.c_str(), 20, 14), 600);
}
static void ccNewRound() {
  if (!gRngSeeded) { gRng.seed(esp_random()); gRngSeeded = true; }
  ccAnswer = cwt::callsign(gRng).c_str();
  int right = rnd(4);
  for (int i = 0; i < 4; i++) {
    if (i == right) { ccChoice[i] = ccAnswer; continue; }
    do { ccChoice[i] = cwt::callsign(gRng).c_str(); } while (ccChoice[i] == ccAnswer);
  }
  ccPlay();
}
static void ccTap(int i) {
  if (ccChoice[i] == ccAnswer) {
    ccStreak++; gScore += 100 + ccStreak * 10;
    gMsg = "Correct: " + ccAnswer;
    saveBest();
    ccNewRound();
  } else {
    gMsg = "That was " + ccAnswer + " - listen again";
    ccStreak = 0;
    ccPlay();
  }
}

// ---------- Maze Muncher ----------
static const char* MZ_MAP[15] = {
"#####################",
"#........#........o#",
"#.##.###.#.###.##.#.#",
"#.................#.#",
"#.##.#.#####.#.##.#.#",
"#....#...#...#....#.#",
"####.### # ###.####.#",
"   #.#       #.#    ",
"####.# ##### #.####.#",
"#........#........#.#",
"#.##.###.#.###.##.#.#",
"#o.#.....P.....#.o#.#",
"##.#.#.#####.#.#.##.#",
"#....#...#...#....#.#",
"#####################"};
static const int MZ_W=21,MZ_H=15,MZ_C=28,MZ_X=24,MZ_Y=64;
static uint8_t mzPel[MZ_W*MZ_H]; static int mzPX,mzPY,mzDir,mzWant,mzLives,mzLevel,mzLeft,mzFright;
static int mzGX[4],mzGY[4],mzGD[4]; static uint32_t mzStepAt=0;
static int mzPPX,mzPPY,mzPGX[4],mzPGY[4]; static uint32_t mzStepMs=170,mzFrameAt=0;
static bool mzWall(int x,int y){ if(y==7&&(x<0||x>=MZ_W)) return false; if(x<0||x>=MZ_W||y<0||y>=MZ_H) return true; return MZ_MAP[y][x]=='#'; }
static void mzPlace(){ mzPX=10;mzPY=11;mzDir=mzWant=1;mzPPX=mzPX;mzPPY=mzPY; const int gx[4]={9,10,11,10},gy[4]={7,7,7,6}; for(int i=0;i<4;i++){mzGX[i]=gx[i];mzGY[i]=gy[i];mzGD[i]=i;mzPGX[i]=gx[i];mzPGY[i]=gy[i];} }
static void mzReset(){ mzLives=3;mzLevel=1;gScore=0;mzLeft=0;mzFright=0;
  for(int y=0;y<MZ_H;y++)for(int x=0;x<MZ_W;x++){char c=MZ_MAP[y][x];mzPel[y*MZ_W+x]=(c=='.')?1:(c=='o')?2:0;if(mzPel[y*MZ_W+x])mzLeft++;}
  mzPlace(); mzStepAt=millis()+170; }
static void mzStep(){ mzPPX=mzPX;mzPPY=mzPY;for(int i=0;i<4;i++){mzPGX[i]=mzGX[i];mzPGY[i]=mzGY[i];}
  static const int DX[4]={0,-1,1,0},DY[4]={-1,0,0,1};
  if(!mzWall(mzPX+DX[mzWant],mzPY+DY[mzWant])) mzDir=mzWant;
  int nx=mzPX+DX[mzDir],ny=mzPY+DY[mzDir];
  if(ny==7){ if(nx<0)nx=MZ_W-1; if(nx>=MZ_W)nx=0; }
  if(!mzWall(nx,ny)){mzPX=nx;mzPY=ny;}
  uint8_t p=mzPel[mzPY*MZ_W+mzPX];
  if(p){mzPel[mzPY*MZ_W+mzPX]=0;mzLeft--;gScore+=p==2?50:10;if(p==2)mzFright=40;
    if(!mzLeft){mzLevel++;gMsg="Level "+String(mzLevel);int sc=gScore,lv=mzLives,le=mzLevel;mzReset();gScore=sc;mzLives=lv;mzLevel=le;return;}}
  if(mzFright)mzFright--;
  for(int i=0;i<4;i++){ // ghost: pick non-wall dir minimizing (or maximizing if frightened) distance, no reverse unless stuck
    int best=-1,bestV=mzFright?-9999:9999;
    for(int d=0;d<4;d++){ if(d==(mzGD[i]^3)&&rnd(4)) continue; int tx=mzGX[i]+DX[d],ty=mzGY[i]+DY[d];
      if(ty==7){if(tx<0)tx=MZ_W-1;if(tx>=MZ_W)tx=0;}
      if(mzWall(tx,ty))continue;
      int tx2=(i==1)?mzPX+DX[mzDir]*3:mzPX, ty2=(i==1)?mzPY+DY[mzDir]*3:mzPY;
      if(i>=2&&(millis()/6000+i)%2){tx2=i==2?1:MZ_W-2;ty2=1;}
      int v=abs(tx-tx2)+abs(ty-ty2)+rnd(3);
      if(mzFright?(v>bestV):(v<bestV)){bestV=v;best=d;} }
    if(best>=0){mzGD[i]=best;mzGX[i]+=DX[best];mzGY[i]+=DY[best];
      if(mzGY[i]==7){if(mzGX[i]<0)mzGX[i]=MZ_W-1;if(mzGX[i]>=MZ_W)mzGX[i]=0;}}
    if(mzGX[i]==mzPX&&mzGY[i]==mzPY){
      if(mzFright){gScore+=200;mzGX[i]=10;mzGY[i]=7;gMsg="Ghost munched!";}
      else if(--mzLives<=0){gOver=true;gMsg="Game over - tap Restart";saveBest();return;}
      else {gMsg=String(mzLives)+" lives left";mzPlace();return;}
    } }
}
// ---------- Asteroids ----------
struct Rock{float x,y,vx,vy;int r;bool on;int seed;float rot,spin;}; static Rock asRock[24];
struct Shot{float x,y,vx,vy;int life;bool on;}; static Shot asShot[8];
static float asX,asY,asVX,asVY,asAng; static int asLives,asWave; static uint32_t asFrameAt=0,asInvuln=0;
static void asSpawn(int n){if(n>10)n=10;int made=0;   // cap wave size (3.6.69 freeze audit)
  for(auto&r:asRock){if(made>=n)break;if(r.on)continue;
  r.x=rnd(900)+60;r.y=rnd(360)+90;if(fabsf(r.x-asX)<160)r.x+=300;
  float a=rnd(628)/100.0f,sp=0.7f+rnd(12)/10.0f;r.vx=cosf(a)*sp;r.vy=sinf(a)*sp;r.r=42;r.on=true;r.seed=rnd(100000);r.rot=rnd(628)/100.0f;r.spin=(rnd(21)-10)/400.0f;made++;}}
static void asReset(){asX=380;asY=280;asVX=asVY=0;asAng=-1.57f;asLives=3;asWave=1;
  for(auto&r:asRock)r.on=false;for(auto&s:asShot)s.on=false;asSpawn(4);asInvuln=millis()+2000;asFrameAt=millis();}
static void asFire(){for(auto&s:asShot)if(!s.on){s.x=asX+cosf(asAng)*20;s.y=asY+sinf(asAng)*20;
  s.vx=cosf(asAng)*8+asVX;s.vy=sinf(asAng)*8+asVY;s.life=55;s.on=true;break;}}
static void asStep(){asX+=asVX;asY+=asVY;asVX*=0.995f;asVY*=0.995f;
  if(asX<24)asX=740;if(asX>740)asX=24;if(asY<64)asY=500;if(asY>500)asY=64;
  int alive=0;
  for(auto&r:asRock){if(!r.on)continue;alive++;r.x+=r.vx;r.y+=r.vy;r.rot+=r.spin;
    if(r.x<0)r.x=760;if(r.x>760)r.x=0;if(r.y<50)r.y=510;if(r.y>510)r.y=50;
    if((int32_t)(millis()-asInvuln)>0&&fabsf(r.x-asX)<r.r&&fabsf(r.y-asY)<r.r){
      if(--asLives<=0){gOver=true;gMsg="Ship lost - tap Restart";saveBest();return;}
      gMsg=String(asLives)+" ships left";asX=380;asY=280;asVX=asVY=0;asInvuln=millis()+2500;break;}}
  for(auto&s:asShot){if(!s.on)continue;s.x+=s.vx;s.y+=s.vy;if(--s.life<=0){s.on=false;continue;}
    for(auto&r:asRock){if(r.on&&fabsf(r.x-s.x)<r.r&&fabsf(r.y-s.y)<r.r){s.on=false;gScore+=r.r>30?20:r.r>18?50:100;
      if(r.r>16){int nr=r.r/2;float vx=r.vx,vy=r.vy,x=r.x,y=r.y;r.r=nr;r.vx=-vy*1.4f;r.vy=vx*1.4f;
        for(auto&q:asRock)if(!q.on){q={x,y,vy*1.4f,-vx*1.4f,nr,true,rnd(100000),rnd(628)/100.0f,(rnd(21)-10)/300.0f};break;}}
      else r.on=false;break;}}}
  if(!alive){asWave++;gMsg="Wave "+String(asWave);asSpawn(3+asWave>10?10:3+asWave);}
}
// ---------- Deep Delve (Moria-like) ----------
// Fog of war: unexplored is black, explored is dim memory, only the lit
// radius around the player is fully visible (monsters/items only when lit).
// Torches/lanterns are pickups; the best light auto-equips and auto-switches
// when its fuel runs out (Wayne 2026-12-21). Difficulty: Hobbit (easy),
// Ranger (medium), Balrog (hard) - Aux button cycles, remembered in NVS.
static const int DV_W=34,DV_H=16; static char dvMap[DV_H][DV_W+1];
static int dvX,dvY,dvHP,dvDepth,dvGold; static uint8_t dvMon[DV_W*DV_H];
// SIGNED monster HP (3.6.79): uint8_t wrapped 4-5 -> 255, so a mouse hit
// for more than its HP became undead at 255 HP (Wayne "super undead rats").
static int16_t dvMonHP[DV_W*DV_H];
static uint8_t dvSeen[DV_W*DV_H];
static int dvDiff=-1;   // 0 Hobbit 1 Ranger 2 Balrog
static const char* DV_DIFF[3]={"Hobbit","Ranger","Balrog"};
static const char* DV_MON[4]={"","Mouse","Orc","Troll"};
// 3.6.78 overhaul (Wayne: a mouse killed him at 36 HP with no stats shown):
// named monsters with visible HP/damage, combat log, stats/XP/level, MP +
// spells, inventory, splash/end screens, SD saves + scoreboard.
enum { DV_SPLASH=0, DV_PLAY, DV_BAG, DV_MAGIC, DV_SLOTS, DV_END, DV_SCORES, DV_EQUIP };
static int dvScreen=DV_SPLASH, dvSlotMode=0;   // slotMode 0 save 1 load
static int dvLevel=1,dvXP=0,dvMP=6,dvPotions=1,dvWeapon=0,dvArmor=0,dvKills=0,dvTurns=0;
static bool dvScored=false;
// Equip slots (3.6.79, Wayne): weapon/armor/necklace/ring + bag. No food.
struct DvItem{bool has=false;int8_t slot=0,atk=0,def=0,hp=0,mp=0,tier=0;char name[30]="";};
static DvItem dvEquip[4],dvBag[8],dvPending,dvFloorItem;
static int dvPendingFrom=-2,dvFloorX=-1,dvFloorY=-1; // from: -1 floor, >=0 bag idx
static const char* DV_SLOT[4]={"Weapon","Armor","Necklace","Ring"};
static String dvLog[4];
static void dvSay(const String& m){dvLog[3]=dvLog[2];dvLog[2]=dvLog[1];dvLog[1]=dvLog[0];dvLog[0]=m;gMsg=m;}
// Menu feedback (3.6.81, Wayne: "pushing magic items not working"): spell/
// potion refusals only wrote dvLog, which the Magic/Bag screens never drew,
// so locked spells + Heal at full HP looked like dead buttons. Refusals now
// also land in dvMenuMsg, drawn on those screens; cleared on entry so a
// stale combat line never poses as menu feedback.
static String dvMenuMsg;
static void dvRefuse(const String& m){dvMenuMsg=m;dvSay(m);}
static int dvBonus(int which){int t=0;for(auto&e:dvEquip)if(e.has)t+=which==0?e.atk:which==1?e.def:which==2?e.hp:e.mp;return t;}
static int dvMaxHP(){return (dvDiff==0?36:dvDiff==1?28:22)+(dvLevel-1)*4+dvBonus(2);}
static int dvMaxMP(){return 6+(dvLevel-1)*2+dvBonus(3);}
static int dvAtk(){return 3+(dvLevel-1)+dvBonus(0);}
static int dvDef(){return dvBonus(1);}
static int dvXPNext(){return dvLevel*30;}
static const char* dvWeaponName(){return dvEquip[0].has?dvEquip[0].name:"Fists";}
static const char* dvArmorName(){return dvEquip[1].has?dvEquip[1].name:"No armor";}
static DvItem dvMakeItem(int slot,int tier){
  DvItem it;it.has=true;it.slot=slot;it.tier=tier;
  static const char* WN[4]={"Fists","Iron dagger","Steel sword","Mithril blade"};
  static const char* AN[4]={"No armor","Leather armor","Chain mail","Mithril mail"};
  static const char* NN[5]={"Copper amulet","Amulet of Warding","Amulet of Embers","Moonstone amulet","Amulet of the Deep"};
  static const char* RN[5]={"Copper ring","Ring of Embers","Ring of Warding","Moonstone ring","Ring of the Deep"};
  if(slot==0){snprintf(it.name,sizeof it.name,"%s",WN[tier<0?0:tier>3?3:tier]);it.atk=tier*2;}
  else if(slot==1){snprintf(it.name,sizeof it.name,"%s",AN[tier<0?0:tier>3?3:tier]);it.def=tier;}
  else if(slot==2){int t=tier<0?0:tier>4?4:tier;snprintf(it.name,sizeof it.name,"%s",NN[t]);
    it.def=t/2;it.hp=2+t*2;it.mp=t>=2?2:0;if(t==2)it.atk=1;}
  else{int t=tier<0?0:tier>4?4:tier;snprintf(it.name,sizeof it.name,"%s",RN[t]);
    it.atk=(t+1)/2;it.def=t>=2?1:0;it.hp=t;it.mp=t>=3?2:0;}
  return it;}
static DvItem dvGenItem(int slot){ // depth-scaled tier, small jitter via names
  int base=slot<2?(dvDepth/2):(dvDepth/3);
  int tier=base+rnd(2);int cap=slot<2?3:4;if(tier>cap)tier=cap;if(tier<1)tier=1;
  return dvMakeItem(slot,tier);}
static void dvSyncTiers(){dvWeapon=dvEquip[0].has?dvEquip[0].tier:0;dvArmor=dvEquip[1].has?dvEquip[1].tier:0;
  if(dvHP>dvMaxHP())dvHP=dvMaxHP();if(dvMP>dvMaxMP())dvMP=dvMaxMP();}
static int dvBagFree(){for(int i=0;i<8;i++)if(!dvBag[i].has)return i;return -1;}
static String dvItemStats(const DvItem&e){
  if(!e.has)return "Nothing worn";
  String t="";char b[24];
  if(e.atk){snprintf(b,sizeof b,"ATK %+d  ",e.atk);t+=b;}
  if(e.def){snprintf(b,sizeof b,"DEF %+d  ",e.def);t+=b;}
  if(e.hp){snprintf(b,sizeof b,"HP %+d  ",e.hp);t+=b;}
  if(e.mp){snprintf(b,sizeof b,"MP %+d  ",e.mp);t+=b;}
  return t.length()?t:String("no bonus");}
static int dvTorches=0,dvLanterns=0,dvFuel=0,dvLightKind=0;   // kind 0 none 1 torch 2 lantern
static int dvRadius(){return dvLightKind==2?7:dvLightKind==1?5:2;}
static void dvAutoLight(bool announce){
  if(dvFuel>0&&dvLightKind)return;
  if(dvLanterns>0){dvLanterns--;dvLightKind=2;dvFuel=140;if(announce)dvSay("Lantern lit (auto)");}
  else if(dvTorches>0){dvTorches--;dvLightKind=1;dvFuel=70;if(announce)dvSay("Torch lit (auto)");}
  else{dvLightKind=0;dvFuel=0;if(announce)dvSay("Your light died - darkness!");}
}
static bool dvVisible(int x,int y){
  int dx=x-dvX,dy=y-dvY,r=dvRadius();
  if(dx*dx+dy*dy>r*r+2)return false;
  int steps=abs(dx)>abs(dy)?abs(dx):abs(dy); if(!steps)return true;
  for(int i=1;i<steps;i++){int cx=dvX+dx*i/steps,cy=dvY+dy*i/steps;
    if(dvMap[cy][cx]=='#'||dvMap[cy][cx]=='+')return false;}   // doors block sight
  return true;
}
static void dvMarkSeen(){for(int y=0;y<DV_H;y++)for(int x=0;x<DV_W;x++)
  if(dvVisible(x,y))dvSeen[y*DV_W+x]=1;}
static int dvMonMaxHP(int kind){return kind==1?4+dvDepth/2:kind==2?9+dvDepth:16+dvDepth*2;}
static void dvGen(){for(int y=0;y<DV_H;y++){for(int x=0;x<DV_W;x++)dvMap[y][x]='#';dvMap[y][DV_W]=0;}
  memset(dvMon,0,sizeof dvMon);memset(dvSeen,0,sizeof dvSeen);
  dvFloorItem.has=false;dvFloorX=dvFloorY=-1;
  // Rooms + corridors (3.6.79, Wayne: doors were random in room middles).
  // 3x2 sector grid, one room/sector; L-corridors connect room centers
  // (spanning tree + 1 loop); a door '+' is made ONLY where a corridor
  // crosses a room wall - never placed on random floor.
  static uint8_t room[DV_W*DV_H];memset(room,0,sizeof room);
  int cx[6],cy[6];
  for(int sy=0;sy<2;sy++)for(int sx=0;sx<3;sx++){int i=sy*3+sx;
    int secX=sx*11,secY=sy*8;                       // sectors 11x8 (34x16)
    int rw=5+rnd(4),rh=3+rnd(3);                   // room 5-8 x 3-5
    int rx=secX+1+rnd(max(1,10-rw)),ry=secY+1+rnd(max(1,7-rh));
    if(rx+rw>DV_W-1)rx=DV_W-1-rw; if(ry+rh>DV_H-1)ry=DV_H-1-rh;
    for(int y=ry;y<ry+rh;y++)for(int x=rx;x<rx+rw;x++){dvMap[y][x]='.';room[y*DV_W+x]=1;}
    cx[i]=rx+rw/2;cy[i]=ry+rh/2;}
  // adjacency edges between sectors
  static const int EA[7]={0,1,3,4,0,1,2},EB[7]={1,2,4,5,3,4,5};
  int order[7]={0,1,2,3,4,5,6};
  for(int i=6;i>0;i--){int j=rnd(i+1),t=order[i];order[i]=order[j];order[j]=t;}
  int parent[6]={0,1,2,3,4,5};
  auto find=[&](int a){while(parent[a]!=a){parent[a]=parent[parent[a]];a=parent[a];}return a;};
  bool useEdge[7]={0};int used=0;
  for(int k=0;k<7&&used<5;k++){int e=order[k],a=find(EA[e]),b=find(EB[e]);
    if(a!=b){parent[a]=b;useEdge[e]=true;used++;}}
  for(int k=0;k<7;k++)if(!useEdge[order[k]]){useEdge[order[k]]=true;break;} // 1 loop
  for(int e=0;e<7;e++)if(useEdge[e]){
    int x=cx[EA[e]],y=cy[EA[e]],tx=cx[EB[e]],ty=cy[EB[e]];
    bool horizFirst=rnd(2);
    // walk L path; door at each room<->rock transition
    int px=x,py=y;bool inRoom=room[py*DV_W+px];
    auto step=[&](int nx,int ny){
      bool nr=room[ny*DV_W+nx];
      if(nr!=inRoom){ // crossing a room wall: door on the rock side tile
        int dx=nr?px:nx,dy=nr?py:ny;
        if(!room[dy*DV_W+dx])dvMap[dy][dx]='+';
      }
      if(dvMap[ny][nx]=='#')dvMap[ny][nx]='.';
      px=nx;py=ny;inRoom=nr;};
    if(horizFirst){while(x!=tx){x+=tx>x?1:-1;step(x,y);}while(y!=ty){y+=ty>y?1:-1;step(x,y);}}
    else{while(y!=ty){y+=ty>y?1:-1;step(x,y);}while(x!=tx){x+=tx>x?1:-1;step(x,y);}}
  }
  // prune '++' pairs (keep first)
  for(int y=0;y<DV_H;y++)for(int x=0;x<DV_W;x++)if(dvMap[y][x]=='+'&&
    ((x&&dvMap[y][x-1]=='+')||(y&&dvMap[y-1][x]=='+')))dvMap[y][x]='.';
  dvX=cx[0];dvY=cy[0];
  auto place=[&](char c,int n){int k=0,g=0;while(k<n&&g++<500){int px=1+rnd(DV_W-2),py=1+rnd(DV_H-2);
    if(dvMap[py][px]=='.'&&!(px==dvX&&py==dvY)){dvMap[py][px]=c;k++;}}};
  // stairs in farthest room center
  dvMap[cy[5]][cx[5]]='>';
  place('$',6+dvDepth);place('!',dvDiff==0?4:dvDiff==1?3:2);
  place('t',2);place('L',1);place('m',2);   // m = mana crystal
  if(dvDepth%2==0)place('w',1);   // weapon every other depth
  if(dvDepth%3==0)place('a',1);   // armor every third depth
  if(dvDepth%2==1)place(rnd(2)?'n':'r',1);  // necklace/ring ~1 per 2 depths
  int nm=(dvDiff==0?3:dvDiff==1?5:7)+dvDepth*(dvDiff==0?1:dvDiff==1?2:3);
  for(int i=0,g=0;i<nm&&g<500;g++){int px=1+rnd(DV_W-2),py=1+rnd(DV_H-2);
    if(dvMap[py][px]=='.'&&abs(px-dvX)+abs(py-dvY)>6&&!dvMon[py*DV_W+px]){
      int roll=rnd(10);   // mostly mice early; trolls deeper
      int kind=dvDepth<2?(roll<7?1:2):(roll<4?1:roll<8?2:3);
      dvMon[py*DV_W+px]=kind;
      dvMonHP[py*DV_W+px]=dvMonMaxHP(kind);i++;}}
  dvMarkSeen();
}
static void dvLoadDiff(){if(dvDiff<0){Preferences pr;dvDiff=0;
    if(pr.begin("games",true)){dvDiff=pr.getInt("delveDiff",0);pr.end();}
    if(dvDiff<0||dvDiff>2)dvDiff=0;}}
static void dvReset(){
  dvLoadDiff();
  dvLevel=1;dvXP=0;dvPotions=1;dvWeapon=0;dvArmor=0;dvKills=0;dvTurns=0;
  for(auto&e:dvEquip)e=DvItem();for(auto&e:dvBag)e=DvItem();
  dvEquip[0]=dvMakeItem(0,0);dvEquip[1]=dvMakeItem(1,0);dvMP=dvMaxMP();
  dvHP=dvMaxHP();dvDepth=1;dvGold=0;gScore=0;dvScored=false;
  dvTorches=2;dvLanterns=0;dvFuel=0;dvLightKind=0;dvAutoLight(false);
  for(auto&l:dvLog)l="";
  dvScreen=DV_PLAY;
  dvSay(String(DV_DIFF[dvDiff])+" mode - find the stairs >");
  dvGen();
}
static void dvCycleDiff(){dvLoadDiff();dvDiff=(dvDiff+1)%3;
  Preferences pr;if(pr.begin("games",false)){pr.putInt("delveDiff",dvDiff);pr.end();}}
static void dvBurn(){if(dvLightKind&&--dvFuel<=0){dvLightKind=0;dvAutoLight(true);}}
// ---- SD saves + scoreboard (skip entirely with no SD, per Wayne) ----
static String dvDir(){return "/Games/delve";}
static bool dvSD(){return onSD&&store;}
static String dvSlotInfo(int slot){
  if(!dvSD())return "no SD card";
  FsGuard g;String path=dvDir()+"/save"+String(slot+1)+".txt";
  if(!store->exists(path))return "empty";
  File f=store->open(path);if(!f)return "empty";
  String head=f.readStringUntil('\n');f.close();   // "DD1 diff depth level hp gold score"
  int v[6]={0};int n=sscanf(head.c_str(),"DD2 %d %d %d %d %d %d",&v[0],&v[1],&v[2],&v[3],&v[4],&v[5]);
  if(n<6)n=sscanf(head.c_str(),"DD1 %d %d %d %d %d %d",&v[0],&v[1],&v[2],&v[3],&v[4],&v[5]);
  if(n<6)return "saved game";
  return String(DV_DIFF[v[0]<0||v[0]>2?0:v[0]])+"  depth "+v[1]+"  lvl "+v[2]+"  HP "+v[3]+"  "+v[4]+"g";
}
static bool dvSave(int slot){
  if(!dvSD()){dvSay("No SD card - cannot save");return false;}
  String out="DD2 "+String(dvDiff)+" "+dvDepth+" "+dvLevel+" "+dvHP+" "+dvGold+" "+gScore+"\n";
  out+=String(dvX)+" "+dvY+" "+dvXP+" "+dvMP+" "+dvPotions+" "+dvWeapon+" "+dvArmor+" "+dvKills+" "+dvTurns+" "+dvTorches+" "+dvLanterns+" "+dvFuel+" "+dvLightKind+"\n";
  for(int y=0;y<DV_H;y++){out+=dvMap[y];out+="\n";}
  for(int i=0;i<DV_W*DV_H;i++)out+=(char)('0'+dvMon[i]);out+="\n";
  for(int i=0;i<DV_W*DV_H;i++){out+=String((int)dvMonHP[i]);out+=' ';}out+="\n";
  for(int i=0;i<DV_W*DV_H;i+=4){int v=0;for(int k=0;k<4;k++)if(dvSeen[i+k])v|=1<<k;out+="0123456789abcdef"[v];}out+="\n";
  // DD2 equipment line: 12 items (4 worn + 8 bag), ';' separated
  auto enc=[&](const DvItem&e){out+=String(e.has?1:0)+" "+e.slot+" "+e.atk+" "+e.def+" "+e.hp+" "+e.mp+" "+e.tier+" "+(e.has?e.name:"-")+";";};
  for(auto&e:dvEquip)enc(e);for(auto&e:dvBag)enc(e);out+="\n";
  FsGuard g;store->mkdir("/Games");store->mkdir(dvDir());
  File f=store->open(dvDir()+"/save"+String(slot+1)+".txt",FILE_WRITE);
  if(!f)return false;f.print(out);f.close();
  dvSay("Saved to slot "+String(slot+1));return true;
}
static bool dvLoad(int slot){
  if(!dvSD()){dvSay("No SD card - nothing to load");return false;}
  String in;{FsGuard g;File f=store->open(dvDir()+"/save"+String(slot+1)+".txt");
    if(!f){dvSay("Slot "+String(slot+1)+" is empty");return false;}in=f.readString();f.close();}
  int pos=0;auto line=[&](){int nl=in.indexOf('\n',pos);if(nl<0)nl=in.length();
    String l=in.substring(pos,nl);pos=nl+1;return l;};
  int sc=0;
  {String h=line();
   if(sscanf(h.c_str(),"DD2 %d %d %d %d %d %d",&dvDiff,&dvDepth,&dvLevel,&dvHP,&dvGold,&sc)<6&&
      sscanf(h.c_str(),"DD1 %d %d %d %d %d %d",&dvDiff,&dvDepth,&dvLevel,&dvHP,&dvGold,&sc)<6)return false;}
  if(sscanf(line().c_str(),"%d %d %d %d %d %d %d %d %d %d %d %d %d",&dvX,&dvY,&dvXP,&dvMP,&dvPotions,&dvWeapon,&dvArmor,&dvKills,&dvTurns,&dvTorches,&dvLanterns,&dvFuel,&dvLightKind)<13)return false;
  for(int y=0;y<DV_H;y++){String l=line();for(int x=0;x<DV_W;x++)dvMap[y][x]=x<(int)l.length()?l[x]:'#';dvMap[y][DV_W]=0;}
  {String l=line();for(int i=0;i<DV_W*DV_H;i++)dvMon[i]=i<(int)l.length()?(l[i]-'0'):0;}
  {String l=line();int at=0;for(int i=0;i<DV_W*DV_H;i++){int sp=l.indexOf(' ',at);
     dvMonHP[i]=l.substring(at,sp<0?l.length():sp).toInt();at=sp<0?l.length():sp+1;}}
  {String l=line();memset(dvSeen,0,sizeof dvSeen);
   for(int i=0;i<DV_W*DV_H/4&&i<(int)l.length();i++){char c=l[i];
     int v=c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:0;
     for(int k=0;k<4;k++)dvSeen[i*4+k]=(v>>k)&1;}}
  // equipment: DD2 line if present, else rebuild from DD1 tiers
  for(auto&e:dvEquip)e=DvItem();for(auto&e:dvBag)e=DvItem();
  dvEquip[0]=dvMakeItem(0,dvWeapon);dvEquip[1]=dvMakeItem(1,dvArmor);
  if(pos<(int)in.length()){String l=line();int at=0;
    auto dec=[&](DvItem&e){int sc2=l.indexOf(';',at);if(sc2<0)return;
      String t=l.substring(at,sc2);at=sc2+1;int has=0,sl=0,ak=0,df=0,hp=0,mp=0,ti=0;char nm[30]="";
      if(sscanf(t.c_str(),"%d %d %d %d %d %d %d %29[^;]",&has,&sl,&ak,&df,&hp,&mp,&ti,nm)>=7&&has){
        e.has=true;e.slot=sl;e.atk=ak;e.def=df;e.hp=hp;e.mp=mp;e.tier=ti;
        snprintf(e.name,sizeof e.name,"%s",nm);}};
    for(auto&e:dvEquip)dec(e);for(auto&e:dvBag)dec(e);}
  dvSyncTiers();
  gScore=sc;gOver=false;gWon=false;dvScored=false;dvScreen=DV_PLAY;
  for(auto&l:dvLog)l="";
  dvSay("Loaded slot "+String(slot+1)+" - depth "+String(dvDepth));
  dvMarkSeen();return true;
}
struct DvScore{int score,depth,level,gold,diff,kills;};
static int dvScores(DvScore out[10]){
  if(!dvSD())return 0;
  String in;{FsGuard g;File f=store->open(dvDir()+"/scores.txt");
    if(!f)return 0;in=f.readString();f.close();}
  int n=0,pos=0;
  while(n<10&&pos<(int)in.length()){int nl=in.indexOf('\n',pos);if(nl<0)nl=in.length();
    DvScore d;if(sscanf(in.substring(pos,nl).c_str(),"%d %d %d %d %d %d",&d.score,&d.depth,&d.level,&d.gold,&d.diff,&d.kills)==6)out[n++]=d;
    pos=nl+1;}
  return n;
}
static void dvRecordScore(){
  if(dvScored||!dvSD())return;dvScored=true;
  DvScore list[11];int n=dvScores(list);
  list[n++]={gScore,dvDepth,dvLevel,dvGold,dvDiff,dvKills};
  for(int i=0;i<n;i++)for(int j=i+1;j<n;j++)if(list[j].score>list[i].score){DvScore t=list[i];list[i]=list[j];list[j]=t;}
  if(n>10)n=10;
  String out;for(int i=0;i<n;i++)out+=String(list[i].score)+" "+list[i].depth+" "+list[i].level+" "+list[i].gold+" "+list[i].diff+" "+list[i].kills+"\n";
  FsGuard g;store->mkdir("/Games");store->mkdir(dvDir());
  File f=store->open(dvDir()+"/scores.txt",FILE_WRITE);
  if(f){f.print(out);f.close();}
}
static void dvGainXP(int xp){
  dvXP+=xp;
  while(dvXP>=dvXPNext()){dvXP-=dvXPNext();dvLevel++;
    dvHP=dvMaxHP();dvMP=dvMaxMP();
    dvSay("LEVEL UP! You are level "+String(dvLevel)+" - healed");
    spkSfx(4);}
}
static void dvKill(int mi){
  int kind=dvMon[mi];dvMon[mi]=0;dvKills++;
  int g=(kind==1?2+rnd(6):kind==2?6+rnd(14):15+rnd(30))+dvDepth*2;
  int xp=kind==1?6:kind==2?14:30;
  dvGold+=g;gScore+=(kind*15)+dvDepth*5;
  dvSay(String(DV_MON[kind])+" slain! +"+g+" gold, +"+xp+" XP");
  dvGainXP(xp);
}
static void dvDie(const String& how){
  gOver=true;gScore+=dvGold;dvScreen=DV_END;
  dvSay(how);
  dvRecordScore();saveBest();dvMarkSeen();
}
// One damage path for bump/fireball/lightning: signed HP, clamped at 0,
// always logged with remaining HP (3.6.79 undead-rat fix).
static bool dvHitMonster(int mi,int dmg,const char* verb){
  int kind=dvMon[mi];if(!kind)return false;
  dvMonHP[mi]=(int16_t)max(0,(int)dvMonHP[mi]-dmg);
  if(dvMonHP[mi]<=0){dvSay(String(verb)+" "+DV_MON[kind]+" for "+dmg+" - slain!");dvKill(mi);return true;}
  dvSay(String(verb)+" "+DV_MON[kind]+" for "+dmg+"  (its HP "+(int)dvMonHP[mi]+"/"+dvMonMaxHP(kind)+")");
  return false;}
// Monsters act after the player's turn. Damage is by kind and shown in the
// log: a Mouse does 0-1 (it can miss) - no more super mouse (Wayne 2026-12-22).
static void dvMonsterTurn(){
  static uint8_t nm[DV_W*DV_H];memcpy(nm,dvMon,sizeof nm);
  for(int y=0;y<DV_H;y++)for(int x=0;x<DV_W;x++){int i=y*DV_W+x;if(!dvMon[i])continue;
    int kind=dvMon[i];
    if(abs(x-dvX)+abs(y-dvY)<=1){
      int raw=kind==1?rnd(2):kind==2?1+rnd(3)+dvDepth/4:3+rnd(4)+dvDepth/3;
      if(dvDiff==2)raw++; if(dvDiff==0&&kind>1)raw--;
      int dmg=raw-dvDef();if(dmg<0)dmg=0;
      if(dmg==0)dvSay(String(DV_MON[kind])+" bites - no damage (armor/miss)");
      else{dvHP-=dmg;dvSay(String(DV_MON[kind])+" hits you for "+dmg+"  (HP "+max(0,dvHP)+"/"+dvMaxHP()+")");
        spkSfx(7);}
      if(dvHP<=0){dvDie("Slain by a "+String(DV_MON[kind])+" at depth "+dvDepth);return;}
    }
    else if(abs(x-dvX)+abs(y-dvY)<7&&rnd(2)){int mx=x+(dvX>x?1:dvX<x?-1:0),my=y+(dvY>y?1:dvY<y?-1:0);
      if(dvMap[my][mx]!='#'&&!nm[my*DV_W+mx]&&!(mx==dvX&&my==dvY)){nm[my*DV_W+mx]=dvMon[i];dvMonHP[my*DV_W+mx]=dvMonHP[i];nm[i]=0;}}}
  memcpy(dvMon,nm,sizeof nm);
}
static void dvEndTurn(){dvTurns++;dvBurn();dvMonsterTurn();dvMarkSeen();}
static void dvMove(int dx,int dy){int nx=dvX+dx,ny=dvY+dy;
  if(nx<0||ny<0||nx>=DV_W||ny>=DV_H||dvMap[ny][nx]=='#'){dvSay("Solid rock.");return;}
  int mi=ny*DV_W+nx;
  if(dvMon[mi]){int kind=dvMon[mi];
    if(rnd(10)==0)dvSay("You swing at the "+String(DV_MON[kind])+" - miss!");
    else{int dmg=dvAtk()+rnd(3);spkSfx(7);dvHitMonster(mi,dmg,"You hit");}
  } else {dvX=nx;dvY=ny;char c=dvMap[ny][nx];
    if(c=='$'){int g=10+rnd(30);dvGold+=g;gScore+=10;dvMap[ny][nx]='.';dvSay("+"+String(g)+" gold");}
    else if(c=='!'){dvPotions++;dvMap[ny][nx]='.';
      dvSay("Picked up a potion ("+String(dvPotions)+" in bag)");}
    else if(c=='m'){dvMP=min(dvMaxMP(),dvMP+4);dvMap[ny][nx]='.';
      dvSay("Mana crystal! MP "+String(dvMP)+"/"+dvMaxMP());}
    else if(c=='w'||c=='a'||c=='n'||c=='r'){
      int slot=c=='w'?0:c=='a'?1:c=='n'?2:3;
      dvPending=(dvFloorItem.has&&dvFloorX==nx&&dvFloorY==ny)?dvFloorItem:dvGenItem(slot);
      dvPendingFrom=-1;dvScreen=DV_EQUIP;
      dvSay("Found: "+String(dvPending.name));
      dvMarkSeen();return;   // popup pauses monsters; turn ends on resolve
    }
    else if(c=='t'){dvTorches++;dvMap[ny][nx]='.';dvSay("Picked up a torch ("+String(dvTorches)+" spare)");
      if(!dvLightKind)dvAutoLight(true);}
    else if(c=='L'){dvLanterns++;dvMap[ny][nx]='.';dvSay("Picked up a lantern!");
      if(dvLightKind<2){if(dvLightKind==1)dvTorches++;dvFuel=0;dvLightKind=0;dvAutoLight(true);}}
    else if(c=='>'){dvDepth++;gScore+=100;dvSay("Down to depth "+String(dvDepth));dvBurn();dvGen();dvEndTurn();return;}
    else if(c=='+')dvSay("Through the door...");
    else gMsg="";}
  dvEndTurn();
}
static void dvEquipResolve(int act){ // 0 equip 1 keep in bag 2 leave/back
  int slot=dvPending.slot;
  if(dvPendingFrom>=0){ // from bag: no monster turn
    if(act==0){DvItem old=dvEquip[slot];dvEquip[slot]=dvPending;dvBag[dvPendingFrom]=old;
      dvSyncTiers();dvSay("Equipped "+String(dvPending.name)+"  ATK "+String(dvAtk())+" DEF "+dvDef());}
    dvScreen=DV_BAG;return;}
  // from floor tile under player
  if(act==2){dvFloorItem=dvPending;dvFloorX=dvX;dvFloorY=dvY;
    dvSay("Left the "+String(dvPending.name)+" here");}
  else if(act==1){int f=dvBagFree();
    if(f<0){dvFloorItem=dvPending;dvFloorX=dvX;dvFloorY=dvY;dvSay("Bag full - left it here");}
    else{dvBag[f]=dvPending;dvMap[dvY][dvX]='.';dvFloorItem.has=false;
      dvSay(String(dvPending.name)+" kept in bag");}}
  else{DvItem old=dvEquip[slot];dvEquip[slot]=dvPending;dvSyncTiers();
    dvSay("Equipped "+String(dvPending.name)+"! ATK "+String(dvAtk())+" DEF "+dvDef());
    int f=dvBagFree();
    if(old.has&&(old.atk||old.def||old.hp||old.mp)){
      if(f>=0){dvBag[f]=old;dvMap[dvY][dvX]='.';dvFloorItem.has=false;}
      else{dvFloorItem=old;dvFloorX=dvX;dvFloorY=dvY;
        dvMap[dvY][dvX]=old.slot==0?'w':old.slot==1?'a':old.slot==2?'n':'r';}}
    else{dvMap[dvY][dvX]='.';dvFloorItem.has=false;}}
  dvScreen=DV_PLAY;dvEndTurn();   // the pickup step was the turn
}
static void dvUnequip(int slot){
  if(!dvEquip[slot].has)return;
  if(slot<2&&dvEquip[slot].tier==0){dvRefuse("Nothing to take off");return;}
  int f=dvBagFree();if(f<0){dvRefuse("Bag full");return;}
  dvBag[f]=dvEquip[slot];
  dvEquip[slot]=slot<2?dvMakeItem(slot,0):DvItem();
  dvSyncTiers();dvSay("Took off - ATK "+String(dvAtk())+" DEF "+dvDef());}
static bool dvUsePotion(){   // true = drank (turn taken); false = refused, stay in Bag
  if(dvPotions<=0){dvRefuse("No potions in your bag");return false;}
  if(dvHP>=dvMaxHP()){dvRefuse("Already at full HP");return false;}
  dvPotions--;int heal=dvDiff==0?14:dvDiff==1?11:9;
  dvHP=min(dvMaxHP(),dvHP+heal);
  dvSay("Potion! HP "+String(dvHP)+"/"+dvMaxHP());
  dvEndTurn();
  return true;
}
// Spells: 0 Heal 3MP, 1 Fireball 4MP (nearest visible), 2 Lightning 6MP (all visible)
static void dvCast(int spell){
  static const int COST[3]={3,4,6};
  if(spell==1&&dvLevel<2){dvRefuse("Fireball unlocks at level 2");return;}
  if(spell==2&&dvLevel<3){dvRefuse("Lightning unlocks at level 3");return;}
  if(dvMP<COST[spell]){dvRefuse("Not enough MP ("+String(dvMP)+"/"+COST[spell]+")");return;}
  if(spell==0){if(dvHP>=dvMaxHP()){dvRefuse("Already at full HP");return;}
    dvMP-=COST[0];dvHP=min(dvMaxHP(),dvHP+10+dvLevel*2);
    dvSay("Heal! HP "+String(dvHP)+"/"+dvMaxHP());}
  else if(spell==1){int best=-1,bd=999;
    for(int y=0;y<DV_H;y++)for(int x=0;x<DV_W;x++){int i=y*DV_W+x;
      if(dvMon[i]&&dvVisible(x,y)){int d=abs(x-dvX)+abs(y-dvY);if(d<bd){bd=d;best=i;}}}
    if(best<0){dvRefuse("No monster in sight");return;}
    dvMP-=COST[1];int dmg=6+dvLevel*2+rnd(4);dvHitMonster(best,dmg,"Fireball hits");
    spkSfx(3);}
  else{int hits=0;dvMP-=COST[2];
    for(int y=0;y<DV_H;y++)for(int x=0;x<DV_W;x++){int i=y*DV_W+x;
      if(dvMon[i]&&dvVisible(x,y)){hits++;dvHitMonster(i,4+dvLevel,"Lightning hits");}}
    if(!hits){dvMP+=COST[2];dvRefuse("No monster in sight");return;}
    dvSay("Lightning strikes "+String(hits)+" monster(s)!");spkSfx(2);}
  dvScreen=DV_PLAY;
  dvEndTurn();
}
// Original drawn tiles (Amiga-style stonework, no copied assets). dim=true
// renders the explored-memory version.
static uint16_t dvC(uint16_t c,bool dim){return dim?p4lcd::blend565(c,BLACK,64):c;}
// Large-tile camera viewport (3.6.75): the whole 34x16 map at 21x27px with
// fog of war left only a small lit patch in the top-left corner at spawn
// (Wayne 2026-12-22 photo). Now 50px tiles, 14x8 viewport centred on the
// player (clamped to the map), filling the play area left of the pad.
static const int DV_T=50,DV_VW=14,DV_VH=8,DV_X=24,DV_Y=64;
static void dvTile(int px,int py,char c,bool dim,int x,int y){
  using namespace p4lcd;
  if(c=='#'){ // brick wall: courses, offset joints, lit top edge
    fill(px,py,DV_T,DV_T,dvC(0x39E7,dim),false);
    for(int r=0;r<4;r++){int ry=py+r*13;
      fill(px,ry,DV_T,2,dvC(0x18C3,dim),false);
      int jx=px+((r%2)?12:32);fill(jx,ry,2,13,dvC(0x18C3,dim),false);}
    fill(px,py,DV_T,3,dvC(0x6B4D,dim),false);
    return;}
  // flagstone floor: neutral slate checker (the old 0x2525 read bright
  // green in Wayne's photo), deterministic speckle
  uint32_t h=(uint32_t)(x*2654435761u^y*40503u);
  fill(px,py,DV_T,DV_T,dvC((x+y)%2?0x2124:0x18C3,dim),false);
  fill(px,py,DV_T,2,dvC(0x1082,dim),false);fill(px,py,2,DV_T,dvC(0x1082,dim),false);
  fill(px+6+(h%32),py+8+((h>>4)%34),3,3,dvC(0x39E7,dim),false);
  if(dim)return;   // memory shows terrain only, not items
  if(c=='$'){discAA(px+17,py+32,8,0xFFE0);discAA(px+31,py+22,8,0xFD20);discAA(px+24,py+38,8,0xFFE0);}
  else if(c=='!'){roundRect(px+15,py+18,19,29,6,0xF81F);fill(px+20,py+10,9,11,0xC618,false);
    discAA(px+21,py+27,4,0xFFFF);}
  else if(c=='>'){for(int t=0;t<4;t++)fill(px+5+t*4,py+10+t*10,40-t*5,8,t%2?0x8C71:0xC618,false);}
  else if(c=='+'){roundRect(px+8,py+4,34,46,4,0x8B45);fill(px+23,py+4,4,46,0x5A20,false);
    fill(px+8,py+17,34,4,0x5A20,false);discAA(px+34,py+30,4,0xFFE0);}
  else if(c=='t'){lineAA(px+25,py+46,px+25,py+22,0x8B45,6);
    discAA(px+25,py+16,10,0xFD20);discAA(px+25,py+16,5,0xFFE0);}
  else if(c=='L'){roundRect(px+12,py+14,25,32,4,0x5A20);fill(px+17,py+20,15,20,0xFFE0,false);
    ringAA(px+25,py+10,6,0xC618,3);}
  else if(c=='m'){triAA(px+25,py+6,px+38,py+26,px+25,py+46,0x07FF);
    triAA(px+25,py+6,px+12,py+26,px+25,py+46,0x2D7F);discAA(px+25,py+24,4,0xFFFF);}
  else if(c=='w'){lineAA(px+14,py+38,px+36,py+12,0xE7DF,6);
    lineAA(px+12,py+30,px+20,py+38,0xFD20,5);discAA(px+12,py+40,4,0x8B45);}
  else if(c=='n'){lineAA(px+12,py+8,px+25,py+24,0xFFE0,3);lineAA(px+38,py+8,px+25,py+24,0xFFE0,3);
    discAA(px+25,py+32,10,0x07FF);discAA(px+25,py+32,4,0xFFFF);}
  else if(c=='r'){ringAA(px+25,py+30,13,0xFFE0,5);discAA(px+25,py+14,7,0xF81F);}
  else if(c=='a'){roundRect(px+12,py+8,26,32,8,0x8C71);
    fill(px+22,py+8,6,32,0xC618,false);fill(px+12,py+20,26,5,0xC618,false);}
}
static void dvMonster(int px,int py,int kind){
  using namespace p4lcd;
  if(kind==1){ // rat
    discAA(px+24,py+32,15,0x8C71);discAA(px+38,py+26,9,0x8C71);
    lineAA(px+10,py+38,px-2,py+46,0xF81F,4);discAA(px+40,py+24,3,0xF800);}
  else if(kind==2){ // orc
    discAA(px+25,py+22,15,0x2FE8);fill(px+3,py+12,9,7,0x2FE8,false);fill(px+38,py+12,9,7,0x2FE8,false);
    discAA(px+18,py+20,3,0xF800);discAA(px+32,py+20,3,0xF800);
    fill(px+15,py+31,20,5,0xFFFF,false);roundRect(px+12,py+37,26,13,4,0x5A20);}
  else { // troll
    discAA(px+25,py+20,17,0xA2FF);discAA(px+18,py+18,4,0xFFE0);discAA(px+32,py+18,4,0xFFE0);
    fill(px+13,py+29,24,6,0xFFFF,false);roundRect(px+8,py+36,34,14,5,0x6020);}
}

// ---------- Invaders ----------
static uint8_t ivAlien[5][10]; static float ivX,ivY,ivPX; static int ivDir,ivLives,ivWave;
static Shot ivShot[4],ivBomb[6]; static uint32_t ivFrameAt=0,ivStepAt=0;
static void ivReset(){for(int r=0;r<5;r++)for(int c=0;c<10;c++)ivAlien[r][c]=1;
  ivX=90;ivY=90;ivDir=1;ivPX=380;ivLives=3;ivWave=1;
  for(auto&s:ivShot)s.on=false;for(auto&s:ivBomb)s.on=false;ivFrameAt=millis();}
static void ivFire(){for(auto&s:ivShot)if(!s.on){s={ivPX,468,0,-9,80,true};break;}}
static void ivStep(){bool edge=false;int alive=0;
  for(int r=0;r<5;r++)for(int c=0;c<10;c++)if(ivAlien[r][c]){alive++;
    float x=ivX+c*58;if(x<40||x>700)edge=true;}
  if(edge){ivDir=-ivDir;ivY+=16;} ivX+=ivDir*(1.2f+ivWave*0.3f);
  if(rnd(40)==0)for(auto&b:ivBomb)if(!b.on){int c=rnd(10);b={ivX+c*58,ivY+4*44+20,0,4.5f,120,true};break;}
  for(auto&s:ivShot){if(!s.on)continue;s.y+=s.vy;if(s.y<60)s.on=false;
    for(int r=0;r<5&&s.on;r++)for(int c=0;c<10;c++)if(ivAlien[r][c]){
      float x=ivX+c*58,y=ivY+r*44;
      if(fabsf(s.x-x)<24&&fabsf(s.y-y)<18){ivAlien[r][c]=0;s.on=false;gScore+=(5-r)*10;break;}}}
  for(auto&b:ivBomb){if(!b.on)continue;b.y+=b.vy;
    if(b.y>460&&b.y<492&&fabsf(b.x-ivPX)<30){b.on=false;
      if(--ivLives<=0){gOver=true;gMsg="Base destroyed - Restart";saveBest();return;}
      gMsg=String(ivLives)+" bases left";}
    if(b.y>505)b.on=false;}
  if(ivY+4*44>440){gOver=true;gMsg="They landed! Restart";saveBest();return;}
  if(!alive){ivWave++;int sc=gScore,lv=ivLives;ivReset();gScore=sc;ivLives=lv;ivWave=ivWave;gMsg="Wave "+String(ivWave);}
}
// ---------- Pong ----------
static float pgBX,pgBY,pgVX,pgVY,pgPY,pgAY; static int pgPS,pgAS; static uint32_t pgFrameAt=0;
static void pgReset(){pgBX=380;pgBY=280;pgVX=5;pgVY=3;pgPY=pgAY=280;pgPS=pgAS=0;pgFrameAt=millis();}
static void pgStep(){pgBX+=pgVX;pgBY+=pgVY;
  if(pgBY<76){pgBY=76;pgVY=fabsf(pgVY);} if(pgBY>492){pgBY=492;pgVY=-fabsf(pgVY);}
  pgAY+=(pgBY-pgAY)*0.07f; if(pgAY<110)pgAY=110; if(pgAY>460)pgAY=460;
  if(pgVX<0&&pgBX<64&&fabsf(pgBY-pgPY)<58){pgVX=fabsf(pgVX)*1.04f;pgVY+=(pgBY-pgPY)/14;pgBX=64;}
  if(pgVX>0&&pgBX>700&&fabsf(pgBY-pgAY)<58){pgVX=-fabsf(pgVX)*1.04f;pgVY+=(pgBY-pgAY)/14;pgBX=700;}
  if(pgBX<20){pgAS++;pgBX=380;pgBY=280;pgVX=5;pgVY=3;}
  if(pgBX>744){pgPS++;gScore=pgPS*100;pgBX=380;pgBY=280;pgVX=-5;pgVY=-3;}
  if(pgPS>=7||pgAS>=7){gOver=true;gWon=pgPS>pgAS;gMsg=gWon?"You win!":"AI wins - Restart";saveBest();}
}
// ---------- Simon Says ----------
// Playback state machine: smLit is the pad currently lit (-1 = none/gap),
// smAt is when the current phase ends. The old code derived "lit" in draw
// from millis()>smAt after tick had already pushed smAt 520ms into the
// future, so the lit condition was never true while a step played and the
// pads never lit (Wayne: "does not seem to show what simon did").
static uint8_t smSeq[64]; static int smLen,smPos,smShow,smLit=-1; static uint32_t smAt=0; static bool smInput=false;
static const int SM_FREQ[4]={392,523,659,784};
static int smLitMs(){int ms=450-(smLen-1)*15;return ms<260?260:ms;}   // speeds up per round
static int smGapMs(){int ms=150-(smLen-1)*5;return ms<90?90:ms;}
static void smTone(int i,int ms){int seg[2]={ms,-40};std::vector<int> v(seg,seg+2);spkToneSegments(v,SM_FREQ[i]);}
static void smReset(){smLen=1;smSeq[0]=rnd(4);smPos=0;smShow=0;smLit=-1;smInput=false;smAt=millis()+700;gMsg="Watch...";}
static void smTap(int i){if(!smInput||gOver)return;smTone(i,260);smLit=i;smAt=millis()+260;
  if(i!=smSeq[smPos]){gOver=true;gMsg="Wrong pad - Restart";saveBest();return;}
  if(++smPos>=smLen){gScore=smLen*50;smLen++;if(smLen>64)smLen=64;smSeq[smLen-1]=rnd(4);
    smPos=0;smShow=0;smLit=-1;smInput=false;smAt=millis()+800;gMsg="Watch...";}}
// ---------- Falling Blocks ----------
static uint8_t tbWell[20][10]; static int tbX,tbY,tbRot,tbKind,tbNext; static uint32_t tbStepAt=0;
static const uint8_t TB_SHAPE[7][4][4]={
{{0,0,0,0},{1,1,1,1},{0,0,0,0},{0,0,0,0}},{{1,0,0,0},{1,1,1,0},{0,0,0,0},{0,0,0,0}},
{{0,0,1,0},{1,1,1,0},{0,0,0,0},{0,0,0,0}},{{0,1,1,0},{0,1,1,0},{0,0,0,0},{0,0,0,0}},
{{0,1,1,0},{1,1,0,0},{0,0,0,0},{0,0,0,0}},{{0,1,0,0},{1,1,1,0},{0,0,0,0},{0,0,0,0}},
{{1,1,0,0},{0,1,1,0},{0,0,0,0},{0,0,0,0}}};
static bool tbCell(int kind,int rot,int x,int y){ // rotate 4x4
  for(int i=0;i<rot;i++){int t=x;x=3-y;y=t;} return TB_SHAPE[kind][y][x];}
static bool tbHit(int px,int py,int rot){for(int y=0;y<4;y++)for(int x=0;x<4;x++)if(tbCell(tbKind,rot,x,y)){
  int wx=px+x,wy=py+y;if(wx<0||wx>=10||wy>=20)return true;if(wy>=0&&tbWell[wy][wx])return true;}return false;}
static void tbSpawn(){tbKind=tbNext;tbNext=rnd(7);tbX=3;tbY=-1;tbRot=0;
  if(tbHit(tbX,tbY,tbRot)){gOver=true;gMsg="Stacked out - Restart";saveBest();}}
static void tbReset(){memset(tbWell,0,sizeof tbWell);tbNext=rnd(7);tbSpawn();tbStepAt=millis()+520;}
static void tbLock(){for(int y=0;y<4;y++)for(int x=0;x<4;x++)if(tbCell(tbKind,tbRot,x,y)){
    int wy=tbY+y;if(wy>=0)tbWell[wy][tbX+x]=tbKind+1;}
  int lines=0;for(int y=19;y>=0;y--){bool full=true;for(int x=0;x<10;x++)if(!tbWell[y][x])full=false;
    if(full){lines++;for(int yy=y;yy>0;yy--)memcpy(tbWell[yy],tbWell[yy-1],10);memset(tbWell[0],0,10);y++;}}
  gScore+=lines*100+(lines==4?400:0);tbSpawn();}
static void tbDrop(bool hard){if(gOver)return;if(hard){while(!tbHit(tbX,tbY+1,tbRot))tbY++;tbLock();}
  else if(!tbHit(tbX,tbY+1,tbRot))tbY++;else tbLock();}
// ---------- Frogger ----------
// Lane period was 140/(1..3) ms per cell (fastest 47ms: unplayable, Wayne
// "way too fast lol"). Now 700/580/460ms per cell at level 1, -45ms per
// frog home, floor 240ms. AI demo: timing lookahead, can still die.
static int fgX,fgY,fgLives,fgHome; static uint32_t fgFrameAt=0,fgAIAt=0,fgCarryAt=0;
static bool fgAI=false;
static void fgReset(){fgX=6;fgY=11;fgLives=3;fgHome=0;fgAI=false;fgFrameAt=millis();fgAIAt=millis()+600;fgCarryAt=millis();}
static int fgPeriod(int row){int ms=700-(row%3)*120-fgHome*45;return ms<240?240:ms;}
static int fgLaneOffAt(int row,uint32_t t){int dir=row%2?1:-1;
  return (int)(((int64_t)(t/fgPeriod(row))*dir)%13+13)%13;}
static int fgLaneOff(int row){return fgLaneOffAt(row,millis());}
static bool fgDangerAt(int x,int y,uint32_t t){if(y<1||y>9||x<0||x>12)return x<0||x>12;
  int o=fgLaneOffAt(y,t);int v=(x+o)%13;bool veh=(v==0||v==1||v==6||v==7);
  return y<5?!veh:veh;}   // river: danger = not on a log; road: danger = vehicle
static bool fgDanger(int x,int y){return fgDangerAt(x,y,millis());}
static bool fgSafeSoon(int x,int y){uint32_t t=millis();
  return !fgDangerAt(x,y,t)&&!fgDangerAt(x,y,t+300)&&!fgDangerAt(x,y,t+600);}
static void fgMove(int dx,int dy);
static void fgAIThink(){   // prefer up, then sideways to safety, else wait
  if(fgSafeSoon(fgX,fgY-1)){fgMove(0,-1);return;}
  int side=fgX<6?1:-1;
  if(fgSafeSoon(fgX+side,fgY)){fgMove(side,0);return;}
  if(fgSafeSoon(fgX-side,fgY)){fgMove(-side,0);return;}
  if(!fgSafeSoon(fgX,fgY)&&fgY<11)fgMove(0,1);   // retreat if doomed here
}
static void fgStep(){ // river rows 1..4 carry, road 6..9 kill
  if(fgY>=1&&fgY<=4){if(fgDanger(fgX,fgY)){if(--fgLives<=0){gOver=true;gMsg="Splash! Restart";saveBest();}
      else{fgX=6;fgY=11;gMsg=String(fgLives)+" frogs left";}}}
  else if(fgY>=6&&fgY<=9&&fgDanger(fgX,fgY)){
    if(--fgLives<=0){gOver=true;gMsg="Squished! Restart";saveBest();}
    else{fgX=6;fgY=11;gMsg=String(fgLives)+" frogs left";}}}
static void fgMove(int dx,int dy){fgX+=dx;fgY+=dy;if(fgX<0)fgX=0;if(fgX>12)fgX=12;if(fgY>11)fgY=11;
  if(fgY<=0){fgHome++;gScore+=200;fgX=6;fgY=11;gMsg="Home! "+String(fgHome);
    if(fgHome>=5){gOver=true;gWon=true;gMsg="All frogs home!";saveBest();}return;}
  gScore+=dy<0?10:0;fgStep();}
// ---------- Pig Hop (Wayne 2026-12-22) ----------
// Frogger-style flying pig: road, then a safe REST break, then the river,
// then the sty pens. Detailed drawn tiles (grass/asphalt/water/mud with
// speckle, dashes, waves, fences). The pig has wings: 2 flights per level,
// a flight skips ahead 3 rows in the air (steer left/right while airborne)
// but hawks swoop at a flying pig - get caught and lose a life.
static const int PH_X=24,PH_Y=64,PH_COLS=13,PH_CW=54,PH_ROWS=11,PH_RH=39;
static float phPX; static int phRow,phLives,phLevel,phHomeMask,phFlights,phFace;
static bool phFlying; static float phFlyT,phFlyFromY,phFlyToY; static int phFlyToRow;
static uint32_t phFrameAt=0;
struct Hawk{float x,y,vx,baseY;bool on;}; static Hawk phHawk[2];
static float phRowCY(int r){return PH_Y+r*PH_RH+PH_RH/2.0f;}
static int phPenCX(int i){return PH_X+70+i*140;}   // 5 sty pens
// lanes: row -> dir, speed px/33ms tick, spacing, length, kind
// road rows 6..9 kinds 0 car 1 truck 2 tractor 3 bus; river 1..4: 0 log 1 turtles
struct PhLane{int dir;float speed;int spacing,len,kind;};
static PhLane phLane(int row){
  float lv=1.0f+(phLevel-1)*0.16f;
  switch(row){
    case 1: return { 1,1.5f*lv,320,190,0};
    case 2: return {-1,1.9f*lv,300,118,1};
    case 3: return { 1,2.3f*lv,340,210,0};
    case 4: return {-1,1.6f*lv,310,170,0};
    case 6: return {-1,3.4f*lv,330,150,3};
    case 7: return { 1,2.6f*lv,300,92,0};
    case 8: return {-1,3.0f*lv,350,150,1};
    case 9: return { 1,2.2f*lv,290,86,2};
    default: return {1,0,300,0,0};
  }
}
static float phLaneOff(int row){   // px travelled, wrapped to spacing
  PhLane L=phLane(row); if(!L.speed)return 0;
  double px=(double)millis()/33.0*L.speed*L.dir;
  double m=fmod(px,(double)L.spacing); if(m<0)m+=L.spacing; return (float)m;
}
// object left edges in a lane (draw + collision share this)
static int phLaneObjs(int row,float* xs,int maxN){
  PhLane L=phLane(row); float off=phLaneOff(row); int n=0;
  for(float x=PH_X-L.len+off-L.spacing;x<PH_X+PH_COLS*PH_CW&&n<maxN;x+=L.spacing)xs[n++]=x;
  return n;
}
static bool phOnPlatform(){   // river: log/turtles under pig centre?
  if(phRow<1||phRow>4)return true;
  PhLane L=phLane(phRow); float xs[6]; int n=phLaneObjs(phRow,xs,6);
  for(int i=0;i<n;i++)if(phPX>xs[i]+6&&phPX<xs[i]+L.len-6)return true;
  return false;
}
static bool phHitVehicle(){
  if(phRow<6||phRow>9)return false;
  PhLane L=phLane(phRow); float xs[6]; int n=phLaneObjs(phRow,xs,6);
  for(int i=0;i<n;i++)if(phPX+18>xs[i]&&phPX-18<xs[i]+L.len)return true;
  return false;
}
static void phRespawn(){phPX=PH_X+6*PH_CW+PH_CW/2;phRow=10;phFlying=false;
  for(auto&h:phHawk)h.on=false;}
static void phReset(){phLives=3;phLevel=1;phHomeMask=0;phFlights=2;phFace=1;
  phRespawn();phFrameAt=millis();gMsg="Cross the road, rest, ride the river!";}
static void phDie(const char* why){
  if(--phLives<=0){gOver=true;gMsg=String(why)+" Game over - Restart";saveBest();}
  else{gMsg=String(why)+" "+String(phLives)+" pigs left";phRespawn();}
}
static void phHomeCheck(){
  int best=-1,bd=10000;
  for(int i=0;i<5;i++){int d=abs((int)phPX-phPenCX(i));if(d<bd){bd=d;best=i;}}
  if(bd>46||(phHomeMask&(1<<best))){phDie("Missed the sty pen!");return;}
  phHomeMask|=1<<best;gScore+=200;
  if(phHomeMask==31){phLevel++;phHomeMask=0;phFlights=2;gScore+=500;
    if(phLives<5)phLives++;
    gMsg="Level "+String(phLevel)+" - flights refilled!";}
  else gMsg="Home! "+String(__builtin_popcount(phHomeMask))+"/5 in the sty";
  phRespawn();
}
static void phLand(){   // after a hop or a flight
  if(phRow<=0){phHomeCheck();return;}
  if(phHitVehicle()){phDie("Squished!");return;}
  if(phRow>=1&&phRow<=4&&!phOnPlatform()){phDie("Splash!");return;}
}
static void phMove(int dx,int dy){
  if(phFlying){   // steer in the air
    if(dx){phPX+=dx*27;phFace=dx;
      if(phPX<PH_X+24)phPX=PH_X+24;if(phPX>PH_X+PH_COLS*PH_CW-24)phPX=PH_X+PH_COLS*PH_CW-24;}
    return;
  }
  if(dx){phPX+=dx*PH_CW;phFace=dx;
    if(phPX<PH_X+24)phPX=PH_X+24;if(phPX>PH_X+PH_COLS*PH_CW-24)phPX=PH_X+PH_COLS*PH_CW-24;}
  if(dy){int nr=phRow+dy;if(nr<0)nr=0;if(nr>10)nr=10;
    if(dy<0&&nr<phRow)gScore+=10;phRow=nr;}
  phLand();
}
static void phFly(){
  if(gOver||phFlying)return;
  if(phFlights<=0){gMsg="No flights left this level!";return;}
  if(phRow<=0)return;
  phFlights--;phFlying=true;phFlyT=0;
  phFlyFromY=phRowCY(phRow);phFlyToRow=phRow-3;if(phFlyToRow<0)phFlyToRow=0;
  phFlyToY=phRowCY(phFlyToRow);
  // a hawk (two from level 3) swoops at the flying pig
  int nh=phLevel>=3?2:1;
  for(int i=0;i<2;i++){phHawk[i].on=i<nh;
    if(phHawk[i].on){int side=(phPX<PH_X+351)?1:-1;   // come from far side
      phHawk[i].x=side>0?PH_X+PH_COLS*PH_CW+40:PH_X-40;
      phHawk[i].vx=(side>0?-1:1)*(6.5f+phLevel*0.5f+i*1.3f);
      phHawk[i].baseY=(phFlyFromY+phFlyToY)/2-46+(i?34:-10);
      phHawk[i].y=phHawk[i].baseY;}}
  gMsg="Flying! Steer clear of the hawk!";
}
static float phPigY(){   // current centre y incl. flight arc
  if(!phFlying)return phRowCY(phRow);
  float t=phFlyT;return phFlyFromY+(phFlyToY-phFlyFromY)*t-sinf(t*3.14159f)*44;
}
static void phStep(){
  if(phFlying){
    phFlyT+=0.033f;   // ~1s flight
    for(auto&h:phHawk)if(h.on){h.x+=h.vx;
      h.y=h.baseY+sinf(millis()*0.006f+h.x*0.01f)*16;
      float dx=h.x-phPX,dy=h.y-phPigY();
      if(dx*dx+dy*dy<38*38){phFlying=false;phDie("The hawk got you!");return;}
      if(h.x<PH_X-90||h.x>PH_X+PH_COLS*PH_CW+90)h.on=false;}
    if(phFlyT>=1){phFlying=false;phRow=phFlyToRow;gScore+=30;
      for(auto&h:phHawk)h.on=false;phLand();}
    return;
  }
  if(phRow>=1&&phRow<=4){   // ride the log/turtles
    if(!phOnPlatform()){phDie("Splash!");return;}
    PhLane L=phLane(phRow);phPX+=L.dir*L.speed;
    if(phPX<PH_X+10||phPX>PH_X+PH_COLS*PH_CW-10){phDie("Swept away!");return;}
  }
  if(phHitVehicle())phDie("Squished!");
}

// ---------- Truck Haul (Wayne 2026-12-30) ----------
// Top-down armed semi, Spy-Hunter style: hold finger to steer, Gear
// +/- (or pad up/down) shifts 1..5 up to 115 mph. FIRE twin guns,
// MSL homing missiles, OIL slick + SMOKE screen dropped behind.
// Black bandit cars hunt your lane; traffic is innocent-ish (still
// points, still a crash). Near miss +25, gun kill +150, missile
// +250, oil spin-out +100. Ammo refills as the score climbs.
static const int TK_ROAD_X = 150, TK_ROAD_W = 480, TK_LANES = 4;
static const int TK_Y = 296;   // truck centre: high enough that pursuers + oil/smoke behind are on screen (was 400, drops fell off the bottom)
static const int TK_LANE_W = TK_ROAD_W / TK_LANES;          // 120
static const float TK_GEAR_MPH[6] = {0, 35, 55, 75, 95, 115};
struct TkCar { float x, y, mph; int kind; uint16_t col; bool on, passed; float spin; };
// kind 0 car, 1 box truck, 2 bandit (hunts you)
static TkCar tkCars[12];
struct TkShot { float x, y; bool on, msl; int tgt; };
static TkShot tkShots[24];
struct TkDrop { float x, y; bool on, smoke; float r; };
static TkDrop tkDrops[10];
struct TkBoom { float x, y, r; bool on; };
static TkBoom tkBooms[8];
static float tkX, tkScroll, tkDist;
static int tkGear, tkLives, tkNear, tkBonus, tkMslAmmo, tkOilAmmo, tkSmokeAmmo, tkRefillAt;
static uint32_t tkFrameAt = 0, tkSpawnAt = 0, tkGhostUntil = 0, tkFireAt = 0;
static float tkLaneCX(int lane) { return TK_ROAD_X + lane * TK_LANE_W + TK_LANE_W / 2.0f; }
static void tkReset() {
  tkX = tkLaneCX(1); tkGear = 2; tkLives = 3; tkNear = 0; tkBonus = 0;
  tkMslAmmo = 8; tkOilAmmo = 5; tkSmokeAmmo = 5; tkRefillAt = 1000;
  tkScroll = 0; tkDist = 0; tkGhostUntil = 0;
  for (auto& c : tkCars) c.on = false;
  for (auto& sh : tkShots) sh.on = false;
  for (auto& d : tkDrops) d.on = false;
  for (auto& b : tkBooms) b.on = false;
  tkFrameAt = millis(); tkSpawnAt = millis() + 700; tkFireAt = 0;
  gMsg = "Gear up! Guns, missiles, oil, smoke ready";
}
static void tkRefreshSaveInfo() {
  Preferences pr; tkHasSave = false; tkSavedScore = 0;
  if (pr.begin("games", true)) { tkHasSave = pr.getInt("tkSave", 0) != 0;
    tkSavedScore = pr.getInt("tkScore", 0); pr.end(); }
}
static void tkSaveGame() {
  if (gOver || gScore <= 0) return;
  Preferences pr;
  if (pr.begin("games", false)) {
    pr.putInt("tkSave", 1); pr.putInt("tkScore", gScore);
    pr.putFloat("tkDist", tkDist); pr.putInt("tkNear", tkNear);
    pr.putInt("tkBonus", tkBonus); pr.putInt("tkLives", tkLives);
    pr.putInt("tkGear", tkGear); pr.putInt("tkMsl", tkMslAmmo);
    pr.putInt("tkOil", tkOilAmmo); pr.putInt("tkSmk", tkSmokeAmmo);
    pr.putInt("tkRefill", tkRefillAt); pr.putFloat("tkX", tkX);
    pr.end();
  }
  tkHasSave = true; tkSavedScore = gScore;
  Serial.printf("[games] Truck Haul saved score %d\n", gScore);
}
static void tkClearSave() {
  Preferences pr;
  if (pr.begin("games", false)) { pr.putInt("tkSave", 0); pr.end(); }
  tkHasSave = false; tkSavedScore = 0;
}
static bool tkContinue() {
  Preferences pr; bool ok = false;
  float dist = 0, x = 0; int near = 0, bonus = 0, lives = 3, gear = 2;
  int msl = 8, oil = 5, smk = 5, refill = 1000;
  if (pr.begin("games", true)) {
    ok = pr.getInt("tkSave", 0) != 0;
    dist = pr.getFloat("tkDist", 0); x = pr.getFloat("tkX", 0);
    near = pr.getInt("tkNear", 0); bonus = pr.getInt("tkBonus", 0);
    lives = pr.getInt("tkLives", 3); gear = pr.getInt("tkGear", 2);
    msl = pr.getInt("tkMsl", 8); oil = pr.getInt("tkOil", 5);
    smk = pr.getInt("tkSmk", 5); refill = pr.getInt("tkRefill", 1000);
    pr.end();
  }
  if (!ok) return false;
  tkReset();
  tkDist = dist; tkNear = near; tkBonus = bonus;
  tkLives = lives < 1 ? 1 : lives > 5 ? 5 : lives;
  tkGear = gear < 1 ? 1 : gear > 5 ? 5 : gear;
  tkMslAmmo = msl; tkOilAmmo = oil; tkSmokeAmmo = smk; tkRefillAt = refill;
  if (x >= TK_ROAD_X + 40 && x <= TK_ROAD_X + TK_ROAD_W - 40) tkX = x;
  gScore = (int)(tkDist * 10) + tkNear * 25 + tkBonus;
  tkGhostUntil = millis() + 2000; tkSpawnAt = millis() + 1200;
  gMsg = "Haul continued - bandits behind you!";
  Serial.printf("[games] Truck Haul continued score %d\n", gScore);
  return true;
}
static void tkShift(int d) {
  int g = tkGear + d;
  if (g < 1) g = 1; if (g > 5) g = 5;
  if (g != tkGear) { tkGear = g; spkSfx(d > 0 ? 1 : 6); }
}
static void tkBoomAt(float x, float y) {
  for (auto& b : tkBooms) if (!b.on) { b = {x, y, 6, true}; return; }
}
static void tkKill(TkCar& c, int pts, const char* what) {
  tkBoomAt(c.x, c.y); c.on = false; tkBonus += pts;
  gMsg = String(what) + " +" + pts; spkSfx(3);
}
static void tkFire() {
  if (millis() < tkFireAt) return;
  tkFireAt = millis() + 170;
  for (int side = -1; side <= 1; side += 2)
    for (auto& sh : tkShots) if (!sh.on) {
      sh = {tkX + side * 24, TK_Y - 84, true, false, -1}; break; }
  spkSfx(2);
}
static void tkMissile() {
  if (tkMslAmmo <= 0) { gMsg = "No missiles - score to reload"; return; }
  int tgt = -1; float best = 1e9;
  for (int i = 0; i < 12; i++) if (tkCars[i].on && tkCars[i].y < TK_Y) {
    float d = fabsf(tkCars[i].x - tkX) + (TK_Y - tkCars[i].y) * 0.3f;
    if (tkCars[i].kind == 2) d -= 200;              // prefer bandits
    if (d < best) { best = d; tgt = i; } }
  for (auto& sh : tkShots) if (!sh.on) {
    sh = {tkX, TK_Y - 90, true, true, tgt}; tkMslAmmo--;
    gMsg = tgt >= 0 ? "Missile away!" : "Missile away (no lock)";
    spkSfx(6); return; }
}
static void tkDropIt(bool smoke) {
  int& ammo = smoke ? tkSmokeAmmo : tkOilAmmo;
  if (ammo <= 0) { gMsg = smoke ? "No smoke left" : "No oil left"; return; }
  for (auto& d : tkDrops) if (!d.on) {
    d = {tkX, TK_Y + 92, true, smoke, smoke ? 26.0f : 34.0f}; ammo--;
    gMsg = smoke ? "Smoke screen!" : "Oil slick!";
    spkSfx(smoke ? 0 : 7); return; }
}
static void tkSpawn() {
  int slot = -1;
  for (int i = 0; i < 12; i++) if (!tkCars[i].on) { slot = i; break; }
  if (slot < 0) return;
  static const uint16_t CC[6] = {0xF800, 0x07FF, 0xFFE0, 0x07E0, 0xF81F, 0xC618};
  TkCar& c = tkCars[slot];
  int roll = rnd(10);
  c.kind = roll < 3 ? 2 : roll < 5 ? 1 : 0;      // 30% bandits
  if (c.kind == 2) {                              // pursuer: comes up BEHIND us, visible below the truck
    int pursuers = 0;
    for (auto& o : tkCars) if (o.on && o.kind == 2) pursuers++;
    if (pursuers >= 3) return;
    int myLane = (int)((tkX - TK_ROAD_X) / TK_LANE_W);
    int lane = myLane + rnd(3) - 1;
    if (lane < 0) lane = 0; if (lane >= TK_LANES) lane = TK_LANES - 1;
    c.x = tkLaneCX(lane); c.y = 548; c.spin = 0;  // just below the road, drives up into view
    c.mph = 72 + rnd(26);                         // catches gear <=3, gear 4-5 pulls away
  } else {
    int lane = rnd(TK_LANES);
    int blocked = 0;
    for (auto& o : tkCars) if (o.on && o.kind != 2 && o.y < 190) blocked |= 1 << (int)((o.x - TK_ROAD_X) / TK_LANE_W);
    if ((blocked | (1 << lane)) == 0xF) return;
    c.x = tkLaneCX(lane); c.y = -90; c.spin = 0;
    c.mph = c.kind ? 46 + rnd(12) : 52 + rnd(18);
  }
  c.col = c.kind == 2 ? 0x18C3 : CC[rnd(6)]; c.on = true; c.passed = false;
}
static void tkCrash() {
  spkSfx(5); tkBoomAt(tkX, TK_Y);
  if (--tkLives <= 0) { gOver = true; gMsg = "Wrecked! The haul is over."; tkClearSave(); saveBest(); return; }
  tkGear = 1; tkGhostUntil = millis() + 2200;
  gMsg = "Crash! " + String(tkLives) + (tkLives == 1 ? " life" : " lives") + " left - gear 1";
}
static void tkStep() {
  float mph = TK_GEAR_MPH[tkGear];
  float px = mph * 0.072f;                       // faster scroll
  tkScroll += px; tkDist += mph * 0.0006f;
  gScore = (int)(tkDist * 10) + tkNear * 25 + tkBonus;
  if (gScore >= tkRefillAt) {                    // rolling reload
    tkRefillAt += 1000; tkMslAmmo += 2; tkOilAmmo++; tkSmokeAmmo++;
    gMsg = "Reload: +2 missiles, +1 oil, +1 smoke"; spkSfx(1);
  }
  if (millis() >= tkSpawnAt) {
    tkSpawn();
    int gap = 1250 - tkGear * 150 - (int)tkDist * 4;
    tkSpawnAt = millis() + max(420, gap) + rnd(420);
  }
  const float truckY = TK_Y;
  // drops drift down-screen (we leave them behind), smoke grows
  for (auto& d : tkDrops) {
    if (!d.on) continue;
    d.y += px * 0.92f;
    if (d.smoke && d.r < 74) d.r += 1.1f;
    if (d.y > 620) d.on = false;
  }
  // shots
  for (auto& sh : tkShots) {
    if (!sh.on) continue;
    if (sh.msl) {
      float tx = sh.x, ty = -60;
      if (sh.tgt >= 0 && tkCars[sh.tgt].on) { tx = tkCars[sh.tgt].x; ty = tkCars[sh.tgt].y; }
      float dx = tx - sh.x; if (dx > 7) dx = 7; if (dx < -7) dx = -7;
      sh.x += dx; sh.y += (ty - sh.y) * 0.14f - 7;
    } else sh.y -= 17;
    if (sh.y < 40) { sh.on = false; continue; }
    for (auto& c : tkCars) {
      if (!c.on) continue;
      float halfLen = c.kind == 1 ? 62 : 42;
      if (fabsf(c.x - sh.x) < 34 && fabsf(c.y - sh.y) < halfLen) {
        sh.on = false;
        tkKill(c, sh.msl ? 250 : 150, sh.msl ? "Missile kill" : "Gunned down");
        break;
      }
    }
  }
  for (auto& b : tkBooms) if (b.on) { b.r += 3.2f; if (b.r > 58) b.on = false; }
  for (auto& c : tkCars) {
    if (!c.on) continue;
    if (c.spin > 0) {                            // oil spin-out slide
      c.spin -= 1; c.y += px * 0.55f; c.x += (c.x < tkX ? -2.4f : 2.4f);
      if (c.y > 640 || c.spin <= 0) c.on = false;
      continue;
    }
    // smoke: anything behind us in the cloud loses us and slows
    bool smoked = false;
    for (auto& d : tkDrops) if (d.on && d.smoke &&
        fabsf(c.x - d.x) < d.r + 30 && fabsf(c.y - d.y) < d.r + 44) smoked = true;
    float rel;
    if (c.kind == 2) {                           // pursuer behind: faster than us = closes up-screen
      rel = (mph - c.mph) * 0.072f;
      if (smoked) rel += 3.2f;                   // blinded: brakes, drops back off the bottom
      if (c.y < truckY - 120) rel = fabsf(rel) + 1.5f;  // never camp ahead of us
    } else {
      rel = (mph - c.mph) * 0.072f + 0.7f;
      if (smoked) rel += 2.6f;
    }
    c.y += rel;
    if (c.kind == 2 && !smoked && c.y > truckY - 40 && c.y < 560) {
      float dx = tkX - c.x;                      // bandit hunts our lane
      if (dx > 1.6f) dx = 1.6f; if (dx < -1.6f) dx = -1.6f;
      c.x += dx;
    }
    if (c.y > 640 || c.y < -170) { c.on = false; continue; }
    // oil slick check (behind us)
    for (auto& d : tkDrops) if (d.on && !d.smoke &&
        fabsf(c.x - d.x) < 44 && fabsf(c.y - d.y) < 30) {
      d.on = false; c.spin = 46; tkBonus += 100;
      gMsg = "Oil spin-out! +100"; spkSfx(7); break;
    }
    if (c.spin > 0) continue;
    float halfLen = c.kind == 1 ? 62 : 42;
    if (c.kind != 2 && !c.passed && c.y - halfLen > truckY + 78) {
      c.passed = true;
      if (fabsf(c.x - tkX) < 118) { tkNear++; gMsg = "Near miss! +25"; spkSfx(1); }
    }
    if (millis() > tkGhostUntil &&
        fabsf(c.x - tkX) < (c.kind == 1 ? 62 : 56) &&
        fabsf(c.y - truckY) < halfLen + 74) {
      c.on = false; tkCrash(); return;
    }
  }
}
// ---------- Missile Command ----------
struct Boom{float x,y,r;bool on;}; static Boom mcBoom[10];
struct Msl{float x,y,tx,ty;bool on,foe;}; static Msl mcMsl[16];
static int mcCity[6],mcWave; static uint32_t mcFrameAt=0,mcSpawnAt=0;
static void mcReset(){for(int i=0;i<6;i++)mcCity[i]=1;mcWave=1;
  for(auto&b:mcBoom)b.on=false;for(auto&m:mcMsl)m.on=false;mcFrameAt=millis();mcSpawnAt=millis()+600;}
static void mcLaunch(int tx,int ty){for(auto&m:mcMsl)if(!m.on){m={380,486,(float)tx,(float)ty,true,false};break;}}
static void mcStep(){if((int32_t)(millis()-mcSpawnAt)>0){int gap=900-mcWave*60;mcSpawnAt=millis()+(gap<250?250:gap);
    for(auto&m:mcMsl)if(!m.on){m={(float)(40+rnd(680)),64,(float)(40+rnd(680)),486,true,true};break;}}
  for(auto&m:mcMsl){if(!m.on)continue;float dx=m.tx-m.x,dy=m.ty-m.y,d=sqrtf(dx*dx+dy*dy);
    float sp=m.foe?1.1f+mcWave*0.15f:11;
    if(d<sp){m.on=false;for(auto&b:mcBoom)if(!b.on){b={m.tx,m.ty,4,true};break;}
      if(m.foe){int c=(int)((m.tx-70)/110);if(c>=0&&c<6&&mcCity[c]){mcCity[c]=0;gMsg="City lost!";}}}
    else{m.x+=dx/d*sp;m.y+=dy/d*sp;}
    if(m.foe)for(auto&b:mcBoom)if(b.on&&fabsf(b.x-m.x)<b.r&&fabsf(b.y-m.y)<b.r){m.on=false;gScore+=25;break;}}
  for(auto&b:mcBoom)if(b.on){b.r+=1.6f;if(b.r>46)b.on=false;}
  bool any=false;for(int c:mcCity)if(c)any=true;
  if(!any){gOver=true;gMsg="All cities lost - Restart";saveBest();}
  if(gScore>mcWave*1000){mcWave++;gMsg="Wave "+String(mcWave);}
}
// ---------- Blackjack ----------
static uint8_t bjDeck[52]; static int bjAt,bjP[10],bjD[10],bjNP,bjND,bjChips; static bool bjStand;
static int bjVal(int* h,int n){int v=0,aces=0;for(int i=0;i<n;i++){int r=h[i]%13+1;
  if(r==1){aces++;v+=11;}else v+=r>10?10:r;}while(v>21&&aces){v-=10;aces--;}return v;}
static void bjDeal(){if(bjAt>40){for(int i=0;i<52;i++)bjDeck[i]=i;
    for(int i=51;i>0;i--){int j=rnd(i+1);uint8_t t=bjDeck[i];bjDeck[i]=bjDeck[j];bjDeck[j]=t;}bjAt=0;}
  bjNP=bjND=0;bjStand=false;bjP[bjNP++]=bjDeck[bjAt++];bjD[bjND++]=bjDeck[bjAt++];
  bjP[bjNP++]=bjDeck[bjAt++];bjD[bjND++]=bjDeck[bjAt++];gMsg="Hit or Stand?";}
static void bjReset(){bjChips=500;bjAt=99;bjDeal();}
static void bjFinish(){bjStand=true;while(bjVal(bjD,bjND)<17)bjD[bjND++]=bjDeck[bjAt++];
  int p=bjVal(bjP,bjNP),d=bjVal(bjD,bjND);
  if(p>21){bjChips-=50;gMsg="Bust! -50";}
  else if(d>21||p>d){bjChips+=50;gMsg="You win +50";}
  else if(p<d){bjChips-=50;gMsg="Dealer wins -50";}
  else gMsg="Push";
  gScore=bjChips;saveBest();
  if(bjChips<=0){gOver=true;gMsg="Out of chips - Restart";}}
// ---------- Lunar Lander ----------
static float llX,llY,llVX,llVY; static int llFuel; static uint32_t llFrameAt=0;
static void llReset(){llX=160;llY=110;llVX=2.2f;llVY=0;llFuel=100;llFrameAt=millis();}
static void llStep(){llVY+=0.045f;llX+=llVX;llY+=llVY;
  if(llX<40)llX=40;if(llX>720)llX=720;
  if(llY>=452){bool pad=llX>430&&llX<560;
    if(pad&&fabsf(llVY)<1.5f&&fabsf(llVX)<1.2f){gScore=500+llFuel*5;gOver=true;gWon=true;gMsg="Touchdown! Fuel bonus";}
    else{gOver=true;gMsg=pad?"Too fast - crashed":"Missed the pad - crashed";}
    saveBest();}}

// ---------- Lights Out ----------
static uint8_t loCell[25]; static int loMoves;
static void loPress(int i,bool count=true){int x=i%5,y=i/5;
  const int D[5][2]={{0,0},{0,-1},{0,1},{-1,0},{1,0}};
  for(auto&d:D){int nx=x+d[0],ny=y+d[1];if(nx>=0&&nx<5&&ny>=0&&ny<5)loCell[ny*5+nx]^=1;}
  if(count)loMoves++;}
static void loReset(){memset(loCell,0,25);loMoves=0;for(int i=0;i<9;i++)loPress(rnd(25),false);
  bool any=false;for(int i=0;i<25;i++)if(loCell[i])any=true;if(!any)loPress(12,false);}
static void loTap(int i){loPress(i);bool any=false;for(int k=0;k<25;k++)if(loCell[k])any=true;
  gScore=any?0:1000-loMoves*10;
  if(!any){gOver=true;gWon=true;gMsg="All out in "+String(loMoves)+" moves!";saveBest();}}
// ---------- Connect Four ----------
static uint8_t c4Cell[42]; static bool c4Turn; // true player
static bool c4Win(int p){const int D[4][2]={{1,0},{0,1},{1,1},{1,-1}};
  for(int y=0;y<6;y++)for(int x=0;x<7;x++)if(c4Cell[y*7+x]==p)for(auto&d:D){
    bool ok=true;for(int k=1;k<4;k++){int nx=x+d[0]*k,ny=y+d[1]*k;
      if(nx<0||nx>=7||ny<0||ny>=6||c4Cell[ny*7+nx]!=p)ok=false;}
    if(ok)return true;}return false;}
static bool c4Drop(int col,int p){for(int y=5;y>=0;y--)if(!c4Cell[y*7+col]){c4Cell[y*7+col]=p;return true;}return false;}
static void c4Reset(){memset(c4Cell,0,42);c4Turn=true;}
static void c4Tap(int col){if(gOver||!c4Turn)return;if(!c4Drop(col,1)){gMsg="Column full";return;}
  if(c4Win(1)){gOver=true;gWon=true;gScore=500;gMsg="Four in a row - you win!";saveBest();return;}
  c4Turn=false;
  // AI: win, block, center-ish random
  int pick=-1;
  for(int pass=0;pass<2&&pick<0;pass++)for(int c=0;c<7;c++){
    uint8_t save[42];memcpy(save,c4Cell,42);
    if(c4Drop(c,pass==0?2:1)&&c4Win(pass==0?2:1))pick=c;
    memcpy(c4Cell,save,42);if(pick>=0)break;}
  if(pick<0){int order[7]={3,2,4,1,5,0,6};for(int c:order){
    bool space=false;for(int y=0;y<6;y++)if(!c4Cell[y*7+c])space=true;
    if(space&&(rnd(3)||pick<0))pick=c;}}
  if(pick>=0)c4Drop(pick,2);
  if(c4Win(2)){gOver=true;gMsg="AI connects four - Restart";saveBest();return;}
  bool full=true;for(int i=0;i<42;i++)if(!c4Cell[i])full=false;
  if(full){gOver=true;gMsg="Draw - Restart";return;}
  c4Turn=true;}
// ---------- Whack-a-Pig ----------
static int whAt,whHits,whMiss; static uint32_t whNextAt=0,whEndAt=0;
static void whReset(){whAt=rnd(12);whHits=whMiss=0;whNextAt=millis()+900;whEndAt=millis()+45000;}
static void whTap(int i){if(gOver)return;
  if(i==whAt){whHits++;gScore=whHits*50;whAt=rnd(12);whNextAt=millis()+max(380,900-whHits*18);}
  else whMiss++;}
// ---------- Centipede ----------
static uint8_t ctSeg[16]; static int ctX[16],ctY[16],ctDir,ctLen,ctPX,ctLives;
static uint8_t ctShroom[15*24]; static Shot ctShot[4]; static uint32_t ctFrameAt=0,ctStepAt=0;
static void ctReset(){ctLen=10;ctDir=1;ctPX=12;ctLives=3;
  for(int i=0;i<ctLen;i++){ctX[i]=12-i;ctY[i]=0;}
  memset(ctShroom,0,sizeof ctShroom);
  for(int i=0;i<36;i++)ctShroom[rnd(15*24)]=1;
  for(auto&s:ctShot)s.on=false;ctFrameAt=millis();ctStepAt=millis()+130;}
static void ctStep(){int hx=ctX[0]+ctDir,hy=ctY[0];
  if(hx<0||hx>=24||ctShroom[hy*24+hx]){ctDir=-ctDir;hy++;hx=ctX[0];if(hy>=15)hy=0;}
  for(int i=ctLen-1;i>0;i--){ctX[i]=ctX[i-1];ctY[i]=ctY[i-1];}
  ctX[0]=hx;ctY[0]=hy;
  if(hy>=14&&abs(hx-ctPX)<=0){if(--ctLives<=0){gOver=true;gMsg="Overrun - Restart";saveBest();}
    else{ctY[0]=0;gMsg=String(ctLives)+" lives left";}}
  for(auto&s:ctShot){if(!s.on)continue;s.y-=14;if(s.y<60){s.on=false;continue;}
    int cx=(int)((s.x-54)/29),cy=(int)((s.y-64)/29);
    if(cx>=0&&cx<24&&cy>=0&&cy<15&&ctShroom[cy*24+cx]){ctShroom[cy*24+cx]=0;s.on=false;gScore+=5;continue;}
    for(int i=0;i<ctLen;i++)if(ctX[i]==cx&&ctY[i]==cy){s.on=false;gScore+=i?10:100;
      ctShroom[cy*24+cx]=1;ctLen--;for(int k=i;k<ctLen;k++){ctX[k]=ctX[k+1];ctY[k]=ctY[k+1];}
      if(ctLen<=0){gScore+=500;int sc=gScore;ctReset();gScore=sc;gMsg="Centipede cleared!";}
      break;}}
}
// ---------- Star Defender (Galaga-style) ----------
struct Foe{float x,y,ph;bool on,diving;}; static Foe gdFoe[18];
static float gdPX; static int gdLives,gdWave; static Shot gdShot[6],gdBomb[8]; static uint32_t gdFrameAt=0;
static void gdReset(){gdPX=380;gdLives=3;gdWave=1;int i=0;
  for(int r=0;r<3;r++)for(int c=0;c<6;c++){gdFoe[i++]={140.0f+c*96,100.0f+r*52,(float)(c+r),true,false};}
  for(auto&s:gdShot)s.on=false;for(auto&s:gdBomb)s.on=false;gdFrameAt=millis();}
static void gdStep(){float t=millis()/700.0f;int alive=0;
  for(auto&f:gdFoe){if(!f.on)continue;alive++;
    if(!f.diving){f.x+=sinf(t+f.ph)*1.6f;if(rnd(900)==0)f.diving=true;
      if(rnd(500)==0)for(auto&b:gdBomb)if(!b.on){b={f.x,f.y+16,(gdPX-f.x)/90,4.6f,110,true};break;}}
    else{f.y+=4.2f;f.x+=sinf(millis()/160.0f+f.ph)*3.4f;
      if(f.y>510){f.y=90;f.diving=false;}
      if(fabsf(f.x-gdPX)<30&&f.y>440&&f.y<492){f.on=false;
        if(--gdLives<=0){gOver=true;gMsg="Ship lost - Restart";saveBest();return;}
        gMsg=String(gdLives)+" ships left";}}}
  for(auto&s:gdShot){if(!s.on)continue;s.y-=10;if(s.y<60)s.on=false;
    for(auto&f:gdFoe)if(f.on&&fabsf(f.x-s.x)<26&&fabsf(f.y-s.y)<20){f.on=false;s.on=false;gScore+=f.diving?160:80;break;}}
  for(auto&b:gdBomb){if(!b.on)continue;b.x+=b.vx;b.y+=b.vy;
    if(b.y>452&&b.y<492&&fabsf(b.x-gdPX)<28){b.on=false;
      if(--gdLives<=0){gOver=true;gMsg="Ship lost - Restart";saveBest();return;}
      gMsg=String(gdLives)+" ships left";}
    if(b.y>510)b.on=false;}
  if(!alive){gdWave++;int sc=gScore,lv=gdLives,w=gdWave;gdReset();gScore=sc;gdLives=lv;gdWave=w;gMsg="Wave "+String(w);}
}
// ---------- Sokoban ----------
static const char* SK_LVL[3][10]={
{"##########","#        #","#  $  .  #","#  ##    #","#  @  $ .#","#    ##  #","#  $   . #","#        #","##########",""},
{"##########","# .    . #","#  ####  #","# $    $ #","#   @@   #","# $    $ #","#  ####  #","# .    . #","##########",""},
{"##########","#        #","#.##  ##.#","#  $  $  #","#   ##   #","#  $  $  #","#.##  ##.#","#   @    #","##########",""}};
static char skMap[10][11]; static int skX,skY,skLvl,skMoves;
static void skLoad(){for(int y=0;y<10;y++){strncpy(skMap[y],SK_LVL[skLvl][y],10);skMap[y][10]=0;
    for(int x=0;x<10;x++)if(skMap[y][x]=='@'){skX=x;skY=y;skMap[y][x]=' ';}}}
static void skReset(){skLvl=0;skMoves=0;skLoad();}
static void skMove(int dx,int dy){int nx=skX+dx,ny=skY+dy;char c=skMap[ny][nx];
  if(c=='#')return;
  if(c=='$'||c=='*'){int bx=nx+dx,by=ny+dy;char b=skMap[by][bx];
    if(b=='#'||b=='$'||b=='*')return;
    skMap[by][bx]=(b=='.')?'*':'$';skMap[ny][nx]=(c=='*')?'.':' ';}
  skX=nx;skY=ny;skMoves++;
  bool done=true;for(int y=0;y<10;y++)for(int x=0;x<10;x++)if(skMap[y][x]=='$')done=false;
  if(done){gScore+=1000-skMoves*5;skLvl++;
    if(skLvl>=3){gOver=true;gWon=true;gMsg="All warehouses solved!";saveBest();}
    else{skMoves=0;skLoad();gMsg="Level "+String(skLvl+1);}}}
// ---------- Reversi ----------
static uint8_t rvCell[64];
static int rvFlips(int x,int y,int p,bool doIt){if(rvCell[y*8+x])return 0;int total=0;
  const int D[8][2]={{1,0},{-1,0},{0,1},{0,-1},{1,1},{1,-1},{-1,1},{-1,-1}};
  for(auto&d:D){int n=0,cx=x+d[0],cy=y+d[1];
    while(cx>=0&&cx<8&&cy>=0&&cy<8&&rvCell[cy*8+cx]==3-p){n++;cx+=d[0];cy+=d[1];}
    if(n&&cx>=0&&cx<8&&cy>=0&&cy<8&&rvCell[cy*8+cx]==p){total+=n;
      if(doIt){int fx=x+d[0],fy=y+d[1];for(int k=0;k<n;k++){rvCell[fy*8+fx]=p;fx+=d[0];fy+=d[1];}}}}
  return total;}
static bool rvAny(int p){for(int y=0;y<8;y++)for(int x=0;x<8;x++)if(rvFlips(x,y,p,false))return true;return false;}
static void rvReset(){memset(rvCell,0,64);rvCell[27]=rvCell[36]=2;rvCell[28]=rvCell[35]=1;}
static void rvEnd(){int a=0,b=0;for(int i=0;i<64;i++){if(rvCell[i]==1)a++;if(rvCell[i]==2)b++;}
  gScore=a*10;gOver=true;gWon=a>b;gMsg="You "+String(a)+" - AI "+String(b);saveBest();}
static void rvTap(int i){int x=i%8,y=i/8;if(gOver)return;
  if(!rvFlips(x,y,1,false)){gMsg="No flip there";return;}
  rvCell[i]=1;rvFlips(x,y,1,true);
  while(true){if(!rvAny(2)){if(!rvAny(1))rvEnd();else gMsg="AI passes";return;}
    int best=-1,bv=-1;for(int yy=0;yy<8;yy++)for(int xx=0;xx<8;xx++){
      int v=rvFlips(xx,yy,2,false);if(v){int w=v+((xx==0||xx==7)&&(yy==0||yy==7)?30:0);
        if(w>bv){bv=w;best=yy*8+xx;}}}
    rvCell[best]=2;rvFlips(best%8,best/8,2,true);
    if(rvAny(1))return; if(!rvAny(2)){rvEnd();return;} gMsg="You pass";}}
// ---------- Tic-Tac-Toe ----------
static uint8_t ttCell[9];
static int ttWin(){const int L[8][3]={{0,1,2},{3,4,5},{6,7,8},{0,3,6},{1,4,7},{2,5,8},{0,4,8},{2,4,6}};
  for(auto&l:L)if(ttCell[l[0]]&&ttCell[l[0]]==ttCell[l[1]]&&ttCell[l[1]]==ttCell[l[2]])return ttCell[l[0]];
  return 0;}
static int ttBest(bool ai){int w=ttWin();if(w)return w==2?10:-10;
  bool full=true;for(int i=0;i<9;i++)if(!ttCell[i])full=false;if(full)return 0;
  int best=ai?-99:99;
  for(int i=0;i<9;i++)if(!ttCell[i]){ttCell[i]=ai?2:1;int v=ttBest(!ai);ttCell[i]=0;
    best=ai?max(best,v):min(best,v);}
  return best;}
static void ttReset(){memset(ttCell,0,9);}
static void ttTap(int i){if(gOver||ttCell[i])return;ttCell[i]=1;
  if(ttWin()==1){gOver=true;gWon=true;gScore+=100;gMsg="You win! (how?)";saveBest();return;}
  int best=-1,bv=-99;for(int k=0;k<9;k++)if(!ttCell[k]){ttCell[k]=2;int v=ttBest(false);ttCell[k]=0;
    if(v>bv){bv=v;best=k;}}
  if(best>=0)ttCell[best]=2;
  if(ttWin()==2){gOver=true;gMsg="AI wins - Restart";return;}
  bool full=true;for(int k=0;k<9;k++)if(!ttCell[k])full=false;
  if(full){gOver=true;gWon=true;gScore+=50;gMsg="Draw - well played";saveBest();}}
// ---------- Yahtzee (dice) ----------
static int yzDice[5],yzRolls,yzRound; static bool yzHold[5];
static void yzReset(){yzRolls=3;yzRound=1;for(int i=0;i<5;i++){yzDice[i]=1+rnd(6);yzHold[i]=false;}}
static void yzRoll(){if(yzRolls<=0){gMsg="No rolls - tap Score";return;}
  for(int i=0;i<5;i++)if(!yzHold[i])yzDice[i]=1+rnd(6);yzRolls--;}
static void yzScore(){int cnt[7]={0};int sum=0;for(int d:yzDice){cnt[d]++;sum+=d;}
  int best=sum;bool yahtzee=false,full=false,three=false,four=false;
  for(int f=1;f<=6;f++){best=max(best,cnt[f]*f);if(cnt[f]==5)yahtzee=true;
    if(cnt[f]==3)three=true;if(cnt[f]==4)four=true;if(cnt[f]==2)full=full||three;}
  if(yahtzee)best=50;else if(four)best=max(best,sum);
  else if(three&&full)best=max(best,25);
  bool small=(cnt[1]&&cnt[2]&&cnt[3]&&cnt[4])||(cnt[2]&&cnt[3]&&cnt[4]&&cnt[5])||(cnt[3]&&cnt[4]&&cnt[5]&&cnt[6]);
  bool large=(cnt[1]&&cnt[2]&&cnt[3]&&cnt[4]&&cnt[5])||(cnt[2]&&cnt[3]&&cnt[4]&&cnt[5]&&cnt[6]);
  if(large)best=max(best,40);else if(small)best=max(best,30);
  gScore+=best;gMsg="+"+String(best)+(yahtzee?" YAHTZEE!":"");
  if(++yzRound>13){gOver=true;gWon=true;gMsg="Final score "+String(gScore);saveBest();return;}
  yzRolls=3;for(int i=0;i<5;i++){yzHold[i]=false;yzDice[i]=1+rnd(6);}}
// ---------- Hangman ----------
static const char* HM_WORDS[]={"ANTENNA","MORSE","CALLSIGN","RADIO","DIPOLE","CONTEST","PILEUP","SUMMIT","PORTABLE","BATTERY","KEYER","SIGNAL","FREQUENCY","PROPAGATION","TRANSCEIVER"};
static String hmWord,hmShown; static int hmWrong; static bool hmUsed[26];
static void hmReset(){hmWord=HM_WORDS[rnd(15)];hmShown="";for(size_t i=0;i<hmWord.length();i++)hmShown+="_";
  hmWrong=0;memset(hmUsed,0,sizeof hmUsed);}
static void hmTap(int i){if(gOver||hmUsed[i])return;hmUsed[i]=true;char c='A'+i;bool hit=false;
  for(size_t k=0;k<hmWord.length();k++)if(hmWord[k]==c){hmShown[k]=c;hit=true;}
  if(!hit){if(++hmWrong>=7){gOver=true;gMsg="It was "+hmWord+" - Restart";return;}}
  if(hmShown==hmWord){gScore+=200-hmWrong*20;gOver=true;gWon=true;gMsg="Solved: "+hmWord;saveBest();}}
// ---------- Flappy ----------
static float flY,flVY,flPipeX[3]; static int flGapY[3]; static uint32_t flFrameAt=0;
static void flReset(){flY=280;flVY=0;for(int i=0;i<3;i++){flPipeX[i]=760+i*260;flGapY[i]=150+rnd(260);}flFrameAt=millis();}
static void flStep(){flVY+=0.55f;flY+=flVY;
  for(int i=0;i<3;i++){flPipeX[i]-=4.2f;
    if(flPipeX[i]<-70){flPipeX[i]+=780;flGapY[i]=150+rnd(260);gScore+=10;}
    if(flPipeX[i]>150&&flPipeX[i]<230&&(flY<flGapY[i]-78||flY>flGapY[i]+78)){
      gOver=true;gMsg="Clipped a pipe - Restart";saveBest();return;}}
  if(flY>500||flY<70){gOver=true;gMsg="Crashed - Restart";saveBest();}}
// ---------- Bomber ----------
static const int BM_W=15,BM_H=11; static uint8_t bmCell[BM_W*BM_H];
static int bmX,bmY,bmBombX,bmBombY,bmLives; static uint32_t bmBombAt=0,bmFrameAt=0;
static int bmEX[3],bmEY[3]; static bool bmEOn[3];
static void bmReset(){for(int y=0;y<BM_H;y++)for(int x=0;x<BM_W;x++)
    bmCell[y*BM_W+x]=(x%2&&y%2)?1:(rnd(4)==0?2:0);
  bmX=0;bmY=0;bmCell[0]=bmCell[1]=bmCell[BM_W]=0;bmLives=3;bmBombX=-1;
  for(int i=0;i<3;i++){bmEX[i]=BM_W-1-i*4;bmEY[i]=BM_H-1;bmEOn[i]=true;
    bmCell[bmEY[i]*BM_W+bmEX[i]]=0;}
  bmFrameAt=millis();}
static void bmBoom(){int bx=bmBombX,by=bmBombY;bmBombX=-1;
  const int D[5][2]={{0,0},{1,0},{-1,0},{0,1},{0,-1}};
  for(auto&d:D)for(int k=1;k<=2;k++){int x=bx+d[0]*k,y=by+d[1]*k;
    if(x<0||y<0||x>=BM_W||y>=BM_H)break;
    if(bmCell[y*BM_W+x]==1)break;
    if(bmCell[y*BM_W+x]==2){bmCell[y*BM_W+x]=0;gScore+=10;break;}
    if(x==bmX&&y==bmY){if(--bmLives<=0){gOver=true;gMsg="Blown up - Restart";saveBest();return;}
      bmX=0;bmY=0;gMsg=String(bmLives)+" lives left";}
    for(int i=0;i<3;i++)if(bmEOn[i]&&bmEX[i]==x&&bmEY[i]==y){bmEOn[i]=false;gScore+=100;}}
  bool any=false;for(int i=0;i<3;i++)if(bmEOn[i])any=true;
  if(!any){gScore+=300;int sc=gScore;bmReset();gScore=sc;gMsg="Arena cleared!";}}
static void bmMove(int dx,int dy){int nx=bmX+dx,ny=bmY+dy;
  if(nx>=0&&ny>=0&&nx<BM_W&&ny<BM_H&&!bmCell[ny*BM_W+nx]){bmX=nx;bmY=ny;}}
// ---------- Doodle Hop ----------
// 3.6.87 (Wayne: finger left, ball went right, repeatable): the left pad
// button starts at x=748 but finger-steer accepted x<760, so tapping the
// left edge of "<" steered toward x~750 = hard right. Also pad moves wrote
// dhPlayerX while dhStep kept its own static px and overwrote it next frame.
// One player-X source now; steer zone is play area only (x<740, like the
// other games), capped and never overshooting the finger.
static float dhY,dhVY,dhPX[8],dhPY[8]; static int dhCam; static uint32_t dhFrameAt=0;
float dhPlayerX=380;
static void dhReset(){dhY=420;dhVY=-11;dhCam=0;dhPlayerX=380;
  for(int i=0;i<8;i++){dhPX[i]=60+rnd(620);dhPY[i]=500-i*62;}dhFrameAt=millis();}
static void dhStep(float steer){dhVY+=0.5f;dhY+=dhVY;
  dhPlayerX+=steer;if(dhPlayerX<40)dhPlayerX=40;if(dhPlayerX>720)dhPlayerX=720;
  if(dhVY>0)for(int i=0;i<8;i++)if(fabsf(dhPlayerX-dhPX[i])<55&&fabsf(dhY-dhPY[i])<14){dhVY=-12.5f;break;}
  if(dhY<220){float up=220-dhY;dhY=220;dhCam+=(int)up;gScore=dhCam/10;
    for(int i=0;i<8;i++){dhPY[i]+=up;if(dhPY[i]>520){dhPY[i]-=496;dhPX[i]=60+rnd(620);}}}
  if(dhY>520){gOver=true;gMsg="Fell - Restart";saveBest();}
}


// ---- Deep Delve screens (3.6.78): splash / bag / magic / slots / end / scores ----
static const p4lcd::Btn dvBtnA={312,330,400,66},dvBtnB={312,412,400,66},
  dvBtnC={312,494,400,58},dvBtnD={24,516,180,64},dvBtnE={820,516,180,64};
static void dvGoldCenter(int y,const char* t,int scale){
  int w=p4lcd::textW(t,F_TITLE,scale);
  p4lcd::textGold((1024-w)/2,y,t,F_TITLE,BLACK,scale);
}
static void dvCenter(int y,const String& t,const uint8_t* f,uint16_t c){
  p4lcd::text((1024-p4lcd::textW(t.c_str(),f))/2,y,t.c_str(),f,c,BLACK);
}
static void dvPanel(int x,int y,int w,int h){
  p4lcd::roundRect(x,y,w,h,16,0x18C3);
  p4lcd::roundRect(x+3,y+3,w-6,h-6,14,0x0841);
}
static void dvStatsLines(int x,int y){
  char b[128];
  snprintf(b,sizeof b,"Level %d    XP %d/%d    Depth %d",dvLevel,dvXP,dvXPNext(),dvDepth);
  p4lcd::text(x,y,b,F_INFO,INK,BLACK);
  snprintf(b,sizeof b,"HP %d/%d    MP %d/%d    Gold %d",dvHP,dvMaxHP(),dvMP,dvMaxMP(),dvGold);
  p4lcd::text(x,y+36,b,F_INFO,dvHP<=dvMaxHP()/4?0xF800:INK,BLACK);
  snprintf(b,sizeof b,"ATK %d (%s)",dvAtk(),dvWeaponName());
  p4lcd::text(x,y+72,b,F_INFO,INK,BLACK);
  snprintf(b,sizeof b,"DEF %d (%s)",dvDef(),dvArmorName());
  p4lcd::text(x,y+108,b,F_INFO,INK,BLACK);
  snprintf(b,sizeof b,"Neck: %s   Ring: %s",
    dvEquip[2].has?dvEquip[2].name:"-",dvEquip[3].has?dvEquip[3].name:"-");
  p4lcd::text(x,y+144,b,F_INFO,0x07FF,BLACK);
  snprintf(b,sizeof b,"Kills %d    Turns %d    Score %d",dvKills,dvTurns,gScore);
  p4lcd::text(x,y+180,b,F_INFO,DIM,BLACK);
}
static void dvDrawScores(int x,int y,int maxRows){
  DvScore list[10];int n=dvScores(list);
  p4lcd::text(x,y,"Scoreboard (SD card)",F_BTN,0xFD20,BLACK);
  if(!dvSD()){p4lcd::text(x,y+36,"No SD card - no scoreboard",F_INFO,DIM,BLACK);return;}
  if(!n){p4lcd::text(x,y+36,"No delvers yet. Be the first!",F_INFO,DIM,BLACK);return;}
  for(int i=0;i<n&&i<maxRows;i++){char b[96];
    snprintf(b,sizeof b,"%d. %d pts  depth %d  lvl %d  %dg  %s",i+1,list[i].score,
      list[i].depth,list[i].level,list[i].gold,DV_DIFF[list[i].diff<0||list[i].diff>2?0:list[i].diff]);
    p4lcd::text(x,y+36+i*30,b,F_INFO,i==0?0xFFE0:INK,BLACK);}
}
static void dvDrawScreen(){
  using namespace p4lcd;
  fill(0,0,W,H,BLACK,false);flush(0,0,W,H);
  // stone border
  for(int x=0;x<W;x+=64){fill(x,0,62,14,0x39E7,false);fill(x,H-14,62,14,0x39E7,false);}
  for(int y=0;y<H;y+=64){fill(0,y,14,62,0x39E7,false);fill(W-14,y,14,62,0x39E7,false);}
  if(dvScreen==DV_SPLASH){
    dvGoldCenter(56,"DEEP DELVE",2);
    dvGoldCenter(168,"by AC9HP",1);
    dvCenter(232,"A dungeon crawl - find the stairs, mind the mice",F_INFO,DIM);
    dvCenter(268,String("Mode: ")+DV_DIFF[dvDiff<0?0:dvDiff]+"  (tap to change)",F_INFO,WARN);
    button(dvBtnA,"New Game",F_BTN,FACE,INK,EDGE);
    button(dvBtnB,"Continue (load)",F_BTN,FACE,INK,EDGE);
    // scores + quit share the bottom row
    button({312,494,190,58},"Scores",F_BTN,FACE,INK,EDGE);
    button({522,494,190,58},"Quit",F_BTN,FACE,INK,EDGE);
    if(!dvSD())dvCenter(566,"No SD card: saves + scoreboard off",F_SMALL,DIM);
  }else if(dvScreen==DV_END){
    dvGoldCenter(40,"YOU DIED",2);
    dvCenter(150,gMsg,F_INFO,0xF800);
    dvPanel(232,186,560,228);dvStatsLines(272,202);
    dvDrawScores(272,424,2);
    button({212,516,280,64},"Try Again",F_BTN,ACCENT,BLACK,EDGE);
    button({532,516,280,64},"Quit",F_BTN,FACE,INK,EDGE);
  }else if(dvScreen==DV_SCORES){
    dvGoldCenter(40,"SCOREBOARD",1);
    dvPanel(212,120,600,330);dvDrawScores(252,150,8);
    button(dvBtnC,"Back",F_BTN,FACE,INK,EDGE);
  }else if(dvScreen==DV_BAG){
    dvGoldCenter(28,"INVENTORY",1);
    dvPanel(42,88,940,356);dvStatsLines(72,104);
    char b[160];
    snprintf(b,sizeof b,"Potions %d    Torches %d spare    Lanterns %d spare",dvPotions,dvTorches,dvLanterns);
    text(72,322,b,F_INFO,INK,BLACK);
    if(dvMenuMsg.length())text(72,356,dvMenuMsg.c_str(),F_INFO,WARN,BLACK,1,860);
    else text(72,356,"Tap worn item to take off. Tap bag item to equip.",F_INFO,DIM,BLACK);
    // worn slots (right column, tappable)
    for(int i=0;i<4;i++){Btn btn={560,100+i*62,390,54};
      button(btn,"",F_BTN,FACE,INK,EDGE);
      snprintf(b,sizeof b,"%s: %s",DV_SLOT[i],dvEquip[i].has?dvEquip[i].name:"-");
      text(btn.x+16,btn.y+6,b,F_INFO,INK,FACE);
      text(btn.x+16,btn.y+30,dvItemStats(dvEquip[i]).c_str(),F_SMALL,0x07FF,FACE);}
    // bag items (bottom grid, tappable)
    for(int i=0;i<8;i++){Btn btn={72+(i%4)*232,392+(i/4)*58,220,50};
      button(btn,"",F_BTN,FACE,dvBag[i].has?INK:DIM,EDGE);
      if(dvBag[i].has){text(btn.x+10,btn.y+4,dvBag[i].name,F_SMALL,INK,FACE);
        text(btn.x+10,btn.y+24,dvItemStats(dvBag[i]).c_str(),F_SMALL,0x07FF,FACE);}
      else text(btn.x+10,btn.y+16,"(empty)",F_SMALL,DIM,FACE);}
    button({212,516,280,64},"Drink potion",F_BTN,FACE,INK,EDGE);
    button({532,516,280,64},"Back",F_BTN,FACE,INK,EDGE);
  }else if(dvScreen==DV_EQUIP){
    dvGoldCenter(36,"FOUND ITEM",1);
    dvPanel(112,104,800,330);
    int slot=dvPending.slot;
    char b[160];
    snprintf(b,sizeof b,"%s slot",DV_SLOT[slot]);dvCenter(124,b,F_INFO,DIM);
    // found vs worn side by side
    text(152,166,"Found:",F_BTN,0xFFE0,BLACK);
    text(152,202,dvPending.name,F_INFO,INK,BLACK);
    text(152,238,dvItemStats(dvPending).c_str(),F_INFO,0x07FF,BLACK);
    text(552,166,"Worn now:",F_BTN,DIM,BLACK);
    text(552,202,dvEquip[slot].has?dvEquip[slot].name:"Nothing worn",F_INFO,INK,BLACK);
    text(552,238,dvItemStats(dvEquip[slot]).c_str(),F_INFO,DIM,BLACK);
    // deltas
    const char* dn[4]={"ATK","DEF","HP","MP"};
    int nv[4]={dvPending.atk,dvPending.def,dvPending.hp,dvPending.mp};
    int ov[4]={dvEquip[slot].has?dvEquip[slot].atk:0,dvEquip[slot].has?dvEquip[slot].def:0,
               dvEquip[slot].has?dvEquip[slot].hp:0,dvEquip[slot].has?dvEquip[slot].mp:0};
    int dx=152;
    for(int i=0;i<4;i++){int d=nv[i]-ov[i];if(!d)continue;
      snprintf(b,sizeof b,"%s %+d",dn[i],d);
      text(dx,292,b,F_BTN,d>0?0x07E0:0xF800,BLACK);dx+=150;}
    if(dx==152)text(152,292,"No stat change",F_INFO,DIM,BLACK);
    snprintf(b,sizeof b,"Now: ATK %d  DEF %d  HP %d/%d  MP %d/%d",dvAtk(),dvDef(),dvHP,dvMaxHP(),dvMP,dvMaxMP());
    dvCenter(348,b,F_INFO,INK);
    dvCenter(388,"Game paused while you choose.",F_INFO,DIM);
    button({92,462,260,72},"Equip",F_BTN,ACCENT,BLACK,EDGE);
    button({382,462,260,72},dvPendingFrom>=0?"Back":"Keep in bag",F_BTN,FACE,INK,EDGE);
    button({672,462,260,72},dvPendingFrom>=0?"Back":"Leave it",F_BTN,FACE,INK,EDGE);
  }else if(dvScreen==DV_MAGIC){
    dvGoldCenter(36,"MAGIC",1);
    char b[96];snprintf(b,sizeof b,"MP %d/%d    Level %d",dvMP,dvMaxMP(),dvLevel);
    dvCenter(104,b,F_INFO,0x07FF);
    // Dimmed = unavailable right now (locked / MP short / Heal at full HP)
    // but still tappable, so the feedback line below explains why.
    button({262,150,500,66},"Heal - 3 MP",F_BTN,FACE,(dvHP>=dvMaxHP()||dvMP<3)?DIM:INK,EDGE);
    button({262,232,500,66},dvLevel<2?"Fireball - level 2":"Fireball - 4 MP",F_BTN,FACE,(dvLevel<2||dvMP<4)?DIM:INK,EDGE);
    button({262,314,500,66},dvLevel<3?"Lightning - level 3":"Lightning - 6 MP",F_BTN,FACE,(dvLevel<3||dvMP<6)?DIM:INK,EDGE);
    button({362,412,300,66},"Back",F_BTN,FACE,INK,EDGE);
    if(dvMenuMsg.length())dvCenter(492,dvMenuMsg,F_INFO,WARN);
    dvCenter(528,"Casting takes a turn - monsters move after.",F_INFO,DIM);
  }else if(dvScreen==DV_SLOTS){
    dvGoldCenter(36,dvSlotMode?"LOAD GAME":"SAVE GAME",1);
    if(!dvSD())dvCenter(130,"No SD card - saves are off",F_INFO,WARN);
    for(int i=0;i<3;i++){Btn btn={212,150+i*96,600,80};
      button(btn,"",F_BTN,FACE,INK,EDGE);
      char b[96];snprintf(b,sizeof b,"Slot %d",i+1);
      text(btn.x+24,btn.y+10,b,F_BTN,INK,FACE);
      text(btn.x+24,btn.y+44,dvSlotInfo(i).c_str(),F_INFO,DIM,FACE);}
    button({362,452,300,66},"Back",F_BTN,FACE,INK,EDGE);
  }
}
static void dvDrawPlayExtras(){
  // right-hand stats + combat log (under the pad)
  char b[96];
  snprintf(b,sizeof b,"Lvl %d  XP %d/%d",dvLevel,dvXP,dvXPNext());
  p4lcd::text(748,392,b,F_INFO,INK,BG);
  snprintf(b,sizeof b,"ATK %d  DEF %d  MP %d/%d",dvAtk(),dvDef(),dvMP,dvMaxMP());
  p4lcd::text(748,420,b,F_INFO,0x07FF,BG);
  snprintf(b,sizeof b,"%s  fuel %d  T%d L%d P%d",
    dvLightKind==2?"Lantern":dvLightKind==1?"Torch":"Darkness!",
    dvFuel,dvTorches,dvLanterns,dvPotions);
  p4lcd::text(748,448,b,F_INFO,dvLightKind?WARN:0xF800,BG);
  // last two log lines: your hit stays visible after the monster answers
  if(dvLog[1].length())p4lcd::text(24,468,dvLog[1].c_str(),F_SMALL,DIM,BG,1,700);
  if(dvLog[0].length())p4lcd::text(24,486,dvLog[0].c_str(),F_INFO,WARN,BG,1,700);
}
static void drawPad();
static void drawNewGame() {
  using namespace p4lcd;
  switch (gKind) {
    case GAME_MAZE: {
      fill(MZ_X,MZ_Y,MZ_W*MZ_C,MZ_H*MZ_C,BLACK,false);   // pure black maze (3.6.75)
      for (int y=0;y<MZ_H;y++) for (int x=0;x<MZ_W;x++) {
        int px=MZ_X+x*MZ_C, py=MZ_Y+y*MZ_C;
        if (MZ_MAP[y][x]=='#') roundRect(px+1,py+1,MZ_C-2,MZ_C-2,5,0x001F);
        else if (mzPel[y*MZ_W+x]==1) discAA(px+14,py+14,3,INK);
        else if (mzPel[y*MZ_W+x]==2) discAA(px+14,py+14,7,0xFFE0);
      }
      { float fr=mzStepMs?(float)(mzStepMs-(int)(mzStepAt-millis()))/mzStepMs:1;
        if(fr<0)fr=0; if(fr>1)fr=1; if(gOver)fr=1;
        auto lerpCell=[&](int a,int b){ if(abs(b-a)>1)return (float)b; return a+(b-a)*fr; };
        float fx=MZ_X+lerpCell(mzPPX,mzPX)*MZ_C+14, fy=MZ_Y+lerpCell(mzPPY,mzPY)*MZ_C+14;
        static const int MDX[4]={0,-1,1,0},MDY[4]={-1,0,0,1};
        float mouth=4+5*fabsf(sinf(millis()*0.012f));
        // Plain yellow only (3.6.75): hard-edged sector, no AA rim to tint
        // blue against the maze and r11 leaves a black gap to the blue
        // walls (Wayne 2026-12-22: blue circle around him). Mouth half-
        // angle matches the 3.6.74 wedge (half-height mouth*1.08 at 14px).
        float mh=mouth*1.08f;
        discWedge(fx,fy,11,MDX[mzDir],MDY[mzDir],14.0f/sqrtf(196.0f+mh*mh),0xFFE0);
        const uint16_t GC[4]={0xF800,0xF81F,0x07FF,0xFD20};
        for(int i=0;i<4;i++){float px=MZ_X+lerpCell(mzPGX[i],mzGX[i])*MZ_C,py=MZ_Y+lerpCell(mzPGY[i],mzGY[i])*MZ_C;
          roundRect(px+3,py+3,22,22,9,mzFright?0x001F:GC[i]);
          discAA(px+10,py+12,3,0xFFFF);discAA(px+18,py+12,3,0xFFFF);} }
      drawPad(); text(748,420,"Hold+drag to steer.",F_INFO,DIM,0x0841);
      text(748,452,"Power pellet = hunt!",F_INFO,DIM,0x0841); break; }
    case GAME_ASTEROIDS: {
      for(auto&r:asRock)if(r.on){   // jagged rock polygon (3.6.76, was double circles - Wayne)
        float px[11],py[11];
        for(int k=0;k<11;k++){uint32_t hh=(uint32_t)(r.seed*2654435761u^(k*40503u));
          float rr=r.r*(0.62f+(hh%45)/100.0f);float a=r.rot+k*0.5712f;
          px[k]=r.x+cosf(a)*rr;py[k]=r.y+sinf(a)*rr;}
        for(int k=0;k<11;k++)lineAA(px[k],py[k],px[(k+1)%11],py[(k+1)%11],INK,3);
        discAA(r.x-r.r/4,r.y-r.r/5,3,DIM);discAA(r.x+r.r/3,r.y+r.r/4,2.5f,DIM);}
      for(auto&s:asShot)if(s.on)discAA(s.x,s.y,3,0xFFE0);
      if(millis()%400<300||(int32_t)(millis()-asInvuln)>0){
        float c=cosf(asAng),sn=sinf(asAng);
        lineAA(asX+c*22,asY+sn*22,asX-sn*13-c*14,asY+c*13-sn*14,ACCENT,4);
        lineAA(asX+c*22,asY+sn*22,asX+sn*13-c*14,asY-c*13-sn*14,ACCENT,4);
        lineAA(asX-sn*13-c*14,asY+c*13-sn*14,asX+sn*13-c*14,asY-c*13-sn*14,ACCENT,4);}
      drawPad(); text(748,420,"Pad: turn/thrust",F_INFO,DIM,0x0841);
      text(748,452,"Fire button shoots",F_INFO,DIM,0x0841); break; }
    case GAME_DELVE: {
      int camX=dvX-DV_VW/2; if(camX<0)camX=0; if(camX>DV_W-DV_VW)camX=DV_W-DV_VW;
      int camY=dvY-DV_VH/2; if(camY<0)camY=0; if(camY>DV_H-DV_VH)camY=DV_H-DV_VH;
      for(int vy=0;vy<DV_VH;vy++)for(int vx=0;vx<DV_VW;vx++){
        int x=camX+vx,y=camY+vy;
        int px=DV_X+vx*DV_T,py=DV_Y+vy*DV_T;
        bool vis=dvVisible(x,y);
        if(!vis&&!dvSeen[y*DV_W+x]){fill(px,py,DV_T,DV_T,BLACK,false);continue;}
        dvTile(px,py,dvMap[y][x],!vis,x,y);
        int mi=y*DV_W+x;
        if(vis&&dvMon[mi]){dvMonster(px,py,dvMon[mi]);
          int mh=dvMonMaxHP(dvMon[mi]);fill(px+5,py+2,40,6,BLACK,false);
          fill(px+6,py+3,38*max(0,(int)dvMonHP[mi])/max(1,mh),4,0xF800,false);}
      }
      {int px=DV_X+(dvX-camX)*DV_T,py=DV_Y+(dvY-camY)*DV_T;   // hooded delver
       // No light-glow disc (3.6.81): the r24 dark disc filled the tile and
       // its AA rim read as a blue dotted halo around the avatar in Wayne's
       // 2026-12-22 photo. Clean sprite only: cloak, belt, hood, face, eyes.
       roundRect(px+11,py+28,28,20,7,0x001F);              // cloak
       fill(px+11,py+38,28,4,0x8B45,false);                // belt
       discAA(px+25,py+40,3,0xFFE0);                       // buckle
       discAA(px+25,py+17,13,0x07FF);                      // hood
       discAA(px+25,py+19,9,0xFDC0);                       // face
       discAA(px+21,py+18,1.8f,BLACK);discAA(px+29,py+18,1.8f,BLACK);}
      drawPad(); dvDrawPlayExtras();
      break; }
    case GAME_INVADERS: {
      const uint16_t AC[5]={0xF800,0xFD20,0xFFE0,0x07E0,0x07FF};
      for(int r=0;r<5;r++)for(int c=0;c<10;c++)if(ivAlien[r][c]){
        int x=ivX+c*58,y=ivY+r*44;
        roundRect(x-20,y-14,40,28,7,AC[r]);discAA(x-9,y-2,4,BLACK);discAA(x+9,y-2,4,BLACK);}
      for(auto&s:ivShot)if(s.on)fill(s.x-2,s.y-10,5,16,0xFFE0,false);
      for(auto&b:ivBomb)if(b.on)discAA(b.x,b.y,5,0xF800);
      roundRect(ivPX-34,462,68,18,6,ACCENT);fill(ivPX-4,442,9,22,ACCENT,false);
      drawPad(); text(748,452,"Fire button shoots",F_INFO,DIM,0x0841); break; }
    case GAME_PONG: {
      fill(378,64,4,436,EDGE,false);
      roundRect(44,pgPY-52,14,104,6,ACCENT);roundRect(706,pgAY-52,14,104,6,0xF800);
      discAA(pgBX,pgBY,11,0xFFFF);
      char b[32];snprintf(b,sizeof b,"%d : %d",pgPS,pgAS);
      text(330,76,b,F_TITLE,INK,0x0841);
      drawPad(); text(748,420,"Pad up/down or",F_INFO,DIM,0x0841);
      text(748,452,"hold finger to move",F_INFO,DIM,0x0841); break; }
    case GAME_SIMON: {
      const uint16_t DIMC[4]={0x0320,0x6000,0x6320,0x0010};    // resting pads: dim
      const uint16_t LITC[4]={0x07E0,0xF800,0xFFE0,0x04FF};    // lit pad: full bright
      for(int i=0;i<4;i++){int x=170+(i%2)*230,y=84+(i/2)*200;
        if(smLit==i){roundRect(x-6,y-6,222,192,28,0xFFFF);roundRect(x,y,210,180,24,LITC[i]);}
        else roundRect(x,y,210,180,24,DIMC[i]);}
      char b[96];
      if(spkMuted())snprintf(b,sizeof b,"Round %d   Speaker is OFF - tap Unmute",smLen);
      else snprintf(b,sizeof b,"Round %d   %s",smLen,smInput?"Your turn":"Watch...");
      text(170,478,b,F_INFO,spkMuted()?WARN:INK,0x0841);
      break; }
    case GAME_TETRIS: {
      const uint16_t TC[8]={PLATE,0x07FF,0x001F,0xFD20,0xFFE0,0x07E0,0xF81F,0xF800};
      for(int y=0;y<20;y++)for(int x=0;x<10;x++)
        roundRect(190+x*28,64+y*21,26,19,3,TC[tbWell[y][x]]);
      if(!gOver)for(int y=0;y<4;y++)for(int x=0;x<4;x++)if(tbCell(tbKind,tbRot,x,y)){
        int wy=tbY+y;if(wy>=0)roundRect(190+(tbX+x)*28,64+wy*21,26,19,3,TC[tbKind+1]);}
      text(500,90,"Next",F_INFO,DIM,0x0841);
      for(int y=0;y<4;y++)for(int x=0;x<4;x++)if(TB_SHAPE[tbNext][y][x])
        roundRect(500+x*28,120+y*21,26,19,3,TC[tbNext+1]);
      drawPad(); text(748,420,"Up rotates,",F_INFO,DIM,0x0841);
      text(748,452,"Drop button slams",F_INFO,DIM,0x0841); break; }
    case GAME_FROGGER: {
      for(int y=0;y<12;y++){uint16_t bg=y==0?0x07E0:y<5?0x001F:y==5?0x2945:y<10?0x2104:0x2945;
        fill(60,64+y*36,520,34,bg,false);
        if(y>=1&&y<=9)for(int x=0;x<13;x++)if(y<5?!fgDanger(x,y):fgDanger(x,y)){  // log present / vehicle present
          int px=60+x*40;
          if(y<5)roundRect(px+2,64+y*36+6,36,22,8,0x8B45);
          else roundRect(px+2,64+y*36+5,36,24,6,y%2?0xF800:0xFD20);}}
      discAA(60+fgX*40+20,64+fgY*36+17,15,0x07E0);
      discAA(60+fgX*40+13,64+fgY*36+11,4,BLACK);discAA(60+fgX*40+27,64+fgY*36+11,4,BLACK);
      drawPad(); break; }
    case GAME_PIGHOP: {
      using namespace p4lcd;
      auto hash=[&](int x,int y){return (uint32_t)(x*2654435761u^y*40503u^(x<<7));};
      // detailed tiles, row by row
      for(int r=0;r<PH_ROWS;r++){
        int y=PH_Y+r*PH_RH;
        for(int c=0;c<PH_COLS;c++){
          int x=PH_X+c*PH_CW;uint32_t h=hash(c,r);
          if(r>=6&&r<=9){   // asphalt: speckle, cracks, lane dashes
            fill(x,y,PH_CW,PH_RH,(c+r)%2?0x2104:0x18C3,false);
            fill(x+6+(h%40),y+6+((h>>4)%26),3,2,0x39E7,false);
            fill(x+10+((h>>8)%36),y+24+((h>>12)%10),4,2,0x1082,false);
            if(h%5==0)lineAA(x+8,y+30,x+22,y+20,0x1082,2);
          }else if(r>=1&&r<=4){   // river: blue bands, waves, sparkle
            fill(x,y,PH_CW,PH_RH,(c+r)%2?0x033F:0x025F,false);
            int wob=(int)(millis()/90+c*7+r*13)%18;
            lineAA(x+6,y+10+((h>>3)%8),x+20,y+7+((h>>3)%8),0x4D9F,2.5f);
            lineAA(x+28,y+26+((h>>6)%8),x+44,y+23+((h>>6)%8),0x2C7F,2.5f);
            if((h+wob)%7==0)fill(x+12+(h%30),y+16,5,2,0xBFFF,false);
            if(h%11==0){discAA(x+40,y+30,7,0x2FE8);discAA(x+43,y+28,2,0xF81F);} // lily
          }else if(r==0){   // sty: mud + straw
            fill(x,y,PH_CW,PH_RH,(c%2)?0x5A20:0x4A00,false);
            lineAA(x+6,y+28,x+24,y+24,0xFFE0,2);lineAA(x+26,y+32,x+46,y+28,0xFD20,2);
            if(h%3==0)discAA(x+14+(h%26),y+14,5,0x39A0);
          }else{   // grass (start + REST break): blades, flowers, clover
            uint16_t g=r==5?((c%2)?0x3FE8:0x2FE8):((c+r)%2?0x2D65:0x2544);
            fill(x,y,PH_CW,PH_RH,g,false);
            for(int b=0;b<4;b++){int bx=x+6+((h>>(b*4))%42);
              lineAA(bx,y+34,bx-3,y+24,0x07E0,2);}
            if(h%6==0){discAA(x+14+(h%26),y+12,3,0xFFFF);discAA(x+14+(h%26),y+12,1.6f,0xFFE0);}
            if(h%8==0)discAA(x+36,y+18,3,0xF81F);
          }
        }
        // row furniture over the tiles
        if(r>=6&&r<=9){   // edge lines + scrolling centre dashes
          fill(PH_X,y,PH_COLS*PH_CW,2,0xC618,false);
          int off=(int)(millis()/40)%72;
          for(int x=PH_X-72+off;x<PH_X+PH_COLS*PH_CW;x+=72)
            fill(x,y+PH_RH-3,38,3,r==7||r==8?0xFFE0:0xFFFF,false);
        }
        if(r==5){   // REST break: fence, hay bales, picnic blanket, sign, trees
          for(int x=PH_X+8;x<PH_X+PH_COLS*PH_CW;x+=54){
            fill(x,y+2,5,13,0x8B45,false);fill(x,y+34-11,5,13,0x8B45,false);}
          fill(PH_X,y+6,PH_COLS*PH_CW,3,0xA568,false);
          fill(PH_X,y+PH_RH-9,PH_COLS*PH_CW,3,0xA568,false);
          discAA(PH_X+92,y+20,13,0xFFE0);ringAA(PH_X+92,y+20,8,0xFD20,2.5f);ringAA(PH_X+92,y+20,4,0xFD20,2);
          discAA(PH_X+612,y+20,13,0xFFE0);ringAA(PH_X+612,y+20,8,0xFD20,2.5f);
          for(int j=0;j<3;j++)for(int i=0;i<5;i++)
            fill(PH_X+300+i*11,y+8+j*9,11,9,(i+j)%2?0xF800:0xFFFF,false); // blanket
          roundRect(PH_X+448,y+7,74,25,5,0x8B45);
          text(PH_X+458,y+11,"REST",F_BTN,0xFFFF,0x8B45);
          discAA(PH_X+24,y+18,17,0x05A0);discAA(PH_X+678,y+18,17,0x05A0);
          discAA(PH_X+18,y+12,10,0x07E0);discAA(PH_X+684,y+12,10,0x07E0);
        }
        if(r==0){   // barn roof + pen fences + troughs + pigs home
          fill(PH_X,y,PH_COLS*PH_CW,9,0xF800,false);
          for(int x=PH_X;x<PH_X+PH_COLS*PH_CW;x+=26)fill(x,y,3,9,0xA000,false);
          for(int i=0;i<5;i++){int cx=phPenCX(i);
            fill(cx-66,y+10,5,29,0x8B45,false);fill(cx+61,y+10,5,29,0x8B45,false);
            fill(cx-66,y+16,132,4,0xA568,false);fill(cx-66,y+28,132,4,0xA568,false);
            roundRect(cx-24,y+29,48,8,3,0x39E7);fill(cx-20,y+31,40,3,0x4D9F,false);
            if(phHomeMask&(1<<i)){   // pig settled in the pen
              discAA(cx,y+22,13,0xFDB8);discAA(cx-10,y+12,5,0xF81F);discAA(cx+10,y+12,5,0xF81F);
              roundRect(cx-7,y+20,14,9,4,0xF81F);
              discAA(cx-3,y+24,1.8f,BLACK);discAA(cx+3,y+24,1.8f,BLACK);
              discAA(cx-6,y+18,2,BLACK);discAA(cx+6,y+18,2,BLACK);}
          }
        }
        if(r==10){   // start pasture fence + mud puddle
          for(int x=PH_X+8;x<PH_X+PH_COLS*PH_CW;x+=54)fill(x,y+2,5,12,0x8B45,false);
          fill(PH_X,y+6,PH_COLS*PH_CW,3,0xA568,false);
          discAA(PH_X+140,y+26,16,0x5A20);discAA(PH_X+560,y+24,13,0x5A20);
        }
      }
      // river platforms: logs with bark + end rings, turtle rafts
      for(int r=1;r<=4;r++){PhLane L=phLane(r);float xs[6];int n=phLaneObjs(r,xs,6);
        int y=PH_Y+r*PH_RH;
        for(int i=0;i<n;i++){float x=xs[i];
          if(L.kind==0){roundRect(x,y+7,L.len,25,12,0x8B45);
            lineAA(x+14,y+14,x+L.len-14,y+14,0x5A20,3);
            lineAA(x+20,y+25,x+L.len-20,y+25,0xA568,3);
            discAA(x+13,y+19,9,0xC69A);ringAA(x+13,y+19,5,0x8B45,2);
            discAA(x+L.len-13,y+19,9,0xC69A);ringAA(x+L.len-13,y+19,5,0x8B45,2);
            if(i%2)discAA(x+L.len/2,y+10,5,0x2FE8);}   // moss
          else for(int t=0;t<3;t++){float tx=x+20+t*40;   // turtles
            discAA(tx,y+20,17,0x1C64);discAA(tx,y+20,12,0x2FE8);
            lineAA(tx-12,y+20,tx+12,y+20,0x1C64,2.5f);lineAA(tx,y+9,tx,y+31,0x1C64,2.5f);
            discAA(tx+(L.dir>0?19:-19),y+18,6,0x7FE8);
            discAA(tx+(L.dir>0?21:-21),y+16,1.8f,BLACK);
            discAA(tx-13,y+33,4,0x7FE8);discAA(tx+13,y+33,4,0x7FE8);}
        }}
      // road vehicles: car / truck / tractor / bus, facing travel
      static const uint16_t VC[4]={0xF800,0x07FF,0xFD20,0xFFE0};
      for(int r=6;r<=9;r++){PhLane L=phLane(r);float xs[6];int n=phLaneObjs(r,xs,6);
        int y=PH_Y+r*PH_RH;uint16_t col=VC[(r-6)%4];
        for(int i=0;i<n;i++){float x=xs[i];int f=L.dir;float fx=f>0?x+L.len:x;
          if(L.kind==0){   // car
            roundRect(x,y+12,L.len,17,7,col);
            roundRect(x+20,y+4,L.len-42,13,6,col);
            fill(x+26,y+7,18,8,0xBFFF,false);fill(x+50,y+7,18,8,0xBFFF,false);
            discAA(x+20,y+29,8,BLACK);discAA(x+L.len-20,y+29,8,BLACK);
            discAA(x+20,y+29,3.5f,0xC618);discAA(x+L.len-20,y+29,3.5f,0xC618);
            discAA(fx-(f>0?3:-3),y+18,3.5f,0xFFE0);
          }else if(L.kind==1){   // truck: cargo box + cab
            float bx=f>0?x:x+44;
            roundRect(bx,y+4,104,26,4,0xE7DF);
            for(int s=0;s<4;s++)fill(bx+10+s*26,y+4,3,26,0xC618,false);
            float cx2=f>0?x+106:x;
            roundRect(cx2,y+10,44,20,6,col);fill(cx2+(f>0?24:6),y+13,14,9,0xBFFF,false);
            discAA(x+24,y+31,8,BLACK);discAA(x+L.len-24,y+31,8,BLACK);
            discAA(x+24,y+31,3.5f,0xC618);discAA(x+L.len-24,y+31,3.5f,0xC618);
            discAA(fx-(f>0?3:-3),y+22,3.5f,0xFFE0);
          }else if(L.kind==2){   // tractor: big rear wheel, cab, exhaust
            float bx=f>0?x+8:x+L.len-52;
            roundRect(bx,y+14,44,14,5,0x07E0);
            roundRect(bx+(f>0?4:16),y+2,24,15,4,0x07E0);
            fill(bx+(f>0?8:20),y+5,14,9,0xBFFF,false);
            discAA(x+(f>0?18:L.len-18),y+27,12,BLACK);discAA(x+(f>0?18:L.len-18),y+27,5,0xFFE0);
            discAA(x+(f>0?L.len-14:14),y+31,7,BLACK);discAA(x+(f>0?L.len-14:14),y+31,3,0xFFE0);
            lineAA(bx+(f>0?40:4),y+14,bx+(f>0?40:4),y+2,0x2945,4);
          }else{   // bus: window row, stripe, wheels
            roundRect(x,y+5,L.len,25,8,col);
            for(int w=0;w<6;w++)fill(x+10+w*23,y+10,17,10,0xBFFF,false);
            fill(x+4,y+23,L.len-8,4,0xFFFF,false);
            discAA(x+26,y+31,8,BLACK);discAA(x+L.len-26,y+31,8,BLACK);
            discAA(x+26,y+31,3.5f,0xC618);discAA(x+L.len-26,y+31,3.5f,0xC618);
            discAA(fx-(f>0?3:-3),y+20,3.5f,0xFFE0);
          }
        }}
      // hawks (air predators)
      for(auto&h:phHawk)if(h.on){
        int f=h.vx>0?1:-1;float flap=sinf(millis()*0.03f)*14;
        triAA(h.x,h.y,h.x-34*f,h.y-20-flap,h.x-8*f,h.y+2,0x8B45);
        triAA(h.x,h.y,h.x-30*f,h.y+18+flap*0.6f,h.x-6*f,h.y+4,0x6B2A);
        discAA(h.x,h.y,13,0xA568);discAA(h.x+12*f,h.y-3,8,0xE7DF);
        triAA(h.x+18*f,h.y-5,h.x+30*f,h.y-1,h.x+18*f,h.y+3,0xFD20);   // beak
        discAA(h.x+14*f,h.y-5,2.4f,BLACK);
        lineAA(h.x-12*f,h.y+2,h.x-30*f,h.y+8,0x8B45,6);   // tail
        lineAA(h.x+2,h.y+11,h.x+2,h.y+19,0xFD20,3);       // talons
        lineAA(h.x+8*f,h.y+11,h.x+10*f,h.y+19,0xFD20,3);
      }
      // the flying pig: shadow, flapping wings, body, ears, snout, curly tail
      {float cy=phPigY();int f=phFace;
       float shY=phFlying?phFlyFromY+(phFlyToY-phFlyFromY)*phFlyT:cy;
       discAA(phPX,shY+15,phFlying?13:17,0x2945);
       float flap=phFlying?sinf(millis()*0.045f)*13:0;
       if(phFlying){   // white feather wings
         triAA(phPX-4,cy-8,phPX-46,cy-26-flap,phPX-10,cy+4,0xFFFF);
         triAA(phPX-6,cy-4,phPX-40,cy-12-flap,phPX-12,cy+6,0xE7DF);
         triAA(phPX+2,cy-10,phPX+38,cy-32-flap,phPX+14,cy+2,0xFFFF);
         triAA(phPX+4,cy-6,phPX+34,cy-16-flap,phPX+12,cy+4,0xE7DF);
         lineAA(phPX-10,cy-12,phPX-34,cy-24-flap,0xC618,2.5f);
         lineAA(phPX+8,cy-14,phPX+28,cy-27-flap,0xC618,2.5f);
       }else{   // folded wings
         triAA(phPX-6,cy-10,phPX-24,cy-20,phPX-14,cy+2,0xE7DF);
       }
       ringAA(phPX-24*f,cy-4,5,0xF81F,2.5f);   // curly tail
       roundRect(phPX-23,cy-13,42,26,13,0xFDB8);   // body
       discAA(phPX-12,cy+4,10,0xF8A8);
       fill(phPX-16,cy+11,7,9,0xF81F,false);fill(phPX+8,cy+11,7,9,0xF81F,false); // legs
       discAA(phPX+17*f,cy-6,14,0xFDB8);   // head
       triAA(phPX+8*f,cy-17,phPX+14*f,cy-27,phPX+19*f,cy-15,0xF81F);   // ear
       triAA(phPX+20*f,cy-16,phPX+27*f,cy-25,phPX+29*f,cy-13,0xF8A8);
       roundRect(phPX+(f>0?24:-38),cy-8,14,11,5,0xF81F);   // snout
       discAA(phPX+29*f,cy-3,2,BLACK);discAA(phPX+34*f,cy-3,2,BLACK);   // nostrils
       discAA(phPX+18*f,cy-10,2.8f,BLACK);discAA(phPX+19*f,cy-11,1.1f,0xFFFF); // eye
       discAA(phPX+12*f,cy-1,4,0xF8A8);   // cheek
      }
      drawPad();
      text(748,404,phFlying?"Steer! Hawk!":"Fly skips 3 rows",F_INFO,phFlying?WARN:DIM,0x0841);
      text(748,434,"Rest row is safe",F_INFO,DIM,0x0841);
      text(748,464,"2 flights / level",F_INFO,DIM,0x0841);
      break; }
    case GAME_TRUCK: {
      // grass shoulders + road
      fill(0, 64, TK_ROAD_X, 436, 0x2544, false);
      fill(TK_ROAD_X + TK_ROAD_W, 64, 740 - TK_ROAD_X - TK_ROAD_W, 436, 0x2544, false);
      for (int i = 0; i < 26; i++) {   // deterministic grass speckle, scrolling
        int gx = (i * 97) % 130 + 8, gy = 64 + ((i * 173 + (int)tkScroll) % 436);
        discAA(gx, gy, 4, 0x2FE8);
        discAA(646 + (i * 61) % 82, 64 + ((i * 211 + (int)tkScroll) % 436), 4, 0x2FE8);
      }
      fill(TK_ROAD_X, 64, TK_ROAD_W, 436, 0x2104, false);
      fill(TK_ROAD_X, 64, 6, 436, 0xFFE0, false);
      fill(TK_ROAD_X + TK_ROAD_W - 6, 64, 6, 436, 0xFFE0, false);
      int dashOff = (int)tkScroll % 72;
      for (int l = 1; l < TK_LANES; l++)
        for (int y = 64 - 72 + dashOff; y < 500; y += 72)
          fill(TK_ROAD_X + l * TK_LANE_W - 3, y, 6, 40, 0xE7DF, false);
      for (auto& d : tkDrops) if (d.on) {          // oil / smoke behind us
        if (d.smoke) { for (int i = 0; i < 5; i++)
            discAA(d.x + ((i * 37) % 61) - 30, d.y + ((i * 23) % 41) - 20,
                   d.r * (0.45f + i * 0.1f), i % 2 ? 0x8C71 : 0xC618); }
        else { discAA(d.x, d.y, d.r, 0x1082); discAA(d.x - 12, d.y - 8, 12, 0x2945);
               discAA(d.x + 14, d.y + 10, 9, 0x001F); } }
      // traffic (top-down, facing up like us)
      for (auto& c : tkCars) {
        if (!c.on) continue;
        if (c.kind) {   // box truck
          roundRect(c.x - 30, c.y - 62, 60, 92, 6, 0xE7DF);
          for (int s = 0; s < 3; s++) fill(c.x - 30, c.y - 40 + s * 30, 60, 3, 0xC618, false);
          roundRect(c.x - 28, c.y + 32, 56, 30, 8, c.col);
          fill(c.x - 20, c.y + 36, 40, 12, 0xBFFF, false);
        } else {        // car
          roundRect(c.x - 26, c.y - 42, 52, 84, 14, c.col);
          roundRect(c.x - 20, c.y - 18, 40, 34, 8, 0xBFFF);
          fill(c.x - 20, c.y + 22, 40, 10, 0x2945, false);
        }
        if (c.kind == 2) { fill(c.x - 26, c.y - 6, 52, 10, 0xF800, false);
          text(c.x - 14, c.y + 14, "BAD", F_SMALL, 0xFFE0, c.col); }
        if (c.spin > 0) ringAA(c.x, c.y, 52, 0xFFE0, 3);
        discAA(c.x - 18, c.y - (c.kind == 1 ? 66 : 46), 4, 0xF800);   // tail lights
        discAA(c.x + 18, c.y - (c.kind == 1 ? 66 : 46), 4, 0xF800);
      }
      // our semi: trailer behind (below), cab ahead (above)
      { bool ghost = millis() < tkGhostUntil && (millis() / 180) % 2;
        uint16_t cab = ghost ? 0x8C71 : 0xF800, box = ghost ? 0xC618 : 0xE7DF;
        roundRect(tkX - 32, TK_Y - 6, 64, 84, 7, box);                    // trailer
        for (int s = 0; s < 3; s++) fill(tkX - 32, TK_Y + 14 + s * 24, 64, 3, 0xC618, false);
        text(tkX - textW("AC9HP", F_SMALL) / 2, TK_Y + 34, "AC9HP", F_SMALL, 0x001F, box);
        fill(tkX - 26, TK_Y - 16, 52, 12, 0x2945, false);                 // fifth wheel gap
        roundRect(tkX - 30, TK_Y - 78, 60, 62, 12, cab);                  // cab
        fill(tkX - 22, TK_Y - 70, 44, 18, 0xBFFF, false);                 // windshield
        fill(tkX - 22, TK_Y - 38, 44, 8, 0x2945, false);
        discAA(tkX - 20, TK_Y - 82, 5, 0xFFE0); discAA(tkX + 20, TK_Y - 82, 5, 0xFFE0);  // headlights
        for (int wy = 0; wy < 3; wy++) {                                 // wheels
          fill(tkX - 38, TK_Y - 66 + wy * 62, 8, 22, BLACK, false);
          fill(tkX + 30, TK_Y - 66 + wy * 62, 8, 22, BLACK, false);
        } }
      for (auto& sh : tkShots) if (sh.on) {         // bullets / missiles
        if (sh.msl) { triAA(sh.x, sh.y - 18, sh.x - 7, sh.y + 8, sh.x + 7, sh.y + 8, 0xE7DF);
          discAA(sh.x, sh.y + 14, 6, 0xFD20); discAA(sh.x, sh.y + 24, 4, 0xF800); }
        else fill(sh.x - 2, sh.y - 12, 4, 16, 0xFFE0, false); }
      for (auto& b2 : tkBooms) if (b2.on) {
        ringAA(b2.x, b2.y, b2.r, 0xFD20, 5);
        discAA(b2.x, b2.y, b2.r * 0.45f, 0xFFE0); }
      drawPad();
      p4lcd::button({748, 384, 252, 32}, "SAVE HAUL", F_BTN, FACE, INK, EDGE);
      { char w[32];
        snprintf(w, sizeof w, "MSL x%d", tkMslAmmo);
        p4lcd::button({748, 420, 120, 40}, "FIRE", F_BTN, 0xF800, 0xFFFF, EDGE);
        p4lcd::button({876, 420, 124, 40}, w, F_BTN, FACE, INK, EDGE);
        snprintf(w, sizeof w, "OIL x%d", tkOilAmmo);
        p4lcd::button({748, 466, 120, 40}, w, F_BTN, FACE, INK, EDGE);
        snprintf(w, sizeof w, "SMK x%d", tkSmokeAmmo);
        p4lcd::button({876, 466, 124, 40}, w, F_BTN, FACE, INK, EDGE); }
      break; }
    case GAME_MISSILE: {
      for(int i=0;i<6;i++)if(mcCity[i]){int x=70+i*110;
        roundRect(x,462,54,26,4,0x07FF);fill(x+8,448,12,16,0x07FF,false);fill(x+30,442,12,22,0x07FF,false);}
      roundRect(348,470,64,20,6,ACCENT);
      for(auto&m:mcMsl)if(m.on)lineAA(m.x,m.y,m.x-(m.tx-m.x)*0.08f,m.y-(m.ty-m.y)*0.08f,m.foe?0xF800:0xFFE0,3);
      for(auto&b:mcBoom)if(b.on)ringAA(b.x,b.y,b.r,0xFD20,4);
      text(748,420,"Tap sky to launch",F_INFO,DIM,0x0841);
      text(748,452,"intercept there",F_INFO,DIM,0x0841); break; }
    case GAME_BLACKJACK: {
      auto card=[&](int x,int y,int v,bool down){
        roundRect(x,y,84,118,10,down?0x001F:0xFFFF);
        if(!down){int r=v%13+1;char b[4];
          snprintf(b,sizeof b,"%s",r==1?"A":r==11?"J":r==12?"Q":r==13?"K":"");
          if(r>1&&r<11)snprintf(b,sizeof b,"%d",r);
          text(x+10,y+10,b,F_TITLE,(v/13)%2?0xF800:BLACK,0xFFFF);
          text(x+34,y+52,v/13==0?"S":v/13==1?"H":v/13==2?"D":"C",F_TITLE,(v/13)%2?0xF800:BLACK,0xFFFF);}};
      text(60,80,"Dealer",F_INFO,DIM,0x0841);
      for(int i=0;i<bjND;i++)card(60+i*96,112,bjD[i],i==1&&!bjStand);
      text(60,262,"You",F_INFO,DIM,0x0841);
      for(int i=0;i<bjNP;i++)card(60+i*96,294,bjP[i],false);
      char b[64];snprintf(b,sizeof b,"You %d   Chips %d",bjVal(bjP,bjNP),bjChips);
      text(620,140,b,F_INFO,INK,0x0841);
      if(bjStand){snprintf(b,sizeof b,"Dealer %d",bjVal(bjD,bjND));text(620,180,b,F_INFO,INK,0x0841);}
      break; }
    case GAME_LANDER: {
      fill(24,470,716,30,0x2945,false);
      fill(430,462,130,10,ACCENT,false);text(462,478,"PAD",F_INFO,BLACK,0x2945);
      discAA(120,120,26,0xC618);discAA(640,100,18,0xC618);
      roundRect(llX-16,llY-14,32,26,6,0xFFE0);
      lineAA(llX-14,llY+12,llX-22,llY+28,INK,4);lineAA(llX+14,llY+12,llX+22,llY+28,INK,4);
      char b[80];snprintf(b,sizeof b,"Fuel %d  V %.1f  H %.1f",llFuel,llVY*10,llVX*10);
      text(60,80,b,F_INFO,llFuel<25?WARN:INK,0x0841);
      drawPad(); text(748,420,"Pad: thrust",F_INFO,DIM,0x0841);
      text(748,452,"Land slow on pad",F_INFO,DIM,0x0841); break; }
    case GAME_LIGHTS: {
      for(int i=0;i<25;i++){int x=210+(i%5)*88,y=74+(i/5)*84;
        roundRect(x,y,78,74,12,loCell[i]?0xFFE0:FACE);}
      char b[48];snprintf(b,sizeof b,"Moves %d",loMoves);text(760,140,b,F_INFO,INK,0x0841);
      text(748,190,"Turn every",F_INFO,DIM,0x0841);text(748,222,"light out.",F_INFO,DIM,0x0841);
      break; }
    case GAME_CONNECT4: {
      roundRect(120,70,560,420,18,0x001F);
      for(int y=0;y<6;y++)for(int x=0;x<7;x++){
        uint16_t c=c4Cell[y*7+x]==1?0xF800:c4Cell[y*7+x]==2?0xFFE0:0x0841;
        discAA(160+x*80,105+y*68,29,c);}
      text(748,140,"Tap a column.",F_INFO,DIM,0x0841);
      text(748,180,"You are red.",F_INFO,DIM,0x0841); break; }
    case GAME_WHACK: {
      for(int i=0;i<12;i++){int x=90+(i%4)*160,y=84+(i/4)*138;
        roundRect(x,y,140,118,18,FACE);discAA(x+70,y+82,34,BLACK);
        if(i==whAt&&!gOver){   // proper pig: ears, snout+nostrils, cheeks (3.6.76)
          triAA(x+38,y+34,x+46,y+14,x+58,y+30,0xF81F);
          triAA(x+102,y+34,x+94,y+14,x+82,y+30,0xF81F);
          triAA(x+43,y+30,x+47,y+20,x+54,y+29,0xF8A8);
          triAA(x+97,y+30,x+93,y+20,x+86,y+29,0xF8A8);
          discAA(x+70,y+58,34,0xFDB8);
          discAA(x+44,y+64,8,0xF8A8);discAA(x+96,y+64,8,0xF8A8);   // cheeks
          discAA(x+56,y+48,5,BLACK);discAA(x+84,y+48,5,BLACK);
          discAA(x+58,y+46,1.8f,0xFFFF);discAA(x+86,y+46,1.8f,0xFFFF);
          roundRect(x+52,y+58,36,22,11,0xF81F);   // snout
          discAA(x+62,y+69,3.5f,BLACK);discAA(x+78,y+69,3.5f,BLACK);}}
      char b[64];int left=max(0,(int)(whEndAt-millis())/1000);
      snprintf(b,sizeof b,"Hits %d  Miss %d  %ds",whHits,whMiss,left);
      text(760,140,b,F_INFO,INK,0x0841); break; }
    case GAME_CENTIPEDE: {
      for(int y=0;y<15;y++)for(int x=0;x<24;x++)if(ctShroom[y*24+x])
        discAA(54+x*29+14,64+y*29+16,9,0xF81F);
      for(int i=0;i<ctLen;i++)discAA(54+ctX[i]*29+14,64+ctY[i]*29+14,12,i?0x07E0:0xFFE0);
      for(auto&s:ctShot)if(s.on)fill(s.x-2,s.y-12,5,16,0xFFE0,false);
      roundRect(54+ctPX*29-8,64+14*29,44,18,6,ACCENT);
      drawPad(); text(748,452,"Fire button shoots",F_INFO,DIM,0x0841); break; }
    case GAME_GALAGA: {
      for(auto&f:gdFoe)if(f.on){roundRect(f.x-24,f.y-15,48,30,10,f.diving?0xF800:0xF81F);
        discAA(f.x-10,f.y-3,5,0xFFFF);discAA(f.x+10,f.y-3,5,0xFFFF);}
      for(auto&s:gdShot)if(s.on)fill(s.x-2,s.y-12,5,16,0xFFE0,false);
      for(auto&b:gdBomb)if(b.on)discAA(b.x,b.y,5,0xFD20);
      lineAA(gdPX,438,gdPX-26,486,ACCENT,5);lineAA(gdPX,438,gdPX+26,486,ACCENT,5);
      lineAA(gdPX-26,486,gdPX+26,486,ACCENT,5);
      drawPad(); text(748,452,"Fire button shoots",F_INFO,DIM,0x0841); break; }
    case GAME_SOKOBAN: {
      for(int y=0;y<9;y++)for(int x=0;x<10;x++){int px=170+x*46,py=70+y*46;char c=skMap[y][x];
        if(c=='#')roundRect(px+1,py+1,44,44,5,0x8B45);
        else{fill(px,py,45,45,PLATE,false);
          if(c=='.')discAA(px+22,py+22,7,0xF800);
          if(c=='$')roundRect(px+6,py+6,33,33,5,0xFD20);
          if(c=='*')roundRect(px+6,py+6,33,33,5,0x07E0);}}
      discAA(170+skX*46+22,70+skY*46+22,16,0x07FF);
      drawPad(); char b[48];snprintf(b,sizeof b,"Level %d Moves %d",skLvl+1,skMoves);
      text(748,140,b,F_INFO,INK,0x0841); break; }
    case GAME_REVERSI: {
      roundRect(150,66,440,440,14,0x03E0);
      for(int y=0;y<8;y++)for(int x=0;x<8;x++){
        int px=150+x*55,py=66+y*55;
        fill(px+1,py+1,53,53,0x05E0,false);
        if(rvCell[y*8+x])discAA(px+27,py+27,22,rvCell[y*8+x]==1?BLACK:0xFFFF);
        else if(rvFlips(x,y,1,false))discAA(px+27,py+27,5,0x07E0);}
      int a=0,b2=0;for(int i=0;i<64;i++){if(rvCell[i]==1)a++;if(rvCell[i]==2)b2++;}
      char b[64];snprintf(b,sizeof b,"You %d  AI %d",a,b2);text(748,140,b,F_INFO,INK,0x0841);
      text(748,190,"You are black.",F_INFO,DIM,0x0841); break; }
    case GAME_TICTAC: {
      for(int i=0;i<9;i++){int x=230+(i%3)*140,y=74+(i/3)*140;
        roundRect(x,y,128,128,16,FACE);
        if(ttCell[i]==1){lineAA(x+28,y+28,x+100,y+100,0xF800,10);lineAA(x+100,y+28,x+28,y+100,0xF800,10);}
        if(ttCell[i]==2)ringAA(x+64,y+64,38,0x07FF,10);}
      text(748,140,"You are X.",F_INFO,DIM,0x0841); break; }
    case GAME_YAHTZEE: {
      for(int i=0;i<5;i++){int x=70+i*132,y=150;
        roundRect(x,y,112,112,16,yzHold[i]?0xFFE0:0xFFFF);
        int d=yzDice[i];const int P[7][7]={{0},{4},{0,8},{0,4,8},{0,2,6,8},{0,2,4,6,8},{0,2,3,5,6,8}};
        int n=d==1?1:d==2?2:d==3?3:d==4?4:d==5?5:6;
        for(int k=0;k<n;k++){int p=P[d][k];discAA(x+28+(p%3)*28,y+28+(p/3)*28,10,BLACK);}
        if(yzHold[i])text(x+30,y+122,"HELD",F_INFO,ACCENT,0x0841);}
      char b[80];snprintf(b,sizeof b,"Round %d/13   Rolls left %d",yzRound,yzRolls);
      text(70,330,b,F_INFO,INK,0x0841);
      text(70,370,"Tap dice to hold. Roll / Score buttons below.",F_INFO,DIM,0x0841); break; }
    case GAME_HANGMAN: {
      lineAA(120,470,120,110,INK,7);lineAA(120,110,300,110,INK,7);lineAA(300,110,300,160,INK,5);
      if(hmWrong>0)ringAA(300,196,36,INK,6);
      if(hmWrong>1)lineAA(300,232,300,340,INK,7);
      if(hmWrong>2)lineAA(300,260,248,310,INK,6);
      if(hmWrong>3)lineAA(300,260,352,310,INK,6);
      if(hmWrong>4)lineAA(300,340,258,420,INK,6);
      if(hmWrong>5)lineAA(300,340,342,420,INK,6);
      if(hmWrong>6){lineAA(286,184,296,194,0xF800,4);lineAA(304,184,314,194,0xF800,4);}
      String spaced;for(size_t i=0;i<hmShown.length();i++){spaced+=hmShown[i];spaced+=' ';}
      text(430,130,spaced.c_str(),F_TITLE,INK,0x0841);
      for(int i=0;i<26;i++){int x=430+(i%7)*78,y=200+(i/7)*72;
        roundRect(x,y,68,60,10,hmUsed[i]?PLATE:FACE);
        char b[2]={(char)('A'+i),0};
        text(x+24,y+16,b,F_BTN,hmUsed[i]?DIM:INK,hmUsed[i]?PLATE:FACE);}
      break; }
    case GAME_FLAPPY: {
      for(int i=0;i<3;i++){fill(flPipeX[i],64,64,flGapY[i]-78-64,0x07E0,false);
        fill(flPipeX[i],flGapY[i]+78,64,500-(flGapY[i]+78),0x07E0,false);}
      discAA(190,flY,20,0xFFE0);discAA(198,flY-6,5,BLACK);
      lineAA(208,flY+2,232,flY+8,0xFD20,6);
      text(748,420,"Tap / Flap button",F_INFO,DIM,0x0841); break; }
    case GAME_BOMBER: {
      for(int y=0;y<BM_H;y++)for(int x=0;x<BM_W;x++){int px=44+x*48,py=64+y*40;
        uint8_t c=bmCell[y*BM_W+x];
        if(c==1)roundRect(px+1,py+1,46,38,5,0x8B45);
        else if(c==2)roundRect(px+3,py+3,42,34,5,0xFD20);
        else fill(px,py,47,39,PLATE,false);}
      if(bmBombX>=0)discAA(44+bmBombX*48+24,64+bmBombY*40+20,15,BLACK);
      for(int i=0;i<3;i++)if(bmEOn[i])discAA(44+bmEX[i]*48+24,64+bmEY[i]*40+20,15,0xF800);
      discAA(44+bmX*48+24,64+bmY*40+20,15,0x07FF);
      drawPad(); text(748,452,"Bomb button drops",F_INFO,DIM,0x0841); break; }
    case GAME_DOODLE: {
      for(int i=0;i<8;i++)roundRect(dhPX[i]-52,dhPY[i],104,14,6,0x07E0);
      discAA(dhPlayerX,dhY-16,19,0xF81F);discAA(dhPlayerX+7,dhY-22,4,BLACK);
      drawPad(); text(748,420,"Pad left/right",F_INFO,DIM,0x0841);
      text(748,452,"or hold finger",F_INFO,DIM,0x0841); break; }
    default: break;
  }
}

// ---------- common ----------
static void resetGame() {
  gOver = gWon = gPaused = false; gScore = 0; gMsg = "";
  gPrevBest = gBest[gKind]; gEndRecorded = false; gNewBest = false; gOverAt = 0;
  switch (gKind) {
    case GAME_SNAKE: snReset(); break;
    case GAME_BREAKOUT: brReset(); break;
    case GAME_2048: t2Reset(); break;
    case GAME_MINES: msReset(); break;
    case GAME_MEMORY: mpReset(); break;
    case GAME_CALLSIGN: ccStreak = 0; ccNewRound(); break;
    case GAME_MAZE: mzReset(); break;
    case GAME_ASTEROIDS: asReset(); break;
    case GAME_DELVE: dvReset(); break;
    case GAME_INVADERS: ivReset(); break;
    case GAME_PONG: pgReset(); break;
    case GAME_SIMON: smReset(); break;
    case GAME_TETRIS: tbReset(); break;
    case GAME_FROGGER: fgReset(); break;
    case GAME_MISSILE: mcReset(); break;
    case GAME_BLACKJACK: bjReset(); break;
    case GAME_LANDER: llReset(); break;
    case GAME_LIGHTS: loReset(); break;
    case GAME_CONNECT4: c4Reset(); break;
    case GAME_WHACK: whReset(); break;
    case GAME_CENTIPEDE: ctReset(); break;
    case GAME_GALAGA: gdReset(); break;
    case GAME_SOKOBAN: skReset(); break;
    case GAME_REVERSI: rvReset(); break;
    case GAME_TICTAC: ttReset(); break;
    case GAME_YAHTZEE: yzReset(); break;
    case GAME_HANGMAN: hmReset(); break;
    case GAME_FLAPPY: flReset(); break;
    case GAME_BOMBER: bmReset(); break;
    case GAME_DOODLE: dhReset(); break;
    case GAME_PIGHOP: phReset(); break;
    case GAME_TRUCK: tkReset(); break;
  }
}
void gameOpen(int kind) {
  if (kind < 0 || kind >= GAME_KINDS) return;
  gKind = kind;
  if (kind == GAME_CALLSIGN || kind == GAME_SIMON) spkGameMusicStop();
  else if (kind == GAME_DELVE) spkGameMusicPlay("greensleeves.mid");   // splash tune (Wayne)
  else if (kind == GAME_TRUCK) spkGameMusicPlay("spyhaul.mid");  // original spy-haul riff
  else spkGameMusicStart();
  loadBest();
  if (kind == GAME_TRUCK) tkRefreshSaveInfo();
  if (kind == GAME_DELVE) {   // splash first: New Game / Continue / Scores / Quit
    gOver = gWon = gPaused = false; gScore = 0; gMsg = "";
    dvLoadDiff(); dvScreen = DV_SPLASH; dvLevel = 1; dvHP = dvMaxHP(); dvDepth = 1; dvGold = 0;
  } else { gOver = gWon = gPaused = false; gScore = 0; gMsg = "";
    gScreen = GS_SPLASH; gEndRecorded = false; gNewBest = false; gOverAt = 0; }
  Serial.printf("[games] open %s\n", GAME_NAMES[gKind]);
  gameDraw();
}
void gameClose() {
  if (gKind == GAME_TRUCK && gScreen == GS_PLAY && !gOver) tkSaveGame();  // closing mid-haul keeps a Continue
  if (gKind == GAME_CALLSIGN || gKind == GAME_SIMON) spkToneStop();   // unconditional: no Morse left playing
  spkGameMusicStop();
  gKind = -1;
}
bool gameIsOpen() { return gKind >= 0; }

static void drawPad() {
  static const char* LBL[4] = {"^", "<", ">", "v"};
  for (int i = 0; i < 4; i++)
    p4lcd::button(padBtn[i], LBL[i], F_TITLE, FACE, INK, EDGE);
}
static void drawHeader() {
  p4lcd::text(24, 12, GAME_NAMES[gKind], F_TITLE, INK, BLACK);
  char b[96];
  if (gKind == GAME_MINES)
    snprintf(b, sizeof b, "Mines %d   Flags %d   Best %d", MS_MINES, msFlags, gBest[gKind]);
  else if (gKind == GAME_BREAKOUT)
    snprintf(b, sizeof b, "Score %d   Balls %d   Best %d", gScore, brLives, gBest[gKind]);
  else if (gKind == GAME_MEMORY)
    snprintf(b, sizeof b, "Pairs %d/12   Moves %d   Score %d", mpMatched, mpMoves, gScore);
  else if (gKind == GAME_CALLSIGN)
    snprintf(b, sizeof b, "Score %d   Streak %d   Best %d", gScore, ccStreak, gBest[gKind]);
  else if (gKind == GAME_MAZE)
    snprintf(b, sizeof b, "Score %d   Lives %d   Level %d   Best %d", gScore, mzLives, mzLevel, gBest[gKind]);
  else if (gKind == GAME_DELVE)
    snprintf(b, sizeof b, "%s HP %d/%d Depth %d Gold %d Score %d", DV_DIFF[dvDiff<0?0:dvDiff], dvHP, dvMaxHP(), dvDepth, dvGold, gScore);
  else if (gKind == GAME_ASTEROIDS || gKind == GAME_INVADERS || gKind == GAME_GALAGA)
    snprintf(b, sizeof b, "Score %d   Lives %d   Best %d", gScore,
             gKind == GAME_ASTEROIDS ? asLives : gKind == GAME_INVADERS ? ivLives : gdLives, gBest[gKind]);
  else if (gKind == GAME_FROGGER)
    snprintf(b, sizeof b, "Score %d   Frogs %d   Home %d/5", gScore, fgLives, fgHome);
  else if (gKind == GAME_PIGHOP)
    snprintf(b, sizeof b, "Score %d   Pigs %d   Level %d   Flights %d   Sty %d/5", gScore, phLives, phLevel, phFlights, __builtin_popcount(phHomeMask));
  else if (gKind == GAME_TRUCK)
    snprintf(b, sizeof b, "Score %d   Lives %d   Gear %d   %d mph   Best %d", gScore, tkLives, tkGear, (int)TK_GEAR_MPH[tkGear], gBest[gKind]);
  else
    snprintf(b, sizeof b, "Score %d   Best %d", gScore, gBest[gKind]);
  p4lcd::text(1000 - p4lcd::textW(b, F_INFO), 16, b, F_INFO, ACCENT, BLACK);
  if (gMsg.length() && gKind != GAME_DELVE)
    p4lcd::text(24, 478, gMsg.c_str(), F_INFO, gWon ? ACCENT : WARN, BLACK, 1, 700);
  p4lcd::button(bRestart, gKind==GAME_DELVE?"Save":"Restart", F_BTN, FACE, INK, EDGE);
  static char flyLbl[24]; snprintf(flyLbl, sizeof flyLbl, "Fly (%d)", phFlights);
  const char* aux = gKind == GAME_TRUCK ? "Gear +" : gKind == GAME_PIGHOP ? flyLbl
                  : gKind == GAME_MINES ? (msFlagMode ? "Flag: ON" : "Flag: OFF")
                  : gKind == GAME_CALLSIGN ? "Play again"
                  : gKind == GAME_ASTEROIDS || gKind == GAME_INVADERS || gKind == GAME_CENTIPEDE || gKind == GAME_GALAGA ? "Fire"
                  : gKind == GAME_TETRIS ? "Drop"
                  : gKind == GAME_BLACKJACK ? "Hit"
                  : gKind == GAME_YAHTZEE ? "Roll"
                  : gKind == GAME_FROGGER ? (fgAI ? "AI: ON" : "AI plays")
                  : gKind == GAME_DELVE ? "Bag"
                  : gKind == GAME_FLAPPY ? "Flap"
                  : gKind == GAME_BOMBER ? "Bomb"
                  : (gKind == GAME_SNAKE || gKind == GAME_BREAKOUT) ? (gPaused ? "Resume" : "Pause")
                  : "New game";
  p4lcd::button(bAux, aux, F_BTN, gKind == GAME_MINES && msFlagMode ? ACCENT : FACE,
                gKind == GAME_MINES && msFlagMode ? BLACK : INK, EDGE);
  if (gKind == GAME_DELVE) p4lcd::button(bAux2, "Magic", F_BTN, FACE, INK, EDGE);
  if (gKind == GAME_BLACKJACK) p4lcd::button(bAux2, "Stand", F_BTN, FACE, INK, EDGE);
  if (gKind == GAME_TRUCK) p4lcd::button(bAux2, "Gear -", F_BTN, FACE, INK, EDGE);
  if (gKind == GAME_YAHTZEE) p4lcd::button(bAux2, "Score", F_BTN, FACE, INK, EDGE);
  if ((gKind == GAME_CALLSIGN || gKind == GAME_SIMON) && spkMuted())
    p4lcd::button(bAux2, "Unmute", F_BTN, WARN, BLACK, EDGE);
  p4lcd::button(bMusic, spkGameMusicOn() ? "Music: ON" : "Music: OFF", F_BTN,
                spkGameMusicOn() ? ACCENT : FACE, spkGameMusicOn() ? BLACK : INK, EDGE);
  p4lcd::button(bCloseG, gKind==GAME_DELVE?"Quit":"Close", F_BTN, FACE, INK, EDGE);
}

void gameDraw() {
  if (gKind < 0) return;
  { static int lastScore = 0, lastKind = -1; static bool lastOver = false; static uint32_t lastSfx = 0;
    if (gKind != lastKind) { lastKind = gKind; lastScore = gScore; lastOver = gOver; }
    else if (gKind != GAME_CALLSIGN && gKind != GAME_SIMON) {
      if (gOver && !lastOver) spkSfx(gWon ? 4 : 5);
      else if (gScore > lastScore && millis() - lastSfx > 140) { spkSfx(1); lastSfx = millis(); }
      lastScore = gScore; lastOver = gOver;
    } }
  if (gKind == GAME_DELVE && dvScreen != DV_PLAY) { dvDrawScreen(); return; }
  if (gKind != GAME_DELVE) {
    if (gScreen == GS_SPLASH) { gsDrawSplash(); return; }
    if (gScreen == GS_SCORES) { gsDrawScores(); return; }
    if (gScreen == GS_END) { gsDrawEnd(); return; }
    if (gOver && !gOverAt) gOverAt = millis();   // brief look at final board
  }
  p4lcd::skipVsyncUntil = millis() + 60;   // input latency over tearing (3.6.69)
  p4lcd::Batch batch;
  p4lcd::mirrorOn = false;
  // Partial present (3.6.69): background fill doesn't dirty the whole
  // screen; primitives/header flush their own boxes, so present copies
  // only the union (was: full 1.2MB copy+msync every tap/frame).
  static int lastDrawnKind = -2;
  p4lcd::fill(0, 0, p4lcd::W, p4lcd::H, BG, false);
  { uint16_t a = GAME_META[gKind].accent;   // consistent accent frame (3.6.88)
    p4lcd::fill(0, 54, p4lcd::W, 3, a, false);
    p4lcd::fill(0, 508, p4lcd::W, 3, a, false); }
  if (gKind != lastDrawnKind) { lastDrawnKind = gKind; p4lcd::flush(0, 0, p4lcd::W, p4lcd::H); }
  else p4lcd::flush(0, 52, p4lcd::W, 456);   // play area only; header/footer static
  switch (gKind) {
    case GAME_SNAKE: {
      p4lcd::fill(SN_X - 4, SN_Y - 4, SN_W * SN_CELL + 8, SN_H * SN_CELL + 8, PLATE, false);
      int fx = SN_X + (snFood % SN_W) * SN_CELL, fy = SN_Y + (snFood / SN_W) * SN_CELL;
      p4lcd::discAA(fx + 12, fy + 12, 9, 0xF800);
      { float fr = snStepMs ? (float)(snStepMs - (int)(snStepAt - millis())) / snStepMs : 1;
        if (fr < 0) fr = 0; if (fr > 1) fr = 1; if (gOver) fr = 1;
        for (int i = snLen - 1; i >= 0; i--) {
          int c = snSeg[(snHead - i + SN_W * SN_H) % (SN_W * SN_H)];
          int pc = i < snPrevLen ? snPrev[(snPrevHead - i + SN_W * SN_H) % (SN_W * SN_H)] : c;
          float x = SN_X + ((pc % SN_W) + ((c % SN_W) - (pc % SN_W)) * fr) * SN_CELL;
          float y = SN_Y + ((pc / SN_W) + ((c / SN_W) - (pc / SN_W)) * fr) * SN_CELL;
          p4lcd::roundRect((int)x + 1, (int)y + 1, SN_CELL - 2, SN_CELL - 2, 6, i == 0 ? 0xFFE0 : ACCENT);
        } }
      drawPad();
      p4lcd::text(748, 420, "Hold+drag to steer.", F_INFO, DIM, BG);
      p4lcd::text(748, 452, "Don't bite yourself.", F_INFO, DIM, BG);
      break; }
    case GAME_BREAKOUT: {
      p4lcd::fill(24, 64, 976, 436, PLATE, false);
      static const uint16_t ROWC[BR_ROWS] = {0xF800, 0xFD20, 0xFFE0, 0x07E0, 0x07FF};
      for (int r = 0; r < BR_ROWS; r++)
        for (int c = 0; c < BR_COLS; c++)
          if (brBrick[r][c])
            p4lcd::roundRect(44 + c * 94, 96 + r * 34, 88, 28, 6, ROWC[r]);
      p4lcd::roundRect((int)brPaddleX - 75, 468, 150, 16, 8, ACCENT);
      p4lcd::discAA(brBallX, brBallY, 10, 0xFFFF);
      p4lcd::text(24, 478, gMsg.length() ? "" : "Hold a finger in the play area to move the paddle.", F_SMALL, DIM, BG);
      break; }
    case GAME_2048: {
      static const uint16_t TILEC[12] = {0x2104, 0x4A69, 0xFD20, 0xFBE0, 0xF800, 0xF81F,
                                         0xA2FF, 0x07FF, 0x07E8, 0x2FE8, 0xFFE0, 0xFFFF};
      for (int i = 0; i < 16; i++) {
        int x = 120 + (i % 4) * 116, y = 64 + (i / 4) * 108;
        int v = t2Cell[i], lvl = 0;
        while ((1 << (lvl + 1)) <= v && lvl < 11) lvl++;
        p4lcd::roundRect(x, y, 108, 100, 12, v ? TILEC[lvl] : PLATE);
        if (v) {
          char b[8]; snprintf(b, sizeof b, "%d", v);
          p4lcd::text(x + (108 - p4lcd::textW(b, F_TITLE)) / 2, y + 34, b, F_TITLE,
                      lvl >= 10 ? BLACK : INK, TILEC[lvl]);
        }
      }
      drawPad();
      p4lcd::text(748, 420, "Slide with the pad.", F_INFO, DIM, BG);
      p4lcd::text(748, 452, "Match tiles to 2048.", F_INFO, DIM, BG);
      break; }
    case GAME_MINES: {
      static const uint16_t NUMC[9] = {INK, 0x07FF, 0x07E0, 0xF800, 0xA2FF, WARN, ACCENT, INK, DIM};
      for (int i = 0; i < MS_W * MS_H; i++) {
        int x = MS_X + (i % MS_W) * MS_CELL, y = MS_Y + (i / MS_W) * MS_CELL;
        if (msShown[i] && msMine[i]) {
          p4lcd::fill(x + 1, y + 1, MS_CELL - 2, MS_CELL - 2, 0xF800, false);
          p4lcd::discAA(x + MS_CELL / 2, y + MS_CELL / 2, 11, BLACK);
        } else if (msShown[i]) {
          p4lcd::fill(x + 1, y + 1, MS_CELL - 2, MS_CELL - 2, PLATE, false);
          int n = msNear(i);
          if (n) {
            char b[2] = {(char)('0' + n), 0};
            p4lcd::text(x + (MS_CELL - p4lcd::textW(b, F_BTN)) / 2, y + 14, b, F_BTN, NUMC[n], PLATE);
          }
        } else {
          p4lcd::roundRect(x + 1, y + 1, MS_CELL - 2, MS_CELL - 2, 8, FACE);
          if (msFlag[i]) {
            p4lcd::fill(x + 24, y + 12, 4, 28, INK, false);
            p4lcd::fill(x + 28, y + 12, 16, 11, 0xF800, false);
          } else if (gOver && msMine[i]) {
            p4lcd::discAA(x + MS_CELL / 2, y + MS_CELL / 2, 8, DIM);
          }
        }
      }
      p4lcd::text(772, 120, "Tap to dig.", F_INFO, DIM, BG);
      p4lcd::text(772, 152, "Flag mode marks", F_INFO, DIM, BG);
      p4lcd::text(772, 184, "suspected mines.", F_INFO, DIM, BG);
      p4lcd::text(772, 216, "First tap is safe.", F_INFO, DIM, BG);
      break; }
    case GAME_MEMORY: {
      static const uint16_t CARDC[12] = {0xF800, 0xFD20, 0xFFE0, 0x07E0, 0x07FF, 0x2D7F,
                                         0xF81F, 0xA2FF, 0x07E8, 0x2FE8, 0xC618, 0xFFFF};
      for (int i = 0; i < 24; i++) {
        int x = 24 + (i % MP_COLS) * 128, y = 64 + (i / MP_COLS) * 108;
        if (mpState[i] == 0) {
          p4lcd::roundRect(x, y, 120, 100, 12, FACE);
          p4lcd::text(x + (120 - p4lcd::textW("FP", F_TITLE)) / 2, y + 34, "FP", F_TITLE, ACCENT, FACE);
        } else {
          uint16_t c = CARDC[mpCard[i]];
          p4lcd::roundRect(x, y, 120, 100, 12, mpState[i] == 2 ? PLATE : c);
          char b[2] = {(char)('A' + mpCard[i]), 0};
          p4lcd::text(x + (120 - p4lcd::textW(b, F_TITLE, 2)) / 2, y + 22, b, F_TITLE,
                      mpState[i] == 2 ? DIM : BLACK, mpState[i] == 2 ? PLATE : c, 2);
        }
      }
      break; }
    case GAME_CALLSIGN: {
      p4lcd::text(24, 80, "Listen to the callsign in Morse, then tap the match.", F_INFO, INK, BG);
      if (spkMuted())
        p4lcd::text(24, 116, "Speaker is OFF - tap Unmute to hear the call.", F_INFO, WARN, BG);
      else
        p4lcd::text(24, 116, "20 WPM, Farnsworth spacing. Play again replays it.", F_INFO, DIM, BG);
      for (int i = 0; i < 4; i++) {
        p4lcd::Btn b = {24 + (i % 2) * 492, 180 + (i / 2) * 130, 468, 110};
        p4lcd::roundRect(b.x, b.y, b.w, b.h, 16, EDGE);
        p4lcd::roundRect(b.x + 3, b.y + 3, b.w - 6, b.h - 6, 14, FACE);
        p4lcd::text(b.x + (b.w - p4lcd::textW(ccChoice[i].c_str(), F_TITLE, 2)) / 2, b.y + 30,
                    ccChoice[i].c_str(), F_TITLE, INK, FACE, 2);
      }
      break; }
    default: drawNewGame(); break;
  }
  drawHeader();
}

// Hold-and-drag steering (Wayne 2026-12-21): finger down anywhere in the
// play area, drag >38px in a direction to queue that turn (arcade buffered
// input for Maze Muncher), keep holding and drag again for the next turn.
// Returns dir 0..3 or -1. Pad buttons (x>740) and bottom buttons excluded.
static bool swDown = false; static int swAX = 0, swAY = 0;
static int pollSwipe() {
  int x, y;
  if (!p4lcd::touchPanel(x, y) || y > 505 || x > 740 || y < 56) { swDown = false; return -1; }
  if (!swDown) { swDown = true; swAX = x; swAY = y; return -1; }
  int dx = x - swAX, dy = y - swAY;
  if (abs(dx) < 38 && abs(dy) < 38) return -1;
  swAX = x; swAY = y;   // re-anchor: next drag = next turn, no need to lift
  return abs(dx) > abs(dy) ? (dx > 0 ? 2 : 1) : (dy > 0 ? 3 : 0);
}
void gameTick() {
  if (gKind < 0 || gPaused) return;
  if (gKind != GAME_DELVE && gScreen != GS_PLAY) return;
  if (gKind != GAME_DELVE && gOver && gOverAt && millis() - gOverAt > 1100) {
    gsRecordScore(); gScreen = GS_END; gameDraw(); return;
  }
  uint32_t now = millis();
  if (!gOver) {
    switch (gKind) {   // swipe = same action as the direction pad
      case GAME_SNAKE: case GAME_2048: case GAME_MAZE:
      case GAME_DELVE: if (dvScreen == DV_PLAY) { int d = pollSwipe(); if (d >= 0) gameAct(10 + d); } break;
      case GAME_TETRIS: case GAME_FROGGER: case GAME_LANDER: case GAME_PIGHOP:
      case GAME_SOKOBAN: case GAME_BOMBER: {
        int d = pollSwipe(); if (d >= 0) gameAct(10 + d); } break;
      default: break;
    }
  }
  if (gKind == GAME_WHACK && !gOver) {
    if (now > whEndAt) { gOver = true; gMsg = "Time! " + String(whHits) + " hits"; saveBest(); gameDraw(); }
    else if (now > whNextAt) { whAt = rnd(12); whNextAt = now + max(380, 900 - whHits * 18); gameDraw(); }
    return;
  }
  if (gOver) return;
  switch (gKind) {
    case GAME_SNAKE:
      if (now >= snStepAt) { int speed = 160 - gScore / 10 * 4;
        if (speed < 70) speed = 70; snStepMs = speed; snStepAt = now + speed; snStep(); gameDraw(); }
      else if (now - snFrameAt >= 16) { snFrameAt = now; gameDraw(); } break;
    case GAME_BREAKOUT: if (now - brFrameAt >= 16) { brFrameAt = now; int x, y;
      if (p4lcd::touchPanel(x, y) && y > 64 && y < 510) brPaddleX = x;
      if (brPaddleX < 99) brPaddleX = 99; if (brPaddleX > 925) brPaddleX = 925;
      brStep(); brStep(); gameDraw(); } break;
    case GAME_MEMORY: if (mpFlipAt && now >= mpFlipAt) {
      mpState[mpFirst] = mpState[mpSecond] = 0; mpFirst = mpSecond = -1; mpFlipAt = 0; gameDraw(); } break;
    case GAME_MAZE:
      if (now >= mzStepAt) { mzStepMs = max(95, 170 - mzLevel * 12); mzStepAt = now + mzStepMs; mzStep(); gameDraw(); }
      else if (now - mzFrameAt >= 16) { mzFrameAt = now; gameDraw(); } break;
    case GAME_ASTEROIDS: if (now - asFrameAt >= 16) { asFrameAt = now;
      int x, y; if (p4lcd::touchPanel(x, y) && x < 740 && y > 56 && y < 505) {
        float dx = x - asX, dy = y - asY;
        if (dx * dx + dy * dy > 1600) { asAng = atan2f(dy, dx); asVX += cosf(asAng) * 0.09f; asVY += sinf(asAng) * 0.09f; } }
      asStep(); gameDraw(); } break;
    case GAME_INVADERS: if (now - ivFrameAt >= 16) { ivFrameAt = now;
      int x, y; if (p4lcd::touchPanel(x, y) && y > 56 && y < 505 && x < 740) ivPX = x;
      ivStep(); gameDraw(); } break;
    case GAME_PONG: if (now - pgFrameAt >= 16) { pgFrameAt = now; int x, y;
      if (p4lcd::touchPanel(x, y) && x < 400 && y > 64 && y < 510) pgPY = y;
      pgStep(); gameDraw(); } break;
    case GAME_SIMON: if (now >= smAt) {
        if (smInput) { if (smLit >= 0) { smLit = -1; gameDraw(); } }  // tap flash off
        else if (smLit >= 0) {           // lit phase done -> gap, or hand over
          smLit = -1;
          if (smShow >= smLen) { smInput = true; smPos = 0; gMsg = "Your turn"; }
          else smAt = now + smGapMs();
          gameDraw();
        } else if (smShow < smLen) {     // gap done -> light next pad + tone
          smLit = smSeq[smShow++]; smTone(smLit, smLitMs()); smAt = now + smLitMs(); gameDraw();
        } }
      break;
    case GAME_TETRIS: if (now >= tbStepAt) { tbStepAt = now + max(140, 520 - gScore / 25); tbDrop(false); gameDraw(); } break;
    case GAME_FROGGER: {
        if (fgY >= 1 && fgY <= 4 && now - fgCarryAt >= (uint32_t)fgPeriod(fgY)) {
          fgCarryAt = now; fgX += fgY % 2 ? -1 : 1;   // ride the log
          if (fgX < 0 || fgX > 12) fgStep(); else gameDraw();
        }
        if (fgAI && now >= fgAIAt) { fgAIAt = now + 340; fgAIThink(); gameDraw(); }
        else if (now - fgFrameAt >= 140) { fgFrameAt = now; fgStep(); gameDraw(); }
      } break;
    case GAME_PIGHOP: if (now - phFrameAt >= 33) { phFrameAt = now; phStep(); gameDraw(); } break;
    case GAME_TRUCK: if (now - tkFrameAt >= 16) { tkFrameAt = now;
      int x, y; if (p4lcd::touchPanel(x, y) && x < 740 && y > 56 && y < 505) {
        float dx = x - tkX;
        if (fabsf(dx) > 4) { float mv = dx * 0.3f;
          if (mv > 15) mv = 15; if (mv < -15) mv = -15;
          if (fabsf(mv) > fabsf(dx)) mv = dx;
          tkX += mv; } }
      if (tkX < TK_ROAD_X + 40) tkX = TK_ROAD_X + 40;
      if (tkX > TK_ROAD_X + TK_ROAD_W - 40) tkX = TK_ROAD_X + TK_ROAD_W - 40;
      tkStep(); gameDraw(); } break;
    case GAME_MISSILE: if (now - mcFrameAt >= 16) { mcFrameAt = now; mcStep(); gameDraw(); } break;
    case GAME_LANDER: if (now - llFrameAt >= 16) { llFrameAt = now; llStep(); gameDraw(); } break;
    case GAME_CENTIPEDE: if (now - ctFrameAt >= 16) { ctFrameAt = now;
      int x, y; if (p4lcd::touchPanel(x, y) && y > 56 && y < 505 && x < 740) ctPX = constrain((x - 54) / 29, 0, 23);
      if (now >= ctStepAt) { ctStepAt = now + 130; }
      ctStep(); gameDraw(); } break;
    case GAME_GALAGA: if (now - gdFrameAt >= 16) { gdFrameAt = now; int x, y;
      if (p4lcd::touchPanel(x, y) && y > 56 && y < 505 && x < 740) gdPX = x;
      gdStep(); gameDraw(); } break;
    case GAME_FLAPPY: if (now - flFrameAt >= 16) { flFrameAt = now; flStep(); gameDraw(); } break;
    case GAME_BOMBER: if (bmBombX >= 0 && now > bmBombAt) { bmBoom(); gameDraw(); }
      else if (now - bmFrameAt >= 700) { bmFrameAt = now;
        for (int i = 0; i < 3; i++) if (bmEOn[i]) { int d = rnd(4);
          int nx = bmEX[i] + (d == 1 ? -1 : d == 2 ? 1 : 0), ny = bmEY[i] + (d == 0 ? -1 : d == 3 ? 1 : 0);
          if (nx >= 0 && ny >= 0 && nx < BM_W && ny < BM_H && !bmCell[ny * BM_W + nx]) { bmEX[i] = nx; bmEY[i] = ny; }
          if (bmEX[i] == bmX && bmEY[i] == bmY) { if (--bmLives <= 0) { gOver = true; gMsg = "Caught - Restart"; saveBest(); }
            else { bmX = 0; bmY = 0; gMsg = String(bmLives) + " lives left"; } } }
        gameDraw(); } break;
    case GAME_DOODLE: if (now - dhFrameAt >= 16) { dhFrameAt = now; float steer = 0; int x, y;
      if (p4lcd::touchPanel(x, y) && x < 740 && y > 56 && y < 505) {
        float dx = x - dhPlayerX;
        if (fabsf(dx) > 4) { steer = dx * 0.25f;
          if (steer > 14) steer = 14; if (steer < -14) steer = -14;
          if (fabsf(steer) > fabsf(dx)) steer = dx; } }
      dhStep(steer); gameDraw(); } break;
    default: break;
  }
}

int gameHit(int x, int y) {
  if (gKind < 0) return -1;
  if (gKind != GAME_DELVE && gScreen != GS_PLAY) {
    if (gScreen == GS_SCORES) return p4lcd::inBtn(gsBtnBack, x, y) ? 244 : -1;
    if (gKind == GAME_TRUCK && gScreen == GS_SPLASH && tkHasSave) {
      if (p4lcd::inBtn({202, 428, 300, 72}, x, y)) return 245;   // continue saved haul
      if (p4lcd::inBtn({522, 428, 300, 72}, x, y)) return 240;   // new haul
    }
    if (p4lcd::inBtn(gsBtnPlay, x, y)) return 240;        // play / play again
    if (p4lcd::inBtn(gsBtnScores, x, y)) return 241;      // scores
    if (p4lcd::inBtn(gsBtnQuit, x, y)) return gScreen == GS_END ? 242 : 1;  // menu / close
    return -1;
  }
  if (gKind == GAME_DELVE && dvScreen != DV_PLAY) {
    using namespace p4lcd;
    if (dvScreen == DV_SPLASH) {
      if (y > 250 && y < 310) return 200;                    // mode cycle
      if (inBtn(dvBtnA, x, y)) return 201;                   // new game
      if (inBtn(dvBtnB, x, y)) return 202;                   // continue/load
      if (inBtn({312,494,190,58}, x, y)) return 203;         // scores
      if (inBtn({522,494,190,58}, x, y)) return 1;           // quit -> close game
    } else if (dvScreen == DV_END) {
      if (inBtn({212,516,280,64}, x, y)) return 201;         // try again
      if (inBtn({532,516,280,64}, x, y)) return 204;         // quit -> splash
    } else if (dvScreen == DV_SCORES) {
      if (inBtn(dvBtnC, x, y)) return 204;
    } else if (dvScreen == DV_BAG) {
      for (int i = 0; i < 4; i++) if (inBtn({560,100+i*62,390,54}, x, y)) return 250 + i; // unequip
      for (int i = 0; i < 8; i++) if (inBtn({72+(i%4)*232,392+(i/4)*58,220,50}, x, y)) return 240 + i; // bag item
      if (inBtn({212,516,280,64}, x, y)) return 205;         // drink potion
      if (inBtn({532,516,280,64}, x, y)) return 206;         // back to play
    } else if (dvScreen == DV_EQUIP) {
      if (inBtn({92,462,260,72}, x, y)) return 230;          // equip
      if (inBtn({382,462,260,72}, x, y)) return 231;         // keep in bag
      if (inBtn({672,462,260,72}, x, y)) return 232;         // leave it
    } else if (dvScreen == DV_MAGIC) {
      if (inBtn({262,150,500,66}, x, y)) return 210;
      if (inBtn({262,232,500,66}, x, y)) return 211;
      if (inBtn({262,314,500,66}, x, y)) return 212;
      if (inBtn({362,412,300,66}, x, y)) return 206;
    } else if (dvScreen == DV_SLOTS) {
      for (int i = 0; i < 3; i++)
        if (inBtn({212,150+i*96,600,80}, x, y)) return 220 + i;
      if (inBtn({362,452,300,66}, x, y)) return 206;
    }
    return -1;
  }
  if (p4lcd::inBtn(bCloseG, x, y)) return gKind == GAME_DELVE ? 204 : 1;
  if (p4lcd::inBtn(bRestart, x, y)) return 2;
  if (p4lcd::inBtn(bAux, x, y)) return 3;
  if (p4lcd::inBtn(bMusic, x, y)) return 21;
  if ((gKind == GAME_DELVE || gKind == GAME_BLACKJACK || gKind == GAME_YAHTZEE || gKind == GAME_TRUCK || ((gKind == GAME_CALLSIGN || gKind == GAME_SIMON) && spkMuted())) && p4lcd::inBtn(bAux2, x, y)) return 20;
  if (gKind == GAME_TRUCK) {
    if (p4lcd::inBtn({748, 420, 120, 40}, x, y)) return 30;
    if (p4lcd::inBtn({876, 420, 124, 40}, x, y)) return 31;
    if (p4lcd::inBtn({748, 466, 120, 40}, x, y)) return 32;
    if (p4lcd::inBtn({876, 466, 124, 40}, x, y)) return 33;
    if (p4lcd::inBtn({748, 384, 252, 32}, x, y)) return 34;   // save haul
  }
  gTapX = x; gTapY = y;
  if (gKind == GAME_SNAKE || gKind == GAME_2048 || gKind == GAME_MAZE || gKind == GAME_ASTEROIDS ||
      gKind == GAME_DELVE || gKind == GAME_INVADERS || gKind == GAME_PONG || gKind == GAME_TETRIS ||
      gKind == GAME_FROGGER || gKind == GAME_LANDER || gKind == GAME_CENTIPEDE || gKind == GAME_GALAGA || gKind == GAME_PIGHOP || gKind == GAME_TRUCK ||
      gKind == GAME_SOKOBAN || gKind == GAME_BOMBER || gKind == GAME_DOODLE)
    for (int i = 0; i < 4; i++) if (p4lcd::inBtn(padBtn[i], x, y)) return 10 + i;
  if (gKind == GAME_MINES && x >= MS_X && y >= MS_Y) {
    int cx = (x - MS_X) / MS_CELL, cy = (y - MS_Y) / MS_CELL;
    if (cx < MS_W && cy < MS_H) return 100 + cy * MS_W + cx;
  }
  if (gKind == GAME_MEMORY && x >= 24 && y >= 64) {
    int cx = (x - 24) / 128, cy = (y - 64) / 108;
    if (cx < MP_COLS && cy < MP_ROWS) return 100 + cy * MP_COLS + cx;
  }
  if (gKind == GAME_CALLSIGN)
    for (int i = 0; i < 4; i++) {
      p4lcd::Btn b = {24 + (i % 2) * 492, 180 + (i / 2) * 130, 468, 110};
      if (p4lcd::inBtn(b, x, y)) return 100 + i;
    }
  if (gKind == GAME_SIMON && x >= 170 && x < 810 && y >= 84 && y < 484)
    return 100 + ((y - 84) / 200) * 2 + ((x - 170) / 230 > 1 ? 1 : (x - 170) / 230);
  if (gKind == GAME_LIGHTS && x >= 210 && x < 650 && y >= 74 && y < 494)
    return 100 + ((y - 74) / 84) * 5 + (x - 210) / 88;
  if (gKind == GAME_CONNECT4 && x >= 120 && x < 680 && y >= 70 && y < 490)
    return 100 + (x - 120) / 80;
  if (gKind == GAME_WHACK && x >= 90 && x < 730 && y >= 84 && y < 498)
    return 100 + ((y - 84) / 138) * 4 + (x - 90) / 160;
  if (gKind == GAME_REVERSI && x >= 150 && x < 590 && y >= 66 && y < 506)
    return 100 + ((y - 66) / 55) * 8 + (x - 150) / 55;
  if (gKind == GAME_TICTAC && x >= 230 && x < 650 && y >= 74 && y < 494)
    return 100 + ((y - 74) / 140) * 3 + (x - 230) / 140;
  if (gKind == GAME_YAHTZEE && x >= 70 && x < 730 && y >= 150 && y < 262)
    return 100 + (x - 70) / 132;
  if (gKind == GAME_HANGMAN && x >= 430 && x < 976 && y >= 200 && y < 488) {
    int i = ((y - 200) / 72) * 7 + (x - 430) / 78; if (i < 26) return 100 + i; }
  if ((gKind == GAME_MISSILE || gKind == GAME_FLAPPY) && x < 760 && y > 60 && y < 510) return 100;
  return -1;
}

void gameAct(int code) {
  if (gKind < 0) return;
  if (gKind != GAME_DELVE && code >= 240 && code <= 245) {
    if (code == 245 && gKind == GAME_TRUCK) { spkToneStop(); gPrevBest = gBest[gKind];
      gEndRecorded = false; gNewBest = false; gOverAt = 0; gOver = gWon = gPaused = false;
      if (tkContinue()) gScreen = GS_PLAY; }
    else if (code == 240) { spkToneStop(); gPrevBest = gBest[gKind];
      gEndRecorded = false; gNewBest = false; gOverAt = 0;
      if (gKind == GAME_TRUCK && gScreen == GS_SPLASH) tkClearSave();   // NEW HAUL replaces the save
      resetGame(); gScreen = GS_PLAY; }
    else if (code == 241) gScreen = GS_SCORES;
    else if (code == 242) gScreen = GS_SPLASH;
    else if (code == 244) gScreen = gOver ? GS_END : GS_SPLASH;
    gameDraw(); return;
  }
  if (gKind == GAME_DELVE && code >= 200) {
    switch (code) {
      case 200: dvCycleDiff(); break;
      case 201: gOver = gWon = false; dvReset(); break;      // new game / try again
      case 202: dvSlotMode = 1; dvScreen = DV_SLOTS; break;  // continue
      case 203: dvScreen = DV_SCORES; break;
      case 204: dvScreen = DV_SPLASH; gOver = false; break;  // back to splash
      case 205: if (dvUsePotion() && dvScreen == DV_BAG && !gOver) dvScreen = DV_PLAY; break; // refused: stay, reason shown
      case 206: dvScreen = dvScreen == DV_SLOTS && dvSlotMode == 1 && gScore == 0 && dvDepth == 1 && dvTurns == 0 ? DV_SPLASH : DV_PLAY; break;
      case 210: case 211: case 212: dvCast(code - 210); break;
      case 230: dvEquipResolve(0); break;
      case 231: dvEquipResolve(1); break;
      case 232: dvEquipResolve(2); break;
      default:
        if (code >= 240 && code < 248 && dvBag[code-240].has) {
          dvPending = dvBag[code-240]; dvPendingFrom = code-240; dvScreen = DV_EQUIP; }
        else if (code >= 250 && code < 254) dvUnequip(code-250);
        break;
      case 220: case 221: case 222:
        if (dvSlotMode == 0) { if (dvSave(code - 220)) dvScreen = DV_PLAY; }
        else dvLoad(code - 220);
        break;
    }
    gameDraw(); return;
  }
  if (gKind == GAME_DELVE && dvScreen == DV_PLAY) {
    if (code == 2) { dvSlotMode = 0; dvScreen = DV_SLOTS; gameDraw(); return; }   // Save
    if (code == 3) { dvMenuMsg = ""; dvScreen = DV_BAG; gameDraw(); return; }      // Bag
    if (code == 20) { dvMenuMsg = ""; dvScreen = DV_MAGIC; gameDraw(); return; }   // Magic
  }
  if (code == 34 && gKind == GAME_TRUCK) {       // SAVE HAUL -> splash with CONTINUE
    if (!gOver && gScore > 0) { tkSaveGame(); gScreen = GS_SPLASH;
      gMsg = "Haul saved - CONTINUE resumes it"; }
    gameDraw(); return; }
  if (code >= 30 && code <= 33 && gKind == GAME_TRUCK) {
    if (!gOver) { if (code == 30) tkFire(); else if (code == 31) tkMissile();
                  else tkDropIt(code == 33); }
    gameDraw(); return; }
  if (code == 21) { bool on = !spkGameMusicOn(); spkGameMusicSetOn(on);
    if (on && gKind == GAME_TRUCK) spkGameMusicPlay("spyhaul.mid");
    else if (on && gKind != GAME_CALLSIGN && gKind != GAME_SIMON) spkGameMusicStart();
    gameDraw(); return; }
  if (code == 2) { spkToneStop(); resetGame(); gameDraw(); return; }
  if (code == 20) {
    if ((gKind == GAME_CALLSIGN || gKind == GAME_SIMON) && spkMuted()) {
      spkSetMuted(false);
      if (gKind == GAME_CALLSIGN) ccPlay(); else smReset();   // replay now audible
    }
    else if (gKind == GAME_BLACKJACK && !bjStand) bjFinish();
    else if (gKind == GAME_BLACKJACK) bjDeal();
    else if (gKind == GAME_YAHTZEE) yzScore();
    else if (gKind == GAME_TRUCK) tkShift(-1);
    gameDraw(); return;
  }
  if (code == 3) {
    switch (gKind) {
      case GAME_MINES: msFlagMode = !msFlagMode; break;
      case GAME_CALLSIGN: ccPlay(); break;
      case GAME_ASTEROIDS: asFire(); spkSfx(2); break;
      case GAME_INVADERS: ivFire(); spkSfx(2); break;
      case GAME_CENTIPEDE: for (auto& sh : ctShot) if (!sh.on) { sh = {54.0f + ctPX * 29 + 14, 64.0f + 14 * 29, 0, -14, 60, true}; break; } break;
      case GAME_GALAGA: for (auto& sh : gdShot) if (!sh.on) { sh = {gdPX, 438, 0, -10, 60, true}; break; } break;
      case GAME_TETRIS: tbDrop(true); break;
      case GAME_BLACKJACK: if (!bjStand) { bjP[bjNP++] = bjDeck[bjAt++];
          if (bjVal(bjP, bjNP) > 21) bjFinish(); } else bjDeal(); break;
      case GAME_YAHTZEE: yzRoll(); break;
      case GAME_FROGGER: fgAI = !fgAI; fgAIAt = millis() + 300;
        gMsg = fgAI ? "AI is driving - good luck, frog" : "Manual control"; break;
      case GAME_FLAPPY: flVY = -8.5f; spkSfx(6); break;
      case GAME_PIGHOP: phFly(); break;
      case GAME_TRUCK: tkShift(1); break;
      case GAME_DELVE: dvCycleDiff(); break;
      case GAME_BOMBER: if (bmBombX < 0) { bmBombX = bmX; bmBombY = bmY; bmBombAt = millis() + 1800; } break;
      case GAME_SNAKE: case GAME_BREAKOUT: gPaused = !gPaused; break;
      default: resetGame(); break;
    }
    gameDraw(); return;
  }
  if (gOver) return;
  if (code >= 10 && code <= 13) {
    int dir = code - 10;   // 0 up 1 left 2 right 3 down
    static const int DX[4] = {0, -1, 1, 0}, DY[4] = {-1, 0, 0, 1};
    switch (gKind) {
      case GAME_SNAKE: { static const int OPP[4] = {3, 2, 1, 0};
        if (dir != OPP[snDir]) snNextDir = dir; } break;
      case GAME_2048: if (t2Move(dir)) gameDraw(); break;
      case GAME_MAZE: mzWant = dir; break;
      case GAME_ASTEROIDS:
        if (dir == 1) asAng -= 0.35f; else if (dir == 2) asAng += 0.35f;
        else if (dir == 0) { asVX += cosf(asAng) * 0.55f; asVY += sinf(asAng) * 0.55f; }
        else asFire();
        break;
      case GAME_DELVE: dvMove(DX[dir], DY[dir]); gameDraw(); break;
      case GAME_INVADERS: ivPX += DX[dir] * 42; if (ivPX < 50) ivPX = 50; if (ivPX > 710) ivPX = 710;
        if (dir == 0) ivFire(); gameDraw(); break;
      case GAME_PONG: pgPY += DY[dir] * 42; if (pgPY < 110) pgPY = 110; if (pgPY > 460) pgPY = 460; gameDraw(); break;
      case GAME_TETRIS:
        if (dir == 1 && !tbHit(tbX - 1, tbY, tbRot)) tbX--;
        else if (dir == 2 && !tbHit(tbX + 1, tbY, tbRot)) tbX++;
        else if (dir == 0 && !tbHit(tbX, tbY, (tbRot + 1) % 4)) tbRot = (tbRot + 1) % 4;
        else if (dir == 3) tbDrop(false);
        gameDraw(); break;
      case GAME_FROGGER: fgAI = false; fgMove(DX[dir], DY[dir]); gameDraw(); break;
      case GAME_PIGHOP: phMove(DX[dir], DY[dir]); gameDraw(); break;
      case GAME_TRUCK:
        if (dir == 0) tkShift(1); else if (dir == 3) tkShift(-1);
        else tkX += DX[dir] * 46;
        if (tkX < TK_ROAD_X + 40) tkX = TK_ROAD_X + 40;
        if (tkX > TK_ROAD_X + TK_ROAD_W - 40) tkX = TK_ROAD_X + TK_ROAD_W - 40;
        gameDraw(); break;
      case GAME_LANDER:
        if (llFuel > 0) { llFuel -= 2;
          if (dir == 0) llVY -= 0.55f; else if (dir == 1) llVX -= 0.35f;
          else if (dir == 2) llVX += 0.35f; else llVY += 0.3f; }
        break;
      case GAME_CENTIPEDE: ctPX += DX[dir]; if (ctPX < 0) ctPX = 0; if (ctPX > 23) ctPX = 23;
        if (dir == 0) gameAct(3); gameDraw(); break;
      case GAME_GALAGA: gdPX += DX[dir] * 42; if (gdPX < 50) gdPX = 50; if (gdPX > 710) gdPX = 710;
        if (dir == 0) gameAct(3); gameDraw(); break;
      case GAME_SOKOBAN: skMove(DX[dir], DY[dir]); gameDraw(); break;
      case GAME_BOMBER: bmMove(DX[dir], DY[dir]); gameDraw(); break;
      case GAME_DOODLE: dhPlayerX += DX[dir] * 42;
        if (dhPlayerX < 40) dhPlayerX = 40; if (dhPlayerX > 720) dhPlayerX = 720;
        gameDraw(); break;
      default: break;
    }
    return;
  }
  if (code >= 100) {
    int cell = code - 100;
    switch (gKind) {
      case GAME_MINES: if (cell < MS_W * MS_H) msTap(cell); break;
      case GAME_MEMORY: if (cell < 24) mpTap(cell); break;
      case GAME_CALLSIGN: if (cell < 4) ccTap(cell); break;
      case GAME_SIMON: if (cell < 4) smTap(cell); break;
      case GAME_LIGHTS: if (cell < 25) loTap(cell); break;
      case GAME_CONNECT4: if (cell < 7) c4Tap(cell); break;
      case GAME_WHACK: if (cell < 12) whTap(cell); break;
      case GAME_REVERSI: if (cell < 64) rvTap(cell); break;
      case GAME_TICTAC: if (cell < 9) ttTap(cell); break;
      case GAME_YAHTZEE: if (cell < 5) yzHold[cell] = !yzHold[cell]; break;
      case GAME_HANGMAN: if (cell < 26) hmTap(cell); break;
      case GAME_MISSILE: mcLaunch(gTapX, gTapY); break;
      case GAME_FROGGER: fgAI = !fgAI; fgAIAt = millis() + 300;
        gMsg = fgAI ? "AI is driving - good luck, frog" : "Manual control"; break;
      case GAME_FLAPPY: flVY = -8.5f; break;
      default: break;
    }
    gameDraw();
  }
}

#endif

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
static const p4lcd::Btn bRestart = {24, 516, 180, 64}, bAux = {220, 516, 200, 64},
                       bCloseG = {860, 516, 140, 64};
// direction pad (Snake / 2048)
static const p4lcd::Btn padBtn[4] = {{856, 116, 96, 84}, {748, 208, 96, 84},
                                     {964 - 96, 208, 96, 84}, {856, 300, 96, 84}};  // up left right down
static const char* GAME_NAMES[GAME_KINDS] = {"Snake", "Breakout", "2048",
                                             "Minesweeper", "Memory Pairs", "Callsign Copy"};

static int gKind = -1;
static bool gOver = false, gWon = false, gPaused = false;
static int gScore = 0, gBest[GAME_KINDS] = {0};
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

// ---------- Snake: 32x18 grid, cell 24 ----------
static const int SN_W = 32, SN_H = 18, SN_CELL = 24, SN_X = 24, SN_Y = 64;
static uint16_t snSeg[SN_W * SN_H];
static int snLen = 0, snHead = 0, snDir = 2, snNextDir = 2, snFood = 0;
static uint32_t snStepAt = 0;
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
  snPlaceFood(); snStepAt = millis() + 160;
}
static void snStep() {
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
  if (ccAnswer.length())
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

// ---------- common ----------
static void resetGame() {
  gOver = gWon = gPaused = false; gScore = 0; gMsg = "";
  switch (gKind) {
    case GAME_SNAKE: snReset(); break;
    case GAME_BREAKOUT: brReset(); break;
    case GAME_2048: t2Reset(); break;
    case GAME_MINES: msReset(); break;
    case GAME_MEMORY: mpReset(); break;
    case GAME_CALLSIGN: ccStreak = 0; ccNewRound(); break;
  }
}
void gameOpen(int kind) {
  if (kind < 0 || kind >= GAME_KINDS) return;
  gKind = kind;
  loadBest();
  resetGame();
  Serial.printf("[games] open %s\n", GAME_NAMES[gKind]);
  gameDraw();
}
void gameClose() {
  if (gKind == GAME_CALLSIGN) spkToneStop();   // unconditional: no Morse left playing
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
  else
    snprintf(b, sizeof b, "Score %d   Best %d", gScore, gBest[gKind]);
  p4lcd::text(1000 - p4lcd::textW(b, F_INFO), 16, b, F_INFO, ACCENT, BLACK);
  if (gMsg.length())
    p4lcd::text(24, 478, gMsg.c_str(), F_INFO, gWon ? ACCENT : WARN, BLACK, 1, 976);
  p4lcd::button(bRestart, "Restart", F_BTN, FACE, INK, EDGE);
  const char* aux = gKind == GAME_MINES ? (msFlagMode ? "Flag: ON" : "Flag: OFF")
                  : gKind == GAME_CALLSIGN ? "Play again"
                  : (gKind == GAME_SNAKE || gKind == GAME_BREAKOUT) ? (gPaused ? "Resume" : "Pause")
                  : "New game";
  p4lcd::button(bAux, aux, F_BTN, gKind == GAME_MINES && msFlagMode ? ACCENT : FACE,
                gKind == GAME_MINES && msFlagMode ? BLACK : INK, EDGE);
  p4lcd::button(bCloseG, "Close", F_BTN, FACE, INK, EDGE);
}

void gameDraw() {
  if (gKind < 0) return;
  p4lcd::Batch batch;
  p4lcd::mirrorOn = false;
  p4lcd::fill(0, 0, p4lcd::W, p4lcd::H, BG);
  switch (gKind) {
    case GAME_SNAKE: {
      p4lcd::fill(SN_X - 4, SN_Y - 4, SN_W * SN_CELL + 8, SN_H * SN_CELL + 8, PLATE, false);
      int fx = SN_X + (snFood % SN_W) * SN_CELL, fy = SN_Y + (snFood / SN_W) * SN_CELL;
      p4lcd::discAA(fx + 12, fy + 12, 9, 0xF800);
      for (int i = snLen - 1; i >= 0; i--) {
        int c = snSeg[(snHead - i + SN_W * SN_H) % (SN_W * SN_H)];
        int x = SN_X + (c % SN_W) * SN_CELL, y = SN_Y + (c / SN_W) * SN_CELL;
        p4lcd::roundRect(x + 1, y + 1, SN_CELL - 2, SN_CELL - 2, 6, i == 0 ? 0xFFE0 : ACCENT);
      }
      drawPad();
      p4lcd::text(748, 420, "Eat the red dot.", F_INFO, DIM, BG);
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
      p4lcd::text(24, 116, "20 WPM, Farnsworth spacing. Play again replays it.", F_INFO, DIM, BG);
      for (int i = 0; i < 4; i++) {
        p4lcd::Btn b = {24 + (i % 2) * 492, 180 + (i / 2) * 130, 468, 110};
        p4lcd::roundRect(b.x, b.y, b.w, b.h, 16, EDGE);
        p4lcd::roundRect(b.x + 3, b.y + 3, b.w - 6, b.h - 6, 14, FACE);
        p4lcd::text(b.x + (b.w - p4lcd::textW(ccChoice[i].c_str(), F_TITLE, 2)) / 2, b.y + 30,
                    ccChoice[i].c_str(), F_TITLE, INK, FACE, 2);
      }
      break; }
  }
  drawHeader();
}

void gameTick() {
  if (gKind < 0 || gOver || gPaused) return;
  uint32_t now = millis();
  if (gKind == GAME_SNAKE && now >= snStepAt) {
    int speed = 160 - gScore / 10 * 4;
    if (speed < 70) speed = 70;
    snStepAt = now + speed;
    snStep();
    gameDraw();
  } else if (gKind == GAME_BREAKOUT && now - brFrameAt >= 16) {
    brFrameAt = now;
    int x, y;
    if (p4lcd::touchPanel(x, y) && y > 64 && y < 510) brPaddleX = x;   // finger steers paddle
    if (brPaddleX < 99) brPaddleX = 99;
    if (brPaddleX > 925) brPaddleX = 925;
    brStep();
    brStep();   // 2 substeps: smooth ball at 60 fps tick
    gameDraw();
  } else if (gKind == GAME_MEMORY && mpFlipAt && now >= mpFlipAt) {
    mpState[mpFirst] = mpState[mpSecond] = 0;
    mpFirst = mpSecond = -1; mpFlipAt = 0;
    gameDraw();
  }
}

int gameHit(int x, int y) {
  if (gKind < 0) return -1;
  if (p4lcd::inBtn(bCloseG, x, y)) return 1;
  if (p4lcd::inBtn(bRestart, x, y)) return 2;
  if (p4lcd::inBtn(bAux, x, y)) return 3;
  if (gKind == GAME_SNAKE || gKind == GAME_2048)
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
  return -1;
}

void gameAct(int code) {
  if (gKind < 0) return;
  if (code == 2) { spkToneStop(); resetGame(); gameDraw(); return; }
  if (code == 3) {
    if (gKind == GAME_MINES) msFlagMode = !msFlagMode;
    else if (gKind == GAME_CALLSIGN) ccPlay();
    else if (gKind == GAME_SNAKE || gKind == GAME_BREAKOUT) gPaused = !gPaused;
    else { resetGame(); }
    gameDraw(); return;
  }
  if (gOver) return;
  if (code >= 10 && code <= 13) {
    int dir = code - 10;
    if (gKind == GAME_SNAKE) {
      static const int OPP[4] = {3, 2, 1, 0};
      if (dir != OPP[snDir]) snNextDir = dir;
    } else if (gKind == GAME_2048) {
      if (t2Move(dir)) gameDraw();
    }
    return;
  }
  if (code >= 100) {
    int cell = code - 100;
    if (gKind == GAME_MINES && cell < MS_W * MS_H) msTap(cell);
    else if (gKind == GAME_MEMORY && cell < 24) mpTap(cell);
    else if (gKind == GAME_CALLSIGN && cell < 4) ccTap(cell);
    gameDraw();
  }
}
#endif

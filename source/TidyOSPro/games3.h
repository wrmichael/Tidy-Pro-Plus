// ====================================================================== Realm's Hold
// A small real-time strategy game, after the user's Realmshold: The Frontier War. The Aldenmoor Legion (you,
// bottom left) against the Skarn Clan (top right). Peasants mine gold and chop wood and put up farms,
// barracks and towers; the town hall trains peasants, the barracks footmen and archers. The Skarn raid you
// from about the 3 minute mark, bigger each time. Knock down their great hall to win; lose yours and it's over.
//
// One screen, no scrolling: 30 x 22 tiles of 16 px, and a side panel. Units walk on a breadth-first-search
// distance field (660 tiles: cheap), and don't block each other. Everything is a few KB.
//
// Mouse: click one of yours to pick it, drag a box to pick several. Right-click where to go - the ground to
// move, a Skarn to attack, gold or trees to gather (a left-click on a Skarn, gold or trees does it too; a
// left-click on open ground lets go of the pick and starts a new one). The panel's
// buttons train and build. Keys: Esc lets go of the selection, H picks your town hall.

class RealmBoard : public Board {
  static const int TS = 16, MW = 30, MH = 22, FW = MW * TS, FH = MH * TS, PW = 120;
  enum Tile : uint8_t { GRASS = 0, TREE = 1, MINE = 2, ROCK = 3 };
  enum UType : uint8_t { PEASANT, FOOTMAN, ARCHER, PEON, GRUNT, TROLL, OGRE, NUT };
  enum BType : uint8_t { HALL, FARM, BARRACKS, TOWER, NBT };
  enum State : uint8_t { IDLE, MOVE, ATTACK, GATHER, MINING, RETURNING, BUILDGO, BUILDING };
  struct UInfo { const char * name; char letter; int hp, dmg, range, cool, gold, wood, time; };
  struct BInfo { const char * name; const char * tag; int size, hp, gold, wood, time; };
  static const UInfo & ui(int t) {
    static const UInfo U[NUT] = {
      { "Peasant", 'P', 30, 2, 1, 12, 50, 0, 60 },  { "Footman", 'F', 60, 6, 1, 10, 80, 10, 90 },
      { "Archer", 'A', 40, 5, 4, 14, 60, 30, 90 },  { "Peon", 'p', 30, 2, 1, 12, 50, 0, 60 },
      { "Grunt", 'G', 70, 7, 1, 11, 80, 10, 90 },   { "Troll", 'T', 40, 6, 4, 15, 60, 30, 90 },
      { "Ogre", 'O', 110, 9, 1, 13, 0, 0, 0 } };      // the wild ones (side 2): they fight everybody
    return U[t];
  }
  static const BInfo & bi(int t) {
    static const BInfo B[NBT] = { { "Town hall", "HALL", 3, 600, 0, 0, 0 }, { "Farm", "FARM", 2, 200, 60, 30, 100 },
                                  { "Barracks", "BARR", 2, 400, 120, 60, 150 }, { "Tower", "TWR", 2, 250, 80, 80, 120 } };
    return B[t];
  }
  struct Unit { bool alive; uint8_t type, side, state, carry, carryAmt, sel; int16_t x, y, hp; int8_t tKind; int8_t tIdx;
                uint8_t gx, gy; int8_t nx, ny; uint16_t timer; uint8_t cool, rx, ry, bt, bx, by; bool ordered; };
  struct Bld { bool alive; uint8_t type, side, tx, ty, sel; int16_t hp; uint16_t prog; int8_t train; uint16_t trainT; uint8_t cool; };
  static const int NU = 48, NB = 24;
  Unit u[NU];
  Bld b[NB];
  uint8_t map[MH][MW], occ[MH][MW], res[MH][MW];        // tiles; building index + 1; wood / gold left (x10)
  uint8_t dist[MH][MW];
  uint16_t fq[MW * MH];                                   // the search queue (part of the game, not kept when it's closed)
public:
  int level = 1;                                      // the Skarn: 0 easy, 1 medium, 2 hard (New game asks)
  bool help = false;                                  // the "How to play" page is up (the game waits behind it)
  void showHelp(bool on) { if (help == on) return; help = on; dragging = false; moveOnUp = false; panelSig = -1; repaint(); if (!on) report(""); }
private:
  int gold[2], wood[2], ticks = 0, kills = 0, raidAt = 0, wave = 0, aiTick = 0, wildAt = 0, wildN = 0;
  bool over = false;
  int placing = -1;                                       // a building waiting to be placed (from the panel)
  bool dragging = false, moveOnUp = false; int dx0 = 0, dy0 = 0, dx1 = 0, dy1 = 0;
  int panelSig = -1;
  // the ICBM (a tower of yours, 1900 gold): aim with a crosshair, then a missile flies, strikes, and a
  // mushroom cloud goes up. Everything near the blast - anyone's people, buildings, trees - is hit.
  static const int NUKE_GOLD = 1900, NUKE_R = 52, NK_FLY = 70, NK_BOOM = 60;   // (ticks of 0.1 s: a 7-second flight)
  int nukeAim = -1, aimX = 0, aimY = 0;                 // a tower waiting for a target; the crosshair
  int nkT = 0, nkX0 = 0, nkY0 = 0, nkX1 = 0, nkY1 = 0;  // in flight
  int boomT = 0, boomX = 0, boomY = 0;                  // the strike and its cloud
  Rect aimRect() const { return Rect(aimX - NUKE_R - 2, aimY - NUKE_R - 2, aimX + NUKE_R + 2, aimY + NUKE_R + 2); }
  Rect flyRect() const { return Rect(imin(nkX0, nkX1) - 8, imax(0, imin(nkY0, nkY1) - 96), imax(nkX0, nkX1) + 8, imax(nkY0, nkY1) + 8); }
  Rect boomRect() const { return Rect(boomX - NUKE_R - 6, boomY - 100, boomX + NUKE_R + 6, boomY + NUKE_R + 6); }
  void launch(int x, int y) {
    Bld & t = b[nukeAim];
    nukeAim = -1;
    dirty(aimRect());
    if (!t.alive || gold[0] < NUKE_GOLD) { report("The launch was called off."); return; }
    gold[0] -= NUKE_GOLD;
    nkX0 = t.tx * TS + TS; nkY0 = t.ty * TS; nkX1 = x; nkY1 = y; nkT = NK_FLY;
    report("ICBM away!");
  }
  void detonate() {
    boomX = nkX1; boomY = nkY1; boomT = NK_BOOM;
    for (int j = 0; j < NU; ++j) if (u[j].alive) {
      int dx = u[j].x - boomX, dy = u[j].y - boomY;
      if (dx * dx + dy * dy <= NUKE_R * NUKE_R) hurtUnit(j, 9999, -1);
    }
    for (int j = 0; j < NB; ++j) if (b[j].alive) {
      int s = bi(b[j].type).size, cx = b[j].tx * TS + s * TS / 2, cy = b[j].ty * TS + s * TS / 2, dx = cx - boomX, dy = cy - boomY;
      int r = NUKE_R + s * TS / 2;
      if (dx * dx + dy * dy <= r * r) hurtBld(j, 500);   // most go; a town hall (600) is left standing, badly hurt
    }
    for (int y = imax(0, (boomY - NUKE_R) / TS); y <= imin(MH - 1, (boomY + NUKE_R) / TS); ++y)
      for (int x = imax(0, (boomX - NUKE_R) / TS); x <= imin(MW - 1, (boomX + NUKE_R) / TS); ++x) {
        int dx = x * TS + TS / 2 - boomX, dy = y * TS + TS / 2 - boomY;
        if (map[y][x] == TREE && dx * dx + dy * dy <= NUKE_R * NUKE_R) { map[y][x] = GRASS; res[y][x] = 0; }
      }
    report("Direct hit!");
    dirty(boomRect());
  }
  void paintNuke(Canvas * cv, int ox, int oy) {
    if (nukeAim >= 0) {                                 // the crosshair, with the blast's reach
      cv->setPenColor(T.accent);
      cv->drawEllipse(ox + aimX, oy + aimY, NUKE_R * 2, NUKE_R * 2);
      cv->drawEllipse(ox + aimX, oy + aimY, 14, 14);
      cv->drawLine(ox + aimX - NUKE_R, oy + aimY, ox + aimX - 4, oy + aimY); cv->drawLine(ox + aimX + 4, oy + aimY, ox + aimX + NUKE_R, oy + aimY);
      cv->drawLine(ox + aimX, oy + aimY - NUKE_R, ox + aimX, oy + aimY - 4); cv->drawLine(ox + aimX, oy + aimY + 4, ox + aimX, oy + aimY + NUKE_R);
    }
    if (nkT) {                                          // the missile: up in an arc and down on the target
      auto at = [&](int f, int & mx, int & my) { mx = nkX0 + (nkX1 - nkX0) * f / NK_FLY; my = nkY0 + (nkY1 - nkY0) * f / NK_FLY - 90 * 4 * f * (NK_FLY - f) / (NK_FLY * NK_FLY); };   // a high, slow arc
      int f = NK_FLY - nkT, mx, my, tx, ty;
      at(f, mx, my); at(imax(0, f - 8), tx, ty);
      cv->setPenColor(T.shadow); cv->drawLine(ox + tx, oy + ty, ox + mx, oy + my);        // smoke trail
      cv->setBrushColor(T.text); cv->fillEllipse(ox + mx, oy + my, 6, 6);
      cv->setPenColor(T.accent); cv->drawEllipse(ox + mx, oy + my, 9, 9);
      cv->drawLine(ox + nkX1 - 6, oy + nkY1, ox + nkX1 + 6, oy + nkY1); cv->drawLine(ox + nkX1, oy + nkY1 - 6, ox + nkX1, oy + nkY1 + 6);
    }
    if (boomT) {
      int f = NK_BOOM - boomT, cx = ox + boomX, cy = oy + boomY;
      if (f < 6) {                                      // the flash: a fireball spreading out
        int r = NUKE_R * (f + 1) / 6;
        cv->setBrushColor(f & 1 ? T.win : T.accent); cv->fillEllipse(cx, cy, r * 2, r * 2);
        cv->setPenColor(T.text); cv->drawEllipse(cx, cy, r * 2, r * 2);
      } else {                                          // the mushroom cloud rising
        int rise = imin(60, (f - 6) * 2), cw = 30 + imin(30, f - 6);            // rising slowly
        cv->setBrushColor(T.shadow); cv->fillEllipse(cx, cy, NUKE_R * 2, 20);                  // scorched ground
        cv->setBrushColor(T.face);  cv->fillRectangle(cx - 6, cy - rise, cx + 6, cy);          // the stem
        cv->setPenColor(T.text); cv->drawLine(cx - 6, cy - rise, cx - 6, cy); cv->drawLine(cx + 6, cy - rise, cx + 6, cy);
        cv->setBrushColor(T.accent); cv->fillEllipse(cx, cy - rise, cw * 2, cw);               // the cap
        cv->setBrushColor(T.win); cv->fillEllipse(cx, cy - rise - cw / 4, cw, cw / 3);
        cv->setPenColor(T.text); cv->drawEllipse(cx, cy - rise, cw * 2, cw);
        cv->setBrushColor(T.face); cv->fillEllipse(cx, cy - rise / 3, 26, 8);                  // a ring round the stem
        cv->drawEllipse(cx, cy - rise / 3, 26, 8);
      }
    }
  }
  // ---- what you see of the fighting: arrows in flight, sword swings, tower bullets (a short while each)
  enum FxKind : uint8_t { FX_ARROW, FX_SWORD, FX_BULLET };
  struct Fx { uint8_t kind, t, len; int16_t x0, y0, x1, y1; };
  static const int NFX = 16;
  Fx fx[NFX] = {};
  Rect fxRect(const Fx & f) const { return Rect(imin(f.x0, f.x1) - 14, imin(f.y0, f.y1) - 14, imax(f.x0, f.x1) + 14, imax(f.y0, f.y1) + 14); }
  void addFx(int kind, int x0, int y0, int x1, int y1, int len) {
    int k = 0;
    for (int i = 0; i < NFX; ++i) { if (!fx[i].t) { k = i; break; } if (fx[i].t < fx[k].t) k = i; }
    if (fx[k].t) dirty(fxRect(fx[k]));
    fx[k] = { (uint8_t)kind, (uint8_t)len, (uint8_t)len, (int16_t)x0, (int16_t)y0, (int16_t)x1, (int16_t)y1 };
    dirty(fxRect(fx[k]));
  }
  void fxTick() { for (int i = 0; i < NFX; ++i) if (fx[i].t) { dirty(fxRect(fx[i])); --fx[i].t; } }
  void paintFx(Canvas * cv, int ox, int oy) {
    for (int i = 0; i < NFX; ++i) if (fx[i].t) {
      const Fx & f = fx[i];
      float p = (float)(f.len - f.t + 1) / f.len, dx = f.x1 - f.x0, dy = f.y1 - f.y0, d = sqrtf(dx * dx + dy * dy);
      float ux = d > 0 ? dx / d : 1, uy = d > 0 ? dy / d : 0;
      if (f.kind == FX_ARROW) {                         // a shaft with a head, flying from archer to target
        int hx = ox + f.x0 + (int)(dx * p), hy = oy + f.y0 + (int)(dy * p);
        int tx = hx - (int)(ux * 9), ty = hy - (int)(uy * 9);
        cv->setPenColor(T.text); cv->drawLine(tx, ty, hx, hy);
        cv->drawLine(hx, hy, hx - (int)(ux * 3 - uy * 3), hy - (int)(uy * 3 + ux * 3));
        cv->drawLine(hx, hy, hx - (int)(ux * 3 + uy * 3), hy - (int)(uy * 3 - ux * 3));
        cv->setPenColor(T.accent); cv->drawLine(tx, ty, tx - (int)(ux * 2 - uy * 2), ty - (int)(uy * 2 + ux * 2));
      } else if (f.kind == FX_SWORD) {                  // a blade swinging through toward the target
        float a = atan2f(dy, dx) + (p - 0.5f) * 1.8f, ca = cosf(a), sa = sinf(a);
        int bx = ox + f.x0 + (int)(ca * 5), by = oy + f.y0 + (int)(sa * 5), ex = ox + f.x0 + (int)(ca * 15), ey = oy + f.y0 + (int)(sa * 15);
        cv->setPenColor(T.text); cv->drawLine(bx, by, ex, ey); cv->drawLine(bx + (int)(-sa), by + (int)(ca), ex + (int)(-sa), ey + (int)(ca));
        cv->setPenColor(T.accent); cv->drawLine(bx - (int)(sa * 3), by + (int)(ca * 3), bx + (int)(sa * 3), by - (int)(ca * 3));   // the guard
      } else {                                          // tower bullets: a quick tracer and a puff where it hits
        int hx = ox + f.x0 + (int)(dx * p), hy = oy + f.y0 + (int)(dy * p);
        cv->setPenColor(T.accent); cv->drawLine(hx - (int)(ux * 7), hy - (int)(uy * 7), hx, hy);
        cv->setBrushColor(T.text); cv->fillRectangle(hx - 1, hy - 1, hx + 1, hy + 1);
        if (f.t == 1) { cv->setPenColor(T.text); cv->drawEllipse(ox + f.x1, oy + f.y1, 7, 7); }
      }
    }
  }
  struct Btn { Rect r; int what; };                       // the panel's buttons this frame
  Btn btns[6]; int nbtn = 0;

public:
  RealmBoard(uiWindow * p, Point pos) : Board(p, pos, Size(FW + PW + 2, FH + 2)) {}

  // Save game / Load game (the buttons over the board): the whole game in one small file (about 4 KB)
  struct SaveHead { uint32_t magic; int32_t level, gold[2], wood[2], ticks, kills, raidAt, wave, aiTick, wildAt, wildN; uint16_t su, sb; };
  static std::string savePath() { return dataPath("realm.sav"); }
  static bool haveSave() { FILE * f = fopen(savePath().c_str(), "rb"); if (f) fclose(f); return f != nullptr; }
  bool saveGame() {
    if (over) return false;
    std::string p = savePath();
    FILE * f = fopen(p.c_str(), "wb");
    if (!f) return false;
    SaveHead h = { 0x4D4C5232, level, { gold[0], gold[1] }, { wood[0], wood[1] }, ticks, kills, raidAt, wave, aiTick, wildAt, wildN, (uint16_t)sizeof(u), (uint16_t)sizeof(b) };
    bool ok = fwrite(&h, sizeof(h), 1, f) == 1 && fwrite(u, sizeof(u), 1, f) == 1 && fwrite(b, sizeof(b), 1, f) == 1
              && fwrite(map, sizeof(map), 1, f) == 1 && fwrite(occ, sizeof(occ), 1, f) == 1 && fwrite(res, sizeof(res), 1, f) == 1;
    ok = (fclose(f) == 0) && ok;
    if (!ok) remove(p.c_str());
    return ok;
  }
  bool loadGame() {
    FILE * f = fopen(savePath().c_str(), "rb");
    if (!f) return false;
    SaveHead h;
    bool ok = fread(&h, sizeof(h), 1, f) == 1 && h.magic == 0x4D4C5232 && h.su == sizeof(u) && h.sb == sizeof(b);
    if (ok) {                                           // (the head is checked before anything of this game is touched)
      stopTimer();
      ok = fread(u, sizeof(u), 1, f) == 1 && fread(b, sizeof(b), 1, f) == 1 && fread(map, sizeof(map), 1, f) == 1
           && fread(occ, sizeof(occ), 1, f) == 1 && fread(res, sizeof(res), 1, f) == 1;
      if (!ok) { fclose(f); newGame(); return false; }  // cut short: a fresh game, not half of each
      level = h.level < 0 || h.level > 2 ? 1 : h.level;
      gold[0] = h.gold[0]; gold[1] = h.gold[1]; wood[0] = h.wood[0]; wood[1] = h.wood[1];
      ticks = h.ticks; kills = h.kills; raidAt = h.raidAt; wave = h.wave; aiTick = h.aiTick; wildAt = h.wildAt; wildN = h.wildN;
      over = false; placing = -1; dragging = false; panelSig = -1; nukeAim = -1; nkT = 0; boomT = 0; memset(fx, 0, sizeof(fx));
      for (int i = 0; i < NU; ++i) { u[i].sel = 0; if (u[i].type >= NUT) u[i].alive = false; }
      for (int i = 0; i < NB; ++i) { b[i].sel = 0; if (b[i].type >= NBT) b[i].alive = false; }
      startTimer(100);
      repaint();
    }
    fclose(f);
    return ok;
  }

  // ---- the map
  bool inMap(int x, int y) const { return x >= 0 && y >= 0 && x < MW && y < MH; }
  bool walk(int x, int y) const { return inMap(x, y) && map[y][x] == GRASS && !occ[y][x]; }
  void newGame() override {
    memset(u, 0, sizeof(u)); memset(b, 0, sizeof(b)); memset(occ, 0, sizeof(occ)); memset(res, 0, sizeof(res));
    memset(map, GRASS, sizeof(map));
    gold[0] = 200; wood[0] = 100;   // (you start with a hall, a farm, barracks and two peasants, like them)
    // the Skarn by difficulty (0 easy, 1 medium, 2 hard): what they start with, and when the first raid comes
    static const int G1[3] = { 150, 300, 500 }, W1[3] = { 80, 150, 250 }, RAID1[3] = { 2700, 1800, 1200 };
    gold[1] = G1[level]; wood[1] = W1[level];
    ticks = 0; kills = 0; wave = 0; aiTick = 0; raidAt = RAID1[level];
    wildAt = 1500 + esp_random() % 900; wildN = 0;       // the first ogres: 2:30 to 4:00 in
    over = false; placing = -1; dragging = false; nukeAim = -1; nkT = 0; boomT = 0; memset(fx, 0, sizeof(fx));
    // forests: a belt across the middle with gaps, clumps by each base, a few loose trees
    for (int i = 0; i < 150; ++i) {
      int x = esp_random() % MW, y = esp_random() % MH;
      int band = abs((x - MW / 2) + (y - MH / 2));          // the diagonal between the bases
      bool forest = band < 3 && (esp_random() % 3) != 0 && !(x >= 12 && x <= 17);
      bool clump = (x < 6 && y < 7) || (x > 23 && y > 15);
      if (forest || clump || (esp_random() % 6) == 0) { map[y][x] = TREE; res[y][x] = 4 + esp_random() % 3; }
    }
    for (int y = 9; y <= 12; ++y) for (int x = 13; x <= 16; ++x) { map[y][x] = (x == 13 || x == 16) && y > 9 && y < 12 ? ROCK : GRASS; }
    auto clear = [&](int x0, int y0, int w, int h) { for (int y = y0; y < y0 + h; ++y) for (int x = x0; x < x0 + w; ++x) if (inMap(x, y)) map[y][x] = GRASS; };
    clear(0, 12, 12, 10); clear(18, 0, 12, 10);
    auto mine = [&](int x, int y) { for (int j = 0; j < 2; ++j) for (int i = 0; i < 2; ++i) { map[y + j][x + i] = MINE; res[y + j][x + i] = 250; } };
    mine(8, 18); mine(20, 2);
    // woods close to each town hall, so the first wood isn't a long walk
    auto trees = [&](int x0, int y0, int w, int h) { for (int y = y0; y < y0 + h; ++y) for (int x = x0; x < x0 + w; ++x) if (inMap(x, y) && map[y][x] == GRASS) { map[y][x] = TREE; res[y][x] = 4 + esp_random() % 3; } };
    trees(0, 13, 2, 9); trees(2, 21, 5, 1); trees(9, 13, 3, 2);          // yours: west edge, south edge, a copse to the north-east
    trees(28, 0, 2, 9); trees(23, 0, 5, 1); trees(18, 7, 3, 2);          // theirs, the same
    addBld(HALL, 0, 2, 17, true);
    addBld(FARM, 0, 5, 14, true);
    addBld(BARRACKS, 0, 2, 14, true);                // you start with barracks too, like them
    addBld(HALL, 1, 25, 2, true);
    addBld(BARRACKS, 1, 22, 6, true);
    addBld(FARM, 1, 27, 7, true);
    for (int i = 0; i < 2; ++i) addUnit(PEASANT, 0, 6 + i, 16);
    for (int i = 0; i < (level == 2 ? 4 : 3); ++i) addUnit(PEON, 1, 23 + i, 5);
    for (int i = 0; i < NU; ++i) if (u[i].alive && u[i].side == 1) orderGatherNearest(i, MINE);
    panelSig = -1;
    startTimer(100);
    repaint();
    report("");
  }
  int addBld(int t, int side, int x, int y, bool done) {
    for (int i = 0; i < NB; ++i) if (!b[i].alive) {
      Bld & k = b[i]; memset(&k, 0, sizeof(k));
      k.alive = true; k.type = t; k.side = side; k.tx = x; k.ty = y; k.train = -1;
      k.prog = done ? bi(t).time : 0; k.hp = done ? bi(t).hp : bi(t).hp / 10;
      int s = bi(t).size;
      for (int j = 0; j < s; ++j) for (int q = 0; q < s; ++q) if (inMap(x + q, y + j)) { occ[y + j][x + q] = i + 1; map[y + j][x + q] = GRASS; }
      dirtyB(i);
      return i;
    }
    return -1;
  }
  int addUnit(int t, int side, int tx, int ty) {
    for (int i = 0; i < NU; ++i) if (!u[i].alive) {
      Unit & k = u[i]; memset(&k, 0, sizeof(k));
      k.alive = true; k.type = t; k.side = side; k.hp = ui(t).hp; k.tKind = 0; k.nx = -1;
      k.x = tx * TS + TS / 2; k.y = ty * TS + TS / 2; k.gx = tx; k.gy = ty;
      dirtyU(i);
      return i;
    }
    return -1;
  }
  bool built(int i) const { return b[i].prog >= bi(b[i].type).time; }
  int food(int side) const { int n = 0; for (int i = 0; i < NU; ++i) if (u[i].alive && u[i].side == side) ++n; return n; }
  int foodCap(int side) const {
    int c = 0;
    for (int i = 0; i < NB; ++i) if (b[i].alive && b[i].side == side && built(i)) c += b[i].type == HALL ? 5 : b[i].type == FARM ? 4 : 0;
    return imin(c, 24);
  }
  bool isWorker(int t) const { return t == PEASANT || t == PEON; }

  // ---- getting about: a distance field from the goal (all tiles next to a footprint, or one tile)
  void field(int x0, int y0, int w, int h, bool adjacent) {
    memset(dist, 255, sizeof(dist));
    uint16_t * q = fq;
    int qh = 0, qt = 0;
    auto push = [&](int x, int y) { if (inMap(x, y) && dist[y][x] == 255 && walk(x, y)) { dist[y][x] = 0; q[qt++] = y * MW + x; } };
    if (adjacent) { for (int y = y0 - 1; y <= y0 + h; ++y) for (int x = x0 - 1; x <= x0 + w; ++x) if (x < x0 || x >= x0 + w || y < y0 || y >= y0 + h) push(x, y); }
    else push(x0, y0);
    if (!qt && !adjacent) { dist[y0][x0] = 0; q[qt++] = y0 * MW + x0; }   // (a goal on a blocked tile: walk up to it)
    while (qh < qt) {
      int c = q[qh++], x = c % MW, y = c / MW, d = dist[y][x];
      if (d >= 250) continue;
      static const int8_t DX[4] = { 1, -1, 0, 0 }, DY[4] = { 0, 0, 1, -1 };
      for (int k = 0; k < 4; ++k) { int a = x + DX[k], e = y + DY[k]; if (inMap(a, e) && dist[e][a] == 255 && walk(a, e)) { dist[e][a] = d + 1; q[qt++] = e * MW + a; } }
    }
  }
  // the next tile toward the goal (diagonals when both sides are open); false when there or no way
  bool step(Unit & k, int x0, int y0, int w, int h, bool adjacent) {
    int tx = k.x / TS, ty = k.y / TS;
    field(x0, y0, w, h, adjacent);
    if (dist[ty][tx] == 0) return false;
    int best = dist[ty][tx], bx = -1, by = -1;
    for (int dy = -1; dy <= 1; ++dy) for (int dx = -1; dx <= 1; ++dx) {
      if (!dx && !dy) continue;
      int a = tx + dx, e = ty + dy;
      if (!inMap(a, e) || dist[e][a] == 255) continue;
      if (dx && dy && (!walk(tx + dx, ty) || !walk(tx, ty + dy))) continue;
      int d = dist[e][a];
      if (d < best || (d == best && bx < 0 && best == 255)) { best = d; bx = a; by = e; }
    }
    if (bx < 0) return false;
    k.nx = bx; k.ny = by;
    return true;
  }
  void goToward(int i, int x0, int y0, int w, int h, bool adjacent) {
    Unit & k = u[i];
    if (k.nx < 0) { if (!step(k, x0, y0, w, h, adjacent)) return; }
    int cx = k.nx * TS + TS / 2, cy = k.ny * TS + TS / 2;
    dirtyU(i);
    int sp = 2;
    k.x += cx > k.x ? imin(sp, cx - k.x) : -imin(sp, k.x - cx);
    k.y += cy > k.y ? imin(sp, cy - k.y) : -imin(sp, k.y - cy);
    if (k.x == cx && k.y == cy) k.nx = -1;
    dirtyU(i);
  }
  bool atGoal(int i, int x0, int y0, int w, int h) {         // next to (or on, for range) a footprint
    int tx = u[i].x / TS, ty = u[i].y / TS;
    return u[i].nx < 0 && tx >= x0 - 1 && tx <= x0 + w && ty >= y0 - 1 && ty <= y0 + h && u[i].x % TS == TS / 2 && u[i].y % TS == TS / 2;
  }
  int chebyshev(int i, int x0, int y0, int w, int h) {
    int tx = u[i].x / TS, ty = u[i].y / TS;
    int dx = tx < x0 ? x0 - tx : tx >= x0 + w ? tx - (x0 + w - 1) : 0;
    int dy = ty < y0 ? y0 - ty : ty >= y0 + h ? ty - (y0 + h - 1) : 0;
    return imax(dx, dy);
  }

  // ---- orders
  void orderMove(int i, int tx, int ty) { Unit & k = u[i]; k.state = MOVE; k.gx = tx; k.gy = ty; k.tKind = 0; k.nx = -1; k.ordered = true; }
  void orderAttack(int i, int kind, int idx) { Unit & k = u[i]; k.state = ATTACK; k.tKind = kind; k.tIdx = idx; k.nx = -1; }
  void orderGather(int i, int rx, int ry) { Unit & k = u[i]; k.state = GATHER; k.rx = rx; k.ry = ry; k.nx = -1; }
  bool orderGatherNearest(int i, int tile) {
    int tx = u[i].x / TS, ty = u[i].y / TS, bd = 1 << 30, fx = -1, fy = -1;
    for (int y = 0; y < MH; ++y) for (int x = 0; x < MW; ++x) if (map[y][x] == tile && res[y][x]) {
      int d = (x - tx) * (x - tx) + (y - ty) * (y - ty);
      if (d < bd) { bd = d; fx = x; fy = y; }
    }
    if (fx < 0) { u[i].state = IDLE; return false; }
    orderGather(i, fx, fy);
    return true;
  }
  int hallOf(int side, int ux, int uy) {
    int best = -1, bd = 1 << 30;
    for (int i = 0; i < NB; ++i) if (b[i].alive && b[i].side == side && b[i].type == HALL && built(i)) {
      int d = (b[i].tx - ux) * (b[i].tx - ux) + (b[i].ty - uy) * (b[i].ty - uy);
      if (d < bd) { bd = d; best = i; }
    }
    return best;
  }

  // ---- damage
  void hurtUnit(int i, int d, int by) {
    Unit & k = u[i];
    k.hp -= d; dirtyU(i);
    if (k.hp <= 0) {
      k.alive = false;
      if (k.side) ++kills;
      dirtyU(i);
      return;
    }
    if (k.state == IDLE || (k.state == MOVE && !k.ordered) || isWorker(k.type)) {   // fight back (workers too, if cornered)
      if (by >= 0 && !(isWorker(k.type) && k.state >= GATHER)) orderAttack(i, 1, by);
    }
  }
  void hurtBld(int i, int d) {
    Bld & k = b[i];
    k.hp -= d; dirtyB(i);
    if (k.hp <= 0) {
      int s = bi(k.type).size;
      for (int j = 0; j < s; ++j) for (int q = 0; q < s; ++q) if (inMap(k.tx + q, k.ty + j)) occ[k.ty + j][k.tx + q] = 0;
      k.alive = false;
      if (k.side == 1) kills += 3;
      dirtyB(i);
      if (k.type == HALL) {
        bool any = false;
        for (int n = 0; n < NB; ++n) if (b[n].alive && b[n].side == k.side && b[n].type == HALL) any = true;
        if (!any) endGame(k.side == 1);
      }
    }
  }
  void endGame(bool won) {
    over = true;
    stopTimer();
    int score = kills * 10 + (won ? 1000 + imax(0, 3000 - ticks / 10) : ticks / 50);
    int best = bestScore("realm");
    if (score > best) saveBest("realm", score);
    char m[100];
    snprintf(m, sizeof(m), won ? "Victory! The Skarn great hall has fallen. Score %d (best %d)" : "Your town hall has fallen. Score %d (best %d) - New game to try again",
             score, imax(best, score));
    if (onScore) onScore(score, m);
    repaint();
  }
  void report(const char * m) {
    if (!onScore) return;
    if (m && *m) { onScore(0, m); return; }
    char t[100];
    snprintf(t, sizeof(t), "Click a unit, then where to go. Drag to pick several. Best %d", bestScore("realm"));
    onScore(0, t);
  }

  // ---- a unit's turn
  void think(int i) {
    Unit & k = u[i];
    const UInfo & in = ui(k.type);
    if (k.cool) --k.cool;
    // soldiers on their own look for trouble nearby
    if (!isWorker(k.type) && (k.state == IDLE || (k.state == MOVE && !k.ordered)) && ((ticks + i) % 5) == 0) {
      int tx = k.x / TS, ty = k.y / TS, best = -1, bd = 6 * 6 + 1;
      for (int j = 0; j < NU; ++j) if (u[j].alive && u[j].side != k.side) {
        int ax = u[j].x / TS - tx, ay = u[j].y / TS - ty, d = ax * ax + ay * ay;
        if (d < bd) { bd = d; best = j; }
      }
      if (best >= 0) orderAttack(i, 1, best);
      else if (k.state == IDLE) {
        for (int j = 0; j < NB; ++j) if (b[j].alive && b[j].side != k.side && chebyshev(i, b[j].tx, b[j].ty, bi(b[j].type).size, bi(b[j].type).size) <= 5) { orderAttack(i, 2, j); break; }
      }
    }
    switch (k.state) {
      case IDLE: break;
      case MOVE:
        if (k.x / TS == k.gx && k.y / TS == k.gy && k.nx < 0 && k.x % TS == TS / 2 && k.y % TS == TS / 2) { k.state = IDLE; k.ordered = false; break; }
        goToward(i, k.gx, k.gy, 1, 1, false);
        if (k.nx < 0 && !(k.x / TS == k.gx && k.y / TS == k.gy)) { if (!step(k, k.gx, k.gy, 1, 1, false)) { k.state = IDLE; k.ordered = false; } }
        break;
      case ATTACK: {
        int x0, y0, s;
        if (k.tKind == 1) {
          if (!u[k.tIdx].alive || u[k.tIdx].side == k.side) { k.state = IDLE; k.ordered = false; break; }
          x0 = u[k.tIdx].x / TS; y0 = u[k.tIdx].y / TS; s = 1;
        } else {
          if (!b[k.tIdx].alive || b[k.tIdx].side == k.side) { k.state = IDLE; k.ordered = false; break; }
          x0 = b[k.tIdx].tx; y0 = b[k.tIdx].ty; s = bi(b[k.tIdx].type).size;
        }
        bool centred = k.x % TS == TS / 2 && k.y % TS == TS / 2 && k.nx < 0;
        if (centred && chebyshev(i, x0, y0, s, s) <= in.range) {
          if (!k.cool) {
            k.cool = in.cool;
            int hx = k.tKind == 1 ? u[k.tIdx].x : x0 * TS + s * TS / 2, hy = k.tKind == 1 ? u[k.tIdx].y : y0 * TS + s * TS / 2;
            if (in.range > 1) addFx(FX_ARROW, k.x, k.y, hx, hy, 4); else addFx(FX_SWORD, k.x, k.y, hx, hy, 4);
            if (k.tKind == 1) hurtUnit(k.tIdx, in.dmg, i); else hurtBld(k.tIdx, in.dmg);
          }
        } else {
          if (k.tKind == 1 && k.nx < 0 && ((ticks + i) % 3)) break;   // chasing: re-aim every few ticks (saves time)
          goToward(i, x0, y0, s, s, true);
          if (k.nx < 0 && !centred) {} else if (k.nx < 0 && chebyshev(i, x0, y0, s, s) > in.range) { if (!step(k, x0, y0, s, s, true)) { k.state = IDLE; } }
        }
        break;
      }
      case GATHER: {                                     // walking to the gold or the tree
        if (!res[k.ry][k.rx]) { if (!orderGatherNearest(i, map[k.ry][k.rx] == MINE ? MINE : TREE)) k.state = IDLE; break; }
        int x0 = k.rx, y0 = k.ry, s = 1;
        if (map[k.ry][k.rx] == MINE) { while (x0 > 0 && map[y0][x0 - 1] == MINE) --x0; while (y0 > 0 && map[y0 - 1][x0] == MINE) --y0; s = 2; }
        if (atGoal(i, x0, y0, s, s)) { k.state = MINING; k.timer = map[k.ry][k.rx] == MINE ? 25 : 35; break; }
        goToward(i, x0, y0, s, s, true);
        if (k.nx < 0 && !atGoal(i, x0, y0, s, s) && k.x % TS == TS / 2 && k.y % TS == TS / 2) { if (!step(k, x0, y0, s, s, true)) k.state = IDLE; }
        break;
      }
      case MINING:
        if (--k.timer) break;
        if (!res[k.ry][k.rx]) { orderGatherNearest(i, TREE); break; }
        k.carry = map[k.ry][k.rx] == MINE ? 1 : 2; k.carryAmt = 10;
        if (k.carry == 1) {                             // a mine's four tiles share one pile of gold
          int mx = k.rx - (k.rx > 0 && map[k.ry][k.rx - 1] == MINE), my = k.ry - (k.ry > 0 && map[k.ry - 1][k.rx] == MINE);
          uint8_t left = res[k.ry][k.rx] - 1;
          for (int y = my; y < my + 2; ++y) for (int x = mx; x < mx + 2; ++x) if (inMap(x, y) && map[y][x] == MINE) res[y][x] = left;
          dirty(Rect(mx * TS, my * TS, mx * TS + 2 * TS - 1, my * TS + 2 * TS - 1));
        }
        else if (--res[k.ry][k.rx] == 0) { map[k.ry][k.rx] = GRASS; dirtyTile(k.rx, k.ry); }
        k.state = RETURNING; k.nx = -1; dirtyU(i);
        break;
      case RETURNING: {
        int h = hallOf(k.side, k.x / TS, k.y / TS);
        if (h < 0) { k.state = IDLE; break; }
        if (atGoal(i, b[h].tx, b[h].ty, 3, 3)) {
          if (k.carry == 1) gold[k.side] += k.carryAmt; else wood[k.side] += k.carryAmt;
          k.carry = 0; k.carryAmt = 0; dirtyU(i);
          if (res[k.ry][k.rx]) orderGather(i, k.rx, k.ry); else orderGatherNearest(i, map[k.ry][k.rx] == MINE ? MINE : TREE);
          break;
        }
        goToward(i, b[h].tx, b[h].ty, 3, 3, true);
        if (k.nx < 0 && !atGoal(i, b[h].tx, b[h].ty, 3, 3) && k.x % TS == TS / 2 && k.y % TS == TS / 2) { if (!step(k, b[h].tx, b[h].ty, 3, 3, true)) k.state = IDLE; }
        break;
      }
      case BUILDGO: {
        int s = bi(k.bt).size;
        if (atGoal(i, k.bx, k.by, s, s)) {
          bool ok = true;
          for (int j = 0; j < s; ++j) for (int q = 0; q < s; ++q) if (!walk(k.bx + q, k.by + j)) ok = false;
          if (!ok) { gold[k.side] += bi(k.bt).gold; wood[k.side] += bi(k.bt).wood; k.state = IDLE; if (k.side == 0) report("Something's in the way there - the cost is back."); break; }
          int n = addBld(k.bt, k.side, k.bx, k.by, false);
          if (n < 0) { k.state = IDLE; break; }
          k.state = BUILDING; k.tIdx = n;
          break;
        }
        goToward(i, k.bx, k.by, s, s, true);
        if (k.nx < 0 && !atGoal(i, k.bx, k.by, s, s) && k.x % TS == TS / 2 && k.y % TS == TS / 2) { if (!step(k, k.bx, k.by, s, s, true)) { gold[k.side] += bi(k.bt).gold; wood[k.side] += bi(k.bt).wood; k.state = IDLE; } }
        break;
      }
      case BUILDING: {
        Bld & z = b[k.tIdx];
        if (!z.alive) { k.state = IDLE; break; }
        int full = bi(z.type).time;
        if (z.prog < full) { ++z.prog; z.hp = imin(bi(z.type).hp, z.hp + imax(1, bi(z.type).hp * 9 / 10 / full)); if ((z.prog & 7) == 0 || z.prog == full) dirtyB(k.tIdx); }
        if (z.prog >= full) { k.state = IDLE; if (k.side == 0) report((std::string(bi(z.type).name) + " finished.").c_str()); }
        break;
      }
    }
  }
  // buildings: training, and towers shooting
  void bThink(int i) {
    Bld & k = b[i];
    if (!built(i)) return;
    if (k.type == TOWER) {
      if (k.cool) { --k.cool; return; }
      // the nearest one in reach that isn't its own side - workers, soldiers and ogres alike
      int best = -1, bd = 99;
      for (int j = 0; j < NU; ++j) if (u[j].alive && u[j].side != k.side) {
        int tx = u[j].x / TS, ty = u[j].y / TS;
        int dx = tx < k.tx ? k.tx - tx : tx > k.tx + 1 ? tx - k.tx - 1 : 0, dy = ty < k.ty ? k.ty - ty : ty > k.ty + 1 ? ty - k.ty - 1 : 0;
        int d = imax(dx, dy);
        if (d <= 5 && d < bd) { bd = d; best = j; }
      }
      if (best >= 0) {
        int sx = b[i].tx * TS + TS, sy = b[i].ty * TS + 4;          // bullets you can see
        addFx(FX_BULLET, sx, sy, u[best].x, u[best].y, 3);
        addFx(FX_BULLET, sx + 3, sy + 2, u[best].x + 2, u[best].y - 2, 2);
        hurtUnit(best, 10, -1); k.cool = 10;
      }
      return;
    }
    if (k.train < 0) return;
    if (k.trainT) { --k.trainT; if ((k.trainT % 5) == 0) dirtyB(i); return; }
    if (food(k.side) >= foodCap(k.side)) { if (k.side == 0 && (ticks % 50) == 0) report("Need more food - build a farm."); return; }
    // each side has its own share of the 48 places, so a big army of yours can't leave the Skarn with none
    if (food(k.side) >= (k.side == 0 ? 28 : 16)) { if (k.side == 0 && (ticks % 50) == 0) report("Your army is at full strength (28)."); return; }
    // out the door: the first open tile around it
    int s = bi(k.type).size;
    for (int r = 1; r <= 3; ++r) for (int y = k.ty - r; y <= k.ty + s - 1 + r; ++y) for (int x = k.tx - r; x <= k.tx + s - 1 + r; ++x) {
      if (!walk(x, y)) continue;
      int n = addUnit(k.train, k.side, x, y);
      if (n < 0) return;                                // (no place free just now: it waits, not lost)
      if (n >= 0) {
        if (isWorker(k.train)) orderGatherNearest(n, k.side == 1 || (ticks & 1) ? MINE : TREE);
        else if (k.side == 0) { orderMove(n, imin(MW - 1, k.tx + s + 1), imax(0, k.ty - 1)); u[n].ordered = false; }
      }
      k.train = -1;
      dirtyB(i);
      return;
    }
  }
  bool startTrain(int bIdx, int t) {
    Bld & k = b[bIdx];
    if (k.train >= 0 || !built(bIdx)) return false;
    const UInfo & in = ui(t);
    if (gold[k.side] < in.gold || wood[k.side] < in.wood) return false;
    gold[k.side] -= in.gold; wood[k.side] -= in.wood;
    k.train = t; k.trainT = in.time;
    dirtyB(bIdx);
    return true;
  }

  // ---- the Skarn: gather, train, and raid every so often, a little bigger each time
  void ai() {
    if (++aiTick % 10) return;
    bool dry = !res[2][20];                             // their own mine is empty: they live off the land instead
    gold[1] += (level == 0 ? 1 : level == 1 ? 2 : 4) * (dry ? 3 : 1);   // a little help: they don't build up like you do
    int peons = 0, army = 0, barr = 0, hall = 0;
    for (int i = 0; i < NU; ++i) if (u[i].alive && u[i].side == 1) {
      if (isWorker(u[i].type)) { ++peons; if (u[i].state == IDLE) orderGatherNearest(i, (i & 1) || dry ? TREE : MINE); }   // (not a march to your mine)
      else {
        ++army;
        // a raider left standing far from home with nothing to do (its target fell): on to your next building
        int tx = u[i].x / TS, ty = u[i].y / TS;
        if (u[i].state == IDLE && wave > 0 && (tx < 15 || ty > 11)) {
          int t = -1, bd = 1 << 30;
          for (int j = 0; j < NB; ++j) if (b[j].alive && b[j].side == 0) { int d = (b[j].tx - tx) * (b[j].tx - tx) + (b[j].ty - ty) * (b[j].ty - ty); if (d < bd) { bd = d; t = j; } }
          if (t >= 0) { orderAttack(i, 2, t); u[i].ordered = true; }
        }
      }
    }
    for (int i = 0; i < NB; ++i) if (b[i].alive && b[i].side == 1) { if (b[i].type == BARRACKS) ++barr; if (b[i].type == HALL) ++hall; }
    // barracks knocked down: a peon walks over and builds new ones, like you would (stop it, and they wait)
    bool going = false;
    for (int i = 0; i < NU; ++i) if (u[i].alive && u[i].side == 1 && u[i].state == BUILDGO && u[i].bt == BARRACKS) going = true;
    if (hall && !barr && !going && gold[1] >= 120) {
      int pe = -1;
      for (int i = 0; i < NU; ++i) if (u[i].alive && u[i].side == 1 && isWorker(u[i].type)) { pe = i; break; }
      for (int t = 0; pe >= 0 && t < 40; ++t) {
        int x = 18 + esp_random() % 10, y = 1 + esp_random() % 9;
        bool ok = true;
        for (int j = 0; j < 2; ++j) for (int q = 0; q < 2; ++q) if (!walk(x + q, y + j)) ok = false;
        if (ok) {
          gold[1] -= 120; wood[1] = imax(0, wood[1] - 60);
          Unit & k = u[pe]; k.state = BUILDGO; k.bt = BARRACKS; k.bx = x; k.by = y; k.nx = -1; k.carry = 0;
          break;
        }
      }
    }
    for (int i = 0; i < NB; ++i) if (b[i].alive && b[i].side == 1 && built(i)) {
      if (b[i].type == HALL && peons < 5) startTrain(i, PEON);
      if (b[i].type == BARRACKS && (level > 0 || (aiTick / 10) % 2 == 0)) startTrain(i, (aiTick / 10) % 3 == 0 ? TROLL : GRUNT);
    }
    if (food(1) >= foodCap(1) - 1 && gold[1] >= 60 && wood[1] >= 30) {                 // more farms
      for (int t = 0; t < 30; ++t) {
        int x = 18 + esp_random() % 10, y = 1 + esp_random() % 9;
        bool ok = true;
        for (int j = 0; j < 2; ++j) for (int q = 0; q < 2; ++q) if (!walk(x + q, y + j)) ok = false;
        if (ok) { gold[1] -= 60; wood[1] -= 30; addBld(FARM, 1, x, y, true); break; }
      }
    }
    if (ticks >= raidAt) {                              // a raid: every soldier goes for your nearest building
      ++wave;
      raidAt = ticks + (level == 0 ? 1500 : level == 1 ? 1100 : 850) - imin(level == 0 ? 400 : 500, wave * 60);
      int target = -1, bd = 1 << 30;
      for (int i = 0; i < NB; ++i) if (b[i].alive && b[i].side == 0) { int d = (b[i].tx - 25) * (b[i].tx - 25) + (b[i].ty - 2) * (b[i].ty - 2); if (d < bd) { bd = d; target = i; } }
      int sent = 0;
      if (target >= 0) for (int i = 0; i < NU; ++i) if (u[i].alive && u[i].side == 1 && !isWorker(u[i].type)) { orderAttack(i, 2, target); u[i].ordered = true; ++sent; }
      if (sent) report(wave == 1 ? "The Skarn are coming! Defend the town hall." : "Another Skarn raid is on its way!");
    }
  }

  // ---- the wild ones: now and then ogres come out of a corner of the map and go for whatever is nearest,
  // yours or the Skarn's - people and buildings alike
  void wild() {
    if (ticks >= wildAt) {
      ++wildN;
      wildAt = ticks + (level == 0 ? 2400 : level == 1 ? 1900 : 1500) + esp_random() % 600;
      int n = imin(4, 1 + wildN / 2 + (level == 2 ? 1 : 0)), made = 0;
      bool west = esp_random() & 1;                     // top-left or bottom-right corner (between the bases)
      for (int t = 0; t < 60 && made < n; ++t) {
        int x = west ? esp_random() % 5 : MW - 1 - esp_random() % 5, y = west ? esp_random() % 5 : MH - 1 - esp_random() % 5;
        if (walk(x, y) && addUnit(OGRE, 2, x, y) >= 0) ++made;
      }
      if (made) report(made == 1 ? "An ogre has come out of the wilds - it attacks everyone!" : "Ogres have come out of the wilds - they attack everyone!");
    }
    if (ticks % 10) return;
    for (int i = 0; i < NU; ++i) if (u[i].alive && u[i].side == 2 && u[i].state == ATTACK && u[i].tKind == 2) {
      // on its way to a building: someone close by gets it first
      int tx = u[i].x / TS, ty = u[i].y / TS;
      for (int j = 0; j < NU; ++j) if (u[j].alive && u[j].side != 2 && abs(u[j].x / TS - tx) <= 2 && abs(u[j].y / TS - ty) <= 2) { orderAttack(i, 1, j); break; }
    }
    for (int i = 0; i < NU; ++i) if (u[i].alive && u[i].side == 2 && u[i].state == IDLE) {
      // nearest building of either side (its people come to it, and the ogre fights them on the way)
      int tx = u[i].x / TS, ty = u[i].y / TS, best = -1, bd = 1 << 30;
      for (int j = 0; j < NB; ++j) if (b[j].alive) { int ax = b[j].tx - tx, ay = b[j].ty - ty, d = ax * ax + ay * ay; if (d < bd) { bd = d; best = j; } }
      if (best >= 0) { orderAttack(i, 2, best); u[i].ordered = false; }
    }
  }

  void tick() override {
    if (over || help) return;
    ++ticks;
    for (int i = 0; i < NU; ++i) if (u[i].alive) think(i);
    for (int i = 0; i < NB; ++i) if (b[i].alive) bThink(i);
    ai();
    wild();
    if (nkT) { dirty(flyRect()); if (!--nkT) detonate(); }
    if (boomT) { dirty(boomRect()); --boomT; }
    fxTick();
    int sig = gold[0] * 7 + wood[0] * 13 + food(0) * 101 + foodCap(0) * 1009 + (ticks / 10) * 3 + (raidAt - ticks) / 10 * 17 + selSig();
    if (sig != panelSig) { panelSig = sig; dirty(Rect(FW, 0, FW + PW, FH)); }
    flushDirty();
  }
  int selSig() { int s = 0; for (int i = 0; i < NU; ++i) if (u[i].alive && u[i].sel) s += (i + 1) * 31 + u[i].hp; for (int i = 0; i < NB; ++i) if (b[i].alive && b[i].sel) s += (i + 1) * 977 + b[i].hp + b[i].train * 7 + b[i].prog + b[i].trainT / 5 * 3; return s; }

  // ---- what changed
  void dirtyU(int i) { dirty(Rect(u[i].x - 9, u[i].y - 11, u[i].x + 9, u[i].y + 9)); }
  void dirtyB(int i) { int s = bi(b[i].type).size * TS; dirty(Rect(b[i].tx * TS, b[i].ty * TS, b[i].tx * TS + s - 1, b[i].ty * TS + s - 1)); }
  void dirtyTile(int x, int y) { dirty(Rect(x * TS, y * TS, x * TS + TS - 1, y * TS + TS - 1)); }

  // ---- drawing
  // the "How to play" page: shown when the game opens, and from its button. A click or a key starts.
  void paintHelp(Canvas * cv, int ox, int oy) {
    cv->setBrushColor(T.win); cv->fillRectangle(ox, oy, ox + FW + PW - 1, oy + FH - 1);
    cv->setPenColor(T.text);
    cv->drawText(&FONT_std_16, ox + 14, oy + 8, "Realm's Hold - how to play");
    cv->setPenColor(T.accent); cv->drawLine(ox + 14, oy + 28, ox + FW + PW - 15, oy + 28);
    static const char * const L[] = {
      "#The goal",
      "Destroy the Skarn town hall (top right) before they destroy yours (bottom left).",
      "#Who is who",
      "P peasant: mines, chops wood, builds.   F footman: sword.   A archer: shoots far.",
      "HALL: peasants.   BARR: footmen, archers.   FARM: food for 4 more.   TWR: shoots.",
      "#Giving orders",
      "Click one of your people to pick it, or drag a box around several.",
      "Then click where to go: ground to walk, the gold mine or a tree to gather,",
      "a Skarn or a Skarn building to attack.",
      "#Getting stronger",
      "Click your HALL, then Peasant (right side). Send peasants to the gold and trees.",
      "Pick a peasant, choose Farm, Barracks or Tower on the right, click clear grass.",
      "Click your BARR to train footmen and archers. No food left? Build a farm.",
      "#Watch out",
      "The right side counts down to the next Skarn raid. Wild ogres (O) hit both sides.",
      "A tower can fire an ICBM for 1900 gold: click the tower, ICBM, aim, click.",
      "Esc: cancel.   H: pick your hall.   C: +1000 gold and wood.",
    };
    int y = oy + 34;
    for (const char * t : L) {
      if (*t == '#') { y += 3; cv->setPenColor(T.accent); cv->drawText(&FONT_std_14, ox + 14, y, t + 1); y += 16; }
      else { cv->setPenColor(T.text); cv->drawText(&FONT_std_12, ox + 22, y, t); y += 14; }
    }
    Rect br(ox + (FW + PW) / 2 - 110, oy + FH - 26, ox + (FW + PW) / 2 + 110, oy + FH - 6);
    cv->setBrushColor(T.accent); cv->fillRectangle(br);
    cv->setPenColor(T.win); cv->setBrushColor(T.accent);
    cv->drawText(&FONT_std_14, br.X1 + 22, br.Y1 + 3, "Click or press a key to play");
    cv->setBrushColor(T.win); cv->setPenColor(T.text);
  }
  void paint(Rect const & clip) override {
    auto cv = canvas();
    Rect r = cr();
    int ox = r.X1, oy = r.Y1;
    if (help) { paintHelp(cv, ox, oy); return; }
    cv->setBrushColor(T.win);
    cv->fillRectangle(clip.intersection(Rect(ox, oy, ox + FW - 1, oy + FH - 1)));
    int ty1 = imax(0, (clip.Y1 - oy) / TS), ty2 = imin(MH - 1, (clip.Y2 - oy) / TS), tx1 = imax(0, (clip.X1 - ox) / TS), tx2 = imin(MW - 1, (clip.X2 - ox) / TS);
    for (int y = ty1; y <= ty2; ++y) for (int x = tx1; x <= tx2; ++x) {
      int px = ox + x * TS, py = oy + y * TS;
      if (map[y][x] == TREE) {                           // a little pine
        cv->setPenColor(T.text);
        for (int k = 0; k < 6; ++k) cv->drawLine(px + 8 - k, py + 3 + k * 2, px + 8 + k, py + 3 + k * 2);
        cv->drawLine(px + 8, py + 13, px + 8, py + 15);
      } else if (map[y][x] == ROCK) {
        cv->setBrushColor(T.shadow); cv->fillRectangle(px + 1, py + 1, px + TS - 2, py + TS - 2);
      } else if (map[y][x] == MINE) {
        cv->setBrushColor(T.face); cv->fillRectangle(px, py, px + TS - 1, py + TS - 1);
      }
    }
    // the gold mines' frame and sign, over their four tiles
    for (int y = imax(0, ty1 - 1); y <= ty2; ++y) for (int x = imax(0, tx1 - 1); x <= tx2; ++x) {
      if (map[y][x] != MINE || (x > 0 && map[y][x - 1] == MINE) || (y > 0 && map[y - 1][x] == MINE)) continue;
      int px = ox + x * TS, py = oy + y * TS;
      drawMine(cv, px, py, res[y][x] != 0);
      if (res[y][x]) {                                  // gold left, on a little sign at the top
        char g[8]; snprintf(g, sizeof(g), "%d", res[y][x] * 10);
        int tw = cv->textExtent(&fabgl::FONT_5x7, g);
        cv->setBrushColor(T.win); cv->fillRectangle(px + 16 - tw / 2 - 2, py, px + 16 + (tw + 1) / 2 + 1, py + 8);
        cv->setPenColor(T.text); cv->drawRectangle(px + 16 - tw / 2 - 2, py, px + 16 + (tw + 1) / 2 + 1, py + 8);
        cv->drawText(&fabgl::FONT_5x7, px + 16 - tw / 2, py + 1, g);
      }
    }
    // mine outlines/labels that start off-clip are covered by the tile loop above for each tile; buildings:
    for (int i = 0; i < NB; ++i) if (b[i].alive) {
      int s = bi(b[i].type).size * TS, px = ox + b[i].tx * TS, py = oy + b[i].ty * TS;
      if (!clip.intersects(Rect(px, py, px + s - 1, py + s - 1))) continue;
      bool done = built(i);
      cv->setBrushColor(b[i].side ? T.text : T.face);
      cv->fillRectangle(px + 1, py + 1, px + s - 2, py + s - 2);
      cv->setPenColor(b[i].side ? T.face : T.text);
      if (done) { cv->drawRectangle(px + 1, py + 1, px + s - 2, py + s - 2); cv->drawRectangle(px + 3, py + 3, px + s - 4, py + s - 4); }
      else for (int k = px + 1; k < px + s - 1; k += 3) { cv->setPixel(k, py + 1); cv->setPixel(k, py + s - 2); }
      cv->setBrushColor(b[i].side ? T.text : T.face);
      cv->setPenColor(b[i].side ? T.win : T.accent);
      const char * tag = bi(b[i].type).tag;
      cv->drawText(&FONT_std_12, px + (s - cv->textExtent(&FONT_std_12, tag)) / 2, py + s / 2 - 8, tag);
      if (!done) { char p[8]; snprintf(p, sizeof(p), "%d%%", b[i].prog * 100 / bi(b[i].type).time); cv->drawText(&FONT_std_12, px + 4, py + s / 2 + 2, p); }
      else if (b[i].train >= 0) {                      // training: who, how far along, and a bar
        int full = ui(b[i].train).time, pc = (full - b[i].trainT) * 100 / full;
        char p[12]; snprintf(p, sizeof(p), "%c %d%%", ui(b[i].train).letter, pc);
        cv->drawText(&FONT_std_12, px + (s - cv->textExtent(&FONT_std_12, p)) / 2, py + s / 2 + 1, p);
        hpBar(cv, px + 4, py + s - 9, s - 8, full - b[i].trainT, full);
      }
      if (b[i].hp < bi(b[i].type).hp || b[i].sel) hpBar(cv, px + 2, py + s - 5, s - 4, b[i].hp, bi(b[i].type).hp);
      if (b[i].sel) { cv->setPenColor(T.accent); cv->drawRectangle(px - 1, py - 1, px + s, py + s); }
    }
    for (int i = 0; i < NU; ++i) if (u[i].alive) {
      int px = ox + u[i].x, py = oy + u[i].y;
      if (!clip.intersects(Rect(px - 9, py - 11, px + 9, py + 9))) continue;
      char t[2] = { ui(u[i].type).letter, 0 };
      if (u[i].side == 2) {                             // an ogre: a big dark blob with a spiky outline
        cv->setBrushColor(T.text); cv->fillEllipse(px, py, 15, 15);
        cv->setPenColor(T.accent); cv->drawEllipse(px, py, 15, 15);
        cv->drawLine(px - 7, py - 7, px - 4, py - 4); cv->drawLine(px + 7, py - 7, px + 4, py - 4);
        cv->setPenColor(T.win);
      } else if (u[i].side == 0) {
        cv->setBrushColor(T.win); cv->fillEllipse(px, py, 13, 13);
        cv->setPenColor(T.accent); cv->drawEllipse(px, py, 13, 13);
        cv->setBrushColor(T.win);
      } else {
        cv->setBrushColor(T.text); cv->fillRectangle(px - 6, py - 6, px + 6, py + 6);
        cv->setPenColor(T.win);
      }
      cv->drawText(&FONT_std_12, px - cv->textExtent(&FONT_std_12, t) / 2, py - 7, t);
      if (u[i].carry) { cv->setBrushColor(u[i].carry == 1 ? T.accent : T.shadow); cv->fillRectangle(px + 4, py + 3, px + 7, py + 6); }
      if (u[i].sel) { cv->setPenColor(T.accent); cv->drawRectangle(px - 8, py - 8, px + 8, py + 8); }
      if (u[i].hp < ui(u[i].type).hp || u[i].sel) hpBar(cv, px - 7, py - 10, 15, u[i].hp, ui(u[i].type).hp);
      // several on the same spot: a small count in the corner, drawn on the top one (the last drawn), so a stack
      // doesn't look like a single unit
      int n = 1; bool top = true;
      for (int j = 0; j < NU; ++j) if (j != i && u[j].alive && abs(u[j].x - u[i].x) < 5 && abs(u[j].y - u[i].y) < 5) { ++n; if (j > i) top = false; }
      if (n > 1 && top) {
        char c[4]; snprintf(c, sizeof(c), "%d", n > 9 ? 9 : n);
        cv->setBrushColor(T.accent); cv->fillRectangle(px + 3, py - 10, px + 9, py - 2);
        cv->setPenColor(T.win); cv->drawText(&fabgl::FONT_5x7, px + 4, py - 9, c);
      }
    }
    paintNuke(cv, ox, oy);
    paintFx(cv, ox, oy);
    if (dragging) {
      cv->setPenColor(T.accent);
      cv->drawRectangle(ox + imin(dx0, dx1), oy + imin(dy0, dy1), ox + imax(dx0, dx1), oy + imax(dy0, dy1));
    }
    if (clip.X2 >= ox + FW) paintPanel(cv, ox + FW, oy);
    if (over) {
      cv->setBrushColor(T.win); cv->setPenColor(T.text);
      cv->fillRectangle(ox + FW / 2 - 110, oy + FH / 2 - 18, ox + FW / 2 + 110, oy + FH / 2 + 18);
      cv->drawRectangle(ox + FW / 2 - 110, oy + FH / 2 - 18, ox + FW / 2 + 110, oy + FH / 2 + 18);
      const char * m = alive(1) ? "Your hall has fallen" : "Victory!";
      cv->drawText(&FONT_std_16, ox + FW / 2 - cv->textExtent(&FONT_std_16, m) / 2, oy + FH / 2 - 8, m);
    }
  }
  // a gold mine: a rocky hill with a timbered opening and gold at the door (boarded up once it's empty)
  void drawMine(Canvas * cv, int px, int py, bool full) {
    cv->setBrushColor(T.win); cv->fillRectangle(px, py, px + 31, py + 31);
    cv->setBrushColor(T.face);                         // the hill
    for (int k = 0; k < 14; ++k) cv->fillRectangle(px + 14 - k, py + 4 + k * 2, px + 17 + k, py + 5 + k * 2);
    cv->fillRectangle(px + 1, py + 30, px + 30, py + 31);
    cv->setPenColor(T.text);
    cv->drawLine(px + 1, py + 31, px + 14, py + 4); cv->drawLine(px + 14, py + 4, px + 17, py + 4); cv->drawLine(px + 17, py + 4, px + 30, py + 31);
    cv->drawLine(px + 1, py + 31, px + 30, py + 31);
    cv->drawLine(px + 8, py + 20, px + 11, py + 17); cv->drawLine(px + 21, py + 12, px + 24, py + 16);   // cracks in the rock
    cv->setBrushColor(T.text);                          // the dark opening, with a timber frame
    cv->fillRectangle(px + 12, py + 20, px + 19, py + 30);
    cv->fillEllipse(px + 16, py + 20, 9, 7);
    cv->setPenColor(T.shadow == T.text ? T.win : T.shadow);
    cv->drawLine(px + 11, py + 19, px + 11, py + 30); cv->drawLine(px + 20, py + 19, px + 20, py + 30); cv->drawLine(px + 10, py + 18, px + 21, py + 18);
    if (full) {                                         // gold nuggets by the door
      cv->setBrushColor(T.accent);
      cv->fillRectangle(px + 5, py + 27, px + 7, py + 29); cv->fillRectangle(px + 23, py + 26, px + 25, py + 28); cv->fillRectangle(px + 26, py + 28, px + 28, py + 30);
      cv->setPenColor(T.win); cv->setPixel(px + 6, py + 27); cv->setPixel(px + 24, py + 26);
    } else {                                            // boarded up
      cv->setPenColor(T.win); cv->drawLine(px + 12, py + 22, px + 19, py + 29); cv->drawLine(px + 19, py + 22, px + 12, py + 29);
    }
  }
  bool alive(int side) { for (int i = 0; i < NB; ++i) if (b[i].alive && b[i].side == side && b[i].type == HALL) return true; return false; }
  void hpBar(Canvas * cv, int x, int y, int w, int hp, int mx) {
    cv->setBrushColor(T.win); cv->fillRectangle(x, y, x + w - 1, y + 2);
    cv->setPenColor(T.text); cv->drawRectangle(x, y, x + w - 1, y + 2);
    cv->setBrushColor(T.text); cv->fillRectangle(x, y, x + imax(0, (w - 1) * hp / mx), y + 2);
  }
  void paintPanel(Canvas * cv, int x, int y) {
    const fabgl::FontInfo * f = &FONT_std_12;
    cv->setBrushColor(T.face); cv->fillRectangle(x, y, x + PW - 1, y + FH - 1);
    cv->setPenColor(T.shadow); cv->drawLine(x, y, x, y + FH - 1);
    cv->setBrushColor(T.face); cv->setPenColor(T.text);
    char s[40]; int ty = y + 4;
    auto line = [&](const char * t) { cv->drawText(f, x + 6, ty, t); ty += 14; };
    snprintf(s, sizeof(s), "Gold %d", gold[0]); line(s);
    snprintf(s, sizeof(s), "Wood %d", wood[0]); line(s);
    snprintf(s, sizeof(s), "Food %d / %d", food(0), foodCap(0)); line(s);
    int sec = ticks / 10; snprintf(s, sizeof(s), "Time %d:%02d", sec / 60, sec % 60); line(s);
    int left = imax(0, (raidAt - ticks) / 10);
    if (wave == 0 || left > 0) { snprintf(s, sizeof(s), "Raid in %d:%02d", left / 60, left % 60); line(s); } else line("Raid coming!"); line(level == 0 ? "Skarn: easy" : level == 1 ? "Skarn: medium" : "Skarn: hard");
    snprintf(s, sizeof(s), "Skarn slain %d", kills); line(s);
    cv->setPenColor(T.shadow); cv->drawLine(x + 4, ty + 2, x + PW - 6, ty + 2); ty += 6;
    cv->setPenColor(T.text);
    // what's picked
    int nsel = 0, one = -1, oneB = -1, workers = 0;
    for (int i = 0; i < NU; ++i) if (u[i].alive && u[i].sel) { ++nsel; one = i; if (isWorker(u[i].type)) ++workers; }
    for (int i = 0; i < NB; ++i) if (b[i].alive && b[i].sel) oneB = i;
    nbtn = 0;
    auto btn = [&](const char * t, int what, bool can) {
      Rect br(x + 6, ty, x + PW - 7, ty + 19);
      cv->setBrushColor(can ? T.win : T.face); cv->fillRectangle(br);
      cv->setPenColor(can ? T.text : T.shadow); cv->drawRectangle(br);
      cv->drawText(f, br.X1 + 4, br.Y1 + 3, t);
      if (nbtn < 6) btns[nbtn++] = { br, what };
      ty += 23;
      cv->setPenColor(T.text); cv->setBrushColor(T.face);
    };
    if (oneB >= 0) {
      Bld & k = b[oneB];
      line(bi(k.type).name);
      snprintf(s, sizeof(s), "%d / %d", imax(0, k.hp), bi(k.type).hp); line(s);
      if (k.side == 0 && built(oneB)) {
        if (k.type == HALL) btn("Peasant 50g", 100 + PEASANT, gold[0] >= 50 && k.train < 0);
        if (k.type == TOWER) btn("ICBM 1900g", 300, gold[0] >= NUKE_GOLD && !nkT && !boomT);
        if (k.type == BARRACKS) { btn("Footman 80g 10w", 100 + FOOTMAN, gold[0] >= 80 && wood[0] >= 10 && k.train < 0); btn("Archer 60g 30w", 100 + ARCHER, gold[0] >= 60 && wood[0] >= 30 && k.train < 0); }
        if (k.train >= 0) {
          int full = ui(k.train).time;
          snprintf(s, sizeof(s), "Training %s", ui(k.train).name); line(s);
          snprintf(s, sizeof(s), "%d%%  (%d s left)", (full - k.trainT) * 100 / full, (k.trainT + 9) / 10); line(s);
          hpBar(cv, x + 6, ty, PW - 13, full - k.trainT, full); ty += 8;
        }
      }
    } else if (nsel == 1) {
      line(ui(u[one].type).name);
      snprintf(s, sizeof(s), "%d / %d", imax(0, u[one].hp), ui(u[one].type).hp); line(s);
    } else if (nsel > 1) { snprintf(s, sizeof(s), "%d picked", nsel); line(s); }
    if (workers && oneB < 0) {
      btn("Farm 60g 30w", 200 + FARM, gold[0] >= 60 && wood[0] >= 30);
      btn("Barracks 120g 60w", 200 + BARRACKS, gold[0] >= 120 && wood[0] >= 60);
      btn("Tower 80g 80w", 200 + TOWER, gold[0] >= 80 && wood[0] >= 80);
    }
    if (placing >= 0) { line("Click a clear spot"); line("for it (Esc: cancel)"); }
    if (!nsel && oneB < 0 && placing < 0) {
      line("Click your HALL to"); line("train peasants, a"); line("peasant to build.");
    }
  }

  // ---- the mouse
  int unitAt(int x, int y) { for (int i = NU - 1; i >= 0; --i) if (u[i].alive && abs(u[i].x - x) <= 8 && abs(u[i].y - y) <= 8) return i; return -1; }
  int bldAt(int x, int y) { int tx = x / TS, ty = y / TS; return inMap(tx, ty) && occ[ty][tx] ? occ[ty][tx] - 1 : -1; }
  void clearSel() { for (int i = 0; i < NU; ++i) if (u[i].sel) { u[i].sel = 0; if (u[i].alive) dirtyU(i); } for (int i = 0; i < NB; ++i) if (b[i].sel) { b[i].sel = 0; if (b[i].alive) dirtyB(i); } }
  bool anySel() { for (int i = 0; i < NU; ++i) if (u[i].alive && u[i].sel) return true; return false; }
  void command(int x, int y) {
    int tx = x / TS, ty = y / TS;
    if (!inMap(tx, ty)) return;
    int e = unitAt(x, y), bb = bldAt(x, y);
    int n = 0;
    for (int i = 0; i < NU; ++i) if (u[i].alive && u[i].sel && u[i].side == 0) {
      if (e >= 0 && u[e].side != 0) orderAttack(i, 1, e);
      else if (bb >= 0 && b[bb].side == 1) orderAttack(i, 2, bb);
      else if ((map[ty][tx] == MINE || map[ty][tx] == TREE) && isWorker(u[i].type)) orderGather(i, tx, ty);
      else if (bb >= 0 && b[bb].side == 0 && !built(bb) && isWorker(u[i].type)) { u[i].state = BUILDING; u[i].tIdx = bb; }
      else {                                          // spread a group out a little around the spot
        int ax = tx + (n % 3) - 1, ay = ty + (n / 3) % 3 - 1;
        if (!walk(ax, ay)) { ax = tx; ay = ty; }
        orderMove(i, ax, ay);
      }
      ++n;
    }
  }
  void click(int x, int y, int btn) override {
    if (help) { showHelp(false); return; }
    if (over) return;
    if (x >= FW) {                                    // the panel
      for (int k = 0; k < nbtn; ++k) if (btns[k].r.X1 - cr().X1 <= x && x <= btns[k].r.X2 - cr().X1 && btns[k].r.Y1 - cr().Y1 <= y && y <= btns[k].r.Y2 - cr().Y1) {
        int w = btns[k].what;
        if (w >= 200 && w < 300) { int t = w - 200; if (gold[0] >= bi(t).gold && wood[0] >= bi(t).wood) { placing = t; report("Click a clear spot for it - Esc cancels."); } else report("Not enough gold or wood yet."); }
        else if (w == 300) {
          if (gold[0] < NUKE_GOLD) report("An ICBM costs 1900 gold.");
          else if (nkT || boomT) report("Wait for the last one to land.");
          else for (int i = 0; i < NB; ++i) if (b[i].alive && b[i].sel && b[i].type == TOWER) { nukeAim = i; report("Aim the crosshair and click to fire - Esc cancels."); break; }
        }
        else if (w >= 100) {
          for (int i = 0; i < NB; ++i) if (b[i].alive && b[i].sel) { if (!startTrain(i, w - 100)) report(b[i].train >= 0 ? "Already training - one at a time." : "Not enough gold or wood yet."); }
        }
        panelSig = -1; dirty(Rect(FW, 0, FW + PW, FH)); flushDirty();
        return;
      }
      return;
    }
    if (nukeAim >= 0) {
      if (btn == 2) { dirty(aimRect()); nukeAim = -1; report("Launch called off."); }
      else launch(x, y);
      panelSig = -1; dirty(Rect(FW, 0, FW + PW, FH)); flushDirty();
      return;
    }
    if (placing >= 0) {                               // put the building down: the nearest picked peasant goes
      int s = bi(placing).size, tx = imin(MW - s, x / TS), ty = imin(MH - s, y / TS);
      bool ok = true;
      for (int j = 0; j < s; ++j) for (int q = 0; q < s; ++q) if (!walk(tx + q, ty + j)) ok = false;
      if (!ok) { report("Not there - it needs clear grass."); return; }
      int w = -1;
      for (int i = 0; i < NU; ++i) if (u[i].alive && u[i].sel && isWorker(u[i].type)) { w = i; break; }
      if (w < 0) { placing = -1; return; }
      gold[0] -= bi(placing).gold; wood[0] -= bi(placing).wood;
      u[w].state = BUILDGO; u[w].bt = placing; u[w].bx = tx; u[w].by = ty; u[w].nx = -1;
      placing = -1;
      report("Off to build it.");
      panelSig = -1; dirty(Rect(FW, 0, FW + PW, FH)); flushDirty();
      return;
    }
    int e = unitAt(x, y), bb = bldAt(x, y);
    bool mine = (e >= 0 && u[e].side == 0);
    // With some picked, a left-click gives the order: on a Skarn/ogre, gold, trees or a half-built building
    // straight away; on open ground they go there when the button comes up - unless you dragged, which
    // picks a new group with a box instead. Right-click orders anywhere too.
    int tx = x / TS, ty = y / TS;
    bool target = (e >= 0 && u[e].side != 0) || (bb >= 0 && b[bb].side == 1) || (bb >= 0 && b[bb].side == 0 && !built(bb))
                  || (inMap(tx, ty) && (map[ty][tx] == MINE || map[ty][tx] == TREE));
    if (btn == 2 || (anySel() && !mine && target)) { command(x, y); flushDirty(); return; }
    if (anySel() && !mine && bb < 0) {                 // open ground: move there, or drag for a new pick
      moveOnUp = true; dragging = true; dx0 = dx1 = x; dy0 = dy1 = y;
      return;
    }
    moveOnUp = false;
    clearSel();
    if (mine) { u[e].sel = 1; dirtyU(e); report("Now click where it should go."); }
    else if (bb >= 0) b[bb].sel = 1, dirtyB(bb);
    dragging = true; dx0 = dx1 = x; dy0 = dy1 = y;
    panelSig = -1; dirty(Rect(FW, 0, FW + PW, FH));
    flushDirty();
  }
  void mouseMove(int x, int y) override {
    if (help) return;
    if (nukeAim >= 0) {
      dirty(aimRect());
      aimX = imax(0, imin(FW - 1, x)); aimY = imax(0, imin(FH - 1, y));
      dirty(aimRect()); flushDirty();
      return;
    }
    if (!dragging) return;
    int ox1 = imin(dx0, dx1), oy1 = imin(dy0, dy1), ox2 = imax(dx0, dx1), oy2 = imax(dy0, dy1);
    dirty(Rect(ox1, oy1, ox2, oy2));
    dx1 = imax(0, imin(FW - 1, x)); dy1 = imax(0, imin(FH - 1, y));
    dirty(Rect(imin(dx0, dx1), imin(dy0, dy1), imax(dx0, dx1), imax(dy0, dy1)));
    flushDirty();
  }
  void processEvent(uiEvent * e) override {
    if (e->id == UIEVT_MOUSEBUTTONUP && dragging) {
      dragging = false;
      int x1 = imin(dx0, dx1), y1 = imin(dy0, dy1), x2 = imax(dx0, dx1), y2 = imax(dy0, dy1);
      bool box = x2 - x1 > 4 || y2 - y1 > 4;
      if (moveOnUp && !box) { moveOnUp = false; command(dx0, dy0); flushDirty(); Board::processEvent(e); return; }
      moveOnUp = false;
      if (box) {                                      // a box: everyone of yours inside it
        clearSel();
        for (int i = 0; i < NU; ++i) if (u[i].alive && u[i].side == 0 && u[i].x >= x1 && u[i].x <= x2 && u[i].y >= y1 && u[i].y <= y2) { u[i].sel = 1; dirtyU(i); }
        if (anySel()) report("Now click where they should go.");
      }
      dirty(Rect(x1, y1, x2, y2));
      panelSig = -1; dirty(Rect(FW, 0, FW + PW, FH));
      flushDirty();
    }
    Board::processEvent(e);
  }
  void key(uiKeyEventInfo const & k) override {
    if (help) { showHelp(false); return; }
    if (k.VK == VK_ESCAPE) { if (nukeAim >= 0) dirty(aimRect()); nukeAim = -1; placing = -1; clearSel(); }
    if ((k.VK == VK_c || k.VK == VK_C) && !over) { gold[0] += 1000; wood[0] += 1000; report("+1000 gold, +1000 wood"); }
    if (k.VK == VK_h || k.VK == VK_H) { clearSel(); for (int i = 0; i < NB; ++i) if (b[i].alive && b[i].side == 0 && b[i].type == HALL) { b[i].sel = 1; dirtyB(i); break; } }
    panelSig = -1; dirty(Rect(FW, 0, FW + PW, FH)); flushDirty();
  }
};

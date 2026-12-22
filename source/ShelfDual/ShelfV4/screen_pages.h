// The board's screen: a slow carousel of pages while it's on.
//   status (name, address, storage) - now playing - watch face - today's affirmation -
//   big clock - color of the day - CPU temperature
// A song that starts playing takes over the screen for 30 seconds, then stays in the carousel
// for 10 minutes. The clock pages need the time (from the internet, or from the first browser
// that opens The Shelf). One press of the button stops the pages turning, another starts them
// again; two quick presses show the next page.
// Included once, from main.cpp, after drawStatusPage().
#include "daily_gen.h"
#include "world_map.h"

enum { P_STATUS, P_WATCH, P_NOW, P_EARTH, P_GPS, P_NEWS, P_AFFIRM, P_CLOCK, P_WXGRAPH, P_COLOR, P_TEMP, P_HISTORY, P_TODAY, P_COMIC, P_HAMCLOCK, P_COUNT };
static int page = P_STATUS;
static uint32_t pageAt = 0, pageLen = 10000;
static volatile bool nextPageNow = false;
static bool pageHeld = false;                       // one press of the button: stay on this page (another: turn again)
static uint32_t holdNoteAt = 0;                     // when it changed, for the little note on screen
static char npName[96] = "";
static char npLabel[20] = "NOW PLAYING";
static volatile bool npMusic = true;               // a song (the bars bounce) or a game, program, video, picture
static volatile uint32_t npAt = 0;                 // when it started (0: nothing yet)

static bool clockOK() { return time(nullptr) > 1700000000; }
static void localNow(struct tm* t) { time_t n = time(nullptr) + (time_t)shelfTzMin() * 60; gmtime_r(&n, t); }
static uint32_t dayNumber() { return (uint32_t)(time(nullptr) / 86400); }   // same day as The Shelf's Home page

static bool nowPlayingFresh() { return npAt && millis() - npAt < 30000; }
static bool nowPlayingRecent() { return npAt && millis() - npAt < 600000; }

// Called by the web server (any task) when something is opened from a shelf: a song, a game,
// a program, a video or a picture. Shows its name for 30 seconds, then keeps it in the rotation.
void screenShowing(const String& cat, const String& file) {
  bool music = cat == "Music" || cat == "Opus" || cat == "MIDI";
  const char* label = music ? "NOW PLAYING" : cat == "Games" ? "PLAYING GAME" : cat == "Programs" ? "PROGRAM"
                    : cat == "Videos" ? "WATCHING" : cat == "Pictures" ? "PICTURE" : cat == "Books" ? "READING" : cat == "Files" ? "FILE COMING IN" : nullptr;
  if (!label) return;
  String n = file;
  if (music) {                                      // songs: just the title
    int dot = n.lastIndexOf('.');
    if (dot > 0) n.remove(dot);
    n.replace('_', ' ');
  }
  npAt = 0;                                         // (the screen task skips it while it's being changed)
  snprintf(npName, sizeof npName, "%s", n.c_str());
  snprintf(npLabel, sizeof npLabel, "%s", label);
  npMusic = music;
  npAt = millis() | 1;
  screenWake();
}

// ---- text that's too wide
static const int SCROLL_PXS = 30;                   // pixels a second
// one pass: wait 1.5 s, slide until the end shows, wait 1.5 s
static uint32_t passMs(int tw) { return tw <= 128 ? 0 : 1500 + (uint32_t)(tw - 128) * 1000 / SCROLL_PXS + 1500; }
static void drawPass(int y, const char* t, uint32_t el) {
  int tw = oled.getUTF8Width(t);
  if (tw <= 128) { oled.drawUTF8((128 - tw) / 2, y, t); return; }
  scrolling = true;
  int off = el < 1500 ? 0 : (int)min<uint32_t>((el - 1500) * SCROLL_PXS / 1000, (uint32_t)(tw - 128));
  oled.drawUTF8(-off, y, t);
}
// round and round (the song name)
static void drawLoop(int y, const char* t, uint32_t el) {
  int tw = oled.getUTF8Width(t);
  if (tw <= 128) { oled.drawUTF8((128 - tw) / 2, y, t); return; }
  scrolling = true;
  int span = tw + 40, off = el < 1500 ? 0 : (int)(((el - 1500) * SCROLL_PXS / 1000) % span);
  oled.drawUTF8(-off, y, t);
  oled.drawUTF8(span - off, y, t);
}
static void header(const char* t) {
  oled.setFont(u8g2_font_5x7_tf);
  oled.drawStr((128 - oled.getStrWidth(t)) / 2, 7, t);
  oled.drawHLine(0, 10, 128);
}
static const char* const WDAY[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
static const char* const MON[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

// ---- pages
static void drawNowPage(uint32_t el) {
  char name[96], label[20];
  snprintf(name, sizeof name, "%s", npName); snprintf(label, sizeof label, "%s", npLabel);
  bool music = npMusic;
  oled.setFont(u8g2_font_5x7_tf);
  int lw = oled.getStrWidth(label), lx = (128 - lw) / 2;
  if (music) { lx = 13; oled.drawDisc(3, 7, 2); oled.drawVLine(5, 0, 8); oled.drawLine(5, 0, 9, 2); }   // a music note
  oled.drawStr(lx, 7, label);
  oled.drawHLine(0, 10, 128);
  oled.setFont(u8g2_font_helvB12_tf);
  drawLoop(34, name, el);
  if (music) {                                      // bouncing bars along the bottom
    scrolling = true;
    uint32_t f = millis() / 110;
    for (int i = 0; i < 16; i++) {
      uint32_t h = (f * 2654435761u + i * 40503u) ^ (f >> 3) * 977u;
      int bh = 2 + (int)((h >> 7) % 15);
      oled.drawBox(i * 8 + 1, 64 - bh, 6, bh);
    }
  } else {                                          // which shelf, along the bottom
    const char* shelf = !strcmp(label, "PLAYING GAME") ? "from the Games shelf" : !strcmp(label, "PROGRAM") ? "from the Programs shelf"
                      : !strcmp(label, "WATCHING") ? "from the Videos shelf" : !strcmp(label, "PICTURE") ? "from the Pictures shelf"
                      : !strcmp(label, "FILE COMING IN") ? "over Meshed Comms" : "from the Books shelf";
    oled.setFont(u8g2_font_5x7_tf);
    oled.drawStr((128 - oled.getStrWidth(shelf)) / 2, 61, shelf);
  }
}

static void hand(int cx, int cy, float a, int len, float w) {
  float s = sinf(a), c = cosf(a);
  int tx = cx + (int)lroundf(s * len), ty = cy - (int)lroundf(c * len);
  int px = (int)lroundf(c * w), py = (int)lroundf(s * w);
  oled.drawTriangle(cx + px, cy + py, cx - px, cy - py, tx, ty);
  oled.drawLine(cx, cy, tx, ty);
}
static void drawWatchPage() {
  struct timeval tv; gettimeofday(&tv, nullptr);      // the second and its fraction from the same clock reading
  time_t lt = tv.tv_sec + (time_t)shelfTzMin() * 60;
  struct tm t; gmtime_r(&lt, &t);
  const int cx = 31, cy = 32;
  oled.drawCircle(cx, cy, 31); oled.drawCircle(cx, cy, 30);
  for (int i = 0; i < 60; i++) {
    float a = i * (float)M_PI / 30, s = sinf(a), c = cosf(a);
    if (i % 5 == 0) {
      int r0 = i % 15 == 0 ? 22 : 24;
      for (int k = -1; k <= (i % 15 == 0 ? 1 : 0); k++) {   // quarter marks a bit bolder
        float ka = a + k * 0.025f;
        oled.drawLine(cx + (int)lroundf(sinf(ka) * r0), cy - (int)lroundf(cosf(ka) * r0),
                      cx + (int)lroundf(sinf(ka) * 28), cy - (int)lroundf(cosf(ka) * 28));
      }
    } else {
      oled.drawPixel(cx + (int)lroundf(s * 27), cy - (int)lroundf(c * 27));
    }
  }
  float sec = t.tm_sec + tv.tv_usec / 1e6f;          // (millis() isn't in step with the clock: the hand jumped each second)
  float mn = t.tm_min + t.tm_sec / 60.0f, hr = (t.tm_hour % 12) + mn / 60.0f;
  hand(cx, cy, hr * (float)M_PI / 6, 15, 2.5f);
  hand(cx, cy, mn * (float)M_PI / 30, 23, 2.0f);
  float sa = sec * (float)M_PI / 30;                 // a sweeping second hand with a short tail
  oled.drawLine(cx - (int)lroundf(sinf(sa) * 6), cy + (int)lroundf(cosf(sa) * 6),
                cx + (int)lroundf(sinf(sa) * 26), cy - (int)lroundf(cosf(sa) * 26));
  oled.drawDisc(cx, cy, 2); oled.setDrawColor(0); oled.drawPixel(cx, cy); oled.setDrawColor(1);
  scrolling = true;

  // beside it: the date
  char b[24];
  oled.setFont(u8g2_font_helvB08_tf);
  String wd = String(WDAY[t.tm_wday]).substring(0, 3); wd.toUpperCase();
  oled.drawStr(96 - oled.getStrWidth(wd.c_str()) / 2, 12, wd.c_str());
  oled.setFont(u8g2_font_helvB18_tf);
  snprintf(b, sizeof b, "%d", t.tm_mday);
  oled.drawStr(96 - oled.getStrWidth(b) / 2, 35, b);
  oled.setFont(u8g2_font_5x7_tf);
  snprintf(b, sizeof b, "%s %d", MON[t.tm_mon], t.tm_year + 1900);
  oled.drawStr(96 - oled.getStrWidth(b) / 2, 45, b);
  oled.setFont(u8g2_font_6x10_tf);
  snprintf(b, sizeof b, "%d:%02d %s", t.tm_hour % 12 ? t.tm_hour % 12 : 12, t.tm_min, t.tm_hour < 12 ? "AM" : "PM");
  oled.drawStr(96 - oled.getStrWidth(b) / 2, 60, b);
}

static void drawClockPage() {
  struct tm t; localNow(&t);
  char b[24];
  int h = t.tm_hour % 12 ? t.tm_hour % 12 : 12;
  bool colon = millis() % 1000 < 600;
  snprintf(b, sizeof b, colon ? "%d:%02d" : "%d %02d", h, t.tm_min);
  oled.setFont(u8g2_font_logisoso32_tn);
  int tw = oled.getStrWidth(b);
  oled.setFont(u8g2_font_helvB08_tf);
  const char* ap = t.tm_hour < 12 ? "AM" : "PM";
  int aw = oled.getStrWidth(ap), x = (128 - tw - aw - 3) / 2;
  oled.setFont(u8g2_font_logisoso32_tn);
  oled.drawStr(x, 38, b);
  oled.setFont(u8g2_font_helvB08_tf);
  oled.drawStr(x + tw + 3, 38, ap);
  snprintf(b, sizeof b, ":%02d", t.tm_sec);
  oled.drawStr(x + tw + 3, 22, b);
  snprintf(b, sizeof b, "%s, %s %d", WDAY[t.tm_wday], MON[t.tm_mon], t.tm_mday);
  oled.drawStr((128 - oled.getStrWidth(b)) / 2, 58, b);
  scrolling = true;                                  // keep the seconds ticking
}

static const char* todaysAffirmation() {
  return DAILY_AFFIRMATIONS[dayNumber() % (sizeof DAILY_AFFIRMATIONS / sizeof DAILY_AFFIRMATIONS[0])];
}
static int todaysColor() { return (int)(((uint64_t)dayNumber() * 7) % (sizeof DAILY_COLOR_NAMES / sizeof DAILY_COLOR_NAMES[0])); }

static void drawAffirmPage(uint32_t el) {
  header("TODAY'S AFFIRMATION");
  // little sparkles either side of the heading
  for (int sx : {6, 121}) { oled.drawHLine(sx - 2, 4, 5); oled.drawVLine(sx, 2, 5); }
  oled.setFont(u8g2_font_helvB12_tf);
  drawPass(38, todaysAffirmation(), el);
  struct tm t; localNow(&t);
  char b[24]; snprintf(b, sizeof b, "%s, %s %d", WDAY[t.tm_wday], MON[t.tm_mon], t.tm_mday);
  oled.setFont(u8g2_font_5x7_tf);
  oled.drawStr((128 - oled.getStrWidth(b)) / 2, 62, b);
}

static void drawColorPage(uint32_t el) {
  header("COLOR OF THE DAY");
  int c = todaysColor();
  oled.setFont(u8g2_font_helvB14_tf);
  if (oled.getStrWidth(DAILY_COLOR_NAMES[c]) > 112) oled.setFont(u8g2_font_helvB10_tf);
  int tw = oled.getStrWidth(DAILY_COLOR_NAMES[c]), x = (128 - tw - 12) / 2;
  oled.drawDisc(x + 4, 29, 4);                       // a paint dot beside the name
  oled.drawStr(x + 12, 35, DAILY_COLOR_NAMES[c]);
  oled.setFont(u8g2_font_6x10_tf);
  drawPass(61, DAILY_COLOR_MEANINGS[c], el);         // in the screen's bottom strip (yellow on two-color screens)
}

static void drawTempPage() {
  header("TEMPERATURE");
  char b[40];
  float outF; uint32_t ageMin = 0;
  if (!shelfSafeMode() && wxOutside(outF, ageMin) && isfinite(outF)) {
    snprintf(b, sizeof b, "%.0f\xC2\xB0" "F outside", outF);
    oled.setFont(u8g2_font_helvB18_tf);
    oled.drawUTF8((128 - oled.getUTF8Width(b)) / 2, 32, b);
    snprintf(b, sizeof b, "weather, %u min ago", (unsigned)ageMin);
  } else snprintf(b, sizeof b, "no outside reading yet");
  oled.setFont(u8g2_font_5x7_tf);
  oled.drawStr((128 - oled.getStrWidth(b)) / 2, 44, b);
  float c = shelfCpuTempC();
  if (!isnan(c)) snprintf(b, sizeof b, "CPU die %.0f\xC2\xB0" "C / %.0f\xC2\xB0" "F", c, c * 9 / 5 + 32);
  else snprintf(b, sizeof b, "CPU die --");
  oled.setFont(u8g2_font_6x10_tf);
  oled.drawUTF8((128 - oled.getUTF8Width(b)) / 2, 58, b);
}

// The sunlit earth: the world map (80°N to 60°S: the far north and Antarctica are left off) with day and night as they are right now. Land in daylight is
// solid, in twilight half-lit, at night dim; the line between day and night is dotted across the
// oceans; the sun sits over the spot where it's straight overhead; where the board is blinks.
static void sunPosition(time_t t, float& decl, float& subLon) {
  struct tm g; gmtime_r(&t, &g);
  float hours = g.tm_hour + g.tm_min / 60.0f + g.tm_sec / 3600.0f;
  float y = 2 * (float)M_PI / 365 * (g.tm_yday + (hours - 12) / 24);       // NOAA's approximation
  decl = 0.006918f - 0.399912f * cosf(y) + 0.070257f * sinf(y) - 0.006758f * cosf(2 * y) + 0.000907f * sinf(2 * y)
       - 0.002697f * cosf(3 * y) + 0.00148f * sinf(3 * y);
  float eqt = 229.18f * (0.000075f + 0.001868f * cosf(y) - 0.032077f * sinf(y) - 0.014615f * cosf(2 * y) - 0.040849f * sinf(2 * y));
  subLon = -15.0f * (hours - 12 + eqt / 60);                                // degrees, east positive
  while (subLon < -180) subLon += 360; while (subLon > 180) subLon -= 360;
}
static void drawEarthPage() {
  float decl, subLon; sunPosition(time(nullptr), decl, subLon);
  float sd = sinf(decl), cd = cosf(decl);
  static float cosCol[128];
  for (int x = 0; x < 128; x++) cosCol[x] = cosf(((-180 + (x + 0.5f) * 360 / 128) - subLon) * (float)M_PI / 180);
  for (int y = 0; y < 64; y++) {
    float lat = (WORLD_TOP - (y + 0.5f) * (WORLD_TOP - WORLD_BOTTOM) / 64) * (float)M_PI / 180, a = sinf(lat) * sd, b = cosf(lat) * cd;
    for (int x = 0; x < 128; x++) {
      float z = a + b * cosCol[x];                                         // the sun's height there (sine)
      bool land = (WORLD_MAP[y][x >> 3] >> (7 - (x & 7))) & 1;
      bool on;
      if (land) on = z > 0.05f ? true : z > -0.10f ? ((x + y) & 1) : (!(x & 1) && !(y & 1));   // day, twilight, night
      else on = fabsf(z) < 0.025f && ((x + y) % 3 == 0);                  // the day/night line, over the sea
      if (on) oled.drawPixel(x, y);
    }
  }
  int sx = (int)lroundf((subLon + 180) * 128 / 360), sy = (int)lroundf((WORLD_TOP - decl * 180 / (float)M_PI) * 64 / (WORLD_TOP - WORLD_BOTTOM));
  // the sun: a dot with rays (where it's straight overhead right now)
  oled.setDrawColor(0); oled.drawDisc(sx, sy, 6); oled.setDrawColor(1);
  oled.drawDisc(sx, sy, 2);
  for (int k = 0; k < 8; k++) {
    float a = k * (float)M_PI / 4, c = cosf(a), d = sinf(a);
    oled.drawLine(sx + (int)lroundf(c * 4), sy + (int)lroundf(d * 4), sx + (int)lroundf(c * 6), sy + (int)lroundf(d * 6));
  }
  // here: a target that flashes between a ring and a filled spot, so it's easy to find
  float hl, ho;
  if (wxLocation(hl, ho)) {
    int hx = (int)lroundf((ho + 180) * 128 / 360), hy = (int)lroundf((WORLD_TOP - hl) * 64 / (WORLD_TOP - WORLD_BOTTOM));
    oled.setDrawColor(0); oled.drawDisc(hx, hy, 4); oled.setDrawColor(1);
    if ((millis() / 400) % 2) oled.drawCircle(hx, hy, 3); else oled.drawDisc(hx, hy, 2);
    oled.drawPixel(hx, hy);
  }
  struct tm t; localNow(&t);                                               // the time, bottom left
  char b[16]; snprintf(b, sizeof b, "%d:%02d %s", t.tm_hour % 12 ? t.tm_hour % 12 : 12, t.tm_min, t.tm_hour < 12 ? "AM" : "PM");
  oled.setFont(u8g2_font_5x7_tf);
  int w = oled.getStrWidth(b);
  oled.setDrawColor(0); oled.drawBox(0, 55, w + 3, 9); oled.setDrawColor(1);
  oled.drawStr(1, 63, b);
  scrolling = true;                                                        // keep "here" blinking
}

// Outside temperature, hour by hour for the last 4 days, with the freezing line (32 °F).
static void drawWxGraphPage() {
  static float v[WX_HOURS]; uint32_t start = 0;
  int n = wxHistoryCopy(v, WX_HOURS, &start);
  if (n < 2) {                                      // nothing yet: say why, so the page isn't a mystery
    header("OUTSIDE \xB7 LAST 4 DAYS");
    oled.setFont(u8g2_font_6x10_tf);
    drawPass(34, "Outside temperature", 0);
    oled.setFont(u8g2_font_5x7_tf);
    const char* m = wxStatusText();
    oled.drawStr(max(0, (128 - (int)oled.getStrWidth(m)) / 2), 58, m);
    return;
  }
  float lo = v[0], hi = v[0];
  for (int i = 1; i < n; i++) { lo = min(lo, v[i]); hi = max(hi, v[i]); }
  float dlo = lo, dhi = hi;
  if (lo < 45 && hi > 20) { dlo = min(dlo, 32.0f); dhi = max(dhi, 32.0f); }   // keep freezing on the graph when it's near
  if (dhi - dlo < 10) { float m = (dhi + dlo) / 2; dlo = m - 5; dhi = m + 5; }
  const int X0 = 16, X1 = 127, Y0 = 12, Y1 = 46;                          // the graph sits in the top (blue) part
  auto Y = [&](float f) { return Y1 - (int)lroundf((f - dlo) * (Y1 - Y0) / (dhi - dlo)); };
  auto X = [&](int i) { return X0 + (int)lroundf((float)i * (X1 - X0) / (WX_HOURS - 1)) + (WX_HOURS - n) * (X1 - X0) / (WX_HOURS - 1); };
  // heading: now, top right
  char b[40];
  oled.setFont(u8g2_font_5x7_tf);
  oled.drawStr(0, 7, "OUTSIDE \xB7 4 DAYS");
  snprintf(b, sizeof b, "%.0f\xC2\xB0" "F now", v[n - 1]);
  oled.drawUTF8(128 - oled.getUTF8Width(b), 7, b);
  // scale: high and low at the left
  oled.setFont(u8g2_font_4x6_tf);
  snprintf(b, sizeof b, "%.0f", dhi); oled.drawStr(0, Y0 + 5, b);
  snprintf(b, sizeof b, "%.0f", dlo); oled.drawStr(0, Y1, b);
  // the freezing line, dashed, with 32 at the left
  if (32 >= dlo && 32 <= dhi) {
    int fy = Y(32);
    for (int x = X0; x <= X1; x += 4) oled.drawHLine(x, fy, 2);
    if (fy - 3 > Y0 + 6 && fy + 3 < Y1 - 5) oled.drawStr(0, fy + 3, "32");
  }
  // midnights: a dotted line each day, and the day's name underneath (local time)
  long off = (long)shelfTzMin() * 60;
  uint32_t firstLocal = start + off;
  uint32_t mid = (firstLocal / 86400 + 1) * 86400;                         // first local midnight after the start
  int prevX = X(0);
  struct tm d;
  oled.setFont(u8g2_font_5x7_tf);
  for (;; mid += 86400) {
    int hi_ = (int)((mid - firstLocal) / 3600);
    int mx = hi_ < n ? X(hi_) : X(n - 1);
    time_t dayT = (time_t)(mid - 86400); gmtime_r(&dayT, &d);              // the day that ends at this midnight
    char nm[4]; snprintf(nm, sizeof nm, "%.3s", WDAY[d.tm_wday]);
    int cx = (prevX + mx) / 2 - oled.getStrWidth(nm) / 2;
    if (mx - prevX > 16) oled.drawStr(cx, 56, nm);
    if (hi_ >= n) break;
    for (int y = Y0; y <= Y1; y += 3) oled.drawPixel(mx, y);
    prevX = mx;
  }
  // the temperature
  for (int i = 1; i < n; i++) oled.drawLine(X(i - 1), Y(v[i - 1]), X(i), Y(v[i]));
  oled.drawDisc(X(n - 1), Y(v[n - 1]), 1);
  // low and high, along the bottom
  oled.setFont(u8g2_font_4x6_tf);
  snprintf(b, sizeof b, "lo %.0f\xB0  hi %.0f\xB0  - - freezing", lo, hi);
  oled.drawStr((128 - oled.getStrWidth(b)) / 2, 63, b);
}

// GPS (Heltec V4 with the GPS kit, switched on in the GPS tab): where, how high, how fast,
// the ham radio grid square, and the satellites.
static void gridSquare(double lat, double lon, char* out) {           // Maidenhead locator, 6 characters
  double x = lon + 180, y = lat + 90;
  out[0] = 'A' + (int)(x / 20); out[1] = 'A' + (int)(y / 10);
  out[2] = '0' + (int)fmod(x / 2, 10); out[3] = '0' + (int)fmod(y, 10);
  out[4] = 'a' + (int)fmod(x * 12, 24); out[5] = 'a' + (int)fmod(y * 24, 24); out[6] = 0;
}
static void drawGpsPage() {
  double lat, lon; float alt, kmh; int sats, view;
  bool fix = gpsScreen(lat, lon, alt, kmh, sats, view);
  char b[40];
  if (!fix) {
    header("GPS");
    oled.setFont(u8g2_font_6x10_tf);
    if (!gpsTalking()) { drawPass(30, "No word from the GPS", 0); oled.setFont(u8g2_font_5x7_tf); drawPass(44, "Is the GPS kit plugged in?", 0); }
    else {
      drawPass(30, "Looking for satellites", 0);
      oled.setFont(u8g2_font_5x7_tf);
      snprintf(b, sizeof b, "%d in view", view); oled.drawStr((128 - oled.getStrWidth(b)) / 2, 44, b);
      oled.drawStr((128 - oled.getStrWidth("Best outdoors, sky in view")) / 2, 62, "Best outdoors, sky in view");
      // a little radar sweep, so it's clearly working
      float a = (millis() % 2000) / 2000.0f * 2 * (float)M_PI;
      oled.drawCircle(118, 22, 6); oled.drawLine(118, 22, 118 + (int)lroundf(sinf(a) * 6), 22 - (int)lroundf(cosf(a) * 6));
      scrolling = true;
    }
    return;
  }
  snprintf(b, sizeof b, "GPS \xB7 %d SATS", sats); header(b);
  oled.setFont(u8g2_font_6x10_tf);
  snprintf(b, sizeof b, "%c %.5f", lat >= 0 ? 'N' : 'S', fabs(lat)); oled.drawStr(0, 22, b);
  snprintf(b, sizeof b, "%c %.5f", lon >= 0 ? 'E' : 'W', fabs(lon)); oled.drawStr(0, 33, b);
  oled.setFont(u8g2_font_5x7_tf);
  if (isnan(alt)) snprintf(b, sizeof b, "alt --"); else snprintf(b, sizeof b, "%.0f ft", alt * 3.28084f);
  oled.drawStr(128 - oled.getStrWidth(b), 22, b);
  if (isnan(kmh)) snprintf(b, sizeof b, "-- mph"); else snprintf(b, sizeof b, "%.0f mph", kmh * 0.621371f);
  oled.drawStr(128 - oled.getStrWidth(b), 33, b);
  char g[8]; gridSquare(lat, lon, g);
  oled.setFont(u8g2_font_helvB10_tf);
  snprintf(b, sizeof b, "Grid %s", g); oled.drawStr((128 - oled.getStrWidth(b)) / 2, 58, b);
  // the satellites in use as dots along the bottom of the blue part
  for (int i = 0; i < sats && i < 24; i++) oled.drawDisc(4 + i * 5, 42, 1);
}

// The top 6 news headlines, one after another, each scrolling by once.
static char nh[NEWS_MAX][NEWS_LEN]; static int nhN = 0; static char nhSrc[16];
static uint32_t headlineMs(const char* t) { oled.setFont(u8g2_font_helvB12_tf); return max<uint32_t>(4500, passMs(oled.getStrWidth(t))); }
static uint32_t newsDuration() {
  nhN = newsCopy(nh, NEWS_MAX, nhSrc, sizeof nhSrc);              // (a snapshot for the whole page)
  uint32_t t = 0; for (int i = 0; i < nhN; i++) t += headlineMs(nh[i]);
  return t ? t : 6000;
}
static void drawNewsPage(uint32_t el) {
  if (!nhN) nhN = newsCopy(nh, NEWS_MAX, nhSrc, sizeof nhSrc);
  if (!nhN) return;
  int i = 0; uint32_t start = 0;
  while (i < nhN - 1 && el - start >= headlineMs(nh[i])) { start += headlineMs(nh[i]); i++; }
  char b[32]; snprintf(b, sizeof b, "NEWS \xB7 %d OF %d", i + 1, nhN);
  header(b);
  oled.setFont(u8g2_font_helvB12_tf);
  drawPass(36, nh[i], el - start);
  scrolling = true;
  // where it's from, and dots for the headlines, in the bottom strip
  oled.setFont(u8g2_font_5x7_tf);
  oled.drawStr(0, 62, nhSrc);
  for (int k = 0; k < nhN; k++) { int x = 128 - (nhN - k) * 8 + 3; if (k == i) oled.drawDisc(x, 58, 2); else oled.drawCircle(x, 58, 2); }
}

#if defined(SHELF_P4)
#include "p4_ham.h"   // Ham Clock card data (band outlook)
// ---- native 1024x600 rendering of clock/chart pages in the page area (24,24,640x320):
// AA fonts, color gradients, smooth AA lines instead of the 128x64 mirror scaled 5x.
namespace nat {
using namespace p4lcd;
static const int AX=24, AY=24, AW=640, AH=320;
static uint16_t INKc(){return rgb(231,240,255);} static uint16_t DIMc(){return rgb(140,165,190);}
static uint16_t ACC(){return rgb(0,220,200);} static uint16_t GOLD(){return rgb(255,190,60);}
static uint16_t BLUE(){return rgb(70,160,255);} static uint16_t RED(){return rgb(255,90,80);}
static void bg(){ fill(0,0,W,AY,rgb(0,0,0),false); fill(0,AY+AH,W,H-AY-AH,rgb(0,0,0),false);
  fill(0,AY,AX,AH,rgb(0,0,0),false); fill(AX+AW,AY,W-AX-AW,AH,rgb(0,0,0),false);   // margins too: present cache-line expansion copies shadow just outside the card
  gradV(AX,AY,AW,AH,rgb(16,34,52),rgb(6,12,22)); }
static void title(const char*t,const char*r=nullptr){
  text(AX+22,AY+12,t,u8g2_font_helvB24_tf,INKc(),rgb(14,30,46));
  if(r){int w=textW(r,u8g2_font_helvB18_tf); text(AX+AW-22-w,AY+18,r,u8g2_font_helvB18_tf,ACC(),rgb(14,30,46));}
  gradV(AX+22,AY+58,AW-44,3,ACC(),rgb(0,90,110));
}
static void center(int y,const char*t,const uint8_t*f,uint16_t c,int scale=1,uint16_t bgc=0){
  int w=textW(t,f,scale); text(AX+(AW-w)/2,y,t,f,c,bgc?bgc:rgb(10,22,36),scale);
}
static int natLastPage=-1; static uint32_t natLastFull=0;
static bool watch(){
  struct timeval tv; gettimeofday(&tv,nullptr);
  time_t lt=tv.tv_sec+(time_t)shelfTzMin()*60; struct tm t; gmtime_r(&lt,&t);
  static int lastSec=-1,lastMin=-1;
  bool full = true;   // 3.6.71: full batched redraw each second -- partial redraw left a stray white line across the card (stale shadow/present edge)
  if(!full && t.tm_sec==lastSec){ scrolling=true; return true; }   // nothing changed: no flicker
  lastSec=t.tm_sec; lastMin=t.tm_min;
  float cx=AX+168,cy=AY+172,R=128;
  if(full){ bg(); natLastFull=millis();
    char b[48]; int dx=AX+360;
    snprintf(b,sizeof b,"%s",WDAY[t.tm_wday]); text(dx,AY+52,b,u8g2_font_helvB24_tf,ACC(),rgb(12,26,42));
    snprintf(b,sizeof b,"%d",t.tm_mday); text(dx,AY+92,b,u8g2_font_helvB24_tf,INKc(),rgb(10,22,36),3);
    snprintf(b,sizeof b,"%s %d",MON[t.tm_mon],t.tm_year+1900); text(dx,AY+210,b,u8g2_font_helvB18_tf,DIMc(),rgb(8,18,30));
  }
  // dirty rect: dial only (erase disc, redraw ticks+hands), digital seconds strip
  discAA(cx,cy,R+10,rgb(10,26,40)); ringAA(cx,cy,R+8,ACC(),3); ringAA(cx,cy,R-6,rgb(40,80,105),2);
  for(int i=0;i<60;i++){float a=i*(float)M_PI/30,ss=sinf(a),c=cosf(a);
    if(i%5==0) lineAA(cx+ss*(R-24),cy-c*(R-24),cx+ss*(R-10),cy-c*(R-10),i%15==0?GOLD():INKc(),i%15==0?6:4);
    else discAA(cx+ss*(R-14),cy-c*(R-14),2.2f,DIMc());}
  float sec=t.tm_sec, mn=t.tm_min+t.tm_sec/60.0f, hr=(t.tm_hour%12)+mn/60.0f;
  auto hand=[&](float a,float len,uint16_t c,float w){lineAA(cx-sinf(a)*14,cy+cosf(a)*14,cx+sinf(a)*len,cy-cosf(a)*len,c,w);};
  hand(hr*(float)M_PI/6,R*0.52f,INKc(),11); hand(mn*(float)M_PI/30,R*0.78f,INKc(),8);
  hand(sec*(float)M_PI/30,R*0.86f,RED(),3.5f);
  discAA(cx,cy,9,GOLD()); discAA(cx,cy,4,rgb(20,30,40));
  // Present the dial on its own (3.6.69): batching dial+calendar/time strip
  // into one big union present each second left a tear line through the
  // calendar/time column as scanout crossed the copy frontier.
  if(batchDepth>0){ endBatch(); beginBatch(); }
  char b[48]; int dx=AX+360;
  gradV(dx,AY+248,260,40,rgb(7,15,26),rgb(6,12,22));
  snprintf(b,sizeof b,"%d:%02d:%02d %s",t.tm_hour%12?t.tm_hour%12:12,t.tm_min,t.tm_sec,t.tm_hour<12?"AM":"PM");
  text(dx,AY+252,b,u8g2_font_helvB18_tf,GOLD(),rgb(7,15,26));
  scrolling=true; return true;
}
static bool clock(){
  struct tm t; localNow(&t); char b[64];
  static int lastSec=-1,lastMin=-1;
  bool full = true;   // 3.6.71: see watch() -- erase stray line, batched so no flicker
  if(!full && t.tm_sec==lastSec){ scrolling=true; return true; }
  float cx=AX+AW/2,cy=AY+148,R=118;
  if(full){ bg(); natLastFull=millis(); lastMin=t.tm_min;
    ringAA(cx,cy,R,rgb(35,70,95),5);
    int h=t.tm_hour%12?t.tm_hour%12:12;
    // scale 3 = aw34 atlas (all glyphs); scale 4 = aw118 splash atlas (AC9HP only, no digits!)
    snprintf(b,sizeof b,"%d:%02d",h,t.tm_min);
    int w=textW(b,u8g2_font_helvB24_tf,3);
    text(AX+(AW-w)/2-24,AY+92,b,u8g2_font_helvB24_tf,INKc(),rgb(11,24,40),3);
    snprintf(b,sizeof b,"%s",t.tm_hour<12?"AM":"PM");
    text(AX+(AW+w)/2-12,AY+168,b,u8g2_font_helvB24_tf,ACC(),rgb(9,20,34));
    snprintf(b,sizeof b,"%s, %s %d, %d",WDAY[t.tm_wday],MON[t.tm_mon],t.tm_mday,t.tm_year+1900);
    center(AY+278,b,u8g2_font_helvB18_tf,DIMc());
    lastSec=-1;
  }
  // per-second dirty update: arc dots since last second + :ss strip only
  int from = lastSec<0?0:lastSec+1;
  for(int sec=from;sec<=t.tm_sec;sec++){float a=sec*(float)M_PI/30;
    discAA(cx+sinf(a)*R,cy-cosf(a)*R,4.2f,sec>53?RED():ACC());}
  lastSec=t.tm_sec;
  if(batchDepth>0){ endBatch(); beginBatch(); }   // arc dots present apart from seconds strip (tear line)
  gradV((int)cx-52,AY+206,104,36,rgb(8,18,30),rgb(7,15,26));
  snprintf(b,sizeof b,":%02d",t.tm_sec);
  int w=textW(b,u8g2_font_helvB24_tf); text((int)cx-w/2,AY+208,b,u8g2_font_helvB24_tf,ACC(),rgb(8,18,30));
  scrolling=true; return true;
}
static bool wx(){
  static float v[WX_HOURS]; uint32_t start=0; int n=wxHistoryCopy(v,WX_HOURS,&start);
  bg(); char b[64];
  if(n<2){title("OUTSIDE - LAST 4 DAYS"); center(AY+130,"Outside temperature",u8g2_font_helvB18_tf,INKc());
    center(AY+180,wxStatusText(),u8g2_font_helvR18_tf,DIMc()); return true;}
  for(int i=0;i<n;i++) if(!isfinite(v[i])||v[i]<-100||v[i]>160) v[i]=i?v[i-1]:60;   // never graph NaN/garbage
  float lo=v[0],hi=v[0]; for(int i=1;i<n;i++){lo=min(lo,v[i]);hi=max(hi,v[i]);}
  float dlo=lo,dhi=hi; if(lo<45&&hi>20){dlo=min(dlo,32.0f);dhi=max(dhi,32.0f);}
  if(dhi-dlo<10){float m=(dhi+dlo)/2;dlo=m-5;dhi=m+5;}
  snprintf(b,sizeof b,"%.0f\xC2\xB0""F now",v[n-1]); title("OUTSIDE - 4 DAYS",b);
  const int X0=AX+58,X1=AX+AW-26,Y0=AY+84,Y1=AY+252;
  auto Y=[&](float f){return Y1-(f-dlo)*(Y1-Y0)/(dhi-dlo);};
  auto X=[&](int i){return X0+(float)(i+WX_HOURS-n)*(X1-X0)/(WX_HOURS-1);};
  // gridlines + y labels
  for(int g=0;g<=4;g++){float f=dlo+(dhi-dlo)*g/4; int y=(int)Y(f);
    lineAA(X0,y,X1,y,rgb(32,58,80),1.2f);
    snprintf(b,sizeof b,"%.0f",f); int w=textW(b,u8g2_font_6x10_tf);
    text(X0-8-w,y-8,b,u8g2_font_6x10_tf,DIMc(),rgb(10,22,36));}
  // day separators + labels
  long off=(long)shelfTzMin()*60; uint32_t firstLocal=start+off;
  uint32_t mid=(firstLocal/86400+1)*86400; float prevX=X(0);
  for(;;mid+=86400){int hi_=(int)((mid-firstLocal)/3600); float mx=hi_<n?X(hi_):X(n-1);
    time_t dayT=(time_t)(mid-86400); struct tm d; gmtime_r(&dayT,&d);
    char nm[4]; snprintf(nm,sizeof nm,"%.3s",WDAY[d.tm_wday]);
    if(mx-prevX>50){int w=textW(nm,u8g2_font_6x10_tf); text((int)((prevX+mx)/2)-w/2,Y1+10,nm,u8g2_font_6x10_tf,DIMc(),rgb(7,15,26));}
    if(hi_>=n)break; lineAA(mx,Y0,mx,Y1,rgb(45,75,100),1.2f); prevX=mx;}
  // gradient area fill under curve (smooth interpolated)
  for(int px=X0;px<=X1;px++){
    float fi=(float)(px-X0)*(WX_HOURS-1)/(X1-X0)-(WX_HOURS-n);
    if(fi<0||fi>n-1)continue; int i=min((int)fi,n-2); float fr=fi-i;
    float f=v[i]*(1-fr)+v[i+1]*fr; int y=(int)Y(f);
    // color by temperature: blue cold -> teal -> gold -> red hot
    uint16_t c=f<32?BLUE():f<55?ACC():f<75?GOLD():RED();
    gradV(px,y,1,Y1-y,blend565(c,rgb(8,18,30),120),rgb(8,18,30));
  }
  // smooth thick line, color segments
  for(int i=1;i<n;i++){float f=(v[i]+v[i-1])/2;
    uint16_t c=f<32?BLUE():f<55?ACC():f<75?GOLD():RED();
    lineAA(X(i-1),Y(v[i-1]),X(i),Y(v[i]),c,3.5f);}
  // freezing line
  if(32>=dlo&&32<=dhi){int fy=(int)Y(32);
    for(int x=X0;x<X1;x+=14) lineAA(x,fy,min(x+8,X1),fy,rgb(150,210,255),2);
    text(X0+4,fy-22,"32 freezing",u8g2_font_6x10_tf,rgb(150,210,255),rgb(10,22,36));}
  // hi/lo markers
  int ihi=0,ilo=0; for(int i=1;i<n;i++){if(v[i]>v[ihi])ihi=i; if(v[i]<v[ilo])ilo=i;}
  discAA(X(ihi),Y(v[ihi]),5,RED()); discAA(X(ilo),Y(v[ilo]),5,BLUE());
  snprintf(b,sizeof b,"%.0f",hi); text((int)X(ihi)-10,(int)Y(hi)-30,b,u8g2_font_6x10_tf,RED(),rgb(12,26,42));
  snprintf(b,sizeof b,"%.0f",lo); text((int)X(ilo)-10,(int)Y(lo)+8,b,u8g2_font_6x10_tf,BLUE(),rgb(8,18,30));
  discAA(X(n-1),Y(v[n-1]),6,INKc()); ringAA(X(n-1),Y(v[n-1]),10,ACC(),2.5f);
  snprintf(b,sizeof b,"lo %.0f\xC2\xB0   hi %.0f\xC2\xB0",lo,hi);
  center(AY+AH-30,b,u8g2_font_helvR18_tf,DIMc());
  return true;
}
static bool temp(){
  bg(); title("TEMPERATURE"); char b[96];
  // Degree mark drawn as a ring: the Audiowide atlas has no degree glyph, so
  // "37\xC2\xB0" "C" used to render a blank gap and the C/F strings overlapped.
  auto degVal = [&](int x, int y, const char* num, const char* unit, int scale, uint16_t col, uint16_t bgc) {
    int w = text(x, y, num, u8g2_font_helvB24_tf, col, bgc, scale);
    int r = 7 * scale;
    ringAA(x + w + r + 2, y + r + 4, (float)r, col, 3.0f * scale);
    int uw = text(x + w + 2 * r + 8, y, unit, u8g2_font_helvB24_tf, col, bgc, scale);
    return w + 2 * r + 8 + uw;
  };
  // ---- outside, from the weather service (Open-Meteo by ZIP/location)
  float outF; uint32_t ageMin = 0;
  text(AX+22, AY+72, "OUTSIDE", u8g2_font_helvB18_tf, ACC(), rgb(12,26,42));
  String place = shelfSafeMode() ? String("") : wxPlaceName();   // safe mode: no weather fetch, no place, placeholder below
  if (place.length()) {
    place.replace(" (from your internet address)", " (approx)");
    while (place.length() > 4 && textW(place.c_str(), u8g2_font_helvR18_tf) > 330)
      place = place.substring(0, place.length() - 1);
    int pw = textW(place.c_str(), u8g2_font_helvR18_tf);
    text(AX+AW-22-pw, AY+72, place.c_str(), u8g2_font_helvR18_tf, DIMc(), rgb(12,26,42));
  }
  if (wxOutside(outF, ageMin)) {
    snprintf(b, sizeof b, "%.0f", outF);
    int w = degVal(AX+22, AY+104, b, "F", 3, INKc(), rgb(11,24,40));
    snprintf(b, sizeof b, "%.0f", (outF - 32) * 5 / 9);
    degVal(AX+40+w, AY+140, b, "C", 2, DIMc(), rgb(10,22,36));
    if (ageMin < 2) snprintf(b, sizeof b, "Weather service, just updated");
    else if (ageMin < 90) snprintf(b, sizeof b, "Weather service, updated %u min ago", (unsigned)ageMin);
    else snprintf(b, sizeof b, "Weather service, updated %u h ago (offline?)", (unsigned)(ageMin / 60));
    text(AX+22, AY+216, b, u8g2_font_helvR18_tf, DIMc(), rgb(8,18,30));
  } else {
    text(AX+22, AY+120, shelfSafeMode() ? "Safe mode - weather off" : "No outside reading yet", u8g2_font_helvB24_tf, DIMc(), rgb(11,24,40));
    if (shelfSafeMode()) snprintf(b, sizeof b, "Normal boot fetches outside temp");
    else snprintf(b, sizeof b, "%s", wxStatusText());
    text(AX+22, AY+176, b, u8g2_font_helvR18_tf, DIMc(), rgb(10,22,36), 1, AW-44);
    if (!shelfSafeMode()) text(AX+22, AY+206, "Set Weather ZIP in Settings if wrong place", u8g2_font_6x10_tf, DIMc(), rgb(9,20,34), 1, AW-44);
  }
  gradV(AX+22, AY+238, AW-44, 2, rgb(40,80,105), rgb(20,45,65));
  // ---- CPU die, small and labelled as silicon, not room temperature.
  // Layout (3.6.72): text row, then full-width gauge below it, then uptime
  // -- the old side-by-side gauge overlapped the CPU text (Wayne photo).
  float c = shelfCpuTempC();
  if (!isnan(c)) {
    snprintf(b, sizeof b, "CPU die %.0f\xC2\xB0" "C / %.0f\xC2\xB0" "F (approx)", c, c * 9 / 5 + 32);
    text(AX+22, AY+248, b, u8g2_font_helvB18_tf, c < 60 ? ACC() : c < 75 ? GOLD() : RED(), rgb(8,18,30), 1, AW-44);
    float frac = constrain((c - 20) / 70.0f, 0.03f, 1.0f);
    roundRect(AX+22, AY+278, AW-44, 12, 6, rgb(30,55,78));
    gradV(AX+25, AY+281, (int)((AW-50)*frac), 6, ACC(), BLUE());
  }
  uint32_t up = millis()/60000;
  if (up >= 1440) snprintf(b, sizeof b, "Up %ud %uh   %u KB free   %u MHz", (unsigned)(up/1440), (unsigned)(up%1440/60), (unsigned)(ESP.getFreeHeap()/1024), (unsigned)getCpuFrequencyMhz());
  else snprintf(b, sizeof b, "Up %uh %um   %u KB free   %u MHz", (unsigned)(up/60), (unsigned)(up%60), (unsigned)(ESP.getFreeHeap()/1024), (unsigned)getCpuFrequencyMhz());
  center(AY+AH-24, b, u8g2_font_6x10_tf, DIMc());
  scrolling=true; return true;
}
static bool status(){
  bg(); title("THE SHELF",onSD?"microSD":"board flash"); char b[96];
  if(staOK){snprintf(b,sizeof b,"%s.local",hostName.c_str()); text(AX+22,AY+84,b,u8g2_font_helvB24_tf,INKc(),rgb(12,26,42));
    snprintf(b,sizeof b,"Wi-Fi %d dBm    IP %s",WiFi.RSSI(),WiFi.localIP().toString().c_str());
    text(AX+22,AY+136,b,u8g2_font_helvR18_tf,DIMc(),rgb(10,22,36));
    // signal bars chart
    int bars=constrain((WiFi.RSSI()+90)/10,0,5);
    for(int i=0;i<5;i++){int h=14+i*12; gradV(AX+520+i*20,AY+150-h,14,h,i<bars?ACC():rgb(35,60,82),i<bars?rgb(0,100,110):rgb(20,38,55));}
  } else if(apActive){snprintf(b,sizeof b,"%s %s",firstSetup?"Join":"WiFi",ownSSID.c_str());
    text(AX+22,AY+84,b,u8g2_font_helvB24_tf,INKc(),rgb(12,26,42));
    snprintf(b,sizeof b,"%s    IP %s",ownPass.length()>=8?("Password: "+ownPass).c_str():"Open network",WiFi.softAPIP().toString().c_str());
    text(AX+22,AY+136,b,u8g2_font_helvR18_tf,DIMc(),rgb(10,22,36));
  } else {text(AX+22,AY+84,"Connecting Wi-Fi...",u8g2_font_helvB24_tf,INKc(),rgb(12,26,42));
    text(AX+22,AY+136,wifiSSID.c_str(),u8g2_font_helvR18_tf,DIMc(),rgb(10,22,36));}
  if(storeTotal){
    float frac=(float)storeUsed/storeTotal;
    snprintf(b,sizeof b,"Storage  %.0f%% used",frac*100); text(AX+22,AY+196,b,u8g2_font_helvB18_tf,INKc(),rgb(8,18,30));
    String fr=fmtShort(storeTotal-storeUsed)+" free"; int w=textW(fr.c_str(),u8g2_font_helvR18_tf);
    text(AX+AW-22-w,AY+196,fr.c_str(),u8g2_font_helvR18_tf,DIMc(),rgb(8,18,30));
    int gx=AX+22,gw=AW-44; roundRect(gx,AY+232,gw,26,13,rgb(30,55,78));
    uint16_t c=frac<0.75f?ACC():frac<0.9f?GOLD():RED();
    if(frac>0.01f) gradV(gx+3,AY+235,(int)((gw-6)*frac),20,c,blend565(c,rgb(0,0,0),130));
    // donut
    float cx=AX+AW-70,cy=AY+118; ringAA(cx,cy,34,rgb(35,60,82),11);
    for(float a=0;a<frac*2*(float)M_PI;a+=0.03f) discAA(cx+sinf(a)*34,cy-cosf(a)*34,5.5f,c);
  }
  snprintf(b,sizeof b,"v%s   tap 1x hold  2x next",FW_VERSION);
  center(AY+AH-30,b,u8g2_font_helvR18_tf,DIMc());
  return true;
}

static int wrapText(int x,int y,int maxW,const char*t,const uint8_t*f,uint16_t c,int lh,int maxY,uint16_t bgc=0){
  String line, word;
  auto flush=[&](){ if(line.length()&&y<maxY){ text(x,y,line.c_str(),f,c,bgc?bgc:rgb(9,20,34),1,maxW); y+=lh; line=""; } };
  for(const char* p=t;;p++){
    if(*p==' '||*p=='\0'){
      if(word.length()){
        String cand=line.length()?line+" "+word:word;
        if(textW(cand.c_str(),f)>maxW && line.length()){ flush(); line=word; } else line=cand;
        word="";
      }
      if(*p=='\0') break;
    } else word+=*p;
  }
  flush(); return y;
}
static bool history(){
  bg(); struct tm t; localNow(&t); char b[64];
  snprintf(b,sizeof b,"%s %d",MON[t.tm_mon],t.tm_mday); title("TODAY IN HISTORY",b);
  static char ev[HIST_MAX][HIST_LEN]; int n=historyCopy(ev,HIST_MAX);
  if(!n){ center(AY+140,"Getting history...",u8g2_font_helvB18_tf,DIMc()); return true; }
  int y=AY+76;
  for(int i=0;i<n && y<AY+AH-40;i++){
    discAA(AX+30,y+12,5,i%2?GOLD():ACC());
    y=wrapText(AX+48,y,AW-76,ev[i],u8g2_font_helvR18_tf,INKc(),27,AY+AH-16)+8;
  }
  return true;
}
// built-in observances: fixed dates + movable (US holidays, Easter-based)
struct Obs{int mon,day; const char* name;};
static const Obs OBS[]={
 {1,1,"New Year's Day"},{1,20,"Inauguration Day (US, every 4 yrs)"},{2,2,"Groundhog Day"},{2,12,"Lincoln's Birthday"},
 {2,14,"Valentine's Day"},{2,22,"Washington's Birthday"},{3,14,"Pi Day"},{3,17,"St. Patrick's Day"},
 {3,20,"First Day of Spring (approx)"},{4,1,"April Fools' Day"},{4,15,"Tax Day (US)"},{4,22,"Earth Day"},
 {5,4,"Star Wars Day - May the 4th"},{5,5,"Cinco de Mayo"},{6,14,"Flag Day (US)"},{6,19,"Juneteenth"},
 {6,20,"First Day of Summer (approx)"},{7,4,"Independence Day (US)"},{8,26,"International Dog Day"},
 {9,11,"Patriot Day (US)"},{9,19,"Talk Like a Pirate Day"},{9,22,"First Day of Fall (approx)"},
 {10,4,"World Animal Day"},{10,16,"World Food Day"},{10,31,"Halloween"},{11,1,"All Saints' Day"},
 {11,11,"Veterans Day / Armistice Day"},{12,7,"Pearl Harbor Remembrance"},{12,21,"First Day of Winter (approx)"},
 {12,24,"Christmas Eve"},{12,25,"Christmas Day"},{12,26,"Boxing Day"},{12,31,"New Year's Eve"},
 {1,27,"Holocaust Remembrance Day"},{3,8,"International Women's Day"},{4,23,"World Book Day"},
 {5,1,"May Day / Intl Workers' Day"},{6,5,"World Environment Day"},{7,20,"Moon Landing Day (1969)"},
 {8,12,"International Youth Day"},{9,21,"International Day of Peace"},{10,1,"International Coffee Day"},
 {11,13,"World Kindness Day"},{12,10,"Human Rights Day"},{2,4,"World Cancer Day"},{3,3,"World Wildlife Day"},
 {4,7,"World Health Day"},{5,31,"World No Tobacco Day"},{6,8,"World Oceans Day"},{8,19,"World Photography Day"},
 {10,10,"World Mental Health Day"},{11,20,"Universal Children's Day"},
};
static int nthWeekday(int y,int m,int wd,int nth){ // day-of-month of nth weekday (wd 0=Sun)
  struct tm t={}; t.tm_year=y-1900; t.tm_mon=m-1; t.tm_mday=1; mktime(&t);
  int first=1+((wd-t.tm_wday+7)%7); return first+(nth-1)*7;
}
static int lastWeekday(int y,int m,int wd){
  struct tm t={}; t.tm_year=y-1900; t.tm_mon=m; t.tm_mday=0; mktime(&t); // last day of month m
  return t.tm_mday-((t.tm_wday-wd+7)%7);
}
static void easterSunday(int y,int& m,int& d){ // Anonymous Gregorian computus
  int a=y%19,b=y/100,c=y%100,dd=b/4,e=b%4,f=(b+8)/25,g=(b-f+1)/3;
  int h=(19*a+b-dd-g+15)%30,i=c/4,k=c%4,l=(32+2*e+2*i-h-k)%7;
  int mm=(a+11*h+22*l)/451; m=(h+l-7*mm+114)/31; d=((h+l-7*mm+114)%31)+1;
}
static int todayObservances(const struct tm& t, const char* out[], int max){
  int n=0, y=t.tm_year+1900, mon=t.tm_mon+1, day=t.tm_mday;
  auto add=[&](const char* s){ if(n<max) out[n++]=s; };
  for(auto&o:OBS) if(o.mon==mon&&o.day==day) add(o.name);
  struct Mov{int m,d; const char* name;} mov[16]; int nm=0;
  int em,ed; easterSunday(y,em,ed);
  auto addDays=[&](int m,int d,int delta,const char* name){
    struct tm x={}; x.tm_year=y-1900; x.tm_mon=m-1; x.tm_mday=d+delta; mktime(&x);
    mov[nm++]={x.tm_mon+1,x.tm_mday,name}; };
  addDays(em,ed,-47,"Mardi Gras"); addDays(em,ed,-46,"Ash Wednesday");
  addDays(em,ed,-7,"Palm Sunday"); addDays(em,ed,-2,"Good Friday"); addDays(em,ed,0,"Easter Sunday");
  mov[nm++]={1,nthWeekday(y,1,1,3),"Martin Luther King Jr. Day"};
  mov[nm++]={2,nthWeekday(y,2,1,3),"Presidents' Day (US)"};
  mov[nm++]={5,nthWeekday(y,5,0,2),"Mother's Day"};
  mov[nm++]={5,lastWeekday(y,5,1),"Memorial Day (US)"};
  mov[nm++]={6,nthWeekday(y,6,0,3),"Father's Day"};
  mov[nm++]={9,nthWeekday(y,9,1,1),"Labor Day (US)"};
  mov[nm++]={10,nthWeekday(y,10,1,2),"Columbus / Indigenous Peoples' Day"};
  mov[nm++]={11,nthWeekday(y,11,4,4),"Thanksgiving (US)"};
  for(int i=0;i<nm;i++) if(mov[i].m==mon&&mov[i].d==day) add(mov[i].name);
  return n;
}
static bool todayIs(){
  bg(); struct tm t; localNow(&t); char b[80];
  snprintf(b,sizeof b,"%s %d",MON[t.tm_mon],t.tm_mday); title("TODAY IS",b);
  const char* names[6]; int n=todayObservances(t,names,6);
  int y=AY+96;
  if(!n){
    snprintf(b,sizeof b,"%s, %s %d",WDAY[t.tm_wday],MON[t.tm_mon],t.tm_mday);
    center(y,b,u8g2_font_helvB24_tf,INKc()); y+=64;
    center(y,"No major holiday or observance today.",u8g2_font_helvR18_tf,DIMc()); y+=40;
    center(y,"Make it a good one anyway.",u8g2_font_helvR18_tf,ACC());
    return true;
  }
  for(int i=0;i<n;i++){
    discAA(AX+AW/2- textW(names[i],u8g2_font_helvB24_tf)/2 -26, y+18, 8, (i%2?GOLD():ACC()));
    center(y,names[i],u8g2_font_helvB24_tf,i%2?GOLD():INKc()); y+=58;
  }
  snprintf(b,sizeof b,"%s, %s %d, %d",WDAY[t.tm_wday],MON[t.tm_mon],t.tm_mday,t.tm_year+1900);
  center(AY+AH-44,b,u8g2_font_helvR18_tf,DIMc());
  return true;
}
static bool comic(){
  bg(); char title_[96], alt[320]; int num=0;
  title("JOKE OF THE DAY","xkcd");
  if(!comicCopy(title_,sizeof title_,alt,sizeof alt,&num)){
    center(AY+140,"Getting today's comic...",u8g2_font_helvB18_tf,DIMc()); return true; }
  char b[64]; snprintf(b,sizeof b,"#%d",num);
  text(AX+AW-22-textW(b,u8g2_font_helvB18_tf),AY+64,b,u8g2_font_helvB18_tf,GOLD(),rgb(12,26,42));
  int y=wrapText(AX+40,AY+84,AW-80,title_,u8g2_font_helvB24_tf,INKc(),40,AY+190);
  y=wrapText(AX+40,y+14,AW-80,alt,u8g2_font_helvR18_tf,DIMc(),27,AY+AH-44);
  center(AY+AH-36,"xkcd.com - CC BY-NC 2.5 (title + alt text; art on the web)",u8g2_font_6x10_tf,DIMc());
  return true;
}

// Color of the Day, themed in the day's own color (Wayne: "color of the day
// might as well be in the theme of the color its the day of"). Background is
// the color; text black or white, whichever contrasts better by relative
// luminance (WCAG ratio), so light colors (Cream, Lemon) get dark text and
// dark ones (Navy, Eggplant) get white.
static bool colorPage(){
  int c=todaysColor();
  int R=DAILY_COLOR_RGB[c][0], G=DAILY_COLOR_RGB[c][1], B=DAILY_COLOR_RGB[c][2];
  auto lin=[](int v){ float f=v/255.0f; return f<=0.03928f?f/12.92f:powf((f+0.055f)/1.055f,2.4f); };
  float lum=0.2126f*lin(R)+0.7152f*lin(G)+0.0722f*lin(B);
  float vsBlack=(lum+0.05f)/0.05f, vsWhite=1.05f/(lum+0.05f);
  bool dark=vsBlack>=vsWhite;                       // dark text on light color
  uint16_t ink=dark?rgb(18,18,22):rgb(255,255,255);
  uint16_t dim=dark?rgb(52,52,60):rgb(228,232,238);
  uint16_t bgc=rgb(R,G,B);
  auto shade=[&](float k){ return rgb(min(255,(int)(R*k)),min(255,(int)(G*k)),min(255,(int)(B*k))); };
  gradV(AX,AY,AW,AH,shade(1.12f),shade(0.82f));     // the color, gently graded
  center(AY+26,"COLOR OF THE DAY",u8g2_font_helvB18_tf,dim,1,bgc);
  // name as big as fits
  const char* nm=DAILY_COLOR_NAMES[c];
  int scale=textW(nm,u8g2_font_helvB24_tf,3)<=AW-70?3:(textW(nm,u8g2_font_helvB24_tf,2)<=AW-70?2:1);
  int nw=textW(nm,u8g2_font_helvB24_tf,scale);
  // paint dot beside the name, ringed in the text color so it reads on itself
  float dotR=scale==3?26:(scale==2?19:13);
  discAA(AX+(AW-nw)/2-46,AY+118,dotR,bgc);
  ringAA(AX+(AW-nw)/2-46,AY+118,dotR,ink,3);
  text(AX+(AW-nw)/2,AY+118-18*scale,nm,u8g2_font_helvB24_tf,ink,bgc,scale);
  char hex[40]; snprintf(hex,sizeof hex,"#%02X%02X%02X",R,G,B);
  center(AY+178,hex,u8g2_font_helvB18_tf,dim,1,bgc);
  // meaning, wrapped, centered-ish block
  wrapText(AX+70,AY+222,AW-140,DAILY_COLOR_MEANINGS[c],u8g2_font_helvR18_tf,ink,30,AY+AH-18,bgc);
  return true;
}
// Ham Clock as a home-page frame like the other clock (Wayne): UTC time +
// band outlook tiles (green/yellow/red); tap the card for the full screen.
static bool hamclock(){
  // Start a fetch at most every 10 s from draw (3.6.71): paging onto this
  // card repeatedly must not churn fetch tasks; hamStart also no-ops if
  // fresh (<60 s) or busy, and claims atomically.
  { static uint32_t lastTry=0; uint32_t nowMs=millis();
    if(nowMs-lastTry>=10000){ lastTry=nowMs; hamStart(HAM_CLOCK); } }
  bg(); title("HAM CLOCK","tap for full screen");
  time_t now=time(nullptr); struct tm u; gmtime_r(&now,&u);
  char b[48]; snprintf(b,sizeof b,"%02d:%02d UTC",u.tm_hour,u.tm_min);
  text(AX+22,AY+70,b,u8g2_font_helvB24_tf,GOLD(),rgb(12,26,42),2);
  auto outlook=hamBandOutlook();
  if(outlook.empty()){
    center(AY+170,hamBusy(HAM_CLOCK)?"Fetching propagation from NOAA SWPC...":"No propagation data yet - tap for Ham Clock.",
           u8g2_font_helvB18_tf,DIMc());
    String hs=hamStatus(HAM_CLOCK);
    if(hs.length()&&!hamBusy(HAM_CLOCK)) center(AY+212,hs.c_str(),u8g2_font_6x10_tf,DIMc());
    return true;
  }
  const uint16_t COL[4]={rgb(220,50,40),rgb(240,200,40),rgb(60,200,90),rgb(30,160,70)};
  for(size_t i=0;i<outlook.size()&&i<9;i++){
    int tx=AX+22+(int)(i%3)*205, ty=AY+140+(int)(i/3)*58;
    int lv=outlook[i].level<0?0:outlook[i].level>3?3:outlook[i].level;
    fill(tx,ty,192,50,COL[lv],false);
    text(tx+12,ty+6,outlook[i].band.c_str(),u8g2_font_helvB18_tf,rgb(10,10,10),COL[lv],1,110);
    text(tx+12,ty+28,outlook[i].cond.c_str(),u8g2_font_6x10_tf,rgb(10,10,10),COL[lv],1,168);
    for(int seg=0;seg<4;seg++)
      fill(tx+128+seg*15,ty+8,11,10,seg<=lv?rgb(10,10,10):rgb(90,90,90),false);
  }
  flush(AX+22,AY+140,AW-44,174);
  return true;
}

// Cheap content signature per slow page: redraw only when what's shown
// actually changes (3.6.36). The old every-4s full bg+text redraw of static
// pages (Comic/History/Today) was the double-draw flicker in Wayne's video.
static uint32_t sig(int p){
  uint32_t s = 2166136261u;
  auto mix=[&](uint32_t v){ s=(s^v)*16777619u; };
  switch(p){
    case P_STATUS:
      mix(staOK?1:apActive?2:0); mix(firstSetup); mix(onSD);
      if(staOK){ mix(WiFi.RSSI()/5); mix((uint32_t)WiFi.localIP()); }
      mix(storeTotal? (uint32_t)(storeUsed>>20) : 0); mix(hostName.length());
      break;
    case P_TEMP:
      { float tc=shelfCpuTempC(); mix(isfinite(tc)?(uint32_t)lroundf(tc):0); } mix(millis()/60000); mix(ESP.getFreeHeap()>>16);
      break;
    case P_WXGRAPH: { static float v[WX_HOURS]; uint32_t st=0; int n=wxHistoryCopy(v,WX_HOURS,&st);
      mix(n); mix(st); if(n&&isfinite(v[n-1])) mix((uint32_t)lroundf(v[n-1]*2)); break; }
    case P_COLOR: mix(todaysColor()); break;
    case P_HAMCLOCK: mix(hamVersion(HAM_CLOCK)); mix(millis()/60000); break;
    case P_HISTORY: { static char ev[1][HIST_LEN]; int n=historyCopy(ev,1);
      mix(n); if(n) mix(strlen(ev[0])); break; }
    case P_TODAY: { struct tm tm_; localNow(&tm_); mix(tm_.tm_yday); mix(tm_.tm_year); break; }
    case P_COMIC: { char ti[96],al[64]; int num=0; bool ok=comicCopy(ti,sizeof ti,al,sizeof al,&num);
      mix(ok); mix(num); if(ok) mix(strlen(ti)); break; }
    default: mix(p); break;
  }
  return s;
}
static bool draw(int p){
  static uint32_t lastSig=0, lastDrawAt=0, lastCheck=0;
  bool r=false;
  p4lcd::Batch batch;   // compose whole page in shadow, present once
  switch(p){case P_WATCH:r=watch();break;case P_CLOCK:r=clock();break;
    case P_HISTORY: case P_TODAY: case P_COMIC: case P_COLOR: case P_HAMCLOCK:
    case P_WXGRAPH: case P_TEMP: case P_STATUS: {
      bool force = p!=natLastPage || pageAreaDirty || millis()-lastDrawAt>120000;
      if(!force && millis()-lastCheck<1000){ r=true; break; }
      lastCheck=millis();
      uint32_t s=sig(p);
      if(force || s!=lastSig){ lastSig=s; lastDrawAt=millis();
        r = p==P_WXGRAPH?wx():p==P_TEMP?temp():p==P_HISTORY?history():p==P_TODAY?todayIs():p==P_COMIC?comic():p==P_COLOR?colorPage():p==P_HAMCLOCK?hamclock():status(); }
      else r=true;   // unchanged: keep what's on screen (no redraw at all)
      break; }
    default:return false;}
  if(r){ natLastPage=p; pageAreaDirty=false; }
  return r;
}
} // namespace nat
#endif

// ---- the carousel
static bool pageReady(int p) {
  switch (p) {
    case P_NOW: return nowPlayingRecent() && npName[0];   // a song, game, program, video or picture
    case P_WATCH: case P_CLOCK: case P_AFFIRM: case P_COLOR: case P_EARTH: case P_HAMCLOCK: return clockOK();
    case P_WXGRAPH: return clockOK();
    case P_HISTORY: { static char t[1][HIST_LEN]; return clockOK() && historyCopy(t,1)>0; }
    case P_TODAY: return clockOK();
    case P_COMIC: { char a[8],b[8]; int n; return comicCopy(a,sizeof a,b,sizeof b,&n); }
    case P_GPS: return gpsRunning();
    case P_NEWS: { static char t[1][NEWS_LEN]; return newsCopy(t, 1, nullptr, 0) > 0; }
    default: return true;
  }
}
static uint32_t pageDuration(int p) {
  switch (p) {
    case P_STATUS: return 10000;
    case P_WATCH: return 9000;
    case P_CLOCK: return 6000;
    case P_TEMP: return 6000;
    case P_EARTH: return 9000;
    case P_GPS: return 9000;
    case P_NEWS: return newsDuration();
    case P_WXGRAPH: return 9000;
    case P_HISTORY: return 14000;
    case P_TODAY: return 8000;
    case P_COMIC: return 12000;
    case P_HAMCLOCK: return 9000;
    case P_NOW: return 10000;
    case P_AFFIRM: oled.setFont(u8g2_font_helvB12_tf); return max<uint32_t>(7000, passMs(oled.getUTF8Width(todaysAffirmation())));
    case P_COLOR: oled.setFont(u8g2_font_6x10_tf); return max<uint32_t>(7000, passMs(oled.getUTF8Width(DAILY_COLOR_MEANINGS[todaysColor()])));
  }
  return 8000;
}

static void drawScreen() {
  scrolling = false;
  if (!oledOK || !screenOn) return;
  uint32_t now = millis();
  bool skip = nextPageNow; nextPageNow = false;
  if (skip && nowPlayingFresh()) { npAt = (now - 30000) | 1; skip = false; }   // button: past the song
  oled.clearBuffer();
  // things to show right away: joining the Wi-Fi, setup, a Coms message, a song that just started
  bool urgent = firstSetup || (!staOK && !apActive) || (comsLastAt && now - comsLastAt < 15000);
  #if defined(SHELF_P4)
  if (urgent && (staOK || apActive) && !(comsLastAt && now - comsLastAt < 15000)) { nat::draw(P_STATUS); p4lcd::lastValid = false; return; }
#endif
  if (urgent) { drawStatusPage(); oled.sendBuffer(); return; }
  #if defined(SHELF_P4)
  { static bool wasFresh=false; bool fresh=nowPlayingFresh();
    if (fresh && !wasFresh) { p4lcd::frameAround(); p4lcd::invalidatePage(); }
    wasFresh=fresh; }
#endif
  if (nowPlayingFresh()) { drawNowPage(now - npAt); oled.sendBuffer(); return; }
  if (skip || (!pageHeld && now - pageAt >= pageLen) || !pageReady(page)) {   // held: two presses still turn it
    for (int i = 0; i < P_COUNT; i++) { page = (page + 1) % P_COUNT; if (pageReady(page)) break; }
    pageAt = now; pageLen = pageDuration(page);
  }
  uint32_t el = now - pageAt;
#if defined(SHELF_P4)
  static bool wasNative = false;
  if (nat::draw(page)) { wasNative = true; p4lcd::lastValid = false; return; }
  if (wasNative) { wasNative = false; nat::natLastPage = -1; p4lcd::frameAround(); p4lcd::lastValid = false; }
#endif
  switch (page) {
    case P_NOW: drawNowPage(el); break;
    case P_WATCH: drawWatchPage(); break;
    case P_CLOCK: drawClockPage(); break;
    case P_AFFIRM: drawAffirmPage(el); break;
    case P_COLOR: drawColorPage(el); break;
    case P_TEMP: drawTempPage(); break;
    case P_EARTH: drawEarthPage(); break;
    case P_GPS: drawGpsPage(); break;
    case P_NEWS: drawNewsPage(el); break;
    case P_WXGRAPH: drawWxGraphPage(); break;
    case P_HISTORY: case P_TODAY: case P_COMIC: drawClockPage(); break;  // OLED fallback (native on P4)
    default: drawStatusPage(); break;
  }
  if (holdNoteAt && now - holdNoteAt < 1500) {      // "Holding" / "Turning" for a moment after a press
    const char* t = pageHeld ? "Holding this page" : "Pages turning";
    oled.setFont(u8g2_font_6x10_tf);
    int w = oled.getStrWidth(t) + 8, x = (128 - w) / 2;
    oled.setDrawColor(0); oled.drawBox(x - 1, 21, w + 2, 16); oled.setDrawColor(1);
    oled.drawRFrame(x, 22, w, 14, 3); oled.drawStr(x + 4, 32, t);
    scrolling = true;                               // so it goes away on time
  } else holdNoteAt = 0;
  oled.sendBuffer();
}

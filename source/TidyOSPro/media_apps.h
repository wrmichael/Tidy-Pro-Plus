#include <memory>
#include <new>
#pragma once
// ====================================================================== Pictures + Music
// (included from apps.cpp)
//
// Pictures: shows JPEG, PNG and BMP files dithered to the screen's colours, like a classic Mac.
// The picture is decoded once into a cache file (one byte per pixel, on the SD card when
// it's on), and the window draws from that file - so a picture takes no RAM after loading.
// In the HTML5 edition "Full colour" opens the original in the browser.
//
// Music: the ESP32 has no speaker, so in the HTML5 edition the browser plays the music:
// TidyOS streams the file from the card and tells the page what to play.

#if __has_include("esp32/rom/tjpgd.h")
#include "esp32/rom/tjpgd.h"
#else
#include "tjpgd_p4.h"          // ESP32-P4: no TJpgDec in its ROM, so a copy is built in
#endif
#include "png_read.h"
#include "screen.h"
#include "fileserver.h"

static const int PV_W = 616, PV_H = 368;            // picture area

static std::string pvCache() { return dataPath("view.raw"); }

static bool isPictureFile(const char * n)
{
  const char * e = fileExt(n);
  return !strcmp(e, "jpg") || !strcmp(e, "jpeg") || !strcmp(e, "bmp") || !strcmp(e, "png");
}
static bool isMusicFile(const char * n)
{
  const char * e = fileExt(n);
  return !strcmp(e, "mp3") || !strcmp(e, "m4a") || !strcmp(e, "wav") || !strcmp(e, "ogg") || !strcmp(e, "opus") || !strcmp(e, "mid") || !strcmp(e, "midi");
}
static bool isMidiFile(const char * n) { const char * e = fileExt(n); return !strcmp(e, "mid") || !strcmp(e, "midi"); }

// a random song in dir (not cur); midiOnly: just .mid files. "" if there are none
static std::string randomSong(const std::string & dir, const std::string & cur, bool midiOnly, bool noMidi = false)
{
  // one pass, keeping just one name (a big MIDI folder can hold thousands: listing them all ran out of memory)
  DIR * dd = opendir(dir.c_str());
  if (!dd) return "";
  struct dirent * e;
  char pick[128] = "", any[128] = "";
  uint32_t n = 0, scanned = 0, t0 = millis();
  while ((e = readdir(dd)) != nullptr && scanned < 4000 && millis() - t0 < 1500) {
    ++scanned;
    if (e->d_name[0] == '.' || !isMusicFile(e->d_name) || (midiOnly && !isMidiFile(e->d_name)) || (noMidi && isMidiFile(e->d_name))) continue;
    if (!any[0]) strlcpy(any, e->d_name, sizeof(any));
    if (cur == e->d_name) continue;
    if (esp_random() % ++n == 0) strlcpy(pick, e->d_name, sizeof(pick));
    if ((scanned & 63) == 0) vTaskDelay(1);
  }
  closedir(dd);
  if (!pick[0]) strlcpy(pick, any, sizeof(pick));
  if (!pick[0]) return "";
  return joinPath(dir.c_str(), pick);
}

// the card's Music or MIDI folder (any capitalisation), or Documents
static std::string mediaFolder(bool midi)
{
  if (gSDMounted) {
    static const char * M[3] = { SD_MOUNT "/Music", SD_MOUNT "/music", SD_MOUNT "/MUSIC" };
    static const char * D[3] = { SD_MOUNT "/MIDI", SD_MOUNT "/Midi", SD_MOUNT "/midi" };
    for (int i = 0; i < 3; ++i) {
      DIR * t = opendir(midi ? D[i] : M[i]);
      if (t) { closedir(t); return midi ? D[i] : M[i]; }
    }
  }
  if (!gSDMounted && !midi) {                       // no card: the board's own Music folder
    DIR * t = opendir(FLASH_HOME "/Music");
    if (t) { closedir(t); return FLASH_HOME "/Music"; }
  }
  return documentsDir();
}

// ---- dithering to the running palette (ordered 4x4 Bayer)
struct Ditherer {
  int n;
  uint8_t pr[16], pg[16], pb[16], out[16];      // palette colours and their RGBA2222 bytes
  Ditherer() {
    n = gColors;
    for (int i = 0; i < n; ++i) {
      RGB888 c = themePal(i);
      pr[i] = c.R; pg[i] = c.G; pb[i] = c.B;
      out[i] = 0xC0 | ((c.B >> 6) << 4) | ((c.G >> 6) << 2) | (c.R >> 6);
    }
  }
  uint8_t px(int x, int y, int r, int g, int b) const {
    static const int8_t B4[4][4] = { { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 } };
    // a colour the screen has (white paper, black ink) is used as it is, with no dots
    for (int i = 0; i < n; ++i) if (abs(r - pr[i]) < 12 && abs(g - pg[i]) < 12 && abs(b - pb[i]) < 12) return out[i];
    int d = (2 * B4[y & 3][x & 3] - 15) * (n <= 2 ? 8 : 3);   // -120..+120 (pure white stays white, black black)
    r += d; g += d; b += d;
    int best = 0; long bd = 1L << 30;
    for (int i = 0; i < n; ++i) {
      long dr = r - pr[i], dg = g - pg[i], db = b - pb[i];
      long dd = dr * dr * 3 + dg * dg * 4 + db * db * 2;
      if (dd < bd) { bd = dd; best = i; }
    }
    return out[best];
  }
};

// ---- the picture cache (the shrunk, dithered picture the view paints from): 4 bits a pixel, so half the size it
// was - it lives on the board's small flash when there's no SD card. Header: width, height (2 x 16 bits), then
// the 16 palette bytes (RGBA2222); rows of (width + 1) / 2 bytes, two pixels each.
static uint8_t s_pvMap[256];
static uint8_t * s_pvRowBuf = nullptr;                // 1 KB, while a picture's cache is being written                          // RGBA2222 byte -> palette index
static int s_pvBpp = 4;                               // bits a pixel in the cache: 1 (black & white), 2 or 4
static void pvHeader(FILE * out, int w, int h)
{
  Ditherer d;
  uint8_t pal[16];
  memset(s_pvMap, 0, sizeof(s_pvMap));
  for (int i = 0; i < 16; ++i) { pal[i] = i < d.n ? d.out[i] : 0xC0; if (i < d.n) s_pvMap[d.out[i]] = i; }
  s_pvBpp = d.n <= 2 ? 1 : d.n <= 4 ? 2 : 4;
  uint16_t hd[3] = { (uint16_t)w, (uint16_t)h, (uint16_t)s_pvBpp };
  fwrite(hd, 2, 3, out);
  fwrite(pal, 1, 16, out);
}
static const int PV_HEAD = 22;
// the cache file, written through a 2 KB buffer: the flash is slow at many small writes (a row is ~120 bytes)
static char * s_pvOutBuf = nullptr;                   // its 2 KB write buffer, only while writing
static FILE * pvOpenOut()
{
  FILE * f = fopen(pvCache().c_str(), "wb");
  if (!f) return f;
  if (!s_pvOutBuf) s_pvOutBuf = (char *)malloc(2048);
  if (s_pvOutBuf) setvbuf(f, s_pvOutBuf, _IOFBF, 2048);
  if (!s_pvRowBuf) s_pvRowBuf = (uint8_t *)malloc(1024);
  return f;
}
static void pvCloseOut(FILE * f)
{
  if (f) fclose(f);
  free(s_pvOutBuf); s_pvOutBuf = nullptr;
  free(s_pvRowBuf); s_pvRowBuf = nullptr;
}
static int pvRowBytes(int w, int bpp) { return (w * bpp + 7) / 8; }
static void pvRows(FILE * out, const uint8_t * px, int w, int rows)
{
  static uint8_t sb[64];                              // (the 1 KB row buffer only exists while a picture is opened)
  uint8_t * b = s_pvRowBuf ? s_pvRowBuf : sb;
  const size_t bsz = s_pvRowBuf ? 1024 : sizeof(sb);
  int per = 8 / s_pvBpp, wc = imin(w, (int)bsz * per), rb = pvRowBytes(w, s_pvBpp);
  for (int r = 0; r < rows; ++r, px += w) {
    memset(b, 0, bsz);
    for (int x = 0; x < wc; ++x) b[x / per] |= s_pvMap[px[x]] << (8 - s_pvBpp - (x % per) * s_pvBpp);
    fwrite(b, 1, imin(rb, (int)bsz), out);
    for (int k = bsz; k < rb; ++k) fputc(0, out);
  }
}
// room for the cache? On the board's flash a nearly full disk gets very slow (it seemed to lock up), so keep
// a margin. "" or what to say.
static std::string pvRoom(int w, int h)
{
  std::string c = pvCache();
  if (c.compare(0, strlen(FLASH_MOUNT), FLASH_MOUNT) != 0) return "";
  int64_t t = 0, u = 0;
  if (!FileBrowser::getFSInfo(DriveType::SPIFFS, 0, &t, &u)) return "";
  int bpp = gColors <= 2 ? 1 : gColors <= 4 ? 2 : 4;
  int64_t need = PV_HEAD + (int64_t)pvRowBytes(w, bpp) * h + 48 * 1024, have = t - u;
  if (have >= need) return "";
  char b[200];
  snprintf(b, sizeof(b), "Not enough room on the board's storage to show this (needs %d KB free, has %d KB). Delete some files, or use an SD card. Save as PNG still works.",
           (int)(need / 1024), (int)(have / 1024));
  return b;
}

// ---- JPEG (tjpgd in the ESP32's ROM)
struct JpgJob {
  FILE * f;
  FILE * out;
  int w, h;
  uint8_t * stripe;          // w x 16 dithered pixels: one row of 8x8/16x16 blocks
  int stripeTop = -1, stripeRows = 0;
  Ditherer dz;
};
static UINT jpgIn(JDEC * jd, BYTE * buf, UINT n)
{
  JpgJob * j = (JpgJob *)jd->device;
  if (!buf) return fseek(j->f, n, SEEK_CUR) == 0 ? n : 0;
  return fread(buf, 1, n, j->f);
}
static UINT jpgOut(JDEC * jd, void * bitmap, JRECT * r)
{
  JpgJob * j = (JpgJob *)jd->device;
  if (j->stripeTop != r->top) {                      // a new row of blocks: write out the last one
    if (j->stripeTop >= 0) pvRows(j->out, j->stripe, j->w, j->stripeRows);
    j->stripeTop = r->top;
    j->stripeRows = 0;
    memset(j->stripe, 0xFF, (size_t)j->w * 16);
  }
  j->stripeRows = imax(j->stripeRows, imin(16, (int)r->bottom - j->stripeTop + 1));
  const uint8_t * p = (const uint8_t *)bitmap;
  for (int y = r->top; y <= r->bottom; ++y)
    for (int x = r->left; x <= r->right; ++x, p += 3)
      if (x < j->w && y - j->stripeTop < 16)
        j->stripe[(y - j->stripeTop) * j->w + x] = j->dz.px(x, y, p[0], p[1], p[2]);
  return 1;
}

// decodes a picture into the cache file; returns "" or an error message
static std::string pvDecode(const std::string & path, int & outW, int & outH, int & srcW, int & srcH)
{
  remove(pvCache().c_str());                          // (its room counts as free for the new one)
  FILE * f = fopen(path.c_str(), "rb");
  std::unique_ptr<char[]> inBuf(f ? new (std::nothrow) char[2048] : nullptr);   // read in 2 KB pieces (the flash is slow
  if (f && inBuf) setvbuf(f, inBuf.get(), _IOFBF, 2048);                           // at small reads) - freed when done
  if (!f) return "Can't open that file.";
  std::string err;
  const char * e = fileExt(path.c_str());
  if (!strcmp(e, "jpg") || !strcmp(e, "jpeg")) {
    void * work = malloc(3500);
    if (!work) { fclose(f); return "Not enough memory to open pictures."; }
    JpgJob j; j.f = f; j.out = nullptr; j.stripe = nullptr;
    JDEC jd;
    JRESULT res = jd_prepare(&jd, jpgIn, work, 3500, &j);
    if (res != JDR_OK) err = res == JDR_FMT3 ? "This JPEG type isn't supported (save it as a normal, not progressive, JPEG)." : "That JPEG couldn't be read.";
    else {
      srcW = jd.width; srcH = jd.height;
      int k = 0;                                   // decode at 1/1, 1/2, 1/4 or 1/8 size to fit
      while (k < 3 && ((int)(jd.width >> k) > PV_W || (int)(jd.height >> k) > PV_H)) ++k;
      j.w = jd.width >> k; j.h = jd.height >> k;  // (still too big at 1/8: the view shows the top-left)
      err = pvRoom(j.w, j.h);
      if (err.empty()) {
      j.stripe = (uint8_t *)malloc((size_t)j.w * 16 + 16);
      j.out = pvOpenOut();
      if (!j.stripe || !j.out) err = !j.stripe ? "Not enough memory to open this picture." : "Can't write the picture cache.";
      else {
        pvHeader(j.out, j.w, j.h);
        res = jd_decomp(&jd, jpgOut, k);
        if (j.stripeTop >= 0) pvRows(j.out, j.stripe, j.w, j.stripeRows);
        if (res != JDR_OK) err = "That JPEG is damaged.";
        outW = j.w; outH = j.h;
      }
      }
      pvCloseOut(j.out); j.out = nullptr;
      free(j.stripe);
    }
#ifndef __XTENSA__
    free(jd.data);                                 // (P4 shim: the file it read, if jd_decomp didn't run)
#endif
    free(work);
  } else if (!strcmp(e, "png")) {                   // PNG: row by row, shrunk to fit and dithered like the rest
    float sc = 1; int W = 0, H = 0, ow = 0, oh = 0, next = 0;
    uint8_t * line = nullptr; FILE * out = nullptr;
    std::string roomErr;
    Ditherer dz;
    err = pngr::read(f, [&](int w, int hh) {
      srcW = W = w; srcH = H = hh;
      sc = fmaxf(1.0f, fmaxf((float)w / PV_W, (float)hh / PV_H));
      ow = imax(1, (int)(w / sc)); oh = imax(1, (int)(hh / sc));
      roomErr = pvRoom(ow, oh);
      if (!roomErr.empty()) return false;
      line = (uint8_t *)malloc(ow);
      out = pvOpenOut();
      if (!line || !out) return false;
      pvHeader(out, ow, oh);
      return true;
    }, [&](int y, const uint8_t * rgb) {
      while (next < oh && imin(H - 1, (int)(next * sc)) <= y) {
        for (int ox = 0; ox < ow; ++ox) { const uint8_t * q = rgb + imin(W - 1, (int)(ox * sc)) * 3; line[ox] = dz.px(ox, next, q[0], q[1], q[2]); }
        pvRows(out, line, ow, 1);
        ++next;
      }
      if ((y & 15) == 15) vTaskDelay(1);
    });
    if (!roomErr.empty()) err = roomErr;
    else if (err.empty() && (!line || !out)) err = !out && line ? "Can't write the picture cache." : "Not enough memory to open this picture.";
    outW = ow; outH = oh;
    pvCloseOut(out); out = nullptr;
    free(line);
  } else {                                           // BMP
    uint8_t h[54];
    if (fread(h, 1, 54, f) != 54 || h[0] != 'B' || h[1] != 'M') err = "That isn't a BMP picture.";
    else {
      auto g32 = [&](int o) { return (uint32_t)(h[o] | h[o + 1] << 8 | h[o + 2] << 16 | (uint32_t)h[o + 3] << 24); };
      uint32_t data = g32(10), hsz = g32(14), comp = g32(30);
      int w = (int)g32(18), hh = (int)g32(22), bpp = h[28] | h[29] << 8;
      bool topDown = hh < 0; if (topDown) hh = -hh;
      int rowBytes = ((w * bpp + 31) / 32) * 4;
      if ((bpp != 1 && bpp != 4 && bpp != 8 && bpp != 24 && bpp != 32) || (comp != 0 && comp != 3) || w <= 0 || hh <= 0)
        err = "This kind of BMP isn't supported.";
      else if (rowBytes > 24000) err = "That picture is too wide.";
      else {
        uint8_t pal[256][4];
        int ncol = bpp <= 8 ? (g32(46) ? (int)g32(46) : 1 << bpp) : 0;
        if (ncol) { fseek(f, 14 + hsz, SEEK_SET); fread(pal, 4, imin(ncol, 256), f); }
        srcW = w; srcH = hh;
        float sc = fmaxf(1.0f, fmaxf((float)w / PV_W, (float)hh / PV_H));
        int ow = imax(1, (int)(w / sc)), oh = imax(1, (int)(hh / sc));
        err = pvRoom(ow, oh);
        uint8_t * row = err.empty() ? (uint8_t *)malloc(rowBytes) : nullptr;
        uint8_t * line = err.empty() ? (uint8_t *)malloc(ow) : nullptr;
        FILE * out = err.empty() ? pvOpenOut() : nullptr;
        if (!err.empty()) ;
        else if (!row || !line || !out) err = !out && row && line ? "Can't write the picture cache." : "Not enough memory to open this picture.";
        else {
          pvHeader(out, ow, oh);
          Ditherer dz;
          for (int oy = 0; oy < oh; ++oy) {
            int sy = imin(hh - 1, (int)(oy * sc));
            int fy = topDown ? sy : hh - 1 - sy;
            fseek(f, data + (long)fy * rowBytes, SEEK_SET);
            fread(row, 1, rowBytes, f);
            for (int ox = 0; ox < ow; ++ox) {
              int sx = imin(w - 1, (int)(ox * sc));
              int r, g, b;
              if (bpp >= 24) { const uint8_t * q = row + sx * (bpp / 8); b = q[0]; g = q[1]; r = q[2]; }
              else {
                int idx = bpp == 8 ? row[sx] : bpp == 4 ? (row[sx >> 1] >> ((sx & 1) ? 0 : 4)) & 15 : (row[sx >> 3] >> (7 - (sx & 7))) & 1;
                b = pal[idx][0]; g = pal[idx][1]; r = pal[idx][2];
              }
              line[ox] = dz.px(ox, oy, r, g, b);
            }
            pvRows(out, line, ow, 1);
          }
          outW = ow; outH = oh;
        }
        pvCloseOut(out); out = nullptr;
        free(row); free(line);
      }
    }
  }
  fclose(f);
  return err;
}

class PictureView : public uiControl {
public:
  int w = 0, h = 0;          // picture in the cache (0 = none)
  PictureView(uiWindow * p, Point pos) : uiControl(p, pos, Size(PV_W + 2, PV_H + 2), true, 0) {
    windowStyle().borderSize = 1;
    windowStyle().borderColor = T.shadow;
    windowStyle().activeBorderColor = T.shadow;
    windowStyle().focusedBorderColor = T.shadow;
  }
  void processEvent(uiEvent * e) override {
    uiControl::processEvent(e);
    if (e->id != UIEVT_PAINT) return;
    Rect cr = clientRect(uiOrigin::Window);
    beginPaint(e, cr);
    Rect clip = Rect(e->params.rect.X1, e->params.rect.Y1, e->params.rect.X2, e->params.rect.Y2).intersection(cr);
    auto cv = canvas();
    cv->setBrushColor(T.win);
    cv->fillRectangle(clip);
    if (w <= 0 || h <= 0) {
      cv->setPenColor(T.shadow);
      cv->drawText(&FONT_std_14, cr.X1 + 20, cr.Y1 + 20, "Open a .jpg, .png or .bmp picture.");
      return;
    }
    int dw = imin(w, PV_W), dh = imin(h, PV_H);
    int x0 = cr.X1 + (PV_W - dw) / 2, y0 = cr.Y1 + (PV_H - dh) / 2;
    // from memory when the picture fits there (fast, no flicker), else straight from the cache file
    FILE * f = mem ? nullptr : fopen(pvCache().c_str(), "rb");
    if (!mem && !f) return;
    uint8_t pal[16]; uint16_t hd[3];
    if (mem) { memcpy(hd, mem, 6); memcpy(pal, mem + 6, 16); }
    else if (fread(hd, 2, 3, f) != 3 || fread(pal, 1, 16, f) != 16) { fclose(f); return; }
    int bpp = hd[2] == 1 || hd[2] == 2 ? hd[2] : 4, per = 8 / bpp, mask = (1 << bpp) - 1;
    int rb = pvRowBytes(w, bpp), db = pvRowBytes(dw, bpp);
    // Two strip buffers taking turns (and two Bitmaps: the drawing keeps a pointer to its Bitmap). The screen
    // may still be drawing a strip when waitCompletion() returns, so refilling the same buffer straight away
    // put rows of the next strip a few lines too high: the broken lines and stray dashes in pictures.
    const int RS = 8;                                // rows per strip
    uint8_t * strips = (uint8_t *)malloc((size_t)dw * RS * 2 + db);
    if (!strips) { if (f) fclose(f); return; }
    uint8_t * pk = strips + (size_t)dw * RS * 2;
    Bitmap bms[2];
    int ya = imax(0, clip.Y1 - y0), yb = imin(dh - 1, clip.Y2 - y0), kk = 0;
    for (int y = ya; y <= yb; y += RS, kk ^= 1) {
      uint8_t * strip = strips + (size_t)kk * dw * RS;
      int n = imin(RS, yb - y + 1);
      for (int i = 0; i < n; ++i) {
        uint8_t * o = strip + i * dw;
        const uint8_t * src = pk;
        if (mem) src = mem + PV_HEAD + (size_t)(y + i) * rb;
        else { fseek(f, PV_HEAD + (long)(y + i) * rb, SEEK_SET); if (fread(pk, 1, db, f) != (size_t)db) { memset(o, 0xFF, dw); continue; } }
        for (int x = 0; x < dw; ++x) o[x] = pal[(src[x / per] >> (8 - bpp - (x % per) * bpp)) & mask];
      }
      bms[kk] = Bitmap(dw, n, strip, PixelFormat::RGBA2222);
      cv->drawBitmap(x0, y0 + y, &bms[kk]);
      cv->waitCompletion();                          // queue empty: the strip before this one is done
    }
    cv->waitCompletion(); vTaskDelay(pdMS_TO_TICKS(25)); cv->waitCompletion();   // the last one too, before its buffer goes
    free(strips);
    if (f) fclose(f);
  }
  // keep the cache in memory when it's small (a black and white 480 x 320 picture is 19 KB) and there's room
  uint8_t * mem = nullptr;
  void dropMem() { free(mem); mem = nullptr; }
  void loadMem() {
    dropMem();
    long sz = fileSize(pvCache().c_str());
    if (sz <= 0 || sz > 40 * 1024 || ramFree() < (size_t)sz + 40 * 1024) return;
    FILE * f = fopen(pvCache().c_str(), "rb");
    if (!f) return;
    mem = (uint8_t *)malloc(sz);
    if (mem && fread(mem, 1, sz, f) != (size_t)sz) dropMem();
    fclose(f);
  }
  ~PictureView() { dropMem(); }
};

std::string bmpToPNG(const char * src, const char * dst);   // shot.cpp

#if TIDY_PICTURES
class PicturesApp : public AppFrame {
public:
  static AppFrame * inst;
  PictureView * view;
  uiLabel * info;
  std::string path;

  PicturesApp() : AppFrame("Pictures", Point(4, 4), Size(632, 452), &inst) {
    int x = cx;
    auto b = [&](const char * t, int w, std::function<void()> f) { auto bt = button(t, x, cy, w, 24); bt->onClick = f; x += w + 4; return bt; };
    b("Open", 54, [this]() { std::string p = askFile("Open picture", "Open", "", path.empty() ? picturesDir() : dirOf(path)); if (!p.empty()) load(p); });
    b("< Prev", 60, [this]() { step(-1); });
    b("Next >", 60, [this]() { step(1); });
#ifdef TIDYOS_HTML5
    b("Full colour", 90, [this]() {
      if (path.empty()) return;
      if (!netReachable()) { gApp->messageBox("Pictures", "Full colour needs Wi-Fi (home, or the TidyOS hotspot).", "OK", nullptr, nullptr, uiMessageBoxIcon::Info); return; }
      fileServerMedia(true);
      screenMedia("i " + fileServerMediaPath(path));
    });
#endif
    b("Save as PNG", 96, [this]() { savePNG(); });
    info = label("", x + 6, cy + 4, cx + 610 - x - 6, 16);
    info->labelStyle().textFont = &FONT_std_12;
    view = new PictureView(this, Point(cx, cy + 30));
  }

  void load(const std::string & p) {
    info->setText("Opening..."); info->repaint();
    int w = 0, h = 0, sw = 0, sh = 0;
    view->dropMem();                                 // (its memory helps the decoding)
    std::string err = pvDecode(p, w, h, sw, sh);
    path = p;                                        // (even when it can't be shown: Save as PNG still works on it)
    if (!err.empty()) {
      view->w = view->h = 0; view->repaint();
      info->setText(err.size() > 60 ? (baseName(p).substr(0, 30) + ": can't show it - see the message").c_str() : err.c_str()); info->repaint();
      if (err.size() > 60) gApp->messageBox("Pictures", err.c_str(), "OK", nullptr, nullptr, uiMessageBoxIcon::Info);
      setTitle(("Pictures - " + baseName(p)).c_str());
      return;
    }
    view->w = w; view->h = h;
    view->loadMem();
    view->repaint();
    char b[120];
    snprintf(b, sizeof(b), "%.50s   %d x %d%s", baseName(p).c_str(), sw, sh, (w < sw) ? "  (shrunk to fit)" : "");
    info->setText(b); info->repaint();
    setTitle(("Pictures - " + baseName(p)).c_str());
  }

  // a .bmp saved again as a .png next to it: usually a fraction of the size (TidyOS pictures: about a tenth)
  void savePNG() {
    if (path.empty()) { info->setText("Open a .bmp picture first."); info->repaint(); return; }
    std::string ext = path.size() > 4 ? path.substr(path.size() - 4) : "";
    for (auto & c : ext) c = tolower(c);
    if (ext != ".bmp") { info->setText(ext == ".png" ? "This one is already a PNG." : "Save as PNG works on .bmp pictures."); info->repaint(); return; }
    std::string dst = fitFlashName(path.substr(0, path.size() - 4) + ".png");
    if (fileSize(dst.c_str()) >= 0 &&
        gApp->messageBox("Save as PNG", (baseName(dst) + " is already there. Replace it?").c_str(), "Replace", "Cancel", nullptr, uiMessageBoxIcon::Question) != uiMessageBoxResult::Button1) return;
    info->setText("Saving as PNG..."); info->repaint();
    view->dropMem(); view->w = view->h = 0; view->repaint();
    remove(pvCache().c_str());                       // the picture cache's room on the flash goes to the PNG
    std::string err = bmpToPNG(path.c_str(), dst.c_str());
    if (!err.empty()) { info->setText(err.c_str()); info->repaint(); return; }
    long a = fileSize(path.c_str()), b = fileSize(dst.c_str());
    char m[200];
    if (b >= a) {
      snprintf(m, sizeof(m), "%s is %ld KB - no smaller than the BMP (%ld KB): photos don't shrink much. Keep both?", baseName(dst).c_str(), (b + 1023) / 1024, (a + 1023) / 1024);
      if (gApp->messageBox("Save as PNG", m, "Keep both", "Remove PNG", nullptr, uiMessageBoxIcon::Info) != uiMessageBoxResult::Button1) { remove(dst.c_str()); info->setText("PNG removed - kept the BMP."); info->repaint(); return; }
      load(dst);
      return;
    }
    snprintf(m, sizeof(m), "Saved %s: %ld KB instead of %ld KB. Delete the old BMP to free the space?", baseName(dst).c_str(), (b + 1023) / 1024, (a + 1023) / 1024);
    bool del = gApp->messageBox("Save as PNG", m, "Delete BMP", "Keep it", nullptr, uiMessageBoxIcon::Question) == uiMessageBoxResult::Button1;
    if (del) remove(path.c_str());
    load(dst);
    snprintf(m, sizeof(m), "Saved as PNG: %ld KB (was %ld KB)%s", (b + 1023) / 1024, (a + 1023) / 1024, del ? ", BMP deleted" : "");
    info->setText(m); info->repaint();
  }

  // previous / next picture in the same folder
  void step(int d) {
    if (path.empty()) return;
    std::string dir = dirOf(path), cur = baseName(path), prev, next, first, last;
    bool seen = false;
    DIR * dd = opendir(dir.c_str());
    if (!dd) return;
    struct dirent * e;
    while ((e = readdir(dd)) != nullptr) {
      if (e->d_name[0] == '.' || !isPictureFile(e->d_name)) continue;
      std::string n = e->d_name;
      if (first.empty()) first = n;
      last = n;
      if (n == cur) { seen = true; continue; }
      if (!seen) prev = n; else if (next.empty()) next = n;
    }
    closedir(dd);
    std::string to = d < 0 ? (prev.empty() ? last : prev) : (next.empty() ? first : next);
    if (!to.empty() && to != cur) load(joinPath(dir.c_str(), to.c_str()));
  }

  void onClosing() override { remove(pvCache().c_str()); }
};
AppFrame * PicturesApp::inst = nullptr;

void openPictures(const char * file)
{
  if (!PicturesApp::inst) new PicturesApp();
  PicturesApp::inst->open();
  if (file) ((PicturesApp *)PicturesApp::inst)->load(file);
}
#else
// No Pictures app (room for the RF tools): show the picture in full colour in the web browser that's viewing the
// desktop (what Pictures' "Full colour" button did), or say where else to open it.
void openPictures(const char * file)
{
#ifdef TIDYOS_HTML5
  if (file && netReachable()) { fileServerMedia(true); screenMedia(std::string("i ") + fileServerMediaPath(file)); return; }
#endif
  gApp->messageBox("Pictures", "Pictures are shown in your web browser: open the TidyOS desktop over Wi-Fi or the hotspot "
                   "(http://10.1.1.250), then open the picture again, or use the Files button there to download it.",
                   "OK", nullptr, nullptr, uiMessageBoxIcon::Info);
}
#endif

// ---------------------------------------------------------------- Music

static bool s_musicShuffle = false;

static float s_qVol = 0.8f;          // the music volume, shared by the Music window and the music buttons

class MusicApp : public AppFrame {
public:
  static AppFrame * inst;
  FileList * list;
  uiLabel * now, * timeLbl;
  uiButton * playBtn;
  std::string playing;          // full path ("" = nothing)
  float vol = s_qVol;
  bool paused = false;
  int lastState = -1;
  uint32_t startAt = 0, stuckSince = 0, loadSince = 0;   // when this song was asked for; since when it hasn't moved / has been loading
  int lastPos = -1, tries = 0;

  uiButton * tabMp3, * tabMidi;
  uiProgressBar * volBar;
  uiButton * shuffleBtn;
  void showTab(bool midi) {
    list->setDir(mediaFolder(midi));
    tabMp3->setText(midi ? "Music" : "[ Music ]"); tabMidi->setText(midi ? "[ MIDI ]" : "MIDI");
    tabMp3->repaint(); tabMidi->repaint();
  }

  MusicApp() : AppFrame("Music", nextPos(470, 410), Size(470, 410), &inst) {
    tabMp3 = button("[ Music ]", cx, cy, 80, 24);
    tabMidi = button("MIDI", cx + 84, cy, 80, 24);
    tabMp3->onClick = [this]() { showTab(false); };
    tabMidi->onClick = [this]() { showTab(true); };
    cy += 30;
    list = new FileList(this, Point(cx, cy), Size(330, FileList::RH * 15 + 2));
    list->onPick = [this](const std::string & nm, bool isDir, bool) {
      if (isDir) {
        std::string d = list->dir;
        if (nm == "..") { size_t p = d.rfind('/'); if (p > 0) d = d.substr(0, p); }
        else d = joinPath(d.c_str(), nm.c_str());
        list->setDir(d);
        return;
      }
      if (isMusicFile(nm.c_str())) play(joinPath(list->dir.c_str(), nm.c_str()));
    };
    list->setDir(mediaFolder(false));
    int bx = cx + 338;
    playBtn = button("Play", bx, cy, 110, 26);
    playBtn->onClick = [this]() { playPause(); };
    button("Stop", bx, cy + 30, 110, 26)->onClick = [this]() { stop(); };
    button("< Prev", bx, cy + 64, 53, 26)->onClick = [this]() { skip(-1); };
    button("Next >", bx + 57, cy + 64, 53, 26)->onClick = [this]() { skip(1); };
    button("Vol -", bx, cy + 98, 53, 26)->onClick = [this]() { setVol(vol - 0.1f); };
    button("Vol +", bx + 57, cy + 98, 53, 26)->onClick = [this]() { setVol(vol + 0.1f); };
    volBar = S(new uiProgressBar(this, Point(bx, cy + 127), Size(110, 9)));
    volBar->progressBarProps().showPercentage = false;
    volBar->progressBarStyle().backgroundColor = T.win;
    volBar->progressBarStyle().foregroundColor = T.accent;
    volBar->windowStyle().borderColor = T.text;
    volBar->setPercentage((int)(vol * 100 + 0.5f));
    button("Scroll up", bx, cy + 140, 110, 22)->onClick = [this]() { list->scroll(-10); };
    button("Scroll down", bx, cy + 166, 110, 22)->onClick = [this]() { list->scroll(10); };
    shuffleBtn = button(s_musicShuffle ? "Shuffle: on" : "Shuffle: off", bx, cy + 196, 110, 26);
    shuffleBtn->onClick = [this]() { s_musicShuffle = !s_musicShuffle; shuffleBtn->setText(s_musicShuffle ? "Shuffle: on" : "Shuffle: off"); shuffleBtn->repaint(); };
    now = label("Click a song to play it.", cx, cy + FileList::RH * 15 + 10, 440, 18);
    timeLbl = label("", cx, cy + FileList::RH * 15 + 30, 440, 18);
    timeLbl->labelStyle().textFont = &FONT_std_12;
    startTimer(1000);
    onTimer = [this](uiTimerHandle) { tick(); };
    if (netReachable()) fileServerMedia(true);   // listening before the first song is asked for
  }

  void play(const std::string & p) {
    if (!netReachable()) { gApp->messageBox("Music", "Music plays over Wi-Fi: join your home Wi-Fi in Settings, or use the TidyOS hotspot.", "OK", nullptr, nullptr, uiMessageBoxIcon::Info); return; }
    if (!ramForMedia()) { gApp->messageBox("Music", "Not enough memory to play music. Close an app (a game, say) and try again.", "OK", nullptr, nullptr, uiMessageBoxIcon::Warning); return; }
    if (!fileServerMediaReady()) {          // the link the browser fetches the song over couldn't start: say so
      Serial.printf("[TidyOS] music: the file link didn't start (%uK free, biggest piece %uK)\n", (unsigned)(ramFree() / 1024), (unsigned)(ramBiggest() / 1024));
      now->setText("Couldn't start the music link. Press Optimize on the taskbar, then try again."); now->repaint();
      return;
    }
    playing = p; paused = false;
    lastState = 2;           // ignore "ended" until the browser has started this song (its last report may be the old song's)
    startAt = millis(); stuckSince = 0; loadSince = 0; lastPos = -1;
    char v[24]; snprintf(v, sizeof(v), "v %.2f", vol);
    screenMedia(v);
    screenMedia(isMidiFile(p.c_str()) ? "m " + fileServerMediaPath(p) : "a " + fileServerMediaPath(p) + "&a=1");   // (a=1: the song without its tag)
    now->setText(("Playing: " + toLatin1(baseName(p).c_str())).c_str()); now->repaint();
    playBtn->setText("Pause"); playBtn->repaint();
    list->selectName(dirOf(p) == list->dir ? baseName(p) : std::string());   // the list follows Next / Prev / the next song
  }
  void playPause() {
    if (playing.empty()) {          // nothing yet: play the first song in the folder
      skip(1);
      return;
    }
    int st, pos, dur; screenMediaState(st, pos, dur);
    if (paused && st != 0) { play(playing); return; }      // the browser lost it (a new page): start it again
    paused = !paused;
    screenMedia(paused ? "p" : "r");
    playBtn->setText(paused ? "Play" : "Pause"); playBtn->repaint();
  }
  void stop() {
    if (playing.empty()) return;
    screenMedia("s");
    playing.clear(); paused = false;
    now->setText("Stopped."); now->repaint();
    timeLbl->setText(""); timeLbl->repaint();
    playBtn->setText("Play"); playBtn->repaint();
  }
  void setVol(float v) {
    vol = fmaxf(0, fminf(1, v));
    s_qVol = vol;
    volBar->setPercentage((int)(vol * 100 + 0.5f));
    char b[24]; snprintf(b, sizeof(b), "v %.2f", vol);
    screenMedia(b);
  }
  void skip(int d) {
    std::string dir = playing.empty() ? list->dir : dirOf(playing), cur = playing.empty() ? "" : baseName(playing);
    if (s_musicShuffle && d > 0) {                       // shuffle: any other song in the folder
      std::string p = randomSong(dir, cur, false);
      if (p.empty()) { now->setText("No music files in this folder."); now->repaint(); return; }
      play(p);
      return;
    }
    std::string prev, next, first, last;
    bool seen = false;
    DIR * dd = opendir(dir.c_str());
    if (!dd) return;
    struct dirent * e;
    while ((e = readdir(dd)) != nullptr) {
      if (e->d_name[0] == '.' || !isMusicFile(e->d_name)) continue;
      std::string n = e->d_name;
      if (first.empty()) first = n;
      last = n;
      if (n == cur) { seen = true; continue; }
      if (!seen) prev = n; else if (next.empty()) next = n;
    }
    closedir(dd);
    std::string to = cur.empty() ? first : d < 0 ? (prev.empty() ? last : prev) : (next.empty() ? first : next);
    if (to.empty()) { now->setText("No music files in this folder."); now->repaint(); return; }
    play(joinPath(dir.c_str(), to.c_str()));
  }
  void tick() {
    if (playing.empty()) return;
    int st, pos, dur;
    screenMediaState(st, pos, dur);
    char b[64];
    if (!screenViewer()) snprintf(b, sizeof(b), "The browser isn't connected - music stops with it.");
    else snprintf(b, sizeof(b), "%d:%02d / %d:%02d   volume %d%%", pos / 60, pos % 60, dur / 60, dur % 60, (int)(vol * 100 + 0.5f));
    timeLbl->setText(b); timeLbl->repaint();
    if (st == 2 && lastState != 2) {             // song ended: next one
      Serial.printf("[TidyOS] song ended: %s - next\n", baseName(playing).c_str());
      tries = 0; skip(1); lastState = 2; return;
    }
    // a song that never starts (the browser couldn't load it) or stops moving part way (the download broke off):
    // on to the next one instead of sitting silent, up to 3 in a row
    bool stuck = false;
    if (!paused && st == 2 && lastState == 2 && millis() - startAt > 10000) stuck = true;        // never started
    if (!paused && st == 3) {                     // the browser is still loading it: give it up to a minute
      if (!loadSince) loadSince = millis();
      else if (millis() - loadSince > 60000) stuck = true;
    } else loadSince = 0;
    if (!paused && st == 1) {                     // (paused from the phone's controls reports 0: not stuck)
      if (pos != lastPos || !stuckSince) { lastPos = pos; stuckSince = millis(); }
      else if (millis() - stuckSince > 15000) stuck = true;                          // stopped moving
    } else stuckSince = 0;
    if (st == 1 && pos > 2) tries = 0;
    if (stuck) {
      Serial.printf("[TidyOS] song stuck (state %d at %d s): %s - trying the next\n", st, pos, baseName(playing).c_str());
      if (++tries > 3) { Serial.println("[TidyOS] music stopped: 3 songs in a row wouldn't play"); stop(); tries = 0; return; }
      skip(1); lastState = 2; return;
    }
    lastState = st;
  }
  void onClosing() override {
    if (!playing.empty()) screenMedia("s");
    fileServerMedia(false);
  }
};
AppFrame * MusicApp::inst = nullptr;

void openMusic()
{
#ifndef TIDYOS_HTML5
  gApp->messageBox("Music", "Music plays through the web browser in the HTML5 edition.", "OK", nullptr, nullptr, uiMessageBoxIcon::Info);
  return;
#endif
  if (!MusicApp::inst) new MusicApp();
  MusicApp::inst->open();
}

// ---- music while you play a game (Sammy's Play music / Pause buttons). Uses the Music window when it's open.
static std::string s_qPlaying;
static bool s_qPaused = false;
static bool s_qMidiBtn = false;          // which button started it (MP3 can fall back to a MIDI song): that button pauses it
static int  s_qLast = 2;
static int  s_qEpoch = -1;          // the browser page that was told to play it
static uint32_t s_qAt = 0;          // when it was asked for
static int  s_qRetry = 0;

static const char * NO_ROOM = "Not enough memory for music - close an app.";
void musicQuickStop();
static uint32_t s_qStartAt = 0;      // when the current song was asked for
static int s_qTries = 0;             // songs in a row that never started
static bool quickPlayFile(const std::string & p)
{
  fileServerMediaReady();          // (the first song used to be asked for before the server was listening: no music until Next)
  if (p != s_qPlaying) s_qRetry = 0;
  s_qPlaying = p; s_qPaused = false; s_qLast = 2; s_qEpoch = screenMediaEpoch(); s_qAt = millis(); s_qStartAt = millis();
  Serial.printf("[music] game music: %s\n", p.c_str());
  char v[24]; snprintf(v, sizeof(v), "v %.2f", s_qVol);
  screenMedia(v);
  screenMedia(isMidiFile(p.c_str()) ? "m " + fileServerMediaPath(p) : "a " + fileServerMediaPath(p) + "&a=1");   // (a=1: the song without its tag)
  return true;
}

// returns a line for the game's info bar
std::string musicQuickPlay()
{
  if (MusicApp::inst) {
    auto m = (MusicApp *)MusicApp::inst;
    if (m->playing.empty() || m->paused) m->playPause();
    return m->playing.empty() ? "No music files found." : "Music: " + baseName(m->playing);
  }
  if (!netReachable()) return "Music needs Wi-Fi (home, or the TidyOS hotspot).";
  if (!screenViewer()) return "Music plays in the web browser.";
  if (!s_qPlaying.empty() && s_qPaused) { screenMedia("r"); s_qPaused = false; return "Music: " + baseName(s_qPlaying); }
  if (!s_qPlaying.empty()) return "Music: " + baseName(s_qPlaying);
  std::string p = randomSong(mediaFolder(true), "", true);          // Sammy plays the MIDI folder, shuffled
  if (p.empty()) return "No .mid files in the MIDI folder on the card.";
  s_qMidiBtn = true;
  if (!quickPlayFile(p)) return NO_ROOM;
  return "Music: " + baseName(p);
}

void musicQuickPause()
{
  if (MusicApp::inst) { auto m = (MusicApp *)MusicApp::inst; if (!m->playing.empty() && !m->paused) m->playPause(); return; }
  if (!s_qPlaying.empty() && !s_qPaused) { screenMedia("p"); s_qPaused = true; }
}

// the games' music bar: Music (play or pause: any song, mp3, opus or MIDI), Next, volume
std::string musicQuickToggle(bool midi)
{
  if (MusicApp::inst) {
    auto m = (MusicApp *)MusicApp::inst;
    m->playPause();
    return m->playing.empty() ? "No music files found." : (m->paused ? "Music paused." : "Music: " + baseName(m->playing));
  }
  if (!netReachable() && !screenViewer()) return "Music plays in the web browser.";
  if (!screenViewer()) return "Music plays in the web browser.";
  // what the board remembers can be out of date (a new browser page has no music): go by what the page says
  if (!s_qPlaying.empty() && s_qEpoch != screenMediaEpoch()) { s_qPlaying.clear(); s_qPaused = false; }
  bool same = !s_qPlaying.empty() && s_qMidiBtn == midi;
  if (same && !s_qPaused) { screenMedia("p"); s_qPaused = true; return "Music paused."; }
  if (same && s_qPaused)  { screenMedia("r"); s_qPaused = false; return "Music: " + baseName(s_qPlaying); }
  // Music: any song in the Music folder - mp3, opus, MIDI, mixed; with none there, the card's MIDI folder, then The Shelf's Opus shelf
  std::string p = midi ? randomSong(mediaFolder(true), "", true) : randomSong(mediaFolder(false), "", false);
  if (p.empty() && !midi) p = randomSong(mediaFolder(true), "", true);
  if (p.empty() && !midi && gSDMounted) p = randomSong(SD_MOUNT "/Opus", "", false);
  if (p.empty()) return midi ? "No .mid files in the MIDI folder on the card." : "No music in the Music folder on the card.";
  s_qMidiBtn = midi;
  if (!quickPlayFile(p)) return NO_ROOM;
  return "Music: " + baseName(p);
}

std::string musicQuickNext()
{
  if (MusicApp::inst) { auto m = (MusicApp *)MusicApp::inst; m->skip(1); return m->playing.empty() ? "" : "Music: " + baseName(m->playing); }
  if (s_qPlaying.empty()) return "Press Music first.";
  std::string n = randomSong(dirOf(s_qPlaying), baseName(s_qPlaying), false);   // any kind, from the same folder
  if (n.empty()) return "No other songs there.";
  if (!quickPlayFile(n)) return NO_ROOM;
  return "Music: " + baseName(n);
}

std::string musicQuickVol(int d)
{
  if (MusicApp::inst) { auto m = (MusicApp *)MusicApp::inst; m->setVol(m->vol + d * 0.1f); s_qVol = m->vol; }
  else {
    s_qVol = fmaxf(0, fminf(1, s_qVol + d * 0.1f));
    char v[24]; snprintf(v, sizeof(v), "v %.2f", s_qVol);
    screenMedia(v);
  }
  char b[32]; snprintf(b, sizeof(b), "Volume %d%%", (int)(s_qVol * 100 + 0.5f));
  return b;
}

bool musicQuickPlaying()          // for Sammy's one music button
{
  if (MusicApp::inst) { auto m = (MusicApp *)MusicApp::inst; return !m->playing.empty() && !m->paused; }
  return !s_qPlaying.empty() && !s_qPaused;
}

void musicQuickTick()             // once a second: on to the next song when one ends
{
  static uint32_t lastTick = 0;     // (a game and the desktop both call this: once a second is enough)
  if (millis() - lastTick < 800) return;
  lastTick = millis();
  if (!MusicApp::inst && !s_qPlaying.empty() && s_qEpoch == screenMediaEpoch() && millis() - s_qAt > 5000) {   // paused or played from the phone's / computer's own controls
    int st0, p0, d0; screenMediaState(st0, p0, d0);
    if (st0 == 0 && !s_qPaused) s_qPaused = true;
    else if (st0 == 1 && s_qPaused) s_qPaused = false;
  }
  if (MusicApp::inst || s_qPlaying.empty() || s_qPaused) return;
  int st, pos, dur;
  screenMediaState(st, pos, dur);
  // asked for, but the page hasn't started it 5 s later: ask again (twice at most)
  // (3: the page is turning a MIDI song into a sound file - wait for it, up to a minute, without asking again:
  // asking again started it over, so a song that took over 5 s to make never played and the music stopped)
  if (st == 3) { if (millis() - s_qStartAt > 60000) { std::string n = randomSong(dirOf(s_qPlaying), baseName(s_qPlaying), false); if (!n.empty()) quickPlayFile(n); } s_qLast = 3; return; }
  if (st != 1 && st != 2 && millis() - s_qAt > 5000 && s_qRetry < 2) { ++s_qRetry; Serial.println("[music] not playing yet - asking the browser again"); quickPlayFile(s_qPlaying); return; }
  if (st == 1) s_qRetry = 0;
  if (st == 2 && s_qLast != 2) { std::string n = randomSong(dirOf(s_qPlaying), baseName(s_qPlaying), false); if (!n.empty()) quickPlayFile(n); return; }   // the next song: any kind, from the same folder
  bool m = isMidiFile(s_qPlaying.c_str());
  // asked for a song 10 s ago and the browser still says "ended": it couldn't load it (the page reports a
  // failed download as ended) - try another, up to 3, instead of waiting for ever
  if (st == 2 && s_qLast == 2 && millis() - s_qStartAt > 10000) {
    Serial.printf("[TidyOS] song didn't start: %s (free RAM %uK)\n", baseName(s_qPlaying).c_str(), (unsigned)(ramFree() / 1024));
    if (++s_qTries > 3) { Serial.println("[TidyOS] music stopped: 3 songs in a row didn't start"); musicQuickStop(); s_qTries = 0; return; }
    std::string n = randomSong(dirOf(s_qPlaying), baseName(s_qPlaying), m, !m);
    if (!n.empty()) quickPlayFile(n);
    return;
  }
  static int lastPos = -1; static uint32_t stuckSince = 0;          // playing but not moving for 15 s: next song
  if (st == 1) {
    if (pos != lastPos || !stuckSince) { lastPos = pos; stuckSince = millis(); }
    else if (millis() - stuckSince > 15000 && millis() - s_qStartAt > 15000) {
      Serial.printf("[TidyOS] song stuck at %d s: %s - next\n", pos, baseName(s_qPlaying).c_str());
      stuckSince = 0;
      std::string n = randomSong(dirOf(s_qPlaying), baseName(s_qPlaying), m, !m);
      if (!n.empty()) quickPlayFile(n);
      return;
    }
  } else stuckSince = 0;
  if (st == 1 && pos > 2) s_qTries = 0;
  s_qLast = st;
}

void musicQuickStop()
{
  if (MusicApp::inst || s_qPlaying.empty()) return;
  screenMedia("s");
  s_qPlaying.clear(); s_qPaused = false;
  fileServerMedia(false);
}

void openMusicFile(const char * file)
{
  openMusic();
  if (MusicApp::inst) ((MusicApp *)MusicApp::inst)->play(file);
}

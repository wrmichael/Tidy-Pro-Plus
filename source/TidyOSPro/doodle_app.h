#pragma once
// ====================================================================== Doodle
// A little MacPaint-style drawing app. The picture lives in a 1-bit .bmp file (on the SD card
// when it's on, otherwise internal storage); the screen is the working copy. Strokes are drawn
// straight onto the screen and written to the file when the mouse button comes up, so the
// picture never needs a copy in RAM. Undo keeps the changed rows in a file too.
// (included from apps.cpp)

#include "png_read.h"

static const int DW = 480, DH = 320;            // picture size in pixels
static const int DROW = DW / 8;                 // 60 bytes per row (already a multiple of 4, as BMP needs)
static const int BMP_HDR = 62;

static std::string doodleWork() { return dataPath("doodle.bmp"); }
static std::string doodleUndo() { return dataPath("doodle-undo.bin"); }
static long dRowOff(int y) { return BMP_HDR + (long)(DH - 1 - y) * DROW; }

static void put16(uint8_t * p, uint32_t v) { p[0] = v; p[1] = v >> 8; }
static void put32(uint8_t * p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static uint32_t get32(const uint8_t * p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

static void bmpHeader(uint8_t * h)
{
  memset(h, 0, BMP_HDR);
  h[0] = 'B'; h[1] = 'M';
  put32(h + 2, BMP_HDR + DROW * DH); put32(h + 10, BMP_HDR); put32(h + 14, 40);
  put32(h + 18, DW); put32(h + 22, DH); put16(h + 26, 1); put16(h + 28, 1);
  put32(h + 34, DROW * DH); put32(h + 38, 2835); put32(h + 42, 2835); put32(h + 46, 2);
  h[54] = h[55] = h[56] = 255;                  // colour 0 = white, colour 1 = black (a set bit is ink)
}

static bool doodleBlank(const std::string & path)
{
  return writeFileWith(path.c_str(), [](RSink & o) {
    uint8_t h[BMP_HDR]; bmpHeader(h);
    o.write((const char *)h, BMP_HDR);
    char z[DROW]; memset(z, 0, sizeof(z));
    for (int y = 0; y < DH; ++y) o.write(z, DROW);
  });
}

// framebuffer access (palette index 0 = ink, 1 = paper)
static inline int fbGet(int x, int y)
{
  const uint8_t * r = (const uint8_t *)fabgl::VGAPalettedController::sgetScanline(y);
  if (gColors == 2) return r[x >> 3] >> (7 - (x & 7)) & 1;
  if (gColors == 8) { const uint8_t * q = r + (x >> 3) * 3; uint32_t v = q[0] | q[1] << 8 | q[2] << 16; return v >> (21 - 3 * (x & 7)) & 7; }
  if (gColors == 16) return (x & 1) ? (r[x >> 1] & 15) : (r[x >> 1] >> 4);
  return r[x >> 2] >> (6 - 2 * (x & 3)) & 3;
}
static inline void fbSet(int x, int y, int idx)
{
  uint8_t * r = (uint8_t *)fabgl::VGAPalettedController::sgetScanline(y);
  if (gColors == 2) { uint8_t m = 0x80 >> (x & 7); r[x >> 3] = idx ? (r[x >> 3] | m) : (r[x >> 3] & ~m); return; }
  if (gColors == 8) {
    uint8_t * q = r + (x >> 3) * 3; uint32_t v = q[0] | q[1] << 8 | q[2] << 16;
    int sh = 21 - 3 * (x & 7);
    v = (v & ~(7u << sh)) | ((uint32_t)idx << sh);
    q[0] = v; q[1] = v >> 8; q[2] = v >> 16;
  } else if (gColors == 16) {
    r[x >> 1] = (x & 1) ? ((r[x >> 1] & 0xF0) | idx) : ((r[x >> 1] & 0x0F) | idx << 4);
  } else {
    int sh = 6 - 2 * (x & 3);
    r[x >> 2] = (r[x >> 2] & ~(3 << sh)) | (idx << sh);
  }
}

// Wait until the screen really has everything drawn. FabGL's waitCompletion() returns once its queue is
// empty - while the last shape taken off it may still be drawing - so a picture saved right after came out
// with half-drawn ovals and lines. Give that last one a moment, then check the queue again.
static void drawnForReal(Canvas * cv)
{
  cv->waitCompletion();
  vTaskDelay(pdMS_TO_TICKS(25));
  cv->waitCompletion();
}

class DoodleCanvas : public uiControl {
public:
  enum Tool { PENCIL, BRUSH, ERASER, SPRAY, LINE, BOX, FILLBOX, OVAL, FILLOVAL, FILL, TEXT, NTOOLS };
  int  tool = PENCIL, size = 4;
  bool ink = true;                      // true = black, false = white
  std::function<void()> onChanged;

  DoodleCanvas(uiWindow * parent, const Point & pos)
    : uiControl(parent, pos, Size(DW + 2, DH + 2), true, 0)
  {
    windowStyle().borderSize = 1;
    windowStyle().borderColor = T.shadow;
    windowStyle().activeBorderColor = T.shadow;
    windowStyle().focusedBorderColor = T.shadow;
  }

  void reload() { repaint(); }

  // undo: swaps the rows kept in the undo file with the picture (so undo again = redo)
  bool undo() {
    // swap the rows kept in the undo file with the picture, in place (2 files open at most)
    FILE * u = fopen(doodleUndo().c_str(), "r+b");
    if (!u) return false;
    int16_t b[4];
    if (fread(b, 2, 4, u) != 4) { fclose(u); return false; }
    FILE * p = fopen(doodleWork().c_str(), "r+b");
    if (!p) { fclose(u); return false; }
    int bx0 = b[0] >> 3, bn = (b[2] >> 3) - bx0 + 1;
    uint8_t oldr[DROW], cur[DROW];
    long uo = sizeof(b);
    for (int y = b[1]; y <= b[3]; ++y, uo += bn) {
      fseek(u, uo, SEEK_SET);
      if (fread(oldr, 1, bn, u) != (size_t)bn) break;
      fseek(p, dRowOff(y) + bx0, SEEK_SET); fread(cur, 1, bn, p);
      fseek(p, dRowOff(y) + bx0, SEEK_SET); fwrite(oldr, 1, bn, p);
      fseek(u, uo, SEEK_SET); fwrite(cur, 1, bn, u);
    }
    fclose(u); fclose(p);
    Rect cr = clientRect(uiOrigin::Window);
    repaint(Rect(cr.X1 + b[0], cr.Y1 + b[1], cr.X1 + b[2], cr.Y1 + b[3]));
    return true;
  }

  // keep the whole picture for undo, then run f (which changes the file); used by Clear, Open
  void wholeChange(const std::function<void()> & f) {
    saveUndo(0, 0, DW - 1, DH - 1);
    f();
    repaint();
    if (onChanged) onChanged();
  }

  void processEvent(uiEvent * e) override {
    uiControl::processEvent(e);
    switch (e->id) {
      case UIEVT_PAINT: {
        Rect cr = clientRect(uiOrigin::Window);
        beginPaint(e, cr);
        paint(cr, Rect(e->params.rect.X1, e->params.rect.Y1, e->params.rect.X2, e->params.rect.Y2).intersection(cr));
        // redrawn in the middle of a drag: the saved picture has no outline, so put it back here (clipped to
        // what was redrawn) - or erasing it later would draw it in instead, leaving dashes
        if (m_drag && m_preview) drawPreview(canvas(), Point(cr.X1 + m_start.X, cr.Y1 + m_start.Y), Point(cr.X1 + m_prevEnd.X, cr.Y1 + m_prevEnd.Y));
        break;
      }
      case UIEVT_MOUSEBUTTONDOWN:
        if (e->params.mouse.changedButton == 1) down(e->params.mouse.status.X, e->params.mouse.status.Y);
        break;
      case UIEVT_MOUSEMOVE:
        if (m_drag) move(e->params.mouse.status.X, e->params.mouse.status.Y);
        break;
      case UIEVT_MOUSEBUTTONUP:
        if (m_drag && e->params.mouse.changedButton == 1) up(e->params.mouse.status.X, e->params.mouse.status.Y);
        break;
      case UIEVT_TIMER:
        if (m_textTimer) { app()->killTimer(m_textTimer); m_textTimer = nullptr; placeText(); }
        break;
      default:
        break;
    }
  }

private:
  bool m_drag = false, m_preview = false;
  Point m_start, m_last, m_prevEnd;
  int  m_bx0, m_by0, m_bx1, m_by1;          // area touched by this stroke (picture coords)
  uiTimerHandle m_textTimer = nullptr;
  Point m_textAt;
  std::string m_text;

  void paint(Rect const & cr, Rect const & clip) {
    if (clip.X1 > clip.X2 || clip.Y1 > clip.Y2) return;
    auto cv = canvas();
    cv->setBrushColor(T.win);
    cv->fillRectangle(clip);
    FILE * f = fopen(doodleWork().c_str(), "rb");
    if (!f) return;
    // two strip buffers taking turns: the screen may still be drawing the last strip when waitCompletion()
    // returns, so loading the next one into the same buffer garbled it (stray dashes on reopening)
    uint8_t * strips = (uint8_t *)malloc(2 * 16 * DROW);   // 1.9K, only while drawing
    if (!strips) { fclose(f); return; }
    Bitmap bms[2];                              // (and the drawing keeps a pointer to its Bitmap, so two of those)
    int y0 = clip.Y1 - cr.Y1, y1 = clip.Y2 - cr.Y1, k = 0;
    for (int y = y0; y <= y1; y += 16, k ^= 1) {
      uint8_t * strip = strips + k * 16 * DROW;
      int n = imin(16, y1 - y + 1);
      for (int i = 0; i < n; ++i) {
        fseek(f, dRowOff(y + i), SEEK_SET);
        if (fread(strip + i * DROW, 1, DROW, f) != DROW) memset(strip + i * DROW, 0, DROW);
      }
      bms[k] = Bitmap(DW, n, strip, PixelFormat::Mask, T.text);
      cv->drawBitmap(cr.X1, cr.Y1 + y, &bms[k]);
      cv->waitCompletion();                     // queue empty: the strip before this one is finished
    }
    drawnForReal(cv);                           // the last strip too, before its buffer goes
    free(strips);
    fclose(f);
  }

  // drawing straight onto the screen, clipped to the picture and the screen
  Rect visible() {                              // picture coords that are on screen
    Rect s = clientRect(uiOrigin::Screen);
    return Rect(imax(0, -s.X1), imax(0, -s.Y1), imin(DW - 1, SCREEN_W - 1 - s.X1), imin(DH - 1, SCREEN_H - 1 - s.Y1));
  }
  Canvas * dcBegin() {
    auto cv = canvas();
    Rect s = clientRect(uiOrigin::Screen);
    cv->setOrigin(s.X1, s.Y1);                  // picture coords from here on
    cv->setClippingRect(visible());
    cv->resetPaintOptions();
    cv->resetGlyphOptions();
    cv->setPenWidth(1);
    cv->setPenColor(ink ? T.text : T.win);
    cv->setBrushColor(ink ? T.text : T.win);
    return cv;
  }
  bool covered() {                              // is any other window over the picture?
    uiWindow * fr = parentFrame();
    Rect me = clientRect(uiOrigin::Screen);
    for (uiWindow * w = fr ? fr->next() : nullptr; w; w = w->next())
      if (w->state().visible && w->rect(uiOrigin::Screen).intersects(me)) return true;
    return false;
  }
  void grow(int x, int y, int r) {
    m_bx0 = imin(m_bx0, x - r); m_by0 = imin(m_by0, y - r);
    m_bx1 = imax(m_bx1, x + r); m_by1 = imax(m_by1, y + r);
  }
  Point pic(int wx, int wy) { Rect cr = clientRect(uiOrigin::Window); return Point(wx - cr.X1, wy - cr.Y1); }
  int width() { return tool == ERASER ? size * 3 + 4 : size; }

  void stroke(Canvas * cv, Point a, Point b) {
    int w = width();
    if (tool == SPRAY) {
      int r = size * 3 + 4;
      for (int k = 0; k < size * 3 + 4; ++k) {
        int dx = (int)(esp_random() % (2 * r + 1)) - r, dy = (int)(esp_random() % (2 * r + 1)) - r;
        if (dx * dx + dy * dy <= r * r) cv->setPixel(b.X + dx, b.Y + dy);
      }
      grow(b.X, b.Y, r + 1);
      return;
    }
    if (tool == ERASER) { cv->setPenColor(T.win); cv->setBrushColor(T.win); }
    thickLine(cv, a, b, w);
    grow(a.X, a.Y, w / 2 + 2); grow(b.X, b.Y, w / 2 + 2);
  }

  // A thick line drawn as a row of filled dots (squares for thin pens, circles from 4 up), close enough to
  // overlap. The screen driver's own wide lines left gaps, chopped pieces and stray horizontal streaks.
  // Uses the brush colour (set to the ink, or white for the eraser).
  void thickLine(Canvas * cv, Point a, Point b, int w) {
    if (w <= 1) { cv->drawLine(a.X, a.Y, b.X, b.Y); return; }
    int dx = b.X - a.X, dy = b.Y - a.Y;
    int len = imax(abs(dx), abs(dy));
    int step = w >= 4 ? imax(1, w / 4) : 1;
    int h = w / 2;
    for (int i = 0; ; i += step) {
      if (i > len) i = len;
      int x = len ? a.X + dx * i / len : a.X, y = len ? a.Y + dy * i / len : a.Y;
      if (w >= 4) cv->fillEllipse(x, y, w, w);
      else cv->fillRectangle(x - h, y - h, x - h + w - 1, y - h + w - 1);
      if (i == len) break;
    }
  }

  void drawPreview(Canvas * cv, Point a, Point b) {      // inverted outline: drawn twice = gone
    PaintOptions po; po.NOT = 1;
    cv->setPaintOptions(po);
    int x0 = imin(a.X, b.X), y0 = imin(a.Y, b.Y), x1 = imax(a.X, b.X), y1 = imax(a.Y, b.Y);
    if (tool == LINE) cv->drawLine(a.X, a.Y, b.X, b.Y);
    else if (tool == OVAL || tool == FILLOVAL) {
      // ovals show as ovals while dragging: short inverted lines (the screen can't invert a drawn ellipse, so
      // drawEllipse left every in-between oval behind); the same lines drawn again put the picture back exactly
      float cx = (x0 + x1) / 2.0f, cy = (y0 + y1) / 2.0f, rx = (x1 - x0) / 2.0f, ry = (y1 - y0) / 2.0f;
      int px = (int)lroundf(cx + rx), py = (int)lroundf(cy);
      for (int k = 1; k <= 40; ++k) {
        float t = k * 2 * PI / 40;
        int nx = (int)lroundf(cx + rx * cosf(t)), ny = (int)lroundf(cy + ry * sinf(t));
        if (nx != px || ny != py) { cv->drawLine(px, py, nx, ny); px = nx; py = ny; }
      }
    }
    else cv->drawRectangle(x0, y0, x1, y1);
    cv->resetPaintOptions();
  }

  void finalShape(Canvas * cv, Point a, Point b) {
    int x0 = imin(a.X, b.X), y0 = imin(a.Y, b.Y), x1 = imax(a.X, b.X), y1 = imax(a.Y, b.Y);
    int w = imax(1, size);
    switch (tool) {
      case LINE:
        thickLine(cv, a, b, w);
        break;
      case BOX:
        for (int i = 0; i < w && x0 + i <= x1 - i && y0 + i <= y1 - i; ++i) cv->drawRectangle(x0 + i, y0 + i, x1 - i, y1 - i);
        break;
      case FILLBOX:
        cv->fillRectangle(x0, y0, x1, y1);
        break;
      case OVAL:
        if (w <= 1) cv->drawEllipse((x0 + x1) / 2, (y0 + y1) / 2, x1 - x0, y1 - y0);
        else {
          // thick: the solid pen around the oval (ovals inside ovals left gaps at the sides)
          float cx = (x0 + x1) / 2.0f, cy = (y0 + y1) / 2.0f;
          float rx = fmaxf(0, (x1 - x0) / 2.0f - w / 2), ry = fmaxf(0, (y1 - y0) / 2.0f - w / 2);
          int n = imax(24, (int)((rx + ry) * 1.6f));          // about one corner every 4 pixels
          Point pp((int)lroundf(cx + rx), (int)lroundf(cy));
          for (int k = 1; k <= n; ++k) {
            float t = k * 2 * PI / n;
            Point q((int)lroundf(cx + rx * cosf(t)), (int)lroundf(cy + ry * sinf(t)));
            if (q.X != pp.X || q.Y != pp.Y) { thickLine(cv, pp, q, w); pp = q; }
          }
        }
        break;
      case FILLOVAL:
        cv->fillEllipse((x0 + x1) / 2, (y0 + y1) / 2, x1 - x0 + 1, y1 - y0 + 1);
        break;
    }
    cv->setPenWidth(1);
    grow(x0, y0, w + 2); grow(x1, y1, w + 2);
  }

  void down(int wx, int wy) {
    app()->setFocusedWindow(this);
    if (covered()) { bringToFront((uiFrame *)parentFrame()); return; }   // first click just brings Doodle up
    Point p = pic(wx, wy);
    m_bx0 = m_bx1 = p.X; m_by0 = m_by1 = p.Y;
    if (tool == FILL) { floodFill(p); return; }
    if (tool == TEXT) { askText(p); return; }
    m_drag = true;
    m_start = m_last = m_prevEnd = p;
    auto cv = dcBegin();
    if (tool <= SPRAY) stroke(cv, p, p);
    else { drawPreview(cv, p, p); m_preview = true; }
    cv->waitCompletion();
  }

  void move(int wx, int wy) {
    Point p = pic(wx, wy);
    auto cv = dcBegin();
    if (tool <= SPRAY) stroke(cv, m_last, p);
    else {
      if (m_preview) drawPreview(cv, m_start, m_prevEnd);
      drawPreview(cv, m_start, p);
      m_preview = true;
      m_prevEnd = p;
    }
    m_last = p;
  }

  void up(int wx, int wy) {
    m_drag = false;
    Point p = pic(wx, wy);
    auto cv = dcBegin();
    if (tool <= SPRAY) stroke(cv, m_last, p);
    else {
      if (m_preview) drawPreview(cv, m_start, m_prevEnd);
      m_preview = false;
      finalShape(cv, m_start, p);
    }
    cv->waitCompletion();
    commit();
  }

  // ---- writing the screen back into the picture file

  void saveUndo(int x0, int y0, int x1, int y1) {
    FILE * p = fopen(doodleWork().c_str(), "rb");
    if (!p) return;
    writeFileWith(doodleUndo().c_str(), [&](RSink & o) {
      int16_t b[4] = { (int16_t)x0, (int16_t)y0, (int16_t)x1, (int16_t)y1 };
      o.write((const char *)b, sizeof(b));
      int bx0 = x0 >> 3, bn = (x1 >> 3) - bx0 + 1;
      char row[DROW];
      for (int y = y0; y <= y1; ++y) {
        fseek(p, dRowOff(y) + bx0, SEEK_SET);
        if (fread(row, 1, bn, p) != (size_t)bn) memset(row, 0, bn);
        o.write(row, bn);
      }
    });
    fclose(p);
  }

  void commit() {
    Rect v = visible();
    int x0 = imax(m_bx0, v.X1), y0 = imax(m_by0, v.Y1), x1 = imin(m_bx1, v.X2), y1 = imin(m_by1, v.Y2);
    if (x0 > x1 || y0 > y1) return;
    drawnForReal(canvas());                     // read the screen only once it's finished drawing
    saveUndo(x0, y0, x1, y1);
    FILE * p = fopen(doodleWork().c_str(), "r+b");
    if (!p) return;
#ifndef TIDYOS_HTML5
    auto dc = app()->displayController();
    dc->setMouseCursorPos(-100, -100);          // keep the pointer out of the picture
    canvas()->waitCompletion();
#endif
    Rect s = clientRect(uiOrigin::Screen);
    int bx0 = x0 >> 3, bn = (x1 >> 3) - bx0 + 1;
    uint8_t row[DROW];
    for (int y = y0; y <= y1; ++y) {
      long off = dRowOff(y) + bx0;
      fseek(p, off, SEEK_SET);
      if (fread(row, 1, bn, p) != (size_t)bn) memset(row, 0, bn);
      for (int x = x0; x <= x1; ++x) {
        uint8_t & b = row[(x >> 3) - bx0];
        uint8_t bit = 0x80 >> (x & 7);
        if (fbGet(s.X1 + x, s.Y1 + y) == 0) b |= bit; else b &= ~bit;
      }
      fseek(p, off, SEEK_SET);
      fwrite(row, 1, bn, p);
    }
    fclose(p);
#ifndef TIDYOS_HTML5
    dc->setMouseCursorPos(s.X1 + m_last.X, s.Y1 + m_last.Y);
#endif
    if (onChanged) onChanged();
  }

  // paint bucket: scanline fill straight in the screen memory, then commit what's visible
  void floodFill(Point p) {
    if (gColors != 2 && gColors != 4 && gColors != 8 && gColors != 16) return;
    Rect v = visible();
    if (!v.contains(p)) return;
    Rect s = clientRect(uiOrigin::Screen);
    drawnForReal(canvas());
    auto isInk = [&](int x, int y) { return fbGet(s.X1 + x, s.Y1 + y) == 0; };
    bool from = isInk(p.X, p.Y);
    if (from == ink) return;
    int to = ink ? 0 : 1;
    std::vector<Point> st;
    st.push_back(p);
    while (!st.empty()) {
      Point q = st.back(); st.pop_back();
      if (isInk(q.X, q.Y) != from) continue;
      int l = q.X, r = q.X;
      while (l > v.X1 && isInk(l - 1, q.Y) == from) --l;
      while (r < v.X2 && isInk(r + 1, q.Y) == from) ++r;
      for (int x = l; x <= r; ++x) fbSet(s.X1 + x, s.Y1 + q.Y, to);
      for (int dy = -1; dy <= 1; dy += 2) {
        int ny = q.Y + dy;
        if (ny < v.Y1 || ny > v.Y2) continue;
        bool in = false;
        for (int x = l; x <= r; ++x) {
          bool m = isInk(x, ny) == from;
          if (m && !in) { if (st.size() < 2000) st.push_back(Point(x, ny)); in = true; }
          else if (!m) in = false;
        }
      }
    }
    m_bx0 = v.X1; m_by0 = v.Y1; m_bx1 = v.X2; m_by1 = v.Y2;
    commit();
  }

  void askText(Point p) {
    char t[64] = "";
    if (app()->inputBox("Text", "Type the words to place:", t, sizeof(t), "Place", "Cancel") != uiMessageBoxResult::Button1 || !t[0]) return;
    m_text = t;
    m_textAt = p;
    // wait a moment so the screen under the box is repainted before the text is drawn and kept
    m_textTimer = app()->setTimer(this, 150);
  }

  void placeText() {
    auto cv = dcBegin();
    cv->setGlyphOptions(GlyphOptions().FillBackground(false));
    cv->drawText(&FONT_std_16, m_textAt.X, m_textAt.Y, m_text.c_str());
    cv->waitCompletion();
    int w = cv->textExtent(&FONT_std_16, m_text.c_str());
    m_bx0 = m_textAt.X; m_by0 = m_textAt.Y; m_bx1 = m_textAt.X + w; m_by1 = m_textAt.Y + 20;
    commit();
  }
};

class DoodleApp : public AppFrame {
public:
  static AppFrame * inst;
  DoodleCanvas * cvs;
  uiButton * tools[DoodleCanvas::NTOOLS];
  uiButton * inkBtn, * sizeBtn;
  uiLabel  * saved;
  std::string path;
  bool dirty = false;
  uint32_t changedAt = 0;

  DoodleApp() : AppFrame("Doodle", Point(24, 14), Size(592, 418), &inst) {
    if (fileSize(doodleWork().c_str()) != BMP_HDR + DROW * DH) doodleBlank(doodleWork());
    remove(doodleUndo().c_str());
    int x = cx;
    auto b = [&](const char * t, int w, std::function<void()> f) { auto bt = button(t, x, cy, w, 24); bt->onClick = f; x += w + 4; return bt; };
    b("New", 48, [this]() { if (askSave()) { cvs->wholeChange([]() { doodleBlank(doodleWork()); }); path.clear(); setTitle("Doodle - Untitled"); markSaved(true); } });
    b("Open", 52, [this]() { openPic(); });
    b("Save", 50, [this]() { save(); });
    b("Save as", 66, [this]() { saveAs(); });
    b("Undo", 50, [this]() { if (cvs->undo()) markSaved(false); });
    b("Clear", 52, [this]() { cvs->wholeChange([]() { doodleBlank(doodleWork()); }); });
    inkBtn  = b("Ink: Black", 88, [this]() { cvs->ink = !cvs->ink; refresh(); });
    sizeBtn = b("Size: 4", 64, [this]() { cvs->size = cvs->size >= 8 ? 1 : cvs->size * 2; refresh(); });
    saved = makeSavedLight(this, cx + 508, cy + 3);
    static const char * names[] = { "Pencil", "Brush", "Eraser", "Spray", "Line", "Box", "Filled box", "Oval", "Filled oval", "Paint fill", "Text" };
    for (int i = 0; i < DoodleCanvas::NTOOLS; ++i) {
      tools[i] = button(names[i], cx, cy + 32 + i * 29, 82, 26);
      tools[i]->onClick = [this, i]() { cvs->tool = i; refresh(); };
    }
    cvs = new DoodleCanvas(this, Point(cx + 88, cy + 32));
    cvs->onChanged = [this]() { markSaved(false); changedAt = millis(); };
    setTitle("Doodle - Untitled");
    // auto save: a couple of seconds after you stop drawing, the picture is saved as a .png in Pictures
    onTimer = [this](uiTimerHandle) { if (dirty && millis() - changedAt > 2500) autoSave(); };
    startTimer(1000);
    refresh();
  }

  void refresh() {
    for (int i = 0; i < DoodleCanvas::NTOOLS; ++i) {
      bool on = cvs->tool == i;
      tools[i]->buttonStyle().backgroundColor = on ? T.accent : T.face;
      tools[i]->buttonStyle().textColor       = on ? T.accentText : T.text;
      tools[i]->repaint();
    }
    inkBtn->setText(cvs->ink ? "Ink: Black" : "Ink: White"); inkBtn->repaint();
    char s[16]; snprintf(s, sizeof(s), "Size: %d", cvs->size);
    sizeBtn->setText(s); sizeBtn->repaint();
  }

  void markSaved(bool s) { if (dirty == !s) return; dirty = !s; setSavedLight(saved, s); }

  // before New / Open / closing: it's saved for you (as a .png); only a failed save asks
  bool askSave() {
    if (!dirty || autoSave()) return true;
    auto r = gApp->messageBox("Doodle", "The picture couldn't be saved (storage full?). Lose it?", "Lose it", "Cancel", nullptr, uiMessageBoxIcon::Warning);
    return r == uiMessageBoxResult::Button1;
  }

  // saves without asking, always as .png: a new picture gets the next free doodle-N.png in Pictures,
  // and one opened from a .bmp is saved beside it with the same name as .png
  bool autoSave() {
    if (path.empty()) {
      std::string dir = picturesDir();
      for (int n = 1; n < 1000; ++n) {
        std::string p = fitFlashName(dir + "/doodle-" + std::to_string(n) + ".png");
        if (fileSize(p.c_str()) <= 0) { path = p; break; }
      }
      if (path.empty()) return false;
      setTitle(("Doodle - " + baseName(path)).c_str());
    } else if (strcasecmp(fileExt(path.c_str()), "png") != 0) {
      std::string p = path.substr(0, path.size() - strlen(fileExt(path.c_str()))) + "png";
      path = fitFlashName(p);
      setTitle(("Doodle - " + baseName(path)).c_str());
    }
    std::string e = bmpToPNG(doodleWork().c_str(), path.c_str());
    if (!e.empty()) { changedAt = millis() + 30000; return false; }    // (don't retry every second)
    markSaved(true);
    return true;
  }

  bool copyTo(const std::string & dst) {
    FILE * f = fopen(doodleWork().c_str(), "rb");
    if (!f) return false;
    bool ok = writeFileWith(dst.c_str(), [&](RSink & o) { char b[256]; size_t n; while ((n = fread(b, 1, sizeof(b), f)) > 0) o.write(b, n); });
    fclose(f);
    return ok;
  }

  bool save() {
    if (path.empty()) return saveAs();
    if (autoSave()) return true;                               // always a .png: a few KB instead of 19 KB
    gApp->messageBox("Doodle", "Could not save the picture (storage full?).", "OK", nullptr, nullptr, uiMessageBoxIcon::Error);
    return false;
  }

  bool saveAs() {
    std::string p = askFile("Save picture as (.png)", "Save", path.empty() ? "doodle.png" : baseName(path).c_str(), path.empty() ? picturesDir() : dirOf(path));
    if (p.empty()) return false;
    if (!strcasecmp(fileExt(p.c_str()), "bmp")) p = p.substr(0, p.size() - 3) + "png";
    else if (strcasecmp(fileExt(p.c_str()), "png") != 0) p += ".png";
    p = fitFlashName(p);
    path = p;
    setTitle(("Doodle - " + baseName(p)).c_str());
    return save();
  }

  void openPic() {
    if (!askSave()) return;
    std::string p = askFile("Open picture (.png or .bmp)", "Open", "", path.empty() ? picturesDir() : dirOf(path));
    if (!p.empty()) loadPic(p);
  }
  // a .png: dark pixels become ink (cropped or padded to 480 x 320)
  void loadPNG(const std::string & p) {
    std::string err;
    cvs->wholeChange([&]() {
      if (!doodleBlank(doodleWork())) { err = "Couldn't make room for it."; return; }
      FILE * f = fopen(p.c_str(), "rb");
      FILE * o = f ? fopen(doodleWork().c_str(), "r+b") : nullptr;
      if (!f || !o) { if (f) fclose(f); err = "Couldn't open it."; return; }
      int W = 0;
      uint8_t row[DROW];
      err = pngr::read(f, [&](int w, int) { W = w; return true; }, [&](int y, const uint8_t * rgb) {
        if (y >= DH) return;
        memset(row, 0, DROW);
        for (int x = 0; x < W && x < DW; ++x) { const uint8_t * q = rgb + x * 3; if (q[0] * 3 + q[1] * 6 + q[2] < 128 * 10) row[x >> 3] |= 0x80 >> (x & 7); }
        fseek(o, dRowOff(y), SEEK_SET);
        fwrite(row, 1, DROW, o);
      });
      fclose(o); fclose(f);
    });
    if (!err.empty()) { gApp->messageBox("Doodle", err.c_str(), "OK", nullptr, nullptr, uiMessageBoxIcon::Warning); return; }
    path = p;
    setTitle(("Doodle - " + baseName(p)).c_str());
    markSaved(true);
  }
  // opens 1-bit .bmp pictures (any size: cropped or padded to 480 x 320)
  void loadPic(const std::string & p) {
    if (!strcasecmp(fileExt(p.c_str()), "png")) { loadPNG(p); return; }
    FILE * f = fopen(p.c_str(), "rb");
    uint8_t h[BMP_HDR];
    if (!f || fread(h, 1, BMP_HDR, f) != BMP_HDR || h[0] != 'B' || h[1] != 'M' || h[28] != 1) {
      if (f) fclose(f);
      gApp->messageBox("Doodle", "Doodle opens .png pictures and black and white .bmp files.", "OK", nullptr, nullptr, uiMessageBoxIcon::Warning);
      return;
    }
    uint32_t data = get32(h + 10), hsz = get32(h + 14);
    int w = (int)get32(h + 18), hh = (int)get32(h + 22);
    bool topDown = hh < 0; if (topDown) hh = -hh;
    uint8_t pal[8] = { 0, 0, 0, 0, 255, 255, 255, 0 };
    fseek(f, 14 + hsz, SEEK_SET); fread(pal, 1, 8, f);
    bool zeroDark = pal[0] + pal[1] + pal[2] < pal[4] + pal[5] + pal[6];     // which colour is the ink?
    int srcRow = ((w + 31) / 32) * 4;
    fclose(f);                                     // reopened below: only 2 files may be open at once
    cvs->wholeChange([&]() {
      FILE * f = fopen(p.c_str(), "rb");
      if (!f) return;
      writeFileWith(doodleWork().c_str(), [&](RSink & o) {
        uint8_t hd[BMP_HDR]; bmpHeader(hd);
        o.write((const char *)hd, BMP_HDR);
        uint8_t row[DROW];
        for (int fy = 0; fy < DH; ++fy) {            // file order: bottom row first
          int y = DH - 1 - fy;                     // picture row
          memset(row, 0, DROW);
          if (y < hh) {
            int sy = topDown ? y : hh - 1 - y;
            fseek(f, data + (long)sy * srcRow, SEEK_SET);
            int n = imin(DROW, srcRow);
            fread(row, 1, n, f);
            if (zeroDark) for (int i = 0; i < n; ++i) row[i] = ~row[i];
            if (w < DW) {                          // blank anything past the source width
              for (int x = w; x < DW; ++x) row[x >> 3] &= ~(0x80 >> (x & 7));
            }
          }
          o.write((const char *)row, DROW);
        }
      });
      fclose(f);
    });
    path = p;
    setTitle(("Doodle - " + baseName(p)).c_str());
    markSaved(true);
  }

  bool canClose() override { return askSave(); }
};
AppFrame * DoodleApp::inst = nullptr;

void openDoodle()
{
  if (!DoodleApp::inst) {
    if (ramFree() < 20000) {
      gApp->messageBox("Doodle", "Not enough memory. Close a window first.", "OK", nullptr, nullptr, uiMessageBoxIcon::Warning);
      return;
    }
    new DoodleApp();
  }
  DoodleApp::inst->open();
}

void openDoodleFile(const char * path)
{
  openDoodle();
  auto d = (DoodleApp *)DoodleApp::inst;
  if (d && d->askSave()) d->loadPic(path);
}

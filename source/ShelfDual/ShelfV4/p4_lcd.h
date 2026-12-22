// Waveshare ESP32-P4-WIFI6-Touch-LCD-7B: the 7" screen as a big copy of a 128x64 OLED, plus its touch screen.
// Used by the boot menu (TidyBoot) and The Shelf, which both draw their screens with U8g2 as on the Heltecs:
// here U8G2_P4 keeps the 128x64 picture in memory (nothing goes out on I2C) and each sendBuffer() shows it
// bigger on the 1024x600 panel: 7x in the middle (boot menu), or wherever setArea() puts it (The Shelf puts it
// top-left at 5x, next to its touch buttons). It also draws text and buttons for touch screens (fill, text,
// button) with U8g2's fonts. TidyOS Pro has its own, full-size screen (p4_board.cpp).
// The same file is in source/TidyBoot and source/ShelfDual/ShelfV4: keep the two copies the same.
#pragma once
#include "sdkconfig.h"
#if CONFIG_IDF_TARGET_ESP32P4
#include <Arduino.h>
#include <Wire.h>
#include <U8g2lib.h>
#include <Preferences.h>
#include <string.h>
#include <string>
#include <mutex>
#include "freertos/semphr.h"
#include "esp_cache.h"
#include "esp_rom_sys.h"
#include "esp_ldo_regulator.h"
#include "esp_heap_caps.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_io.h"
#include "p4_font.h"   // anti-aliased glyph atlases (tools/make_p4_font.py)

namespace p4lcd {
// (inline variables: one copy shared by every file that includes this)
inline constexpr int W = 1024, H = 600;
inline constexpr int PIN_RST = 33, PIN_BL = 32;
inline constexpr uint16_t FG = 0xE7DF, BG = 0x0861;      // pale blue-white on near black, like the OLEDs
inline int SCALE = 7, X0 = (W - 128 * 7) / 2, Y0 = (H - 64 * 7) / 2;   // where the 128x64 picture goes
inline uint16_t * fb = nullptr;          // shadow frame buffer: everything draws here
inline uint16_t * realFb = nullptr;      // the panel's own buffer (DPI scans this out)
inline int batchDepth = 0;               // >0: flush() only records the dirty box
inline int dirtyX0 = 0, dirtyY0 = 0, dirtyX1 = 0, dirtyY1 = 0;
inline bool dirtyValid = false;
inline bool pageAreaDirty = true;        // native page must fully redraw (main/overlay covered it)
inline uint32_t presentGen = 0;          // bumps on every present (act-repaint check)
inline volatile uint32_t vsyncCount = 0; // DPI vsyncs seen (0 = callback not running)
inline uint32_t vsyncWaitedAt = 0;       // last waitVsync() return (no double-wait)
inline uint32_t skipVsyncUntil = 0;      // games: present now, responsiveness > tearing
inline bool IRAM_ATTR vsyncCb(esp_lcd_panel_handle_t, esp_lcd_dpi_panel_event_data_t*, void*) {
  vsyncCount++; return false;   // ISR context: counter only, no millis/flash calls
}
// Wait for the next panel vsync (max timeoutMs) so a present lands in blanking
// instead of mid-scan (tearing). Returns false if no vsync callback is running.
inline bool waitVsync(uint32_t timeoutMs) {
  if (!vsyncCount) return false;
  uint32_t c = vsyncCount, t0 = millis();
  // YIELD while waiting (3.6.66 boot-loop fix): the 3.6.65 busy-wait
  // (delayMicroseconds, no yield) ran on EVERY presentRect flush while
  // holding drawLock, so a screen built from many small unbatched flushes
  // (icons/text) could spin the loop core for seconds without ever
  // letting idle/other tasks run. delay(1) hands the core over.
  while (vsyncCount == c && millis() - t0 < timeoutMs) delay(1);
  vsyncWaitedAt = millis();
  return vsyncCount != c;
}
inline uint8_t last[1024];
inline bool lastValid = false, blAttached = false, mirrorOn = true;
inline int blPct = 100;
inline uint8_t gtAddr = 0;
inline int gtW = W, gtH = H;
inline int gtRawX = -1, gtRawY = -1, gtN = 0;   // last GT911 report (for UART touch logging)

// the touch controller and the audio codec share I2C bus 0: one at a time
inline SemaphoreHandle_t i2cLock()
{
  static SemaphoreHandle_t m = xSemaphoreCreateRecursiveMutex();
  return m;
}
// the picture's area can be switched off (mirrorOn) while something else uses the whole screen
inline std::recursive_mutex & drawLock() { static std::recursive_mutex m; return m; }
struct I2CGuard { I2CGuard() { xSemaphoreTakeRecursive(i2cLock(), portMAX_DELAY); } ~I2CGuard() { xSemaphoreGiveRecursive(i2cLock()); } };

// TidyOS Pro's touch setup (3 taps) saves how the touch screen lines up with the panel; use the same
struct Cal { bool ok = false, swap = false; int x0 = 0, x1 = 1, y0 = 0, y1 = 1; };
inline Cal cal;
inline constexpr int CX0 = 120, CX1 = W - 120, CY0 = 110, CY1 = H - 110;   // (its target positions)
inline void calLoad()
{
  Preferences p;
  if (!p.begin("p4board", true)) return;
  if (p.getInt("tcal", 0) == 1) {
    cal.swap = p.getInt("tsw", 0); cal.x0 = p.getInt("tx0", 0); cal.x1 = p.getInt("tx1", 1);
    cal.y0 = p.getInt("ty0", 0); cal.y1 = p.getInt("ty1", 1);
    cal.ok = cal.x1 != cal.x0 && cal.y1 != cal.y0;
  }
  p.end();
}
inline void mapRaw(int rx, int ry, int & px, int & py)
{
  if (cal.ok) {
    int a = cal.swap ? ry : rx, b = cal.swap ? rx : ry;
    px = CX0 + (a - cal.x0) * (CX1 - CX0) / (cal.x1 - cal.x0);
    py = CY0 + (b - cal.y0) * (CY1 - CY0) / (cal.y1 - cal.y0);
  } else { px = W - 1 - rx * W / gtW; py = ry * H / gtH; }   // not set up yet: the panel's usual way round
  px = px < 0 ? 0 : px >= W ? W - 1 : px;
  py = py < 0 ? 0 : py >= H ? H - 1 : py;
}

inline void backlight(int pct)
{
  if (pct != blPct) esp_rom_printf("[p4lcd %lu ms] backlight %d -> %d\n", (unsigned long)millis(), blPct, pct);
  blPct = pct;
  if (!blAttached) { blAttached = ledcAttach(PIN_BL, 5000, 10); if (blAttached) ledcOutputInvert(PIN_BL, true); }
  if (blAttached) ledcWrite(PIN_BL, (uint32_t)(1023 * (pct < 0 ? 0 : pct > 100 ? 100 : pct) / 100));
}

// Double-buffered present (3.6.36): drawing goes to a PSRAM shadow, flush()
// copies only the changed box to the panel buffer in one go. The DPI scans the
// panel buffer continuously, so drawing straight into it showed every
// intermediate fill/text step as flicker / double-drawn text. Batch wraps a
// whole composite screen: intermediate flushes just grow the dirty box, and
// the finished picture is presented once.
// Direct-to-panel drawing (3.6.72, visualizer): fb points at the panel
// buffer so presentRect skips the 1.2 MB shadow->panel memcpy every frame
// (only the cache writeback remains). Caller must hold drawLock for the
// whole frame (drawSaver's Batch does) and restore afterwards; the shadow
// is stale after, so the next normal screen must fully redraw (it does:
// pageAreaDirty). Tearing is possible mid-frame; vsync wait before the
// frame keeps it to the tail of the scan.
inline void invalidatePage();
inline uint16_t* shadowFb = nullptr;
inline uint16_t* backFb = nullptr;       // panel's second fb (num_fbs=2): viz back buffer
inline esp_lcd_panel_handle_t panelH = nullptr;
inline bool vizDirect = false;
// Visualizer double-buffer (3.6.73): 3.6.72 drew straight into the scanned
// panel buffer -- 17-18 fps but Wayne saw flicker/tearing, since scanout
// showed the frame half-drawn. Now viz draws into the panel's BACK buffer
// (not scanned) and presentRect flips it in at vsync via draw_bitmap with
// the back-buffer pointer (driver swaps fbs in blanking). No 1.2MB copy,
// no flicker. drawSaver waitVsync()s at frame start, so drawing into the
// old front buffer only begins after the queued swap has landed.
inline void setDirect(bool on) {
  if (on && !vizDirect && fb && realFb && fb != realFb) {
    shadowFb = fb; fb = backFb ? backFb : realFb; vizDirect = true;
  }
  else if (!on && vizDirect) { fb = shadowFb; vizDirect = false; invalidatePage(); }
}
inline void presentRect(int x, int y, int w, int h)
{
  if (!fb || !realFb) return;
  if (x < 0) { w += x; x = 0; } if (y < 0) { h += y; y = 0; }
  if (x + w > W) w = W - x; if (y + h > H) h = H - y;
  if (w <= 0 || h <= 0) return;
  // Expand to whole 64-byte cache lines (32 px): a partial-line writeback can
  // resurrect stale pixels beside the rect (ghost text / previous screen
  // bleeding through). The shadow is the source of truth, so copying the
  // widened box from it is always correct.
  int x0 = x & ~31, x1 = (x + w + 31) & ~31; if (x1 > W) x1 = W;
  // Present in blanking only for card-sized-or-bigger rects (the tear line
  // Wayne saw was across the clock card). Small flushes (text, icons) must
  // NOT each wait a frame: that was the 3.6.65 regression.
  // Skip if caller just waited (visualizer) or games asked for immediacy:
  // the double wait cost up to a whole extra frame (3.6.69).
  if (w >= 120 && h >= 40 && millis() >= skipVsyncUntil && millis() - vsyncWaitedAt > 18) waitVsync(20);  // 3.6.69: smaller rects too (clock strip tear line)
  if (vizDirect && backFb && fb == backFb && panelH) {
    // Flip: writeback the whole back buffer, queue the fb swap for vsync.
    esp_cache_msync(backFb, (size_t)W * H * 2,
                    ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
    if (esp_lcd_panel_draw_bitmap(panelH, 0, 0, W, H, backFb) == ESP_OK) {
      uint16_t* old = realFb; realFb = backFb; backFb = old; fb = backFb;
      presentGen++;
      return;
    }
    // Flip refused: fall through to copying back->front below.
  }
  if (fb != realFb)
    for (int j = y; j < y + h; ++j) memcpy(realFb + (size_t)j * W + x0, fb + (size_t)j * W + x0, (x1 - x0) * 2);
  esp_cache_msync(realFb + (size_t)y * W + x0, (size_t)(h - 1) * W * 2 + (x1 - x0) * 2,
                  ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
  presentGen++;
}
inline void flush(int x, int y, int w, int h)              // hand a changed area to the panel
{
  if (!fb) return;
  if (x < 0) { w += x; x = 0; } if (y < 0) { h += y; y = 0; }
  if (x + w > W) w = W - x; if (y + h > H) h = H - y;
  if (w <= 0 || h <= 0) return;
  if (batchDepth > 0) {
    if (!dirtyValid) { dirtyX0 = x; dirtyY0 = y; dirtyX1 = x + w; dirtyY1 = y + h; dirtyValid = true; }
    else {
      if (x < dirtyX0) dirtyX0 = x; if (y < dirtyY0) dirtyY0 = y;
      if (x + w > dirtyX1) dirtyX1 = x + w; if (y + h > dirtyY1) dirtyY1 = y + h;
    }
    return;
  }
  presentRect(x, y, w, h);
}
inline void beginBatch()
{
  if (batchDepth++ == 0) { dirtyX0 = dirtyY0 = dirtyX1 = dirtyY1 = 0; dirtyValid = false; }
}
inline void endBatch()
{
  if (--batchDepth <= 0) {
    batchDepth = 0;
    if (dirtyValid && dirtyX1 > dirtyX0 && dirtyY1 > dirtyY0) presentRect(dirtyX0, dirtyY0, dirtyX1 - dirtyX0, dirtyY1 - dirtyY0);
    dirtyX0 = dirtyY0 = dirtyX1 = dirtyY1 = 0; dirtyValid = false;
  }
}
// RAII: hold the draw lock for the whole composite draw, present once at the end
struct Batch {
  std::unique_lock<std::recursive_mutex> lk;
  Batch() : lk(drawLock()) { beginBatch(); }
  ~Batch() { endBatch(); }
};
inline void invalidatePage() { lastValid = false; pageAreaDirty = true; }
// All frame-buffer drawing is serialized on drawLock: the screen-pages task (core 0,
// mirror()) and the touch UI (loop task, core 1, fill/text/button) used to write the
// PSRAM frame buffer and esp_cache_msync the same lines concurrently; a touch redraw
// colliding with a mirror could leave the panel blank until reboot (seen 3.6.28).
inline void fillLocked(int x, int y, int w, int h, uint16_t c, bool show = true)
{
  if (!fb) return;
  int x0 = x < 0 ? 0 : x, x1 = x + w > W ? W : x + w;
  int y0 = y < 0 ? 0 : y, y1 = y + h > H ? H : y + h;
  if (x1 <= x0 || y1 <= y0) { if (show) flush(x, y, w, h); return; }
  uint32_t c32 = ((uint32_t)c << 16) | c;                 // two pixels per store
  for (int j = y0; j < y1; ++j) {
    uint16_t * r = fb + (size_t)j * W + x0;
    int n = x1 - x0, i = 0;
    if ((uintptr_t)r & 2) { r[0] = c; i = 1; }
    uint32_t * r32 = (uint32_t *)(r + i);
    for (int k = 0; k < (n - i) / 2; ++k) r32[k] = c32;
    if ((n - i) & 1) r[n - 1] = c;
  }
  if (show) flush(x, y, w, h);
}
inline void fill(int x, int y, int w, int h, uint16_t c, bool show = true)
{
  std::lock_guard<std::recursive_mutex> lk(drawLock());
  fillLocked(x, y, w, h, c, show);
}
inline void frameAround()                                  // border only: never erase the page itself
{
  fill(X0 - 6, Y0 - 6, 128 * SCALE + 12, 6, BG, false);
  fill(X0 - 6, Y0 + 64 * SCALE, 128 * SCALE + 12, 6, BG, false);
  fill(X0 - 6, Y0, 6, 64 * SCALE, BG, false);
  fill(X0 + 128 * SCALE, Y0, 6, 64 * SCALE, BG, false);
  flush(X0 - 6, Y0 - 6, 128 * SCALE + 12, 64 * SCALE + 12);
}

// where the 128x64 picture goes (and how big); redraws it there next time
inline void setArea(int x0, int y0, int scale) { X0 = x0; Y0 = y0; SCALE = scale; lastValid = false; }

inline bool why(const char * step, esp_err_t e)       // (says on the serial port which step failed)
{
  esp_rom_printf("[p4lcd %lu ms] 7-inch screen: %s failed: %s\n", (unsigned long)millis(), step, esp_err_to_name(e));
  return false;
}
inline bool begin()
{
  if (fb) return true;
  pinMode(PIN_RST, OUTPUT);
  digitalWrite(PIN_RST, LOW); delay(10); digitalWrite(PIN_RST, HIGH); delay(20);
  esp_ldo_channel_handle_t ldo = nullptr;
  esp_ldo_channel_config_t lc = {}; lc.chan_id = 3; lc.voltage_mv = 2500;
  if (esp_err_t e = esp_ldo_acquire_channel(&lc, &ldo)) return why("LDO 3", e);
  esp_lcd_dsi_bus_config_t bc = {}; bc.bus_id = 0; bc.num_data_lanes = 2;
  bc.phy_clk_src = (mipi_dsi_phy_pllref_clock_source_t)0; bc.lane_bit_rate_mbps = 1000;
  esp_lcd_dsi_bus_handle_t bus = nullptr;
  if (esp_err_t e = esp_lcd_new_dsi_bus(&bc, &bus)) return why("DSI bus", e);
  esp_lcd_dbi_io_config_t ioc = {}; ioc.virtual_channel = 0; ioc.lcd_cmd_bits = 8; ioc.lcd_param_bits = 8;
  esp_lcd_panel_io_handle_t io = nullptr;
  if (esp_err_t e = esp_lcd_new_panel_io_dbi(bus, &ioc, &io)) return why("DBI", e);
  esp_lcd_dpi_panel_config_t pc = {};
  pc.virtual_channel = 0; pc.dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT; pc.dpi_clock_freq_mhz = 52;
  pc.pixel_format = LCD_COLOR_PIXEL_FORMAT_RGB565; pc.num_fbs = 2;  // 3.6.73: viz back buffer flip
  pc.video_timing.h_size = W; pc.video_timing.v_size = H;
  pc.video_timing.hsync_pulse_width = 10; pc.video_timing.hsync_back_porch = 160; pc.video_timing.hsync_front_porch = 160;
  pc.video_timing.vsync_pulse_width = 1;  pc.video_timing.vsync_back_porch = 23;  pc.video_timing.vsync_front_porch = 12;
  esp_lcd_panel_handle_t panel = nullptr;
  if (esp_err_t e = esp_lcd_new_panel_dpi(bus, &pc, &panel)) return why("DPI panel (frame buffer in PSRAM)", e);
  { esp_lcd_dpi_panel_event_callbacks_t cbs = {}; cbs.on_vsync = vsyncCb;
    esp_lcd_dpi_panel_register_event_callbacks(panel, &cbs, nullptr); }  // tear-free presents
  static const uint8_t init[][2] = { { 0xB2, 0x10 }, { 0x80, 0x8B }, { 0x81, 0x78 }, { 0x82, 0x84 }, { 0x83, 0x88 },
                                     { 0x84, 0xA8 }, { 0x85, 0xE3 }, { 0x86, 0x88 } };   // EK79007, 2 lanes
  for (auto & c : init) esp_lcd_panel_io_tx_param(io, c[0], &c[1], 1);
  esp_lcd_panel_io_tx_param(io, 0x11, nullptr, 0); delay(120);                       // sleep out
  if (esp_err_t e = esp_lcd_panel_init(panel)) return why("panel init", e);
  void * f = nullptr; void * f2 = nullptr;
  if (esp_lcd_dpi_panel_get_frame_buffer(panel, 2, &f, &f2) != ESP_OK || !f) {
    // fall back to single-fb (viz draws direct, old behaviour)
    if (esp_lcd_dpi_panel_get_frame_buffer(panel, 1, &f) != ESP_OK || !f) return why("frame buffer", ESP_FAIL);
    f2 = nullptr;
  }
  panelH = panel;
  realFb = (uint16_t *)f;
  backFb = (uint16_t *)f2;
  fb = (uint16_t *)heap_caps_malloc((size_t)W * H * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!fb) fb = realFb;                                    // no shadow: draw direct (old behaviour)
  for (int i = 0; i < W * H; ++i) { fb[i] = 0; realFb[i] = 0; if (backFb) backFb[i] = 0; }
  if (backFb) esp_cache_msync(backFb, W * H * 2, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
  esp_cache_msync(realFb, W * H * 2, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
  esp_rom_printf("[p4lcd] shadow fb %s\n", fb != realFb ? "on (double-buffered)" : "OFF (direct)");
  frameAround();
  backlight(blPct);
  esp_rom_printf("[p4lcd %lu ms] panel up: fb %p, PSRAM free %u\n", (unsigned long)millis(), fb, (unsigned)ESP.getFreePsram());
  return true;
}

// shows a U8g2 full buffer (128x64, SSD1306 page order: byte = 8 pixels down) on the panel
inline void mirror(const uint8_t * buf)
{
  std::lock_guard<std::recursive_mutex> lk(drawLock());
  if (!fb || !buf || !mirrorOn) return;
  if (lastValid && !memcmp(last, buf, 1024)) return;
  const int ow = 128 * SCALE;
  int firstPage = 8, lastPage = -1;
  for (int page = 0; page < 8; ++page) {
    if (lastValid && !memcmp(last + page * 128, buf + page * 128, 128)) continue;
    if (page < firstPage) firstPage = page; lastPage = page;
    for (int bit = 0; bit < 8; ++bit) {
      int y = page * 8 + bit;
      uint16_t * row = fb + (size_t)(Y0 + y * SCALE) * W + X0;
      for (int x = 0; x < 128; ++x) {
        uint16_t c = (buf[page * 128 + x] >> bit) & 1 ? FG : BG;
        for (int k = 0; k < SCALE; ++k) row[x * SCALE + k] = c;
      }
      for (int k = 1; k < SCALE; ++k) memcpy(row + (size_t)k * W, row, ow * 2);
    }
  }
  memcpy(last, buf, 1024); lastValid = true;
  if (lastPage >= 0)   // present only the changed bands, once
    flush(X0, Y0 + firstPage * 8 * SCALE, ow, (lastPage - firstPage + 1) * 8 * SCALE);
}

// ---- text and buttons, drawn with U8g2's fonts (each piece is drawn in a 128x64 scratch picture, then copied)
// (its own picture memory: u8g2_Setup_..._f would share one static buffer with the screen's U8G2_P4)
class TextPad : public U8G2 {
public:
  uint8_t mem[1024];
  TextPad() : U8G2() {
    u8g2_SetupDisplay(&u8g2, u8x8_d_ssd1306_128x64_noname, u8x8_cad_ssd13xx_fast_i2c, u8x8_byte_empty, u8x8_dummy_cb);
    u8g2_SetupBuffer(&u8g2, mem, 8, u8g2_ll_hvline_vertical_top_lsb, U8G2_R0);
    setFontMode(1);
  }
};
inline TextPad & pad() { static TextPad p; return p; }
// Anti-aliased text at native 1024x600 (the frame buffer always was native; the old
// U8g2 bitmap fonts were 1-bit 14-24px, hence the 8-bit look). Headings use Audiowide
// (RigDeck's AC9HP splash font), body/buttons Liberation Sans. The u8g2 font pointers
// callers pass are mapped to the AA atlases; scale>1 bilinear-upscales the alpha.
inline const AAFont* aaFor(const uint8_t* font, int scale) {
  if (font == u8g2_font_helvB24_tf) return scale >= 4 ? &aw118 : &aw34;
  if (font == u8g2_font_helvB18_tf) return &bold25;
  if (font == u8g2_font_helvR18_tf || font == u8g2_font_helvR14_tf) return &reg23;
  return &small16;
}
inline int aaScaleFor(const uint8_t* font, int scale) {   // aw118 is already splash-size
  return (font == u8g2_font_helvB24_tf && scale >= 4) ? 1 : scale;
}
inline const AAGlyph* aaGlyph(const AAFont* f, uint32_t cp) {
  for (int i = 0; i < f->n; i++) if (f->glyphs[i].cp == cp) return &f->glyphs[i];
  return nullptr;
}
inline uint32_t utf8Next(const char*& t) {
  uint8_t c = (uint8_t)*t++;
  if (c < 0x80) return c;
  int n = (c & 0xE0) == 0xC0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : (c & 0xF8) == 0xF0 ? 3 : 0;
  uint32_t cp = c & (0x7F >> (n + 1));
  while (n-- > 0 && (*t & 0xC0) == 0x80) cp = (cp << 6) | (*t++ & 0x3F);
  return cp;
}
inline int textW(const char* t, const uint8_t* font, int scale = 1) {
  const AAFont* f = aaFor(font, scale); int sc = aaScaleFor(font, scale), w = 0;
  while (*t) { const AAGlyph* g = aaGlyph(f, utf8Next(t)); w += (g ? g->adv : f->asc / 2) * sc; }
  return w;
}
inline int textH(const uint8_t* font, int scale = 1) {
  const AAFont* f = aaFor(font, scale);
  return (f->asc + f->desc) * aaScaleFor(font, scale);
}
inline uint16_t blend565(uint16_t fg, uint16_t bg, int a) {   // a: 0..255, branchless-ish
  if (a <= 0) return bg; if (a >= 255) return fg;
  uint32_t f = fg, b = bg, ia = 255 - a;
  uint32_t rb = (((f & 0xF81F) * a + (b & 0xF81F) * ia) >> 8) & 0xF81F;
  uint32_t g  = (((f & 0x07E0) * a + (b & 0x07E0) * ia) >> 8) & 0x07E0;
  return (uint16_t)(rb | g);
}
// text at x,y (top-left), clipped to maxW pixels wide; returns how wide it came out
inline int text(int x, int y, const char* t, const uint8_t* font, uint16_t fg, uint16_t bg, int scale = 1, int maxW = 4000)
{
  if (!fb || !t) return 0;
  std::lock_guard<std::recursive_mutex> lk(drawLock());
  const AAFont* f = aaFor(font, scale); int sc = aaScaleFor(font, scale);
  int pen = 0;
  while (*t && pen < maxW) {
    const AAGlyph* g = aaGlyph(f, utf8Next(t));
    if (!g) { pen += f->asc / 2 * sc; continue; }
    const uint8_t* alpha = f->alpha + g->off;
    int gw = g->w * sc, gh = g->h * sc;
    for (int j = 0; j < gh; j++) {
      int yy = y + g->yo * sc + j; if (yy < 0 || yy >= H) continue;
      uint16_t* row = fb + (size_t)yy * W;
      for (int i = 0; i < gw && pen + g->xo * sc + i < maxW; i++) {
        int xx = x + pen + g->xo * sc + i; if (xx < 0 || xx >= W) continue;
        int a;
        if (sc == 1) a = alpha[j * g->w + i];
        else {   // bilinear upscale of the alpha mask
          int sx = i * 256 / sc, sy = j * 256 / sc;
          int x0 = sx >> 8, y0 = sy >> 8, fx = sx & 255, fy = sy & 255;
          int x1 = x0 + 1 < g->w ? x0 + 1 : x0, y1 = y0 + 1 < g->h ? y0 + 1 : y0;
          a = (alpha[y0 * g->w + x0] * (256 - fx) * (256 - fy) + alpha[y0 * g->w + x1] * fx * (256 - fy) +
               alpha[y1 * g->w + x0] * (256 - fx) * fy + alpha[y1 * g->w + x1] * fx * fy) >> 16;
        }
        if (a) row[xx] = a >= 250 ? fg : blend565(fg, bg, a);
      }
    }
    pen += g->adv * sc;
  }
  flush(x - 2, y - 2, (pen < maxW ? pen : maxW) + 4, (f->asc + f->desc) * sc + 4);
  return pen;
}
// Gold-gradient AA text (RigDeck splash look): alpha mask filled with metallic
// gold bands across the letter height. Returns width drawn.
inline int textGold(int x, int y, const char* t, const uint8_t* font, uint16_t bg, int scale = 1)
{
  if (!fb || !t) return 0;
  std::lock_guard<std::recursive_mutex> lk(drawLock());
  const AAFont* f = aaFor(font, scale); int sc = aaScaleFor(font, scale);
  static const struct { int at; uint8_t r, g, b; } stops[] = {
    {0,255,236,160},{46,250,210,92},{107,184,128,26},{128,122,82,10},
    {148,196,142,34},{199,255,214,100},{255,150,100,18}};
  auto goldAt = [&](int t255) -> uint16_t {
    for (int i = 1; i < 7; i++) if (t255 <= stops[i].at) {
      int span = stops[i].at - stops[i-1].at, k = span ? (t255 - stops[i-1].at) * 255 / span : 0;
      int r = stops[i-1].r + (stops[i].r - stops[i-1].r) * k / 255;
      int g = stops[i-1].g + (stops[i].g - stops[i-1].g) * k / 255;
      int b = stops[i-1].b + (stops[i].b - stops[i-1].b) * k / 255;
      return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
    }
    return 0xFD20;
  };
  int pen = 0, top = y + f->asc / 4, span = f->asc > 0 ? f->asc : 1;
  while (*t) {
    const AAGlyph* g = aaGlyph(f, utf8Next(t));
    if (!g) { pen += f->asc / 2 * sc; continue; }
    const uint8_t* alpha = f->alpha + g->off;
    for (int j = 0; j < g->h * sc; j++) {
      int yy = y + g->yo * sc + j; if (yy < 0 || yy >= H) continue;
      uint16_t* row = fb + (size_t)yy * W;
      int t255 = (yy - top) * 255 / span; t255 = t255 < 0 ? 0 : t255 > 255 ? 255 : t255;
      uint16_t gold = goldAt(t255);
      for (int i = 0; i < g->w * sc; i++) {
        int xx = x + pen + g->xo * sc + i; if (xx < 0 || xx >= W) continue;
        int a = alpha[(j / sc) * g->w + i / sc];
        if (a) row[xx] = a >= 250 ? gold : blend565(gold, bg, a);
      }
    }
    pen += g->adv * sc;
  }
  flush(x - 2, y - 2, pen + 4, (f->asc + f->desc) * sc + 4);
  return pen;
}


// ---- native color drawing (charts/clock): AA lines, discs, gradients
inline uint16_t rgb(int r,int g,int b){return (uint16_t)(((r>>3)<<11)|((g>>2)<<5)|(b>>3));}
inline void gradV(int x,int y,int w,int h,uint16_t top,uint16_t bot){
  std::lock_guard<std::recursive_mutex> lk(drawLock()); if(!fb)return;
  for(int j=0;j<h;j++){int yy=y+j; if(yy<0||yy>=H)continue; uint16_t c=blend565(bot,top,h>1?j*255/(h-1):0);
    uint16_t*row=fb+(size_t)yy*W; for(int i=0;i<w;i++){int xx=x+i; if(xx>=0&&xx<W)row[xx]=c;}}
  flush(x,y,w,h);
}
inline void pxBlend(int x,int y,uint16_t c,int a){ // a 0..255, caller holds drawLock
  if(x<0||x>=W||y<0||y>=H||a<=0)return; uint16_t&r=fb[(size_t)y*W+x]; r=a>=250?c:blend565(c,r,a);
}
// Scanline AA primitives (3.6.63): one sqrt per row instead of one per pixel.
// The old bounding-box versions made a big ring cost ~1M sqrtf (tunnel/pulse
// ran at a few fps); these fill solid spans and blend only the 1px edges.
// Caller may already hold drawLock (recursive); flush() just grows the dirty
// box inside a Batch.
// Solid span fill with full clipping (3.6.71): the old inline clamp
// (cx0=ix0<0?0:ix0, cx1=ix1>=W?W-1:ix1) wrote out of bounds when a span lay
// entirely off-screen -- row[ix0] past the right edge (odd ix0) or row[cx1]
// with negative cx1 -- corrupting the PSRAM heap while paging home cards
// (Wayne 3.6.70: lwIP timeout handler=2, Instruction access fault).
inline void spanFill(uint16_t* row,int ix0,int ix1,uint16_t c){
  if(ix1<0||ix0>=W||ix1<ix0)return;
  int cx0=ix0<0?0:ix0, cx1=ix1>=W?W-1:ix1;
  uint32_t c32=((uint32_t)c<<16)|c; int n=cx1-cx0+1, i=cx0;
  if(i&1){row[i++]=c;n--;}
  uint32_t*r32=(uint32_t*)(row+i);
  for(int k=0;k<n/2;k++)r32[k]=c32;
  if(n&1)row[cx1]=c;
}
inline void discAA(float cx, float cy, float r, uint16_t c){
  std::lock_guard<std::recursive_mutex> lk(drawLock()); if(!fb||!(r>0)||!isfinite(cx)||!isfinite(cy)||!isfinite(r))return;
  if (r < 1.6f) {   // tiny dot: 3x3 blend
    for(int j=-1;j<=1;j++)for(int i=-1;i<=1;i++){
      float d=sqrtf((float)(i*i+j*j)); int a=(int)((r+0.5f-d)*255); if(a>255)a=255;
      pxBlend((int)cx+i,(int)cy+j,c,a);}
    flush((int)cx-2,(int)cy-2,5,5); return;
  }
  int y0=(int)ceilf(cy-r), y1=(int)floorf(cy+r);
  for(int y=y0;y<=y1;y++){
    if(y<0||y>=H)continue;
    float dy=y-cy, dx=sqrtf(r*r-dy*dy);
    int xa=(int)ceilf(cx-dx), xb=(int)floorf(cx+dx);
    // solid interior (leave 1px each side for the AA edge)
    spanFill(fb+(size_t)y*W,xa+1,xb-1,c);
    float covL=(cx-dx)-(xa-1);            // 0..1 coverage of left edge pixel
    pxBlend(xa-1,y,c,(int)(covL*255)); pxBlend(xa,y,c,200);
    float covR=(xb+1)-(cx+dx);
    pxBlend(xb+1,y,c,(int)(covR*255)); pxBlend(xb,y,c,200);
  }
  flush((int)(cx-r)-2,(int)(cy-r)-2,(int)(2*r)+5,(int)(2*r)+5);
}
inline void ringAA(float cx, float cy, float r, uint16_t c, float width=2.0f){
  std::lock_guard<std::recursive_mutex> lk(drawLock()); if(!fb||!(r>0)||!isfinite(cx)||!isfinite(cy)||!isfinite(r)||!isfinite(width))return;
  float ro=r+width/2, ri=r-width/2; if(ri<0)ri=0;
  int y0=(int)ceilf(cy-ro), y1=(int)floorf(cy+ro);
  for(int y=y0;y<=y1;y++){
    if(y<0||y>=H)continue;
    float dy=y-cy, ady=fabsf(dy);
    float xo=sqrtf(ro*ro-dy*dy);
    float xi=ady<ri?sqrtf(ri*ri-dy*dy):0;
    uint16_t*row=fb+(size_t)y*W;
    // two side spans [cx-xo,cx-xi] and [cx+xi,cx+xo]; solid where well inside
    for(int side=0;side<2;side++){
      float fx0=side?cx+xi:cx-xo, fx1=side?cx+xo:cx-xi;
      int xa=(int)ceilf(fx0), xb=(int)floorf(fx1);
      spanFill(row,xa+1,xb-1,c);
      pxBlend(xa-1,y,c,(int)((fx0-(xa-1))*255)); pxBlend(xa,y,c,200);
      pxBlend(xb+1,y,c,(int)(((xb+1)-fx1)*255)); pxBlend(xb,y,c,200);
    }
  }
  flush((int)(cx-ro)-2,(int)(cy-ro)-2,(int)(2*ro)+5,(int)(2*ro)+5);
}
inline void lineAA(float x0,float y0,float x1,float y1,uint16_t c,float width=2.0f){
  // Scanline thick line (3.6.69): rasterize the quad per row, span-fill the
  // interior, blend only the 1px edges, disc caps at the ends. The old
  // version stamped a discAA every ~1-4px along the line: Roller Coaster
  // alone was ~4,800 disc stamps/frame (rails+sleepers+posts), each taking
  // the recursive drawLock -- 6 fps on hardware. This is O(rows + area).
  std::lock_guard<std::recursive_mutex> lk(drawLock()); if(!fb||!isfinite(x0)||!isfinite(y0)||!isfinite(x1)||!isfinite(y1)||!isfinite(width))return;
  float dx=x1-x0,dy=y1-y0,len=sqrtf(dx*dx+dy*dy);
  float r=width/2; if(r<0.4f)r=0.4f;
  if(len<0.5f){ discAA(x0,y0,r,c); return; }
  float nx=-dy/len*r, ny=dx/len*r;               // half-width normal
  float qx[4]={x0+nx,x1+nx,x1-nx,x0-nx};
  float qy[4]={y0+ny,y1+ny,y1-ny,y0-ny};
  float yMin=qy[0],yMax=qy[0];
  for(int i=1;i<4;i++){ if(qy[i]<yMin)yMin=qy[i]; if(qy[i]>yMax)yMax=qy[i]; }
  int ya=(int)ceilf(yMin), yb=(int)floorf(yMax);
  for(int y=ya;y<=yb;y++){
    if(y<0||y>=H)continue;
    float fx0=1e9f,fx1=-1e9f;
    for(int e=0;e<4;e++){
      int f=(e+1)&3;
      float ey0=qy[e],ey1=qy[f];
      if((y<ey0&&y<ey1)||(y>ey0&&y>ey1))continue;
      float den=ey1-ey0;
      float x=den!=0?qx[e]+(y-ey0)/den*(qx[f]-qx[e]):qx[e];
      if(x<fx0)fx0=x; if(x>fx1)fx1=x;
    }
    if(fx1<fx0)continue;
    int xa=(int)ceilf(fx0), xb=(int)floorf(fx1);
    spanFill(fb+(size_t)y*W,xa+1,xb-1,c);
    pxBlend(xa-1,y,c,(int)((fx0-(xa-1))*255)); pxBlend(xa,y,c,200);
    pxBlend(xb+1,y,c,(int)(((xb+1)-fx1)*255)); pxBlend(xb,y,c,200);
  }
  discAA(x0,y0,r,c); discAA(x1,y1,r,c);          // round caps
  flush((int)min(x0,x1)-4,(int)min(y0,y1)-4,(int)fabsf(dx)+9,(int)fabsf(dy)+9);
}
inline void triAA(float x0,float y0,float x1,float y1,float x2,float y2,uint16_t c){
  // Scanline filled triangle (3.6.74): span-fill the interior, blend only
  // the 1px edges, full clipping via spanFill/pxBlend. Added for Maze
  // Muncher's mouth: the old mouth was two thick lineAA strokes bounding
  // the wedge, whose dark bands + round caps read as blue "lips" in both
  // the Games icon and the in-game sprite (Wayne 2026-12-22). Filling the
  // wedge itself with the background colour cuts a plain wedge mouth.
  std::lock_guard<std::recursive_mutex> lk(drawLock());
  if(!fb||!isfinite(x0)||!isfinite(y0)||!isfinite(x1)||!isfinite(y1)||!isfinite(x2)||!isfinite(y2))return;
  float qx[3]={x0,x1,x2}, qy[3]={y0,y1,y2};
  float yMin=qy[0],yMax=qy[0],xMin=qx[0],xMax=qx[0];
  for(int i=1;i<3;i++){ if(qy[i]<yMin)yMin=qy[i]; if(qy[i]>yMax)yMax=qy[i];
                        if(qx[i]<xMin)xMin=qx[i]; if(qx[i]>xMax)xMax=qx[i]; }
  int ya=(int)ceilf(yMin), yb=(int)floorf(yMax);
  for(int y=ya;y<=yb;y++){
    if(y<0||y>=H)continue;
    float fx0=1e9f,fx1=-1e9f;
    for(int e=0;e<3;e++){
      int f=(e+1)%3;
      float ey0=qy[e],ey1=qy[f];
      if((y<ey0&&y<ey1)||(y>ey0&&y>ey1))continue;
      float den=ey1-ey0;
      float x=den!=0?qx[e]+(y-ey0)/den*(qx[f]-qx[e]):qx[e];
      if(x<fx0)fx0=x; if(x>fx1)fx1=x;
    }
    if(fx1<fx0)continue;
    int xa=(int)ceilf(fx0), xb=(int)floorf(fx1);
    spanFill(fb+(size_t)y*W,xa+1,xb-1,c);
    pxBlend(xa-1,y,c,(int)((fx0-(xa-1))*255)); pxBlend(xa,y,c,200);
    pxBlend(xb+1,y,c,(int)(((xb+1)-fx1)*255)); pxBlend(xb,y,c,200);
  }
  flush((int)xMin-2,(int)yMin-2,(int)(xMax-xMin)+5,(int)(yMax-yMin)+5);
}
inline void discWedge(float cx,float cy,float r,float dx,float dy,float cosHalf,uint16_t c){
  // Hard-edged disc with a wedge mouth cut out (3.6.75, Maze Muncher):
  // discAA + triAA blended the rim/mouth edges against the blue-grey maze
  // background and the blue walls sat 2px away, so Wayne saw a blue
  // circle/outline around the yellow sprite (2026-12-22). Here every
  // painted pixel is the pure colour and the wedge is simply not painted,
  // so no tinted ring can form. (dx,dy) = mouth direction (unit),
  // cosHalf = cos(mouth half-angle). Fully clipped; caller may hold lock.
  std::lock_guard<std::recursive_mutex> lk(drawLock());
  if(!fb||!(r>0)||!isfinite(cx)||!isfinite(cy)||!isfinite(r)||!isfinite(cosHalf))return;
  int x0=(int)floorf(cx-r), x1=(int)ceilf(cx+r);
  int y0=(int)floorf(cy-r), y1=(int)ceilf(cy+r);
  for(int y=y0;y<=y1;y++){
    if(y<0||y>=H)continue;
    uint16_t*row=fb+(size_t)y*W;
    for(int x=x0;x<=x1;x++){
      if(x<0||x>=W)continue;
      float vx=x-cx, vy=y-cy, d2=vx*vx+vy*vy;
      if(d2>r*r)continue;
      float d=sqrtf(d2);
      if(d>0.5f && (vx*dx+vy*dy)>d*cosHalf)continue;   // inside the mouth wedge
      row[x]=c;
    }
  }
  flush(x0-1,y0-1,(x1-x0)+3,(y1-y0)+3);
}
inline void roundRect(int x,int y,int w,int h,int rad,uint16_t c){
  // Scanline rounded rect (3.6.65): the old version stamped full discs at the
  // corners, so an inset face left visible EDGE crescents/circles inside
  // every tile. Here each row's inset follows the corner circle; AA only on
  // the two edge pixels of corner rows.
  std::lock_guard<std::recursive_mutex> lk(drawLock()); if(!fb||w<=0||h<=0)return;
  if(rad>w/2)rad=w/2; if(rad>h/2)rad=h/2; if(rad<0)rad=0;
  for(int j=0;j<h;j++){
    int yy=y+j; if(yy<0||yy>=H)continue;
    float inset=0;
    if(rad>0&&(j<rad||j>=h-rad)){
      float dy=(j<rad)?(rad-0.5f-j):(j-(h-rad-0.5f));
      float v=(float)rad*rad-dy*dy; inset=rad-(v>0?sqrtf(v):0);
    }
    float fx0=x+inset, fx1=x+w-1-inset;
    int xa=(int)ceilf(fx0), xb=(int)floorf(fx1);
    if(xb>=xa){
      int cx0=xa<0?0:xa, cx1=xb>=W?W-1:xb;
      uint16_t*row=fb+(size_t)yy*W;
      for(int i=cx0;i<=cx1;i++)row[i]=c;
    }
    if(inset>0){ pxBlend(xa-1,yy,c,(int)((fx0-(xa-1))*255)); pxBlend(xb+1,yy,c,(int)(((xb+1)-fx1)*255)); }
  }
  flush(x,y,w,h);
}

struct Btn { int x, y, w, h; };
inline bool inBtn(const Btn & b, int px, int py) { return px >= b.x - 4 && px < b.x + b.w + 4 && py >= b.y - 4 && py < b.y + b.h + 4; }  // 4px finger tolerance
// a rounded-ish button with its label in the middle
inline void button(const Btn & b, const char * label, const uint8_t * font, uint16_t face, uint16_t ink, uint16_t edge)
{
  std::lock_guard<std::recursive_mutex> lk(drawLock());
  fillLocked(b.x, b.y, b.w, b.h, edge, false);
  fillLocked(b.x + 2, b.y + 2, b.w - 4, b.h - 4, face, false);
  fillLocked(b.x, b.y, 2, 2, BG, false); fillLocked(b.x + b.w - 2, b.y, 2, 2, BG, false);
  fillLocked(b.x, b.y + b.h - 2, 2, 2, BG, false); fillLocked(b.x + b.w - 2, b.y + b.h - 2, 2, 2, BG, false);
  flush(b.x, b.y, b.w, b.h);
  int tw = textW(label, font), th = textH(font);
  text(b.x + (b.w - tw) / 2, b.y + (b.h - th) / 2, label, font, ink, face, 1, b.w - 8);
}

// ---- touch (GT911 on I2C SDA 7 / SCL 8)
inline bool gtRead(uint16_t reg, uint8_t * b, int n)
{
  I2CGuard g;
  Wire.beginTransmission(gtAddr); Wire.write(reg >> 8); Wire.write(reg & 0xFF);
  if (Wire.endTransmission() != 0) return false;
  if (Wire.requestFrom((int)gtAddr, n) != n) return false;
  for (int i = 0; i < n; ++i) b[i] = Wire.read();
  return true;
}
inline bool touchBegin()
{
  Wire.begin(7, 8, 400000);
  // the GT911 needs ~200 ms after power-up before it answers: keep asking for up to a second, at both addresses
  for (int attempt = 0; attempt < 10; ++attempt) {
  if (attempt) delay(100); else if (millis() < 300) delay(300 - millis());
  for (uint8_t a : { (uint8_t)0x5D, (uint8_t)0x14 }) {
    gtAddr = a;
    uint8_t id[4], r[4];
    if (gtRead(0x8140, id, 4) && id[0] >= '0' && id[0] <= '9') {
      calLoad();
      if (gtRead(0x8048, r, 4)) { int w = r[0] | r[1] << 8, h = r[2] | r[3] << 8; if (w >= 100 && h >= 100 && w <= 4096 && h <= 4096) { gtW = w; gtH = h; } }
      esp_rom_printf("[p4lcd %lu ms] GT911 at 0x%02x, raw range %dx%d, cal %s swap %d x %d..%d y %d..%d\n",
                     (unsigned long)millis(), gtAddr, gtW, gtH, cal.ok ? "saved" : "none (default map)",
                     (int)cal.swap, cal.x0, cal.x1, cal.y0, cal.y1);
      return true;
    }
  }
  }
  gtAddr = 0;
  return false;
}
// true while a finger is down; px / py in panel pixels (0..1023, 0..599)
inline bool touchPanel(int & px, int & py)
{
  static bool down = false;
  static int lx = 0, ly = 0;
  if (!gtAddr) return false;
  uint8_t b[6];
  if (!gtRead(0x814E, b, 6)) return down;
  if (b[0] & 0x80) {
    int n = b[0] & 0x0F;
    { I2CGuard g; Wire.beginTransmission(gtAddr); Wire.write(0x81); Wire.write(0x4E); Wire.write(0); Wire.endTransmission(); }
    down = n > 0; gtN = n;
    if (down) { gtRawX = b[2] | b[3] << 8; gtRawY = b[4] | b[5] << 8; mapRaw(gtRawX, gtRawY, lx, ly); }
  }
  px = lx; py = ly;
  return down;
}
// the same, in the OLED picture's pixels (0..127, 0..63, clamped)
inline bool touch(int & x, int & y)
{
  int px, py;
  bool d = touchPanel(px, py);
  x = (px - X0) / SCALE; y = (py - Y0) / SCALE;
  x = x < 0 ? 0 : x > 127 ? 127 : x; y = y < 0 ? 0 : y > 63 ? 63 : y;
  return d;
}
}  // namespace p4lcd

// U8g2 with no wires: the picture stays in memory and goes to the 7" panel
class U8G2_P4 : public U8G2 {
public:
  U8G2_P4(const u8g2_cb_t * rotation = U8G2_R0) : U8G2() {
    u8g2_Setup_ssd1306_i2c_128x64_noname_f(&u8g2, rotation, u8x8_byte_empty, u8x8_dummy_cb);
  }
  void sendBuffer() { U8G2::sendBuffer(); p4lcd::mirror(getBufferPtr()); }
  void setPowerSave(uint8_t on) { p4lcd::backlight(on ? 0 : 100); }      // screen sleep: backlight off
  void setContrast(uint8_t) {}
  void setBusClock(uint32_t) {}
};
#endif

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
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_io.h"

namespace p4lcd {
// (inline variables: one copy shared by every file that includes this)
inline constexpr int W = 1024, H = 600;
inline constexpr int PIN_RST = 33, PIN_BL = 32;
inline constexpr uint16_t FG = 0xE7DF, BG = 0x0861;      // pale blue-white on near black, like the OLEDs
inline int SCALE = 7, X0 = (W - 128 * 7) / 2, Y0 = (H - 64 * 7) / 2;   // where the 128x64 picture goes
inline uint16_t * fb = nullptr;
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

inline void flush(int x, int y, int w, int h)              // hand a changed area to the panel's DMA
{
  if (!fb) return;
  if (x < 0) { w += x; x = 0; } if (y < 0) { h += y; y = 0; }
  if (x + w > W) w = W - x; if (y + h > H) h = H - y;
  if (w <= 0 || h <= 0) return;
  for (int j = y; j < y + h; ++j) esp_cache_msync(fb + (size_t)j * W + x, w * 2, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
}
// All frame-buffer drawing is serialized on drawLock: the screen-pages task (core 0,
// mirror()) and the touch UI (loop task, core 1, fill/text/button) used to write the
// PSRAM frame buffer and esp_cache_msync the same lines concurrently; a touch redraw
// colliding with a mirror could leave the panel blank until reboot (seen 3.6.28).
inline void fillLocked(int x, int y, int w, int h, uint16_t c, bool show = true)
{
  if (!fb) return;
  for (int j = y < 0 ? 0 : y; j < y + h && j < H; ++j) {
    uint16_t * r = fb + (size_t)j * W;
    for (int i = x < 0 ? 0 : x; i < x + w && i < W; ++i) r[i] = c;
  }
  if (show) flush(x, y, w, h);
}
inline void fill(int x, int y, int w, int h, uint16_t c, bool show = true)
{
  std::lock_guard<std::recursive_mutex> lk(drawLock());
  fillLocked(x, y, w, h, c, show);
}
inline void frameAround()                                  // the dark plate around the OLED picture
{
  fill(X0 - 6, Y0 - 6, 128 * SCALE + 12, 64 * SCALE + 12, BG);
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
  pc.pixel_format = LCD_COLOR_PIXEL_FORMAT_RGB565; pc.num_fbs = 1;
  pc.video_timing.h_size = W; pc.video_timing.v_size = H;
  pc.video_timing.hsync_pulse_width = 10; pc.video_timing.hsync_back_porch = 160; pc.video_timing.hsync_front_porch = 160;
  pc.video_timing.vsync_pulse_width = 1;  pc.video_timing.vsync_back_porch = 23;  pc.video_timing.vsync_front_porch = 12;
  esp_lcd_panel_handle_t panel = nullptr;
  if (esp_err_t e = esp_lcd_new_panel_dpi(bus, &pc, &panel)) return why("DPI panel (frame buffer in PSRAM)", e);
  static const uint8_t init[][2] = { { 0xB2, 0x10 }, { 0x80, 0x8B }, { 0x81, 0x78 }, { 0x82, 0x84 }, { 0x83, 0x88 },
                                     { 0x84, 0xA8 }, { 0x85, 0xE3 }, { 0x86, 0x88 } };   // EK79007, 2 lanes
  for (auto & c : init) esp_lcd_panel_io_tx_param(io, c[0], &c[1], 1);
  esp_lcd_panel_io_tx_param(io, 0x11, nullptr, 0); delay(120);                       // sleep out
  if (esp_err_t e = esp_lcd_panel_init(panel)) return why("panel init", e);
  void * f = nullptr;
  if (esp_lcd_dpi_panel_get_frame_buffer(panel, 1, &f) != ESP_OK || !f) return why("frame buffer", ESP_FAIL);
  fb = (uint16_t *)f;
  for (int i = 0; i < W * H; ++i) fb[i] = 0;
  esp_cache_msync(fb, W * H * 2, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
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
  for (int page = 0; page < 8; ++page) {
    if (lastValid && !memcmp(last + page * 128, buf + page * 128, 128)) continue;
    for (int bit = 0; bit < 8; ++bit) {
      int y = page * 8 + bit;
      uint16_t * row = fb + (size_t)(Y0 + y * SCALE) * W + X0;
      for (int x = 0; x < 128; ++x) {
        uint16_t c = (buf[page * 128 + x] >> bit) & 1 ? FG : BG;
        for (int k = 0; k < SCALE; ++k) row[x * SCALE + k] = c;
      }
      for (int k = 1; k < SCALE; ++k) memcpy(row + (size_t)k * W, row, ow * 2);
      for (int k = 0; k < SCALE; ++k) esp_cache_msync(row + (size_t)k * W, ow * 2, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
    }
  }
  memcpy(last, buf, 1024); lastValid = true;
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
inline int textW(const char * t, const uint8_t * font, int scale = 1) { pad().setFont(font); return pad().getUTF8Width(t) * scale; }
inline int textH(const uint8_t * font, int scale = 1) { pad().setFont(font); return (pad().getAscent() - pad().getDescent()) * scale; }
// text at x,y (top-left), clipped to maxW pixels wide; returns how wide it came out
inline int text(int x, int y, const char * t, const uint8_t * font, uint16_t fg, uint16_t bg, int scale = 1, int maxW = 4000)
{
  if (!fb || !t) return 0;
  std::lock_guard<std::recursive_mutex> lk(drawLock());
  TextPad & p = pad();
  p.setFont(font);
  const int asc = p.getAscent(), hgt = asc - p.getDescent();
  int drawn = 0;
  std::string rest(t);
  while (!rest.empty() && drawn < maxW) {
    // the longest start of the rest that fits in the 128-pixel scratch picture (whole UTF-8 characters)
    size_t n = rest.size();
    while (n > 0 && p.getUTF8Width(rest.substr(0, n).c_str()) > 124) { do --n; while (n > 0 && ((uint8_t)rest[n] & 0xC0) == 0x80); }
    if (n == 0) break;
    std::string piece = rest.substr(0, n);
    rest.erase(0, n);
    p.clearBuffer();
    p.drawUTF8(0, asc, piece.c_str());
    int w = p.getUTF8Width(piece.c_str());
    const uint8_t * b = p.getBufferPtr();
    for (int yy = 0; yy < hgt && yy < 64; ++yy)
      for (int xx = 0; xx < w && drawn + xx * scale < maxW; ++xx) {
        bool on = (b[(yy >> 3) * 128 + xx] >> (yy & 7)) & 1;
        fillLocked(x + drawn + xx * scale, y + yy * scale, scale, scale, on ? fg : bg, false);
      }
    if (w <= 0) break;   // a glyph with no width must not spin here forever (blank screen, loop hung)
    drawn += w * scale;
  }
  flush(x, y, drawn < maxW ? drawn : maxW, hgt * scale);
  return drawn;
}

struct Btn { int x, y, w, h; };
inline bool inBtn(const Btn & b, int px, int py) { return px >= b.x && px < b.x + b.w && py >= b.y && py < b.y + b.h; }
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

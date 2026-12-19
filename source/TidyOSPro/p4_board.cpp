// TidyOS Pro - Waveshare ESP32-P4-WIFI6-Touch-LCD-7B board support (see p4_board.h).
#include "config.h"
#ifdef TIDYOS_P4
#include <Arduino.h>
#include <Wire.h>
#include <Preferences.h>
#include <ESP_I2S.h>
#include <vector>
#include <algorithm>
#include <mutex>
#include <string.h>
#include <math.h>
#include "esp_heap_caps.h"
#include "esp_cache.h"
#include "esp_ldo_regulator.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_io.h"
#include "usb/usb_host.h"
#include "fabgl.h"
#include "core.h"
#include "input.h"
#include "p4_board.h"
#include "p4_es8311.h"

static Preferences s_pref;
static bool s_prefOk = false;
static int prefInt(const char * k, int d) { return s_prefOk ? s_pref.getInt(k, d) : d; }
static void prefPut(const char * k, int v) { if (s_prefOk) s_pref.putInt(k, v); }

static std::mutex s_i2cMx;            // the touch controller and the codec share I2C bus 0 (SDA 7, SCL 8)

// ============================================================================================ screen
// EK79007, 1024 x 600, 2 MIPI-DSI lanes at 1 Gbps, 52 MHz pixel clock (Waveshare's settings for this panel).
static const int LCD_W = 1024, LCD_H = 600;
static const int PIN_LCD_RST = 33, PIN_LCD_BL = 32;     // backlight: active low, PWM
// Where the 640x480 desktop sits on the 1024x600 panel (Switches > 7" screen):
//   0 sharp:     pixel for pixel, centred, with a dark border (crisp text, the default)
//   1 stretched: 1.25x to 800x600, filling the height, smoothed so strokes stay even
static volatile int s_fit = 0;
static volatile int s_outX = (LCD_W - SCREEN_W) / 2, s_outY = (LCD_H - SCREEN_H) / 2, s_outW = SCREEN_W, s_outH = SCREEN_H;
static void fitGeometry(int fit)
{
  if (fit == 1) { s_outW = 800; s_outH = 600; } else { s_outW = SCREEN_W; s_outH = SCREEN_H; }
  s_outX = (LCD_W - s_outW) / 2; s_outY = (LCD_H - s_outH) / 2;
}

static esp_lcd_panel_handle_t s_panel = nullptr;
static uint16_t * s_fb = nullptr;     // the panel's frame buffer (PSRAM, RGB565)
// the on-screen keyboard (touch): across the bottom of the panel; the desktop moves up so the field stays in sight
static const int KB_H = 264, KB_Y = 600 - KB_H;
static volatile bool s_kbdOn = false, s_kbdAuto = false, s_kbdShiftKey = false;
static volatile int s_kbdShift = 0;              // how far the desktop is moved up (panel pixels)
static volatile int s_kbdPage = 0;               // 0 letters, 1 symbols
static volatile int s_kbdDown = -1;              // the key under the finger (drawn pressed)
static volatile uint32_t s_kbdGen = 0;           // the layout changed: the copy redraws everything
static volatile uint32_t s_kbdDrawGen = 0;       // the keys need drawing again
static volatile uint32_t s_lastTouchMs = 0;
static void kbdDraw();
static void kbdButtonDraw();
static volatile bool s_scrOn = false, s_scrOk = false, s_palSet = false;
static volatile int s_mode = 8, s_mouseX = SCREEN_W / 2, s_mouseY = SCREEN_H / 2;
static uint16_t s_pal565[16];
static volatile uint32_t s_palGen = 1;
static int s_blPct = 100;
static TaskHandle_t s_scrTask = nullptr;
static volatile bool s_calActive = false;      // the touch setup is using the panel (the desktop copy waits)

struct InitCmd { uint8_t cmd; uint8_t data[1]; uint8_t len; uint16_t delayMs; };
static const InitCmd EK79007_INIT[] = {
  { 0xB2, { 0x10 }, 1, 0 }, { 0x80, { 0x8B }, 1, 0 }, { 0x81, { 0x78 }, 1, 0 }, { 0x82, { 0x84 }, 1, 0 },
  { 0x83, { 0x88 }, 1, 0 }, { 0x84, { 0xA8 }, 1, 0 }, { 0x85, { 0xE3 }, 1, 0 }, { 0x86, { 0x88 }, 1, 0 },
  { 0x11, { 0 }, 0, 120 },                                // sleep out
};

static bool panelStart()
{
  pinMode(PIN_LCD_RST, OUTPUT);
  digitalWrite(PIN_LCD_RST, LOW);  delay(10);
  digitalWrite(PIN_LCD_RST, HIGH); delay(20);
  esp_ldo_channel_handle_t ldo = nullptr;
  esp_ldo_channel_config_t lc = {};
  lc.chan_id = 3; lc.voltage_mv = 2500;                   // LDO_VO3 powers the MIPI D-PHY
  if (esp_ldo_acquire_channel(&lc, &ldo) != ESP_OK) { Serial.println("[Screen] MIPI power (LDO 3) failed"); return false; }
  esp_lcd_dsi_bus_config_t bc = {};
  bc.bus_id = 0; bc.num_data_lanes = 2; bc.phy_clk_src = (mipi_dsi_phy_pllref_clock_source_t)0; bc.lane_bit_rate_mbps = 1000;
  esp_lcd_dsi_bus_handle_t bus = nullptr;
  if (esp_lcd_new_dsi_bus(&bc, &bus) != ESP_OK) { Serial.println("[Screen] DSI bus failed"); return false; }
  esp_lcd_dbi_io_config_t ioc = {};
  ioc.virtual_channel = 0; ioc.lcd_cmd_bits = 8; ioc.lcd_param_bits = 8;
  esp_lcd_panel_io_handle_t io = nullptr;
  if (esp_lcd_new_panel_io_dbi(bus, &ioc, &io) != ESP_OK) { Serial.println("[Screen] DSI command channel failed"); return false; }
  esp_lcd_dpi_panel_config_t pc = {};
  pc.virtual_channel = 0;
  pc.dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT;
  pc.dpi_clock_freq_mhz = 52;
  pc.pixel_format = LCD_COLOR_PIXEL_FORMAT_RGB565;
  pc.num_fbs = 1;
  pc.video_timing.h_size = LCD_W; pc.video_timing.v_size = LCD_H;
  pc.video_timing.hsync_pulse_width = 10; pc.video_timing.hsync_back_porch = 160; pc.video_timing.hsync_front_porch = 160;
  pc.video_timing.vsync_pulse_width = 1;  pc.video_timing.vsync_back_porch = 23;  pc.video_timing.vsync_front_porch = 12;
  if (esp_lcd_new_panel_dpi(bus, &pc, &s_panel) != ESP_OK) { Serial.println("[Screen] DPI panel failed"); return false; }
  for (auto & c : EK79007_INIT) {
    esp_lcd_panel_io_tx_param(io, c.cmd, c.len ? c.data : nullptr, c.len);
    if (c.delayMs) delay(c.delayMs);
  }
  if (esp_lcd_panel_init(s_panel) != ESP_OK) { Serial.println("[Screen] panel init failed"); return false; }
  void * fb = nullptr;
  if (esp_lcd_dpi_panel_get_frame_buffer(s_panel, 1, &fb) != ESP_OK || !fb) { Serial.println("[Screen] no frame buffer"); return false; }
  s_fb = (uint16_t *)fb;
  memset(s_fb, 0, LCD_W * LCD_H * 2);
  esp_cache_msync(s_fb, LCD_W * LCD_H * 2, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
  return true;
}

void p4Backlight(int pct)
{
  static bool attached = false;
  pct = pct < 5 ? 5 : pct > 100 ? 100 : pct;
  s_blPct = pct;
  if (!attached) {
    attached = ledcAttach(PIN_LCD_BL, 5000, 10);
    if (attached) ledcOutputInvert(PIN_LCD_BL, true);
  }
  if (attached) ledcWrite(PIN_LCD_BL, s_scrOn ? (uint32_t)(1023 * pct / 100) : 0);
  prefPut("bl", pct);
}
int p4BacklightPct() { return s_blPct; }
bool p4ScreenOk() { return s_scrOk; }

// The pointer: 12 x 19, '#' = black outline, '.' = white (drawn for USB mice and touch, like on the XIAO's monitor)
static const char * const ARROW[19] = {
  "#           ", "##          ", "#.#         ", "#..#        ", "#...#       ", "#....#      ",
  "#.....#     ", "#......#    ", "#.......#   ", "#........#  ", "#.........# ", "#......#####",
  "#...#..#    ", "#..# #..#   ", "#.#  #..#   ", "##    #..#  ", "#     #..#  ", "       #..# ", "        ##  ",
};

// one 640-pixel row of the desktop, unpacked to RGB565, with the pointer on top
static void unpackRow(const uint8_t * src, int y, uint16_t * o, int mode, int mx, int my)
{
  if (mode == 16) {
    for (int x = 0; x < SCREEN_W; x += 2, ++src) { o[x] = s_pal565[*src >> 4]; o[x + 1] = s_pal565[*src & 15]; }   // pixel 0 in the high half
  } else if (mode == 8) {
    for (int x = 0; x < SCREEN_W; x += 8, src += 3) {        // 8 pixels in 3 bytes, pixel 0 at bits 21-23
      uint32_t v = src[0] | src[1] << 8 | src[2] << 16;
      for (int p = 0; p < 8; ++p) o[x + p] = s_pal565[(v >> (21 - p * 3)) & 7];
    }
  } else if (mode == 4) {
    for (int x = 0; x < SCREEN_W; x += 4, ++src)            // pixel 0 in bits 7-6
      for (int p = 0; p < 4; ++p) o[x + p] = s_pal565[(*src >> (6 - p * 2)) & 3];
  } else {
    for (int x = 0; x < SCREEN_W; x += 8, ++src)            // pixel 0 in bit 7
      for (int p = 0; p < 8; ++p) o[x + p] = s_pal565[(*src >> (7 - p)) & 1];
  }
  int r = y - my;
  if (r >= 0 && r < 19 && mx > -12 && mx < SCREEN_W) {
    const char * a = ARROW[r];
    for (int i = 0; i < 12; ++i) {
      int x = mx + i;
      if (x < 0 || x >= SCREEN_W || a[i] == ' ') continue;
      o[x] = a[i] == '#' ? 0x0000 : 0xFFFF;
    }
  }
}

// Copies the desktop to the panel ~30 times a second: only the rows that changed (and the pointer's rows).
static inline uint16_t mix565(uint16_t a, uint16_t b, int w)    // w/256 of b
{
  if (a == b || w == 0) return a;
  int r = ((a >> 11) * (256 - w) + (b >> 11) * w) >> 8;
  int g = (((a >> 5) & 63) * (256 - w) + ((b >> 5) & 63) * w) >> 8;
  int bl = ((a & 31) * (256 - w) + (b & 31) * w) >> 8;
  return (uint16_t)(r << 11 | g << 5 | bl);
}

// Copies the desktop to the panel ~30 times a second: only the rows that changed (and the pointer's rows).
static void screenTask(void *)
{
  const int rowBytes = SCREEN_W / 2;                         // the biggest packed row (16 colours)
  uint8_t * shadow = (uint8_t *)heap_caps_calloc(SCREEN_H, rowBytes, MALLOC_CAP_SPIRAM);
  uint16_t * full = (uint16_t *)heap_caps_malloc((size_t)SCREEN_W * SCREEN_H * 2, MALLOC_CAP_SPIRAM);   // the desktop, unpacked
  uint16_t * out = (uint16_t *)heap_caps_malloc(800 * 2, MALLOC_CAP_INTERNAL);
  uint8_t * dirty = (uint8_t *)heap_caps_malloc(SCREEN_H, MALLOC_CAP_INTERNAL);
  if (!shadow || !full || !out || !dirty) { Serial.println("[Screen] no memory for the copy task"); vTaskDelete(nullptr); return; }
  // stretched: output pixel i comes from source i*0.8 (two neighbours and a weight)
  static uint16_t sx0[800]; static uint8_t sw[800];
  for (int i = 0; i < 800; ++i) { int f = i * 4 * 256 / 5; sx0[i] = f >> 8; sw[i] = f & 255; if (sx0[i] >= SCREEN_W - 1) { sx0[i] = SCREEN_W - 2; sw[i] = 255; } }
  uint32_t seenPal = 0;
  int lastMy = -100, lastMode = 0, lastFit = -1;
  uint32_t lastKbd = 0xFFFFFFFF, lastKbdDraw = 0xFFFFFFFF;
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(33));
    if (!s_scrOn || !s_palSet || s_calActive) continue;
    const int mode = s_mode, mx = s_mouseX, my = s_mouseY, fit = s_fit;
    const int bytes = mode == 16 ? SCREEN_W / 2 : mode == 8 ? SCREEN_W * 3 / 8 : mode == 4 ? SCREEN_W / 4 : SCREEN_W / 8;
    const uint32_t kg = s_kbdGen;
    bool all = seenPal != s_palGen || mode != lastMode || fit != lastFit || kg != lastKbd;
    const bool kbd = s_kbdOn;
    const int shift = kbd ? s_kbdShift : 0, limit = kbd ? KB_Y : LCD_H;   // (keyboard up: the desktop stops above it)
    if (fit != lastFit || kg != lastKbd) {                   // new layout: clear the border
      memset(s_fb, 0, LCD_W * LCD_H * 2);
      esp_cache_msync(s_fb, LCD_W * LCD_H * 2, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
    }
    if (all) lastKbdDraw = s_kbdDrawGen + kg - 1;            // (and the keys, or the keyboard button, again)
    seenPal = s_palGen; lastMode = mode; lastFit = fit; lastKbd = kg;
    const int ox = s_outX, oy0 = s_outY - shift;
    bool any = false;
    for (int y = 0; y < SCREEN_H; ++y) {
      dirty[y] = 0;
      const uint8_t * src = fabgl::VGAPalettedController::sgetScanline(y);
      if (!src) continue;
      uint8_t * sh = shadow + (size_t)y * rowBytes;
      bool ptr = (y >= my && y < my + 19) || (y >= lastMy && y < lastMy + 19);
      if (!all && !ptr && !memcmp(sh, src, bytes)) continue;
      memcpy(sh, src, bytes);
      unpackRow(src, y, full + (size_t)y * SCREEN_W, mode, mx, my);
      dirty[y] = 1; any = true;
    }
    lastMy = my;
    uint32_t dg = s_kbdDrawGen + kg;
    if (dg != lastKbdDraw) { lastKbdDraw = dg; if (kbd) kbdDraw(); kbdButtonDraw(); }
    if (!any) continue;
    if (fit == 0) {                                          // sharp: row for row
      for (int y = 0; y < SCREEN_H; ++y) if (dirty[y]) {
        if (oy0 + y < 0 || oy0 + y >= limit) continue;
        uint16_t * d = s_fb + (size_t)(oy0 + y) * LCD_W + ox;
        memcpy(d, full + (size_t)y * SCREEN_W, SCREEN_W * 2);
        esp_cache_msync(d, SCREEN_W * 2, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
      }
    } else {                                                 // stretched + smoothed: each output row blends 2 source rows
      for (int o = 0; o < 600; ++o) {
        int f = o * 4 * 256 / 5, y0 = f >> 8, wy = f & 255;
        int y1 = y0 + 1 < SCREEN_H ? y0 + 1 : y0;
        if (!dirty[y0] && !(wy && dirty[y1])) continue;
        if (oy0 + o < 0 || oy0 + o >= limit) continue;
        const uint16_t * a = full + (size_t)y0 * SCREEN_W, * b = full + (size_t)y1 * SCREEN_W;
        for (int i = 0; i < 800; ++i) {
          int x = sx0[i];
          uint16_t top = mix565(a[x], a[x + 1], sw[i]);
          out[i] = wy ? mix565(top, mix565(b[x], b[x + 1], sw[i]), wy) : top;
        }
        uint16_t * d = s_fb + (size_t)(oy0 + o) * LCD_W + ox;
        memcpy(d, out, 800 * 2);
        esp_cache_msync(d, 800 * 2, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
      }
    }
  }
}

int p4ScreenFit() { return s_fit; }
void p4SetScreenFit(int fit)
{
  fit = fit == 1 ? 1 : 0;
  fitGeometry(fit);
  s_fit = fit;
  prefPut("fit", fit);
}

// ---- the monitor hooks (core.h): the same calls the XIAO's VGA output answers
void vgaS3SetOn(bool on)
{
  if (on && !s_scrOk) {
    s_fit = prefInt("fit", 0) == 1 ? 1 : 0;
    fitGeometry(s_fit);
    s_scrOk = panelStart();
    Serial.printf("[Screen] 7-inch panel %s%s\n", s_scrOk ? "on, desktop " : "did not start", s_scrOk ? (s_fit ? "stretched to 800x600 (smoothed)" : "640x480 sharp, centred") : "");
    if (s_scrOk && !s_scrTask) xTaskCreatePinnedToCore(screenTask, "lcd", 6144, nullptr, 2, &s_scrTask, 0);
  }
  s_scrOn = on && s_scrOk;
  p4Backlight(prefInt("bl", 100));
}
bool vgaS3On() { return s_scrOn; }
void vgaS3Palette(const RGB888 * pal, int colors)
{
  for (int i = 0; i < 16; ++i) {
    RGB888 c = i < colors ? pal[i] : RGB888(0, 0, 0);
    s_pal565[i] = (uint16_t)((c.R & 0xF8) << 8 | (c.G & 0xFC) << 3 | c.B >> 3);
  }
  s_mode = colors;
  s_palGen = s_palGen + 1;
  s_palSet = true;
}
void vgaS3Mouse(int x, int y) { s_mouseX = x; s_mouseY = y; }

// ============================================================================================ touch (GT911)
static uint8_t s_gtAddr = 0;
static int s_gtW = LCD_W, s_gtH = LCD_H;

static bool gtRead(uint16_t reg, uint8_t * buf, int n)
{
  std::lock_guard<std::mutex> lk(s_i2cMx);
  Wire.beginTransmission(s_gtAddr);
  Wire.write(reg >> 8); Wire.write(reg & 0xFF);
  if (Wire.endTransmission() != 0) return false;
  if (Wire.requestFrom((int)s_gtAddr, n) != n) return false;
  for (int i = 0; i < n; ++i) buf[i] = Wire.read();
  return true;
}
static void gtWrite(uint16_t reg, uint8_t v)
{
  std::lock_guard<std::mutex> lk(s_i2cMx);
  Wire.beginTransmission(s_gtAddr);
  Wire.write(reg >> 8); Wire.write(reg & 0xFF); Wire.write(v);
  Wire.endTransmission();
}

// ---- touch setup (calibration): which way each axis runs, and the scale, from three taps on targets.
// Saved in NVS ("p4board": tcal, tsw, tx0, tx1, ty0, ty1); the boot menu and The Shelf read the same keys.
static const int CX0 = 120, CX1 = LCD_W - 120, CY0 = 110, CY1 = LCD_H - 110;   // where the targets sit
struct TouchCal { bool ok = false, swap = false; int x0 = 0, x1 = 1, y0 = 0, y1 = 1; };
static TouchCal s_cal;
static volatile bool s_calRequest = false;

static void calLoad()
{
  if (prefInt("tcal", 0) != 1) { s_cal.ok = false; return; }
  s_cal.swap = prefInt("tsw", 0); s_cal.x0 = prefInt("tx0", 0); s_cal.x1 = prefInt("tx1", 1);
  s_cal.y0 = prefInt("ty0", 0); s_cal.y1 = prefInt("ty1", 1);
  s_cal.ok = s_cal.x1 != s_cal.x0 && s_cal.y1 != s_cal.y0;
}

// GT911 raw point -> panel pixel (0..1023, 0..599)
static void touchMap(int rx, int ry, int & px, int & py)
{
  if (s_cal.ok) {
    int a = s_cal.swap ? ry : rx, b = s_cal.swap ? rx : ry;
    px = CX0 + (a - s_cal.x0) * (CX1 - CX0) / (s_cal.x1 - s_cal.x0);
    py = CY0 + (b - s_cal.y0) * (CY1 - CY0) / (s_cal.y1 - s_cal.y0);
  } else {                                                // not set up yet: the panel's usual way round
    px = LCD_W - 1 - rx * LCD_W / s_gtW;
    py = ry * LCD_H / s_gtH;
  }
  px = px < 0 ? 0 : px >= LCD_W ? LCD_W - 1 : px;
  py = py < 0 ? 0 : py >= LCD_H ? LCD_H - 1 : py;
}

// ---- drawing straight onto the panel (only while the setup runs)
// (the keyboard draws into a back buffer first - rows s_dstY0.. of the panel - so typing doesn't flicker)
static uint16_t * s_dst = nullptr;
static int s_dstY0 = 0, s_dstY1 = LCD_H;
static void fbRect(int x, int y, int w, int h, uint16_t c)
{
  uint16_t * fb = s_dst ? s_dst : s_fb;
  const int y0 = s_dst ? s_dstY0 : 0, y1 = s_dst ? s_dstY1 : LCD_H;
  for (int j = y < y0 ? y0 : y; j < y + h && j < y1; ++j) {
    uint16_t * row = fb + (size_t)(j - y0) * LCD_W;
    for (int i = x < 0 ? 0 : x; i < x + w && i < LCD_W; ++i) row[i] = c;
  }
}
static void fbText(int x, int y, const char * t, int sc, uint16_t c)
{
  const uint8_t * f = fabgl::FONT_8x14.data;
  for (; *t; ++t, x += 8 * sc)
    for (int r = 0; r < 14; ++r) {
      uint8_t bits = f[(uint8_t)*t * 14 + r];
      for (int b = 0; b < 8; ++b) if (bits & (0x80 >> b)) fbRect(x + b * sc, y + r * sc, sc, sc, c);
    }
}
static void fbTextC(int y, const char * t, int sc, uint16_t c) { fbText((LCD_W - (int)strlen(t) * 8 * sc) / 2, y, t, sc, c); }
static void fbTarget(int cx, int cy, uint16_t c)
{
  for (int r = 26; r >= 4; r -= 11) {                     // rings
    for (int a = 0; a < 360; a += 2) {
      float t = a * (float)M_PI / 180;
      fbRect(cx + (int)(r * cosf(t)) - 1, cy + (int)(r * sinf(t)) - 1, 3, 3, c);
    }
  }
  fbRect(cx - 40, cy - 1, 81, 3, c); fbRect(cx - 1, cy - 40, 3, 81, c);
}
static void fbShow() { esp_cache_msync(s_fb, LCD_W * LCD_H * 2, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED); }

// one raw read: true while a finger is down, with its raw position
static bool touchRaw(int & rx, int & ry, int & n)
{
  uint8_t b[6];
  n = -1;
  if (!gtRead(0x814E, b, sizeof(b)) || !(b[0] & 0x80)) return false;
  n = b[0] & 0x0F;
  gtWrite(0x814E, 0);
  if (n > 0) { rx = b[2] | b[3] << 8; ry = b[4] | b[5] << 8; }
  return n > 0;
}

// waits for a tap (down then up) and returns its average raw position; false after timeoutMs with no tap
static bool waitTap(int & rx, int & ry, uint32_t timeoutMs)
{
  uint32_t t0 = millis();
  long sx = 0, sy = 0; int cnt = 0; bool down = false;
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(15));
    int x, y, n;
    bool d = touchRaw(x, y, n);
    if (n < 0) { if (!down && millis() - t0 > timeoutMs) return false; continue; }   // no new report
    if (d) { down = true; if (cnt < 40) { sx += x; sy += y; ++cnt; } }
    else if (down) { if (cnt) { rx = sx / cnt; ry = sy / cnt; return true; } down = false; }
  }
}

static void touchCalibrate(bool firstTime)
{
  s_calActive = true;
  vTaskDelay(pdMS_TO_TICKS(60));                          // (let the desktop copy finish its pass)
  const uint16_t BG = 0x0861, FG = 0xFFFF, HI = 0xFEA0, DIM = 0x8C71;
  for (int tries = 0; tries < 3; ++tries) {
    fbRect(0, 0, LCD_W, LCD_H, BG);
    fbTextC(200, "Touch setup", 4, FG);
    fbTextC(270, "Tap the middle of each target as it appears", 2, DIM);
    if (tries) fbTextC(310, "That didn't line up - once more", 2, HI);
    fbShow();
    const int tx[3] = { CX0, CX1, CX0 }, ty[3] = { CY0, CY0, CY1 };
    int rx[3], ry[3];
    bool ok = true;
    for (int i = 0; i < 3 && ok; ++i) {
      fbTarget(tx[i], ty[i], HI); fbShow();
      ok = waitTap(rx[i], ry[i], firstTime && i == 0 ? 30000 : 60000);
      fbTarget(tx[i], ty[i], BG); fbRect(tx[i] - 8, ty[i] - 8, 17, 17, DIM); fbShow();
      Serial.printf("[Touch] target %d (%d,%d): raw %d,%d\n", i + 1, tx[i], ty[i], ok ? rx[i] : -1, ok ? ry[i] : -1);
    }
    if (!ok) break;                                        // nobody tapping: keep the old setting
    // moving right on the panel changed raw y more than raw x: the axes are swapped
    int dx1 = rx[1] - rx[0], dy1 = ry[1] - ry[0];
    bool sw = abs(dy1) > abs(dx1);
    TouchCal c;
    c.swap = sw;
    c.x0 = sw ? ry[0] : rx[0]; c.x1 = sw ? ry[1] : rx[1];
    c.y0 = sw ? rx[0] : ry[0]; c.y1 = sw ? rx[2] : ry[2];
    if (abs(c.x1 - c.x0) < 100 || abs(c.y1 - c.y0) < 60) continue;   // taps too close together: again
    c.ok = true;
    s_cal = c;
    prefPut("tcal", 1); prefPut("tsw", c.swap); prefPut("tx0", c.x0); prefPut("tx1", c.x1); prefPut("ty0", c.y0); prefPut("ty1", c.y1);
    Serial.printf("[Touch] set up: %s, x %d..%d, y %d..%d\n", c.swap ? "axes swapped" : "axes straight", c.x0, c.x1, c.y0, c.y1);
    fbRect(0, 0, LCD_W, LCD_H, BG);
    fbTextC(250, "Touch is set up", 4, FG);
    fbShow();
    vTaskDelay(pdMS_TO_TICKS(1000));
    break;
  }
  if (firstTime && !s_cal.ok) prefPut("tcal", 2);         // (skipped: don't ask again at every start; the icon still can)
  fbRect(0, 0, LCD_W, LCD_H, 0); fbShow();
  s_palGen = s_palGen + 1;                                // the desktop copy redraws everything
  s_calActive = false;
}

void p4TouchCalibrate() { s_calRequest = true; }

// ============================================================================================ on-screen keyboard
// Comes up by itself when a text box gets the focus from a touch (not with a USB keyboard plugged in), or with
// the keyboard button at the top right of the panel (it shows and hides it); "Hide" on the keyboard puts it away too. Keys go in as USB keyboard usages.
enum { K_CHAR = 0, K_BKSP, K_ENTER, K_SHIFT, K_PAGE, K_TAB, K_LEFT, K_RIGHT, K_UP, K_DOWN, K_ESC, K_HIDE, K_SPACE, K_DEL };
struct KbKey { const char * lab; char ch; uint8_t kind; float w; };
static const KbKey KB0[5][12] = {
  { {"1",'1'},{"2",'2'},{"3",'3'},{"4",'4'},{"5",'5'},{"6",'6'},{"7",'7'},{"8",'8'},{"9",'9'},{"0",'0'},{"Bksp",0,K_BKSP,1.6f},{nullptr} },
  { {"q",'q'},{"w",'w'},{"e",'e'},{"r",'r'},{"t",'t'},{"y",'y'},{"u",'u'},{"i",'i'},{"o",'o'},{"p",'p'},{"-",'-'},{nullptr} },
  { {"a",'a'},{"s",'s'},{"d",'d'},{"f",'f'},{"g",'g'},{"h",'h'},{"j",'j'},{"k",'k'},{"l",'l'},{"Enter",0,K_ENTER,1.8f},{nullptr} },
  { {"Shift",0,K_SHIFT,1.6f},{"z",'z'},{"x",'x'},{"c",'c'},{"v",'v'},{"b",'b'},{"n",'n'},{"m",'m'},{",",','},{".",'.'},{"/",'/'},{nullptr} },
  { {"&123",0,K_PAGE,1.4f},{"Tab",0,K_TAB,1.2f},{"@",'@'},{" ",0,K_SPACE,4.2f},{"<",0,K_LEFT},{">",0,K_RIGHT},{"Hide",0,K_HIDE,1.4f},{nullptr} } };
static const KbKey KB1[5][12] = {
  { {"!",'!'},{"@",'@'},{"#",'#'},{"$",'$'},{"%",'%'},{"^",'^'},{"&",'&'},{"*",'*'},{"(",'('},{")",')'},{"Bksp",0,K_BKSP,1.6f},{nullptr} },
  { {"-",'-'},{"_",'_'},{"=",'='},{"+",'+'},{"[",'['},{"]",']'},{"{",'{'},{"}",'}'},{"\\",'\\'},{"|",'|'},{"Del",0,K_DEL},{nullptr} },
  { {";",';'},{":",':'},{"'",'\''},{"\"",'"'},{"`",'`'},{"~",'~'},{"<",'<'},{">",'>'},{"?",'?'},{"Enter",0,K_ENTER,1.8f},{nullptr} },
  { {"Esc",0,K_ESC,1.6f},{"Up",0,K_UP,1.2f},{"Down",0,K_DOWN,1.2f},{",",','},{".",'.'},{"/",'/'},{"0",'0'},{"1",'1'},{"2",'2'},{"3",'3'},{nullptr} },
  { {"abc",0,K_PAGE,1.4f},{"Tab",0,K_TAB,1.2f},{"@",'@'},{" ",0,K_SPACE,4.2f},{"<",0,K_LEFT},{">",0,K_RIGHT},{"Hide",0,K_HIDE,1.4f},{nullptr} } };
struct KbRect { int x, y, w, h; const KbKey * k; };
static KbRect s_kbRects[60];
static int s_kbCount = 0;
static void kbdLayout()
{
  const KbKey (*L)[12] = s_kbdPage ? KB1 : KB0;
  s_kbCount = 0;
  const int rowH = 50, gap = 4;
  for (int r = 0; r < 5; ++r) {
    float tot = 0;
    int n = 0;
    for (; n < 12 && L[r][n].lab; ++n) tot += L[r][n].w > 0 ? L[r][n].w : 1.0f;
    float unit = (LCD_W - 8 - gap * (n - 1)) / tot, x = 4;
    for (int i = 0; i < n; ++i) {
      float w = (L[r][i].w > 0 ? L[r][i].w : 1.0f) * unit;
      s_kbRects[s_kbCount++] = { (int)x, KB_Y + 6 + r * (rowH + 2), (int)w, rowH, &L[r][i] };
      x += w + gap;
    }
  }
}
static const uint16_t KB_BG = 0x18E3, KB_FACE = 0x4A69, KB_DARK = 0x3186, KB_HOT = 0x9CF3, KB_INK = 0xFFFF, KB_ACC = 0x2C7F;
static void kbdDraw()
{
  kbdLayout();
  static uint16_t * back = (uint16_t *)heap_caps_malloc((size_t)LCD_W * KB_H * 2, MALLOC_CAP_SPIRAM);
  if (back) { s_dst = back; s_dstY0 = KB_Y; s_dstY1 = LCD_H; }
  fbRect(0, KB_Y, LCD_W, KB_H, KB_BG);
  for (int i = 0; i < s_kbCount; ++i) {
    const KbRect & r = s_kbRects[i];
    bool special = r.k->kind != K_CHAR && r.k->kind != K_SPACE;
    uint16_t face = i == s_kbdDown ? KB_HOT : (r.k->kind == K_SHIFT && s_kbdShiftKey) ? KB_ACC : special ? KB_DARK : KB_FACE;
    fbRect(r.x, r.y, r.w, r.h, face);
    char lab[8];
    snprintf(lab, sizeof(lab), "%s", r.k->lab);
    if (r.k->kind == K_CHAR && s_kbdShiftKey && lab[0] >= 'a' && lab[0] <= 'z' && !lab[1]) lab[0] -= 32;
    int sc = strlen(lab) <= 2 ? 2 : 2;
    int tw = (int)strlen(lab) * 8 * sc;
    if (tw > r.w - 6) sc = 1, tw = (int)strlen(lab) * 8;
    fbText(r.x + (r.w - tw) / 2, r.y + (r.h - 14 * sc) / 2, lab, sc, KB_INK);
  }
  if (back) { s_dst = nullptr; memcpy(s_fb + (size_t)KB_Y * LCD_W, back, (size_t)LCD_W * KB_H * 2); }   // all at once
  esp_cache_msync(s_fb + (size_t)KB_Y * LCD_W, (size_t)KB_H * LCD_W * 2, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
}
// the keyboard button: always there, top right in the border beside the desktop; shows or hides the keyboard
static const int KBTN_X = LCD_W - 100, KBTN_Y = 6, KBTN_W = 94, KBTN_H = 70;
static volatile bool s_kbtnDown = false;
static void kbdButtonDraw()
{
  const uint16_t face = s_kbtnDown ? KB_HOT : s_kbdOn ? KB_ACC : KB_DARK;
  fbRect(KBTN_X, KBTN_Y, KBTN_W, KBTN_H, face);
  const int gx = KBTN_X + 17, gy = KBTN_Y + 10;            // a little keyboard: 60 x 30, three rows of keys
  fbRect(gx, gy, 60, 30, KB_INK);
  fbRect(gx + 2, gy + 2, 56, 26, face);
  for (int row = 0; row < 2; ++row)
    for (int k = 0; k < 7; ++k) fbRect(gx + 5 + k * 7 + row * 3, gy + 5 + row * 7, 5, 5, KB_INK);
  fbRect(gx + 14, gy + 19, 32, 5, KB_INK);                 // (the space bar)
  const char * lab = s_kbdOn ? "Hide" : "Keys";
  fbText(KBTN_X + (KBTN_W - 32) / 2, KBTN_Y + 48, lab, 1, KB_INK);
  for (int j = KBTN_Y; j < KBTN_Y + KBTN_H; ++j)
    esp_cache_msync(s_fb + (size_t)j * LCD_W + KBTN_X, KBTN_W * 2, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
}
static void kbdShow(bool on, bool automatic)
{
  if (on == s_kbdOn) return;
  s_kbdOn = on; s_kbdAuto = automatic && on;
  if (!on) { s_kbdShift = 0; s_kbdPage = 0; s_kbdShiftKey = false; }
  s_kbdDown = -1;
  s_kbdGen = s_kbdGen + 1;
}
// a printable character -> its USB usage (and whether it needs Shift)
static bool charUsage(char c, uint8_t & u, bool & sh)
{
  sh = false;
  if (c >= 'a' && c <= 'z') { u = 0x04 + c - 'a'; return true; }
  if (c >= 'A' && c <= 'Z') { u = 0x04 + c - 'A'; sh = true; return true; }
  if (c >= '1' && c <= '9') { u = 0x1E + c - '1'; return true; }
  if (c == '0') { u = 0x27; return true; }
  static const char * plain = "-=[]\\;'`,./", * shifted = "_+{}|:\"~<>?";
  static const uint8_t pu[] = { 0x2D, 0x2E, 0x2F, 0x30, 0x31, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38 };
  for (int i = 0; plain[i]; ++i) { if (c == plain[i]) { u = pu[i]; return true; } if (c == shifted[i]) { u = pu[i]; sh = true; return true; } }
  static const char * top = "!@#$%^&*()";
  for (int i = 0; top[i]; ++i) if (c == top[i]) { u = 0x1E + i; sh = true; return true; }
  if (c == ' ') { u = 0x2C; return true; }
  return false;
}
static void kbdTap(uint8_t u, bool shift)
{
  uint8_t m = shift ? 0x02 : 0;
  inputWebKey(u, m, true);
  inputWebKey(u, m, false);
  if (m) inputWebKey(0, 0, false);
}
static void kbdPress(const KbKey & k)
{
  switch (k.kind) {
    case K_CHAR: {
      uint8_t u; bool sh;
      char c = k.ch;
      if (s_kbdShiftKey && c >= 'a' && c <= 'z') c -= 32;
      if (charUsage(c, u, sh)) kbdTap(u, sh);
      if (s_kbdShiftKey) { s_kbdShiftKey = false; }
      break;
    }
    case K_SPACE: kbdTap(0x2C, false); break;
    case K_BKSP:  kbdTap(0x2A, false); break;
    case K_DEL:   kbdTap(0x4C, false); break;
    case K_ENTER: kbdTap(0x28, false); break;
    case K_TAB:   kbdTap(0x2B, false); break;
    case K_ESC:   kbdTap(0x29, false); break;
    case K_LEFT:  kbdTap(0x50, false); break;
    case K_RIGHT: kbdTap(0x4F, false); break;
    case K_UP:    kbdTap(0x52, false); break;
    case K_DOWN:  kbdTap(0x51, false); break;
    case K_SHIFT: s_kbdShiftKey = !s_kbdShiftKey; break;
    case K_PAGE:  s_kbdPage = !s_kbdPage; break;
    case K_HIDE:  kbdShow(false, false); return;
  }
}
// The desktop says which window has the focus (every 100 ms): a text box newly focused by a touch brings the
// keyboard up, and the desktop moves up enough to keep that box in sight.
static uintptr_t s_focusId = 0;
void p4KbdFocus(uintptr_t id, bool text, int y1, int y2)
{
  if (!s_scrOk || !s_gtAddr) return;
  if (id != s_focusId) {
    s_focusId = id;
    if (text && millis() - s_lastTouchMs < 2000 && p4UsbKeyboards() == 0) kbdShow(true, true);
    else if (!text && s_kbdOn && s_kbdAuto) kbdShow(false, false);
  }
  if (s_kbdOn && text) {
    int bottom = y2 - y1 > 120 ? y1 + 120 : y2;           // (a big editor: its top part)
    int pb = s_outY + bottom * s_outH / SCREEN_H, pt = s_outY + y1 * s_outH / SCREEN_H;
    int sh = pb + 10 - KB_Y;
    if (sh > pt - 4) sh = pt - 4;
    if (sh < 0) sh = 0;
    sh = (sh + 15) / 16 * 16;                              // (steps, so typing doesn't nudge it)
    if (sh != s_kbdShift) { s_kbdShift = sh; s_kbdGen = s_kbdGen + 1; }
  }
}
bool p4KbdShowing() { return s_kbdOn; }

static void touchTask(void *)
{
  uint8_t lastBtn = 0;
  int lastX = -1, lastY = -1;
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(15));
    if (s_calRequest && s_scrOk && s_scrOn && s_palSet) {
      bool first = prefInt("tcal", 0) == 0;
      s_calRequest = false;
      touchCalibrate(first);
      lastBtn = 0; lastX = lastY = -1;
      continue;
    }
    uint8_t b[1 + 16];
    if (!gtRead(0x814E, b, sizeof(b))) continue;
    if (!(b[0] & 0x80)) continue;                         // nothing new
    int n = b[0] & 0x0F;
    gtWrite(0x814E, 0);
    uint8_t btn = n == 0 ? 0 : n >= 2 ? 2 : 1;            // two fingers: right button
    int x = lastX, y = lastY;
    static int kbFinger = 0;                              // 1: on a keyboard key, 2: on the "Keys" button
    if (n > 0) {
      int tx, ty;
      touchMap(b[2] | b[3] << 8, b[4] | b[5] << 8, tx, ty);   // first point (after its track id)
      s_lastTouchMs = millis();
      if (lastBtn == 0 && kbFinger == 0) {                // a new touch: the keyboard, the button, or the desktop
        if (tx >= KBTN_X && tx < KBTN_X + KBTN_W && ty >= KBTN_Y && ty < KBTN_Y + KBTN_H) {
          kbFinger = 2; s_kbtnDown = true; s_kbdDrawGen = s_kbdDrawGen + 1;
        } else if (s_kbdOn && ty >= KB_Y) {
          kbFinger = 1;
          for (int i = 0; i < s_kbCount; ++i) {
            const KbRect & r = s_kbRects[i];
            if (tx >= r.x - 2 && tx < r.x + r.w + 2 && ty >= r.y - 1 && ty < r.y + r.h + 2) {
              s_kbdDown = i; s_kbdDrawGen = s_kbdDrawGen + 1;
              kbdPress(*r.k);
              s_kbdDrawGen = s_kbdDrawGen + 1;
              break;
            }
          }
        }
      }
      if (kbFinger) continue;
      x = (tx - s_outX) * SCREEN_W / s_outW;
      y = (ty - s_outY + (s_kbdOn ? s_kbdShift : 0)) * SCREEN_H / s_outH;
      x = x < 0 ? 0 : x >= SCREEN_W ? SCREEN_W - 1 : x;
      y = y < 0 ? 0 : y >= SCREEN_H ? SCREEN_H - 1 : y;
    }
    if (n == 0 && kbFinger) {                             // the finger came off the keyboard / the button
      if (kbFinger == 2) { s_kbtnDown = false; kbdShow(!s_kbdOn, false); s_kbdDrawGen = s_kbdDrawGen + 1; }
      kbFinger = 0;
      if (s_kbdDown >= 0) { s_kbdDown = -1; s_kbdDrawGen = s_kbdDrawGen + 1; }
      continue;
    }
    if (x < 0) continue;
    if (btn != lastBtn || x != lastX || y != lastY) {
      // a new touch: move there first (button up), then press, so the click lands where the finger is
      if (lastBtn == 0 && btn) inputWebMouse(x, y, 0, 0);
      inputWebMouse(x, y, 0, btn ? btn : 0);
      lastBtn = btn; lastX = x; lastY = y;
    }
  }
}

static bool touchBegin()
{
  // the GT911 needs ~200 ms after power-up before it answers (nothing drives its reset pin on this board): keep asking
  // for up to a second at both of its addresses
  for (int attempt = 0; attempt < 10; ++attempt) {
  if (attempt) delay(100); else if (millis() < 300) delay(300 - millis());
  for (uint8_t a : { (uint8_t)0x5D, (uint8_t)0x14 }) {
    s_gtAddr = a;
    uint8_t id[4] = { 0 };
    if (gtRead(0x8140, id, 4) && id[0] >= '0' && id[0] <= '9') {
      uint8_t r[4];
      if (gtRead(0x8048, r, 4)) {
        int w = r[0] | r[1] << 8, h = r[2] | r[3] << 8;
        if (w >= 100 && w <= 4096 && h >= 100 && h <= 4096) { s_gtW = w; s_gtH = h; }
      }
      Serial.printf("[Touch] GT%c%c%c%c at 0x%02X, %dx%d\n", id[0], id[1], id[2], id[3] ? id[3] : ' ', a, s_gtW, s_gtH);
      calLoad();
      if (prefInt("tcal", 0) == 0) s_calRequest = true;   // first start: the touch setup comes up on the screen
      xTaskCreatePinnedToCore(touchTask, "touch", 4096, nullptr, 3, nullptr, 0);
      return true;
    }
  }
  }
  s_gtAddr = 0;
  Serial.println("[Touch] no GT911 found");
  return false;
}
bool p4TouchOk() { return s_gtAddr != 0; }

// ============================================================================================ USB keyboard + mouse
// The USB host library with a small HID "boot protocol" driver: every keyboard and mouse speaks it.
struct HidIf { uint8_t num = 0, ep = 0, proto = 0; uint16_t mps = 8; usb_transfer_t * xfer = nullptr; volatile bool busy = false; uint8_t prev[8] = {0}; };
struct HidDev { usb_device_handle_t dev = nullptr; uint8_t addr = 0; HidIf ifs[3]; int n = 0; volatile bool gone = false; };
static usb_host_client_handle_t s_client = nullptr;
static std::vector<HidDev *> s_devs;
static std::vector<uint8_t> s_newAddrs;
static volatile int s_kbds = 0, s_mice = 0;

int p4UsbKeyboards() { return s_kbds; }
int p4UsbMice() { return s_mice; }

static void recount()
{
  int k = 0, m = 0;
  for (auto d : s_devs) if (!d->gone) for (int i = 0; i < d->n; ++i) { if (d->ifs[i].proto == 1) ++k; else ++m; }
  s_kbds = k; s_mice = m;
}

static void keyReport(HidIf & f, const uint8_t * r, int len)
{
  if (len < 8) return;
  uint8_t mods = r[0];
  for (int i = 2; i < 8; ++i) {                            // keys let go
    uint8_t u = f.prev[i];
    if (u < 4) continue;
    bool still = false;
    for (int j = 2; j < 8; ++j) if (r[j] == u) still = true;
    if (!still) inputWebKey(u, mods, false);
  }
  if (mods != f.prev[0]) inputWebKey(0, mods, false);      // Shift / Ctrl / Alt changed
  for (int i = 2; i < 8; ++i) {                            // keys pressed
    uint8_t u = r[i];
    if (u < 4) continue;                                   // (1 = too many keys at once)
    bool was = false;
    for (int j = 2; j < 8; ++j) if (f.prev[j] == u) was = true;
    if (!was) inputWebKey(u, mods, true);
  }
  memcpy(f.prev, r, 8);
}

static void mouseReport(const uint8_t * r, int len)
{
  if (len < 3) return;
  int wheel = len >= 4 ? (int8_t)r[3] : 0;
  inputRelMouse((int8_t)r[1], (int8_t)r[2], wheel, r[0] & 7);
}

static void intrDone(usb_transfer_t * t)
{
  HidDev * d = (HidDev *)t->context;
  HidIf * f = nullptr;
  for (int i = 0; i < d->n; ++i) if (d->ifs[i].xfer == t) f = &d->ifs[i];
  if (!f) return;
  if (t->status == USB_TRANSFER_STATUS_COMPLETED && !d->gone) {
    if (f->proto == 1) keyReport(*f, t->data_buffer, t->actual_num_bytes);
    else mouseReport(t->data_buffer, t->actual_num_bytes);
  }
  if (!d->gone && (t->status == USB_TRANSFER_STATUS_COMPLETED || t->status == USB_TRANSFER_STATUS_TIMED_OUT)) {
    if (usb_host_transfer_submit(t) == ESP_OK) return;
  }
  f->busy = false;
}

static volatile bool s_ctrlDone = false;
static void ctrlDone(usb_transfer_t *) { s_ctrlDone = true; }

// a class request to an interface, waiting for it (runs in the USB task, not inside a callback)
static void hidRequest(usb_device_handle_t dev, uint8_t req, uint16_t value, uint16_t intf)
{
  usb_transfer_t * t = nullptr;
  if (usb_host_transfer_alloc(64, 0, &t) != ESP_OK) return;
  usb_setup_packet_t * s = (usb_setup_packet_t *)t->data_buffer;
  s->bmRequestType = 0x21;              // host to device, class, interface
  s->bRequest = req;
  s->wValue = value;
  s->wIndex = intf;
  s->wLength = 0;
  t->num_bytes = sizeof(usb_setup_packet_t);
  t->device_handle = dev;
  t->bEndpointAddress = 0;
  t->callback = ctrlDone;
  t->context = nullptr;
  s_ctrlDone = false;
  if (usb_host_transfer_submit_control(s_client, t) == ESP_OK) {
    for (int i = 0; i < 50 && !s_ctrlDone; ++i) usb_host_client_handle_events(s_client, pdMS_TO_TICKS(10));
  }
  if (s_ctrlDone) usb_host_transfer_free(t);              // (not finished: leak 64 bytes rather than free it in flight)
}

static void openDevice(uint8_t addr)
{
  HidDev * d = new HidDev();
  d->addr = addr;
  if (usb_host_device_open(s_client, addr, &d->dev) != ESP_OK) { delete d; return; }
  const usb_config_desc_t * cfg = nullptr;
  if (usb_host_get_active_config_descriptor(d->dev, &cfg) != ESP_OK || !cfg) { usb_host_device_close(s_client, d->dev); delete d; return; }
  // walk the descriptors: boot keyboards (protocol 1) and boot mice (protocol 2) with an interrupt IN endpoint
  const uint8_t * p = (const uint8_t *)cfg;
  int total = cfg->wTotalLength, off = 0;
  int curNum = -1, curAlt = 0, curProto = 0; bool curBoot = false;
  while (off + 2 <= total && d->n < 3) {
    int len = p[off], type = p[off + 1];
    if (len < 2) break;
    if (type == USB_B_DESCRIPTOR_TYPE_INTERFACE && len >= 9) {
      curNum = p[off + 2]; curAlt = p[off + 3];
      curBoot = p[off + 5] == 3 && p[off + 6] == 1 && (p[off + 7] == 1 || p[off + 7] == 2) && curAlt == 0;
      curProto = p[off + 7];
    } else if (type == USB_B_DESCRIPTOR_TYPE_ENDPOINT && len >= 7 && curBoot) {
      uint8_t ep = p[off + 2], attr = p[off + 3];
      uint16_t mps = p[off + 4] | p[off + 5] << 8;
      if ((ep & 0x80) && (attr & 3) == 3) {
        HidIf & f = d->ifs[d->n++];
        f.num = curNum; f.ep = ep; f.proto = curProto; f.mps = (mps & 0x7FF) ? (mps & 0x7FF) : 8;
        curBoot = false;                                   // one endpoint per interface
      }
    }
    off += len;
  }
  if (!d->n) { usb_host_device_close(s_client, d->dev); delete d; return; }
  for (int i = 0; i < d->n; ++i) {
    HidIf & f = d->ifs[i];
    if (usb_host_interface_claim(s_client, d->dev, f.num, 0) != ESP_OK) { f.proto = 0; continue; }
    hidRequest(d->dev, 0x0B, 0, f.num);                   // SET_PROTOCOL: boot
    if (f.proto == 1) hidRequest(d->dev, 0x0A, 0, f.num); // SET_IDLE: only report changes
    if (usb_host_transfer_alloc(f.mps < 8 ? 8 : f.mps, 0, &f.xfer) != ESP_OK) continue;
    f.xfer->device_handle = d->dev;
    f.xfer->bEndpointAddress = f.ep;
    f.xfer->callback = intrDone;
    f.xfer->context = d;
    f.xfer->num_bytes = f.mps;
    f.busy = usb_host_transfer_submit(f.xfer) == ESP_OK;
  }
  s_devs.push_back(d);
  recount();
  Serial.printf("[USB] device %d: %d keyboard / mouse interface(s)\n", addr, d->n);
}

static void clientEvent(const usb_host_client_event_msg_t * m, void *)
{
  if (m->event == USB_HOST_CLIENT_EVENT_NEW_DEV) s_newAddrs.push_back(m->new_dev.address);
  else if (m->event == USB_HOST_CLIENT_EVENT_DEV_GONE) {
    for (auto d : s_devs) if (d->dev == m->dev_gone.dev_hdl && !d->gone) {
      d->gone = true;
      for (int i = 0; i < d->n; ++i) if (d->ifs[i].xfer) { usb_host_endpoint_halt(d->dev, d->ifs[i].ep); usb_host_endpoint_flush(d->dev, d->ifs[i].ep); }
    }
    recount();
  }
}

static void usbLibTask(void *)
{
  for (;;) {
    uint32_t flags = 0;
    usb_host_lib_handle_events(portMAX_DELAY, &flags);
  }
}

static void usbClientTask(void *)
{
  usb_host_client_config_t cc = {};
  cc.is_synchronous = false;
  cc.max_num_event_msg = 8;
  cc.async.client_event_callback = clientEvent;
  cc.async.callback_arg = nullptr;
  if (usb_host_client_register(&cc, &s_client) != ESP_OK) { Serial.println("[USB] client failed"); vTaskDelete(nullptr); return; }
  for (;;) {
    usb_host_client_handle_events(s_client, pdMS_TO_TICKS(50));
    while (!s_newAddrs.empty()) { uint8_t a = s_newAddrs.front(); s_newAddrs.erase(s_newAddrs.begin()); openDevice(a); }
    // devices unplugged: once their transfers have stopped, give everything back
    for (size_t i = 0; i < s_devs.size(); ++i) {
      HidDev * d = s_devs[i];
      if (!d->gone) continue;
      bool busy = false;
      for (int k = 0; k < d->n; ++k) if (d->ifs[k].busy) busy = true;
      if (busy) continue;
      for (int k = 0; k < d->n; ++k) {
        if (d->ifs[k].xfer) usb_host_transfer_free(d->ifs[k].xfer);
        if (d->ifs[k].proto) usb_host_interface_release(s_client, d->dev, d->ifs[k].num);
      }
      usb_host_device_close(s_client, d->dev);
      Serial.printf("[USB] device %d unplugged\n", d->addr);
      delete d;
      s_devs.erase(s_devs.begin() + i);
      --i;
      recount();
    }
  }
}

static void usbBegin()
{
  usb_host_config_t hc = {};
  hc.skip_phy_setup = false;
  hc.intr_flags = ESP_INTR_FLAG_LEVEL1;
  hc.peripheral_map = 0;                                   // the high-speed port (the USB-A sockets)
  esp_err_t e = usb_host_install(&hc);
  if (e != ESP_OK) { Serial.printf("[USB] host didn't start (%s)\n", esp_err_to_name(e)); return; }
  xTaskCreatePinnedToCore(usbLibTask, "usbhost", 4096, nullptr, 5, nullptr, 0);
  xTaskCreatePinnedToCore(usbClientTask, "usbhid", 5120, nullptr, 4, nullptr, 0);
  Serial.println("[USB] host on: keyboards and mice on the USB-A ports");
}

// ============================================================================================ speaker + MIDI
static const int SR = 22050;
static const int PIN_AMP = 53, PIN_MCLK = 13, PIN_BCLK = 12, PIN_LRCK = 10, PIN_DOUT = 9;
static I2SClass s_i2s;
static es8311_handle_t s_codec = nullptr;
static bool s_audioOk = false;
static int s_volume = 70;
static std::string s_audioErr = "not started";

struct MEv { uint32_t at; uint8_t kind, ch, a, b; };     // kind 0 note off, 1 note on, 2 program, 3 controller
struct Song { std::vector<MEv, std::allocator<MEv>> ev; uint32_t lenSamples = 0; std::string title; };

static std::mutex s_songMx;
static Song * s_song = nullptr, * s_next = nullptr;
static volatile bool s_stopReq = false, s_playing = false;
static volatile uint32_t s_posSamples = 0, s_lenSamples = 0;
static std::string s_title;

static uint32_t rdVar(const uint8_t * d, size_t len, size_t & i)
{
  uint32_t v = 0;
  for (int k = 0; k < 4 && i < len; ++k) { uint8_t c = d[i++]; v = v << 7 | (c & 0x7F); if (!(c & 0x80)) break; }
  return v;
}
static uint32_t be32(const uint8_t * p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

// Standard MIDI file (format 0 or 1) -> one list of events in samples
static Song * parseMidi(const uint8_t * d, size_t len, std::string & err)
{
  if (len < 14 || memcmp(d, "MThd", 4)) { err = "not a MIDI file"; return nullptr; }
  uint32_t hl = be32(d + 4);
  int ntr = d[10] << 8 | d[11];
  int div = d[12] << 8 | d[13];
  if (div & 0x8000 || div == 0) div = 480;                 // (SMPTE timing: rare; treat as 480 per beat)
  struct TEv { uint32_t tick; uint32_t seq; uint8_t kind, ch, a, b; uint32_t tempo; };
  std::vector<TEv> all;
  size_t pos = 8 + hl;
  uint32_t seq = 0;
  for (int t = 0; t < ntr && pos + 8 <= len; ++t) {
    if (memcmp(d + pos, "MTrk", 4)) break;
    size_t tl = be32(d + pos + 4), i = pos + 8, end = pos + 8 + tl;
    if (end > len) end = len;
    uint32_t tick = 0; uint8_t run = 0;
    while (i < end) {
      tick += rdVar(d, end, i);
      if (i >= end) break;
      uint8_t st = d[i];
      if (st & 0x80) ++i; else st = run;
      if (st == 0xFF) {                                    // meta
        if (i >= end) break;
        uint8_t type = d[i++];
        uint32_t ml = rdVar(d, end, i);
        if (type == 0x51 && ml >= 3 && i + 3 <= end) all.push_back({ tick, seq++, 9, 0, 0, 0, (uint32_t)d[i] << 16 | d[i + 1] << 8 | d[i + 2] });
        if (type == 0x2F) { i = end; break; }
        i += ml;
        continue;
      }
      if (st == 0xF0 || st == 0xF7) { uint32_t sl = rdVar(d, end, i); i += sl; continue; }
      if (st < 0x80) break;                                // broken: no running status to use
      run = st;
      uint8_t hi = st & 0xF0, ch = st & 0x0F;
      int nd = (hi == 0xC0 || hi == 0xD0) ? 1 : 2;
      if (i + nd > end) break;
      uint8_t a = d[i], b = nd == 2 ? d[i + 1] : 0;
      i += nd;
      if (hi == 0x90 && b > 0) all.push_back({ tick, seq++, 1, ch, a, b, 0 });
      else if (hi == 0x80 || (hi == 0x90 && b == 0)) all.push_back({ tick, seq++, 0, ch, a, 0, 0 });
      else if (hi == 0xC0) all.push_back({ tick, seq++, 2, ch, a, 0, 0 });
      else if (hi == 0xB0) all.push_back({ tick, seq++, 3, ch, a, b, 0 });
    }
    pos = pos + 8 + tl;
  }
  if (all.empty()) { err = "no notes in it"; return nullptr; }
  std::stable_sort(all.begin(), all.end(), [](const TEv & x, const TEv & y) { return x.tick != y.tick ? x.tick < y.tick : (x.kind == 9) > (y.kind == 9); });
  Song * s = new Song();
  double us = 0, usPerTick = 500000.0 / div;
  uint32_t lastTick = 0;
  s->ev.reserve(all.size());
  for (auto & e : all) {
    us += (double)(e.tick - lastTick) * usPerTick;
    lastTick = e.tick;
    if (e.kind == 9) { usPerTick = (double)e.tempo / div; continue; }
    s->ev.push_back({ (uint32_t)(us * SR / 1000000.0), e.kind, e.ch, e.a, e.b });
  }
  s->lenSamples = (s->ev.empty() ? 0 : s->ev.back().at) + SR;   // + a second for the last notes to ring out
  return s;
}

// ---- the synthesiser: 24 voices, two wave shapes, a simple envelope
static float s_waveBright[1024], s_waveSoft[1024];
struct Voice { bool on = false, held = false; uint8_t ch = 0, note = 0; uint32_t ph = 0, inc = 0; float amp = 0, env = 0, rel = 0, dec = 0, sus = 0; uint8_t stage = 0; bool soft = false, noise = false; uint32_t lfsr = 1; };
static Voice s_v[24];
static uint8_t s_prog[16], s_chVol[16];

static void synthReset()
{
  for (auto & v : s_v) v = Voice();
  for (int c = 0; c < 16; ++c) { s_prog[c] = 0; s_chVol[c] = 100; }
}

static bool sustained(uint8_t prog) { return (prog >= 16 && prog <= 23) || (prog >= 40 && prog <= 79) || (prog >= 88 && prog <= 95); }

static void noteOn(uint8_t ch, uint8_t note, uint8_t vel)
{
  Voice * v = nullptr;
  for (auto & x : s_v) if (!x.on) { v = &x; break; }
  if (!v) { v = &s_v[0]; for (auto & x : s_v) if (x.env < v->env) v = &x; }   // steal the quietest
  *v = Voice();
  v->on = true; v->held = true; v->ch = ch; v->note = note;
  v->noise = ch == 9;                                      // channel 10: drums, as a short noise hit
  float f = 440.0f * powf(2.0f, (note - 69) / 12.0f);
  v->inc = (uint32_t)(f / SR * 4294967296.0);
  v->amp = (vel / 127.0f) * (s_chVol[ch] / 127.0f) * 0.40f;      // (the 20 test songs peak at about 3/4 of full scale)
  v->soft = sustained(s_prog[ch]) || (s_prog[ch] >= 32 && s_prog[ch] <= 39);
  v->sus = sustained(s_prog[ch]) ? 0.7f : 0.0f;
  float decaySec = v->noise ? (note > 45 ? 0.06f : 0.18f) : v->sus > 0 ? 0.3f : (note < 48 ? 1.6f : note < 72 ? 1.1f : 0.7f);
  v->dec = expf(-1.0f / (decaySec * SR));
  v->rel = expf(-1.0f / (0.12f * SR));
  v->stage = 0;                                            // 0 attack, 1 decay / sustain, 2 release
}
static void noteOff(uint8_t ch, uint8_t note)
{
  for (auto & v : s_v) if (v.on && v.held && v.ch == ch && v.note == note) { v.held = false; v.stage = 2; }
}

static void render(int16_t * out, int frames, float master)
{
  for (int i = 0; i < frames; ++i) {
    float mix = 0;
    for (auto & v : s_v) {
      if (!v.on) continue;
      if (v.stage == 0) { v.env += 1.0f / (0.004f * SR); if (v.env >= 1) { v.env = 1; v.stage = 1; } }
      else if (v.stage == 1) v.env = v.sus + (v.env - v.sus) * v.dec;
      else { v.env *= v.rel; if (v.env < 0.0005f) { v.on = false; continue; } }
      if (v.stage == 1 && v.sus == 0 && v.env < 0.0005f) { v.on = false; continue; }
      float s;
      if (v.noise) { v.lfsr ^= v.lfsr << 13; v.lfsr ^= v.lfsr >> 17; v.lfsr ^= v.lfsr << 5; s = ((int32_t)v.lfsr >> 16) / 32768.0f; }
      else { s = (v.soft ? s_waveSoft : s_waveBright)[v.ph >> 22]; v.ph += v.inc; }
      mix += s * v.env * v.amp;
    }
    mix *= master;
    mix = mix > 1 ? 1 : mix < -1 ? -1 : mix;
    int16_t o = (int16_t)(mix * 32000);
    out[i * 2] = o; out[i * 2 + 1] = o;
  }
}

static void audioTask(void *)
{
  const int N = 256;
  int16_t * buf = (int16_t *)heap_caps_malloc(N * 4, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
  size_t idx = 0;
  bool ampOn = false;
  for (;;) {
    {
      std::lock_guard<std::mutex> lk(s_songMx);
      if (s_next) {
        delete s_song; s_song = s_next; s_next = nullptr;
        idx = 0; s_posSamples = 0; s_lenSamples = s_song->lenSamples; s_title = s_song->title;
        synthReset();
        s_stopReq = false;
        s_playing = true;
      }
      if (s_stopReq && s_song) { delete s_song; s_song = nullptr; s_playing = false; s_stopReq = false; synthReset(); }
    }
    if (!s_song) {
      if (ampOn) {                                         // let the speaker settle on silence, then amplifier off
        memset(buf, 0, N * 4);
        for (int k = 0; k < 8; ++k) s_i2s.write((uint8_t *)buf, N * 4);
        digitalWrite(PIN_AMP, LOW); ampOn = false;
      }
      vTaskDelay(pdMS_TO_TICKS(30));
      continue;
    }
    if (!ampOn) { digitalWrite(PIN_AMP, HIGH); ampOn = true; delay(20); }
    uint32_t end = s_posSamples + N;
    while (idx < s_song->ev.size() && s_song->ev[idx].at < end) {
      const MEv & e = s_song->ev[idx++];
      if (e.kind == 1) noteOn(e.ch, e.a, e.b);
      else if (e.kind == 0) noteOff(e.ch, e.a);
      else if (e.kind == 2) s_prog[e.ch] = e.a;
      else if (e.kind == 3 && e.a == 7) s_chVol[e.ch] = e.b;
      else if (e.kind == 3 && (e.a == 123 || e.a == 120)) for (auto & v : s_v) if (v.ch == e.ch) v.stage = 2;
    }
    render(buf, N, 0.9f);
    s_i2s.write((uint8_t *)buf, N * 4);
    s_posSamples = end;
    if (s_posSamples >= s_song->lenSamples) {
      std::lock_guard<std::mutex> lk(s_songMx);
      if (!s_next) { delete s_song; s_song = nullptr; s_playing = false; }
    }
  }
}

static void codecVolume()
{
  if (!s_codec) return;
  std::lock_guard<std::mutex> lk(s_i2cMx);
  es8311_voice_volume_set(s_codec, s_volume, nullptr);
}

static bool audioBegin()
{
  pinMode(PIN_AMP, OUTPUT);
  digitalWrite(PIN_AMP, LOW);
  for (int i = 0; i < 1024; ++i) {
    float a = i * 2.0f * (float)M_PI / 1024;
    s_waveBright[i] = (sinf(a) + 0.35f * sinf(2 * a) + 0.15f * sinf(3 * a) + 0.05f * sinf(4 * a)) / 1.4f;
    s_waveSoft[i] = (sinf(a) + 0.12f * sinf(3 * a)) / 1.08f;
  }
  s_i2s.setPins(PIN_BCLK, PIN_LRCK, PIN_DOUT, -1, PIN_MCLK);
  if (!s_i2s.begin(I2S_MODE_STD, SR, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO)) { s_audioErr = "I2S didn't start"; return false; }
  {
    std::lock_guard<std::mutex> lk(s_i2cMx);
    s_codec = es8311_create(0, ES8311_ADDRRES_0);
    if (!s_codec) { s_audioErr = "no ES8311 codec"; return false; }
    es8311_clock_config_t ck = {};
    ck.mclk_inverted = false; ck.sclk_inverted = false; ck.mclk_from_mclk_pin = true;
    ck.mclk_frequency = SR * 256; ck.sample_frequency = SR;
    if (es8311_init(s_codec, &ck, ES8311_RESOLUTION_16, ES8311_RESOLUTION_16) != ESP_OK) { s_audioErr = "the ES8311 codec didn't answer"; return false; }
    es8311_sample_frequency_config(s_codec, ck.mclk_frequency, ck.sample_frequency);
    es8311_microphone_config(s_codec, false);
  }
  s_volume = prefInt("vol", 70);
  codecVolume();
  synthReset();
  xTaskCreatePinnedToCore(audioTask, "speaker", 6144, nullptr, 5, nullptr, 1);
  s_audioErr = "";
  return true;
}

bool p4AudioOk() { return s_audioOk; }
std::string p4AudioStatus() { return s_audioOk ? std::string("Speaker ready") : "Speaker: " + s_audioErr; }

bool p4PlayMidi(const uint8_t * data, size_t len, const char * title, bool)
{
  if (!s_audioOk) return false;
  std::string err;
  Song * s = parseMidi(data, len, err);                    // (the events are copied: the file can go)
  if (!s) { Serial.printf("[Speaker] can't play %s: %s\n", title, err.c_str()); return false; }
  s->title = title ? title : "";
  std::lock_guard<std::mutex> lk(s_songMx);
  delete s_next;
  s_next = s;
  return true;
}

bool p4PlayMidiFile(const std::string & path)
{
  FILE * f = fopen(path.c_str(), "rb");
  if (!f) return false;
  fseek(f, 0, SEEK_END);
  long n = ftell(f);
  fseek(f, 0, SEEK_SET);
  if (n <= 0 || n > 2 * 1024 * 1024) { fclose(f); return false; }
  uint8_t * b = (uint8_t *)heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
  if (!b) { fclose(f); return false; }
  size_t r = fread(b, 1, n, f);
  fclose(f);
  std::string t = path.substr(path.find_last_of('/') + 1);
  bool ok = r == (size_t)n && p4PlayMidi(b, n, t.c_str());
  free(b);
  return ok;
}

void p4PlayTestTone()
{
  if (!s_audioOk) return;
  Song * s = new Song();
  static const uint8_t notes[] = { 60, 64, 67, 72, 76, 79, 84 };
  uint32_t t = 0;
  for (uint8_t n : notes) { s->ev.push_back({ t, 1, 0, n, 110 }); s->ev.push_back({ t + SR / 6, 0, 0, n, 0 }); t += SR / 8; }
  s->ev.push_back({ t, 1, 0, 60, 90 }); s->ev.push_back({ t, 1, 0, 64, 90 }); s->ev.push_back({ t, 1, 0, 67, 90 }); s->ev.push_back({ t, 1, 0, 72, 90 });
  s->lenSamples = t + SR * 2;
  s->title = "Test chime";
  std::lock_guard<std::mutex> lk(s_songMx);
  delete s_next;
  s_next = s;
}

void p4Stop() { s_stopReq = true; std::lock_guard<std::mutex> lk(s_songMx); delete s_next; s_next = nullptr; }
bool p4Playing() { return s_playing; }
void p4SetVolume(int pct) { s_volume = pct < 0 ? 0 : pct > 100 ? 100 : pct; codecVolume(); prefPut("vol", s_volume); }
int p4Volume() { return s_volume; }
void p4SongTime(uint32_t & posMs, uint32_t & lenMs)
{
  posMs = (uint32_t)((uint64_t)s_posSamples * 1000 / SR);
  lenMs = s_playing ? (uint32_t)((uint64_t)s_lenSamples * 1000 / SR) : 0;
  if (!s_playing) posMs = 0;
}
std::string p4SongTitle() { std::lock_guard<std::mutex> lk(s_songMx); return s_playing ? s_title : std::string(); }

// ============================================================================================ start-up
void p4BoardBegin()
{
  s_prefOk = s_pref.begin("p4board", false);
  Wire.begin(7, 8, 400000);                                // touch + codec (+ the camera's SCCB)
  touchBegin();
  s_audioOk = audioBegin();
  Serial.printf("[Speaker] %s\n", s_audioOk ? "ES8311 ready (22 kHz), amplifier on GPIO 53" : s_audioErr.c_str());
  usbBegin();
}
#endif  // TIDYOS_P4

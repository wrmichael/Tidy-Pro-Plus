// Photo Frame on ESP32-P4: hardware JPEG decode (driver/jpeg_decode.h),
// nearest-neighbour scale to fit 1024x600, MJPEG = concatenated/AVI JPEG frames.
// MP4/H.264+AAC is a later phase: esp_h264 SW decoder exists in the core libs,
// but MP4 demux + AAC decode + A/V sync is its own chunk of work.
#if defined(SHELF_P4)
#include "shelf.h"
#include "p4_frame.h"
#include "p4_lcd.h"
#include <driver/jpeg_decode.h>
#include <esp_heap_caps.h>
#include <algorithm>

static jpeg_decoder_handle_t s_dec = nullptr;
static bool decBegin() {
  if (s_dec) return true;
  jpeg_decode_engine_cfg_t cfg = {0, 1000};
  return jpeg_new_decoder_engine(&cfg, &s_dec) == ESP_OK;
}

static bool drawJpeg(const uint8_t* data, size_t len) {
  if (!decBegin() || len < 4) return false;
  jpeg_decode_picture_info_t info;
  if (jpeg_decoder_get_info(data, len, &info) != ESP_OK || !info.width || !info.height) return false;
  uint32_t pw = (info.width + 15) & ~15u, ph = (info.height + 15) & ~15u;
  if (pw > 4096 || ph > 4096) return false;
  jpeg_decode_memory_alloc_cfg_t mc = {JPEG_DEC_ALLOC_OUTPUT_BUFFER};
  size_t alloc = 0;
  uint8_t* out = (uint8_t*)jpeg_alloc_decoder_mem(pw * ph * 2, &mc, &alloc);
  if (!out) return false;
  jpeg_decode_cfg_t cfg = {JPEG_DECODE_OUT_FORMAT_RGB565, JPEG_DEC_RGB_ELEMENT_ORDER_BGR, JPEG_YUV_RGB_CONV_STD_BT601};
  uint32_t outSize = 0;
  esp_err_t e = jpeg_decoder_process(s_dec, &cfg, data, len, out, alloc, &outSize);
  if (e != ESP_OK) { free(out); Serial.printf("[frame] jpeg decode err %d %ux%u\n", (int)e, info.width, info.height); return false; }
  // scale to fit, letterbox
  float sc = std::min((float)p4lcd::W / info.width, (float)p4lcd::H / info.height);
  int dw = (int)(info.width * sc), dh = (int)(info.height * sc);
  int dx = (p4lcd::W - dw) / 2, dy = (p4lcd::H - dh) / 2;
  std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock());
  p4lcd::fill(0, 0, p4lcd::W, p4lcd::H, 0x0000, false);
  uint16_t* src = (uint16_t*)out;
  for (int y = 0; y < dh; y++) {
    int sy = y * (int)info.height / dh;
    uint16_t* row = p4lcd::fb + (size_t)(dy + y) * p4lcd::W + dx;
    for (int x = 0; x < dw; x++) row[x] = src[(size_t)sy * pw + x * (int)info.width / dw];
  }
  p4lcd::flush(0, 0, p4lcd::W, p4lcd::H);
  free(out);
  return true;
}

bool frameShowJpegFile(const String& path) {
  File f = store->open(path, "r");
  if (!f) return false;
  size_t n = f.size();
  if (n < 4 || n > 16 * 1024 * 1024) return false;
  uint8_t* b = (uint8_t*)heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
  if (!b) return false;
  bool ok = f.read(b, n) == (int)n && drawJpeg(b, n);
  free(b);
  return ok;
}

bool MjpegPlayer::open(const String& path) { f = store->open(path, "r"); return (bool)f; }
void MjpegPlayer::close() { if (f) f.close(); }
// Scan forward to next JPEG SOI, collect to EOI (works for .mjpeg and MJPEG .avi)
bool MjpegPlayer::nextFrame() {
  if (!f) return false;
  std::vector<uint8_t> jpg; jpg.reserve(65536);
  int prev = -1; bool inJpg = false;
  uint8_t buf[4096];
  while (true) {
    int n = f.read(buf, sizeof buf);
    if (n <= 0) return false;
    for (int i = 0; i < n; i++) {
      int c = buf[i];
      if (!inJpg) {
        if (prev == 0xFF && c == 0xD8) { inJpg = true; jpg = {0xFF, 0xD8}; }
      } else {
        jpg.push_back(c);
        if (prev == 0xFF && c == 0xD9) {
          // rewind unread tail of this chunk so next frame isn't lost
          f.seek(f.position() - (n - i - 1));
          return drawJpeg(jpg.data(), jpg.size());
        }
        if (jpg.size() > 4 * 1024 * 1024) return false;
      }
      prev = c;
    }
  }
}
#endif

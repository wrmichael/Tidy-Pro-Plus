// Photo Frame on ESP32-P4: hardware JPEG decode (driver/jpeg_decode.h),
// nearest-neighbour scale to fit 1024x600, MJPEG = concatenated/AVI JPEG frames.
// Full-res camera JPEGs (4032x3024) need a 24 MB HW output buffer and fail
// with "no mem for ... decode buffer" - those (and EXIF-rotated photos) go
// through vendored TJpgDec R0.03 (ChaN, src/tjpgd) with 1/2..1/8 descaling,
// streaming from SD straight into the framebuffer.
// MP4/MOV is NOT decoded on the board: the P4's hardware H.264 is
// encode-only, the esp_h264 decoder is software (too slow for phone
// 1080p), and iPhone video is usually HEVC, which the P4 cannot decode
// at all. Instead the web page converts MOV/MP4 uploads to MJPEG + WAV
// sidecar in the browser (see tools/patch_p4_www.py).
#if defined(SHELF_P4)
#include "shelf.h"
#include "p4_frame.h"
#include "p4_lcd.h"
#include <driver/jpeg_decode.h>
#include <esp_heap_caps.h>
#include <algorithm>
extern "C" {
#include "src/tjpgd/tjpgd.h"
}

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
  // BGR element order = little-endian RGB565 in memory, matching the
  // framebuffer (and TJpgDec's output). RGB order is big-endian: every
  // pixel byte-swapped, colours garbled even with the pitch right
  // (854x480 sample YUV444 outSize 829440 pitch 864 was already exact).
  jpeg_decode_cfg_t cfg = {JPEG_DECODE_OUT_FORMAT_RGB565, JPEG_DEC_RGB_ELEMENT_ORDER_BGR, JPEG_YUV_RGB_CONV_STD_BT601};
  uint32_t outSize = 0;
  esp_err_t e = jpeg_decoder_process(s_dec, &cfg, data, len, out, alloc, &outSize);
  if (e != ESP_OK) { free(out); Serial.printf("[frame] jpeg decode err %d %ux%u\n", (int)e, info.width, info.height); return false; }
  // Output pitch: HW pads to MCU boundaries, which depend on the JPEG
  // subsampling (4:2:0 -> 16px, 4:4:4 -> 8px). Assuming 16 always made
  // browser-converted MJPEG (854 wide, 4:4:4-ish) shear into noisy,
  // colour-garbled diagonal bands. Derive the real pitch from outSize:
  // outSize = pitch * paddedHeight * 2 (try ph, then exact height).
  uint32_t pitch = pw;
  if (outSize && ph && outSize % (ph * 2) == 0) pitch = outSize / (ph * 2);
  else if (outSize && info.height && outSize % (info.height * 2) == 0)
    pitch = outSize / (info.height * 2);
  if (pitch < info.width || pitch > pw + 64) pitch = pw;
  static uint32_t lastLogW = 0, lastLogH = 0, lastLogPitch = 0;
  if (info.width != lastLogW || info.height != lastLogH || pitch != lastLogPitch) {
    lastLogW = info.width; lastLogH = info.height; lastLogPitch = pitch;
    Serial.printf("[frame] jpeg %ux%u sample %d outSize %lu pitch %lu\n",
                  info.width, info.height, (int)info.sample_method,
                  (unsigned long)outSize, (unsigned long)pitch);
  }
  // scale to fit whole image, letterbox with a small margin (edges visible)
  float sc = std::min((float)(p4lcd::W - 16) / info.width, (float)(p4lcd::H - 16) / info.height);
  int dw = (int)(info.width * sc), dh = (int)(info.height * sc);
  int dx = (p4lcd::W - dw) / 2, dy = (p4lcd::H - dh) / 2;
  std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock());
  p4lcd::fill(0, 0, p4lcd::W, p4lcd::H, 0x0000, false);
  uint16_t* src = (uint16_t*)out;
  for (int y = 0; y < dh; y++) {
    int sy = y * (int)info.height / dh;
    uint16_t* row = p4lcd::fb + (size_t)(dy + y) * p4lcd::W + dx;
    for (int x = 0; x < dw; x++) row[x] = src[(size_t)sy * pitch + x * (int)info.width / dw];
  }
  p4lcd::flush(0, 0, p4lcd::W, p4lcd::H);
  free(out);
  return true;
}

// ---- TJpgDec software fallback (big / EXIF-rotated JPEGs)
struct SwJpeg {
  File* f;
  int orient, sw, sh;          // scaled source dims
  int dx, dy, dw, dh;          // display rect
};
static size_t swIn(JDEC* jd, uint8_t* buf, size_t n) {
  SwJpeg* s = (SwJpeg*)jd->device;
  if (!buf) { s->f->seek(s->f->position() + n); return n; }   // skip segment
  return s->f->read(buf, n);
}
static int swOut(JDEC* jd, void* bitmap, JRECT* rect) {
  SwJpeg* s = (SwJpeg*)jd->device;
  const uint16_t* px = (const uint16_t*)bitmap;
  int rw = rect->right - rect->left + 1;
  for (int y = rect->top; y <= rect->bottom; y++) {
    for (int x = rect->left; x <= rect->right; x++) {
      int u, v;   // display-normalized source coords (0..sw/sh space)
      switch (s->orient) {
        case 3: u = s->sw - 1 - x; v = s->sh - 1 - y; break;
        case 6: u = y;             v = s->sw - 1 - x; break;   // rotate 90 CW
        case 8: u = s->sh - 1 - y; v = x;             break;   // rotate 90 CCW
        default: u = x;            v = y;              break;
      }
      int du = (s->orient == 6 || s->orient == 8) ? s->sh : s->sw;
      int dv = (s->orient == 6 || s->orient == 8) ? s->sw : s->sh;
      int X = s->dx + u * s->dw / du;
      int Y = s->dy + v * s->dh / dv;
      if (X >= 0 && X < p4lcd::W && Y >= 0 && Y < p4lcd::H)
        p4lcd::fb[(size_t)Y * p4lcd::W + X] = px[(y - rect->top) * rw + (x - rect->left)];
    }
  }
  return 1;
}
static bool drawJpegSw(File& f, int orient) {
  SwJpeg s; s.f = &f; s.orient = orient;
  void* pool = heap_caps_malloc(8192, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!pool) pool = malloc(8192);
  if (!pool) return false;
  JDEC jd;
  f.seek(0);
  JRESULT rc = jd_prepare(&jd, swIn, pool, 8192, &s);
  if (rc != JDR_OK) { free(pool); Serial.printf("[frame] tjpgd prepare rc %d\n", (int)rc); return false; }
  int scale = 0;
  while (scale < 3 && ((jd.width >> scale) > 1600 || (jd.height >> scale) > 1200)) scale++;
  s.sw = (jd.width + (1 << scale) - 1) >> scale;
  s.sh = (jd.height + (1 << scale) - 1) >> scale;
  int dispW = (orient == 6 || orient == 8) ? s.sh : s.sw;
  int dispH = (orient == 6 || orient == 8) ? s.sw : s.sh;
  float sc = std::min((float)(p4lcd::W - 16) / dispW, (float)(p4lcd::H - 16) / dispH);
  s.dw = std::max(1, (int)(dispW * sc)); s.dh = std::max(1, (int)(dispH * sc));
  s.dx = (p4lcd::W - s.dw) / 2; s.dy = (p4lcd::H - s.dh) / 2;
  uint32_t t0 = millis();
  {
    std::lock_guard<std::recursive_mutex> lk(p4lcd::drawLock());
    p4lcd::fill(0, 0, p4lcd::W, p4lcd::H, 0x0000, false);
    rc = jd_decomp(&jd, swOut, (uint8_t)scale);
    if (rc == JDR_OK) p4lcd::flush(0, 0, p4lcd::W, p4lcd::H);
  }
  free(pool);
  Serial.printf("[frame] tjpgd %ux%u scale 1/%d orient %d rc %d in %lu ms\n",
                jd.width, jd.height, 1 << scale, orient, (int)rc, (unsigned long)(millis() - t0));
  return rc == JDR_OK;
}
// Scan JPEG markers in the file head: dimensions (SOF0/2) + EXIF orientation.
static bool jpegHeadInfo(File& f, int& w, int& h, int& orient) {
  w = h = 0; orient = 1;
  static uint8_t* head = nullptr;   // PSRAM, not 64 KB of UI-task stack
  if (!head) head = (uint8_t*)heap_caps_malloc(65536, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!head) return false;
  f.seek(0);
  int n = f.read(head, 65536);
  if (n < 4 || head[0] != 0xFF || head[1] != 0xD8) return false;
  for (int i = 2; i + 4 <= n;) {
    if (head[i] != 0xFF) break;
    uint8_t marker = head[i + 1];
    if (marker == 0xD9 || marker == 0xDA) break;                 // EOI / SOS
    int len = (head[i + 2] << 8) | head[i + 3];
    if (len < 2 || i + 2 + len > n) break;
    const uint8_t* seg = head + i + 4;
    if ((marker == 0xC0 || marker == 0xC2) && len >= 7) {
      h = (seg[1] << 8) | seg[2]; w = (seg[3] << 8) | seg[4];
    } else if (marker == 0xE1 && len > 14 && !memcmp(seg, "Exif\0\0", 6)) {
      const uint8_t* tiff = seg + 6;
      bool le = tiff[0] == 'I' && tiff[1] == 'I';
      auto rd16 = [&](const uint8_t* q) { return le ? (q[0] | q[1] << 8) : (q[0] << 8 | q[1]); };
      auto rd32 = [&](const uint8_t* q) { return le ? (uint32_t)(q[0] | q[1] << 8 | q[2] << 16 | (uint32_t)q[3] << 24)
                                                   : (uint32_t)(q[0] << 24 | q[1] << 16 | q[2] << 8 | q[3]); };
      uint32_t ifd = rd32(tiff + 4);
      if (ifd + 2 <= (uint32_t)(len - 6)) {
        int cnt = rd16(tiff + ifd);
        for (int e = 0; e < cnt; e++) {
          const uint8_t* ent = tiff + ifd + 2 + e * 12;
          if (ent + 12 > seg + len - 2) break;
          if (rd16(ent) == 0x0112) orient = rd16(ent + 8);
        }
      }
    }
    i += 2 + len;
  }
  return w > 0 && h > 0;
}

bool frameShowJpegFile(const String& path) {
  File f = store->open(path, "r");
  if (!f) return false;
  size_t n = f.size();
  if (n < 4) { f.close(); return false; }
  int w, h, orient;
  bool haveInfo = jpegHeadInfo(f, w, h, orient);
  // HW decoder needs pw*ph*2 output buffer: full-res photos blow PSRAM.
  bool big = haveInfo && (int64_t)((w + 15) & ~15) * ((h + 15) & ~15) * 2 > 10 * 1024 * 1024;
  bool rotated = orient == 3 || orient == 6 || orient == 8;
  if (big || rotated) {
    Serial.printf("[frame] %s %dx%d orient %d -> software decode\n", path.c_str(), w, h, orient);
    bool ok = drawJpegSw(f, orient);
    f.close();
    if (ok) return true;
    if (big) return false;                 // HW would only OOM again
    f = store->open(path, "r");            // rotated but small: HW fallback (sideways)
    if (!f) return false;
  }
  if (n > 16 * 1024 * 1024) { f.close(); return false; }
  uint8_t* b = (uint8_t*)heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
  if (!b) { f.close(); return false; }
  f.seek(0);
  bool ok = f.read(b, n) == (int)n && drawJpeg(b, n);
  free(b);
  f.close();
  if (!ok) {                               // last resort: software path
    f = store->open(path, "r");
    if (f) { ok = drawJpegSw(f, orient); f.close(); }
  }
  return ok;
}

bool MjpegPlayer::open(const String& path) { f = store->open(path, "r"); return (bool)f; }
void MjpegPlayer::close() { if (f) f.close(); }
// Scan forward to next JPEG SOI, collect to EOI (works for .mjpeg and MJPEG .avi)
bool MjpegPlayer::nextFrame(bool draw) {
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
          return draw ? drawJpeg(jpg.data(), jpg.size()) : true;  // draw=false: drop frame (A/V sync)
        }
        if (jpg.size() > 4 * 1024 * 1024) return false;
      }
      prev = c;
    }
  }
}
#endif

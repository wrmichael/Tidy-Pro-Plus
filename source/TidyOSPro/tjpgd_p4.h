// TidyOS Pro - the ESP32-P4 has no TJpgDec in its ROM (the S3 boards use that one). This gives Pictures the
// same two calls (jd_prepare / jd_decomp) on top of Espressif's esp_new_jpeg decoder, which is built into the
// P4's core. The whole file is read into PSRAM (the P4 board has 32 MB of it), decoded to RGB888 in one go,
// then handed to the app's output function 16 rows at a time, shrunk by 1/1, 1/2, 1/4 or 1/8 as asked.
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_jpeg_dec.h"

typedef unsigned int UINT;
typedef uint8_t BYTE;
typedef uint16_t WORD;
typedef enum { JDR_OK = 0, JDR_INTR, JDR_INP, JDR_MEM1, JDR_MEM2, JDR_PAR, JDR_FMT1, JDR_FMT2, JDR_FMT3 } JRESULT;
typedef struct { WORD left, right, top, bottom; } JRECT;

struct JDEC {
  WORD width, height;
  void * device;
  uint8_t * data;       // the whole file
  size_t len;
};

// reads the whole JPEG with the app's input function and checks its header
static inline JRESULT jd_prepare(JDEC * jd, UINT (*infunc)(JDEC *, BYTE *, UINT), void * /*work*/, UINT /*sz*/, void * dev)
{
  memset(jd, 0, sizeof(*jd));
  jd->device = dev;
  size_t cap = 256 * 1024;
  uint8_t * buf = (uint8_t *)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
  if (!buf) return JDR_MEM1;
  size_t n = 0;
  for (;;) {
    if (n + 16384 > cap) {
      if (cap >= 24u * 1024 * 1024) break;                     // (a 24 MB JPEG is not a picture to open here)
      uint8_t * b2 = (uint8_t *)heap_caps_realloc(buf, cap * 2, MALLOC_CAP_SPIRAM);
      if (!b2) { free(buf); return JDR_MEM1; }
      buf = b2; cap *= 2;
    }
    UINT r = infunc(jd, buf + n, 16384);
    if (r == 0) break;
    n += r;
  }
  if (n < 4 || buf[0] != 0xFF || buf[1] != 0xD8) { free(buf); return JDR_FMT1; }
  jpeg_dec_config_t cfg = DEFAULT_JPEG_DEC_CONFIG();
  jpeg_dec_handle_t h = nullptr;
  if (jpeg_dec_open(&cfg, &h) != JPEG_ERR_OK) { free(buf); return JDR_MEM1; }
  jpeg_dec_io_t io = {};
  io.inbuf = buf; io.inbuf_len = (int)n;
  jpeg_dec_header_info_t info = {};
  jpeg_error_t e = jpeg_dec_parse_header(h, &io, &info);
  jpeg_dec_close(h);
  if (e != JPEG_ERR_OK || !info.width || !info.height) { free(buf); return e == JPEG_ERR_OK ? JDR_FMT1 : JDR_FMT3; }
  jd->width = info.width; jd->height = info.height;
  jd->data = buf; jd->len = n;
  return JDR_OK;
}

// decodes and sends the picture to outfunc in stripes of up to 16 rows, shrunk by 2^scale
static inline JRESULT jd_decomp(JDEC * jd, UINT (*outfunc)(JDEC *, void *, JRECT *), uint8_t scale)
{
  JRESULT res = JDR_OK;
  jpeg_dec_config_t cfg = DEFAULT_JPEG_DEC_CONFIG();
  jpeg_dec_handle_t h = nullptr;
  uint8_t * rgb = nullptr, * stripe = nullptr;
  if (jpeg_dec_open(&cfg, &h) != JPEG_ERR_OK) { res = JDR_MEM1; goto done; }
  {
    jpeg_dec_io_t io = {};
    io.inbuf = jd->data; io.inbuf_len = (int)jd->len;
    jpeg_dec_header_info_t info = {};
    if (jpeg_dec_parse_header(h, &io, &info) != JPEG_ERR_OK) { res = JDR_FMT1; goto done; }
    int outLen = 0;
    if (jpeg_dec_get_outbuf_len(h, &outLen) != JPEG_ERR_OK || outLen <= 0) { res = JDR_FMT3; goto done; }
    rgb = (uint8_t *)heap_caps_aligned_alloc(16, outLen, MALLOC_CAP_SPIRAM);
    if (!rgb) { res = JDR_MEM1; goto done; }
    io.outbuf = rgb;
    if (jpeg_dec_process(h, &io) != JPEG_ERR_OK) { res = JDR_FMT1; goto done; }
    const int W = jd->width, H = jd->height, s = 1 << scale;
    const int ow = W >> scale, oh = H >> scale;
    stripe = (uint8_t *)malloc((size_t)ow * 16 * 3);
    if (!stripe) { res = JDR_MEM2; goto done; }
    for (int top = 0; top < oh; top += 16) {
      int rows = oh - top < 16 ? oh - top : 16;
      uint8_t * o = stripe;
      for (int y = 0; y < rows; ++y)
        for (int x = 0; x < ow; ++x, o += 3) {
          const uint8_t * p = rgb + ((size_t)(top + y) * s * W + (size_t)x * s) * 3;   // (nearest pixel)
          o[0] = p[0]; o[1] = p[1]; o[2] = p[2];
        }
      JRECT r = { 0, (WORD)(ow - 1), (WORD)top, (WORD)(top + rows - 1) };
      if (!outfunc(jd, stripe, &r)) { res = JDR_INTR; break; }
    }
  }
done:
  if (h) jpeg_dec_close(h);
  free(rgb); free(stripe);
  free(jd->data); jd->data = nullptr;
  return res;
}

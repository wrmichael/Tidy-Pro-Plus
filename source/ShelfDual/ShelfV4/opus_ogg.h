// Minimal Ogg demuxer for Opus playback (The Shelf speaker + host test).
// Gives whole packets from a byte reader; header/tag packets can be skipped
// without storing them (a cover picture in OpusTags can be megabytes).
#pragma once
#include <cstdint>
#include <cstring>
#include <functional>
#include <vector>

struct OpusOgg {
  std::function<int(uint8_t*, int)> readFn;   // bytes read, 0 at end
  uint8_t lace[255];
  int nseg = 0, si = 0, segLeft = 0;
  bool pageEos = false, started = false, packetDone = false;
  uint64_t granule = 0;
  uint8_t buf[4096]; int bp = 0, bn = 0;

  int rd() {
    if (bp >= bn) { int n = readFn(buf, sizeof buf); bp = 0; bn = n > 0 ? n : 0; if (!bn) return -1; }
    return buf[bp++];
  }
  bool rdn(uint8_t* d, int n) { for (int i = 0; i < n; i++) { int c = rd(); if (c < 0) return false; d[i] = (uint8_t)c; } return true; }
  bool page() {
    uint8_t h[27];
    if (!rdn(h, 27) || memcmp(h, "OggS", 4)) return false;
    granule = 0; for (int i = 0; i < 8; i++) granule |= (uint64_t)h[6 + i] << (8 * i);
    pageEos = h[5] & 0x04;
    nseg = h[26]; si = 0; segLeft = 0;
    return rdn(lace, nseg);
  }
  // Next packet. store=false discards bytes (still walks pages correctly).
  bool nextPacket(std::vector<uint8_t>& out, bool store) {
    out.clear();
    for (;;) {
      if (segLeft == 0) {
        if (packetDone) { packetDone = false; return true; }
        if (si >= nseg) { if (!page()) return !out.empty(); continue; }
        segLeft = lace[si++];
        if (segLeft < 255) packetDone = true;
        if (segLeft == 0) continue;              // zero-length segment ends packet (handled above)
      }
      int want = segLeft;
      if (store) {
        size_t at = out.size(); out.resize(at + want);
        if (!rdn(out.data() + at, want)) return false;
      } else {
        uint8_t sink[512];
        while (want > 0) { int k = want < (int)sizeof sink ? want : (int)sizeof sink; if (!rdn(sink, k)) return false; want -= k; }
      }
      segLeft = 0;
    }
  }
};

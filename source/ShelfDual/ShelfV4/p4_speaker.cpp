// The Shelf on the ESP32-P4 7" board: the speaker. See p4_speaker.h.
// MP3 (libhelix, in the Arduino core), Opus (vendored libopus 1.5.2 decoder, src/opus),
// WAV (PCM 8/16/24-bit) and MIDI (the little synthesiser from
// TidyOS Pro's p4_board.cpp) are read from the card a bit at a time, so long songs need no memory.
#if defined(SHELF_P4)
#include "shelf.h"
#include "p4_speaker.h"
#include "p4_lcd.h"
#include "p4_es8311.h"
#include <ESP_I2S.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <Preferences.h>
#include <mutex>
#include <memory>
#include <algorithm>
#include <math.h>
#include <esp_heap_caps.h>
#include <mbedtls/base64.h>
#include "mp3dec.h"
#include "ff.h"
#include "opus_ogg.h"
#include "p4_digi.h"
extern "C" {
#include "src/opus/opus.h"
}

static const int PIN_AMP = 53, PIN_MCLK = 13, PIN_BCLK = 12, PIN_LRCK = 10, PIN_DOUT = 9, PIN_DIN = 11;
static const int MIDI_SR = 22050;
static I2SClass s_i2s;
static es8311_handle_t s_codec = nullptr;
static bool s_ok = false;
static String s_err = "not started";
static int s_vol = 70;
static bool s_muted = false;
static String s_titleOverride;
static Preferences s_pref;
static String s_lvDir; static int s_lvIdx = 0; static uint32_t s_lvPos = 0;
static volatile bool s_lvPending = false;
static void spkWatchdog();                  // defined with the player state below
void spkTick() {   // loop task (internal stack): deferred LibriVox resume NVS write
  spkWatchdog();
  if (!s_lvPending) return;
  s_lvPending = false;
  Preferences pr;
  if (pr.begin("lvresume", false)) {
    pr.putString("dir", s_lvDir); pr.putInt("idx", s_lvIdx); pr.putUInt("pos", s_lvPos); pr.end();
  }
}
static volatile uint32_t s_abortGen = 0;   // bumped on every stop/switch: blocked reads bail out
static void spkAbort() { s_abortGen++; }

// ------------------------------------------------------------ sources: something that gives 16-bit stereo
struct Src {
  int rate = 44100;
  uint64_t frames = 0;                              // given so far
  uint32_t lenMs = 0;
  virtual ~Src() {}
  virtual int read(int16_t* out, int maxFrames) = 0;   // 0: the end
  virtual bool seekMs(uint32_t) { return false; }
};

struct LocalReader : SpkReader {
  // Direct FatFS, not Arduino FS: Songs scan lists names via FatFS
  // (listDir/f_readdir), and opening those same names through the Arduino
  // FS layer failed ("can't open it") for nested/long/apostrophe names
  // (Wayne 2026-12-21) - same volume, same names, no translation layer.
  FIL f; bool isOpen = false; int lastErr = 0;
  // FatFS is built without thread safety (no CONFIG_FATFS_THREADSAFE), so every
  // card operation must hold fsLock, exactly as the web stream does. The player
  // used to read unguarded: racing the Songs scan / web streaming / uploads
  // could wedge it inside FatFS before the title was even set (Music bar stuck
  // at "0:00 Song 1 of N", no audio, 2026-12-21). Guard per operation only,
  // never across decode/I2S, so other card users aren't starved.
  ~LocalReader() override { FsGuard g; if (isOpen) f_close(&f); }
  bool open(const String& path, String& err) {
    FsGuard g;
    String fp = fatPath(path);
    if (!fp.length()) { err = "no card volume"; return false; }
    FRESULT r = f_open(&f, fp.c_str(), FA_READ);
    if (r == FR_DISK_ERR) {   // transient card contention: one retry
      vTaskDelay(pdMS_TO_TICKS(120));
      r = f_open(&f, fp.c_str(), FA_READ);
    }
    lastErr = (int)r; isOpen = r == FR_OK;
    if (!isOpen) {
      err = "can't open (FatFS " + String(lastErr) + ") " + path.substring(path.lastIndexOf('/') + 1);
      Serial.printf("[speaker] f_open %s -> %d\n", fp.c_str(), lastErr);
      esp_rom_printf("[speaker] f_open %s -> %d\n", fp.c_str(), lastErr);
    }
    return isOpen;
  }
  int read(uint8_t* buf, int n) override { FsGuard g; UINT got = 0;
    return isOpen && f_read(&f, buf, n, &got) == FR_OK ? (int)got : 0; }
  bool seek(uint64_t pos) override { FsGuard g; return isOpen && f_lseek(&f, (FSIZE_t)pos) == FR_OK; }
  uint64_t size() override { FsGuard g; return isOpen ? f_size(&f) : 0; }
  uint64_t pos() override { FsGuard g; return isOpen ? f_tell(&f) : 0; }
};

// ---- internet radio: plain HTTP/HTTPS MP3 stream as a reader (no seek)
struct HttpReader : SpkReader {
  WiFiClientSecure tls; WiFiClient plain; WiFiClient* c = nullptr;
  uint32_t gen = s_abortGen;
  bool chunked = false, chunkDone = false;
  long chunkLeft = -1;   // bytes left in current chunk; -1 = need size line
  ~HttpReader() override { if (c) c->stop(); }
  bool open(const String& url, String& err) {
    String u = url;
    for (int hop = 0; hop < 4; hop++) {
      bool https = u.startsWith("https://");
      String rest = u.substring(https ? 8 : 7);
      int sl = rest.indexOf('/'); String hostport = sl < 0 ? rest : rest.substring(0, sl);
      String path = sl < 0 ? "/" : rest.substring(sl);
      int colon = hostport.indexOf(':');
      String host = colon < 0 ? hostport : hostport.substring(0, colon);
      int port = colon < 0 ? (https ? 443 : 80) : hostport.substring(colon + 1).toInt();
      if (https) { tls.setInsecure(); tls.setHandshakeTimeout(8); c = &tls; } else c = &plain;   // 3.6.71: no handshake timeout = player task blocked in connect() forever (STUCK opening, BBC/SomaFM https)
      c->setTimeout(6000);
      if (!c->connect(host.c_str(), port)) { err = "stream didn't answer (" + host + ":" + String(port) + ")";
        Serial.printf("[radio] connect %s:%d failed\n", host.c_str(), port); return false; }
      // Google Translate TTS refuses non-browser user agents.
      const char* ua = host.indexOf("google") >= 0
        ? "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/120 Safari/537.36"
        : "TheShelf/1.22";
      c->printf("GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: %s\r\nIcy-MetaData: 0\r\nAccept: */*\r\nConnection: close\r\n\r\n",
                path.c_str(), hostport.c_str(), ua);
      String line = c->readStringUntil('\n');
      int code = 0; { int sp = line.indexOf(' '); if (sp > 0) code = line.substring(sp + 1).toInt(); }
      String loc; chunked = false; chunkDone = false; chunkLeft = -1;
      while (c->connected()) {
        String h = c->readStringUntil('\n'); if (h.length() <= 1) break;
        String low = h; low.toLowerCase();
        if (low.startsWith("location:")) { loc = h.substring(9); loc.trim(); }
        if (low.indexOf("transfer-encoding:") >= 0 && low.indexOf("chunked") >= 0) chunked = true;
      }
      if ((code == 301 || code == 302 || code == 303 || code == 307 || code == 308) && loc.length()) {
        c->stop();
        if (loc.startsWith("http://") || loc.startsWith("https://")) u = loc;
        else if (loc.startsWith("/")) u = String(https ? "https://" : "http://") + hostport + loc;
        else { err = "stream redirect not followed"; return false; }
        continue;
      }
      if (code != 200) { err = "stream refused HTTP " + String(code) + " (" + host + ")";
        Serial.printf("[radio] %s -> HTTP %d\n", host.c_str(), code); return false; }
      return true;
    }
    err = "too many redirects"; return false;
  }
  // Raw socket read with the old fill behaviour.
  int readRaw(uint8_t* buf, int n) {
    int got = 0; uint32_t t0 = millis();
    while (got < n && millis() - t0 < 6000) {
      if (gen != s_abortGen) return got;
      int a = c->available();
      if (a > 0) { int r = c->read(buf + got, std::min(n - got, a)); if (r > 0) { got += r; t0 = millis(); continue; } }
      if (!c->connected() && !c->available()) break;
      if (got >= 1024) break;
      delay(5);
    }
    return got;
  }
  int read(uint8_t* buf, int n) override {
    if (!chunked) return readRaw(buf, n);
    if (chunkDone) return 0;
    int got = 0;
    while (got < n) {
      if (chunkLeft < 0) {   // chunk-size line (hex, optional ;ext)
        String line; uint32_t t0 = millis();
        while (millis() - t0 < 6000) {
          if (gen != s_abortGen) return got;
          if (c->available()) { char ch = (char)c->read(); if (ch == '\n') break; if (ch != '\r' && line.length() < 32) line += ch; t0 = millis(); }
          else if (!c->connected()) break;
          else delay(5);
        }
        long sz = strtol(line.c_str(), nullptr, 16);
        if (sz <= 0) { chunkDone = true; break; }
        chunkLeft = sz;
      }
      int want = std::min<long>(n - got, chunkLeft);
      int r = readRaw(buf + got, want);
      if (r <= 0) break;
      got += r; chunkLeft -= r;
      if (chunkLeft == 0) {   // trailing CRLF after the chunk
        int seen = 0; uint32_t t0 = millis();
        while (seen < 2 && millis() - t0 < 2000) {
          if (c->available()) { c->read(); seen++; }
          else if (!c->connected()) break;
          else delay(2);
        }
        chunkLeft = -1;
      }
      if (got >= 1024) break;
    }
    return got;
  }
  bool seek(uint64_t) override { return false; }
  uint64_t size() override { return 0; }
  uint64_t pos() override { return 0; }
};

// ---- WAV
struct WavSrc : Src {
  SpkReader* f = nullptr; int ch = 2, bits = 16; uint32_t left = 0; uint8_t raw[2048];
  ~WavSrc() override { delete f; }
  bool open(SpkReader* reader, String& err) {
    f = reader;
    if (!f) { err = "can't open it"; return false; }
    uint8_t h[12];
    if (f->read(h, 12) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) { err = "not a WAV file"; return false; }
    bool fmt = false;
    for (;;) {
      uint8_t c[8];
      if (f->read(c, 8) != 8) { err = "no sound in it"; return false; }
      uint32_t n = c[4] | c[5] << 8 | c[6] << 16 | (uint32_t)c[7] << 24;
      if (!memcmp(c, "fmt ", 4)) {
        uint8_t b[16];
        if (n < 16 || f->read(b, 16) != 16) { err = "broken WAV"; return false; }
        int tag = b[0] | b[1] << 8;
        ch = b[2] | b[3] << 8; rate = b[4] | b[5] << 8 | b[6] << 16; bits = b[14] | b[15] << 8;
        if ((tag != 1 && tag != 0xFFFE) || ch < 1 || ch > 2 || (bits != 8 && bits != 16 && bits != 24) || rate < 8000 || rate > 96000) {
          err = "this kind of WAV can't play (needs plain PCM)"; return false;
        }
        f->seek(f->pos() + (n - 16) + (n & 1));
        fmt = true;
      } else if (!memcmp(c, "data", 4)) {
        if (!fmt) { err = "broken WAV"; return false; }
        left = n;
        if (f->size() > 0) {   // local file: clamp to what's there; a stream (size 0) plays until it ends
          uint32_t room = (uint32_t)(f->size() - f->pos());
          if (left > room) left = room;
        }
        lenMs = (uint32_t)((uint64_t)left * 1000 / ((uint64_t)rate * ch * (bits / 8)));
        return true;
      } else f->seek(f->pos() + n + (n & 1));
    }
  }
  int read(int16_t* out, int maxFrames) override {
    int bpf = ch * (bits / 8);
    int want = std::min<int>(maxFrames, sizeof raw / bpf);
    if ((uint32_t)(want * bpf) > left) want = left / bpf;
    if (want <= 0) return 0;
    int got = f->read(raw, want * bpf) / bpf;
    if (got <= 0) return 0;
    left -= got * bpf;
    for (int i = 0; i < got; i++) {
      int16_t s[2];
      for (int c = 0; c < ch; c++) {
        const uint8_t* p = raw + i * bpf + c * (bits / 8);
        s[c] = bits == 8 ? (int16_t)((p[0] - 128) << 8) : bits == 16 ? (int16_t)(p[0] | p[1] << 8) : (int16_t)(p[1] | p[2] << 8);
      }
      out[i * 2] = s[0]; out[i * 2 + 1] = ch == 2 ? s[1] : s[0];
    }
    return got;
  }
};

// ---- KiwiSDR direct (no relay): websocket SND, ADPCM/BE-PCM decode, 12 kHz mono
static volatile double s_kiwiFreq = 7100; static volatile int s_kiwiMode = 1, s_kiwiBw = 2400;
static volatile bool s_kiwiTunePending = false;
void spkKiwiTune(double freqKhz, int mode, int bw) { s_kiwiFreq = freqKhz; s_kiwiMode = mode; s_kiwiBw = bw; s_kiwiTunePending = true; }
struct KiwiSrc : Src {
  WiFiClient c; uint8_t rx[8192]; int rxLen = 0, rxAt = 0;
  uint32_t gen = s_abortGen; uint32_t lastData = 0;
  ~KiwiSrc() override {                          // free the Kiwi slot properly
    if (c.connected()) { uint8_t close[6] = {0x88, 0x80, 0, 0, 0, 0}; c.write(close, 6); }
    c.stop();
    Serial.println("[kiwi] closed");
  }
  int16_t pcm[4096]; int pcmN = 0, pcmAt = 0;
  int adIdx = 0, adPrev = 0; uint32_t lastKeep = 0; bool dead = false;   // too_busy/password: end at once so the player retries
  static const int16_t STEP[89];
  int adOne(int code) {
    static const int8_t IDX[16] = {-1,-1,-1,-1,2,4,6,8,-1,-1,-1,-1,2,4,6,8};
    int step = STEP[adIdx]; adIdx = constrain(adIdx + IDX[code], 0, 88);
    int d = step >> 3; if (code & 1) d += step >> 2; if (code & 2) d += step >> 1; if (code & 4) d += step;
    if (code & 8) d = -d; adPrev = constrain(adPrev + d, -32768, 32767); return adPrev;
  }
  void sendTxt(const String& t) {
    uint8_t mask[4]; for (int i = 0; i < 4; i++) mask[i] = esp_random() & 255;
    uint8_t hdr[4]; int hn = 0; hdr[hn++] = 0x81;
    if (t.length() < 126) hdr[hn++] = 0x80 | t.length();
    else { hdr[hn++] = 0x80 | 126; hdr[hn++] = t.length() >> 8; hdr[hn++] = t.length() & 255; }
    c.write(hdr, hn); c.write(mask, 4);
    for (size_t i = 0; i < t.length(); i++) { uint8_t b = t[i] ^ mask[i % 4]; c.write(&b, 1); }
  }
  String tuneCmd() {
    static const char* M[4] = {"am","lsb","usb","cw"};
    // Passband edges are audio Hz relative to dial. CW must straddle the
    // ~600 Hz pitch (Kiwi default 300..800): the old 0.125/0.3*bw gave
    // 62..150 Hz at bw=500, filtering the signal out - CW went silent.
    int bw = s_kiwiBw, lo, hi;
    switch (s_kiwiMode & 3) {
      case 0: lo = -bw/2; hi = bw/2; break;                       // AM
      case 1: lo = -bw; hi = -100; break;                         // LSB
      case 3: { int w = bw > 1200 ? 1200 : bw; lo = 600 - w/2; hi = 600 + w/2; break; }  // CW pitch 600
      default: lo = 100; hi = bw; break;                          // USB
    }
    char b[128]; snprintf(b, sizeof b, "SET mod=%s low_cut=%d high_cut=%d freq=%.3f",
      M[s_kiwiMode & 3], lo, hi, (double)s_kiwiFreq);
    return b;
  }
  bool open(const String& url, String& err) {  // kiwi://host:port
    rate = 12000;
    String rest = url.substring(7); int colon = rest.indexOf(':');
    String host = colon < 0 ? rest : rest.substring(0, colon);
    int port = colon < 0 ? 8073 : rest.substring(colon + 1).toInt();
    c.setTimeout(6000); lastData = millis();
    if (!c.connect(host.c_str(), port)) { err = "KiwiSDR didn't answer (" + host + ")"; return false; }
    uint8_t key[16]; for (int i = 0; i < 16; i++) key[i] = esp_random() & 255;
    char kb[40] = {0}; size_t kbLen = 0; mbedtls_base64_encode((uint8_t*)kb, sizeof kb, &kbLen, key, 16); kb[kbLen < sizeof kb ? kbLen : sizeof kb - 1] = 0;  // olen must not be null: mbedtls writes through it (Kiwi crash)
    String call = kiwiCfg("call", "AC9HP");
    c.printf("GET /%lu/SND HTTP/1.1\r\nHost: %s:%d\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\nUser-Agent: TheShelf/1.22 (personal, %s)\r\n\r\n",
             (unsigned long)millis(), host.c_str(), port, kb, call.c_str());
    String line = c.readStringUntil('\n');
    if (line.indexOf("101") < 0) { err = "KiwiSDR refused: " + line; return false; }
    while (c.connected()) { line = c.readStringUntil('\n'); if (line.length() <= 1) break; }
    sendTxt("SET auth t=kiwi p=");
    sendTxt("SET ident_user=" + call);
    sendTxt("SET compression=0");
    sendTxt(tuneCmd());
    sendTxt("SET agc=1 hang=0 thresh=-100 slope=6 decay=1000 manGain=50");
    sendTxt("SET squelch=0 max=0");
    Serial.printf("[kiwi] direct %s:%d %.1f kHz\n", host.c_str(), port, (double)s_kiwiFreq);
    return true;
  }
  bool fillRx(int need) {
    while (rxLen - rxAt < need) {
      if (gen != s_abortGen) return false;       // Stop/switch must release the socket
      if (millis() - lastData > 6000) { Serial.println("[kiwi] no data 6s, closing"); return false; }
      if (rxAt > 0) { memmove(rx, rx + rxAt, rxLen - rxAt); rxLen -= rxAt; rxAt = 0; }
      if (rxLen >= (int)sizeof rx) return false;
      int a = c.available();
      if (a > 0) { int r = c.read(rx + rxLen, std::min((int)sizeof rx - rxLen, a)); if (r > 0) { rxLen += r; lastData = millis(); } }
      else { if (!c.connected()) return false; delay(2); }
    }
    return true;
  }
  bool nextFrame() {  // one websocket frame -> pcm[]
    if (!fillRx(2)) return false;
    int op = rx[rxAt] & 0x0F; uint32_t ln = rx[rxAt + 1] & 0x7F; rxAt += 2;
    if (ln == 126) { if (!fillRx(2)) return false; ln = rx[rxAt] << 8 | rx[rxAt + 1]; rxAt += 2; }
    else if (ln == 127) { if (!fillRx(8)) return false; ln = 0; for (int i = 0; i < 8; i++) ln = ln << 8 | rx[rxAt++]; }
    if (ln > 7000) { // skip oversize
      uint32_t left = ln; while (left) { if (!fillRx(1)) return false; int take = std::min<uint32_t>(left, rxLen - rxAt); rxAt += take; left -= take; } return true;
    }
    if (!fillRx(ln)) return false;
    const uint8_t* p = rx + rxAt; rxAt += ln;
    if (op == 8) return false;
    if (ln > 10 && !memcmp(p, "SND", 3)) {
      int flags = p[3]; const uint8_t* d = p + 10; int dn = ln - 10; pcmN = 0;
      if (flags & 0x10) { for (int i = 0; i < dn && pcmN < 4096; i++) { pcm[pcmN++] = adOne(d[i] & 15); if (pcmN < 4096) pcm[pcmN++] = adOne(d[i] >> 4); } }
      else for (int i = 0; i + 1 < dn && pcmN < 4096; i += 2) pcm[pcmN++] = (int16_t)(d[i] << 8 | d[i + 1]);  // BE on wire
      pcmAt = 0;
    } else if (ln > 4 && !memcmp(p, "MSG", 3)) {
      String m((const char*)p + 4, ln - 4);
      int i = m.indexOf("audio_rate=");
      if (i >= 0) sendTxt("SET AR OK in=" + String(m.substring(i + 11).toInt()) + " out=44100");
      i = m.indexOf("audio_adpcm_state=");
      if (i >= 0) { String v = m.substring(i + 18); adIdx = v.toInt(); adPrev = v.substring(v.indexOf(',') + 1).toInt(); }
      if (m.indexOf("too_busy") >= 0 || m.indexOf("password") >= 0) { Serial.printf("[kiwi] %s\n", m.c_str()); dead = true; }
    }
    return true;
  }
  int read(int16_t* out, int maxFrames) override {
    if (dead) return 0;
    if (s_kiwiTunePending) { s_kiwiTunePending = false; sendTxt(tuneCmd()); lastData = millis(); Serial.printf("[kiwi] retune %.1f kHz\n", (double)s_kiwiFreq); }
    if (millis() - lastKeep > 5000) { lastKeep = millis(); sendTxt("SET keepalive"); }
    int n = 0;
    while (n < maxFrames) {
      if (pcmAt >= pcmN) { if (!nextFrame()) break; if (pcmN == 0) continue; }
      int take = std::min(maxFrames - n, pcmN - pcmAt);
      for (int i = 0; i < take; i++) { out[(n + i) * 2] = out[(n + i) * 2 + 1] = pcm[pcmAt + i]; }
      pcmAt += take; n += take;
      if (n >= 256) break;
    }
    return n;
  }
};
const int16_t KiwiSrc::STEP[89] = {7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,73,80,88,97,107,118,130,143,157,173,190,209,230,253,279,307,337,371,408,449,494,544,598,658,724,796,876,963,1060,1166,1282,1411,1552,1707,1878,2066,2272,2499,2749,3024,3327,3660,4026,4428,4871,5358,5894,6484,7132,7845,8630,9493,10442,11487,12635,13899,15289,16818,18500,20350,22385,24623,27086,29794,32767};

// ---- MP3
struct Mp3Src : Src {
  SpkReader* f = nullptr; HMP3Decoder dec = nullptr;
  uint8_t* in = nullptr; int inLeft = 0; uint8_t* inPtr = nullptr; bool eof = false;
  int16_t pcm[1152 * 2]; int pcmFrames = 0, pcmAt = 0, chans = 2;
  static const int IN = 8192;
  ~Mp3Src() override { if (dec) MP3FreeDecoder(dec); free(in); delete f; }
  void refill() {
    if (eof) return;
    if (inLeft > 0 && inPtr != in) memmove(in, inPtr, inLeft);
    inPtr = in;
    int n = f->read(in + inLeft, IN - inLeft);
    if (n <= 0) eof = true; else inLeft += n;
  }
  bool frame() {                                    // decode one frame into pcm; false at the end
    for (int tries = 0; tries < 2000; tries++) {
      if (inLeft < 2048) refill();
      if (inLeft <= 0) return false;
      int off = MP3FindSyncWord(inPtr, inLeft);
      if (off < 0) { inLeft = 0; if (eof) return false; continue; }
      inPtr += off; inLeft -= off;
      if (inLeft < 2048 && !eof) refill();
      int e = MP3Decode(dec, &inPtr, &inLeft, pcm, 0);
      if (e == ERR_MP3_NONE) {
        MP3FrameInfo fi; MP3GetLastFrameInfo(dec, &fi);
        if (fi.samprate < 8000 || fi.samprate > 48000 || fi.nChans < 1 || fi.nChans > 2 || fi.outputSamps <= 0) {
          if (inLeft > 0) { inPtr++; inLeft--; } continue;   // false sync: resync, don't emit static
        }
        chans = fi.nChans; pcmFrames = fi.outputSamps / (fi.nChans ? fi.nChans : 1); pcmAt = 0;
        if (fi.samprate) rate = fi.samprate;
        return pcmFrames > 0;
      }
      if (e == ERR_MP3_INDATA_UNDERFLOW || e == ERR_MP3_MAINDATA_UNDERFLOW) { if (eof && e == ERR_MP3_INDATA_UNDERFLOW) return false; if (!eof) refill(); continue; }
      if (inLeft > 0) { inPtr++; inLeft--; }       // bad frame: step past it
    }
    return false;
  }
  bool open(SpkReader* reader, String& err) {
    f = reader;
    if (!f) { err = "can't open it"; return false; }
    in = (uint8_t*)heap_caps_malloc(IN, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!in) in = (uint8_t*)heap_caps_malloc(IN, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);   // low internal heap must not silence playback
    dec = MP3InitDecoder();
    if (!in || !dec) { err = "out of memory opening MP3"; return false; }
    // Stream-safe (3.6.31): never consume bytes we can't seek back over.
    // Old code read 10 bytes then seek()ed; HttpReader seek fails, so radio
    // lost its first bytes and decoded garbled/static frames.
    inPtr = in; inLeft = 0; refill();
    uint32_t skip = 0;
    if (inLeft >= 10 && !memcmp(in, "ID3", 3))
      skip = 10 + ((in[6] & 0x7F) << 21 | (in[7] & 0x7F) << 14 | (in[8] & 0x7F) << 7 | (in[9] & 0x7F));
    while (skip > 0) {
      int k = std::min<int>(skip, inLeft);
      inPtr += k; inLeft -= k; skip -= k;
      if (skip && inLeft == 0) { refill(); if (inLeft == 0) break; }
    }
    if (!frame()) { err = "not an MP3 it can play"; return false; }
    MP3FrameInfo fi; MP3GetLastFrameInfo(dec, &fi);
    Serial.printf("[speaker] MP3 %d Hz %d ch %d bps\n", fi.samprate, fi.nChans, fi.bitrate);
    bitrate = fi.bitrate; dataStart = skip;
    if (fi.bitrate > 0 && f->size() > skip) lenMs = (uint32_t)((uint64_t)(f->size() - skip) * 8000 / fi.bitrate);
    return true;
  }
  int bitrate = 0; uint32_t dataStart = 0;
  bool seekMs(uint32_t ms) override {   // byte-seek by bitrate (exact enough for chapters)
    if (!bitrate || !f->size()) return false;
    uint64_t pos = dataStart + (uint64_t)ms * bitrate / 8000;
    if (pos >= f->size()) return false;
    if (!f->seek(pos)) return false;
    inPtr = in; inLeft = 0; pcmFrames = 0; pcmAt = 0; eof = false;
    frames = (uint64_t)ms * rate / 1000;
    return true;
  }
  int read(int16_t* out, int maxFrames) override {
    int n = 0;
    while (n < maxFrames) {
      if (pcmAt >= pcmFrames && !frame()) break;
      int k = std::min(maxFrames - n, pcmFrames - pcmAt);
      for (int i = 0; i < k; i++) {
        if (chans == 2) { out[(n + i) * 2] = pcm[(pcmAt + i) * 2]; out[(n + i) * 2 + 1] = pcm[(pcmAt + i) * 2 + 1]; }
        else out[(n + i) * 2] = out[(n + i) * 2 + 1] = pcm[pcmAt + i];
      }
      n += k; pcmAt += k;
    }
    return n;
  }
};

// ---- Opus in Ogg (the web upload page converts songs to this; libopus decoder, 48 kHz)
struct OpusSrc : Src {
  SpkReader* f = nullptr; OpusDecoder* dec = nullptr; OpusOgg ogg;
  int chans = 2, preskip = 0; float gain = 1.0f;
  int16_t* pcm = nullptr; int pcmFrames = 0, pcmAt = 0;   // up to 120 ms at 48 kHz
  std::vector<uint8_t> pkt;
  ~OpusSrc() override { if (dec) opus_decoder_destroy(dec); free(pcm); delete f; }
  bool frame() {
    for (;;) {
      if (!ogg.nextPacket(pkt, true)) return false;
      if (pkt.empty()) continue;
      int n = opus_decode(dec, pkt.data(), pkt.size(), pcm, 5760, 0);
      if (n < 0) { Serial.printf("[speaker] Opus decode error %d\n", n); continue; }
      pcmFrames = n; pcmAt = 0;
      if (preskip > 0) { int k = std::min(preskip, pcmFrames); pcmAt += k; preskip -= k; }
      if (gain != 1.0f) for (int i = 0; i < pcmFrames * chans; i++) {
        int v = (int)(pcm[i] * gain); pcm[i] = v > 32767 ? 32767 : v < -32768 ? -32768 : (int16_t)v;
      }
      if (pcmAt < pcmFrames) return true;
    }
  }
  bool open(SpkReader* reader, String& err) {
    f = reader;
    if (!f) { err = "can't open it"; return false; }
    ogg.readFn = [this](uint8_t* b, int n) { return f->read(b, n); };
    if (f->size() > 27) {   // length from the last Ogg page's granule (48 kHz samples), if seekable
      uint64_t tail = std::min<uint64_t>(f->size(), 65536);
      if (f->seek(f->size() - tail)) {
        std::vector<uint8_t> b(tail);
        int got = f->read(b.data(), tail);
        for (int i = got - 27; i >= 0; i--) if (!memcmp(b.data() + i, "OggS", 4)) {
          uint64_t g = 0; for (int k = 0; k < 8; k++) g |= (uint64_t)b[i + 6 + k] << (8 * k);
          if (g && g != ~(uint64_t)0) lenMs = (uint32_t)(g / 48);
          break;
        }
      }
      f->seek(0);
    }
    if (!ogg.nextPacket(pkt, true) || pkt.size() < 19 || memcmp(pkt.data(), "OpusHead", 8)) {
      err = "not an Opus file it can play"; return false;
    }
    chans = pkt[9];
    preskip = pkt[10] | pkt[11] << 8;
    int gainQ8 = (int16_t)(pkt[16] | pkt[17] << 8);
    if (gainQ8) gain = powf(10.0f, gainQ8 / 512.0f / 20.0f);
    if (chans < 1 || chans > 2) { err = "Opus with more than 2 channels can't play"; return false; }
    if (!ogg.nextPacket(pkt, false)) { err = "broken Opus file"; return false; }   // OpusTags (cover skipped)
    pcm = (int16_t*)heap_caps_malloc(5760 * 2 * 2, MALLOC_CAP_SPIRAM);
    int e = 0;
    dec = opus_decoder_create(48000, chans, &e);
    if (!pcm || !dec) { err = "out of memory"; return false; }
    rate = 48000;
    if (!frame()) { err = "not an Opus file it can play"; return false; }
    Serial.printf("[speaker] Opus 48000 Hz %d ch preskip %d\n", chans, preskip);
    return true;
  }
  int read(int16_t* out, int maxFrames) override {
    int n = 0;
    while (n < maxFrames) {
      if (pcmAt >= pcmFrames && !frame()) break;
      int k = std::min(maxFrames - n, pcmFrames - pcmAt);
      for (int i = 0; i < k; i++) {
        if (chans == 2) { out[(n + i) * 2] = pcm[(pcmAt + i) * 2]; out[(n + i) * 2 + 1] = pcm[(pcmAt + i) * 2 + 1]; }
        else out[(n + i) * 2] = out[(n + i) * 2 + 1] = pcm[pcmAt + i];
      }
      n += k; pcmAt += k;
    }
    return n;
  }
};

// ---- MIDI: the synthesiser from TidyOS Pro (p4_board.cpp)
struct MEv { uint32_t at; uint8_t kind, ch, a, b; };     // kind 0 note off, 1 note on, 2 program, 3 controller
static uint32_t rdVar(const uint8_t* d, size_t len, size_t& i) {
  uint32_t v = 0;
  for (int k = 0; k < 4 && i < len; ++k) { uint8_t c = d[i++]; v = v << 7 | (c & 0x7F); if (!(c & 0x80)) break; }
  return v;
}
static uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static bool parseMidi(const uint8_t* d, size_t len, std::vector<MEv>& ev, uint32_t& lenSamples, String& err) {
  if (len < 14 || memcmp(d, "MThd", 4)) { err = "not a MIDI file"; return false; }
  uint32_t hl = be32(d + 4);
  int ntr = d[10] << 8 | d[11];
  int div = d[12] << 8 | d[13];
  if (div & 0x8000 || div == 0) div = 480;
  struct TEv { uint32_t tick; uint8_t kind, ch, a, b; uint32_t tempo; };
  std::vector<TEv> all;
  size_t pos = 8 + hl;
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
      if (st == 0xFF) {
        if (i >= end) break;
        uint8_t type = d[i++];
        uint32_t ml = rdVar(d, end, i);
        if (type == 0x51 && ml >= 3 && i + 3 <= end) all.push_back({ tick, 9, 0, 0, 0, (uint32_t)d[i] << 16 | d[i + 1] << 8 | d[i + 2] });
        if (type == 0x2F) { i = end; break; }
        i += ml;
        continue;
      }
      if (st == 0xF0 || st == 0xF7) { uint32_t sl = rdVar(d, end, i); i += sl; continue; }
      if (st < 0x80) break;
      run = st;
      uint8_t hi = st & 0xF0, ch = st & 0x0F;
      int nd = (hi == 0xC0 || hi == 0xD0) ? 1 : 2;
      if (i + nd > end) break;
      uint8_t a = d[i], b = nd == 2 ? d[i + 1] : 0;
      i += nd;
      if (hi == 0x90 && b > 0) all.push_back({ tick, 1, ch, a, b, 0 });
      else if (hi == 0x80 || (hi == 0x90 && b == 0)) all.push_back({ tick, 0, ch, a, 0, 0 });
      else if (hi == 0xC0) all.push_back({ tick, 2, ch, a, 0, 0 });
      else if (hi == 0xB0) all.push_back({ tick, 3, ch, a, b, 0 });
    }
    pos = pos + 8 + tl;
  }
  if (all.empty()) { err = "no notes in it"; return false; }
  std::stable_sort(all.begin(), all.end(), [](const TEv& x, const TEv& y) { return x.tick != y.tick ? x.tick < y.tick : (x.kind == 9) > (y.kind == 9); });
  double us = 0, usPerTick = 500000.0 / div;
  uint32_t lastTick = 0;
  ev.reserve(all.size());
  for (auto& e : all) {
    us += (double)(e.tick - lastTick) * usPerTick;
    lastTick = e.tick;
    if (e.kind == 9) { usPerTick = (double)e.tempo / div; continue; }
    ev.push_back({ (uint32_t)(us * MIDI_SR / 1000000.0), e.kind, e.ch, e.a, e.b });
  }
  lenSamples = (ev.empty() ? 0 : ev.back().at) + MIDI_SR;
  return true;
}

static float s_waveBright[1024], s_waveSoft[1024];
struct Voice { bool on = false, held = false; uint8_t ch = 0, note = 0; uint32_t ph = 0, inc = 0; float amp = 0, env = 0, rel = 0, dec = 0, sus = 0; uint8_t stage = 0; bool soft = false, noise = false; uint32_t lfsr = 1; };
static Voice s_v[24];
static uint8_t s_prog[16], s_chVol[16];
static void synthReset() { for (auto& v : s_v) v = Voice(); for (int c = 0; c < 16; ++c) { s_prog[c] = 0; s_chVol[c] = 100; } }
static bool sustained(uint8_t prog) { return (prog >= 16 && prog <= 23) || (prog >= 40 && prog <= 79) || (prog >= 88 && prog <= 95); }
static void noteOn(uint8_t ch, uint8_t note, uint8_t vel) {
  Voice* v = nullptr;
  for (auto& x : s_v) if (!x.on) { v = &x; break; }
  if (!v) { v = &s_v[0]; for (auto& x : s_v) if (x.env < v->env) v = &x; }
  *v = Voice();
  v->on = true; v->held = true; v->ch = ch; v->note = note;
  v->noise = ch == 9;
  float f = 440.0f * powf(2.0f, (note - 69) / 12.0f);
  v->inc = (uint32_t)(f / MIDI_SR * 4294967296.0);
  v->amp = (vel / 127.0f) * (s_chVol[ch] / 127.0f) * 0.40f;
  v->soft = sustained(s_prog[ch]) || (s_prog[ch] >= 32 && s_prog[ch] <= 39);
  v->sus = sustained(s_prog[ch]) ? 0.7f : 0.0f;
  float decaySec = v->noise ? (note > 45 ? 0.06f : 0.18f) : v->sus > 0 ? 0.3f : (note < 48 ? 1.6f : note < 72 ? 1.1f : 0.7f);
  v->dec = expf(-1.0f / (decaySec * MIDI_SR));
  v->rel = expf(-1.0f / (0.12f * MIDI_SR));
  v->stage = 0;
}
static void noteOff(uint8_t ch, uint8_t note) { for (auto& v : s_v) if (v.on && v.held && v.ch == ch && v.note == note) { v.held = false; v.stage = 2; } }
static void render(int16_t* out, int frames) {
  for (int i = 0; i < frames; ++i) {
    float mix = 0;
    for (auto& v : s_v) {
      if (!v.on) continue;
      if (v.stage == 0) { v.env += 1.0f / (0.004f * MIDI_SR); if (v.env >= 1) { v.env = 1; v.stage = 1; } }
      else if (v.stage == 1) v.env = v.sus + (v.env - v.sus) * v.dec;
      else { v.env *= v.rel; if (v.env < 0.0005f) { v.on = false; continue; } }
      if (v.stage == 1 && v.sus == 0 && v.env < 0.0005f) { v.on = false; continue; }
      float s;
      if (v.noise) { v.lfsr ^= v.lfsr << 13; v.lfsr ^= v.lfsr >> 17; v.lfsr ^= v.lfsr << 5; s = ((int32_t)v.lfsr >> 16) / 32768.0f; }
      else { s = (v.soft ? s_waveSoft : s_waveBright)[v.ph >> 22]; v.ph += v.inc; }
      mix += s * v.env * v.amp;
    }
    mix *= 0.9f;
    mix = mix > 1 ? 1 : mix < -1 ? -1 : mix;
    int16_t o = (int16_t)(mix * 32000);
    out[i * 2] = o; out[i * 2 + 1] = o;
  }
}
struct MidiSrc : Src {
  std::vector<MEv> ev; size_t idx = 0; uint32_t lenSamples = 0;
  bool open(SpkReader* reader, String& err) {
    std::unique_ptr<SpkReader> f(reader);
    if (!f) { err = "can't open it"; return false; }
    size_t n = (size_t)f->size();
    if (n < 14 || n > 4 * 1024 * 1024) { err = "too big or empty"; return false; }
    uint8_t* b = (uint8_t*)heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
    if (!b) { err = "out of memory"; return false; }
    bool ok = f->read(b, n) == (int)n && parseMidi(b, n, ev, lenSamples, err);
    if (!ok && !err.length()) err = "couldn't read it";
    free(b);
    rate = MIDI_SR;
    lenMs = (uint32_t)((uint64_t)lenSamples * 1000 / MIDI_SR);
    synthReset();
    return ok;
  }
  int read(int16_t* out, int maxFrames) override {
    if (frames >= lenSamples) return 0;
    uint32_t end = frames + maxFrames;
    while (idx < ev.size() && ev[idx].at < end) {
      const MEv& e = ev[idx++];
      if (e.kind == 1) noteOn(e.ch, e.a, e.b);
      else if (e.kind == 0) noteOff(e.ch, e.a);
      else if (e.kind == 2) s_prog[e.ch] = e.a;
      else if (e.kind == 3 && e.a == 7) s_chVol[e.ch] = e.b;
      else if (e.kind == 3 && (e.a == 123 || e.a == 120)) for (auto& v : s_v) if (v.ch == e.ch) v.stage = 2;
    }
    render(out, maxFrames);
    return maxFrames;
  }
};

// ------------------------------------------------------------ the player
static std::mutex s_mx;
static std::vector<String> s_list;                  // the songs
static std::vector<int> s_order;                    // the order they play in
static int s_at = -1;                               // where in s_order; -1: stopped
static bool s_shuffle = false;
static volatile bool s_paused = false;
static volatile int s_cmd = 0;                      // 1: (re)start the song at s_at, 2: stop
static volatile uint32_t s_changed = 1;
static volatile bool s_toneActive = false;          // Morse sidetone task owns amp/I2S (player idle must not amp-off)
static String s_title, s_lastErr;
static volatile uint32_t s_posMs = 0, s_lenMs = 0;
static volatile uint32_t s_heartbeatMs = 0;         // player task loop stamp (watchdog in spkTick)
static volatile uint32_t s_cmdAtMs = 0;             // when the current start command was queued
static volatile bool s_opening = false;
static volatile bool s_loopList = false;   // games music: wrap playlist
static volatile bool s_gameMusic = false;  // current playlist is games music
static volatile int s_sfxReq = -1;         // arcade SFX queued for the mixer             // start queued, first audio not out yet
static volatile bool s_stuckReported = false;
static String titleOf(const String& p);   // defined below
// Queue a (re)start and show the song name at once: the bar used to sit on
// "Music / 0:00" until the player finished opening, so a wedged open looked
// like nothing had been tapped. Caller holds s_mx (or accepts the race on
// s_title, which only the player also writes under s_mx).
static void queueStartLocked() {
  s_cmdAtMs = millis(); s_opening = true; s_stuckReported = false;
  s_posMs = 0; s_lenMs = 0; s_lastErr = "";
  if (s_at >= 0 && s_at < (int)s_order.size() && s_order[s_at] < (int)s_list.size())
    s_title = s_titleOverride.length() ? s_titleOverride : titleOf(s_list[s_order[s_at]]);
  s_cmd = 1; s_changed++;
}
static void spkWatchdog() {   // loop task: never leave a silent 0:00
  if (s_at < 0 || s_paused || s_stuckReported) return;
  uint32_t now = millis();
  bool openingStuck = s_opening && s_cmdAtMs && now - s_cmdAtMs > 6000;
  bool taskStuck = s_heartbeatMs && now - s_heartbeatMs > 6000 && s_cmdAtMs && now - s_cmdAtMs > 6000;
  if (!openingStuck && !taskStuck) return;
  s_stuckReported = true;
  Serial.printf("[speaker] STUCK opening=%d heartbeat %lu ms ago heap %u internal %u\n",
                (int)s_opening, (unsigned long)(now - s_heartbeatMs),
                (unsigned)ESP.getFreeHeap(), (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
  esp_rom_printf("[speaker] STUCK opening=%d heartbeat %lu ms ago\n",
                 (int)s_opening, (unsigned long)(now - s_heartbeatMs));
  { std::lock_guard<std::mutex> lk(s_mx);
    s_lastErr = "stream slow to open - retrying"; spkAbort(); }   // 3.6.71: auto-recover, no manual Stop/Play
  s_changed++;
}
static volatile uint32_t s_pendingSeekMs = 0;
static volatile uint8_t s_viz[16] = {0};
void spkVizLevels(uint8_t out[16]) { for (int i = 0; i < 16; i++) out[i] = s_viz[i]; }
// 16 level bars from one PCM block: segment RMS with a cheap treble tilt (diff energy),
// peak-decay smoothing. No FFT: ~512 mults per block, negligible next to MP3 decode.
static void vizUpdate(const int16_t* buf, int frames) {
  for (int b = 0; b < 16; b++) {
    int lo = frames * b / 16, hi = frames * (b + 1) / 16;
    uint32_t acc = 0; int prev = 0;
    for (int i = lo; i < hi; i++) {
      int v = (buf[i * 2] + buf[i * 2 + 1]) / 2;
      int d = v - prev; prev = v;
      acc += (uint32_t)((v * v) >> 8) + (uint32_t)((d * d) >> (12 - b / 2 > 4 ? 12 - b / 2 : 4));
    }
    uint32_t rms = hi > lo ? acc / (hi - lo) : 0;
    int lvl = 0; while (rms > 64 && lvl < 255) { rms >>= 1; lvl += 32; }   // log-ish scale
    if (lvl > 255) lvl = 255;
    int old = s_viz[b];
    s_viz[b] = lvl > old ? lvl : (old * 3 + lvl) / 4;                      // fast attack, smooth decay
  }
}

static String ext(const String& n) { int d = n.lastIndexOf('.'); String e = d >= 0 ? n.substring(d + 1) : ""; e.toLowerCase(); return e; }
bool spkCanPlay(const String& n) { String e = ext(n); return e == "mp3" || e == "opus" || e == "wav" || e == "mid" || e == "midi"; }
static String titleOf(const String& p) { String t = p.substring(p.lastIndexOf('/') + 1); int d = t.lastIndexOf('.'); return d > 0 ? t.substring(0, d) : t; }

static int s_codecCur = 0;
static void codecRate(int rate) {
  if (rate == s_codecCur) return;
  int cur = s_codecCur; (void)cur;
  s_codecCur = rate;
  s_i2s.configureTX(rate, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
  if (s_codec) { p4lcd::I2CGuard g; es8311_sample_frequency_config(s_codec, rate * 256, rate); }
}

static volatile uint32_t s_listEnds = 0;           // playlists that played to their end (not stopped)
static volatile bool s_finiteUrls = false;          // spkPlayUrls: whole files (TTS chunks) - an end is the end, not a drop
static int s_streamRetries = 0;                     // consecutive HTTP radio restarts (3.6.69)
static uint32_t s_streamGoodSince = 0;
static String altStreamUrl(const String& path, int attempt) {
  // SomaFM runs ice1..ice3 mirrors of the same mount: rotate on retry.
  // After two HTTPS tries, drop to plain http icecast (3.6.71): TLS heap/
  // handshake failures must not silence radio when http works.
  String u = path;
  int i = u.indexOf("ice");
  if (u.indexOf("somafm.com") > 0 && i > 0 && u[i + 3] >= '1' && u[i + 3] <= '3')
    u[i + 3] = char('1' + (attempt % 3));
  if (attempt >= 2 && u.startsWith("https://")) u = "http://" + u.substring(8);
  return u;
}
static int s_kiwiRetries = 0;                       // consecutive Kiwi restarts without 10 s of good audio
static uint32_t s_kiwiGoodSince = 0;
static bool curIsKiwi() { std::lock_guard<std::mutex> lk(s_mx);
  return s_at >= 0 && s_at < (int)s_order.size() && s_list[s_order[s_at]].startsWith("kiwi://"); }
bool spkIsKiwi() { return curIsKiwi(); }
static void playerTask(void*) {
  const int N = 512;
  int16_t* buf = (int16_t*)heap_caps_malloc(N * 4, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
  if (!buf) buf = (int16_t*)malloc(N * 4);
  if (!buf) { Serial.println("[speaker] no PCM buffer"); vTaskDelete(nullptr); }
  Src* src = nullptr;
  bool ampOn = false;
  int failures = 0;
  for (;;) {
    s_heartbeatMs = millis();
    int cmd = s_cmd;
    if (cmd) {
      s_cmd = 0;
      delete src; src = nullptr;                 // Kiwi/HTTP socket closed by dtor
      codecRate(44100);                          // never leave I2S/codec at Kiwi's 12 kHz
      String path;
      { std::lock_guard<std::mutex> lk(s_mx); if (cmd == 1 && s_at >= 0 && s_at < (int)s_order.size()) path = s_list[s_order[s_at]]; }
      if (cmd == 1 && path.length()) {
        String e = ext(path), err;
        Serial.printf("[speaker] opening %s (heap %u, internal %u)\n", path.c_str(),
                      (unsigned)ESP.getFreeHeap(),
                      (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        esp_rom_printf("[speaker] opening %s\n", path.c_str());
        Src* s = nullptr;
        SpkReader* reader = nullptr;
        if (path.startsWith("kiwi://")) { auto* k = new KiwiSrc(); if (k->open(path, err)) s = k; else delete k; }
        else if (path.startsWith("http://") || path.startsWith("https://")) {
          auto* hr = new HttpReader(); if (hr->open(altStreamUrl(path, s_streamRetries), err)) { reader = hr; e = path.indexOf(".wav") >= 0 ? "wav" : "mp3"; } else delete hr;
        }
        else if (path.startsWith("smb:")) reader = smbOpenReader(path.substring(4), err);
        else { auto* lr = new LocalReader(); if (lr->open(path, err)) reader = lr; else delete lr; }
        if (reader) {
          if (e == "mp3") { auto* m = new Mp3Src(); if (m->open(reader, err)) s = m; else delete m; }
          else if (e == "opus") { auto* o = new OpusSrc(); if (o->open(reader, err)) s = o; else delete o; }
          else if (e == "wav") { auto* w = new WavSrc(); if (w->open(reader, err)) s = w; else delete w; }
          else if (e == "mid" || e == "midi" || e == "kar") { auto* m = new MidiSrc(); if (m->open(reader, err)) s = m; else delete m; }
          else err = "speaker plays MP3/Opus/WAV/MIDI; ." + e + " plays in the web page";
        }
        { std::lock_guard<std::mutex> lk(s_mx); s_title = s_titleOverride.length() ? s_titleOverride : titleOf(path); s_lastErr = s ? "" : err; }
        if (s) { failures = 0; src = s; codecRate(src->rate); s_lenMs = src->lenMs; s_posMs = 0; s_opening = false;
          Serial.printf("[speaker] playing %s rate %d len %lu ms\n", path.c_str(), src->rate, (unsigned long)s_lenMs);
          if (s_pendingSeekMs) { if (src->seekMs(s_pendingSeekMs)) s_posMs = s_pendingSeekMs; s_pendingSeekMs = 0; } }
        else {
          Serial.printf("[speaker] can't play %s: %s\n", path.c_str(), err.c_str());
          if ((path.startsWith("http://") || path.startsWith("https://")) && s_streamRetries < 8 && !s_cmd) {
            // Radio must not die on one refused connect (Wayne 2026-12-21:
            // SomaFM played, then "stream didn't answer" and silence).
            // Backoff 1.5/3/6/12/20s, rotate SomaFM mirror, keep error visible.
            int waitS = s_streamRetries < 1 ? 2 : s_streamRetries < 2 ? 3 : s_streamRetries < 3 ? 6 : s_streamRetries < 5 ? 12 : 20;
            s_streamRetries++;
            { std::lock_guard<std::mutex> lk(s_mx); s_lastErr = err + " - retry " + String(s_streamRetries) + "/8"; }
            Serial.printf("[radio] retry %d/8 in %d s (%s)\n", s_streamRetries, waitS, err.c_str());
            for (int i = 0; i < waitS * 20 && !s_cmd; i++) vTaskDelay(pdMS_TO_TICKS(50));
            if (!s_cmd) { std::lock_guard<std::mutex> lk(s_mx); queueStartLocked(); }
          } else if (path.startsWith("kiwi://") && s_kiwiRetries < 5) {   // slot may not be free yet after a switch: retry, don't give up
            s_kiwiRetries++;
            Serial.printf("[kiwi] retry %d/5 in 1.5 s\n", s_kiwiRetries);
            for (int i = 0; i < 30 && !s_cmd; i++) vTaskDelay(pdMS_TO_TICKS(50));
            if (!s_cmd) { std::lock_guard<std::mutex> lk(s_mx); queueStartLocked(); }
          } else {
            // Cap consecutive failures (3.6.69): rapid-skipping 271 songs on
            // FR_DISK_ERR ended in abort(). Stop after 5, keep error visible.
            if (++failures >= 5) {
              std::lock_guard<std::mutex> lk(s_mx);
              s_lastErr = err + " (stopped after 5 failures)";
              s_at = -1; s_opening = false;
              Serial.printf("[speaker] stopping after %d consecutive failures\n", failures);
            } else {
              vTaskDelay(pdMS_TO_TICKS(250));   // let the card settle between skips
              std::lock_guard<std::mutex> lk(s_mx);
              if (s_at + 1 < (int)s_order.size()) { s_at++; queueStartLocked(); }
              else { s_at = -1; s_opening = false; }
            }
          }
        }
      } else { std::lock_guard<std::mutex> lk(s_mx); s_at = -1; s_opening = false; }
      s_changed++;
    }
    if (!src || s_paused) { for (int i = 0; i < 16; i++) s_viz[i] = s_viz[i] * 3 / 4;
      if (ampOn && !s_toneActive) {                  // settle on silence, then the amplifier off (no hiss);
                                                     // never while a Morse tone owns the speaker (it stops
                                                     // the player first, and this idle pass used to write
                                                     // silence + amp LOW over the tone: Callsign Copy silent)
        memset(buf, 0, N * 4);
        for (int k = 0; k < 6; ++k) s_i2s.write((uint8_t*)buf, N * 4);
        digitalWrite(PIN_AMP, LOW); ampOn = false;
      }
      vTaskDelay(pdMS_TO_TICKS(20));
      continue;
    }
    if (!ampOn && !s_muted) { digitalWrite(PIN_AMP, HIGH); ampOn = true; delay(20); }
    if (ampOn && s_muted) { digitalWrite(PIN_AMP, LOW); ampOn = false; }
    int n = src->read(buf, N);
    if (n > 0 && curIsKiwi()) { if (!s_kiwiGoodSince) s_kiwiGoodSince = millis();
      if (millis() - s_kiwiGoodSince > 10000) s_kiwiRetries = 0; }
    if (n > 0 && s_streamRetries) { if (!s_streamGoodSince) s_streamGoodSince = millis();
      if (millis() - s_streamGoodSince > 10000) { s_streamRetries = 0; s_streamGoodSince = 0; } }
    if (n <= 0) {                                    // the end of this song: on to the next, or stop
      bool wasKiwi = curIsKiwi();
      bool wasHttp = false;
      { std::lock_guard<std::mutex> lk(s_mx);
        wasHttp = s_at >= 0 && s_at < (int)s_order.size() &&
                  (s_list[s_order[s_at]].startsWith("http://") || s_list[s_order[s_at]].startsWith("https://")); }
      delete src; src = nullptr; s_kiwiGoodSince = 0; s_streamGoodSince = 0;
      if (s_cmd) continue;                           // a stop/switch is queued: let it win
      if (wasHttp && !s_finiteUrls && s_streamRetries < 8) {   // radio stream dropped/underran: reconnect w/ backoff
                                                     // (not Read aloud: each chunk ends normally, and >10 s of play
                                                     // reset the retry count, so chunk 1 replayed forever)
        int waitS = s_streamRetries < 1 ? 2 : s_streamRetries < 2 ? 3 : s_streamRetries < 3 ? 6 : s_streamRetries < 5 ? 12 : 20;
        s_streamRetries++;
        { std::lock_guard<std::mutex> lk(s_mx); s_lastErr = "stream dropped - retry " + String(s_streamRetries) + "/8"; }
        Serial.printf("[radio] stream ended, retry %d/8 in %d s\n", s_streamRetries, waitS);
        for (int i = 0; i < waitS * 20 && !s_cmd; i++) vTaskDelay(pdMS_TO_TICKS(50));
        if (!s_cmd) { std::lock_guard<std::mutex> lk(s_mx); queueStartLocked(); continue; }
        continue;
      }
      if (wasKiwi && s_kiwiRetries < 5) {            // Kiwi dropped (too_busy, retune pause, network): reconnect
        s_kiwiRetries++;
        Serial.printf("[kiwi] stream ended, retry %d/5 in 1.5 s\n", s_kiwiRetries);
        for (int i = 0; i < 30 && !s_cmd; i++) vTaskDelay(pdMS_TO_TICKS(50));
        if (!s_cmd) { std::lock_guard<std::mutex> lk(s_mx); queueStartLocked(); continue; }
        continue;
      }
      std::lock_guard<std::mutex> lk(s_mx);
      if (s_at + 1 < (int)s_order.size()) { s_at++; queueStartLocked(); }
      else if (s_loopList && !s_order.empty()) { s_at = 0; queueStartLocked(); }
      else { s_at = -1; s_opening = false; s_changed++; s_listEnds++; }
      continue;
    }
    vizUpdate(buf, n);
    if (digiActive()) digiFeed(buf, n, src->rate);
    { // arcade SFX mixed over whatever is playing (games music)
      static int sfxKind = -1, sfxPos = 0, sfxLen = 0; static float sfxPh = 0; static uint32_t sfxLfsr = 22222;
      if (s_sfxReq >= 0) { sfxKind = s_sfxReq; s_sfxReq = -1; sfxPos = 0; sfxPh = 0;
        sfxLen = src->rate * (sfxKind == 3 ? 320 : sfxKind >= 4 ? 420 : 140) / 1000; }
      if (sfxKind >= 0 && sfxPos < sfxLen) {
        for (int i = 0; i < n && sfxPos < sfxLen; i++, sfxPos++) {
          float t = (float)sfxPos / sfxLen, f = 880, v;
          switch (sfxKind) {
            case 0: f = 880 + 440 * t; break;                       // blip
            case 1: f = t < 0.4f ? 988 : 1319; break;               // coin
            case 2: f = 1600 - 1400 * t; break;                     // zap
            case 4: f = 523 * powf(2.0f, (int)(t * 4) * 4 / 12.0f); break; // win arp
            case 5: f = 392 * powf(2.0f, -(int)(t * 4) * 3 / 12.0f); break; // lose
            case 6: f = 300 + 900 * t * t; break;                   // jump
            default: f = 200; break;                                // boom/hit noise
          }
          if (sfxKind == 3 || sfxKind == 7) {
            sfxLfsr ^= sfxLfsr << 13; sfxLfsr ^= sfxLfsr >> 17; sfxLfsr ^= sfxLfsr << 5;
            v = ((int32_t)sfxLfsr >> 16) / 32768.0f;
          } else { sfxPh += f / src->rate; v = sinf(sfxPh * 6.28318f) > 0 ? 0.55f : -0.55f; } // square-ish
          float env = (1.0f - t) * 0.34f;
          int32_t m = (int32_t)(v * env * 32000);
          for (int c = 0; c < 2; c++) {
            int32_t o = buf[i * 2 + c] + m;
            buf[i * 2 + c] = (int16_t)(o > 32767 ? 32767 : o < -32768 ? -32768 : o);
          }
        }
        if (sfxPos >= sfxLen) sfxKind = -1;
      }
    }
    codecRate(src->rate);                            // (an MP3 can change rate part way)
    s_i2s.write((uint8_t*)buf, n * 4);
    src->frames += n;
    s_posMs = (uint32_t)(src->frames * 1000 / src->rate);
    { static uint32_t lastSave = 0;
      if (millis() - lastSave > 10000) { lastSave = millis();
        std::lock_guard<std::mutex> lk(s_mx);
        if (s_at >= 0 && s_at < (int)s_order.size()) {
          String cur = s_list[s_order[s_at]];
          if (cur.startsWith("/Books/LibriVox/")) {
            // Deferred to spkTick() on the loop task: this player task's stack
            // is in PSRAM, and an NVS (flash) write disables the PSRAM cache.
            s_lvDir = cur.substring(0, cur.lastIndexOf('/'));
            s_lvIdx = s_order[s_at]; s_lvPos = s_posMs; s_lvPending = true;
          }
        } } }
  }
}

static void codecVolume() {
  if (!s_codec) return;
  p4lcd::I2CGuard g;
  es8311_voice_volume_set(s_codec, s_muted ? 0 : s_vol, nullptr);
}

bool spkBegin() {
  pinMode(PIN_AMP, OUTPUT);
  digitalWrite(PIN_AMP, LOW);
  for (int i = 0; i < 1024; ++i) {
    float a = i * 2.0f * (float)M_PI / 1024;
    s_waveBright[i] = (sinf(a) + 0.35f * sinf(2 * a) + 0.15f * sinf(3 * a) + 0.05f * sinf(4 * a)) / 1.4f;
    s_waveSoft[i] = (sinf(a) + 0.12f * sinf(3 * a)) / 1.08f;
  }
  s_i2s.setPins(PIN_BCLK, PIN_LRCK, PIN_DOUT, PIN_DIN, PIN_MCLK);   // DIN: ES7210 mics
  if (!s_i2s.begin(I2S_MODE_STD, 44100, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO)) { s_err = "I2S didn't start"; s_changed++; return false; }
  {
    p4lcd::I2CGuard g;
    s_codec = es8311_create(0, ES8311_ADDRRES_0);
    if (!s_codec) { s_err = "no ES8311 codec"; s_changed++; return false; }
    es8311_clock_config_t ck = {};
    ck.mclk_inverted = false; ck.sclk_inverted = false; ck.mclk_from_mclk_pin = true;
    ck.mclk_frequency = 44100 * 256; ck.sample_frequency = 44100;
    if (es8311_init(s_codec, &ck, ES8311_RESOLUTION_16, ES8311_RESOLUTION_16) != ESP_OK) { s_err = "the ES8311 codec didn't answer"; s_codec = nullptr; s_changed++; return false; }
    es8311_sample_frequency_config(s_codec, ck.mclk_frequency, ck.sample_frequency);
    es8311_microphone_config(s_codec, false);
  }
  codecRate(44100);
  if (s_pref.begin("p4spk", false)) { s_vol = s_pref.getInt("vol", 70); s_shuffle = s_pref.getBool("shuf", false); s_muted = s_pref.getBool("mute", false); }
  codecVolume();
  synthReset();
  // 32 KB stack: libopus is built USE_ALLOCA, so a stereo Opus frame puts its
  // scratch on this task's stack (celt X ~3.8 KB + quant_all_bands norm ~2.5 KB
  // + its 1.8 KB frame + nested quant_band/silk/MP3). The old 8 KB overflowed
  // in quant_all_bands (bands.c ALLOC) and crashed the song task.
  if (shelfTaskPsram(playerTask, "speaker", 32768, 5, 1) != pdPASS) {   // 32 KB stack in PSRAM, not internal (no flash writes here: see spkTick)
    // Unchecked, this failure left s_ok true with no player task: Play all set
    // Song 1 of N and sat at 0:00 forever. Say so, and try an internal stack.
    Serial.println("[speaker] player task create FAILED (PSRAM stack), retrying internal");
    esp_rom_printf("[speaker] player task create FAILED, retrying internal\n");
    if (xTaskCreatePinnedToCore(playerTask, "speaker", 32768, nullptr, 5, nullptr, 1) != pdPASS) {
      s_err = "player task didn't start (out of memory)"; s_changed++; return false;
    }
  }
  s_ok = true; s_err = ""; s_changed++;
  Serial.println("[speaker] ES8311 ready, amplifier on GPIO 53");
  return true;
}

// ---- microphones: ES7210 dual-mic ADC (ES8311's ADC is not wired on the 7B).
// Register sequence follows esp_codec_dev's es7210 driver (slave, MIC1+MIC2, 30 dB).
static bool s_micOk = false;
static bool es7210Write(uint8_t reg, uint8_t val) {
  Wire.beginTransmission(0x40); Wire.write(reg); Wire.write(val);
  return Wire.endTransmission() == 0;
}
bool spkMicBegin() {
  if (s_micOk) return true;
  if (!s_ok) return false;
  p4lcd::I2CGuard g;
  Wire.beginTransmission(0x40);
  if (Wire.endTransmission() != 0) { Serial.println("[mic] ES7210 not answering at 0x40"); return false; }
  auto W = [](uint8_t r, uint8_t v) { es7210Write(r, v); };
  W(0x00,0xFF); W(0x00,0x41); W(0x01,0x3F); W(0x09,0x30); W(0x0A,0x30);
  W(0x23,0x2A); W(0x22,0x0A); W(0x20,0x0A); W(0x21,0x2A);       // HPF
  W(0x08,0x00);                                                // slave
  W(0x40,0x43); W(0x41,0x70); W(0x42,0x70);                     // mic bias 2.87 V
  W(0x07,0x20); W(0x02,0xC1);                                  // OSR / DLL
  W(0x11,0x60);                                                // 16-bit I2S
  W(0x06,0x00); W(0x47,0x08); W(0x48,0x08); W(0x49,0x08); W(0x4A,0x08);
  // select MIC1+MIC2, gain 30 dB (reg low nibble: 0x0A ~= 30 dB in esp_codec_dev table)
  W(0x4B,0x00); W(0x4C,0x00);
  W(0x43,0x1A); W(0x44,0x1A);                                  // bit4 enable + gain
  W(0x45,0x00); W(0x46,0x00);
  W(0x12,0x00);                                                // no TDM (2 mics = stereo)
  W(0x01,0x00); W(0x40,0x43); W(0x00,0x71); W(0x00,0x41);      // start
  s_i2s.configureRX(44100, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
  s_micOk = true;
  Serial.println("[mic] ES7210 dual mic ready (DIN GPIO11)");
  return true;
}
int spkMicLevel() {
  if (!s_micOk && !spkMicBegin()) return -1;
  static int16_t buf[512];
  int peak = 0, guard = 0;
  while (s_i2s.available() >= (int)sizeof buf && guard++ < 8) {
    size_t n = s_i2s.readBytes((char*)buf, sizeof buf);
    for (size_t i = 0; i < n / 2; i++) { int v = abs((int)buf[i]); if (v > peak) peak = v; }
  }
  return constrain(peak * 100 / 16000, 0, 100);
}
// Latest mono mic frames for the voice visualizers: drains everything the
// I2S RX has buffered, keeps the newest maxFrames (L+R mixed), reports the
// peak level 0..100 like spkMicLevel. Returns frames copied, -1 if the mic
// is not answering. Caller owns out[] (static/PSRAM, never a big stack buf).
int spkMicSamples(int16_t* out, int maxFrames, int* peakPct) {
  if (!s_micOk && !spkMicBegin()) return -1;
  static int16_t buf[512];
  int peak = 0, kept = 0, head = 0, guard = 0;   // out[] used as a ring, linearized below
  while (s_i2s.available() >= (int)sizeof buf && guard++ < 16) {
    size_t n = s_i2s.readBytes((char*)buf, sizeof buf);
    int frames = (int)n / 4;
    for (int i = 0; i < frames; i++) {
      int v = ((int)buf[i * 2] + (int)buf[i * 2 + 1]) / 2;
      if (abs(v) > peak) peak = abs(v);
      out[head] = (int16_t)v;
      head = (head + 1) % maxFrames;
      if (kept < maxFrames) kept++;
    }
  }
  if (kept == maxFrames && head) {   // rotate ring so out[0] is oldest
    static int16_t tmp[1024];
    int m = maxFrames < 1024 ? maxFrames : 1024;
    memcpy(tmp, out, m * sizeof(int16_t));
    for (int i = 0; i < m; i++) out[i] = tmp[(head + i) % m];
  }
  if (peakPct) *peakPct = constrain(peak * 100 / 16000, 0, 100);
  return kept;
}
void spkMicDrain() {
  if (!s_micOk) return;
  static int16_t buf[512];
  int guard = 0;
  while (s_i2s.available() >= (int)sizeof buf && guard++ < 16)
    s_i2s.readBytes((char*)buf, sizeof buf);
}


void spkAlarm() {   // three two-tone bursts, like a weather radio alert (respect mute)
  if (!s_ok || s_muted) return;
  xTaskCreatePinnedToCore([](void*) {
    static int16_t buf[512];
    digitalWrite(PIN_AMP, HIGH);
    for (int burst = 0; burst < 3; burst++)
      for (int tone = 0; tone < 2; tone++) {
        float freq = tone ? 1050.0f : 853.0f;
        for (int blk = 0; blk < 22; blk++) {
          for (int i = 0; i < 512; i++) {
            float ph = 2 * M_PI * freq * (blk * 512 + i) / 44100.0f;
            int16_t v = (int16_t)(sinf(ph) * 9000);
            buf[i] = v;
          }
          // stereo interleave in place from mono scratch via second buffer would race player;
          // player writes silence only when idle - acceptable overlap during alert
          s_i2s.write((uint8_t*)buf, sizeof buf);
        }
      }
    vTaskDelete(nullptr);
  }, "wxalarm", 4096, nullptr, 4, nullptr, 1);
}


// ---- Morse sidetone (trainer): segments of tone/silence at 44.1 kHz stereo.
// Stops whatever was playing first; a new call replaces the old sequence.
static volatile uint32_t s_toneGen = 0;
static volatile bool s_keyTone = false;
bool spkToneBusy() { return s_keyTone; }
// Unconditional stop: bump the generation so a segment task exits at its
// next block (~11 ms) even when the key tone was never on. The old Close
// path only called spkKeyTone(false), which early-returned when
// s_keyTone was already false, so played Morse kept going after leaving.
void spkToneStop() { s_keyTone = false; s_toneActive = false; s_toneGen++; }
struct ToneJob { std::vector<int> segs; int freq; uint32_t gen; };
static void toneTaskRun(void* arg) {
  auto* job = (ToneJob*)arg;
  uint32_t gen = job->gen;   // captured at start: reading s_toneGen here races a later stop/start
  vTaskDelay(pdMS_TO_TICKS(50));   // let the player process the stop (codec rate back to 44.1k, src dropped)
  if (gen == s_toneGen) digitalWrite(PIN_AMP, HIGH);
  static int16_t buf[1024];   // 512 stereo frames
  double phase = 0;
  for (int seg : job->segs) {
    if (gen != s_toneGen) break;
    int ms = seg < 0 ? -seg : seg;
    int frames = ms * 44100 / 1000;
    while (frames > 0 && gen == s_toneGen) {
      int n = std::min(frames, 512);
      for (int i = 0; i < n; i++) {
        int16_t v = 0;
        if (seg > 0) { phase += 2 * M_PI * job->freq / 44100.0; v = (int16_t)(sin(phase) * 8000); }
        buf[i * 2] = v; buf[i * 2 + 1] = v;
      }
      s_i2s.write((uint8_t*)buf, n * 4);
      frames -= n;
    }
  }
  if (gen == s_toneGen) { s_toneActive = false; digitalWrite(PIN_AMP, LOW); }
  Serial.printf("[speaker] cw tone done gen %lu cur %lu\n", (unsigned long)gen, (unsigned long)s_toneGen);
  delete job;
}
// Task entry: toneTaskRun's locals are destroyed before the task deletes itself (deleting inside leaked them).
static void toneTask(void* arg) { toneTaskRun(arg); vTaskDelete(nullptr); }
void spkToneSegments(const std::vector<int>& segs, int freqHz) {
  Serial.printf("[speaker] cw tone segs %d freq %d ok %d muted %d vol %d\n",
                (int)segs.size(), freqHz, (int)s_ok, (int)s_muted, s_vol);
  if (!s_ok || s_muted || segs.empty()) return;
  // Stop the player WITHOUT spkStop(): that bumped s_toneGen and queued a
  // stop whose idle pass silenced + amp-offed over the tone (race).
  s_keyTone = false;
  uint32_t gen = ++s_toneGen;
  s_toneActive = true;
  spkAbort(); s_paused = false; s_cmd = 2; s_changed++;
  digitalWrite(PIN_AMP, HIGH);
  auto* job = new ToneJob{segs, freqHz, gen};
  if (xTaskCreatePinnedToCore(toneTask, "cw tone", 4096, job, 4, nullptr, 1) != pdPASS) {
    delete job; s_toneActive = false;
    Serial.println("[speaker] cw tone task create FAILED");
  }
}
void spkKeyTone(bool on, int freqHz) {
  if (!on) { spkToneStop(); return; }
  if (!s_ok || s_muted) { s_keyTone = false; return; }
  if (s_keyTone) return;
  s_keyTone = true;
  s_toneActive = true;
  spkAbort(); s_paused = false; s_cmd = 2; s_changed++;
  digitalWrite(PIN_AMP, HIGH);
  uint32_t gen = ++s_toneGen;
  auto* job = new std::pair<uint32_t, int>(gen, freqHz);
  xTaskCreatePinnedToCore([](void* arg) {
    auto* j = (std::pair<uint32_t, int>*)arg;
    static int16_t buf[1024];
    double phase = 0;
    while (s_keyTone && j->first == s_toneGen) {
      for (int i = 0; i < 512; i++) {
        phase += 2 * M_PI * j->second / 44100.0;
        int16_t v = (int16_t)(sin(phase) * 8000);
        buf[i * 2] = v; buf[i * 2 + 1] = v;
      }
      s_i2s.write((uint8_t*)buf, sizeof buf);
    }
    delete j;
    vTaskDelete(nullptr);
  }, "cw key", 4096, job, 4, nullptr, 1);
}

bool spkOk() { return s_ok; }
String spkStatus() { return s_ok ? String("Speaker ready") : "Speaker: " + s_err; }

static void makeOrder(int first) {                  // (s_mx held)
  int n = s_list.size();
  s_order.resize(n);
  for (int i = 0; i < n; i++) s_order[i] = i;
  if (s_shuffle && !s_finiteUrls && n > 1) {         // (Read aloud chunks always play in order)
    for (int i = n - 1; i > 0; i--) std::swap(s_order[i], s_order[esp_random() % (i + 1)]);
    if (first >= 0) { auto it = std::find(s_order.begin(), s_order.end(), first); std::iter_swap(s_order.begin(), it); }
    s_at = 0;
  } else s_at = first < 0 ? 0 : first;
}
void spkPlayList(const std::vector<String>& paths, int index, bool shuffle) {
  if (!s_ok || paths.empty()) return;
  spkAbort();
  {
    std::lock_guard<std::mutex> lk(s_mx);
    s_list = paths; s_titleOverride = ""; s_finiteUrls = false;
    if (shuffle != s_shuffle) { s_shuffle = shuffle; s_pref.putBool("shuf", s_shuffle); }
    makeOrder(index < 0 || index >= (int)paths.size() ? (shuffle ? -1 : 0) : index);
    s_paused = false; queueStartLocked();
  }
}
void spkPlayListAt(const std::vector<String>& paths, int index, uint32_t startMs) {
  s_pendingSeekMs = startMs;
  spkPlayList(paths, index, false);
}
void spkToggle() {
  if (s_at < 0) { std::lock_guard<std::mutex> lk(s_mx); if (s_list.empty()) return; if (s_order.size() != s_list.size()) makeOrder(-1); s_at = 0; s_paused = false; queueStartLocked(); return; }
  s_paused = !s_paused; s_changed++;
}
void spkNext() {
  std::lock_guard<std::mutex> lk(s_mx);
  if (s_order.empty()) return;
  s_at = s_at + 1 < (int)s_order.size() ? s_at + 1 : 0;
  s_paused = false; queueStartLocked();
}
void spkPrev() {
  std::lock_guard<std::mutex> lk(s_mx);
  if (s_order.empty()) return;
  if (s_at >= 0 && s_posMs > 3000) { s_paused = false; queueStartLocked(); return; }   // part way in: back to its start
  s_at = s_at > 0 ? s_at - 1 : (int)s_order.size() - 1;
  s_paused = false; queueStartLocked();
}
void spkStop() { spkToneStop(); spkAbort(); s_paused = false; s_opening = false; s_loopList = false; s_gameMusic = false; s_cmd = 2; s_changed++; }
bool spkMuted() { return s_muted; }
void spkSetMuted(bool m) { if (m) spkToneStop(); s_muted = m; s_pref.putBool("mute", m); codecVolume(); s_changed++;
  Serial.printf("[speaker] %s\n", m ? "muted (amp off)" : "on"); }
void spkPlayUrls(const std::vector<String>& urls, const String& title) {
  if (!s_ok || urls.empty()) return;
  spkToneStop(); spkAbort();
  s_finiteUrls = true;
  { std::lock_guard<std::mutex> lk(s_mx); s_list = urls; s_titleOverride = title; makeOrder(0); s_paused = false; queueStartLocked(); }
}
void spkPlayUrl(const String& url, const String& title) {
  if (!s_ok) return;
  s_kiwiRetries = 0; s_kiwiGoodSince = 0; s_finiteUrls = false;
  spkAbort();
  { std::lock_guard<std::mutex> lk(s_mx); s_list = {url}; s_titleOverride = title; makeOrder(0); s_paused = false; queueStartLocked(); }
}
void spkSetVol(int pct) { s_vol = pct < 0 ? 0 : pct > 100 ? 100 : pct; codecVolume(); s_pref.putInt("vol", s_vol); s_changed++; }
int spkVol() { return s_vol; }
bool spkActive() { return s_at >= 0; }
int spkListIndex() { std::lock_guard<std::mutex> lk(s_mx); return s_at >= 0 && s_at < (int)s_order.size() ? s_order[s_at] : -1; }
uint32_t spkListEnds() { return s_listEnds; }
bool spkOpening() { return s_opening; }
bool spkPaused() { return s_paused; }
bool spkShuffle() { return s_shuffle; }
void spkSetShuffle(bool on) {
  std::lock_guard<std::mutex> lk(s_mx);
  if (on == s_shuffle) return;
  s_shuffle = on; s_pref.putBool("shuf", on);
  int cur = s_at >= 0 && s_at < (int)s_order.size() ? s_order[s_at] : -1;
  if (!s_list.empty()) {                             // keep the song that's on; reorder the rest
    makeOrder(cur);
    if (cur < 0) s_at = -1;
  }
  s_changed++;
}
String spkTitle() { std::lock_guard<std::mutex> lk(s_mx); return s_at >= 0 ? s_title : String(); }
String spkError() { std::lock_guard<std::mutex> lk(s_mx); return s_lastErr; }
void spkTime(uint32_t& posMs, uint32_t& lenMs) { posMs = s_at >= 0 ? s_posMs : 0; lenMs = s_at >= 0 ? s_lenMs : 0; }
int spkIndex() { return s_at; }
int spkCount() { return s_order.size(); }
uint32_t spkChanged() { return s_changed; }

// ---- Games music: classical MIDI loops on SD /Games/music, hosted in the
// repo at games/music/ (index.txt + .mid), downloaded like visualizers so
// they cost no flash. Played looped through the normal MIDI synth at the
// speaker volume; SFX mix over the top. No SD / no download: spkSfx falls
// back to built-in beeps.
static volatile bool s_gmDlBusy = false;
static String s_gmStatus;
static String s_gmWant;   // specific tune requested (Truck: spyhaul.mid) - play it once downloaded
static volatile int s_gmEnabled = -1;   // cached: draw code must never open NVS
static bool gmEnabled() { if (s_gmEnabled < 0) { Preferences pr; s_gmEnabled = 1;
  if (pr.begin("games", true)) { s_gmEnabled = pr.getBool("music", true) ? 1 : 0; pr.end(); } }
  return s_gmEnabled == 1; }
bool spkGameMusicOn() { return gmEnabled(); }
void spkGameMusicSetOn(bool on) { s_gmEnabled = on ? 1 : 0; Preferences pr;
  if (pr.begin("games", false)) { pr.putBool("music", on); pr.end(); }
  if (!on) spkGameMusicStop(); }
String spkGameMusicStatus() { return s_gmStatus; }
static std::vector<String> gmScan() {
  std::vector<String> out; std::vector<DirEnt> v;
  if (!listDir("/Games/music", v, 200)) return out;
  for (auto& e : v) { String ln = e.name; ln.toLowerCase();
    if (!e.dir && (ln.endsWith(".mid") || ln.endsWith(".midi")) && e.size > 64)
      out.push_back("/Games/music/" + e.name); }
  return out;
}
static bool gmFetch(const String& fn, String& body) {   // binary-safe
  WiFiClientSecure c; c.setInsecure(); c.setTimeout(10000);
  if (!c.connect("raw.githubusercontent.com", 443)) return false;
  c.printf("GET /wrmichael/Tidy-Pro-Plus/main/games/music/%s HTTP/1.0\r\nHost: raw.githubusercontent.com\r\nUser-Agent: TheShelf/1.22\r\n\r\n", fn.c_str());
  String line = c.readStringUntil('\n');
  if (line.indexOf(" 200") < 0) return false;
  while (c.connected()) { line = c.readStringUntil('\n'); if (line.length() <= 1) break; }
  body = ""; uint32_t last = millis();
  while ((c.connected() || c.available()) && millis() - last < 8000 && body.length() < 65536) {
    while (c.available()) { body += (char)c.read(); last = millis(); }
    delay(5);
  }
  return body.length() > 64;
}
static void gmDlTaskRun(void* arg) {
  s_gmDlBusy = true; s_gmStatus = "downloading game music...";
  String idx; int got = 0;
  if (gmFetch("index.txt", idx)) {
    { FsGuard g; if (store) { store->mkdir("/Games"); store->mkdir("/Games/music"); } }
    int at = 0;
    while (at < (int)idx.length()) {
      int nl = idx.indexOf('\n', at); if (nl < 0) nl = idx.length();
      String fn = idx.substring(at, nl); fn.trim(); at = nl + 1;
      String low = fn; low.toLowerCase();
      if (!low.endsWith(".mid") || fn.indexOf('/') >= 0 || fn.indexOf("..") >= 0) continue;
      { FsGuard g; if (store && store->exists("/Games/music/" + fn)) { got++; continue; } }
      String body;
      if (!gmFetch(fn, body) || !body.startsWith("MThd")) continue;
      FsGuard g; File f = store ? store->open("/Games/music/" + fn, FILE_WRITE) : File();
      if (f) { f.write((const uint8_t*)body.c_str(), body.length()); f.close(); got++; }
    }
  }
  s_gmStatus = got ? String("game music: ") + got + " tunes on SD" : "game music download failed - beeps only";
  Serial.printf("[games] %s\n", s_gmStatus.c_str());
  s_gmDlBusy = false;
  if (got && gmEnabled() && s_gmWant.length()) {   // requested tune just landed: play THAT one
    String want = s_gmWant; s_gmWant = "";
    spkGameMusicPlay(want.c_str());
  } else if (got && gmEnabled() && !s_gameMusic) spkGameMusicStart();
}
// Task entry: gmDlTaskRun's locals are destroyed before the task deletes itself (deleting inside leaked them).
static void gmDlTask(void* arg) { gmDlTaskRun(arg); vTaskDelete(nullptr); }
void spkGameMusicStart() {
  if (!s_ok || s_muted || !gmEnabled() || s_gameMusic) return;
  std::vector<String> tunes = gmScan();
  if (tunes.empty()) {
    if (!s_gmDlBusy && WiFi.status() == WL_CONNECTED)
      xTaskCreatePinnedToCore(gmDlTask, "gmdl", 12288, nullptr, 1, nullptr, 0);
    else s_gmStatus = "no game music on SD - beeps only";
    return;
  }
  s_loopList = true; s_gameMusic = true;
  s_gmStatus = String("game music: ") + (int)tunes.size() + " classical tunes";
  Serial.printf("[games] %s\n", s_gmStatus.c_str());
  spkPlayList(tunes, (int)(esp_random() % tunes.size()), false);
}
void spkGameMusicPlay(const char* file) {
  if (!s_ok || s_muted || !gmEnabled()) return;
  String path = String("/Games/music/") + file;
  std::vector<String> tunes = gmScan();
  bool have = false; for (auto& t : tunes) if (t == path) have = true;
  if (!have) {
    // Missing tune (e.g. spyhaul.mid added after the classical set was
    // already on SD): download the set even though other tunes exist -
    // spkGameMusicStart() alone never fetched it and played random
    // classical instead (Wayne 2026-12-30: canon-in-d in Truck Haul).
    s_gmWant = file;
    s_gmStatus = String("downloading ") + file + "...";
    Serial.printf("[games] %s not on SD - downloading\n", file);
    if (!s_gmDlBusy && WiFi.status() == WL_CONNECTED)
      xTaskCreatePinnedToCore(gmDlTask, "gmdl", 12288, nullptr, 1, nullptr, 0);
    if (!tunes.empty() && !s_gameMusic) spkGameMusicStart();   // something meanwhile; download switches to the requested tune
    return;
  }
  s_loopList = true; s_gameMusic = true;
  spkPlayList(std::vector<String>{path}, 0, false);
}
void spkGameMusicStop() { s_gmWant = ""; if (s_gameMusic) spkStop(); }
void spkSfx(int kind) {
  if (!s_ok || s_muted) return;
  if (spkActive()) { s_sfxReq = kind; return; }   // mixed over music/radio
  // fallback built-in beeps (no SD music playing)
  static const int FREQ[8] = {880, 1319, 1200, 160, 1047, 392, 700, 220};
  static const int MS[8]   = {70, 110, 110, 220, 200, 200, 110, 90};
  kind &= 7;
  std::vector<int> segs = {MS[kind], -30};
  if (kind == 1 || kind >= 4) { segs.push_back(MS[kind]); segs.push_back(-30); }
  spkToneSegments(segs, FREQ[kind]);
}

#endif

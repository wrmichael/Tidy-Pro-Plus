// See p4_digi.h. DSP notes:
//  - 2048-pt FFT every 512 samples @12 kHz (5.86 Hz/bin) for peak finding,
//    spectrum bars and FT8/FT4 candidate tones.
//  - CW: mix at the tracked pitch, I/Q low-pass envelope, adaptive threshold
//    and dit-length, Morse table.
//  - RTTY: mark/space Goertzel pair (170 Hz shift, centre auto-found),
//    45.45-baud UART framing, ITA2 letters/figures, polarity auto-detect.
//  - PSK31: mix at the tracked carrier, symbol integrate-and-dump at
//    31.25 baud with transition-energy timing recovery, differential BPSK,
//    Varicode.
//  - FT8/FT4: slot timing + strongest 8-tone-spaced candidate clusters.
//    Full LDPC(174,91) message decode is NOT in this build (phased): it
//    needs a few hundred KB of working set and a long uninterrupted slot
//    buffer; doing it badly would print garbage callsigns.
#if defined(SHELF_P4) || defined(DIGI_HOST_TEST)
#include "p4_digi.h"
#include <math.h>
#include <string.h>
#include <algorithm>
#ifndef DIGI_HOST_TEST
#include <esp_heap_caps.h>
#include <mutex>
#endif

static const int SR = 12000;
static volatile bool s_active = false;
static volatile int s_mode = DIGI_CW;
static const char* NAMES[DIGI_NMODES] = {"FT8", "FT4", "PSK31", "RTTY", "CW"};
const char* digiModeName(int m) { return NAMES[((m % DIGI_NMODES) + DIGI_NMODES) % DIGI_NMODES]; }
int digiMode() { return s_mode; }
bool digiActive() { return s_active; }

// ---- decoded text ring (tail kept)
static String s_text;
#ifndef DIGI_HOST_TEST
static std::mutex s_textMx;
#endif
static void emit(const char* s) {
#ifndef DIGI_HOST_TEST
  std::lock_guard<std::mutex> lk(s_textMx);
#endif
  s_text += s;
  if (s_text.length() > 3000) {
#ifdef DIGI_HOST_TEST
    s_text = s_text.substr(s_text.length() - 2000);
#else
    s_text = s_text.substring(s_text.length() - 2000);
#endif
  }
}
static void emitCh(char c) { char b[2] = {c, 0}; emit(b); }
String digiText() {
#ifndef DIGI_HOST_TEST
  std::lock_guard<std::mutex> lk(s_textMx);
#endif
  return s_text;
}
void digiClear() {
#ifndef DIGI_HOST_TEST
  std::lock_guard<std::mutex> lk(s_textMx);
#endif
  s_text = "";
}

// ---- audio ring (mono 12 kHz)
static const int RING = 32768;
static int16_t* s_ring = nullptr;
static volatile uint32_t s_head = 0, s_tail = 0;   // head: writer, tail: decoder
static double s_resampAcc = 0;
void digiFeed(const int16_t* stereo, int frames, int rate) {
  if (!s_active || !s_ring || rate <= 0) return;
  double step = (double)rate / SR;
  for (int i = 0; i < frames; i++) {
    s_resampAcc += 1.0;
    if (s_resampAcc < step) continue;
    s_resampAcc -= step;
    uint32_t h = s_head;
    if (h - s_tail >= (uint32_t)RING - 1) return;   // decoder behind: drop
    s_ring[h & (RING - 1)] = stereo[i * 2];
    s_head = h + 1;
  }
}

// ---- FFT (2048, Hann) for peak/spectrum/candidates
static const int FFTN = 2048;
static float s_fftRe[FFTN], s_fftIm[FFTN], s_mag[FFTN / 2];
static uint8_t s_spec[64] = {0};
static float s_peakHz = 0, s_peakDb = 0, s_floorDb = 0;
static void fft2048() {
  for (int i = 1, j = 0; i < FFTN; i++) {
    int bit = FFTN >> 1;
    for (; j & bit; bit >>= 1) j ^= bit;
    j ^= bit;
    if (i < j) { std::swap(s_fftRe[i], s_fftRe[j]); std::swap(s_fftIm[i], s_fftIm[j]); }
  }
  for (int len = 2; len <= FFTN; len <<= 1) {
    float ang = -2.0f * (float)M_PI / len;
    float wr = cosf(ang), wi = sinf(ang);
    for (int i = 0; i < FFTN; i += len) {
      float cwr = 1, cwi = 0;
      for (int k = 0; k < len / 2; k++) {
        int a = i + k, b = a + len / 2;
        float tr = s_fftRe[b] * cwr - s_fftIm[b] * cwi;
        float ti = s_fftRe[b] * cwi + s_fftIm[b] * cwr;
        s_fftRe[b] = s_fftRe[a] - tr; s_fftIm[b] = s_fftIm[a] - ti;
        s_fftRe[a] += tr; s_fftIm[a] += ti;
        float nwr = cwr * wr - cwi * wi; cwi = cwr * wi + cwi * wr; cwr = nwr;
      }
    }
  }
  for (int i = 0; i < FFTN / 2; i++) s_mag[i] = sqrtf(s_fftRe[i] * s_fftRe[i] + s_fftIm[i] * s_fftIm[i]);
}
static float binHz(int b) { return b * (float)SR / FFTN; }
static int peakBin(float loHz, float hiHz, float* magOut = nullptr) {
  int lo = std::max(2, (int)(loHz * FFTN / SR)), hi = std::min(FFTN / 2 - 2, (int)(hiHz * FFTN / SR));
  int best = lo; float bm = 0;
  for (int i = lo; i <= hi; i++) if (s_mag[i] > bm) { bm = s_mag[i]; best = i; }
  if (magOut) *magOut = bm;
  return best;
}
static float medianMag(float loHz, float hiHz) {
  int lo = std::max(2, (int)(loHz * FFTN / SR)), hi = std::min(FFTN / 2 - 2, (int)(hiHz * FFTN / SR));
  static float tmp[512]; int n = 0;
  for (int i = lo; i <= hi && n < 512; i += 2) tmp[n++] = s_mag[i];
  std::nth_element(tmp, tmp + n / 2, tmp + n);
  return n ? tmp[n / 2] : 1;
}
static void updateSpectrum() {
  for (int c = 0; c < 64; c++) {
    float f0 = 100 + c * 3000.0f / 64, f1 = 100 + (c + 1) * 3000.0f / 64;
    int lo = (int)(f0 * FFTN / SR), hi = std::max(lo + 1, (int)(f1 * FFTN / SR));
    float m = 0; for (int i = lo; i < hi && i < FFTN / 2; i++) m = std::max(m, s_mag[i]);
    float db = 20 * log10f(m / 32768.0f / 512 + 1e-9f);       // rough dBFS
    int v = (int)((db + 90) * 255 / 70);
    s_spec[c] = (uint8_t)std::max(0, std::min(255, v));
  }
}
void digiSpectrum(uint8_t out[64]) { memcpy(out, s_spec, 64); }
// waterfall history: 64 cols x DIGI_WF_ROWS, newest first
static uint8_t s_wf[64 * DIGI_WF_ROWS] = {0};
static volatile uint32_t s_wfGen = 0;
static volatile int s_levelRms = 0;
int digiLevelRms() { return s_levelRms; }
uint32_t digiWaterfall(uint8_t out[64 * DIGI_WF_ROWS]) { if (out) memcpy(out, s_wf, sizeof s_wf); return s_wfGen; }
static void pushWaterfall() {
  memmove(s_wf + 64, s_wf, 64 * (DIGI_WF_ROWS - 1));
  memcpy(s_wf, s_spec, 64);
  s_wfGen++;
}

// ---- shared mixer state
struct Mixer {
  float phase = 0, freq = 700, iLp = 0, qLp = 0;
  void setFreq(float f) { freq = f; }
  // returns envelope magnitude, I/Q via refs; alpha = low-pass coefficient
  float step(float x, float alpha, float& iOut, float& qOut) {
    phase += 2.0f * (float)M_PI * freq / SR;
    if (phase > 2.0f * (float)M_PI) phase -= 2.0f * (float)M_PI;
    float i = x * cosf(phase), q = x * sinf(phase);
    iLp += alpha * (i - iLp); qLp += alpha * (q - qLp);
    iOut = iLp; qOut = qLp;
    return sqrtf(iLp * iLp + qLp * qLp);
  }
};

// ---- CW decoder
struct CwDec {
  Mixer mx; float envPeak = 100, envFloor = 10;
  bool key = false; uint32_t keyAt = 0, gapAt = 0, sampleN = 0;
  float ditMs = 60; char sym[10]; int symN = 0; bool wordGapDone = true;
  void reset() { *this = CwDec(); mx.setFreq(600); }
  char lookup() {
    static const struct { const char* code; char ch; } T[] = {
      {".-",'A'},{"-...",'B'},{"-.-.",'C'},{"-..",'D'},{".",'E'},{"..-.",'F'},{"--.",'G'},{"....",'H'},
      {"..",'I'},{".---",'J'},{"-.-",'K'},{".-..",'L'},{"--",'M'},{"-.",'N'},{"---",'O'},{".--.",'P'},
      {"--.-",'Q'},{".-.",'R'},{"...",'S'},{"-",'T'},{"..-",'U'},{"...-",'V'},{".--",'W'},{"-..-",'X'},
      {"-.--",'Y'},{"--..",'Z'},{".----",'1'},{"..---",'2'},{"...--",'3'},{"....-",'4'},{".....",'5'},
      {"-....",'6'},{"--...",'7'},{"---..",'8'},{"----.",'9'},{"-----",'0'},{".-.-.-",'.'},{"--..--",','},
      {"..--..",'?'},{"-..-.",'/'},{"-...-",'='},{".-.-.",'+'},{"-....-",'-'},{"-.--.",'('},{"-.--.-",')'},
    };
    sym[symN] = 0;
    for (auto& e : T) if (!strcmp(e.code, sym)) return e.ch;
    return 0;
  }
  float snr() { return envPeak / (envFloor + 1.0f); }
  void flushChar() {
    if (!symN) return;
    char c = lookup();
    if (c && snr() > 1.9f) emitCh(c);   // unknown/weak symbols are garbage: drop, don't print '*'
    symN = 0; wordGapDone = false;
  }
  void step(float x) {
    float i, q;
    float env = mx.step(x, 0.012f, i, q);             // ~25 Hz envelope BW (less noise chatter)
    sampleN++;
    envPeak = std::max(env, envPeak * 0.99995f);
    // floor: fall fast toward quiet, rise very slowly (old code chased to ~0,
    // so the threshold sat in the noise and clicks keyed the decoder)
    if (env < envFloor) envFloor += (env - envFloor) * 0.002f;
    else envFloor += (env - envFloor) * 0.00002f;
    float thrHi = envFloor + (envPeak - envFloor) * 0.55f;
    float thrLo = envFloor + (envPeak - envFloor) * 0.35f;
    bool k = key ? (env > thrLo) : (env > thrHi);     // hysteresis
    if (envPeak < 60 || snr() < 1.9f) k = false;      // no credible signal: stay unkeyed
    uint32_t nowMs = sampleN * 1000 / SR;
    if (k && !key) {                                   // key down
      key = true; keyAt = nowMs;
      uint32_t gap = nowMs - gapAt;
      if (symN && gap > ditMs * 2.2f) flushChar();
      if (!wordGapDone && gap > ditMs * 5.5f) { emitCh(' '); wordGapDone = true; }
    } else if (!k && key) {                            // key up
      key = false; gapAt = nowMs;
      uint32_t dur = nowMs - keyAt;
      if (dur < 22) return;                            // click / noise spike, not an element
      bool dah = dur > ditMs * 1.9f;
      // Only plausible elements move the speed estimate; a stray short/long
      // burst must not drag it (that gave the bogus ~43 WPM = the old clamp).
      float unit = dah ? dur / 3.0f : (float)dur;
      if (unit > ditMs * 0.55f && unit < ditMs * 1.7f)
        ditMs = ditMs * 0.85f + unit * 0.15f;
      ditMs = std::max(34.0f, std::min(240.0f, ditMs));   // 5..35 WPM sanity
      if (symN < 9) sym[symN++] = dah ? '-' : '.';
    } else if (!k && symN && nowMs - gapAt > ditMs * 2.6f) {
      flushChar();
    }
  }
};

// ---- RTTY decoder (45.45 baud, 170 Hz shift, ITA2)
struct RttyDec {
  float center = 1500; bool figs = false, reverse = false;
  Mixer mxM, mxS; int stable = 0; bool candBit = true;
  bool bit = true, lastBit = true;
  uint32_t sampleN = 0, bitAt = 0;
  int state = 0;              // 0 idle, 1..5 data, 6 stop
  uint8_t data = 0; int goodStop = 0, badStop = 0;
  static const int BAUD = 45; // 45.45
  void reset() { *this = RttyDec(); }
  char ita2(uint8_t c) {
    static const char* L = "\0E\nA SIU\rDRJNFCKTZLWHYPQOBG\0MXV\0";
    static const char* F = "\0" "3\n- \a87\r\a" "4\a,!:;(" "5+)2\a" "6019?&\a" "./\0";
    if (c == 27) { figs = true; return 0; }
    if (c == 31) { figs = false; return 0; }
    return figs ? F[c & 31] : L[c & 31];
  }
  void bitEdge(bool b) {
    uint32_t nowMs = sampleN * 1000 / SR;
    if (state == 0) {
      if (!b) { state = 1; data = 0; bitAt = nowMs; }  // start bit (space)
      return;
    }
    // sample at centre of each bit: handled in step() by timing; here only start
  }
  void step(float x) {
    sampleN++;
    mxM.setFreq(center - 85); mxS.setFreq(center + 85);
    float i1, q1, i2, q2;
    float em = mxM.step(x, 0.025f, i1, q1);
    float es = mxS.step(x, 0.025f, i2, q2);
    bool raw = em > es;                                // true = mark
    if (reverse) raw = !raw;
    if (raw == candBit) stable++; else { candBit = raw; stable = 0; }
    if (stable < 18) return;                           // 1.5 ms debounce
    bool b = candBit;
    uint32_t nowMs = sampleN * 1000 / SR;
    const float bitMs = 1000.0f / 45.45f;
    if (state == 0) {
      if (!b && lastBit) { state = 1; data = 0; bitAt = nowMs; }
    } else if (state >= 1 && state <= 5) {
      if (nowMs - bitAt >= bitMs * (state + 0.5f)) {
        if (b) data |= 1 << (state - 1);
        state++;
      }
    } else if (state == 6) {
      if (nowMs - bitAt >= bitMs * 6.5f) {
        if (b) { goodStop++; char c = ita2(data); if (c) emitCh(c); }
        else { badStop++; if (badStop > 8 && goodStop < 2) { reverse = !reverse; badStop = goodStop = 0; } }
        state = 0;
      }
    }
    lastBit = b;
  }
};

// ---- PSK31 decoder
struct PskDec {
  Mixer mx; float carrier = 1000;
  float symI = 0, symQ = 0; int symN = 0, offset = 0;
  float prevI = 0, prevQ = 0; bool havePrev = false;
  uint32_t bits = 0; int bitN = 0;
  // timing recovery: transition energy per offset bucket
  float transE[16] = {0}; float lastEnv = 0; uint32_t sampleN = 0;
  void reset() { *this = PskDec(); mx.setFreq(1000); }
  char varicode(uint32_t code, int n) {
    // Varicode table (common subset: letters, digits, space, punctuation)
    static const struct { const char* code; char ch; } T[] = {
      {"1",' '},{"11",'e'},{"101",'t'},{"111",'o'},{"1011",'a'},{"1101",'i'},{"1111",'n'},
      {"10111",'s'},{"101011",'h'},{"10101",'r'},{"101101",'d'},{"11011",'l'},{"110111",'u'},
      {"101111",'c'},{"111011",'m'},{"1101011",'w'},{"111101",'f'},{"1011011",'g'},
      {"1011101",'y'},{"111111",'p'},{"1011111",'b'},{"1111011",'v'},{"10111111",'k'},
      {"111101011",'j'},{"11011111",'x'},{"110111111",'q'},{"111010101",'z'},
      {"10110111",'0'},{"10111101",'1'},{"11101101",'2'},{"11111111",'3'},{"101110111",'4'},
      {"101011011",'5'},{"101101011",'6'},{"110101101",'7'},{"110101011",'8'},{"110110111",'9'},
      {"1010111",'.'},{"1110101",','},{"1010101111",'?'},{"110101111",'/'},{"110101",'-'},
      {"1010101",'='},{"111011111",'+'},{"11111011",'('},{"11110111",')'},
      {"1111101",'A'},{"11101011",'B'},{"10101101",'C'},{"10110101",'D'},
      {"1110111",'E'},{"11011011",'F'},{"11111101",'G'},{"101010101",'H'},
      {"1111111",'I'},{"111111101",'J'},{"101111101",'K'},{"11010111",'L'},
      {"10111011",'M'},{"11011101",'N'},{"10101011",'O'},{"11010101",'P'},
      {"111011101",'Q'},{"10101111",'R'},{"1101111",'S'},{"1101101",'T'},
      {"101010111",'U'},{"110110101",'V'},{"101011101",'W'},{"101110101",'X'},
      {"101111011",'Y'},{"1010101101",'Z'},{"11101",10},{"11111",13},
    };
    char buf[24]; int k = 0;
    for (int i = n - 1; i >= 0 && k < 23; i--) buf[k++] = (code >> i) & 1 ? '1' : '0';
    buf[k] = 0;
    for (auto& e : T) if (!strcmp(e.code, buf)) return e.ch;
    return 0;
  }
  void bitIn(int b) {
    if (bits == 0 && b == 0) { bitN = 0; return; }     // idle zeros / separators
    bits = (bits << 1) | b; bitN++;
    if (bitN >= 2 && (bits & 3) == 0) {                // 00 separator
      uint32_t code = bits >> 2; int n = bitN - 2;
      if (n > 0) { char c = varicode(code, n); if (c) emitCh(c); }
      bits = 0; bitN = 0;
    }
    if (bitN > 20) { bits = 0; bitN = 0; }
  }
  void step(float x) {
    float i, q;
    float env = mx.step(x, 0.02f, i, q);
    sampleN++;
    int bucket = (sampleN / 24) % 16;                  // 384/16 = 24-sample buckets
    transE[bucket] = transE[bucket] * 0.999f + fabsf(env - lastEnv);
    lastEnv = env;
    if ((sampleN % 12000) == 0) {                      // re-align to max transition bucket
      int best = 0; for (int k = 1; k < 16; k++) if (transE[k] > transE[best]) best = k;
      if (transE[best] > transE[((offset + 48) / 24) % 16] * 1.5f) offset = (best * 24 - 48 + 384) % 384;  // envelope dip lags boundary
    }
    int pos = (int)((sampleN - offset) % 384);
    if (pos >= 72 && pos < 312) { symI += i; symQ += q; }   // middle of symbol only
    if (pos == 383) {
      if (havePrev) {
        float dot = symI * prevI + symQ * prevQ;
        bitIn(dot < 0 ? 0 : 1);                        // phase reversal = 0
      }
      prevI = symI; prevQ = symQ; havePrev = true;
      symI = symQ = 0; symN = 0;
    }
  }
};

static CwDec s_cw; static RttyDec s_rtty; static PskDec s_psk;
static float s_candHz[4] = {0, 0, 0, 0}; static int s_candN = 0;
static uint32_t s_lastPeakAt = 0;

static void trackPeaks() {
  float mag; int b;
  switch (s_mode) {
    case DIGI_CW: {
      // Pitch lock: fine-track a nearby peak with limited slew; jump to a far
      // peak only if it is much stronger than the locked bin for 3 checks in
      // a row. (Old code re-aimed at the loudest bin every 700 ms: the pitch
      // wandered between stations/noise and decode fell apart.)
      static float lockHz = 600; static int jumpVotes = 0; static float jumpHz = 0;
      b = peakBin(250, 1400, &mag);
      float med = medianMag(250, 1400);
      float cand = binHz(b);
      float d = (s_mag[b-1] - s_mag[b+1]) / (2 * (s_mag[b-1] - 2*s_mag[b] + s_mag[b+1]) + 1e-9f);
      if (d > -1 && d < 1) cand += d * SR / FFTN;      // parabolic interpolation
      int lockBin = std::max(2, std::min(FFTN/2 - 2, (int)(lockHz * FFTN / SR)));
      float lockMag = std::max(s_mag[lockBin-1], std::max(s_mag[lockBin], s_mag[lockBin+1]));
      if (mag > med * 3.5f) {                             // credible signal present
        if (fabsf(cand - lockHz) < 70) {               // same signal: slew toward it
          float step = std::max(-18.0f, std::min(18.0f, cand - lockHz));
          lockHz += step; jumpVotes = 0;
        } else if (mag > lockMag * 2.5f) {             // far but much stronger
          if (fabsf(cand - jumpHz) < 40) jumpVotes++; else { jumpHz = cand; jumpVotes = 1; }
          if (jumpVotes >= 3) { lockHz = cand; jumpVotes = 0; }
        } else jumpVotes = 0;
        s_cw.mx.setFreq(lockHz); s_peakHz = lockHz;
      }
      break; }
    case DIGI_PSK31: {
      b = peakBin(300, 2800, &mag);
      float d = (s_mag[b-1] - s_mag[b+1]) / (2 * (s_mag[b-1] - 2*s_mag[b] + s_mag[b+1]) + 1e-9f);
      float f = binHz(b) + d * SR / FFTN;
      if (mag > medianMag(300, 2800) * 3) {            // slew-limited carrier lock
        float cur = s_psk.carrier;
        float nf = (fabsf(f - cur) < 60) ? cur + std::max(-8.0f, std::min(8.0f, f - cur)) : f;
        s_psk.mx.setFreq(nf); s_psk.carrier = nf; s_peakHz = nf; }
      break; }
    case DIGI_RTTY: {
      // mark/space pair 170 Hz apart, scored over time (only one tone sounds
      // at once, so a single FFT snapshot cannot find the centre)
      static float pairE[512] = {0};
      int d = (int)(85 * FFTN / SR);
      float bestScore = 0; int bestC = 0;
      for (int c = (int)(400 * FFTN / SR); c < (int)(2800 * FFTN / SR) && c < 512; c++) {
        pairE[c] = pairE[c] * 0.92f + s_mag[c - d] + s_mag[c + d];
        if (pairE[c] > bestScore) { bestScore = pairE[c]; bestC = c; }
      }
      if (bestScore > medianMag(300, 3000) * 5) {      // slew-limited centre lock
        float f = binHz(bestC), cur = s_rtty.center;
        s_rtty.center = (fabsf(f - cur) < 120) ? cur + std::max(-15.0f, std::min(15.0f, f - cur)) : f;
        s_peakHz = s_rtty.center; }
      break; }
    default: {  // FT8/FT4 candidates: local peaks, strongest first
      s_candN = 0;
      float floor_ = medianMag(200, 3000);
      for (int i = (int)(200 * FFTN / SR); i < (int)(3000 * FFTN / SR) && s_candN < 4; i++) {
        if (s_mag[i] > floor_ * 6 && s_mag[i] >= s_mag[i - 1] && s_mag[i] >= s_mag[i + 1]) {
          bool near = false;
          for (int k = 0; k < s_candN; k++) if (fabsf(s_candHz[k] - binHz(i)) < 60) near = true;
          if (!near) s_candHz[s_candN++] = binHz(i);
        }
      }
      b = peakBin(200, 3000, &mag); s_peakHz = binHz(b);
      break; }
  }
  float mag2; peakBin(200, 3000, &mag2);
  s_peakDb = 20 * log10f(mag2 / 32768.0f / 512 + 1e-9f);
  s_floorDb = 20 * log10f(medianMag(200, 3000) / 32768.0f / 512 + 1e-9f);
}

static float s_agcGain = 1.0f;
static void processBlock(const int16_t* raw, int n) {
  // Level check + AGC: Kiwi AGC output level varies a lot by station/mode;
  // decoders were tuned on loud synthetic audio and starved on quiet taps.
  // Normalize block RMS toward ~2500 (gain slew-limited, clamped) so the
  // thresholds mean the same thing on every receiver.
  static int16_t norm[512];
  double acc = 0; int pk = 0;
  for (int i = 0; i < n; i++) { acc += (double)raw[i] * raw[i]; int a = raw[i] < 0 ? -raw[i] : raw[i]; if (a > pk) pk = a; }
  float rms = n ? sqrtf((float)(acc / n)) : 0;
  s_levelRms = (int)rms;
  if (rms > 5) {
    float want = 2500.0f / rms;
    if (want > 24.0f) want = 24.0f; if (want < 0.15f) want = 0.15f;
    s_agcGain += (want - s_agcGain) * 0.08f;          // slow AGC, don't pump on CW keying
  }
  for (int i = 0; i < n; i++) {
    float v = raw[i] * s_agcGain;
    norm[i] = (int16_t)(v > 32000 ? 32000 : v < -32000 ? -32000 : v);
  }
  const int16_t* buf = norm;
#ifndef DIGI_HOST_TEST
  { static uint32_t lastLog = 0;
    if (millis() - lastLog > 5000) { lastLog = millis();
      Serial.printf("[digi] %s tap rms %d peak %d gain %.1f peakHz %.0f floor %.0f dB\n",
                    NAMES[s_mode], (int)rms, pk, s_agcGain, s_peakHz, s_floorDb); } }
#endif
  // FFT window: latest 2048 samples ending at this block (history kept by caller ring copy)
  static int16_t hist[FFTN];
  memmove(hist, hist + n, (FFTN - n) * sizeof(int16_t));
  memcpy(hist + FFTN - n, buf, n * sizeof(int16_t));
  for (int i = 0; i < FFTN; i++) {
    float w = 0.5f - 0.5f * cosf(2.0f * (float)M_PI * i / (FFTN - 1));
    s_fftRe[i] = hist[i] * w; s_fftIm[i] = 0;
  }
  fft2048(); updateSpectrum();
  { static int wfDiv = 0; if (++wfDiv >= 6) { wfDiv = 0; pushWaterfall(); } }  // ~4 rows/s
#ifndef DIGI_HOST_TEST
  uint32_t now = millis();
#else
  static uint32_t now = 0; now += n * 1000 / SR;
#endif
  if (s_mode == DIGI_RTTY || now - s_lastPeakAt > 700 || s_lastPeakAt == 0) { s_lastPeakAt = now ? now : 1; trackPeaks(); }
  for (int i = 0; i < n; i++) {
    float x = buf[i];
    switch (s_mode) {
      case DIGI_CW: s_cw.step(x); break;
      case DIGI_RTTY: s_rtty.step(x); break;
      case DIGI_PSK31: s_psk.step(x); break;
      default: break;   // FT8/FT4: spectrum/candidates only in this phase
    }
  }
}

String digiStatus() {
  char b[192];
  if (s_mode == DIGI_FT8 || s_mode == DIGI_FT4) {
    float slot = s_mode == DIGI_FT8 ? 15.0f : 7.5f;
    float into = 0; bool ntpOk = false; char utc[16] = "--:--:--";
#ifndef DIGI_HOST_TEST
    { struct timeval tv; gettimeofday(&tv, nullptr);
      ntpOk = tv.tv_sec > 1700000000;                 // configTime(0,0,pool.ntp.org) on Wi-Fi join
      double t = tv.tv_sec + tv.tv_usec / 1e6;
      into = (float)fmod(t, slot);
      if (ntpOk) { struct tm g; gmtime_r(&tv.tv_sec, &g); strftime(utc, sizeof utc, "%H:%M:%S", &g); } }
#endif
    char cand[64] = "";
    for (int i = 0; i < s_candN; i++) { char c[16]; snprintf(c, sizeof c, " %.0f", s_candHz[i]); strncat(cand, c, sizeof cand - strlen(cand) - 1); }
    snprintf(b, sizeof b, "%s UTC %s %s slot %.1fs into %.1fs (next in %.1fs) peak %.0f Hz cand:%s [LDPC phased]",
             NAMES[s_mode], utc, ntpOk ? "NTP ok" : "NTP NOT SYNCED", slot, into, slot - into, s_peakHz, s_candN ? cand : " none");
  } else if (s_mode == DIGI_CW) {
    snprintf(b, sizeof b, "CW pitch %.0f Hz  ~%.0f WPM  SNR %.1f  peak %.0f dB", s_cw.mx.freq, 1200.0f / s_cw.ditMs, s_cw.snr(), s_peakDb);
  } else if (s_mode == DIGI_RTTY) {
    snprintf(b, sizeof b, "RTTY centre %.0f Hz  %s  %s", s_rtty.center, s_rtty.figs ? "FIGS" : "LTRS", s_rtty.reverse ? "REV" : "NOR");
  } else {
    snprintf(b, sizeof b, "PSK31 carrier %.0f Hz  peak %.0f dB", s_psk.carrier, s_peakDb);
  }
  char b2[224];
  snprintf(b2, sizeof b2, "%s  tap rms %d%s", b, s_levelRms, s_levelRms < 8 ? " (NO AUDIO)" : "");
  return String(b2);
}

void digiSetMode(int m) {
  s_mode = ((m % DIGI_NMODES) + DIGI_NMODES) % DIGI_NMODES;
  s_cw.reset(); s_rtty.reset(); s_psk.reset();
  s_candN = 0; s_lastPeakAt = 0;
}
void digiSetActive(bool on) { s_active = on; if (on) digiBegin(); }

#ifndef DIGI_HOST_TEST
static void digiTask(void*) {
  static int16_t buf[512];
  for (;;) {
    if (!s_active || s_head - s_tail < 512) { vTaskDelay(pdMS_TO_TICKS(15)); continue; }
    for (int i = 0; i < 512; i++) buf[i] = s_ring[(s_tail + i) & (RING - 1)];
    s_tail += 512;
    processBlock(buf, 512);
  }
}
void digiBegin() {
  static bool started = false;
  if (started) return; started = true;
  if (!s_ring) s_ring = (int16_t*)heap_caps_malloc(RING * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!s_ring) s_ring = (int16_t*)malloc(RING * 2);
  xTaskCreatePinnedToCore(digiTask, "digi", 8192, nullptr, 2, nullptr, 0);
}
#else
void digiBegin() { if (!s_ring) s_ring = (int16_t*)malloc(RING * 2); }
// host test: feed mono directly, process synchronously
static void feedMono(const int16_t* buf, int n) {
  static int16_t blk[512]; static int fill = 0;
  for (int i = 0; i < n; i++) {
    blk[fill++] = buf[i];
    if (fill == 512) { processBlock(blk, 512); fill = 0; }
  }
}
#endif
#endif

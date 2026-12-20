// Digital-mode decoder fed from the KiwiSDR audio tap (12 kHz mono).
// CW, RTTY (45.45 baud / 170 Hz) and PSK31 decode to text on-device.
// FT8/FT4: real LDPC message decode (vendored ft8_lib, MIT, src/ft8lib),
// NTP slot capture from the Kiwi tap, WSJT-style lines in digiText().
#pragma once
#if defined(SHELF_P4) || defined(DIGI_HOST_TEST)
#ifdef DIGI_HOST_TEST
#include <cstdint>
#include <string>
using String = std::string;
#else
#include <Arduino.h>
#endif
enum DigiMode { DIGI_FT8 = 0, DIGI_FT4, DIGI_PSK31, DIGI_RTTY, DIGI_CW, DIGI_NMODES };
void digiBegin();                       // start decoder task (idempotent)
void digiSetActive(bool on);            // audio tap on/off
bool digiActive();
void digiSetMode(int m);
int digiMode();
const char* digiModeName(int m);
void digiFeed(const int16_t* stereo, int frames, int rate);   // from speaker task
String digiText();                      // decoded text (tail)
String digiStatus();                    // peak Hz, SNR-ish, slot countdown...
void digiClear();
// RigDeck-style waterfall: 512 cols over 0..3000 Hz (one FFT bin per col),
// 96 rows, display-ready 0..255 with noise-floor auto-level (~35 dB span).
#define DIGI_SPEC_COLS 512
#define DIGI_WF_ROWS 96
void digiSpectrum(uint8_t out[DIGI_SPEC_COLS]);
uint32_t digiWaterfall(uint8_t out[DIGI_SPEC_COLS * DIGI_WF_ROWS]);  // newest row first; returns generation
int digiLevelRms();                     // raw audio tap RMS (0 = no audio reaching decoder)
#ifdef DIGI_HOST_TEST
void digiHostSetTime(double epochSec);  // host test: fake wall clock for slot timing
void digiHostFeedMono(const int16_t* buf, int n);  // host test: synchronous 12 kHz mono feed
#endif
#endif

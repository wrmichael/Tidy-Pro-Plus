// Digital-mode decoder fed from the KiwiSDR audio tap (12 kHz mono).
// CW, RTTY (45.45 baud / 170 Hz) and PSK31 decode to text on-device.
// FT8/FT4: spectrum, slot timing and candidate tones for now - the LDPC
// message decode is phased (CPU/heap budget next to MP3+Opus+web); the UI
// says so rather than pretending.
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
void digiSpectrum(uint8_t out[64]);     // 0..255 bars, ~100..3100 Hz
#define DIGI_WF_ROWS 40
uint32_t digiWaterfall(uint8_t out[64 * DIGI_WF_ROWS]);  // newest row first; returns generation
int digiLevelRms();                     // raw audio tap RMS (0 = no audio reaching decoder)
#endif

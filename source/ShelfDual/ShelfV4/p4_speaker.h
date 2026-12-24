// The Shelf on the ESP32-P4 7" board: its speaker (ES8311 codec + amplifier) plays MP3, Opus, WAV and MIDI
// files from the shelves. A player task on core 1 reads and decodes the file as it plays.
#pragma once
#if defined(SHELF_P4)
#include <Arduino.h>
#include <vector>

// A byte source for the player: a file on the card, or a Windows-share file
// streamed over SMB (smb_shelf.cpp). Paths in a playlist that start "smb:"
// are share-relative paths; anything else is a card path.
struct SpkReader {
  virtual ~SpkReader() {}
  virtual int read(uint8_t* buf, int n) = 0;    // bytes read, 0 at end
  virtual bool seek(uint64_t pos) = 0;
  virtual uint64_t size() = 0;
  virtual uint64_t pos() = 0;
};
SpkReader* smbOpenReader(const String& path, String& err);

bool spkBegin();                                    // after the touch screen (it starts I2C)
bool spkOk();
String spkStatus();                                 // "Speaker ready" or why not
bool spkCanPlay(const String& name);                // .mp3 .opus .wav .mid .midi
void spkPlayList(const std::vector<String>& paths, int index, bool shuffle);
void spkPlayListAt(const std::vector<String>& paths, int index, uint32_t startMs);  // resume (audiobooks)
void spkToggle();                                   // pause / play on
void spkNext();
void spkPrev();
void spkStop();
void spkSetVol(int pct);
int spkVol();
bool spkActive();                                   // a song is loaded (playing or paused)
bool spkOpening();                                  // start queued, first audio not out yet
bool spkPaused();
bool spkShuffle();
void spkSetShuffle(bool on);
String spkTitle();
String spkError();                                  // why the last song couldn't play ("" when fine)
void spkTime(uint32_t& posMs, uint32_t& lenMs);
int spkIndex();                                     // which song of the list (0-based), -1 when stopped
int spkCount();
uint32_t spkChanged();
void spkVizLevels(uint8_t out[16]);
bool spkMuted(); void spkSetMuted(bool m);          // speaker on/off (amp + codec), saved
String kiwiCfg(const char* k, const char* dflt);    // KiwiSDR relay config (p4_touchui.cpp)
void kiwiCfgSet(const char* k, const String& v);
void spkKiwiTune(double freqKhz, int mode, int bw);  // direct KiwiSDR retune
bool spkIsKiwi();                                    // current source is the direct KiwiSDR stream
void spkPlayUrl(const String& url, const String& title);
void spkPlayUrls(const std::vector<String>& urls, const String& title);  // e.g. TTS chunks, in order
int spkListIndex();                                 // index in the list given to spkPlayUrls/List of what plays, -1 none
uint32_t spkListEnds();                             // counts lists that played to the end (not stopped)
bool spkMicBegin();                                 // ES7210 dual-mic ADC (I2C 0x40, DIN GPIO11)
int spkMicLevel();
int spkMicSamples(int16_t* out, int maxFrames, int* peakPct);  // latest mono frames, drains RX; -1 mic down
void spkMicDrain();                                 // discard buffered RX (leaving a voice screen)
void spkAlarm();
void spkToneSegments(const std::vector<int>& segs, int freqHz = 600);  // Morse sidetone: +ms tone, -ms silence (own task)
void spkKeyTone(bool on, int freqHz = 600);                            // straight-key sidetone while held
void spkToneStop();                                                    // stop Morse segments AND key tone now (leaving trainer)
bool spkToneBusy();
// Games music/SFX (3.6.76+): classical MIDI loops from SD /Games/music
// (downloaded from repo games/music/ like visualizers), arcade SFX mixed
// over the music; built-in beep fallback when no music is playing.
void spkGameMusicStart();
void spkGameMusicPlay(const char* file);  // one tune looped (Delve splash: Greensleeves)   // scan SD, download missing, play looped (random start)
void spkGameMusicStop();    // stop only if game music is what's playing
bool spkGameMusicOn();      // enabled pref (default on)
void spkGameMusicSetOn(bool on);
String spkGameMusicStatus();
void spkSfx(int kind);      // 0 blip 1 coin 2 zap 3 boom 4 win 5 lose 6 jump 7 hit                                    // weather alert beeps (own task)                                  // 0..100 peak since last call (drains RX)   // internet radio MP3 stream                 // audio-reactive bars 0..255, from the PCM being played                              // goes up each time the song or state changes
#endif

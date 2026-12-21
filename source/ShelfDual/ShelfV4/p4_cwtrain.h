// Morse (CW) trainer logic, ported in spirit from Wayne's RigDeck trainer:
// Koch-order instant character recognition with adaptive weighting,
// Farnsworth timing, random groups / words / callsigns / QSO material, and
// a straight-key decoder. No audio here: play() returns key-down/key-up
// segment durations the speaker turns into sidetone.
#pragma once
#if defined(SHELF_P4)
#include <Arduino.h>
#include <string>
#include <vector>
#include <random>

namespace cwt {
const char* code(char c);                 // ".-" for 'A', nullptr if none
char decode(const std::string& code);     // character for a code, 0 if none
extern const char* const kKoch;           // Koch learning order

// Key-down (>0) / key-up (<0) durations in ms, ARRL Farnsworth spacing
// when effWpm < wpm (characters fast, gaps stretched).
std::vector<int> play(const std::string& text, int wpm, int effWpm);

// Instant character recognition: characters enter in Koch order; the
// picker weights recent misses and slow answers, and a new character is
// added once every character in play is right 4 of the last 5 times with
// average answer under 1.5 s.
struct Icr {
  int n = 2;                              // characters in play
  std::string set() const;
  char pick(std::mt19937& rng, char last) const;
  char answer(char asked, bool ok, int ms);   // returns newly added char or 0
  void reset() { hist_.clear(); n = 2; }
  std::string save() const;
  void load(const std::string& s);
private:
  struct Stat { std::vector<bool> right; std::vector<int> ms; };
  std::vector<std::pair<char, Stat>> hist_;
  Stat& at(char c);
  const Stat* find(char c) const;
};

std::string groups(const std::string& set, int count, int len, std::mt19937& rng);
std::string words(int list, int count, std::mt19937& rng);   // 0 common, 1 ham
std::string callsign(std::mt19937& rng);
std::string qso(int style, std::mt19937& rng);               // 0 ragchew, 1 POTA, 2 contest

// Straight-key decoder: element lengths vs the dit length at set WPM,
// character/word gaps flush text.
struct KeyDecoder {
  void setWpm(int wpm) { dit_ = 1200 / max(5, wpm); }
  void down(int64_t now);
  void up(int64_t now);
  void tick(int64_t now);
  const std::string& text() const { return out_; }
  void clear() { out_.clear(); code_.clear(); }
  int wpm() const;
private:
  int dit_ = 60;
  bool down_ = false;
  int64_t t0_ = 0, lastUp_ = 0;
  std::string code_, out_;
  std::vector<int> dits_;
  void flush();
};
}  // namespace cwt
#endif

// Morse trainer logic (see p4_cwtrain.h). Adapted from the RigDeck CW
// trainer design: Koch ICR, Farnsworth timing, generated practice material.
#if defined(SHELF_P4)
#include "p4_cwtrain.h"
#include <algorithm>
#include <cctype>
#include <cstring>

namespace cwt {
const char* const kKoch = "KMURESNAPTLWI.JZ=FOY,VG5/Q92H38B?47C1D60X";

namespace {
struct M { char c; const char* m; };
const M kMorse[] = {
  {'A',".-"},{'B',"-..."},{'C',"-.-."},{'D',"-.."},{'E',"."},{'F',"..-."},{'G',"--."},{'H',"...."},
  {'I',".."},{'J',".---"},{'K',"-.-"},{'L',".-.."},{'M',"--"},{'N',"-."},{'O',"---"},{'P',".--."},
  {'Q',"--.-"},{'R',".-."},{'S',"..."},{'T',"-"},{'U',"..-"},{'V',"...-"},{'W',".--"},{'X',"-..-"},
  {'Y',"-.--"},{'Z',"--.."},{'0',"-----"},{'1',".----"},{'2',"..---"},{'3',"...--"},{'4',"....-"},
  {'5',"....."},{'6',"-...."},{'7',"--..."},{'8',"---.."},{'9',"----."},{'.',".-.-.-"},{',',"--..--"},
  {'?',"..--.."},{'/',"-..-."},{'=',"-...-"},{'+',".-.-."},{'-',"-....-"},{'@',".--.-."}};
const char* kCommon =
  "THE OF AND TO IN IS YOU THAT IT HE WAS FOR ON ARE WITH HIS THEY AT BE THIS HAVE FROM OR ONE HAD BY WORD "
  "BUT NOT WHAT ALL WERE WHEN YOUR CAN SAID THERE USE EACH WHICH SHE HOW THEIR WILL OTHER ABOUT OUT MANY THEN "
  "THEM THESE SOME HER WOULD MAKE LIKE HIM INTO TIME HAS LOOK TWO MORE WRITE SEE NUMBER WAY COULD PEOPLE MY "
  "THAN FIRST WATER BEEN CALL WHO OIL NOW FIND LONG DOWN DAY DID GET COME MADE MAY PART";
const char* kHam =
  "CQ DE KN RST UR FB OM WX NAME QTH QRZ QRM QRN QRP QSL QSO QSY ANT RIG PWR GM GA GE GN TNX PSE AGN BK CPY "
  "DX FER HW SRI CUL HPE 5NN 599 579 TEST POTA SOTA SIG BAND TU 73 ES OP";
std::vector<std::string> split(const char* s) {
  std::vector<std::string> v; std::string w;
  for (const char* p = s;; p++) {
    if (*p == ' ' || !*p) { if (!w.empty()) { v.push_back(w); w.clear(); } if (!*p) break; }
    else w += *p;
  }
  return v;
}
int rnd(std::mt19937& r, int n) { return n <= 1 ? 0 : (int)(r() % (uint32_t)n); }
template <class T> const T& pickFrom(std::mt19937& r, const std::vector<T>& v) { return v[rnd(r, (int)v.size())]; }
}  // namespace

const char* code(char c) {
  c = (char)toupper((unsigned char)c);
  for (auto& m : kMorse) if (m.c == c) return m.m;
  return nullptr;
}
char decode(const std::string& cd) {
  for (auto& m : kMorse) if (cd == m.m) return m.c;
  return 0;
}

std::vector<int> play(const std::string& text, int wpm, int effWpm) {
  wpm = std::max(5, std::min(60, wpm));
  effWpm = std::max(3, std::min(wpm, effWpm));
  int dit = 1200 / wpm, gapC = 3 * dit, gapW = 7 * dit;
  if (effWpm < wpm) {   // ARRL Farnsworth: stretch only the gaps
    double ta = (60.0 * wpm - 37.2 * effWpm) / (wpm * effWpm);
    gapC = (int)(3 * ta / 19 * 1000 + 0.5);
    gapW = (int)(7 * ta / 19 * 1000 + 0.5);
  }
  std::vector<int> v;
  auto gap = [&](int ms) {
    if (ms <= 0) return;
    if (!v.empty() && v.back() < 0) v.back() -= ms; else v.push_back(-ms);
  };
  gap(120);
  bool any = false;
  for (char ch : text) {
    if (ch == ' ') { if (any) gap(gapW - gapC); continue; }
    const char* m = code(ch);
    if (!m) continue;
    for (const char* p = m; *p; p++) {
      v.push_back(*p == '.' ? dit : 3 * dit);
      gap(p[1] ? dit : gapC);
    }
    any = true;
  }
  return v;
}

// ---- ICR
std::string Icr::set() const {
  int k = std::max(2, std::min((int)strlen(kKoch), n));
  return std::string(kKoch, (size_t)k);
}
Icr::Stat& Icr::at(char c) {
  for (auto& e : hist_) if (e.first == c) return e.second;
  hist_.push_back({c, Stat()});
  return hist_.back().second;
}
const Icr::Stat* Icr::find(char c) const {
  for (auto& e : hist_) if (e.first == c) return &e.second;
  return nullptr;
}
char Icr::pick(std::mt19937& rng, char last) const {
  std::string s = set();
  std::vector<double> w; double sum = 0;
  for (char c : s) {
    const Stat* t = find(c);
    int miss = 0; double ms = 1500;
    if (t) {
      for (bool b : t->right) miss += !b;
      if (!t->ms.empty()) { ms = 0; for (int m : t->ms) ms += m; ms /= t->ms.size(); }
    }
    double x = 1 + miss * 2 + std::min(4.0, ms / 500) + ((!t || t->right.size() < 5) ? 2 : 0);
    w.push_back(x); sum += x;
  }
  for (int tries = 0; tries < 8; tries++) {
    double r = (rng() / (double)rng.max()) * sum;
    for (size_t i = 0; i < s.size(); i++) {
      r -= w[i];
      if (r <= 0) {
        if (s[i] == last && s.size() > 2) break;
        return s[i];
      }
    }
  }
  for (char c : s) if (c != last) return c;
  return s.back();
}
char Icr::answer(char asked, bool ok, int ms) {
  Stat& s = at(asked);
  s.right.push_back(ok);
  if (s.right.size() > 5) s.right.erase(s.right.begin());
  s.ms.push_back(ok ? ms : 5000);
  if (s.ms.size() > 5) s.ms.erase(s.ms.begin());
  if (n >= (int)strlen(kKoch)) return 0;
  for (char c : set()) {
    const Stat* t = find(c);
    if (!t || t->right.size() < 5) return 0;
    int right = 0, sum = 0;
    for (bool b : t->right) right += b;
    for (int m : t->ms) sum += m;
    if (right < 4 || sum / (int)t->ms.size() >= 1500) return 0;
  }
  return kKoch[++n - 1];
}
std::string Icr::save() const {   // ',' is in the Koch order: stored as '~'
  std::string o;
  for (auto& e : hist_) {
    if (!o.empty()) o += ';';
    o += e.first == ',' ? '~' : e.first;
    o += ':';
    for (bool b : e.second.right) o += b ? '1' : '0';
    o += ':';
    for (size_t i = 0; i < e.second.ms.size(); i++) {
      if (i) o += ',';
      o += std::to_string(e.second.ms[i]);
    }
  }
  return o;
}
void Icr::load(const std::string& s) {
  hist_.clear();
  size_t p = 0;
  while (p < s.size()) {
    size_t e = s.find(';', p);
    std::string it = s.substr(p, e == std::string::npos ? std::string::npos : e - p);
    p = e == std::string::npos ? s.size() : e + 1;
    if (it.size() < 3 || it[1] != ':') continue;
    size_t q = it.find(':', 2);
    if (q == std::string::npos) continue;
    Stat cs;
    for (size_t i = 2; i < q && cs.right.size() < 5; i++) cs.right.push_back(it[i] == '1');
    std::string ms = it.substr(q + 1);
    size_t r = 0;
    while (r < ms.size() && cs.ms.size() < 5) {
      size_t c2 = ms.find(',', r);
      cs.ms.push_back(atoi(ms.substr(r, c2 == std::string::npos ? std::string::npos : c2 - r).c_str()));
      r = c2 == std::string::npos ? ms.size() : c2 + 1;
    }
    hist_.push_back({it[0] == '~' ? ',' : it[0], cs});
  }
}

// ---- material
std::string groups(const std::string& set, int count, int len, std::mt19937& rng) {
  std::string o;
  if (set.empty()) return o;
  for (int i = 0; i < count; i++) {
    if (i) o += ' ';
    for (int j = 0; j < len; j++) o += set[(size_t)rnd(rng, (int)set.size())];
  }
  return o;
}
std::string words(int list, int count, std::mt19937& rng) {
  auto v = split(list == 1 ? kHam : kCommon);
  std::string o;
  for (int i = 0; i < count; i++) { if (i) o += ' '; o += pickFrom(rng, v); }
  return o;
}
std::string callsign(std::mt19937& r) {
  static const char* L = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
  static const std::vector<std::string> pre = {"K","W","N","VE","VA","G","M","DL","F","EA","I","PA","ON",
                                               "OH","SM","LA","OK","SP","HA","YO","JA","VK","ZL","PY","LU","ZS"};
  std::string c = pickFrom(r, pre) + char('0' + rnd(r, 10));
  for (int i = 0, n = 1 + rnd(r, 3); i < n; i++) c += L[rnd(r, 26)];
  if (r() / (double)r.max() < 0.1) c += "/P";
  return c;
}
std::string qso(int style, std::mt19937& r) {
  std::string me = callsign(r), dx = callsign(r);
  auto P = [&](std::vector<std::string> v) { return pickFrom(r, v); };
  if (style == 2)
    return "CQ TEST " + dx + " " + dx + " TEST " + me + " " + me + " 5NN " + P({"1","4","5","8","14","27"}) +
           " TU 5NN " + P({"3","5","7","8"}) + " TU " + dx + " TEST";
  if (style == 1) {
    std::string a = P({"OH","IN","CA","NY","TX"}), b = P({"OH","IN","CA","NY","TX"});
    return "CQ POTA DE " + dx + " " + dx + " K " + me + " " + me + " GM UR 5NN 5NN " + a + " " + a +
           " RR TU UR 5NN " + b + " 73 " + me + " TU 73 EE";
  }
  std::string rst = P({"599","579","559","449","589"});
  std::string name = P({"BOB","JIM","ANN","TOM","SUE","BILL","KEN","MARY","JOE","DAVE","PAT","RON"});
  std::string qth = P({"OHIO","TEXAS","BOSTON","DENVER","OTTAWA","LONDON","BERLIN","PARIS","MADRID","SEATTLE","IOWA","MAINE"});
  return me + " DE " + dx + " GE OM TNX FER CALL UR RST " + rst + " " + rst + " NAME " + name + " " + name +
         " QTH " + qth + " " + qth + " HW CPY " + me + " DE " + dx + " KN " + dx + " DE " + me +
         " R TNX " + name + " RIG " + P({"IC7300","K3","FT991","QMX","KX2","TS590"}) + " PWR " +
         P({"5","10","50","100"}) + "W ANT " + P({"DIPOLE","VERTICAL","EFHW","YAGI","LOOP"}) + " WX FB 73 " +
         dx + " DE " + me + " EE";
}

// ---- key decoder
void KeyDecoder::flush() {
  if (code_.empty()) return;
  char c = decode(code_);
  out_ += c ? c : '*';
  code_.clear();
  if (out_.size() > 300) out_.erase(0, out_.size() - 300);
}
void KeyDecoder::down(int64_t now) { if (!down_) { down_ = true; t0_ = now; } }
void KeyDecoder::up(int64_t now) {
  if (!down_) return;
  down_ = false; lastUp_ = now;
  int len = (int)(now - t0_);
  if (len < 10) return;   // contact bounce / tap noise
  bool dot = len < 2 * dit_;
  code_ += dot ? '.' : '-';
  dits_.push_back(dot ? len : len / 3);
  if (dits_.size() > 20) dits_.erase(dits_.begin());
}
void KeyDecoder::tick(int64_t now) {
  if (down_) return;
  int64_t gap = now - lastUp_;
  if (!code_.empty() && gap > 2 * dit_) flush();
  if (!out_.empty() && out_.back() != ' ' && gap > 5 * dit_) out_ += ' ';
}
int KeyDecoder::wpm() const {
  if (dits_.empty()) return 0;
  int s = 0; for (int d : dits_) s += d;
  s /= (int)dits_.size();
  return s > 0 ? 1200 / s : 0;
}
}  // namespace cwt
#endif

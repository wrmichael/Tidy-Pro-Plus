// TidyOS networking
#include "screen.h"
#include "shelfmsg.h"
#include "lwip/dns.h"
#include <sys/time.h>
#include <WiFi.h>
#ifdef TIDYOS_XIAO
#include "esp_bt.h"
#endif
#include <time.h>
#include "net.h"
#include "core.h"

// ============================================================ Wi-Fi

// ---- saved networks: up to 5, most recently used first. TidyOS joins whichever one it can.
#include <Preferences.h>
struct SavedNet { String ssid, pass; };
static std::vector<SavedNet> s_nets;
static const int MAX_NETS = 5;
static int s_tryIdx = 0;
static uint32_t s_tryAt = 0;

static void netsLoad()
{
  s_nets.clear();
  Preferences p;
  if (p.begin("tidynets", true)) {
    int n = p.getInt("n", 0);
    for (int i = 0; i < n && i < MAX_NETS; ++i) {
      char k[8];
      snprintf(k, sizeof(k), "s%d", i); String s = p.getString(k, "");
      snprintf(k, sizeof(k), "p%d", i); String w = p.getString(k, "");
      if (s.length()) s_nets.push_back({ s, w });
    }
    p.end();
  }
  // the one network older versions remembered
  if (gSet.ssid.length()) {
    bool have = false;
    for (auto & e : s_nets) if (e.ssid == gSet.ssid) have = true;
    if (!have) s_nets.insert(s_nets.begin(), { gSet.ssid, gSet.pass });
  }
}

static void netsSave()
{
  Preferences p;
  if (!p.begin("tidynets", false)) return;
  p.putInt("n", (int)s_nets.size());
  for (size_t i = 0; i < s_nets.size(); ++i) {
    char k[8];
    snprintf(k, sizeof(k), "s%d", (int)i); p.putString(k, s_nets[i].ssid);
    snprintf(k, sizeof(k), "p%d", (int)i); p.putString(k, s_nets[i].pass);
  }
  p.end();
}

static void netsRemember(const String & ssid, const String & pass)     // to the front of the list
{
  for (size_t i = 0; i < s_nets.size(); ++i) if (s_nets[i].ssid == ssid) { s_nets.erase(s_nets.begin() + i); break; }
  s_nets.insert(s_nets.begin(), { ssid, pass });
  if ((int)s_nets.size() > MAX_NETS) s_nets.resize(MAX_NETS);
  netsSave();
}

void netSavedList(std::vector<std::string> & out) { out.clear(); for (auto & e : s_nets) out.push_back(e.ssid.c_str()); }

bool netSavedPassword(const std::string & ssid, std::string & pass)
{
  for (auto & e : s_nets) if (ssid == e.ssid.c_str()) { pass = e.pass.c_str(); return true; }
  return false;
}

void netForget(const std::string & ssid)
{
  for (size_t i = 0; i < s_nets.size(); ++i) if (ssid == s_nets[i].ssid.c_str()) { s_nets.erase(s_nets.begin() + i); break; }
  netsSave();
  if (gSet.ssid == ssid.c_str()) {
    gSet.ssid = s_nets.empty() ? "" : s_nets[0].ssid;
    gSet.pass = s_nets.empty() ? "" : s_nets[0].pass;
    settingsSave();
  }
}

static bool s_resumeMsgs = false;
// Why joining fails, from the Wi-Fi driver (logged, and shown in Settings). Joining from the hotspot
// gives up after 45 s: while it keeps trying, the radio keeps leaving the hotspot's channel to look
// and the hotspot drops whoever is on it.
static volatile int s_failReason = 0;
static uint32_t s_joinAt = 0;           // a join started from the hotspot (0 = none)
static bool s_gaveUp = false;
static const char * reasonText(int r)
{
  switch (r) {
    case 15: case 204: return "Wrong password?";
    case 2: case 202: return "Router was slow to answer - retrying";
    case 201: return "Not found (2.4 GHz only)";
    case 200: return "Signal lost - too far?";
    case 203: return "Router refused it";
    case 0:   return "";
    default:  return "Couldn't join";
  }
}
std::string netJoinProblem()
{
  if (WiFi.status() == WL_CONNECTED || !s_failReason) return "";
  return std::string(s_gaveUp ? "Gave up: " : "") + reasonText(s_failReason);
}    // messages were paused to join from the hotspot: back on once settled

// Wi-Fi power saving, set only through here. With Bluetooth running too (the XIAO's keyboard + mouse) the two
// share one radio and the chip insists on "modem sleep": switching it off there calls abort(), which restarted the
// XIAO over and over at start-up. So it stays on (the lightest kind) while Bluetooth is up, and off otherwise.
void netSetSleep(bool nap)
{
#ifdef TIDYOS_XIAO
  if (esp_bt_controller_get_status() != ESP_BT_CONTROLLER_STATUS_IDLE) nap = true;
#endif
  WiFi.setSleep(nap ? WIFI_PS_MIN_MODEM : WIFI_PS_NONE);
}

void netBegin()
{
  netsLoad();
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  static std::string host = boardHost();      // unique, so several TidyOS boards can share a Wi-Fi
  WiFi.setHostname(host.c_str());
#ifdef TIDYOS_HTML5
  netSetSleep(false);         // power saving makes the hotspot drop joins (and the browser view laggy)
#endif
  WiFi.onEvent([](arduino_event_id_t e, arduino_event_info_t info) {
    static int lastR = -1;
    static uint32_t lastAt = 0;
    if (e == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
      int r = info.wifi_sta_disconnected.reason;
      s_failReason = r;
      if (r != lastR || millis() - lastAt > 10000) {          // (it retries every few seconds: don't flood the log)
        Serial.printf("[TidyOS] Wi-Fi \"%.32s\": not joined - reason %d (%s), signal %d dBm, chip RAM %uK\n",
                      (const char *)info.wifi_sta_disconnected.ssid, r, reasonText(r),
                      (int)info.wifi_sta_disconnected.rssi, (unsigned)(ramInternal() / 1024));
        lastR = r; lastAt = millis();
      }
    } else if (e == ARDUINO_EVENT_WIFI_STA_GOT_IP) {
      s_failReason = 0; lastR = -1;
      Serial.printf("[TidyOS] Wi-Fi joined, address %s\n", IPAddress(info.got_ip.ip_info.ip.addr).toString().c_str());
    }
  });
  if (gSet.ssid.length() && gSet.hotspot)
    Serial.printf("[TidyOS] \"Run TidyOS Hotspot\" is on (Settings): not joining \"%s\" - hotspot only\n", gSet.ssid.c_str());
  else if (gSet.ssid.length()) Serial.printf("[TidyOS] joining saved Wi-Fi \"%s\"\n", gSet.ssid.c_str());
  else Serial.println("[TidyOS] no Wi-Fi saved yet - the hotspot opens");
  if (gSet.ssid.length() && !gSet.hotspot)          // (hotspot mode: TidyOS's own network only)
    WiFi.begin(gSet.ssid.c_str(), gSet.pass.c_str());
  netApplyClock();
}

void netConnect(const char * ssid, const char * pass)
{
  gSet.ssid = ssid;
  gSet.pass = pass;
  // joining a Wi-Fi means you want it: "Run TidyOS Hotspot" goes off. (Left on, it's saved, and every restart
  // went straight to hotspot-only mode without trying the home Wi-Fi - it looked like the Wi-Fi was forgotten.)
  if (gSet.hotspot) { gSet.hotspot = false; Serial.println("[TidyOS] hotspot-only mode off (joining Wi-Fi)"); }
  settingsSave();
  netsRemember(ssid, pass);
  s_tryIdx = 0; s_tryAt = millis();
  s_failReason = 0; s_gaveUp = false; s_joinAt = 0;
  if (screenApOn()) {
    // (noted before anything that takes time: the hotspot's "someone is on it, stop looking for Wi-Fi" rule runs
    // once a second in another task, and up to 3.6.23 it cancelled the join a second after Connect was clicked)
    uint32_t t = millis(); s_joinAt = t ? t : 1;
    screenStaResume();
  }
  if (screenApOn() && WiFi.status() != WL_CONNECTED) {
    bool was = ramFreeForJoin();
    if (was || (msgPaused() && msgWanted())) s_resumeMsgs = true;   // (opening Settings may have paused them already)
  }
  Serial.printf("[TidyOS] joining \"%s\" (hotspot %s): leaving the old network\n", ssid, screenApOn() ? "up" : "off");
  WiFi.setAutoReconnect(true);
  WiFi.disconnect();
  delay(50);
  Serial.println("[TidyOS] joining: starting");
  WiFi.begin(ssid, pass);
  Serial.println("[TidyOS] joining: started (it says when it's in)");
}

bool netJoining() { return s_joinAt != 0; }
bool netConnected() { return WiFi.status() == WL_CONNECTED; }
// the home network's name, noted once when it joins: asking the Wi-Fi chip every second from other tasks
// (the P4 asks its C6 over a link that isn't safe from two tasks at once) crashed the P4
static char s_curSsid[33] = "";
const char * netSsid() { return s_curSsid; }

bool netReachable() { return WiFi.status() == WL_CONNECTED || screenApOn(); }

std::string netStatus()
{
  if (screenApOn() && WiFi.status() != WL_CONNECTED)
    return "Hotspot " + boardId() + " - " + screenUrl();
  if (!gSet.ssid.length())
    return "Wi-Fi not set up";
  if (WiFi.status() == WL_CONNECTED) {
    String s = String(s_curSsid[0] ? s_curSsid : gSet.ssid.c_str()) + "  " + WiFi.localIP().toString();
    return s.c_str();
  }
  const char * trying = s_nets.empty() ? gSet.ssid.c_str() : s_nets[s_tryIdx % s_nets.size()].ssid.c_str();
  return std::string("Connecting to ") + trying + "...";
}

// Scanning with the TidyOS hotspot up is slow: the radio keeps hopping back to the hotspot's
// channel between channels, so a scan can take over 6 s - and the Wi-Fi library then reports it
// as "failed" (its own 6 s limit) even though the results arrive a moment later. So: wait up to
// 20 s for them, and only start over when the radio refused to start the scan at all.
static int s_scanTries = 0;
static uint32_t s_scanAt = 0, s_scanRetryAt = 0;
static bool s_scanRunning = false;
static void scanKick()
{
  WiFi.scanDelete();
  int r = WiFi.scanNetworks(true, true);           // async, include hidden ones
  s_scanRunning = r != WIFI_SCAN_FAILED;
  s_scanAt = millis();
  s_scanRetryAt = s_scanRunning ? 0 : millis() + 700;
}
void netScanStart()
{
  s_scanTries = 1;
  scanKick();
}

int netScanResults(std::vector<std::string> & out)
{
  int n = WiFi.scanComplete();
  if (n == WIFI_SCAN_RUNNING) return -1;
  if (n < 0) {
    if (s_scanRunning && millis() - s_scanAt < 20000) return -1;        // started: the results are still coming
    if (s_scanTries >= 4) { s_scanRunning = false; Serial.println("[TidyOS] Wi-Fi scan: the radio wouldn't scan"); return 0; }
    if (!s_scanRetryAt) s_scanRetryAt = millis() + 700;
    if ((int32_t)(millis() - s_scanRetryAt) < 0) return -1;
    ++s_scanTries;
    scanKick();                                                          // the radio was busy: try again
    return -1;
  }
  s_scanRunning = false;
  out.clear();
  for (int i = 0; i < n; ++i) {
    String s = WiFi.SSID(i);
    if (i < 8) Serial.printf("[TidyOS]   \"%.32s\" %d dBm, channel %d%s\n", s.c_str(), (int)WiFi.RSSI(i), (int)WiFi.channel(i),
                             WiFi.RSSI(i) < -80 ? " - very weak (is the Wi-Fi antenna on?)" : "");
    if (!s.length()) continue;
    bool dup = false;
    for (auto & e : out) if (e == s.c_str()) dup = true;
    if (!dup) out.push_back(s.c_str());
  }
  WiFi.scanDelete();
  Serial.printf("[TidyOS] Wi-Fi scan: %d network(s) after %u ms, %d tr%s\n", (int)out.size(), (unsigned)(millis() - s_scanAt), s_scanTries, s_scanTries == 1 ? "y" : "ies");
  return out.size();
}

void netApplyClock()
{
  long off = (long)gSet.tzHours10 * 360;   // tenths of an hour -> seconds
  // the last server is a plain IP address (time.google.com), so the clock still sets if DNS is broken
  configTime(off, gSet.dst ? 3600 : 0, "pool.ntp.org", "time.google.com", "216.239.35.0");
}

bool netClockSet()
{
  time_t now = time(nullptr);
  return now > 1700000000;     // after Nov 2023
}

// Make sure the Wi-Fi connection has working DNS servers. Starting or stopping the setup hotspot
// can wipe them, which silently breaks the clock, the browser and Shelf lookups.
void netFixDns()
{
  if (WiFi.status() != WL_CONNECTED) return;
  const ip_addr_t * d = dns_getserver(0);
  uint32_t a = (d && IP_IS_V4(d)) ? ip4_addr_get_u32(ip_2_ip4(d)) : 0;
  bool bad = a == 0 || (a & 0x00FFFFFF) == 0x0004A8C0 || (a & 0x00FFFFFF) == 0x0001010A;   // 0.0.0.0, or our own hotspot (10.1.1.x, before 3.4.17 192.168.4.x)
  if (bad) {
    ip_addr_t gw, g8;
    IPAddress r = WiFi.gatewayIP();
    IP_ADDR4(&gw, r[0], r[1], r[2], r[3]);
    IP_ADDR4(&g8, 8, 8, 8, 8);
    dns_setserver(0, &gw);
    dns_setserver(1, &g8);
    Serial.println("[TidyOS] DNS servers were missing - using the router and 8.8.8.8");
  }
}

// called once a second from the desktop: re-sync the clock whenever Wi-Fi (re)connects
void netTick()
{
  static bool was = false;
  static uint32_t lastTry = 0;
  bool now = WiFi.status() == WL_CONNECTED;
  // not connected: every 20 s try the next saved network (home, work, phone...)
  static uint32_t retryAt = 0;
  static int retries = 0;
  if (now) { s_tryAt = millis(); s_joinAt = 0; retries = 0; }
  else if (!s_joinAt && s_nets.size() <= 1 && gSet.ssid.length() && !gSet.hotspot && !s_gaveUp && s_failReason && !screenStaPaused() &&
           millis() - retryAt > (screenApOn() && WiFi.softAPgetStationNum() > 0 ? 120000u : (uint32_t)std::min(60000, 10000 << std::min(retries, 3)))) {
    // The Wi-Fi library gives up for good on some refusals (202 "wrong password" among them) - and routers
    // refuse the first tries after a power-up now and then (3.0.1 log: 203, 202, then never again).
    // Keep trying: 10 s, 20 s, 40 s, then every minute; every 2 minutes while someone's on the hotspot
    // (each try sends the radio looking for the router, which drops them for a moment).
    retryAt = millis(); ++retries;
    Serial.printf("[TidyOS] Wi-Fi \"%s\": trying again (last time: %s)\n", gSet.ssid.c_str(), reasonText(s_failReason));
    WiFi.setAutoReconnect(true);
    WiFi.disconnect(false);
    delay(20);
    WiFi.begin(gSet.ssid.c_str(), gSet.pass.c_str());
  }
  else if (s_joinAt && screenApOn() && millis() - s_joinAt > 45000) {
    // joining from the hotspot isn't working: stop, so the hotspot is steady again (Connect tries again)
    s_joinAt = 0; s_gaveUp = true;
    WiFi.setAutoReconnect(false);
    WiFi.disconnect(false);
    Serial.printf("[TidyOS] Wi-Fi \"%s\": gave up after 45 s (%s) - the hotspot stays on\n", gSet.ssid.c_str(), reasonText(s_failReason));
  }
  else if (!s_joinAt && s_nets.size() > 1 && !gSet.hotspot && !screenStaPaused() && millis() - s_tryAt > 20000) {
    s_tryIdx = (s_tryIdx + 1) % s_nets.size();
    s_tryAt = millis();
    Serial.printf("[TidyOS] trying saved Wi-Fi \"%s\"\n", s_nets[s_tryIdx].ssid.c_str());
    WiFi.disconnect(false);
    delay(20);
    WiFi.begin(s_nets[s_tryIdx].ssid.c_str(), s_nets[s_tryIdx].pass.c_str());
  }
  if (now && !was) {
    // joined: this network goes first next time
    String cur = WiFi.SSID();
    strlcpy(s_curSsid, cur.length() ? cur.c_str() : gSet.ssid.c_str(), sizeof(s_curSsid));
    if (cur.length() && cur != gSet.ssid) {
      for (auto & e : s_nets) if (e.ssid == cur) {
        SavedNet c = e;                          // (a copy: netsRemember reorders the list)
        gSet.ssid = c.ssid; gSet.pass = c.pass; settingsSave();
        netsRemember(c.ssid, c.pass);
        s_tryIdx = 0;
        break;
      }
    } netFixDns(); netApplyClock(); lastTry = millis(); if (msgWanted()) msgBegin(); }
  else if (now && s_resumeMsgs && !screenApOn()) { s_resumeMsgs = false; msgResume(); }   // the hotspot's memory is back
  else if (now && !netClockSet() && millis() - lastTry > 30000) { netFixDns(); netApplyClock(); lastTry = millis(); }
  // on the hotspot (at work, in the car) with Wi-Fi set up before: Messages and the Coms mesh start anyway
  if (!now && screenApOn() && gSet.ssid.length() && msgWanted() && !msgStarted()) msgBegin();
  if (!now && was) s_curSsid[0] = 0;
  was = now;
}

void netSetClockFrom(uint32_t epoch)
{
  if (netClockSet() || epoch < 1700000000) return;
  struct timeval tv = { (time_t)epoch, 0 };
  settimeofday(&tv, nullptr);
  netApplyClock();          // keeps the time zone, and NTP still corrects it later
  Serial.println("[TidyOS] clock set from the browser");
}

// ============================================================ URL helpers

static std::string urlEncode(const std::string & s)
{
  static const char * hex = "0123456789ABCDEF";
  std::string o;
  for (unsigned char c : s) {
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') o += c;
    else if (c == ' ') o += '+';
    else { o += '%'; o += hex[c >> 4]; o += hex[c & 15]; }
  }
  return o;
}

std::string urlFromInput(const std::string & typed)
{
  std::string t = typed;
  while (!t.empty() && t[0] == ' ') t.erase(0, 1);
  while (!t.empty() && t.back() == ' ') t.pop_back();
  if (t.empty()) return t;
  if (t.find("://") != std::string::npos) return t;
  bool looksLikeHost = t.find(' ') == std::string::npos && (t.find('.') != std::string::npos || t.find(':') != std::string::npos);
  if (looksLikeHost) return "http://" + t;
  if (gSet.proxy.length())
    return "https://html.duckduckgo.com/html/?q=" + urlEncode(t);
  return "http://frogfind.com/?q=" + urlEncode(t);      // FrogFind: plain-HTTP search for vintage computers
}

static std::string resolveUrl(const std::string & base, const std::string & href)
{
  if (href.empty() || href[0] == '#') return "";
  if (href.compare(0, 7, "mailto:") == 0 || href.compare(0, 11, "javascript:") == 0 || href.compare(0, 4, "tel:") == 0) return "";
  // absolute? (scheme letters followed by ://)
  size_t sch = href.find("://");
  if (sch != std::string::npos && sch > 0) {
    bool scheme = true;
    for (size_t i = 0; i < sch; ++i)
      if (!isalnum((unsigned char)href[i]) && href[i] != '+' && href[i] != '-' && href[i] != '.') scheme = false;
    if (scheme) return href;
  }
  size_t se = base.find("://");
  if (se == std::string::npos) return href;
  std::string scheme = base.substr(0, se);
  size_t hs = se + 3;
  size_t pe = base.find('/', hs);
  std::string origin = pe == std::string::npos ? base : base.substr(0, pe);
  if (href.compare(0, 2, "//") == 0) return scheme + ":" + href;
  if (href[0] == '/') return origin + href;
  std::string dir = pe == std::string::npos ? origin + "/" : base.substr(0, base.rfind('/') + 1);
  size_t q = dir.find('?');
  if (q != std::string::npos) dir = dir.substr(0, dir.rfind('/', q) + 1);
  return dir + href;
}

// ============================================================ HTML -> text (streaming)

class HtmlText {
public:
  std::string text, title, base;
  std::vector<std::string> links;
  size_t maxText = 16000;

  void feed(const char * p, size_t n) { for (size_t i = 0; i < n; ++i) put((unsigned char)p[i]); }

  std::string result() {          // builds the result inside `text` (no second copy of the page)
    text.insert(0, "TITLE: " + title + "\nURL: " + base + "\n---\n");
    text += "\n#LINKS#\n";
    for (size_t i = 0; i < links.size(); ++i) {
      text += std::to_string(i + 1) + " " + links[i] + "\n";
      std::string().swap(links[i]);
    }
    std::vector<std::string>().swap(links);
    return std::move(text);
  }

private:
  enum { S_TEXT, S_TAG, S_COMMENT, S_ENT } st = S_TEXT;
  std::string tag, ent, skipUntil;
  bool inTitle = false, pre = false, lastSpace = true;
  int  nl = 2, curLink = 0, utf = 0;
  uint32_t ucode = 0;

  void outc(char c) {
    if (text.size() >= maxText) return;
    if (c == '\n') {
      if (nl >= 2) return;
      while (!text.empty() && text.back() == ' ') text.pop_back();
      text += '\n'; ++nl; lastSpace = true; return;
    }
    if (c == ' ' && !pre) {
      if (lastSpace) return;
      text += ' '; lastSpace = true; return;
    }
    text += c; nl = 0; lastSpace = false;
  }
  void outs(const char * s) { while (*s) outc(*s++); }

  void emitChar(uint32_t cp) {
    if (!skipUntil.empty()) return;
    if (inTitle) {
      if (title.size() < 120) {
        if (cp == '\n' || cp == '\t' || cp == 0xA0) cp = ' ';
        else if (cp == 0x2013 || cp == 0x2014) cp = '-';
        else if (cp == 0x2018 || cp == 0x2019) cp = '\'';
        if (cp < 128 && !(cp == ' ' && !title.empty() && title.back() == ' ')) title += (char)cp;
      }
      return;
    }
    if (cp == '\r') return;
    if (cp == '\t' || cp == '\n') { if (pre && cp == '\n') outc('\n'); else outc(' '); return; }
    if (cp < 128) { outc((char)cp); return; }
    switch (cp) {
      case 0xA0: outc(' '); break;
      case 0x2018: case 0x2019: outc('\''); break;
      case 0x201C: case 0x201D: outc('"'); break;
      case 0x2013: case 0x2014: outc('-'); break;
      case 0x2026: outs("..."); break;
      case 0x2022: outc('*'); break;
      case 0xA9: outs("(c)"); break;
      case 0xE9: case 0xE8: case 0xEA: outc('e'); break;
      case 0xE1: case 0xE0: case 0xE2: outc('a'); break;
      case 0xF3: case 0xF6: outc('o'); break;
      case 0xFC: case 0xFA: outc('u'); break;
      case 0xED: outc('i'); break;
      case 0xF1: outc('n'); break;
      default: break;
    }
  }

  void put(unsigned char c) {
    switch (st) {
      case S_TEXT:
        if (c == '<') { st = S_TAG; tag.clear(); return; }
        if (c == '&') { st = S_ENT; ent.clear(); return; }
        utf8(c);
        return;
      case S_ENT:
        if (c == ';' || ent.size() > 8 || c == ' ' || c == '<') {
          entity();
          st = S_TEXT;
          if (c == '<') { st = S_TAG; tag.clear(); }
          else if (c == ' ') emitChar(' ');
          return;
        }
        ent += (char)c;
        return;
      case S_TAG:
        if (tag.size() == 3 && tag == "!--") { st = S_COMMENT; tag.clear(); }
        if (c == '>') { st = S_TEXT; doTag(); return; }
        if (tag.size() < 600) tag += (char)c;
        return;
      case S_COMMENT:
        tag += (char)c;
        if (tag.size() > 3) tag.erase(0, tag.size() - 3);
        if (tag == "-->") st = S_TEXT;
        return;
    }
  }

  void utf8(unsigned char c) {
    if (utf) {
      if ((c & 0xC0) == 0x80) { ucode = (ucode << 6) | (c & 0x3F); if (--utf == 0) emitChar(ucode); return; }
      utf = 0;
    }
    if (c < 0x80) { emitChar(c); return; }
    if ((c & 0xE0) == 0xC0) { utf = 1; ucode = c & 0x1F; return; }
    if ((c & 0xF0) == 0xE0) { utf = 2; ucode = c & 0x0F; return; }
    if ((c & 0xF8) == 0xF0) { utf = 3; ucode = c & 0x07; return; }
    emitChar(c);   // latin-1 fallback
  }

  void entity() {
    if (ent == "amp") emitChar('&');
    else if (ent == "lt") emitChar('<');
    else if (ent == "gt") emitChar('>');
    else if (ent == "quot") emitChar('"');
    else if (ent == "apos" || ent == "#39") emitChar('\'');
    else if (ent == "nbsp") emitChar(' ');
    else if (ent == "copy") emitChar(0xA9);
    else if (ent == "mdash" || ent == "ndash") emitChar('-');
    else if (ent == "hellip") emitChar(0x2026);
    else if (ent == "rsquo" || ent == "lsquo") emitChar('\'');
    else if (ent == "rdquo" || ent == "ldquo") emitChar('"');
    else if (ent.size() > 1 && ent[0] == '#') {
      uint32_t v = (ent[1] == 'x' || ent[1] == 'X') ? strtoul(ent.c_str() + 2, nullptr, 16) : strtoul(ent.c_str() + 1, nullptr, 10);
      emitChar(v);
    } else {
      emitChar('&');
      for (char ch : ent) emitChar(ch);
    }
  }

  static std::string attr(const std::string & t, const char * name) {
    std::string low = t;
    for (auto & ch : low) ch = tolower(ch);
    std::string key = std::string(name) + "=";
    size_t p = 0;
    while ((p = low.find(key, p)) != std::string::npos) {
      if (p == 0 || isspace((unsigned char)low[p - 1])) break;
      p += key.size();
    }
    if (p == std::string::npos) return "";
    p += key.size();
    if (p >= t.size()) return "";
    char q = t[p];
    if (q == '"' || q == '\'') {
      size_t e = t.find(q, p + 1);
      return t.substr(p + 1, e == std::string::npos ? std::string::npos : e - p - 1);
    }
    size_t e = p;
    while (e < t.size() && !isspace((unsigned char)t[e])) ++e;
    return t.substr(p, e - p);
  }

  void doTag() {
    if (tag.empty() || tag[0] == '!' || tag[0] == '?') return;
    bool close = tag[0] == '/';
    size_t s = close ? 1 : 0, e = s;
    while (e < tag.size() && !isspace((unsigned char)tag[e]) && tag[e] != '/') ++e;
    std::string name = tag.substr(s, e - s);
    for (auto & ch : name) ch = tolower(ch);

    if (!skipUntil.empty()) {
      if (close && name == skipUntil) skipUntil.clear();
      return;
    }
    if (!close && (name == "script" || name == "style" || name == "noscript" || name == "svg" || name == "template" || name == "select")) {
      skipUntil = name;
      return;
    }
    if (name == "title") { inTitle = !close; return; }
    if (name == "a") {
      if (!close) {
        std::string u = resolveUrl(base, attr(tag, "href"));
        if (!u.empty() && links.size() < 250) { links.push_back(u); curLink = links.size(); }
        else curLink = 0;
      } else if (curLink) {
        char b[12];
        snprintf(b, sizeof(b), "[%d]", curLink);
        outs(b);
        curLink = 0;
      }
      return;
    }
    if (name == "pre") { pre = !close; outc('\n'); return; }
    if (name == "br") { outc('\n'); nl = 0; return; }
    if (name == "li") { if (!close) { outc('\n'); outs(" * "); } return; }
    if (name == "hr") { outc('\n'); outs("----------------------------------------"); outc('\n'); return; }
    if (name == "td" || name == "th") { if (!close) outs("  "); return; }
    if (name == "img" && !close) {
      std::string alt = attr(tag, "alt");
      if (!alt.empty() && alt.size() < 60) { outs("[img: "); outs(alt.c_str()); outs("] "); }
      return;
    }
    if (name.size() == 2 && name[0] == 'h' && name[1] >= '1' && name[1] <= '6') {
      outc('\n'); outc('\n');
      if (!close && name[1] <= '2') outs("== ");
      return;
    }
    static const char * blocks[] = { "p", "div", "ul", "ol", "tr", "table", "section", "article", "header", "footer",
                                     "nav", "blockquote", "form", "dl", "dt", "dd", "main", "aside", "figure", "h", nullptr };
    for (int i = 0; blocks[i]; ++i)
      if (name == blocks[i]) { outc('\n'); if (name == "p") outc('\n'); return; }
  }
};

// ============================================================ fetch task

static volatile FetchState s_state = FETCH_IDLE;
static std::string s_url, s_result;

// Small HTTP/1.0 client (smaller than HTTPClient and easy on RAM)
static bool readLine(WiFiClient & c, std::string & line, uint32_t timeoutMs)
{
  line.clear();
  uint32_t t0 = millis();
  while (millis() - t0 < timeoutMs) {
    while (c.available()) {
      char ch = c.read();
      if (ch == '\n') { if (!line.empty() && line.back() == '\r') line.pop_back(); return true; }
      if (line.size() < 1024) line += ch;
    }
    if (!c.connected()) return !line.empty();
    delay(2);
  }
  return false;
}

static bool httpGet(const std::string & url0, std::function<bool(const char *, size_t)> sink, std::string & finalUrl, std::string & err)
{
  std::string url = url0;
  for (int hop = 0; hop < 6; ++hop) {
    if (url.compare(0, 7, "http://") != 0) {
      err = url.compare(0, 8, "https://") == 0 ? "Secure (https) pages need FrogFind or the browser helper." : "Only http:// addresses are supported.";
      return false;
    }
    size_t hs = 7, pe = url.find('/', hs);
    std::string hostport = url.substr(hs, pe == std::string::npos ? std::string::npos : pe - hs);
    std::string path = pe == std::string::npos ? "/" : url.substr(pe);
    size_t hash = path.find('#');
    if (hash != std::string::npos) path.erase(hash);
    std::string host = hostport;
    int port = 80;
    size_t colon = hostport.find(':');
    if (colon != std::string::npos) { host = hostport.substr(0, colon); port = atoi(hostport.c_str() + colon + 1); }

    WiFiClient c;
    if (!c.connect(host.c_str(), port, 8000)) { err = "Could not reach " + host; return false; }
    std::string req = "GET " + path + " HTTP/1.0\r\nHost: " + hostport +
                      "\r\nUser-Agent: Mozilla/5.0 (TidyOS ESP32; text browser)\r\nAccept: text/html,text/plain;q=0.9,*/*;q=0.5\r\n"
                      "Accept-Encoding: identity\r\nConnection: close\r\n\r\n";
    c.write((const uint8_t *)req.data(), req.size());
    gNetTx += req.size();

    std::string line;
    if (!readLine(c, line, 12000)) { err = "No answer from " + host; c.stop(); return false; }
    int code = 0;
    size_t sp = line.find(' ');
    if (sp != std::string::npos) code = atoi(line.c_str() + sp + 1);
    std::string location;
    while (readLine(c, line, 8000) && !line.empty()) {
      if (line.size() > 9 && strncasecmp(line.c_str(), "location:", 9) == 0) {
        location = line.substr(9);
        while (!location.empty() && location[0] == ' ') location.erase(0, 1);
      }
    }
    if ((code == 301 || code == 302 || code == 303 || code == 307 || code == 308) && !location.empty()) {
      c.stop();
      url = resolveUrl(url, location);
      if (url.compare(0, 8, "https://") == 0 && !gSet.proxy.length())
        url = "http://frogfind.com/read.php?a=" + url;
      continue;
    }
    if (code != 200) { err = "The site answered with error " + std::to_string(code); c.stop(); return false; }

    finalUrl = url;
    char buf[512];
    size_t total = 0;
    uint32_t lastData = millis();
    while (true) {
      int av = c.available();
      if (av > 0) {
        int r = c.read((uint8_t *)buf, av > (int)sizeof(buf) ? sizeof(buf) : av);
        if (r <= 0) break;
        total += r;
        gNetRx += r;
        lastData = millis();
        if (!sink(buf, r) || total > 400000) break;
      } else {
        if (!c.connected() || millis() - lastData > 8000) break;
        delay(5);
      }
    }
    c.stop();
    return true;
  }
  err = "Too many redirects";
  return false;
}

static void fetchTaskBody(void * arg)
{
  std::string url = s_url, err, finalUrl;
  std::string out;
  if (!netConnected() && screenViewer()) {
    // only TidyOS's own hotspot: the web page showing TidyOS fetches the page over its device's internet.
    // (Browsers only allow that for sites that permit it - many don't. https is fine this way.)
    HtmlText * h = new HtmlText;
    h->base = url;
    int st = screenRelayGet(url.c_str(), [&](const uint8_t * d, size_t n, size_t) { h->feed((const char *)d, n); return h->text.size() < h->maxText; });
    if (st == 200 || st == -12) out = h->result();
    else if (st == -16 || st == -11) err = "No internet here, and this site doesn't let your web browser fetch it for TidyOS. Join Wi-Fi in Settings for the full web.";
    else err = "Your web browser couldn't get the page (" + std::to_string(st) + ").";
    finalUrl = url;
    delete h;
  } else if (!netConnected()) {
    err = "Not connected to Wi-Fi. Open Settings to connect.";
  } else if (gSet.proxy.length()) {
    // Browser helper on The Shelf / a Pi does the heavy lifting (https, big pages)
    std::string p = std::string("http://") + gSet.proxy.c_str() + "/fetch?w=76&url=" + urlEncode(url);
    out.reserve(8192);
    bool ok = httpGet(p, [&](const char * d, size_t n) { if (out.size() + n > 32000) return false; out.append(d, n); return true; }, finalUrl, err);
    if (!ok) err = "Browser helper (" + std::string(gSet.proxy.c_str()) + "): " + err;
  } else {
    // No helper: secure (https) pages go through FrogFind's plain-HTTP reader,
    // so the ESP32 never has to do heavy TLS encryption.
    std::string real = url;
    if (real.compare(0, 8, "https://") == 0)
      real = "http://frogfind.com/read.php?a=" + url;
    HtmlText * h = new HtmlText;
    h->base = real;
    bool ok = httpGet(real, [&](const char * d, size_t n) { h->feed(d, n); return h->text.size() < h->maxText; }, finalUrl, err);
    if (ok) out = h->result();
    delete h;
  }
  if (out.empty() && err.empty()) err = "The page was empty.";
  if (err.empty()) s_result = std::move(out); else s_result = err;
  s_state  = err.empty() ? FETCH_DONE : FETCH_ERROR;
  return;
}

// runs the task, then ends it - after the body's locals are destroyed (vTaskDelete
// inside the body would skip their destructors and leak their memory)
static void fetchTask(void * arg) { fetchTaskBody(arg); vTaskDelete(nullptr); }

void fetchStart(const std::string & url)
{
  if (s_state == FETCH_BUSY) return;
  s_url    = url;
  s_result.clear();
  s_state  = FETCH_BUSY;
  if (xTaskCreatePinnedToCore(fetchTask, "fetch", 12288, nullptr, 2, nullptr, 0) != pdPASS) {
    s_result = "Out of memory";
    s_state  = FETCH_ERROR;
  }
}

FetchState fetchState() { return s_state; }

std::string fetchTake()
{
  std::string r;
  r.swap(s_result);
  s_state = FETCH_IDLE;
  return r;
}

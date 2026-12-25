// Ham Tools feeds. See p4_ham.h. One fetch task at a time per kind;
// results are plain display lines so the touch UI stays simple.
#if defined(SHELF_P4)
#include "shelf.h"
#include "p4_ham.h"
#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <mutex>
#include <new>
#include <Preferences.h>
#include <math.h>

static std::vector<String> s_lines[HAM_KINDS];
static String s_status[HAM_KINDS];
static bool s_busy[HAM_KINDS] = {};   // claimed atomically in hamStart (3.6.71)
static volatile uint32_t s_ver[HAM_KINDS] = {};
static uint32_t s_at[HAM_KINDS] = {};
// Stuck-fetch report: when the running fetch started and which step it is on, so a fetch that never
// returns shows on screen and in the log instead of "Fetching live data..." forever (2026-12-22: a map
// tile download hung in a TLS handshake with 16 KB of internal RAM left; every retry was then ignored).
static volatile uint32_t s_startAt[HAM_KINDS] = {};
static const char* volatile s_stage[HAM_KINDS] = {};
static bool s_stuckLogged[HAM_KINDS] = {};
static const uint32_t HAM_STUCK_MS = 90000;
static void stage(int kind, const char* what) { s_stage[kind] = what; }
static std::mutex s_mx;
static std::vector<HamBand> s_outlook;
static std::vector<HamSpot> s_spots;   // newest first, telnet spots kept between fetches
static std::vector<HamActivator> s_activators;

static void publish(int kind, std::vector<String> lines, const String& status) {
  std::lock_guard<std::mutex> lk(s_mx);
  s_lines[kind] = std::move(lines);
  s_status[kind] = status;
  s_ver[kind]++;
  s_at[kind] = millis() | 1;
}
static String stamp() {
  time_t now = time(nullptr);
  struct tm t; gmtime_r(&now, &t);
  char b[32]; snprintf(b, sizeof b, "updated %02d:%02d UTC", t.tm_hour, t.tm_min);
  return b;
}
// Big bodies (157KB channels.json, ~300-station Radio Browser replies) must
// NOT go through http.getString(): an Arduino String lives on internal heap
// and realloc-doubling a 157KB body fails/fragment -> empty/short body ->
// "Channels update failed" + Indiana 0 stations (Wayne photo 2026-12-22).
// Stream chunked-decoded (writeToStream) into a PSRAM buffer instead.
struct BigBodySink : public Stream {
  char* buf = nullptr; size_t len = 0, cap = 0; bool oom = false;
  ~BigBodySink() { if (buf) heap_caps_free(buf); }
  int available() override { return 0; }
  int read() override { return -1; }
  int peek() override { return -1; }
  size_t write(uint8_t c) override { return write(&c, 1); }
  size_t write(const uint8_t* d, size_t n) override {
    if (oom || len + n > 1048576) { oom = true; return 0; }
    if (len + n + 1 > cap) {
      size_t nc = cap ? cap : 16384;
      while (nc < len + n + 1) nc *= 2;
      char* nb = (char*)heap_caps_realloc(buf, nc, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
      if (!nb) { oom = true; return 0; }
      buf = nb; cap = nc;
    }
    memcpy(buf + len, d, n); len += n; buf[len] = 0;
    return n;
  }
};
// Last-ditch guard. TLS buffers come from PSRAM now (main.cpp: mbedtls_platform_set_calloc_free), but the
// socket, lwIP and the hosted Wi-Fi link still need some internal RAM; with almost none left a handshake
// can fail or never return (2026-12-22, largest block 16.9 KB): don't start one, say why.
static bool tlsRoom(const String& url) {
  uint32_t big = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
  uint32_t fr = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
  if (big >= 8 * 1024 && fr >= 24 * 1024) return true;
  shelfReleaseHeapReserve("TLS fetch");               // the 16 KB reserve may be what makes it fit
  big = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
  fr = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
  if (big >= 8 * 1024 && fr >= 24 * 1024) return true;
  Serial.printf("[fetch] skipped %s: low memory (internal free %u largest %u)\n", url.c_str(), (unsigned)fr, (unsigned)big);
  return false;
}
// Fetch URL body into sink (PSRAM). Returns HTTP code (negative = transport; -1002 = not enough memory for TLS).
// 3.6.86: HTTPS was dying "SSL - Memory allocation failed" on every fetch
// (Wayne log: free 69KB, largest block 26KB; TLS wants 16+16KB buffers +
// cert workspace). Radio Browser answers plain http - use it, no TLS at
// all. For https-only hosts (GitHub, NOAA) release the 16KB heap reserve
// first and retry once after a pause.
static int fetchOnce(const String& url, BigBodySink& sink, int timeoutMs, bool follow) {
  HTTPClient http; http.setTimeout(timeoutMs);
  http.setUserAgent("TheShelf/1.22 (personal board; AC9HP)");
  http.setFollowRedirects(follow ? HTTPC_STRICT_FOLLOW_REDIRECTS : HTTPC_DISABLE_FOLLOW_REDIRECTS);
  bool https = url.startsWith("https://");
  if (https && !tlsRoom(url)) return -1002;
  WiFiClientSecure tls; WiFiClient plain;
  if (https) { tls.setInsecure(); tls.setHandshakeTimeout(10); }   // TLS memory is PSRAM now: keep the reserve
  if (!http.begin(https ? (WiFiClient&)tls : plain, url)) return -1000;
  int code = http.GET();
  if (code == 200) {
    int wrote = http.writeToStream(&sink);   // decodes chunked encoding
    Serial.printf("[fetch] %s -> 200, %d written, %u bytes%s\n", url.c_str(), wrote,
                  (unsigned)sink.len, sink.oom ? " OOM/cap" : "");
    if (sink.oom) code = -1001;
  } else {
    char eb[64] = ""; if (https) tls.lastError(eb, sizeof eb);
    Serial.printf("[fetch] %s -> %d tls:%s heap %u internal %u largest %u\n", url.c_str(), code, eb,
                  (unsigned)ESP.getFreeHeap(), (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
  }
  http.end();
  return code;
}
static int fetchToPsram(const String& url, BigBodySink& sink, int timeoutMs = 20000) {
  if (url.startsWith("https://") && url.indexOf("api.radio-browser.info") > 0) {
    int code = fetchOnce("http://" + url.substring(8), sink, timeoutMs, false);
    if (code == 200) return code;
    sink.len = 0; if (sink.buf) sink.buf[0] = 0; sink.oom = false;
  }
  int code = fetchOnce(url, sink, timeoutMs, true);
  if (code == -1) {   // transport/TLS failure: pause, retry once
    delay(600);
    sink.len = 0; if (sink.buf) sink.buf[0] = 0; sink.oom = false;
    Serial.printf("[fetch] retrying %s\n", url.c_str());
    code = fetchOnce(url, sink, timeoutMs, true);
  }
  return code;
}
template <typename T> struct PsAlloc {
  using value_type = T;
  PsAlloc() = default; template <typename U> PsAlloc(const PsAlloc<U>&) {}
  T* allocate(size_t n) { T* p = (T*)heap_caps_malloc(n * sizeof(T), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) throw std::bad_alloc(); return p; }
  void deallocate(T* p, size_t) { heap_caps_free(p); }
  bool operator==(const PsAlloc&) const { return true; }
  bool operator!=(const PsAlloc&) const { return false; }
};
using StationVec = std::vector<RadioStation, PsAlloc<RadioStation>>;
static void setStation(RadioStation& r, const String& name, const String& url, const String& info) {
  String n = name; n.trim(); String u = url; u.trim();
  strlcpy(r.name, n.c_str(), sizeof r.name);
  strlcpy(r.url, u.c_str(), sizeof r.url);
  strlcpy(r.info, info.c_str(), sizeof r.info);
}
static bool getJson(const String& url, JsonDocument& doc, JsonDocument* filter = nullptr,
                    int* codeOut = nullptr, size_t* bytesOut = nullptr) {
  BigBodySink sink;
  int code = fetchToPsram(url, sink, 20000);
  if (codeOut) *codeOut = code;
  if (bytesOut) *bytesOut = sink.len;
  if (code != 200 || !sink.len) return false;
  DeserializationError e = filter ? deserializeJson(doc, sink.buf, sink.len, DeserializationOption::Filter(*filter))
                                  : deserializeJson(doc, sink.buf, sink.len);
  if (e) Serial.printf("[ham] bad JSON %s (%s, %u bytes)\n", url.c_str(), e.c_str(), (unsigned)sink.len);
  return !e;
}
static String field(JsonVariantConst o, std::initializer_list<const char*> keys) {
  for (const char* k : keys) {
    JsonVariantConst v = o[k];
    if (!v.isNull()) return v.as<String>();
  }
  return "";
}

// ---- Ham Clock / propagation: NOAA SWPC F10.7 + Kp, band outlook estimate
static void fetchClock() {
  std::vector<String> L;
  double sfi = -1, kp = -1;
  int codeF = 0, codeK = 0; size_t bytesF = 0, bytesK = 0;
  Serial.printf("[ham] clock fetch: internal free %u largest %u\n",
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
  {
    JsonDocument f; f[0]["flux"] = true;
    JsonDocument j(&psAlloc);
    if (getJson("https://services.swpc.noaa.gov/json/f107_cm_flux.json", j, &f, &codeF, &bytesF) && j.size())
      sfi = j[j.size() - 1]["flux"] | -1.0;
  }
  {
    // 3-hourly Kp product is 4.3 KB vs 28 KB for the 1-minute file (3.6.72):
    // less TLS/parse work while the radio streams. Field is "Kp".
    JsonDocument f; f[0]["Kp"] = true;
    JsonDocument j(&psAlloc);
    if (getJson("https://services.swpc.noaa.gov/products/noaa-planetary-k-index.json", j, &f, &codeK, &bytesK) && j.size()) {
      kp = j[j.size() - 1]["Kp"] | -1.0;
    }
  }
  char b[128];
  if (sfi > 0) { snprintf(b, sizeof b, "Solar flux (F10.7): %.0f sfu", sfi); L.push_back(b); }
  if (kp >= 0) {
    const char* g = kp < 4 ? "quiet" : kp < 5 ? "unsettled" : kp < 6 ? "G1 storm" : kp < 7 ? "G2 storm" : "major storm";
    snprintf(b, sizeof b, "Planetary K index: %.1f (%s)", kp, g); L.push_back(b);
  }
  if (L.empty()) {
    // Keep last-good outlook/lines (3.6.71): a failed refresh must not blank
    // a working Ham Clock card. Only publish the error if we have nothing.
    bool have; { std::lock_guard<std::mutex> lk(s_mx); have = !s_outlook.empty(); }
    String why = "fetch failed (flux HTTP " + String(codeF) + "/" + String((unsigned)bytesF) +
                 "B, Kp HTTP " + String(codeK) + "/" + String((unsigned)bytesK) + "B)";
    Serial.printf("[ham] clock %s\n", why.c_str());
    if (!have) publish(HAM_CLOCK, {"Could not reach NOAA SWPC.", "Check Wi-Fi and try Refresh."}, why);
    else { std::lock_guard<std::mutex> lk(s_mx); s_status[HAM_CLOCK] = why + " - showing last good"; s_ver[HAM_CLOCK]++; }
    s_at[HAM_CLOCK] = 0;   // failed != fresh: card retries in ~10 s, not 60
    return;
  }
  // Rough HF outlook from SFI/Kp (rule of thumb, labelled as estimate).
  // level drives the green/yellow/red tiles in the touch UI.
  auto cond = [&](double needSfi, int& level) -> const char* {
    if (kp >= 6) { level = 0; return "Poor (storm)"; }
    if (sfi >= needSfi + 40 && kp < 3) { level = 3; return "Excellent"; }
    if (sfi >= needSfi && kp < 4) { level = 2; return "Good"; }
    if (sfi >= needSfi - 30 && kp < 5) { level = 1; return "Fair"; }
    level = 0; return "Poor";
  };
  L.push_back("");
  L.push_back("Band outlook (estimate, daytime):");
  struct { const char* band; double need; } bands[] = {
    {"80m", 60}, {"40m", 70}, {"30m", 80}, {"20m", 90}, {"17m", 110},
    {"15m", 130}, {"12m", 150}, {"10m", 170}, {"6m", 220}};
  std::vector<HamBand> outlook;
  for (auto& bd : bands) {
    int level; const char* c = cond(bd.need, level);
    outlook.push_back({bd.band, c, level});
    snprintf(b, sizeof b, "  %-4s %s", bd.band, c); L.push_back(b);
  }
  { std::lock_guard<std::mutex> lk(s_mx); s_outlook = outlook; }
  L.push_back("");
  L.push_back("Source: NOAA Space Weather Prediction Center");
  Serial.printf("[ham] clock ok: SFI %.0f Kp %.1f\n", sfi, kp);
  publish(HAM_CLOCK, L, stamp());
}

// ---- DX spots: telnet DX cluster (if configured) with DXSummit fallback
String dxCfgHost() { Preferences p; String v; if (p.begin("dxcluster", true)) { v = p.getString("host", ""); p.end(); } return v; }
int dxCfgPort() { Preferences p; int v = 7300; if (p.begin("dxcluster", true)) { v = p.getInt("port", 7300); p.end(); } return v > 0 && v < 65536 ? v : 7300; }
String dxCfgCall() { Preferences p; String v = "AC9HP"; if (p.begin("dxcluster", true)) { v = p.getString("call", "AC9HP"); p.end(); } return v.length() ? v : String("AC9HP"); }
void dxCfgSetHost(const String& v) { Preferences p; if (p.begin("dxcluster", false)) { p.putString("host", v); p.end(); } }
void dxCfgSetPort(int v) { Preferences p; if (p.begin("dxcluster", false)) { p.putInt("port", v); p.end(); } }
void dxCfgSetCall(const String& v) { Preferences p; if (p.begin("dxcluster", false)) { p.putString("call", v); p.end(); } }

// "DX de W1AW:     14025.0  DL1ABC      CW up 1                1234Z"
static bool parseDxLine(const String& line, HamSpot& sp) {
  if (!line.startsWith("DX de ")) return false;
  int colon = line.indexOf(':', 6);
  if (colon < 0) return false;
  sp.de = line.substring(6, colon); sp.de.trim();
  String rest = line.substring(colon + 1); rest.trim();
  int sp1 = rest.indexOf(' ');
  if (sp1 < 0) return false;
  sp.freq = rest.substring(0, sp1);
  rest = rest.substring(sp1); rest.trim();
  int sp2 = rest.indexOf(' ');
  sp.dx = sp2 < 0 ? rest : rest.substring(0, sp2);
  sp.info = sp2 < 0 ? "" : rest.substring(sp2);
  sp.info.trim();
  // strip the trailing HHMMZ time token
  int last = sp.info.lastIndexOf(' ');
  String tail = last < 0 ? sp.info : sp.info.substring(last + 1);
  if (tail.length() == 5 && tail[4] == 'Z' && isdigit((uint8_t)tail[0]))
    sp.info = last < 0 ? "" : sp.info.substring(0, last);
  sp.info.trim();
  return sp.dx.length() && sp.freq.length();
}

static WiFiClient s_dxClient;          // kept open between fetches (auto-refresh)
static bool s_dxLoggedIn = false;
static String s_dxPartial;
// Read whatever the node has sent for up to waitMs; returns spots added.
// Stops early once minSpots have arrived and the stream goes quiet.
static int dxRead(uint32_t waitMs, int minSpots) {
  int added = 0;
  uint32_t t0 = millis(), lastData = millis();
  while (millis() - t0 < waitMs && s_dxClient.connected()) {
    bool any = false;
    while (s_dxClient.available()) {
      any = true; lastData = millis();
      char ch = (char)s_dxClient.read();
      if (ch == '\n') {
        String line = s_dxPartial; s_dxPartial = ""; line.trim();
        HamSpot sp;
        if (parseDxLine(line, sp)) {
          std::lock_guard<std::mutex> lk(s_mx);
          s_spots.insert(s_spots.begin(), sp);
          if (s_spots.size() > 18) s_spots.resize(18);
          added++;
        }
      } else if (ch != '\r' && s_dxPartial.length() < 300) s_dxPartial += ch;
    }
    if (added >= minSpots && millis() - lastData > 1200) break;
    if (!any) delay(40);
  }
  return added;
}
// Connect + log in + ask for recent spots. False = use the fallback.
static bool dxTelnetFetch() {
  String host = dxCfgHost();
  if (!host.length()) return false;
  if (!s_dxClient.connected()) {
    s_dxLoggedIn = false; s_dxPartial = "";
    Serial.printf("[ham] DX cluster telnet %s:%d as %s\n", host.c_str(), dxCfgPort(), dxCfgCall().c_str());
    if (!s_dxClient.connect(host.c_str(), dxCfgPort(), 8000)) {
      Serial.println("[ham] DX cluster connect failed");
      return false;
    }
    // Wait for a login prompt (or just send the callsign after a pause).
    uint32_t t0 = millis(); String seen;
    while (millis() - t0 < 4000 && s_dxClient.connected()) {
      while (s_dxClient.available()) { char ch = (char)s_dxClient.read(); if (seen.length() < 600) seen += ch; }
      String low = seen; low.toLowerCase();
      if (low.indexOf("login") >= 0 || low.indexOf("callsign") >= 0 || low.indexOf("enter your call") >= 0) break;
      if (millis() - t0 > 1500 && seen.length()) break;
      delay(40);
    }
    s_dxClient.print(dxCfgCall() + "\r\n");
    delay(600);
    s_dxClient.print("sh/dx 20\r\n");   // recent spots (DXSpider / AR-Cluster)
    s_dxLoggedIn = true;
  }
  int added = dxRead(12000, 10);
  std::lock_guard<std::mutex> lk(s_mx);
  Serial.printf("[ham] DX cluster: +%d spots, %u shown\n", added, (unsigned)s_spots.size());
  return !s_spots.empty();
}

static void fetchDx() {
  String host = dxCfgHost();
  if (host.length() && dxTelnetFetch()) {
    std::vector<String> L;
    { std::lock_guard<std::mutex> lk(s_mx);
      for (auto& sp : s_spots) L.push_back(sp.dx + " " + sp.freq + " de " + sp.de + " " + sp.info); }
    publish(HAM_DX, L, stamp() + " via " + host);
    return;
  }
  JsonDocument j(&psAlloc);
  if (!getJson("https://www.dxsummit.fi/api/v1/spots?limit=40", j) || !j.is<JsonArray>()) {
    publish(HAM_DX, {"Could not reach DXSummit.", "Check Wi-Fi and try Refresh."}, "fetch failed");
    return;
  }
  std::vector<String> L;
  std::vector<HamSpot> spots;
  char b[160];
  for (JsonVariantConst s : j.as<JsonArrayConst>()) {
    HamSpot sp;
    sp.dx = field(s, {"dx_call", "dxCall", "dx", "callsign"});
    sp.de = field(s, {"de_call", "deCall", "spotter"});
    sp.freq = field(s, {"frequency", "freq"});
    sp.info = field(s, {"info", "comment", "comments"});
    if (sp.dx.isEmpty()) continue;
    spots.push_back(sp);
    snprintf(b, sizeof b, "%-12s %9s  de %-10s %s", sp.dx.c_str(), sp.freq.c_str(), sp.de.c_str(), sp.info.c_str());
    L.push_back(b);
    if (L.size() >= 18) break;
  }
  { std::lock_guard<std::mutex> lk(s_mx); s_spots = spots; }
  if (L.empty()) L.push_back("No spots returned.");
  L.push_back("");
  L.push_back("Source: DXSummit (dxsummit.fi)");
  publish(HAM_DX, L, host.length() ? stamp() + " (telnet failed, DXSummit)" : stamp());
}

// ---- POTA + SOTA activators (structured rows for the table screen)
// SOTA: the old api2.sota.org.uk/api/spots/-1/all endpoint now returns a
// single stub row with activatorCallsign/summitCode = "DEPRECATED" (that
// is what Wayne saw). The current SOTAwatch API is on api-db2 with an
// extra path segment: /api/spots/{count}/all/all, frequency as a JSON
// number in MHz, summitName (not summitDetails), and type NORMAL/QRT/TEST
// (null = normal). Verified live 2026-12-20.
static String fmtMhz(double mhz) {
  char b[24]; snprintf(b, sizeof b, "%.4f", mhz);
  String o = b;
  while (o.endsWith("0")) o.remove(o.length() - 1);
  if (o.endsWith(".")) o += "0";
  return o;
}
static void fetchPota() {
  std::vector<HamActivator> rows;
  {
    JsonDocument f; f[0]["activator"] = true; f[0]["reference"] = true; f[0]["frequency"] = true;
    f[0]["mode"] = true; f[0]["locationDesc"] = true; f[0]["name"] = true; f[0]["comments"] = true;
    JsonDocument j(&psAlloc);
    if (getJson("https://api.pota.app/spot/activator", j, &f) && j.is<JsonArray>()) {
      for (JsonVariantConst s : j.as<JsonArrayConst>()) {
        String call = field(s, {"activator"});
        if (!call.length() || call == "DEPRECATED") continue;
        double fr = field(s, {"frequency"}).toDouble();   // POTA: kHz string
        if (fr > 1000) fr /= 1000.0;                      // -> MHz
        String info = field(s, {"locationDesc", "name"});
        rows.push_back({"POTA", call, field(s, {"reference"}),
                        fr > 0 ? fmtMhz(fr) : String(""), field(s, {"mode"}), info});
        if (rows.size() >= 24) break;
      }
    }
  }
  {
    JsonDocument f; f[0]["activatorCallsign"] = true; f[0]["summitCode"] = true; f[0]["frequency"] = true;
    f[0]["mode"] = true; f[0]["summitName"] = true; f[0]["type"] = true; f[0]["comments"] = true;
    JsonDocument j(&psAlloc);
    if (getJson("https://api-db2.sota.org.uk/api/spots/40/all/all", j, &f) && j.is<JsonArray>()) {
      int added = 0;
      for (JsonVariantConst s : j.as<JsonArrayConst>()) {
        String call = field(s, {"activatorCallsign"});
        String type = field(s, {"type"});
        if (!call.length() || call == "DEPRECATED") continue;
        if (type == "QRT" || type == "TEST") continue;
        double fr = s["frequency"].is<double>() ? s["frequency"].as<double>()
                                                : field(s, {"frequency"}).toDouble();
        HamActivator a{"SOTA", call, field(s, {"summitCode"}),
                       fr > 0 ? fmtMhz(fr) : String(""), field(s, {"mode"}),
                       field(s, {"summitName"})};
        bool dup = false;   // RBN/self spots repeat the same activator+freq
        for (auto& r : rows) if (r.prog == "SOTA" && r.call == a.call && r.ref == a.ref && r.freq == a.freq) dup = true;
        if (dup) continue;
        rows.push_back(a);
        if (++added >= 16) break;
      }
    }
  }
  { std::lock_guard<std::mutex> lk(s_mx); s_activators = rows; }
  std::vector<String> L;
  if (rows.empty()) {
    publish(HAM_POTA, {"No POTA/SOTA activators right now, or the feeds",
                       "could not be reached. Check Wi-Fi and try Refresh."}, "no activators");
    return;
  }
  for (auto& a : rows) L.push_back(a.prog + " " + a.call + " " + a.ref + " " + a.freq + " " + a.mode + " " + a.info);
  publish(HAM_POTA, L, stamp());
}

// ---- APRS: read-only APRS-IS feed filtered near the weather location.
// APRS-IS sends no backlog: a station only appears when it next beacons, so
// the old 14 s / 80 km listen usually heard nothing. Now: 150 km radius,
// a 30 s first listen, stations published as they arrive, the connection
// kept open between fetches, and auto-refresh while the screen is open
// (touch UI), so the list/map keep filling in.
static std::vector<AprsStation> s_aprs;        // newest first, deduped by call
static float s_aprsLat = 0, s_aprsLon = 0;     // filter centre of the live connection
static WiFiClient s_aprsClient;
static String s_aprsPartial;
// Map tiles (zoom 9, 4x2 around the centre), SD-cached in /Maps
static uint8_t* s_mapPng[8] = {0};
static size_t s_mapLen[8] = {0};
static int s_mapTx[8] = {0}, s_mapTy[8] = {0};
static double s_mapOriginX = 0, s_mapOriginY = 0;   // viewport origin, world px at zoom 9
static bool s_mapReady = false;
static const int APRS_MAP_Z = 9, APRS_MAP_W = 976, APRS_MAP_H = 408;   // y 80..488 on screen

static double mercX(double lon, int z) { return (lon + 180.0) / 360.0 * (256 << z); }
static double mercY(double lat, int z) {
  double r = lat * M_PI / 180.0;
  return (1.0 - log(tan(r) + 1.0 / cos(r)) / M_PI) / 2.0 * (256 << z);
}
// PSRAM sink for HTTPClient::writeToStream, which (unlike reading the raw
// stream) de-chunks Transfer-Encoding: chunked bodies. Reading
// getStreamPtr() directly -- the old code -- either failed the
// Content-Length check or stored chunk framing as if it were PNG data,
// leaving a blank basemap with only the station dots drawn.
struct PsramSink : Stream {
  uint8_t* b = nullptr; size_t len = 0, cap = 0; bool oom = false;
  size_t write(uint8_t c) override { return write(&c, 1); }
  size_t write(const uint8_t* data, size_t n) override {
    if (len + n > 512 * 1024) { oom = true; return 0; }
    if (len + n > cap) {
      size_t ncap = cap ? cap : 65536;
      while (ncap < len + n) ncap *= 2;
      uint8_t* nb = (uint8_t*)heap_caps_realloc(b, ncap, MALLOC_CAP_SPIRAM);
      if (!nb) { oom = true; return 0; }
      b = nb; cap = ncap;
    }
    memcpy(b + len, data, n); len += n; return n;
  }
  int available() override { return 0; }
  int read() override { return -1; }
  int peek() override { return -1; }
};
static bool downloadPng(const String& url, uint8_t** out, size_t* outLen) {
  HTTPClient http; http.setTimeout(12000);
  // OSM tile policy: identify the app; personal, occasional, SD-cached.
  http.setUserAgent("TheShelf/1.22 (personal ESP32-P4 board; AC9HP)");
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  if (!tlsRoom(url)) return false;
  WiFiClientSecure tls; tls.setInsecure(); tls.setHandshakeTimeout(10);
  if (!http.begin(tls, url)) { Serial.printf("[map] begin failed %s\n", url.c_str()); return false; }
  int code = http.GET();
  int total = http.getSize();   // -1 when the CDN answers chunked
  if (code != 200) {
    Serial.printf("[map] %s -> HTTP %d (size %d)\n", url.c_str(), code, total);
    http.end(); return false;
  }
  PsramSink sink;
  int wrote = http.writeToStream(&sink);
  http.end();
  bool ok = !sink.oom && wrote > 100 && sink.len == (size_t)wrote &&
            !memcmp(sink.b, "\x89PNG\r\n\x1a\n", 8) && !memcmp(sink.b + 12, "IHDR", 4);
  Serial.printf("[map] %s -> %d, %u bytes%s\n", url.c_str(), code, (unsigned)sink.len, ok ? "" : " BAD");
  if (!ok) { free(sink.b); return false; }
  *out = sink.b; *outLen = sink.len; return true;
}
// Load a 4x2 tile set covering the viewport origin (world px at zoom z),
// SD-cached in /Maps/osm_<z>_<x>_<y>.png (downloaded on a miss). The
// osm_ prefix also abandons any poisoned base_ tiles cached by the old
// chunked-download bug.
static int loadTiles(int z, double ox, double oy, uint8_t** png, size_t* len, int* txs, int* tys) {
  int tx0 = (int)floor(ox / 256), ty0 = (int)floor(oy / 256);
  int got = 0;
  for (int i = 0; i < 8; i++) {
    int tx = tx0 + i % 4, ty = ty0 + i / 4;
    if (png[i] && txs[i] == tx && tys[i] == ty) { got++; continue; }
    if (png[i]) { free(png[i]); png[i] = nullptr; len[i] = 0; }
    txs[i] = tx; tys[i] = ty;
    char cachePath[64];
    snprintf(cachePath, sizeof cachePath, "/Maps/osm_%d_%d_%d.png", z, tx, ty);
    uint8_t* b = nullptr; size_t n = 0;
    if (store && store->exists(cachePath)) {
      File cf = store->open(cachePath, FILE_READ);
      if (cf) {
        size_t sz = cf.size();
        if (sz > 100 && sz < 512 * 1024) {   // ocean/light tiles can be <1 KB
          b = (uint8_t*)heap_caps_malloc(sz, MALLOC_CAP_SPIRAM);
          if (b && cf.read(b, sz) == sz && !memcmp(b, "\x89PNG\r\n\x1a\n", 8) && !memcmp(b + 12, "IHDR", 4)) n = sz;
          else { free(b); b = nullptr; }
        }
        cf.close();
      }
      if (!b) store->remove(cachePath);   // bad cache
    }
    if (!b) {
      char url[160];
      // OpenStreetMap standard tiles first (keyless; CARTO now wants an
      // API key and watermarks keyless tiles), CARTO as fallback.
      snprintf(url, sizeof url, "https://tile.openstreetmap.org/%d/%d/%d.png", z, tx, ty);
      if (!tlsRoom(url)) break;                      // not enough memory now: the next fetch tries again
      bool dl = downloadPng(url, &b, &n);
      if (!dl) {
        snprintf(url, sizeof url, "https://basemaps.cartocdn.com/rastertiles/light_all/%d/%d/%d.png", z, tx, ty);
        dl = downloadPng(url, &b, &n);
      }
      if (dl && store) {
        mkdirs("/Maps");
        File cf = store->open(cachePath, FILE_WRITE);
        if (cf) { size_t w = cf.write(b, n); cf.close(); if (w != n) store->remove(cachePath); }
      }
    }
    if (b) { png[i] = b; len[i] = n; got++; }
  }
  return got;
}
static void aprsLoadMap(float lat, float lon) {
  s_aprsLat = lat; s_aprsLon = lon;
  double cx = mercX(lon, APRS_MAP_Z), cy = mercY(lat, APRS_MAP_Z);
  double ox = cx - APRS_MAP_W / 2, oy = cy - APRS_MAP_H / 2;
  if (s_mapReady && fabs(ox - s_mapOriginX) < 1 && fabs(oy - s_mapOriginY) < 1) return;
  s_mapOriginX = ox; s_mapOriginY = oy;
  int got = loadTiles(APRS_MAP_Z, ox, oy, s_mapPng, s_mapLen, s_mapTx, s_mapTy);
  s_mapReady = got == 8;                          // partial: the next fetch loads the missing tiles
  Serial.printf("[aprs] map tiles %d/8 (zoom %d, SD cache /Maps)\n", got, APRS_MAP_Z);
}
// Uncompressed position at info[at]: DDMM.mmN<tbl>DDDMM.mmW<sym>comment
static bool parseAprsPos(const String& info, int at, float& lat, float& lon, String& comment) {
  if ((int)info.length() < at + 19) return false;
  String la = info.substring(at, at + 8), lo = info.substring(at + 9, at + 18);
  if (!isdigit((uint8_t)la[0]) || !isdigit((uint8_t)lo[0])) {
    // Compressed position: <tbl>YYYYXXXX<sym>... base-91
    if ((int)info.length() < at + 13) return false;
    auto b91 = [&](int p) {
      long v = 0;
      for (int i = 0; i < 4; i++) { char c = info[p + i]; if (c < 33 || c > 124) return -1L; v = v * 91 + (c - 33); }
      return v;
    };
    long y = b91(at + 1), x = b91(at + 5);
    if (x < 0 || y < 0) return false;
    lat = 90.0f - (float)(y / 380926.0);
    lon = -180.0f + (float)(x / 190463.0);
    comment = info.substring(at + 13);
    return lat >= -90 && lat <= 90 && lon >= -180 && lon <= 180;
  }
  lat = la.substring(0, 2).toFloat() + la.substring(2, 7).toFloat() / 60.0f;
  if (la[7] == 'S') lat = -lat; else if (la[7] != 'N') return false;
  lon = lo.substring(0, 3).toFloat() + lo.substring(3, 8).toFloat() / 60.0f;
  if (lo[8] == 'W') lon = -lon; else if (lo[8] != 'E') return false;
  comment = info.substring(at + 19);
  return true;
}
static void aprsPublish(float lat, float lon, const String& status) {
  std::vector<String> L;
  { std::lock_guard<std::mutex> lk(s_mx);
    for (auto& a : s_aprs) {
      char b[180];
      snprintf(b, sizeof b, "%-12s %6.1f km %3d deg  %s", a.call.c_str(), a.distKm, a.bearing, a.comment.c_str());
      L.push_back(b);
    } }
  if (L.empty()) L.push_back("Listening on APRS-IS - stations appear as they beacon...");
  char b[128];
  snprintf(b, sizeof b, "APRS-IS within 150 km of %.2f, %.2f (read-only)", lat, lon);
  L.push_back(""); L.push_back(b);
  publish(HAM_APRS, L, status);
}
static void fetchAprs() {
  float lat, lon;
  bool haveLoc = wxLocation(lat, lon);
  if (!haveLoc) { lat = 39.77f; lon = -86.16f; }   // Indianapolis fallback, like radar
  // (before aprsLoadMap, which moves s_aprsLat/Lon to the new map centre and hid the move)
  if (s_aprsClient.connected() && (fabs(lat - s_aprsLat) > 0.5f || fabs(lon - s_aprsLon) > 0.5f)) {
    s_aprsClient.stop();   // filter centre moved: reconnect with the new filter
    Serial.printf("[aprs] location moved to %.2f, %.2f: reconnecting\n", lat, lon);
  }
  stage(HAM_APRS, "downloading map tiles");
  aprsLoadMap(lat, lon);
  if (!s_aprsClient.connected()) {
    s_aprsPartial = "";
    stage(HAM_APRS, "connecting to APRS-IS");
    if (!s_aprsClient.connect("rotate.aprs2.net", 14580, 10000)) {
      publish(HAM_APRS, {"Could not connect to APRS-IS.", "Check Wi-Fi and try Refresh."}, "connect failed");
      return;
    }
    char login[192];
    snprintf(login, sizeof login, "user %s pass -1 vers TheShelf 1.22 filter r/%.2f/%.2f/150\r\n",
             dxCfgCall().c_str(), lat, lon);
    s_aprsClient.print(login);
    s_aprsLat = lat; s_aprsLon = lon;
    Serial.printf("[aprs] connected, filter r/%.2f/%.2f/150%s\n", lat, lon, haveLoc ? "" : " (fallback location)");
  }
  stage(HAM_APRS, "listening");
  aprsPublish(lat, lon, "listening...");
  int raw = 0, added = 0;
  uint32_t until = millis() + 30000, lastPub = millis();
  while ((int32_t)(millis() - until) < 0 && s_aprsClient.connected()) {
    bool any = false;
    while (s_aprsClient.available()) {
      any = true;
      char ch = (char)s_aprsClient.read();
      if (ch == '\n') {
        String line = s_aprsPartial; s_aprsPartial = ""; line.trim();
        int gt = line.indexOf('>');
        int colon = gt > 0 ? line.indexOf(':', gt) : -1;
        if (gt > 0 && colon > 0 && !line.startsWith("#")) {
          raw++;
          String call = line.substring(0, gt);
          String info = line.substring(colon + 1);
          float la, lo; String comment;
          int at = -1;
          if (info.length() && (info[0] == '!' || info[0] == '=')) at = 1;
          else if (info.length() > 8 && (info[0] == '/' || info[0] == '@')) at = 8;      // timestamped
          else if (info.length() > 18 && info[0] == ';') { call = info.substring(1, 10); call.trim(); at = 18; }  // object
          else if (info.length() && info[0] == ')') {                                    // item
            int bang = info.indexOf('!'); int under = info.indexOf('_');
            int p = bang > 0 && (under < 0 || bang < under) ? bang : under;
            if (p > 1) { call = info.substring(1, p); at = p + 1; }
          }
          if (at >= 0 && parseAprsPos(info, at, la, lo, comment)) {
            call.trim();                             // object/item names pad with spaces: "W9TTN  B" = W9TTN-B
            for (int k = 0; k < (int)call.length(); k++)
              if (call[k] == ' ') { int e = k; while (e < (int)call.length() && call[e] == ' ') e++; call = call.substring(0, k) + "-" + call.substring(e); }
            comment.trim();
            if (comment.length() > 60) comment = comment.substring(0, 60);
            double dLat = (la - lat) * M_PI / 180.0, dLon = (lo - lon) * M_PI / 180.0;
            double a = sin(dLat / 2) * sin(dLat / 2) +
                       cos(lat * M_PI / 180.0) * cos(la * M_PI / 180.0) * sin(dLon / 2) * sin(dLon / 2);
            float dist = (float)(6371.0 * 2 * atan2(sqrt(a), sqrt(1 - a)));
            double y = sin(dLon) * cos(la * M_PI / 180.0);
            double x = cos(lat * M_PI / 180.0) * sin(la * M_PI / 180.0) -
                       sin(lat * M_PI / 180.0) * cos(la * M_PI / 180.0) * cos(dLon);
            int brg = (int)(atan2(y, x) * 180.0 / M_PI + 360.0) % 360;
            std::lock_guard<std::mutex> lk(s_mx);
            for (size_t i = 0; i < s_aprs.size(); i++)
              if (s_aprs[i].call == call) { s_aprs.erase(s_aprs.begin() + i); break; }
            s_aprs.insert(s_aprs.begin(), {call, la, lo, dist, brg, comment});
            if (s_aprs.size() > 32) s_aprs.resize(32);
            added++;
          }
        }
      } else if (ch != '\r' && s_aprsPartial.length() < 400) s_aprsPartial += ch;
    }
    if (added && millis() - lastPub > 2000) { lastPub = millis(); aprsPublish(lat, lon, "listening..."); }
    { std::lock_guard<std::mutex> lk(s_mx); if (s_aprs.size() >= 24 && added >= 8) break; }
    if (!any) delay(40);
  }
  Serial.printf("[aprs] %d packets, %d positions this listen\n", raw, added);
  aprsPublish(lat, lon, stamp() + (haveLoc ? "" : " (fallback location - set weather ZIP)"));
}

// ---- Satellite: ISS live position + common amateur satellite frequencies.
// Hardened (3.6.56, "Satellites crashed"): every JSON field is type-checked
// before use (the old code cast j["visibility"] straight to const char*),
// the ham task stack is bigger for TLS, and a failed fetch keeps the last
// known position instead of publishing garbage.
static IssPos s_iss = {false, 0, 0, 0, 0, ""};
static uint8_t* s_issPng[8] = {0};
static size_t s_issLen[8] = {0};
static int s_issTx[8] = {0}, s_issTy[8] = {0};
static bool s_issMapReady = false;
static const int ISS_MAP_Z = 2;
static const double ISS_ORIGIN_X = 24, ISS_ORIGIN_Y = 308;   // world 1024px, viewport 976x408
static void issLoadMap() {
  if (s_issMapReady) return;
  int got = loadTiles(ISS_MAP_Z, ISS_ORIGIN_X, ISS_ORIGIN_Y, s_issPng, s_issLen, s_issTx, s_issTy);
  s_issMapReady = got > 0;
  Serial.printf("[sat] ISS map tiles %d/8 (zoom %d, SD cache /Maps)\n", got, ISS_MAP_Z);
}
static void fetchSat() {
  issLoadMap();
  std::vector<String> L;
  JsonDocument j(&psAlloc);
  char b[160];
  bool ok = false;
  if (getJson("https://api.wheretheiss.at/v1/satellites/25544", j) && j.is<JsonObject>()) {
    JsonVariantConst la = j["latitude"], lo = j["longitude"];
    if (la.is<double>() && lo.is<double>()) {
      IssPos p;
      p.valid = true;
      p.lat = (float)la.as<double>(); p.lon = (float)lo.as<double>();
      p.altKm = j["altitude"].is<double>() ? (float)j["altitude"].as<double>() : 0;
      p.velKmh = j["velocity"].is<double>() ? (float)j["velocity"].as<double>() : 0;
      p.visibility = j["visibility"].is<const char*>() ? String(j["visibility"].as<const char*>()) : String("?");
      if (p.lat >= -90 && p.lat <= 90 && p.lon >= -180 && p.lon <= 180) {
        std::lock_guard<std::mutex> lk(s_mx);
        s_iss = p;
        ok = true;
      }
    }
  }
  IssPos iss;
  { std::lock_guard<std::mutex> lk(s_mx); iss = s_iss; }
  if (iss.valid) {
    snprintf(b, sizeof b, "ISS: lat %.2f  lon %.2f%s", iss.lat, iss.lon, ok ? "" : "  (last known)");
    L.push_back(b);
    snprintf(b, sizeof b, "     alt %.0f km  velocity %.0f km/h", iss.altKm, iss.velKmh);
    L.push_back(b);
    snprintf(b, sizeof b, "     visibility: %s", iss.visibility.c_str());
    L.push_back(b);
  } else L.push_back("ISS position unavailable (fetch failed).");
  L.push_back("");
  L.push_back("Amateur satellites (downlink / uplink):");
  const char* sats[] = {
    "  ISS APRS digi   145.825 / 145.825",
    "  ISS voice       145.800 / 145.990 (67 Hz)",
    "  SO-50           436.795 / 145.850 (67 Hz)",
    "  AO-91           145.960 / 435.250 (67 Hz)",
    "  AO-92           145.880 / 435.350 (67 Hz)",
    "  AO-73 (FUNcube) 145.935 / 435.150 SSB/CW",
    "  RS-44           435.640 / 145.965 SSB/CW",
    "  IO-117 (GreenCube) 435.310 packet",
  };
  for (auto t : sats) L.push_back(t);
  L.push_back("");
  L.push_back("Tap Map for the ISS position on the world map.");
  L.push_back("Pass prediction needs TLE tracking - use your phone app for AOS/LOS.");
  publish(HAM_SAT, L, ok ? stamp() : "fetch failed");
}

static void hamTaskRun(void* arg) {
  int kind = (int)(intptr_t)arg;
  s_stage[kind] = "fetching"; s_stuckLogged[kind] = false; s_startAt[kind] = millis() | 1;
  switch (kind) {
    case HAM_CLOCK: fetchClock(); break;
    case HAM_DX: fetchDx(); break;
    case HAM_POTA: fetchPota(); break;
    case HAM_APRS: fetchAprs(); break;
    case HAM_SAT: fetchSat(); break;
  }
  uint32_t took = millis() - s_startAt[kind];
  if (s_stuckLogged[kind]) Serial.printf("[ham] kind %d fetch finished after %u s\n", kind, (unsigned)(took / 1000));
  s_startAt[kind] = 0; s_stage[kind] = nullptr;
  s_busy[kind] = false;
}
// Task entry: hamTaskRun's locals are destroyed before the task deletes itself (deleting inside leaked them).
static void hamTask(void* arg) { hamTaskRun(arg); vTaskDelete(nullptr); }
void hamStart(int kind, bool force) {
  if (kind < 0 || kind >= HAM_KINDS || !staOK) return;
  if (!force && s_at[kind] && millis() - s_at[kind] < 60000) return;   // fresh enough
  // Atomic claim (3.6.71): hamStart is called from the screen task (Ham Clock
  // home card draw), the touch UI and refresh timers on different cores; the
  // old check-then-set let two fetch tasks for one kind run at once while
  // Wayne paged home cards rapidly (duplicate TLS/JSON, heap pressure).
  bool expected = false;
  if (!__atomic_compare_exchange_n(&s_busy[kind], &expected, true, false,
                                   __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
    uint32_t t0 = s_startAt[kind];                  // still running: say so once if it's overdue
    if (t0 && millis() - t0 > HAM_STUCK_MS && !s_stuckLogged[kind]) {
      s_stuckLogged[kind] = true; s_ver[kind]++;      // redraw: the screen shows the stuck note
      const char* st = s_stage[kind];
      Serial.printf("[ham] kind %d fetch STUCK %u s while %s (internal free %u largest %u)\n", kind,
                    (unsigned)((millis() - t0) / 1000), st ? st : "?",
                    (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                    (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    }
    return;
  }
  if (xTaskCreatePinnedToCore(hamTask, "ham", 16384, (void*)(intptr_t)kind, 1, nullptr, 1) != pdPASS) {
    s_busy[kind] = false;
    Serial.printf("[ham] kind %d task create FAILED (internal free %u largest %u)\n", kind,
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    std::lock_guard<std::mutex> lk(s_mx);
    s_status[kind] = "fetch couldn't start (low memory) - retrying"; s_ver[kind]++;
  }
}
bool hamBusy(int kind) { return kind >= 0 && kind < HAM_KINDS && s_busy[kind]; }
String hamStuckNote(int kind) {
  if (kind < 0 || kind >= HAM_KINDS || !s_busy[kind]) return String();
  uint32_t t0 = s_startAt[kind];
  if (!t0 || millis() - t0 < HAM_STUCK_MS) return String();
  const char* st = s_stage[kind];
  char b[140];
  snprintf(b, sizeof b, "Still %s after %u s - restart the board if it stays like this.",
           st ? st : "working", (unsigned)((millis() - t0) / 1000));
  return b;
}
uint32_t hamVersion(int kind) { return kind >= 0 && kind < HAM_KINDS ? s_ver[kind] : 0; }
std::vector<String> hamLines(int kind) {
  std::lock_guard<std::mutex> lk(s_mx);
  return (kind >= 0 && kind < HAM_KINDS) ? s_lines[kind] : std::vector<String>();
}
String hamStatus(int kind) {
  std::lock_guard<std::mutex> lk(s_mx);
  return (kind >= 0 && kind < HAM_KINDS) ? s_status[kind] : String();
}
std::vector<HamBand> hamBandOutlook() { std::lock_guard<std::mutex> lk(s_mx); return s_outlook; }
std::vector<HamSpot> hamDxSpots() { std::lock_guard<std::mutex> lk(s_mx); return s_spots; }
std::vector<HamActivator> hamActivators() { std::lock_guard<std::mutex> lk(s_mx); return s_activators; }
std::vector<AprsStation> aprsStations() { std::lock_guard<std::mutex> lk(s_mx); return s_aprs; }
bool aprsMapInfo(int* zoom, double* ox, double* oy, float* clat, float* clon) {
  if (!s_mapReady) return false;
  *zoom = APRS_MAP_Z; *ox = s_mapOriginX; *oy = s_mapOriginY; *clat = s_aprsLat; *clon = s_aprsLon;
  return true;
}
bool aprsMapTile(int i, const uint8_t** buf, size_t* len, int* tx, int* ty) {
  if (i < 0 || i >= 8 || !s_mapPng[i]) return false;
  *buf = s_mapPng[i]; *len = s_mapLen[i]; *tx = s_mapTx[i]; *ty = s_mapTy[i];
  return true;
}
IssPos issPosition() { std::lock_guard<std::mutex> lk(s_mx); return s_iss; }
bool issMapInfo(int* zoom, double* ox, double* oy) {
  if (!s_issMapReady) return false;
  *zoom = ISS_MAP_Z; *ox = ISS_ORIGIN_X; *oy = ISS_ORIGIN_Y;
  return true;
}
bool issMapTile(int i, const uint8_t** buf, size_t* len, int* tx, int* ty) {
  if (i < 0 || i >= 8 || !s_issPng[i]) return false;
  *buf = s_issPng[i]; *len = s_issLen[i]; *tx = s_issTx[i]; *ty = s_issTy[i];
  return true;
}

// ---- Internet radio directory: Radio Browser (radio-browser.info, keyless).
// MP3 streams only (what the speaker decoder plays), most-clicked first,
// up to 300 stations per category/search. Mirror fallback de1 -> de2 -> nl1.
static StationVec s_radio;
static String s_radioStatus;
static volatile bool s_radioBusy = false;
static volatile uint32_t s_radioVer = 0;
static String s_radioQuery;   // "tag:news" / "name:bbc" / "" popular
static String urlEncode(const String& v) {
  String out;
  for (size_t i = 0; i < v.length(); i++) {
    char c = v[i];
    if (isalnum((uint8_t)c) || c == '-' || c == '_' || c == '.' || c == '~') out += c;
    else { char b[4]; snprintf(b, sizeof b, "%%%02X", (uint8_t)c); out += b; }
  }
  return out;
}
static StationVec s_channels;   // defined with channels file below
static void radioTaskRun(void* arg) {
  String q = s_radioQuery;
  Serial.printf("[radio] fetch %s: internal free %u largest %u\n", q.c_str(),
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
  String path = "/json/stations/search?limit=300&order=clickcount&reverse=true&hidebroken=true&codec=MP3&bitrateMin=24";
  if (q.startsWith("tag:")) path += "&tag=" + urlEncode(q.substring(4));
  else if (q.startsWith("name:")) path += "&name=" + urlEncode(q.substring(5));
  else if (q.startsWith("state:")) path += "&state=" + urlEncode(q.substring(6)) + "&state_exact=true&countrycode=US";
  const char* mirrors[] = {"de1.api.radio-browser.info", "de2.api.radio-browser.info", "nl1.api.radio-browser.info"};
  StationVec out;
  int lastCode = 0; size_t lastBytes = 0;
  for (auto host : mirrors) {
    JsonDocument f;
    f[0]["name"] = true; f[0]["url_resolved"] = true; f[0]["url"] = true;
    f[0]["bitrate"] = true; f[0]["country"] = true; f[0]["codec"] = true;
    JsonDocument j(&psAlloc);
    if (!getJson(String("https://") + host + path, j, &f, &lastCode, &lastBytes) || !j.is<JsonArray>()) continue;
    for (JsonVariantConst st : j.as<JsonArrayConst>()) {
      String nm = field(st, {"name"}), ur = field(st, {"url_resolved", "url"});
      nm.trim(); ur.trim();
      if (!nm.length() || !ur.startsWith("http") || ur.length() >= sizeof(RadioStation::url)) continue;
      bool dup = false;
      for (auto& e : out) if (nm == e.name && ur == e.url) { dup = true; break; }
      if (dup) continue;
      int br = st["bitrate"] | 0;
      String inf = field(st, {"country"});
      if (br > 0) inf += (inf.length() ? "  " : "") + String(br) + "k";
      RadioStation r; setStation(r, nm, ur, inf);
      out.push_back(r);
      if (out.size() >= 300) break;
    }
    if (!out.empty()) break;
  }
  bool localFallback = false;
  if (out.empty()) {
    // Offline/failed directory: serve the matching slice of the SD channels
    // file (info = category, e.g. "Indiana") instead of an empty screen.
    String want = q.startsWith("state:") ? q.substring(6)
                : q.startsWith("tag:") ? q.substring(4) : String();
    if (want.length()) {
      std::lock_guard<std::mutex> lk(s_mx);
      for (auto& r : s_channels)
        if (want.equalsIgnoreCase(r.info)) out.push_back(r);
      localFallback = !out.empty();
    }
  }
  {
    std::lock_guard<std::mutex> lk(s_mx);
    if (!out.empty()) s_radio = out;
    s_radioStatus = out.empty()
        ? "Radio Browser failed (HTTP " + String(lastCode) + ", " + String((unsigned)lastBytes) + "B)"
        : String((int)out.size()) + (localFallback ? " stations (SD channels)" : " stations (Radio Browser)");
    s_radioVer++;
  }
  Serial.printf("[radio] %s -> %u stations\n", q.c_str(), (unsigned)out.size());
  s_radioBusy = false;
}
// Task entry: radioTaskRun's locals are destroyed before the task deletes itself (deleting inside leaked them).
static void radioTask(void* arg) { radioTaskRun(arg); vTaskDelete(nullptr); }
static void radioStart(const String& q) {
  if (s_radioBusy || !staOK) return;
  s_radioQuery = q;
  s_radioBusy = true;
  if (xTaskCreatePinnedToCore(radioTask, "radio", 16384, nullptr, 1, nullptr, 1) != pdPASS)
    { s_radioBusy = false;
    Serial.printf("[radio] %s task create FAILED (internal free %u largest %u)\n", __func__,
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)); }
}
void radioFetchTag(const String& tag) { radioStart(tag.indexOf(':') > 0 ? tag : tag.length() ? "tag:" + tag : String("")); }
void radioFetchSearch(const String& name) { radioStart("name:" + name); }
bool radioBusy() { return s_radioBusy; }
uint32_t radioVersion() { return s_radioVer; }
int radioStationCount() { std::lock_guard<std::mutex> lk(s_mx); return (int)s_radio.size(); }
bool radioStationAt(int i, RadioStation& out) { std::lock_guard<std::mutex> lk(s_mx);
  if (i < 0 || i >= (int)s_radio.size()) return false; out = s_radio[i]; return true; }
int radioChannelCount() { std::lock_guard<std::mutex> lk(s_mx); return (int)s_channels.size(); }
bool radioChannelAt(int i, RadioStation& out) { std::lock_guard<std::mutex> lk(s_mx);
  if (i < 0 || i >= (int)s_channels.size()) return false; out = s_channels[i]; return true; }
String radioStatus() { std::lock_guard<std::mutex> lk(s_mx); return s_radioStatus; }

// ---- Common channels file: radio/channels.json in the GitHub repo,
// downloaded to SD /Radio/channels.json. Edit it on the card or in the repo
// (Update list button re-downloads). Format: [{"name","url","info"},...]
static bool parseChannelsText(const char* text, size_t len, StationVec& out) {
  JsonDocument f;
  f[0]["name"] = true; f[0]["url"] = true; f[0]["info"] = true;
  JsonDocument j(&psAlloc);
  if (deserializeJson(j, text, len, DeserializationOption::Filter(f)) || !j.is<JsonArray>()) return false;
  out.clear();
  for (JsonVariantConst st : j.as<JsonArrayConst>()) {
    String nm = field(st, {"name"}), ur = field(st, {"url"}), inf = field(st, {"info"});
    nm.trim(); ur.trim();
    if (!nm.length() || !ur.startsWith("http") || ur.length() >= sizeof(RadioStation::url)) continue;
    bool dup = false;
    for (auto& e : out) if (ur == e.url) { dup = true; break; }
    RadioStation r; setStation(r, nm, ur, inf);
    if (!dup) out.push_back(r);
    if (out.size() >= 1500) break;
  }
  return !out.empty();
}
static bool parseChannels(const char* text, size_t len) {
  StationVec out;
  if (!parseChannelsText(text, len, out)) return false;
  std::lock_guard<std::mutex> lk(s_mx);
  s_channels = out;
  s_radioStatus = String((int)out.size()) + " channels from SD /Radio/channels.json";
  s_radioVer++;
  return true;
}
void radioLoadChannels() {
  if (!store) return;
  FsGuard g;
  if (!store->exists("/Radio/channels.json")) return;
  File cf = store->open("/Radio/channels.json", FILE_READ);
  if (!cf) return;
  BigBodySink sink; uint8_t chunk[4096];
  while (cf.available()) { int n = cf.read(chunk, sizeof chunk); if (n <= 0) break; sink.write(chunk, n); }
  cf.close();
  if (parseChannels(sink.buf ? sink.buf : "", sink.len))
    Serial.printf("[radio] channels loaded from SD (%u bytes)\n", (unsigned)sink.len);
}
// Is this stream alive? Raw GET (Range) and check the status line only;
// never downloads the stream itself. 200/206 = active.
static bool probeStream(const String& url) {
  bool https = url.startsWith("https://");
  String rest = url.substring(https ? 8 : 7);
  int slash = rest.indexOf('/');
  String hostPort = slash < 0 ? rest : rest.substring(0, slash);
  String path = slash < 0 ? "/" : rest.substring(slash);
  int colon = hostPort.lastIndexOf(':');
  String host = colon > 0 ? hostPort.substring(0, colon) : hostPort;
  int port = colon > 0 ? hostPort.substring(colon + 1).toInt() : (https ? 443 : 80);
  if (!host.length() || port <= 0) return false;
  WiFiClient plain;
  WiFiClientSecure tls;
  WiFiClient* c = https ? (WiFiClient*)&tls : &plain;
  if (https) { tls.setInsecure(); tls.setHandshakeTimeout(8); }
  if (!c->connect(host.c_str(), port, 6000)) return false;
  c->printf("GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: TheShelf/1.22 (personal board; AC9HP)\r\nRange: bytes=0-1023\r\nIcy-MetaData: 0\r\nConnection: close\r\n\r\n",
            path.c_str(), host.c_str());
  uint32_t t0 = millis();
  String status;
  while (millis() - t0 < 6000 && c->connected()) {
    while (c->available()) {
      char ch = (char)c->read();
      if (ch == '\n') { c->stop(); return status.indexOf(" 200") > 0 || status.indexOf(" 206") > 0; }
      if (status.length() < 80) status += ch;
    }
    delay(20);
  }
  c->stop();
  return false;
}
static void writeChannelsJson(File& cf, const StationVec& v) {
  // Streamed entry by entry (3.6.85): building the whole ~157KB JSON as
  // one internal-heap String realloc-doubled into exhaustion.
  auto esc = [&cf](const char* t) {
    for (const char* p = t; *p; ++p) {
      if (*p == '"' || *p == '\\') { cf.write('\\'); cf.write((uint8_t)*p); }
      else if ((uint8_t)*p < 0x20) cf.write(' ');
      else cf.write((uint8_t)*p);
    }
  };
  cf.print("[\n");
  for (size_t i = 0; i < v.size(); i++) {
    cf.print("  {\"name\": \""); esc(v[i].name);
    cf.print("\", \"url\": \""); esc(v[i].url);
    cf.print("\", \"info\": \""); esc(v[i].info);
    cf.print(i + 1 < v.size() ? "\"},\n" : "\"}\n");
  }
  cf.print("]\n");
}
static void channelsTaskRun(void* arg) {
  // Fetch the latest list from GitHub, delete inactive/invalid channels
  // (bad entries, duplicates, streams that don't answer), save the pruned
  // list to SD, and show it.
  Serial.printf("[radio] channels update start: internal free %u largest %u, psram free %u\n",
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
  const char* url = "https://raw.githubusercontent.com/wrmichael/Tidy-Pro-Plus/main/radio/channels.json";
  BigBodySink sink;
  int httpCode = fetchToPsram(url, sink, 30000);
  StationVec fetched;
  Serial.printf("[radio] channels fetched HTTP %d %uB, parsing\n", httpCode, (unsigned)sink.len);
  bool ok = httpCode == 200 && sink.len > 2 && parseChannelsText(sink.buf, sink.len, fetched);
  Serial.printf("[radio] channels parsed ok=%d n=%u internal free %u\n", (int)ok,
                (unsigned)fetched.size(), (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
  int removed = 0;
  if (ok) {
    StationVec alive;
    bool probeAll = fetched.size() <= 400;
    if (!probeAll) alive = fetched;
    for (auto& r : fetched) {
      if (!probeAll) break;
      bool up = probeStream(r.url);
      Serial.printf("[radio] channel %s %s\n", r.name, up ? "active" : "INACTIVE - removed");
      if (up) alive.push_back(r); else removed++;
    }
    if (!alive.empty()) {
      fetched = alive;
      if (store) {
        FsGuard g; mkdirs("/Radio");
        File cf = store->open("/Radio/channels.json", FILE_WRITE);
        if (cf) { writeChannelsJson(cf, fetched); cf.close(); }
      }
      std::lock_guard<std::mutex> lk(s_mx);
      s_channels = fetched;
      s_radioStatus = String((int)fetched.size()) + " channels from GitHub" +
                      (removed ? ", " + String(removed) + " inactive removed" : "") + " (saved to SD)";
      s_radioVer++;
    } else ok = false;   // everything dead: keep the old list rather than none
  }
  if (!ok) {
    std::lock_guard<std::mutex> lk(s_mx);
    s_radioStatus = "Channels update failed (HTTP " + String(httpCode) + ", " +
                    String((unsigned)sink.len) + "B) - keeping SD list";
    s_radioVer++;
  }
  Serial.printf("[radio] channels update %s (HTTP %d, %u bytes), %d removed\n",
                ok ? "ok" : "FAILED", httpCode, (unsigned)sink.len, removed);
  s_radioBusy = false;
}
// Task entry: channelsTaskRun's locals are destroyed before the task deletes itself (deleting inside leaked them).
static void channelsTask(void* arg) { channelsTaskRun(arg); vTaskDelete(nullptr); }
void radioUpdateChannels() {
  if (s_radioBusy || !staOK) return;
  s_radioBusy = true;
  if (xTaskCreatePinnedToCore(channelsTask, "channels", 16384, nullptr, 1, nullptr, 1) != pdPASS)
    { s_radioBusy = false;
    Serial.printf("[radio] %s task create FAILED (internal free %u largest %u)\n", __func__,
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)); }
}


// ---- Local FM reference list (Clarksville IN / Louisville KY by default):
// radio/local-fm.json in the repo -> SD /Radio/local-fm.json. Reference
// page only; an FM tuner board could tune these later.
static std::vector<LocalFm> s_localFm;
static String s_localArea;
static bool parseLocalFmText(const char* text, size_t len, std::vector<LocalFm>& out, String& area) {
  JsonDocument j(&psAlloc);
  if (deserializeJson(j, text, len) || !j["stations"].is<JsonArray>()) return false;
  area = field(j, {"area"});
  out.clear();
  for (JsonVariantConst st : j["stations"].as<JsonArrayConst>()) {
    LocalFm r; r.freq = field(st, {"freq"}); r.call = field(st, {"call"});
    r.format = field(st, {"format"}); r.city = field(st, {"city"});
    if (r.freq.length() && r.call.length()) out.push_back(r);
    if (out.size() >= 200) break;
  }
  return !out.empty();
}
static bool parseLocalFm(const char* text, size_t len) {
  std::vector<LocalFm> out; String area;
  if (!parseLocalFmText(text, len, out, area)) return false;
  std::lock_guard<std::mutex> lk(s_mx);
  s_localFm = out; s_localArea = area; s_radioVer++;
  return true;
}
void localFmLoad() {
  if (!store || !store->exists("/Radio/local-fm.json")) return;
  FsGuard g;
  File cf = store->open("/Radio/local-fm.json", FILE_READ);
  if (!cf) return;
  BigBodySink sink; uint8_t chunk[4096];
  while (cf.available()) { int n = cf.read(chunk, sizeof chunk); if (n <= 0) break; sink.write(chunk, n); }
  cf.close();
  if (parseLocalFm(sink.buf ? sink.buf : "", sink.len))
    Serial.printf("[radio] local FM loaded from SD (%u bytes)\n", (unsigned)sink.len);
}
static void localFmTaskRun(void* arg) {
  const char* url = "https://raw.githubusercontent.com/wrmichael/Tidy-Pro-Plus/main/radio/local-fm.json";
  BigBodySink sink;
  int httpCode = fetchToPsram(url, sink, 20000);
  std::vector<LocalFm> out; String area;
  if (httpCode == 200 && sink.len > 2 && parseLocalFmText(sink.buf, sink.len, out, area)) {
    if (store) { FsGuard g; mkdirs("/Radio");
      File cf = store->open("/Radio/local-fm.json", FILE_WRITE);
      if (cf) { cf.write((const uint8_t*)sink.buf, sink.len); cf.close(); } }
    parseLocalFm(sink.buf, sink.len);
  } else {
    std::lock_guard<std::mutex> lk(s_mx);
    s_radioStatus = "Local list update failed (HTTP " + String(httpCode) + ", " +
                    String((unsigned)sink.len) + "B)";
    s_radioVer++;
  }
  s_radioBusy = false;
}
// Task entry: localFmTaskRun's locals are destroyed before the task deletes itself (deleting inside leaked them).
static void localFmTask(void* arg) { localFmTaskRun(arg); vTaskDelete(nullptr); }
void localFmUpdate() {
  if (s_radioBusy || !staOK) return;
  s_radioBusy = true;
  if (xTaskCreatePinnedToCore(localFmTask, "localfm", 16384, nullptr, 1, nullptr, 1) != pdPASS)
    { s_radioBusy = false;
    Serial.printf("[radio] %s task create FAILED (internal free %u largest %u)\n", __func__,
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)); }
}
std::vector<LocalFm> localFmStations() { std::lock_guard<std::mutex> lk(s_mx); return s_localFm; }
String localFmArea() { std::lock_guard<std::mutex> lk(s_mx); return s_localArea; }

// ---- Logbook (ADIF on the card)
static const char* LOG_PATH = "/Logbook/log.adi";
static std::vector<String> logAll() {
  std::vector<String> v;
  FsGuard g;
  File f = store->open(LOG_PATH, FILE_READ);
  if (!f) return v;
  String cur;
  while (f.available()) {
    char ch = f.read();
    if (ch == '\n') { cur.trim(); if (cur.length()) v.push_back(cur); cur = ""; }
    else if (cur.length() < 400) cur += ch;
  }
  f.close();
  return v;
}
int logCount() { return (int)logAll().size(); }
std::vector<String> logRecent(int max) {
  auto all = logAll();
  std::vector<String> out;
  for (int i = (int)all.size() - 1; i >= 0 && (int)out.size() < max; i--) {
    // <CALL:5>AC9HP <QSO_DATE:8>20261220 <TIME_ON:4>1234 <BAND:3>20m <MODE:2>CW <RST_SENT:3>599 <EOR>
    auto get = [&](const char* tag) {
      String t = String("<") + tag + ":";
      int p = all[i].indexOf(t);
      if (p < 0) return String();
      int gt = all[i].indexOf('>', p);
      int len = all[i].substring(p + t.length(), gt).toInt();
      return all[i].substring(gt + 1, gt + 1 + len);
    };
    String d = get("QSO_DATE"), tm = get("TIME_ON");
    char b[128];
    snprintf(b, sizeof b, "%s-%s-%s %s:%s  %-12s %-5s %-6s %s",
             d.substring(0, 4).c_str(), d.substring(4, 6).c_str(), d.substring(6, 8).c_str(),
             tm.substring(0, 2).c_str(), tm.substring(2, 4).c_str(),
             get("CALL").c_str(), get("BAND").c_str(), get("MODE").c_str(), get("RST_SENT").c_str());
    out.push_back(b);
  }
  return out;
}
bool logAdd(const String& call, const String& band, const String& mode, const String& rst) {
  if (call.isEmpty()) return false;
  time_t now = time(nullptr);
  struct tm t; gmtime_r(&now, &t);
  char line[256];
  snprintf(line, sizeof line,
           "<CALL:%u>%s <QSO_DATE:8>%04d%02d%02d <TIME_ON:4>%02d%02d <BAND:%u>%s <MODE:%u>%s <RST_SENT:%u>%s <EOR>\n",
           (unsigned)call.length(), call.c_str(), t.tm_year + 1900, t.tm_mon + 1, t.tm_mday,
           t.tm_hour, t.tm_min, (unsigned)band.length(), band.c_str(),
           (unsigned)mode.length(), mode.c_str(), (unsigned)rst.length(), rst.c_str());
  FsGuard g;
  mkdirs("/Logbook");
  File f = store->open(LOG_PATH, FILE_APPEND);
  if (!f) return false;
  bool ok = f.print(line) > 0;
  f.close();
  Serial.printf("[ham] logbook %s %s\n", call.c_str(), ok ? "saved" : "FAILED");
  return ok;
}
#endif

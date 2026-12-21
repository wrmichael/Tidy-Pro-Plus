// Ham Tools feeds. See p4_ham.h. One fetch task at a time per kind;
// results are plain display lines so the touch UI stays simple.
#if defined(SHELF_P4)
#include "shelf.h"
#include "p4_ham.h"
#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <mutex>

static std::vector<String> s_lines[HAM_KINDS];
static String s_status[HAM_KINDS];
static volatile bool s_busy[HAM_KINDS] = {};
static volatile uint32_t s_ver[HAM_KINDS] = {};
static uint32_t s_at[HAM_KINDS] = {};
static std::mutex s_mx;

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
static bool getJson(const String& url, JsonDocument& doc, JsonDocument* filter = nullptr) {
  HTTPClient http; http.setTimeout(12000);
  http.setUserAgent("TheShelf/1.22 (personal board; AC9HP)");
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  WiFiClientSecure tls; tls.setInsecure(); tls.setHandshakeTimeout(15);
  if (!http.begin(tls, url)) return false;
  int code = http.GET();
  if (code != 200) { Serial.printf("[ham] %s -> %d\n", url.c_str(), code); http.end(); return false; }
  DeserializationError e = filter ? deserializeJson(doc, http.getStream(), DeserializationOption::Filter(*filter))
                                  : deserializeJson(doc, http.getStream());
  http.end();
  if (e) Serial.printf("[ham] bad JSON %s (%s)\n", url.c_str(), e.c_str());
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
  {
    JsonDocument f; f[0]["flux"] = true;
    JsonDocument j(&psAlloc);
    if (getJson("https://services.swpc.noaa.gov/json/f107_cm_flux.json", j, &f) && j.size())
      sfi = j[j.size() - 1]["flux"] | -1.0;
  }
  {
    JsonDocument f; f[0]["kp_index"] = true; f[0]["estimated_kp"] = true;
    JsonDocument j(&psAlloc);
    if (getJson("https://services.swpc.noaa.gov/json/planetary_k_index_1m.json", j, &f) && j.size()) {
      JsonVariantConst last = j[j.size() - 1];
      kp = last["estimated_kp"] | (last["kp_index"] | -1.0);
    }
  }
  char b[128];
  if (sfi > 0) { snprintf(b, sizeof b, "Solar flux (F10.7): %.0f sfu", sfi); L.push_back(b); }
  if (kp >= 0) {
    const char* g = kp < 4 ? "quiet" : kp < 5 ? "unsettled" : kp < 6 ? "G1 storm" : kp < 7 ? "G2 storm" : "major storm";
    snprintf(b, sizeof b, "Planetary K index: %.1f (%s)", kp, g); L.push_back(b);
  }
  if (L.empty()) { publish(HAM_CLOCK, {"Could not reach NOAA SWPC.", "Check Wi-Fi and try Refresh."}, "fetch failed"); return; }
  // Rough HF outlook from SFI/Kp (rule of thumb, labelled as estimate)
  auto cond = [&](double needSfi) -> const char* {
    if (kp >= 6) return "Poor (storm)";
    if (sfi >= needSfi + 40 && kp < 3) return "Excellent";
    if (sfi >= needSfi && kp < 4) return "Good";
    if (sfi >= needSfi - 30 && kp < 5) return "Fair";
    return "Poor";
  };
  L.push_back("");
  L.push_back("Band outlook (estimate, daytime):");
  struct { const char* band; double need; } bands[] = {
    {"80m", 60}, {"40m", 70}, {"30m", 80}, {"20m", 90}, {"17m", 110},
    {"15m", 130}, {"12m", 150}, {"10m", 170}, {"6m", 220}};
  for (auto& bd : bands) { snprintf(b, sizeof b, "  %-4s %s", bd.band, cond(bd.need)); L.push_back(b); }
  L.push_back("");
  L.push_back("Source: NOAA Space Weather Prediction Center");
  publish(HAM_CLOCK, L, stamp());
}

// ---- DX spots: DXSummit
static void fetchDx() {
  JsonDocument j(&psAlloc);
  if (!getJson("https://www.dxsummit.fi/api/v1/spots?limit=40", j) || !j.is<JsonArray>()) {
    publish(HAM_DX, {"Could not reach DXSummit.", "Check Wi-Fi and try Refresh."}, "fetch failed");
    return;
  }
  std::vector<String> L;
  char b[160];
  for (JsonVariantConst s : j.as<JsonArrayConst>()) {
    String dx = field(s, {"dx_call", "dxCall", "dx", "callsign"});
    String de = field(s, {"de_call", "deCall", "spotter"});
    String fr = field(s, {"frequency", "freq"});
    String info = field(s, {"info", "comment", "comments"});
    if (dx.isEmpty()) continue;
    snprintf(b, sizeof b, "%-12s %9s  de %-10s %s", dx.c_str(), fr.c_str(), de.c_str(), info.c_str());
    L.push_back(b);
    if (L.size() >= 18) break;
  }
  if (L.empty()) L.push_back("No spots returned.");
  L.push_back("");
  L.push_back("Source: DXSummit (dxsummit.fi)");
  publish(HAM_DX, L, stamp());
}

// ---- POTA + SOTA activators
static void fetchPota() {
  std::vector<String> L;
  char b[180];
  {
    JsonDocument f; f[0]["activator"] = true; f[0]["reference"] = true; f[0]["frequency"] = true;
    f[0]["mode"] = true; f[0]["locationDesc"] = true; f[0]["name"] = true;
    JsonDocument j(&psAlloc);
    if (getJson("https://api.pota.app/spot/activator", j, &f) && j.is<JsonArray>()) {
      L.push_back("POTA activators:");
      int n = 0;
      for (JsonVariantConst s : j.as<JsonArrayConst>()) {
        snprintf(b, sizeof b, "  %-12s %-9s %9s %-5s %s",
                 field(s, {"activator"}).c_str(), field(s, {"reference"}).c_str(),
                 field(s, {"frequency"}).c_str(), field(s, {"mode"}).c_str(),
                 field(s, {"locationDesc", "name"}).c_str());
        L.push_back(b);
        if (++n >= 10) break;
      }
      if (!n) L.push_back("  none spotted right now");
    }
  }
  {
    JsonDocument f; f[0]["activatorCallsign"] = true; f[0]["summitCode"] = true; f[0]["frequency"] = true;
    f[0]["mode"] = true; f[0]["summitDetails"] = true;
    JsonDocument j(&psAlloc);
    if (getJson("https://api2.sota.org.uk/api/spots/-1/all", j, &f) && j.is<JsonArray>()) {
      L.push_back("");
      L.push_back("SOTA activators:");
      int n = 0;
      for (JsonVariantConst s : j.as<JsonArrayConst>()) {
        snprintf(b, sizeof b, "  %-12s %-12s %9s %-5s",
                 field(s, {"activatorCallsign"}).c_str(), field(s, {"summitCode"}).c_str(),
                 field(s, {"frequency"}).c_str(), field(s, {"mode"}).c_str());
        L.push_back(b);
        if (++n >= 8) break;
      }
      if (!n) L.push_back("  none spotted right now");
    }
  }
  if (L.empty()) { publish(HAM_POTA, {"Could not reach POTA/SOTA feeds.", "Check Wi-Fi and try Refresh."}, "fetch failed"); return; }
  L.push_back("");
  L.push_back("Sources: pota.app, SOTAwatch");
  publish(HAM_POTA, L, stamp());
}

// ---- APRS: read-only APRS-IS feed filtered near the weather location
static void fetchAprs() {
  float lat, lon;
  if (!wxLocation(lat, lon)) {
    publish(HAM_APRS, {"APRS needs your location.", "Set the weather ZIP in Settings,", "News/Weather, then Refresh."}, "no location");
    return;
  }
  WiFiClient c;
  if (!c.connect("rotate.aprs2.net", 14580, 10000)) {
    publish(HAM_APRS, {"Could not connect to APRS-IS.", "Check Wi-Fi and try Refresh."}, "connect failed");
    return;
  }
  char login[160];
  snprintf(login, sizeof login, "user N0CALL pass -1 vers TheShelf 1.22 filter r/%.2f/%.2f/80\r\n", lat, lon);
  c.print(login);
  std::vector<String> L;
  uint32_t until = millis() + 14000;
  String line;
  while (millis() < until && L.size() < 16) {
    while (c.available()) {
      char ch = c.read();
      if (ch == '\n') {
        line.trim();
        int gt = line.indexOf('>');
        if (gt > 0 && !line.startsWith("#")) {
          String call = line.substring(0, gt);
          int colon = line.indexOf(':', gt);
          String body = colon > 0 ? line.substring(colon + 1) : "";
          if (body.length() > 46) body = body.substring(0, 46);
          L.push_back(call + "  " + body);
        }
        line = "";
        if (L.size() >= 16) break;
      } else if (ch != '\r' && line.length() < 300) line += ch;
    }
    delay(50);
  }
  c.stop();
  if (L.empty()) L.push_back("No APRS stations heard nearby in 14 s.");
  L.push_back("");
  char b[96];
  snprintf(b, sizeof b, "APRS-IS within 80 km of %.2f, %.2f (read-only)", lat, lon);
  L.push_back(b);
  publish(HAM_APRS, L, stamp());
}

// ---- Satellite: ISS live position + common amateur satellite frequencies
static void fetchSat() {
  std::vector<String> L;
  JsonDocument j(&psAlloc);
  char b[160];
  if (getJson("https://api.wheretheiss.at/v1/satellites/25544", j)) {
    snprintf(b, sizeof b, "ISS: lat %.2f  lon %.2f", j["latitude"] | 0.0, j["longitude"] | 0.0);
    L.push_back(b);
    snprintf(b, sizeof b, "     alt %.0f km  velocity %.0f km/h", j["altitude"] | 0.0, j["velocity"] | 0.0);
    L.push_back(b);
    snprintf(b, sizeof b, "     visibility: %s", (const char*)(j["visibility"] | "?"));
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
  for (auto s : sats) L.push_back(s);
  L.push_back("");
  L.push_back("Pass prediction needs TLE tracking -");
  L.push_back("use your phone app for AOS/LOS times.");
  publish(HAM_SAT, L, stamp());
}

static void hamTask(void* arg) {
  int kind = (int)(intptr_t)arg;
  switch (kind) {
    case HAM_CLOCK: fetchClock(); break;
    case HAM_DX: fetchDx(); break;
    case HAM_POTA: fetchPota(); break;
    case HAM_APRS: fetchAprs(); break;
    case HAM_SAT: fetchSat(); break;
  }
  s_busy[kind] = false;
  vTaskDelete(nullptr);
}
void hamStart(int kind) {
  if (kind < 0 || kind >= HAM_KINDS || s_busy[kind] || !staOK) return;
  if (s_at[kind] && millis() - s_at[kind] < 60000) return;   // fresh enough
  s_busy[kind] = true;
  if (xTaskCreatePinnedToCore(hamTask, "ham", 16384, (void*)(intptr_t)kind, 1, nullptr, 1) != pdPASS)
    s_busy[kind] = false;
}
bool hamBusy(int kind) { return kind >= 0 && kind < HAM_KINDS && s_busy[kind]; }
uint32_t hamVersion(int kind) { return kind >= 0 && kind < HAM_KINDS ? s_ver[kind] : 0; }
std::vector<String> hamLines(int kind) {
  std::lock_guard<std::mutex> lk(s_mx);
  return (kind >= 0 && kind < HAM_KINDS) ? s_lines[kind] : std::vector<String>();
}
String hamStatus(int kind) {
  std::lock_guard<std::mutex> lk(s_mx);
  return (kind >= 0 && kind < HAM_KINDS) ? s_status[kind] : String();
}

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

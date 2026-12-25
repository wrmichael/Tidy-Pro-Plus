// The Shelf for Heltec V4 - the Tools: Home board, Notes, Docs, Sheets, Slides, Draw,
// Visitors, weather, and the settings endpoints The Shelf's web app asks for.
#include "shelf.h"
#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <algorithm>
#include <Preferences.h>

static const char* const COLLECTIONS[] = {"notes", "documents", "presentations", "sheets", nullptr};
static String collDir(const String& kind) { return String(DATA_ROOT "/") + kind; }

// The "updated" stamp is always the last thing in files the board writes.
static uint64_t updatedOf(const String& path) {
  File f = store->open(path, FILE_READ);
  if (!f) return 0;
  size_t sz = f.size(), n = std::min(sz, (size_t)96);
  char b[97]; f.seek(sz - n); n = f.read((uint8_t*)b, n); b[n] = 0; f.close();
  const char* p = strstr(b, "\"updated\":");
  const char* last = nullptr;
  while (p) { last = p; p = strstr(p + 1, "\"updated\":"); }
  return last ? strtoull(last + 10, nullptr, 10) : 0;
}

static void listByUpdated(AsyncWebServerRequest* r, const String& dir, const char* suffix) {
  std::vector<std::pair<uint64_t, String>> v;
  File d = store->open(dir);
  if (d && d.isDirectory()) {
    File c = d.openNextFile();
    while (c) {
      String n = c.name();
      if (!c.isDirectory() && n.endsWith(suffix)) { String p = c.path(); c.close(); v.push_back({updatedOf(p), p}); }
      else c.close();
      c = d.openNextFile();
    }
    d.close();
  }
  std::sort(v.begin(), v.end(), [](const std::pair<uint64_t, String>& a, const std::pair<uint64_t, String>& b) { return a.first > b.first; });
  auto* paths = new std::vector<String>();
  for (auto& e : v) paths->push_back(e.second);
  sendJsonArrayOfFiles(r, paths);
}

// ------------------------------------------------------------ Notes / Documents / Presentations / Sheets
static bool collection(AsyncWebServerRequest* r, const String& kind, const String& id, WebRequestMethod m) {
  String dir = collDir(kind);
  mkdirs(dir);
  if (!id.length()) {
    if (m == HTTP_GET) { listByUpdated(r, dir, ".json"); return true; }
    if (m == HTTP_POST) {
      if (!bodyValidObject(r)) { sendErr(r, 400, "Invalid item"); return true; }
      String nid = uuid4(), path = dir + "/" + nid + ".json";
      String tail = ",\"id\":\"" + nid + "\",\"updated\":" + String((double)nowMs(), 0) + "}";
      if (!bodyWriteWithTail(r, path, tail)) { sendErr(r, 500, "Could not save."); return true; }
      statsDirty = true;
      sendJsonFile(r, path); return true;
    }
    return false;
  }
  if (!isValidId(id)) { sendErr(r, 400, "Invalid id"); return true; }
  String path = dir + "/" + id + ".json";
  if (m == HTTP_GET) { if (!store->exists(path)) sendErr(r, 404, "Not found"); else sendJsonFile(r, path); return true; }
  if (m == HTTP_PUT) {
    if (!store->exists(path)) { sendErr(r, 404, "Not found"); return true; }
    if (!bodyValidObject(r)) { sendErr(r, 400, "Invalid item"); return true; }
    String tail = ",\"id\":\"" + id + "\",\"updated\":" + String((double)nowMs(), 0) + "}";
    if (!bodyWriteWithTail(r, path, tail)) { sendErr(r, 500, "Could not save."); return true; }
    statsDirty = true;
    sendJsonFile(r, path); return true;
  }
  if (m == HTTP_DELETE) {
    if (!store->remove(path)) { sendErr(r, 404, "Not found"); return true; }
    sendJson(r, 200, "{\"deleted\":\"" + id + "\"}"); return true;
  }
  return false;
}

// ------------------------------------------------------------ Draw
static String drawingJson(const String& id, const String& title, uint64_t updated) {
  return "{\"id\":\"" + id + "\",\"title\":\"" + jsonEsc(title) + "\",\"updated\":" + String((double)updated, 0) +
         ",\"url\":\"/data-files/drawings/" + id + ".png?v=" + String((uint32_t)(updated / 1000)) + "\"}";
}

static bool drawings(AsyncWebServerRequest* r, const String& id, WebRequestMethod m) {
  String dir = DATA_ROOT "/drawings";
  mkdirs(dir);
  if (!id.length() && m == HTTP_GET) {
    // meta files are small: build the list in memory
    std::vector<std::pair<uint64_t, String>> v;
    File d = store->open(dir);
    if (d) { File c = d.openNextFile(); while (c) { String n = c.name(); String p = c.path(); c.close();
      if (n.endsWith(".json")) { JsonDocument j(&psAlloc); if (loadJsonFile(p, j)) v.push_back({j["updated"] | 0ULL, drawingJson(j["id"] | "", j["title"] | "Untitled", j["updated"] | 0ULL)}); }
      c = d.openNextFile(); } d.close(); }
    std::sort(v.begin(), v.end(), [](const std::pair<uint64_t, String>& a, const std::pair<uint64_t, String>& b) { return a.first > b.first; });
    String s = "["; for (size_t i = 0; i < v.size(); i++) { if (i) s += ","; s += v[i].second; } s += "]";
    sendJson(r, 200, s); return true;
  }
  JsonDocument filter(&psAlloc); filter["title"] = true;
  if (!id.length() && m == HTTP_POST) {
    JsonDocument b(&psAlloc); parseBody(r, b, &filter);
    String nid = uuid4();
    if (!bodyDataUrlToFile(r, "dataUrl", dir + "/" + nid + ".png", 20u * 1024 * 1024)) { sendErr(r, 400, "Expected a PNG data URL"); return true; }
    String title = b["title"] | "Untitled"; if (!title.length()) title = "Untitled";
    uint64_t t = nowMs();
    JsonDocument meta(&psAlloc); meta["id"] = nid; meta["title"] = title; meta["updated"] = t;
    saveJsonFile(dir + "/" + nid + ".json", meta);
    sendJson(r, 200, drawingJson(nid, title, t)); return true;
  }
  if (!isValidId(id)) { sendErr(r, 400, "Invalid id"); return true; }
  String metaPath = dir + "/" + id + ".json";
  if (m == HTTP_PUT) {
    if (!store->exists(metaPath)) { sendErr(r, 404, "Not found"); return true; }
    JsonDocument b(&psAlloc); parseBody(r, b, &filter);
    String tmp = dir + "/" + id + ".png.part";
    if (bodyDataUrlToFile(r, "dataUrl", tmp, 20u * 1024 * 1024)) moveFile(tmp, dir + "/" + id + ".png");
    String title = b["title"] | "Untitled"; if (!title.length()) title = "Untitled";
    uint64_t t = nowMs();
    JsonDocument meta(&psAlloc); meta["id"] = id; meta["title"] = title; meta["updated"] = t;
    saveJsonFile(metaPath, meta);
    sendJson(r, 200, drawingJson(id, title, t)); return true;
  }
  if (m == HTTP_DELETE) {
    store->remove(metaPath); store->remove(dir + "/" + id + ".png");
    sendJson(r, 200, "{\"deleted\":\"" + id + "\"}"); return true;
  }
  return false;
}

// ------------------------------------------------------------ Home board (portal)
static const char* PORTAL_FILE = DATA_ROOT "/portal.json";
static void loadPortal(JsonDocument& p) {
  if (!loadJsonFile(PORTAL_FILE, p) || !p.is<JsonObject>()) p.to<JsonObject>();
  if (!p["links"].is<JsonArray>()) p["links"].to<JsonArray>();
  if (!p["posts"].is<JsonArray>()) p["posts"].to<JsonArray>();
}

void portalMediaDone(AsyncWebServerRequest* r) {
  UploadCtx* u = (UploadCtx*)r->_tempObject;
  if (!u || u->magic != UPLOAD_MAGIC || !u->count || u->err) return sendErr(r, 400, "Only images and videos can be pasted onto the board.");
  FsGuard g;
  JsonDocument p(&psAlloc); loadPortal(p);
  JsonObject post = p["posts"].as<JsonArray>().add<JsonObject>();
  post["id"] = uuid4();
  post["type"] = u->mediaType;
  post["mediaUrl"] = String("/data-files/portal-media/") + u->saved;
  post["color"] = r->hasParam("color", true) ? r->getParam("color", true)->value() : String("amber");
  post["created"] = nowMs();
  saveJsonFile(PORTAL_FILE, p);
  String s; serializeJson(post, s); sendJson(r, 200, s);
}

static bool portal(AsyncWebServerRequest* r, const String& url, WebRequestMethod m) {
  FsGuard g;
  if (url == "/api/portal" && m == HTTP_GET) { JsonDocument p(&psAlloc); loadPortal(p); sendDoc(r, p); return true; }
  if (url == "/api/portal/posts/media" && m == HTTP_POST) { portalMediaDone(r); return true; }
  JsonDocument p(&psAlloc); loadPortal(p);
  JsonDocument b(&psAlloc); parseBody(r, b);
  if (url == "/api/portal/links" && m == HTTP_POST) {
    JsonObject l = p["links"].as<JsonArray>().add<JsonObject>();
    l["id"] = uuid4();
    String u = b["url"] | "";
    String label = b["label"] | ""; if (!label.length()) label = u;
    l["label"] = label; l["url"] = u;
    saveJsonFile(PORTAL_FILE, p);
    String s; serializeJson(l, s); sendJson(r, 200, s); return true;
  }
  if (url == "/api/portal/posts" && m == HTTP_POST) {
    JsonObject post = p["posts"].as<JsonArray>().add<JsonObject>();
    post["id"] = uuid4(); post["type"] = "text";
    post["text"] = b["text"] | ""; post["color"] = b["color"] | "amber"; post["created"] = nowMs();
    saveJsonFile(PORTAL_FILE, p);
    String s; serializeJson(post, s); sendJson(r, 200, s); return true;
  }
  if (m == HTTP_DELETE && (url.startsWith("/api/portal/links/") || url.startsWith("/api/portal/posts/"))) {
    bool links = url.startsWith("/api/portal/links/");
    String id = url.substring(18);
    JsonArray a = p[links ? "links" : "posts"].as<JsonArray>();
    for (size_t i = 0; i < a.size(); i++) {
      if (String(a[i]["id"] | "") == id) {
        String media = a[i]["mediaUrl"] | "";
        if (media.startsWith("/data-files/portal-media/")) {
          String f = media.substring(25);
          if (f.indexOf('/') < 0 && f.indexOf("..") < 0) store->remove(String(DATA_ROOT "/portal-media/") + f);
        }
        a.remove(i); break;
      }
    }
    saveJsonFile(PORTAL_FILE, p);
    sendJson(r, 200, "{\"deleted\":\"" + jsonEsc(id) + "\"}"); return true;
  }
  return false;
}

// ------------------------------------------------------------ Visitors
static const char* VISITORS_FILE = DATA_ROOT "/visitors.json";
void recordVisitor(const String& ip) {
  if (!ip.length() || ip == "127.0.0.1") return;
  FsGuard g;
  JsonDocument v(&psAlloc);
  if (!loadJsonFile(VISITORS_FILE, v) || !v.is<JsonObject>()) v.to<JsonObject>();
  uint64_t now = nowMs();
  JsonObject o = v[ip].is<JsonObject>() ? v[ip].as<JsonObject>() : v[ip].to<JsonObject>();
  o["ip"] = ip;
  if (o["hostname"].isNull()) o["hostname"] = nullptr;
  if (o["firstSeenAt"].isNull()) o["firstSeenAt"] = now;
  o["lastSeenAt"] = now;
  saveJsonFile(VISITORS_FILE, v);
}

// ------------------------------------------------------------ outside temperature, last 4 days
static String wxKey;                                // the weather cache's place (see weather())
static String wxErr;                                // why there's no graph yet (settings page)
// now: for The Shelf's Home page (°F, Open-Meteo's weather code)
static float curF = NAN; static int curCode = -1; static bool curDay = true; static uint32_t curAt = 0;
// The board learns where it is from The Shelf's Home page (its weather asks with the browser's
// location), keeps that, and once an hour (on a home Wi-Fi with internet) fetches the hourly
// temperature for the past 4 days from Open-Meteo, for the screen's graph.
static Preferences wxp; static bool wxpOpen = false;
static float wxLat = NAN, wxLon = NAN;
static bool wxManual = false;                       // set by hand on the settings page: browsers don't change it
static String wxPlace;
static String wxZip;                                // weather ZIP code setting (NVS wx/zip)
static float hist[WX_HOURS]; static int histN = 0; static uint32_t histStart = 0;
static uint32_t histAt = 0; static volatile bool histBusy = false;
static portMUX_TYPE histMux = portMUX_INITIALIZER_UNLOCKED;
static void wxOpen() {
  if (wxpOpen) return;
  wxp.begin("wx", false); wxpOpen = true;
  wxLat = wxp.getFloat("lat", NAN); wxLon = wxp.getFloat("lon", NAN);
  wxManual = wxp.getBool("manual", false); wxPlace = wxp.getString("place", "");
  wxZip = wxp.getString("zip", "");
}
// Preload the cached place/ZIP once in setup(), on the loop task's internal
// stack. The home-page draw runs on the screen task with a PSRAM stack and
// must never open NVS/flash there: a flash operation disables the cache, and
// a PSRAM stack is unreachable while it does (3.6.68 weather-card reboot,
// both safe mode -- where no fetch had pre-opened wx -- and regular).
void wxInit() { wxOpen(); }
void wxRemember(double lat, double lon) {
  wxOpen();
  if (wxManual) return;
  if (!isnan(wxLat) && fabs(wxLat - lat) < 0.05 && fabs(wxLon - lon) < 0.05) return;
  wxLat = lat; wxLon = lon; wxp.putFloat("lat", wxLat); wxp.putFloat("lon", wxLon);
  wxPlace = "From a browser"; wxp.putString("place", wxPlace);
  histAt = 0;                                       // somewhere new: fetch again soon
}
static String urlEnc(const String& v) {
  String o; char h[4];
  for (size_t i = 0; i < v.length(); i++) {
    char c = v[i];
    if (isalnum((unsigned char)c) || c == '-' || c == '.' || c == '_') o += c; else { snprintf(h, sizeof h, "%%%02X", (uint8_t)c); o += h; }
  }
  return o;
}
// The board's location, from its settings page:
//   GET  /api/board/location               {lat, lon, place, manual}
//   GET  /api/board/location/search?q=...  places with that name (Open-Meteo's geocoding)
//   POST /api/board/location               {lat, lon, place}  set it by hand;  {auto:true}  back to the browser's
String wxZipCode() { return wxZip; }   // cached by wxInit(); never opens NVS from a draw
String wxPlaceName() { return wxPlace; }   // cached by wxInit(); never opens NVS from a draw
// ZIP code setting: geocode via Open-Meteo (name=ZIP matches postcodes),
// save lat/lon as the manual weather location. Runs in its own task.
static String zipPending; static volatile bool zipBusy = false;
static void zipTaskRun(void* arg) {
  String zip = zipPending;
  String u = "http://geocoding-api.open-meteo.com/v1/search?count=6&language=en&format=json&name=" + zip;
  HTTPClient http; http.setTimeout(10000);
  bool done = false;
  if (http.begin(u)) {
    int code = http.GET();
    if (code == 200) {
      JsonDocument f; JsonObject fe = f["results"][0].to<JsonObject>();
      fe["name"] = true; fe["latitude"] = true; fe["longitude"] = true;
      fe["admin1"] = true; fe["country"] = true; fe["postcodes"] = true;
      JsonDocument j(&psAlloc);
      if (!deserializeJson(j, http.getStream(), DeserializationOption::Filter(f))) {
        for (JsonObject p : j["results"].as<JsonArray>()) {
          bool match = false;
          for (const char* pc : p["postcodes"].as<JsonArray>()) if (zip == pc) match = true;
          if (!match && j["results"].size() > 1) continue;
          float la = p["latitude"] | NAN, lo = p["longitude"] | NAN;
          if (isnan(la) || isnan(lo)) continue;
          String nm = p["name"] | "";
          if (!p["admin1"].isNull()) nm += String(", ") + (const char*)p["admin1"];
          wxLat = la; wxLon = lo; wxManual = true; wxZip = zip;
          wxPlace = nm + " " + zip;
          wxp.putFloat("lat", wxLat); wxp.putFloat("lon", wxLon);
          wxp.putBool("manual", true); wxp.putString("place", wxPlace); wxp.putString("zip", wxZip);
          histAt = 0; wxKey = ""; curAt = 0;
          portENTER_CRITICAL(&histMux); histN = 0; portEXIT_CRITICAL(&histMux);
          wxErr = "";
          Serial.printf("[shelf] weather ZIP %s -> %s (%.3f,%.3f)\n", zip.c_str(), wxPlace.c_str(), la, lo);
          done = true;
          break;
        }
      }
    } else Serial.printf("[shelf] weather ZIP lookup answered %d\n", code);
    http.end();
  }
  if (!done) {
    wxErr = "ZIP " + zip + " not found - check it and try again.";
    Serial.printf("[shelf] weather ZIP %s not found\n", zip.c_str());
  }
  zipBusy = false;
}
// Task entry: zipTaskRun's locals are destroyed before the task deletes itself (deleting inside leaked them).
static void zipTask(void* arg) { zipTaskRun(arg); vTaskDelete(nullptr); }
bool wxSetZip(const String& in) {
  wxOpen();
  String d;
  for (size_t i = 0; i < in.length() && d.length() < 5; i++)
    if (isdigit((unsigned char)in[i])) d += in[i];
  if (d.length() != 5) return false;
  if (zipBusy) return false;
  zipPending = d; zipBusy = true;
  wxErr = "Looking up ZIP " + d + "...";
  if (xTaskCreatePinnedToCore(zipTask, "wxzip", 8192, nullptr, 1, nullptr, 1) != pdPASS) {
    zipBusy = false; return false;
  }
  return true;
}
static void wxPush(AsyncWebServerRequest* r);
static void newsPush(AsyncWebServerRequest* r);
bool handleLocationApi(AsyncWebServerRequest* r, const String& url, WebRequestMethod m) {
  if (url == "/api/board/wxdata" && m == HTTP_POST) { wxPush(r); return true; }
  if (url == "/api/board/news" && m == HTTP_POST) { newsPush(r); return true; }
  if (url != "/api/board/location" && url != "/api/board/location/search") return false;
  wxOpen();
  if (url == "/api/board/location/search") {
    String q = r->hasParam("q") ? r->getParam("q")->value() : "";
    q.trim();
    if (q.length() < 2) { sendErr(r, 400, "Type a town, city or ZIP code."); return true; }
    if (!staOK) { sendErr(r, 502, "The board needs your home Wi-Fi (with internet) to look places up."); return true; }
    HTTPClient http; http.setTimeout(8000);
    String u = "http://geocoding-api.open-meteo.com/v1/search?count=6&language=en&format=json&name=" + urlEnc(q);
    if (!http.begin(u)) { sendErr(r, 502, "Couldn't reach the place finder."); return true; }
    int code = http.GET();
    if (code != 200) { http.end(); sendErr(r, 502, String("Couldn't reach the place finder (") + code + ")."); return true; }
    JsonDocument f; JsonObject fe = f["results"][0].to<JsonObject>();
    fe["name"] = true; fe["latitude"] = true; fe["longitude"] = true; fe["admin1"] = true; fe["country"] = true; fe["postcodes"] = true;
    JsonDocument j(&psAlloc);
    DeserializationError e = deserializeJson(j, http.getStream(), DeserializationOption::Filter(f));
    http.end();
    if (e) { sendErr(r, 502, "Unexpected answer from the place finder."); return true; }
    JsonDocument out(&psAlloc); JsonArray a = out.to<JsonArray>();
    for (JsonObject p : j["results"].as<JsonArray>()) {
      JsonObject o = a.add<JsonObject>();
      String nm = p["name"] | "";
      if (!p["admin1"].isNull()) nm += String(", ") + (const char*)p["admin1"];
      if (!p["country"].isNull()) nm += String(", ") + (const char*)p["country"];
      o["place"] = nm; o["lat"] = p["latitude"]; o["lon"] = p["longitude"];
    }
    sendDoc(r, out);
    return true;
  }
  if (m == HTTP_POST) {
    JsonDocument b; parseBody(r, b);
    if (!b["zip"].isNull()) {
      if (!wxSetZip(String(b["zip"] | ""))) { sendErr(r, 400, "Enter a 5-digit ZIP code."); return true; }
    } else if (b["auto"] | false) {
      wxManual = false; wxPlace = ""; wxZip = "";
      wxp.putBool("manual", false); wxp.remove("place"); wxp.remove("zip");
      wxLat = wxLon = NAN; wxp.remove("lat"); wxp.remove("lon"); histAt = 0;   // found again: browser or internet address
    } else {
      float la = b["lat"] | NAN, lo = b["lon"] | NAN;
      if (isnan(la) || isnan(lo) || la < -90 || la > 90 || lo < -180 || lo > 180) { sendErr(r, 400, "That isn't a place on the map."); return true; }
      wxLat = la; wxLon = lo; wxManual = true; wxPlace = String(b["place"] | "").substring(0, 80);
      wxp.putFloat("lat", wxLat); wxp.putFloat("lon", wxLon); wxp.putBool("manual", true); wxp.putString("place", wxPlace);
      histAt = 0; wxKey = ""; curAt = 0; portENTER_CRITICAL(&histMux); histN = 0; portEXIT_CRITICAL(&histMux);   // the new place's
    }
  }
  JsonDocument o;
  if (isnan(wxLat)) { o["lat"] = nullptr; o["lon"] = nullptr; } else { o["lat"] = wxLat; o["lon"] = wxLon; }
  o["place"] = wxPlace; o["manual"] = wxManual; o["zip"] = wxZip;
  o["hours"] = histN; o["error"] = wxErr; o["online"] = staOK;
  if (histAt && histN) o["minutesAgo"] = (millis() - histAt) / 60000;
  sendDoc(r, o);
  return true;
}
const char* wxStatusText() {                        // the screen's graph page, while it has nothing to draw
  if (shelfSafeMode()) return "Safe mode - weather off";
  if (!staOK) return "Needs home Wi-Fi";
  if (wxErr.length()) return wxErr.c_str();
  if (isnan(wxLat)) return "Finding where the board is...";
  return "Getting them...";
}
// The GPS has a fix: the board is exactly here (beats a typed-in ZIP or an internet-address guess).
// Saved when it's moved a kilometre or so, and the weather is fetched for the new place.
void wxFromGps(double lat, double lon) {
  wxOpen();
  bool moved = isnan(wxLat) || fabs(wxLat - lat) > 0.01 || fabs(wxLon - lon) > 0.01;
  wxLat = lat; wxLon = lon;
  if (moved) {
    wxp.putFloat("lat", wxLat); wxp.putFloat("lon", wxLon);
    wxPlace = "From the GPS"; wxp.putString("place", wxPlace);
    if (isnan(wxLat) || histAt) histAt = 0;
  }
}
bool wxLocation(float& lat, float& lon) { lat = wxLat; lon = wxLon; return isfinite(wxLat) && isfinite(wxLon); }
int wxHistoryCopy(float* out, int max, uint32_t* startUtc) {
  portENTER_CRITICAL(&histMux);
  int n = std::min(histN, max);
  memcpy(out, hist + (histN - n), n * sizeof(float));
  if (startUtc) *startUtc = histStart + (histN - n) * 3600;
  portEXIT_CRITICAL(&histMux);
  return n;
}
bool wxOutside(float& tempF, uint32_t& ageMin) {   // current outside temp for the screen
  if (!curAt || !isfinite(curF) || curF < -100 || curF > 160) return false;
  tempF = curF; ageMin = (millis() - curAt) / 60000;
  return true;
}
// No location yet (browsers only share theirs over https, and the board is plain http): guess it
// from the home internet connection's address. Good to a city or so; set it by hand to be exact.
static bool getJson(const String& url, JsonDocument& doc, JsonDocument& filter);
static bool downloadBytes(const String& url, uint8_t** out, size_t* outLen);   // with the radar code below
static bool ipLocate() {
  JsonDocument f; f["success"] = true; f["latitude"] = true; f["longitude"] = true; f["city"] = true; f["region"] = true;
  f["status"] = true; f["lat"] = true; f["lon"] = true; f["regionName"] = true;
  JsonDocument j;
  float la = NAN, lo = NAN; String city, region;
  if (getJson("http://ip-api.com/json/?fields=status,lat,lon,city,regionName", j, f) && String(j["status"] | "") == "success") {
    la = j["lat"]; lo = j["lon"]; city = j["city"] | ""; region = j["regionName"] | "";
  } else if (getJson("https://ipwho.is/", j, f) && (j["success"] | true) && !j["latitude"].isNull()) {
    la = j["latitude"]; lo = j["longitude"]; city = j["city"] | ""; region = j["region"] | "";
  }
  if (isnan(la)) return false;
  wxLat = la; wxLon = lo;
  wxPlace = city + ", " + region + " (from your internet address)";
  wxp.putFloat("lat", wxLat); wxp.putFloat("lon", wxLon); wxp.putString("place", wxPlace);
  return true;
}
// Keep the hours up to now, newest last (from Open-Meteo's hourly time / temperature_2m arrays).
static bool storeHours(JsonArray t, JsonArray v) {
  uint32_t now = (uint32_t)time(nullptr) + 60;
  static float tmp[WX_HOURS]; int n = 0; uint32_t first = 0;
  for (size_t i = 0; i < t.size() && i < v.size(); i++) {
    uint32_t ts = t[i] | 0u;
    if (!ts || ts > now || v[i].isNull() || !isfinite(v[i].as<float>()) || v[i].as<float>() < -100 || v[i].as<float>() > 160) continue;   // past, sane hours only
    if (n == WX_HOURS) { memmove(tmp, tmp + 1, (n - 1) * sizeof(float)); n--; first += 3600; }
    if (!n) first = ts;
    tmp[n++] = v[i].as<float>();
  }
  if (n < 12) return false;
  portENTER_CRITICAL(&histMux);
  memcpy(hist, tmp, n * sizeof(float)); histN = n; histStart = first;
  portEXIT_CRITICAL(&histMux);
  return true;
}

// A GET that copes with https (Open-Meteo sends plain http over to https now, and the board's old
// plain-http requests got a redirect instead of the weather). Runs in its own task: the secure
// connection needs more stack than the web server's.
static int wxLastCode = 0;   // last HTTP/TLS result, shown on the temp card (3.6.72)
static bool getJson(const String& url, JsonDocument& doc, JsonDocument& filter) {
  HTTPClient http; http.setTimeout(12000); http.setUserAgent("TheShelf/1.22 (personal board; AC9HP)");
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  WiFiClientSecure tls; WiFiClient plain;
  bool ok;
  if (url.startsWith("https://")) {
#if !defined(SHELF_P4)                              // P4: TLS memory comes from PSRAM, keep the reserve
    shelfReleaseHeapReserve("TLS fetch");
#endif
    tls.setInsecure(); tls.setHandshakeTimeout(10); ok = http.begin(tls, url); } else ok = http.begin(plain, url);
  if (!ok) { wxLastCode = -100; Serial.printf("[shelf] weather: begin failed %s\n", url.substring(0, 48).c_str()); return false; }
  int code = http.GET(); wxLastCode = code;
  if (code != 200) { char eb[64] = ""; if (url.startsWith("https://")) tls.lastError(eb, sizeof eb);
    Serial.printf("[shelf] weather: %s answered %d tls:%s heap %u internal %u\n", url.substring(0, 48).c_str(), code, eb,
                  (unsigned)ESP.getFreeHeap(), (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    http.end(); return false; }
  // getString, not getStream (3.6.72): HTTPClient's stream does not decode
  // chunked transfer-encoding, so a chunked JSON body parsed as garbage.
  // Bodies here are a few KB; the String frees before the next fetch.
  String body = http.getString(); http.end();
  if (!body.length()) { wxLastCode = -101; Serial.printf("[shelf] weather: empty body from %s\n", url.substring(0, 48).c_str()); return false; }
  DeserializationError e = deserializeJson(doc, body, DeserializationOption::Filter(filter));
  if (e) { wxLastCode = -102; Serial.printf("[shelf] weather: bad JSON from %s (%s, %u bytes)\n", url.substring(0, 48).c_str(), e.c_str(), (unsigned)body.length()); }
  return !e;
}

// A secure (https) connection needs about 40 KB in one piece. A plain ESP32 has no extra memory
// (PSRAM), so it only tries when there's room; otherwise the browser with The Shelf open hands the
// weather and news over instead. Running short here used to restart the board.
static volatile bool newsBusy = false;          // the news task (below) is running
static bool tlsRoom(const char* what) {
#if defined(SHELF_ESP32)
  uint32_t big = ESP.getMaxAllocHeap(), fr = ESP.getFreeHeap();
  if (millis() < 90000 || big < 45000 || fr < 75000) {
    Serial.printf("[shelf] %s: not now (free %u, largest block %u) - a browser with The Shelf open can pass it on\n", what, fr, big);
    return false;
  }
#endif
  return true;
}
static void wxTaskRun(void* arg) {
  if (isnan(wxLat) && !ipLocate()) {
    wxErr = "Couldn't work out where the board is. Set its location below.";
    histAt = millis() - 3000000; histBusy = false; return;
  }
  // Plain http FIRST (3.6.72): api.open-meteo.com answers http directly
  // (verified 200, no redirect), so no TLS handshake competes with the
  // radio stream for internal RAM. https is the fallback.
  char url[300];
  snprintf(url, sizeof url, "http://api.open-meteo.com/v1/forecast?latitude=%.3f&longitude=%.3f&current=temperature_2m,weather_code,is_day&hourly=temperature_2m&past_days=4&forecast_days=1&temperature_unit=fahrenheit&timeformat=unixtime", wxLat, wxLon);
  JsonDocument f; f["hourly"]["time"] = true; f["hourly"]["temperature_2m"] = true;
  f["current"]["temperature_2m"] = true; f["current"]["weather_code"] = true; f["current"]["is_day"] = true;
  JsonDocument j(&psAlloc);
  Serial.printf("[shelf] weather: fetching %.3f,%.3f\n", wxLat, wxLon);
  bool ok = getJson(url, j, f) && storeHours(j["hourly"]["time"], j["hourly"]["temperature_2m"]);
  if (!ok) {   // https fallback
    char u2[300]; snprintf(u2, sizeof u2, "https://api.open-meteo.com/v1/forecast?latitude=%.3f&longitude=%.3f&current=temperature_2m,weather_code,is_day&hourly=temperature_2m&past_days=4&forecast_days=1&temperature_unit=fahrenheit&timeformat=unixtime", wxLat, wxLon);
    JsonDocument j2(&psAlloc);
    if (getJson(u2, j2, f) && storeHours(j2["hourly"]["time"], j2["hourly"]["temperature_2m"])) { j = j2; ok = true; }
  }
  Serial.printf("[shelf] weather: %s (%d hours)\n", ok ? "got it" : "failed", histN);
  if (ok && !j["current"]["temperature_2m"].isNull()) {
    curF = j["current"]["temperature_2m"]; curCode = j["current"]["weather_code"] | -1; curDay = (j["current"]["is_day"] | 1) != 0; curAt = millis() | 1;
  }
  if (ok) wxErr = "";
  else { char eb[80]; snprintf(eb, sizeof eb, "Couldn't get weather (code %d) - retry 1 min", wxLastCode); wxErr = eb; }
  histAt = ok ? millis() | 1 : millis() - 1740000;                  // didn't work: try again in 1 minute (3.6.71)
  histBusy = false;
}
// Task entry: wxTaskRun's locals are destroyed before the task deletes itself (deleting inside leaked them).
static void wxTask(void* arg) { wxTaskRun(arg); vTaskDelete(nullptr); }
void wxHistoryTick() {
  if (shelfSafeMode() || !mem.wx || !staOK || histBusy || newsBusy || time(nullptr) < 1700000000) return;   // one secure fetch at a time
  wxOpen();
  if (histAt && millis() - histAt < 1800000) return;   // refresh outside temp every 30 min
  if (!tlsRoom("weather")) { histAt = millis() - 3300000; return; }           // try again in 5 minutes
  histBusy = true;
  if (xTaskCreatePinnedToCore(wxTask, "wxhist", 16384, nullptr, 1, nullptr, 1) != pdPASS) { histBusy = false; histAt = millis() - 3300000; }
}

// ------------------------------------------------------------ news headlines, for the screen
// The top 6 headlines (NPR, or BBC News if NPR doesn't answer), every 30 minutes on a home Wi-Fi
// with internet, through rss2json (the feed as JSON). A browser with The Shelf open passes them on
// too (POST /api/board/news), the way TidyOS does.
static char news[NEWS_MAX][NEWS_LEN]; static int newsN = 0; static char newsSrc[16] = "";
static uint32_t newsAt = 0;
static portMUX_TYPE newsMux = portMUX_INITIALIZER_UNLOCKED;
// plain ASCII for the screen's fonts: curly quotes, dashes and the like made plain, the rest dropped
static void plainCopy(char* out, size_t max, const char* in) {
  size_t o = 0;
  for (const unsigned char* p = (const unsigned char*)in; *p && o < max - 1; ) {
    if (*p < 0x80) { out[o++] = *p++ == '\n' ? ' ' : p[-1]; continue; }
    const char* rep = nullptr;
    if (p[0] == 0xE2 && p[1] == 0x80) {
      switch (p[2]) { case 0x98: case 0x99: rep = "'"; break; case 0x9C: case 0x9D: rep = "\""; break;
                      case 0x93: case 0x94: rep = "-"; break; case 0xA6: rep = "..."; break; }
      p += 3;
    } else if (p[0] == 0xC2 && p[1] == 0xA0) { rep = " "; p += 2; }
    else { p++; while ((*p & 0xC0) == 0x80) p++; }
    for (const char* r = rep; r && *r && o < max - 1; r++) out[o++] = *r;
  }
  out[o] = 0;
  // &amp; and friends
  String t = out; t.replace("&amp;", "&"); t.replace("&#39;", "'"); t.replace("&quot;", "\""); t.trim();
  snprintf(out, max, "%s", t.c_str());
}
static void newsTaskRun(void* arg) {
  static const char* const FEEDS[][2] = {{"https://flipboard.com/@associatedpress/top-stories-u7govdf1z.rss", "AP News"},
                                         {"https://feeds.npr.org/1001/rss.xml", "NPR"}, {"https://feeds.bbci.co.uk/news/rss.xml", "BBC News"}};
  bool ok = false;
  for (auto& fd : FEEDS) {
    JsonDocument f; f["status"] = true; f["items"][0]["title"] = true;
    JsonDocument j(&psAlloc);
    if (!getJson(String("https://api.rss2json.com/v1/api.json?rss_url=") + urlEnc(fd[0]), j, f)) continue;
    JsonArray it = j["items"];
    if (String(j["status"] | "") != "ok" || it.size() == 0) continue;
    char tmp[NEWS_MAX][NEWS_LEN]; int n = 0;
    Preferences np; int excl = 0;
    if (np.begin("shelfui", true)) { excl = np.getInt("newscat", 0); np.end(); }
    static const char* const CATKW[7][8] = {
      {"trump","biden","congress","senate","election","democrat","republican","politic"},
      {"football","basketball","baseball","nfl","nba","soccer","olympic","championship"},
      {"stock","market","economy","inflation","earnings","wall street","trade","business"},
      {"movie","film","music","celebrity","actor","singer","hollywood","entertainment"},
      {"health","virus","cancer","climate","science","space","nasa","research"},
      {"ukraine","russia","china","israel","gaza","europe","war ","global"},
      {"police","court","shooting","fire ","crash","storm","flood","school"}};
    for (JsonVariant v : it) { if (n == NEWS_MAX) break;
      String title = v["title"] | ""; String low = title; low.toLowerCase();
      bool skip = false;
      for (int c = 0; c < 7 && !skip; c++) if (excl & (1 << c))
        for (auto kw : CATKW[c]) if (low.indexOf(kw) >= 0) { skip = true; break; }
      if (skip) continue;
      plainCopy(tmp[n], NEWS_LEN, title.c_str()); if (tmp[n][0]) n++; }
    if (!n) continue;
    portENTER_CRITICAL(&newsMux);
    memcpy(news, tmp, sizeof tmp); newsN = n; snprintf(newsSrc, sizeof newsSrc, "%s", fd[1]);
    portEXIT_CRITICAL(&newsMux);
    ok = true; break;
  }
  newsAt = ok ? millis() | 1 : millis() - 1500000;                 // didn't work: again in 5 minutes
  newsBusy = false;
}
// Task entry: newsTaskRun's locals are destroyed before the task deletes itself (deleting inside leaked them).
static void newsTask(void* arg) { newsTaskRun(arg); vTaskDelete(nullptr); }
void newsTick() {
  if (shelfSafeMode() || !mem.news || !staOK || newsBusy || histBusy || (newsAt && millis() - newsAt < 1800000)) return;   // (one secure fetch at a time)
  if (!tlsRoom("news")) { newsAt = millis() - 1500000; return; }                            // try again in 5 minutes
  newsBusy = true;
  if (xTaskCreatePinnedToCore(newsTask, "news", 12288, nullptr, 1, nullptr, 1) != pdPASS) { newsBusy = false; newsAt = millis() - 1500000; }
}
int newsCopy(char out[][NEWS_LEN], int max, char* src, size_t srcMax) {
  portENTER_CRITICAL(&newsMux);
  int n = std::min(newsN, max);
  memcpy(out, news, n * NEWS_LEN);
  if (src) snprintf(src, srcMax, "%s", newsSrc);
  portEXIT_CRITICAL(&newsMux);
  return n;
}

// ------------------------------------------------------------ daily slides data
static char histEv[HIST_MAX][HIST_LEN]; static int histEvN = 0;
static char comicTitle[96] = "", comicAlt[320] = ""; static int comicNum = 0;
static uint32_t dailyAt = 0; static volatile bool dailyBusy = false; static int dailyDay = -1;
int historyCopy(char out[][HIST_LEN], int max) {
  portENTER_CRITICAL(&newsMux);
  int n = std::min(histEvN, max); memcpy(out, histEv, n * HIST_LEN);
  portEXIT_CRITICAL(&newsMux); return n;
}
bool comicCopy(char* title, size_t tMax, char* alt, size_t aMax, int* num) {
  portENTER_CRITICAL(&newsMux);
  bool ok = comicNum > 0;
  if (ok) { snprintf(title, tMax, "%s", comicTitle); snprintf(alt, aMax, "%s", comicAlt); *num = comicNum; }
  portEXIT_CRITICAL(&newsMux); return ok;
}
static bool pgClean(const String& t) {   // xkcd is mostly PG; skip the rare salty one
  String l = t; l.toLowerCase();
  for (const char* w : {"fuck","shit","bitch","damn","hell ","bastard","porn","sex "})
    if (l.indexOf(w) >= 0) return false;
  return true;
}
static void dailyTaskRun(void* arg) {
  time_t lt = time(nullptr) + (time_t)shelfTzMin() * 60;
  struct tm tmv; gmtime_r(&lt, &tmv);
  char url[160];
  snprintf(url, sizeof url, "https://en.wikipedia.org/api/rest_v1/feed/onthisday/selected/%02d/%02d", tmv.tm_mon + 1, tmv.tm_mday);
  JsonDocument f; f["selected"][0]["text"] = true; f["selected"][0]["year"] = true;
  JsonDocument j(&psAlloc);
  bool okH = false;
  if (getJson(url, j, f)) {
    char tmp[HIST_MAX][HIST_LEN]; int n = 0;
    for (JsonObject e : j["selected"].as<JsonArray>()) {
      if (n == HIST_MAX) break;
      String line = String((int)(e["year"] | 0)) + ": " + String((const char*)(e["text"] | ""));
      if (line.length() > 8) { plainCopy(tmp[n], HIST_LEN, line.c_str()); if (tmp[n][0]) n++; }
    }
    if (n) { portENTER_CRITICAL(&newsMux); memcpy(histEv, tmp, sizeof tmp); histEvN = n; portEXIT_CRITICAL(&newsMux); okH = true; }
  }
  bool okC = false;
  JsonDocument cf; cf["title"] = true; cf["alt"] = true; cf["num"] = true; cf["safe_title"] = true;
  JsonDocument cj(&psAlloc);
  if (getJson("https://xkcd.com/info.0.json", cj, cf)) {
    String title = cj["safe_title"] | (cj["title"] | "");
    String alt = cj["alt"] | "";
    if (title.length() && pgClean(title) && pgClean(alt)) {
      portENTER_CRITICAL(&newsMux);
      plainCopy(comicTitle, sizeof comicTitle, title.c_str());
      plainCopy(comicAlt, sizeof comicAlt, alt.c_str());
      comicNum = cj["num"] | 0;
      portEXIT_CRITICAL(&newsMux); okC = comicNum > 0;
    } else Serial.println("[shelf] xkcd skipped (PG filter)");
  }
  Serial.printf("[shelf] daily: history %s, xkcd %s\n", okH ? "ok" : "failed", okC ? "ok" : "failed");
  dailyAt = (okH || okC) ? millis() | 1 : millis() - 3300000;   // retry in 30 min on failure
  if (okH && okC) dailyDay = tmv.tm_yday;
  dailyBusy = false;
}
// Task entry: dailyTaskRun's locals are destroyed before the task deletes itself (deleting inside leaked them).
static void dailyTask(void* arg) { dailyTaskRun(arg); vTaskDelete(nullptr); }

// ------------------------------------------------------------ Sunday comic
// A real Sunday cartoon page: Winsor McCay's Little Nemo in Slumberland
// (1905-1914, public domain) from Wikimedia Commons' Category:Little_Nemo.
// One page per week (ISO week picks from the category's portrait JPEGs),
// downloaded as a 1024px thumbnail and cached on the card, so the Comic
// app shows the artwork itself - unlike Joke of the Day (xkcd title+alt).
#define SUNDAY_PATH "/.shelf/sunday-comic.jpg"
static volatile bool sundayBusy = false;
static int sundayWeekKey() {
  time_t lt = time(nullptr) + (time_t)shelfTzMin() * 60;
  struct tm tmv; gmtime_r(&lt, &tmv);
  char b[16]; strftime(b, sizeof b, "%G%V", &tmv);   // ISO year+week
  return atoi(b);
}
bool sundayComicBusy() { return sundayBusy; }
bool sundayComicReady(char* title, size_t tMax) {
  FsGuard g;
  File f = store->open(SUNDAY_PATH, FILE_READ);
  bool ok = f && f.size() > 10000;
  if (f) f.close();
  if (ok && title && tMax) {
    Preferences pr; String s;
    if (pr.begin("comic", true)) { s = pr.getString("title", ""); pr.end(); }
    snprintf(title, tMax, "%s", s.length() ? s.c_str() : "Little Nemo in Slumberland");
  }
  return ok;
}
static void sundayTaskRun(void* arg) {
  int week = sundayWeekKey();
  JsonDocument f;
  f["query"]["pages"][0]["title"] = true;
  f["query"]["pages"][0]["imageinfo"][0]["thumburl"] = true;
  f["query"]["pages"][0]["imageinfo"][0]["width"] = true;
  f["query"]["pages"][0]["imageinfo"][0]["height"] = true;
  f["query"]["pages"][0]["imageinfo"][0]["mime"] = true;
  JsonDocument j(&psAlloc);
  String url = "https://commons.wikimedia.org/w/api.php?action=query&format=json&generator=categorymembers"
               "&gcmtitle=Category:Little_Nemo&gcmtype=file&gcmlimit=50&prop=imageinfo"
               "&iiprop=url%7Csize%7Cmime&iiurlwidth=1024";
  std::vector<std::pair<String, String>> pages;   // title, thumburl
  if (getJson(url, j, f)) {
    for (JsonObject pg : j["query"]["pages"].as<JsonArray>()) {
      JsonObject ii = pg["imageinfo"][0];
      String mime = ii["mime"] | "", thumb = ii["thumburl"] | "", title = pg["title"] | "";
      int w = ii["width"] | 0, h = ii["height"] | 0;
      if (mime == "image/jpeg" && thumb.length() && w >= 500 && h > w)   // portrait Sunday pages only
        pages.push_back({title, thumb});
    }
  }
  bool ok = false;
  if (!pages.empty()) {
    auto& pick = pages[week % (int)pages.size()];
    uint8_t* b = nullptr; size_t n = 0;
    if (downloadBytes(pick.second, &b, &n) && n > 10000 &&
        b[0] == 0xFF && b[1] == 0xD8 && b[n - 2] == 0xFF && b[n - 1] == 0xD9) {
      FsGuard g; mkdirs("/.shelf");
      File out = store->open(SUNDAY_PATH ".part", FILE_WRITE);
      if (out) { ok = out.write(b, n) == n; out.close(); }
      if (ok) { store->remove(SUNDAY_PATH); ok = store->rename(SUNDAY_PATH ".part", SUNDAY_PATH); }
      if (!ok) store->remove(SUNDAY_PATH ".part");
      if (ok) {
        String title = pick.first;
        if (title.startsWith("File:")) title = title.substring(5);
        int dot = title.lastIndexOf('.'); if (dot > 0) title = title.substring(0, dot);
        title.replace("_", " ");
        Preferences pr;
        if (pr.begin("comic", false)) { pr.putInt("week", week); pr.putString("title", title); pr.end(); }
        Serial.printf("[comic] Sunday page %s (%u bytes, week %d)\n", title.c_str(), (unsigned)n, week);
      }
    }
    free(b);
  }
  if (!ok) Serial.println("[comic] Sunday page fetch failed (cached page, if any, stays)");
  sundayBusy = false;
}
// Task entry: sundayTaskRun's locals are destroyed before the task deletes itself (deleting inside leaked them).
static void sundayTask(void* arg) { sundayTaskRun(arg); vTaskDelete(nullptr); }
void sundayComicStart() {
  if (sundayBusy || !staOK || time(nullptr) < 1700000000) return;
  Preferences pr; int have = 0;
  if (pr.begin("comic", true)) { have = pr.getInt("week", 0); pr.end(); }
  char title[8];
  if (have == sundayWeekKey() && sundayComicReady(title, sizeof title)) return;   // this week's page cached
  if (!tlsRoom("comic")) return;
  sundayBusy = true;
  if (xTaskCreatePinnedToCore(sundayTask, "comic", 16384, nullptr, 1, nullptr, 1) != pdPASS) sundayBusy = false;
}

void dailyTick() {
  if (shelfSafeMode() || !staOK || dailyBusy || histBusy || newsBusy || time(nullptr) < 1700000000) return;
  time_t lt = time(nullptr) + (time_t)shelfTzMin() * 60;
  struct tm tmv; gmtime_r(&lt, &tmv);
  if (dailyDay == tmv.tm_yday) return;                          // got today's already
  if (dailyAt && millis() - dailyAt < 3600000) return;
  if (!tlsRoom("daily")) { dailyAt = millis() - 3300000; return; }
  dailyBusy = true;
  if (xTaskCreatePinnedToCore(dailyTask, "daily", 16384, nullptr, 1, nullptr, 1) != pdPASS) { dailyBusy = false; dailyAt = millis() - 3300000; }
}

// a browser passing on what it fetched: {titles:[...], source}
static void newsPush(AsyncWebServerRequest* r) {
  JsonDocument b(&psAlloc);
  if (!parseBody(r, b) || !b["titles"].is<JsonArray>()) return sendErr(r, 400, "Invalid request");
  char tmp[NEWS_MAX][NEWS_LEN]; int n = 0;
  for (JsonVariant v : b["titles"].as<JsonArray>()) { if (n == NEWS_MAX) break; plainCopy(tmp[n], NEWS_LEN, v | ""); if (tmp[n][0]) n++; }
  if (n) {
    portENTER_CRITICAL(&newsMux);
    memcpy(news, tmp, sizeof tmp); newsN = n; snprintf(newsSrc, sizeof newsSrc, "%s", (const char*)(b["source"] | "News"));
    portEXIT_CRITICAL(&newsMux);
    newsAt = millis() | 1;
  }
  sendJson(r, 200, "{\"ok\":true}");
}


// ------------------------------------------------------------ NWS alerts + RainViewer radar
static char alertEvent[80] = "", alertHead[240] = "", alertSev[24] = "", alertId[96] = "";
static volatile bool alertIsNew = false;
static uint32_t alertAt = 0; static volatile bool alertBusy = false;
bool alertCopy(char* e, size_t eMax, char* h, size_t hMax, char* sev, size_t sMax) {
  portENTER_CRITICAL(&newsMux);
  bool ok = alertEvent[0] != 0;
  if (ok) { snprintf(e, eMax, "%s", alertEvent); snprintf(h, hMax, "%s", alertHead); snprintf(sev, sMax, "%s", alertSev); }
  portEXIT_CRITICAL(&newsMux); return ok;
}
bool alertNew() { return alertIsNew; }
void alertAck() { alertIsNew = false; }
static void alertTaskRun(void* arg) {
  float lat, lon;
  if (!wxLocation(lat, lon)) { lat = 39.77f; lon = -86.16f; }   // Indianapolis fallback
  char url[200];
  snprintf(url, sizeof url, "https://api.weather.gov/alerts/active?point=%.3f,%.3f", lat, lon);
  JsonDocument f; f["features"][0]["id"] = true;
  f["features"][0]["properties"]["event"] = true;
  f["features"][0]["properties"]["headline"] = true;
  f["features"][0]["properties"]["severity"] = true;
  JsonDocument j(&psAlloc);
  if (getJson(url, j, f) && j["features"].size() > 0) {
    JsonObject pr = j["features"][0]["properties"];
    String id = j["features"][0]["id"] | "";
    portENTER_CRITICAL(&newsMux);
    bool isNew = id.length() && id != alertId;
    snprintf(alertId, sizeof alertId, "%s", id.c_str());
    plainCopy(alertEvent, sizeof alertEvent, pr["event"] | "");
    plainCopy(alertHead, sizeof alertHead, pr["headline"] | "");
    snprintf(alertSev, sizeof alertSev, "%s", (const char*)(pr["severity"] | ""));
    portEXIT_CRITICAL(&newsMux);
    Preferences wp; bool enabled = true;
    if (wp.begin("shelfui", true)) { enabled = wp.getBool("wxalert", true); wp.end(); }
    String sev = alertSev;
    if (isNew && enabled && (sev == "Severe" || sev == "Extreme" || sev == "Moderate")) {
      alertIsNew = true;
      Serial.printf("[wx] ALERT %s (%s): %s\n", alertEvent, alertSev, alertHead);
    }
  } else {
    portENTER_CRITICAL(&newsMux); alertEvent[0] = 0; alertId[0] = 0; portEXIT_CRITICAL(&newsMux);
  }
  alertAt = millis() | 1; alertBusy = false;
}
// Task entry: alertTaskRun's locals are destroyed before the task deletes itself (deleting inside leaked them).
static void alertTask(void* arg) { alertTaskRun(arg); vTaskDelete(nullptr); }
void alertTick() {
  if (!staOK || alertBusy || histBusy || newsBusy || dailyBusy) return;
  if (alertAt && millis() - alertAt < 600000) return;            // every 10 min
  if (!tlsRoom("alerts")) { alertAt = millis() - 300000; return; }
  alertBusy = true;
  if (xTaskCreatePinnedToCore(alertTask, "wxalert", 16384, nullptr, 1, nullptr, 1) != pdPASS) { alertBusy = false; alertAt = millis() - 300000; }
}
// RainViewer public API (free personal use, attribution shown on screen): past frames, PNG tiles
#define RADAR_FRAMES 6
static uint8_t* radarPng[RADAR_FRAMES] = {0};
static size_t radarLen[RADAR_FRAMES] = {0};
static uint32_t radarWhen[RADAR_FRAMES] = {0};
static volatile int radarN = 0; static volatile bool radarBusy = false;
static uint8_t* radarBasePng = nullptr; static size_t radarBaseLen = 0;
static int radarCx = 128, radarCy = 128;   // weather location inside the tile, px
bool radarBase(const uint8_t** buf, size_t* len, int* cx, int* cy) {
  if (!radarBasePng) return false;
  *buf = radarBasePng; *len = radarBaseLen; *cx = radarCx; *cy = radarCy; return true;
}
int radarCount() { return radarN; }
bool radarFrame(int i, const uint8_t** buf, size_t* len, uint32_t* when) {
  if (i < 0 || i >= radarN || !radarPng[i]) return false;
  *buf = radarPng[i]; *len = radarLen[i]; *when = radarWhen[i]; return true;
}
// PSRAM sink: writeToStream de-chunks; the raw stream does not (see p4_ham).
struct RadarSink : Stream {
  uint8_t* b = nullptr; size_t len = 0, cap = 0; bool oom = false;
  size_t write(uint8_t c) override { return write(&c, 1); }
  size_t write(const uint8_t* data, size_t n) override {
    if (len + n > 1536 * 1024) { oom = true; return 0; }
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
static bool downloadBytes(const String& url, uint8_t** out, size_t* outLen) {
  HTTPClient http; http.setTimeout(12000); http.setUserAgent("TheShelf/1.22 (personal board; AC9HP)");
  WiFiClientSecure tls; tls.setInsecure(); tls.setHandshakeTimeout(10);
  if (!http.begin(tls, url)) return false;
  int code = http.GET();
  if (code != 200) { Serial.printf("[radar] %s -> %d\n", url.substring(0, 60).c_str(), code); http.end(); return false; }
  RadarSink sink;
  int wrote = http.writeToStream(&sink);
  http.end();
  if (sink.oom || wrote <= 0 || sink.len != (size_t)wrote) { free(sink.b); return false; }
  *out = sink.b; *outLen = sink.len; return true;
}
static void radarTaskRun(void* arg) {
  float lat, lon;
  if (!wxLocation(lat, lon)) { lat = 39.77f; lon = -86.16f; }
  JsonDocument f; f["host"] = true; f["radar"]["past"][0]["time"] = true; f["radar"]["past"][0]["path"] = true;
  JsonDocument j(&psAlloc);
  int got = 0;
  if (getJson("https://api.rainviewer.com/public/weather-maps.json", j, f)) {
    String host = j["host"] | "https://tilecache.rainviewer.com";
    JsonArray past = j["radar"]["past"];
    int start = past.size() > RADAR_FRAMES ? past.size() - RADAR_FRAMES : 0;
    const int Z = 7;
    double fx = (lon + 180.0) / 360.0 * (1 << Z);
    double latR = lat * M_PI / 180.0;
    double fy = (1.0 - log(tan(latR) + 1.0 / cos(latR)) / M_PI) / 2.0 * (1 << Z);
    int tx = (int)fx, ty = (int)fy;
    radarCx = (int)((fx - tx) * 256); radarCy = (int)((fy - ty) * 256);
    // Basemap under the radar (RainViewer tiles are transparent precip only,
    // so without this the panel was a blank plate). CARTO light tiles,
    // OpenStreetMap data; attribution shown on screen. Cached on the SD
    // card at /Radar/base_<z>_<x>_<y>.png: loaded from card when present
    // (validated PNG magic + size, bad cache removed), downloaded and
    // saved on a miss. Moving/ZIP change = a different tile file.
    { char cachePath[64];
      snprintf(cachePath, sizeof cachePath, "/Radar/osm_%d_%d_%d.png", Z, tx, ty);
      uint8_t* b = nullptr; size_t n = 0; bool fromCard = false;
      if (store->exists(cachePath)) {
        File cf = store->open(cachePath, FILE_READ);
        if (cf) {
          size_t sz = cf.size();
          if (sz > 100 && sz < 512 * 1024) {
            b = (uint8_t*)heap_caps_malloc(sz, MALLOC_CAP_SPIRAM);
            if (b && cf.read(b, sz) == sz && !memcmp(b, "\x89PNG", 4)) { n = sz; fromCard = true; }
            else { free(b); b = nullptr; }
          }
          cf.close();
        }
        if (!fromCard) { store->remove(cachePath); Serial.printf("[radar] basemap cache %s bad, removed\n", cachePath); }
      }
      if (!b) {
        char url[160];
        snprintf(url, sizeof url, "https://tile.openstreetmap.org/%d/%d/%d.png", Z, tx, ty);
        if (downloadBytes(url, &b, &n)) {
          mkdirs("/Radar");
          File cf = store->open(cachePath, FILE_WRITE);
          if (cf) { size_t w = cf.write(b, n); cf.close();
            Serial.printf("[radar] basemap cached to %s (%u/%u bytes)\n", cachePath, (unsigned)w, (unsigned)n);
            if (w != n) store->remove(cachePath);
          }
        }
      }
      if (b) {
        if (radarBasePng) free(radarBasePng);
        radarBasePng = b; radarBaseLen = n;
        Serial.printf("[radar] basemap tile %d/%d/%d (%u bytes, %s)\n", Z, tx, ty, (unsigned)n,
                      fromCard ? "SD cache" : "downloaded");
      } else Serial.println("[radar] basemap tile failed");
    }
    for (size_t i = start; i < past.size() && got < RADAR_FRAMES; i++) {
      String path = past[i]["path"] | "";
      if (!path.length()) continue;
      char url[320];
      snprintf(url, sizeof url, "%s%s/256/%d/%d/%d/2/1_1.png", host.c_str(), path.c_str(), Z, tx, ty);
      uint8_t* b = nullptr; size_t n = 0;
      if (downloadBytes(url, &b, &n)) {
        if (radarPng[got]) free(radarPng[got]);
        radarPng[got] = b; radarLen[got] = n; radarWhen[got] = past[i]["time"] | 0u; got++;
      }
    }
  }
  radarN = got;
  Serial.printf("[radar] %d frames\n", got);
  radarBusy = false;
}
// Task entry: radarTaskRun's locals are destroyed before the task deletes itself (deleting inside leaked them).
static void radarTask(void* arg) { radarTaskRun(arg); vTaskDelete(nullptr); }
void radarStart() {
  if (radarBusy || !staOK) return;
  radarBusy = true;
  if (xTaskCreatePinnedToCore(radarTask, "radar", 16384, nullptr, 1, nullptr, 1) != pdPASS) radarBusy = false;
}

// ------------------------------------------------------------ Weather (Open-Meteo, cached 10 minutes)
static String wxData; static uint32_t wxAt = 0;
static void weather(AsyncWebServerRequest* r) {
  double lat = r->hasParam("lat") ? r->getParam("lat")->value().toDouble() : NAN;
  double lon = r->hasParam("lon") ? r->getParam("lon")->value().toDouble() : NAN;
  if (r->hasParam("lat") && r->hasParam("lon") && !isnan(lat) && !isnan(lon)) wxRemember(lat, lon);
  // The weather comes from the hourly fetch (wxTask) or from a browser that fetched it for the
  // board (POST /api/board/wxdata); answering doesn't go out to the internet itself.
  if (!curAt || millis() - curAt > 2UL * 3600 * 1000 || isnan(curF)) {
    if (!histBusy && (!histAt || millis() - histAt > 300000)) histAt = 0;   // fetch soon
    return sendErr(r, 503, "The board hasn't got the weather yet.");
  }
  struct W { int c; const char* l; const char* i; };
  static const W wmo[] = {{0,"Clear sky","☀️"},{1,"Mainly clear","\U0001F324️"},{2,"Partly cloudy","⛅"},{3,"Overcast","☁️"},
    {45,"Fog","\U0001F32B️"},{48,"Freezing fog","\U0001F32B️"},{51,"Light drizzle","\U0001F326️"},{53,"Drizzle","\U0001F326️"},
    {55,"Heavy drizzle","\U0001F327️"},{56,"Light freezing drizzle","\U0001F327️"},{57,"Freezing drizzle","\U0001F327️"},
    {61,"Light rain","\U0001F327️"},{63,"Rain","\U0001F327️"},{65,"Heavy rain","\U0001F327️"},{66,"Light freezing rain","\U0001F327️"},
    {67,"Freezing rain","\U0001F327️"},{71,"Light snow","\U0001F328️"},{73,"Snow","\U0001F328️"},{75,"Heavy snow","❄️"},
    {77,"Snow grains","\U0001F328️"},{80,"Light rain showers","\U0001F326️"},{81,"Rain showers","\U0001F327️"},
    {82,"Heavy rain showers","⛈️"},{85,"Light snow showers","\U0001F328️"},{86,"Heavy snow showers","❄️"},
    {95,"Thunderstorm","⛈️"},{96,"Thunderstorm with hail","⛈️"},{99,"Severe thunderstorm","⛈️"}};
  const char* label = "Unknown"; const char* icon = "\U0001F321️";
  for (auto& w : wmo) if (w.c == curCode) { label = w.l; icon = w.i; }
  if (curCode <= 1 && !curDay) icon = "\U0001F319";                          // clear at night: the moon
  JsonDocument out;
  out["tempF"] = (int)lroundf(curF); out["tempC"] = (int)lroundf((curF - 32) * 5 / 9);
  out["condition"] = label; out["icon"] = icon; out["isDay"] = curDay;
  sendDoc(r, out);
}
// A browser that fetched the weather (over https, which it can and the old board code couldn't)
// hands it to the board: {lat, lon, place, time:[unix...], temp:[°F...], now:{f, code, day}}
static void wxPush(AsyncWebServerRequest* r) {
  JsonDocument b(&psAlloc);
  if (!parseBody(r, b)) return sendErr(r, 400, "Invalid request");
  wxOpen();
  float la = b["lat"] | NAN, lo = b["lon"] | NAN;
  if (!wxManual && !isnan(la) && !isnan(lo) && (isnan(wxLat) || fabsf(wxLat - la) > 0.05f || fabsf(wxLon - lo) > 0.05f)) {
    wxLat = la; wxLon = lo; wxp.putFloat("lat", wxLat); wxp.putFloat("lon", wxLon);
    String pl = b["place"] | ""; if (pl.length()) { wxPlace = pl + " (from your internet address)"; wxp.putString("place", wxPlace); }
  }
  if (b["time"].is<JsonArray>() && storeHours(b["time"], b["temp"])) { histAt = millis() | 1; wxErr = ""; }
  if (!b["now"]["f"].isNull() && isfinite(b["now"]["f"].as<float>())) { curF = b["now"]["f"]; curCode = b["now"]["code"] | -1; curDay = (b["now"]["day"] | 1) != 0; curAt = millis() | 1; }
  sendJson(r, 200, "{\"ok\":true}");
}

// ------------------------------------------------------------ router
bool handleToolsApi(AsyncWebServerRequest* r, const String& url, WebRequestMethod m) {
  if (handleLocationApi(r, url, m)) return true;
  for (int i = 0; COLLECTIONS[i]; i++) {
    String base = String("/api/") + COLLECTIONS[i];
    if (url == base) return collection(r, COLLECTIONS[i], "", m);
    if (url.startsWith(base + "/")) {
      String id = url.substring(base.length() + 1);
      if (String(COLLECTIONS[i]) == "sheets" && id == "import") { sendErr(r, 501, "Importing spreadsheet files needs The Shelf on a computer. You can still make sheets here."); return true; }
      return collection(r, COLLECTIONS[i], id, m);
    }
  }
  if (url == "/api/drawings") return drawings(r, "", m);
  if (url.startsWith("/api/drawings/")) return drawings(r, url.substring(14), m);
  if (url.startsWith("/api/portal")) return portal(r, url, m);

  if (url == "/api/visitors") {
    if (m == HTTP_DELETE) { store->remove(VISITORS_FILE); sendJson(r, 200, "{\"cleared\":true}"); return true; }
    JsonDocument v(&psAlloc); loadJsonFile(VISITORS_FILE, v);
    std::vector<JsonObject> list; for (JsonPair kv : v.as<JsonObject>()) list.push_back(kv.value().as<JsonObject>());
    std::sort(list.begin(), list.end(), [](JsonObject a, JsonObject b) { return (a["lastSeenAt"] | 0ULL) > (b["lastSeenAt"] | 0ULL); });
    JsonDocument out(&psAlloc); JsonArray a = out.to<JsonArray>(); for (auto& o : list) a.add(o);
    sendDoc(r, out); return true;
  }
  if (url == "/api/weather") { weather(r); return true; }

  // ---- settings The Shelf's page reads. On the board everyone on your Wi-Fi can use it,
  //      like Heltec Shelf Lite; there's no "host computer" to sit at, so every visitor
  //      is treated as the host (the host-only switches are hidden by board.css).
  if (url == "/api/auth/status") {
    sendJson(r, 200, "{\"isLocal\":true,\"protectionEnabled\":false,\"secureMode\":false,\"loggedIn\":false,\"username\":null,\"role\":\"write\"}");
    return true;
  }
  if (url == "/api/auth/mode" && m == HTTP_GET) { sendJson(r, 200, "{\"secureMode\":false}"); return true; }
  if (url.startsWith("/api/auth/")) { sendErr(r, 403, "Accounts aren't available on this board -- anyone on your home Wi-Fi can use it."); return true; }
  if (url == "/api/power") { if (m == HTTP_GET) sendJson(r, 200, "{\"on\":true}"); else sendErr(r, 403, "The board is always on. Unplug it to turn it off."); return true; }
  if (url == "/api/localhost-only") { if (m == HTTP_GET) sendJson(r, 200, "{\"localhostOnly\":false}"); else sendErr(r, 403, "Not available on the board."); return true; }
  if (url == "/api/open-write-access") { if (m == HTTP_GET) sendJson(r, 200, "{\"openWriteAccess\":true}"); else sendErr(r, 403, "On the board, anyone on your Wi-Fi can already make changes."); return true; }
  if (url == "/api/network-info") {
    sendJson(r, 200, "{\"ips\":[\"" + hostName + ".local\"],\"port\":80,\"ip\":\"" + currentIP() + "\"}");
    return true;
  }
  if (url.startsWith("/api/backup")) { sendErr(r, 501, "Backups aren't available on the board -- copy the microSD card to your computer instead. Everything is in normal folders, with The Shelf's own data in the hidden .shelf folder."); return true; }
  if (url.startsWith("/api/ai/")) { sendErr(r, 501, "The AI assistant needs The Shelf on a computer."); return true; }
  if (url.startsWith("/api/imagine")) {
    if (url == "/api/imagine/status") { sendJson(r, 200, "{\"hasKey\":false,\"canManageKey\":false}"); return true; }
    sendErr(r, 501, "Create with AI needs The Shelf on a computer."); return true;
  }
  if (url.startsWith("/api/bigfiles")) {
    if (url == "/api/bigfiles" && m == HTTP_GET) { sendJson(r, 200, "[]"); return true; }
    sendErr(r, 501, "Big Transfer isn't available on the board. Use the normal shelves (up to 4 GB per file)."); return true;
  }
  if (url.startsWith("/api/vnc/")) { sendErr(r, 501, "Remote desktop (VNC) needs The Shelf on a computer."); return true; }
  return false;
}

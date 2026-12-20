// eQSL graphics download, per https://www.eqsl.cc/qslcard/GeteQSL.txt and
// DownloadInBox.txt: own cards only, graphics generated on the fly, so pace
// requests slower than 6 per minute (11 s apart here) and skip existing files.
// Credentials live in NVS ("eqsl" namespace) and are never logged; request
// URLs containing the password are never printed.
#if defined(SHELF_P4)
#include "shelf.h"
#include "p4_eqsl.h"
#include <WiFiClientSecure.h>
#include <Preferences.h>

static volatile bool s_run = false, s_stop = false;
static String s_status = "eQSL: idle";
bool eqslDownloading() { return s_run; }
String eqslStatus() { return s_status; }
void eqslStopDownload() { s_stop = true; }

static String urlEnc(const String& s) {
  String o; const char* hex = "0123456789ABCDEF";
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (isalnum((uint8_t)c) || c == '-' || c == '_' || c == '.' || c == '~') o += c;
    else { o += '%'; o += hex[(uint8_t)c >> 4]; o += hex[(uint8_t)c & 15]; }
  }
  return o;
}
// HTTPS GET to www.eqsl.cc; body capped. Returns HTTP code or -1.
static int httpsGet(const String& path, String& body, size_t cap) {
  WiFiClientSecure c;
  c.setInsecure();   // no CA bundle on device; TLS still encrypts credentials
  c.setTimeout(20000);
  if (!c.connect("www.eqsl.cc", 443)) return -1;
  c.printf("GET %s HTTP/1.0\r\nHost: www.eqsl.cc\r\nUser-Agent: TheShelf/1.22 (AC9HP)\r\n\r\n", path.c_str());
  String line = c.readStringUntil('\n');
  int code = line.substring(9, 12).toInt();
  while (c.connected()) { line = c.readStringUntil('\n'); if (line.length() <= 1) break; }
  body = "";
  uint8_t buf[2048];
  while (c.connected() || c.available()) {
    int n = c.read(buf, sizeof buf);
    if (n > 0) { if (body.length() + n > cap) return -2; body.concat((char*)buf, n); }
    else if (!c.connected()) break;
    else delay(10);
  }
  return code;
}
static bool httpsGetFile(const String& url, const String& dest) {
  // url: https://www.eqsl.cc/... or http://... (image link from GeteQSL page)
  bool https = url.startsWith("https://");
  String rest = url.substring(https ? 8 : 7);
  int sl = rest.indexOf('/'); if (sl < 0) return false;
  String host = rest.substring(0, sl), path = rest.substring(sl);
  WiFiClientSecure tls; WiFiClient plain; WiFiClient* c = https ? (WiFiClient*)&tls : &plain;
  if (https) tls.setInsecure();
  c->setTimeout(20000);
  if (!c->connect(host.c_str(), https ? 443 : 80)) return false;
  c->printf("GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: TheShelf/1.22 (AC9HP)\r\n\r\n", path.c_str(), host.c_str());
  String line = c->readStringUntil('\n');
  if (line.indexOf("200") < 0) return false;
  while (c->connected()) { line = c->readStringUntil('\n'); if (line.length() <= 1) break; }
  File f = store->open(dest, "w");
  if (!f) return false;
  uint8_t buf[4096]; size_t total = 0; bool jpeg = false;
  while (c->connected() || c->available()) {
    int n = c->read(buf, sizeof buf);
    if (n > 0) {
      if (total == 0) jpeg = n > 2 && buf[0] == 0xFF && buf[1] == 0xD8;
      f.write(buf, n); total += n;
      if (total > 8 * 1024 * 1024) break;
    } else if (!c->connected()) break;
    else delay(10);
  }
  f.close();
  if (!jpeg || total < 1000) { store->remove(dest); return false; }
  return true;
}
static String adifField(const String& rec, const char* name) {
  String tag = String("<") + name + ":";
  int i = rec.indexOf(tag); if (i < 0) return "";
  int gt = rec.indexOf('>', i); if (gt < 0) return "";
  int len = rec.substring(i + tag.length(), gt).toInt();
  return rec.substring(gt + 1, gt + 1 + len);
}
static String findHref(const String& html, const char* needle) {
  int i = html.indexOf(needle); if (i < 0) return "";
  int a = html.lastIndexOf("href", i); if (a < 0) a = html.lastIndexOf("HREF", i);
  if (a < 0) return "";
  int q1 = html.indexOf('"', a); if (q1 < 0) q1 = html.indexOf('\'', a);
  if (q1 < 0) return "";
  char q = html[q1];
  int q2 = html.indexOf(q, q1 + 1); if (q2 < 0) return "";
  return html.substring(q1 + 1, q2);
}

static void eqslTask(void*) {
  s_run = true; s_stop = false;
  Preferences pr; String user, pass;
  if (pr.begin("eqsl", true)) { user = pr.getString("call", ""); pass = pr.getString("pass", ""); pr.end(); }
  if (!user.length() || !pass.length()) { s_status = "eQSL: set callsign + password in Settings"; s_run = false; vTaskDelete(nullptr); return; }
  mkdirs("/Pictures/eQSL");
  s_status = "eQSL: fetching inbox list...";
  String body;
  String path = "/qslcard/DownloadInBox.cfm?UserName=" + urlEnc(user) + "&Password=" + urlEnc(pass);
  int code = httpsGet(path, body, 512 * 1024);
  String adiUrl = findHref(body, ".adi");
  if (adiUrl.isEmpty()) adiUrl = findHref(body, ".ADI");
  if (code != 200 || adiUrl.isEmpty()) {
    s_status = "eQSL: inbox failed (check credentials)";
    Serial.printf("[eqsl] inbox HTTP %d, no ADIF link\n", code);
    s_run = false; vTaskDelete(nullptr); return;
  }
  if (!adiUrl.startsWith("http")) adiUrl = "https://www.eqsl.cc" + (adiUrl.startsWith("/") ? adiUrl : "/" + adiUrl);
  // fetch ADIF via file helper to temp, then read
  String adif;
  {
    String p = adiUrl.substring(adiUrl.indexOf('/', 8));
    if (httpsGet(p, adif, 4 * 1024 * 1024) != 200) {
      s_status = "eQSL: ADIF download failed"; s_run = false; vTaskDelete(nullptr); return;
    }
  }
  int total = 0, got = 0, skipped = 0, failed = 0;
  int pos = 0;
  while (!s_stop) {
    int eor = adif.indexOf("<EOR>", pos); if (eor < 0) eor = adif.indexOf("<eor>", pos);
    if (eor < 0) break;
    String rec = adif.substring(pos, eor); pos = eor + 5;
    String call = adifField(rec, "CALL"), date = adifField(rec, "QSO_DATE"),
           time = adifField(rec, "TIME_ON"), band = adifField(rec, "BAND"), mode = adifField(rec, "MODE");
    if (!call.length() || date.length() < 8 || time.length() < 4) continue;
    total++;
    String safe = call; safe.replace("/", "-");
    String dest = "/Pictures/eQSL/" + safe + "_" + date + "_" + time.substring(0, 4) + "_" + band + "_" + mode + ".jpg";
    if (store->exists(dest)) { skipped++; continue; }
    s_status = "eQSL: " + String(got + skipped + failed + 1) + " " + call + " (paced 11s/card)";
    String gp = "/qslcard/GeteQSL.cfm?Username=" + urlEnc(user) + "&Password=" + urlEnc(pass) +
                "&CallsignFrom=" + urlEnc(call) +
                "&QSOYear=" + date.substring(0, 4) + "&QSOMonth=" + date.substring(4, 6) +
                "&QSODay=" + date.substring(6, 8) + "&QSOHour=" + time.substring(0, 2) +
                "&QSOMinute=" + time.substring(2, 4) + "&QSOBand=" + urlEnc(band) +
                "&QSOMode=" + urlEnc(mode);
    String page;
    int gc = httpsGet(gp, page, 256 * 1024);
    String img = findHref(page, ".jpg");
    if (img.isEmpty()) img = findHref(page, ".JPG");
    bool ok = false;
    if (gc == 200 && img.length()) {
      if (!img.startsWith("http")) img = "https://www.eqsl.cc" + (img.startsWith("/") ? img : "/" + img);
      ok = httpsGetFile(img, dest);
    }
    if (ok) got++; else { failed++; Serial.printf("[eqsl] card failed %s HTTP %d\n", call.c_str(), gc); }
    // eQSL spec: slower than 6 graphics/minute
    for (int i = 0; i < 110 && !s_stop; i++) delay(100);
  }
  s_status = "eQSL: done " + String(got) + " new, " + String(skipped) + " already had, " +
             String(failed) + " failed of " + String(total);
  Serial.printf("[eqsl] %s\n", s_status.c_str());
  s_run = false;
  vTaskDelete(nullptr);
}
void eqslStartDownload() {
  if (s_run) { eqslStopDownload(); return; }
  xTaskCreatePinnedToCore(eqslTask, "eqsl", 12288, nullptr, 2, nullptr, 0);
}
#endif

// eQSL graphics download, per https://www.eqsl.cc/qslcard/GeteQSL.txt and
// DownloadInBox.txt: own cards only, graphics generated on the fly, so pace
// requests slower than 6 per minute (11 s apart here) and skip existing files.
// Credentials live in NVS ("eqsl" namespace: call/pass/qth) and are never
// logged; request URLs containing the password are never printed. Failure
// logs carry the HTTP code, body length and a tag-stripped text snippet
// (password scrubbed) so wrong-credentials vs parse vs connect failures
// are distinguishable in /Logs. DownloadInBox takes QTHNickname when
// several accounts share one callsign; GeteQSL's spec has no such
// parameter, so it is not sent there.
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
static String lowerOf(String s) { s.toLowerCase(); return s; }
static bool containsCI(const String& hay, const char* needle) {
  return lowerOf(hay).indexOf(lowerOf(String(needle))) >= 0;
}
// Tag-stripped, whitespace-collapsed snippet for the log. The password
// (raw and URL-encoded) is scrubbed out first: it must never reach /Logs.
static String textSnippet(const String& html, const String& secret, size_t maxLen = 240) {
  String body = html;
  if (secret.length()) { body.replace(secret, "***"); body.replace(urlEnc(secret), "***"); }
  String o; bool inTag = false, space = true;
  for (size_t i = 0; i < body.length() && o.length() < maxLen; i++) {
    char c = body[i];
    if (c == '<') { inTag = true; continue; }
    if (c == '>') { inTag = false; continue; }
    if (inTag) continue;
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
      if (!space) { o += ' '; space = true; }
      continue;
    }
    if ((uint8_t)c < 32 || (uint8_t)c > 126) continue;
    o += c; space = false;
  }
  o.trim();
  return o;
}
static void logFail(const char* what, int code, const String& body, const String& secret) {
  Serial.printf("[eqsl] %s HTTP %d body %u bytes: %s\n", what, code,
                (unsigned)body.length(), textSnippet(body, secret).c_str());
}
// Robust link finder: scans every href=/src= attribute (any case, single,
// double or no quotes, spaces around '=') and returns the best value
// containing ext (case-insensitive, anywhere). DownloadInBox links are
// <A HREF=...ADI>; GeteQSL's graphic is an <IMG SRC=...jpg> (per its spec,
// possibly comma-delimited), so both attributes are scanned. Preference:
// DownloadedFiles links first, then values whose path ends with ext.
static String findLink(const String& html, const char* ext) {
  String low = lowerOf(html), extLow = lowerOf(String(ext));
  String best; int bestScore = -1;
  for (size_t i = 0; i + 4 <= low.length(); i++) {
    size_t attrLen = 0;
    if (low.startsWith("href", i)) attrLen = 4;
    else if (low.startsWith("src", i)) attrLen = 3;
    else continue;
    if (i > 0 && (isalnum((uint8_t)low[i - 1]) || low[i - 1] == '-' || low[i - 1] == '_'))
      continue;                                    // e.g. data-href, xlink:href tail
    size_t j = i + attrLen;
    while (j < low.length() && (low[j] == ' ' || low[j] == '\t')) j++;
    if (j >= low.length() || low[j] != '=') continue;
    j++;
    while (j < low.length() && (low[j] == ' ' || low[j] == '\t')) j++;
    if (j >= low.length()) break;
    String val;
    if (low[j] == '"' || low[j] == '\'') {
      char q = low[j];
      size_t e = low.indexOf(q, j + 1);
      if (e == (size_t)-1) break;
      val = html.substring(j + 1, e);
      i = e;
    } else {
      size_t e = j;
      while (e < low.length() && low[e] != ' ' && low[e] != '\t' && low[e] != '>' &&
             low[e] != '"' && low[e] != '\'') e++;
      val = html.substring(j, e);
      i = e > j ? e - 1 : j;
    }
    val.trim();
    String vlow = lowerOf(val);
    int at = vlow.indexOf(extLow);
    if (at < 0) continue;
    // comma/semicolon-delimited tail (GeteQSL spec): cut right after ext
    size_t after = at + extLow.length();
    if (after < val.length() && (val[after] == ',' || val[after] == ';'))
      val = val.substring(0, after), vlow = lowerOf(val);
    String pathPart = vlow;
    int cut = pathPart.indexOf('?'); if (cut >= 0) pathPart = pathPart.substring(0, cut);
    cut = pathPart.indexOf('#'); if (cut >= 0) pathPart = pathPart.substring(0, cut);
    int score = 0;
    if (vlow.indexOf("downloadedfiles") >= 0) score += 4;
    if (pathPart.endsWith(extLow)) score += 2;
    if (score > bestScore) { bestScore = score; best = val; }
  }
  return best;
}
// Resolve a link from a /qslcard/ page to an absolute https URL, folding
// "." and ".." segments (DownloadedFiles moved above QSLCard in 2019, so
// "../DownloadedFiles/x.ADI" must become "/DownloadedFiles/x.ADI").
static String resolveEqslUrl(const String& link) {
  String l = link; l.trim();
  String ll = lowerOf(l);
  if (ll.startsWith("http://") || ll.startsWith("https://")) return l;
  if (l.startsWith("//")) return "https:" + l;
  String suffix;
  int cut = l.indexOf('?'); int hash = l.indexOf('#');
  if (hash >= 0 && (cut < 0 || hash < cut)) cut = hash;
  if (cut >= 0) { suffix = l.substring(cut); l = l.substring(0, cut); }
  String path = l.startsWith("/") ? l : "/qslcard/" + l;
  String segs[24]; int n = 0;
  for (int start = 0; start <= (int)path.length(); ) {
    int slash = path.indexOf('/', start);
    if (slash < 0) slash = path.length();
    String seg = path.substring(start, slash);
    if (seg == "..") { if (n > 0) n--; }
    else if (seg.length() && seg != ".") { if (n < 24) segs[n++] = seg; }
    if (slash >= (int)path.length()) break;
    start = slash + 1;
  }
  String norm;
  for (int i = 0; i < n; i++) norm += "/" + segs[i];
  if (!norm.length()) norm = "/";
  return "https://www.eqsl.cc" + norm + suffix;
}

static void eqslTask(void*) {
  s_run = true; s_stop = false;
  Preferences pr; String user, pass, qth;
  if (pr.begin("eqsl", true)) {
    user = pr.getString("call", ""); pass = pr.getString("pass", "");
    qth = pr.getString("qth", ""); pr.end();
  }
  user.trim(); qth.trim();   // password untouched: spaces/case may matter
  if (!user.length() || !pass.length()) { s_status = "eQSL: set callsign + password in Settings"; s_run = false; vTaskDelete(nullptr); return; }
  mkdirs("/Pictures/eQSL");
  s_status = "eQSL: fetching inbox list...";
  String body;
  String path = "/qslcard/DownloadInBox.cfm?UserName=" + urlEnc(user) + "&Password=" + urlEnc(pass);
  if (qth.length()) path += "&QTHNickname=" + urlEnc(qth);
  int code = httpsGet(path, body, 512 * 1024);
  if (code == -1 && !s_stop) {   // connect failed (Kiwi/TLS contention): one retry
    Serial.println("[eqsl] inbox connect failed (HTTP -1), retrying once");
    s_status = "eQSL: connect failed, retrying...";
    delay(3000);
    code = httpsGet(path, body, 512 * 1024);
  }
  String adiUrl = code == 200 ? findLink(body, ".adi") : String("");
  if (code != 200 || adiUrl.isEmpty()) {
    // Wrong credentials still return HTTP 200, with an error page and no
    // ADIF link; say which failure it was instead of one generic message.
    if (code == -1) s_status = "eQSL: connect failed (check Wi-Fi, try again)";
    else if (code == -2) s_status = "eQSL: inbox page too large";
    else if (code != 200) s_status = "eQSL: inbox HTTP " + String(code);
    else if (containsCI(body, "No such Username/Password"))
      s_status = "eQSL: wrong callsign/password (or QTH nickname)";
    else if (containsCI(body, "Your ADIF log file has been built"))
      s_status = "eQSL: inbox built but ADIF link not found (parse)";
    else if (containsCI(body, "Error:"))
      s_status = "eQSL: inbox error (see log)";
    else s_status = "eQSL: no ADIF link in inbox page (see log)";
    logFail("inbox", code, body, pass);
    s_run = false; vTaskDelete(nullptr); return;
  }
  adiUrl = resolveEqslUrl(adiUrl);
  Serial.printf("[eqsl] inbox HTTP 200 body %u bytes, ADIF %s\n",
                (unsigned)body.length(),
                adiUrl.substring(adiUrl.indexOf('/', 8)).c_str());
  String adif;
  {
    String p = adiUrl.substring(adiUrl.indexOf('/', 8));
    int ac = httpsGet(p, adif, 4 * 1024 * 1024);
    if (ac == -1 && !s_stop) { delay(3000); ac = httpsGet(p, adif, 4 * 1024 * 1024); }
    if (ac != 200) {
      s_status = ac == -1 ? "eQSL: ADIF connect failed (try again)"
                          : "eQSL: ADIF download failed HTTP " + String(ac);
      logFail("adif", ac, adif, pass);
      s_run = false; vTaskDelete(nullptr); return;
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
    // GeteQSL returns <IMG SRC=...jpg> (not an href); findLink scans both.
    String img = gc == 200 ? findLink(page, ".jpg") : String("");
    if (img.isEmpty() && gc == 200) img = findLink(page, ".jpeg");
    bool ok = false;
    if (gc == 200 && img.length()) ok = httpsGetFile(resolveEqslUrl(img), dest);
    if (ok) got++;
    else {
      failed++;
      Serial.printf("[eqsl] card failed %s\n", call.c_str());
      logFail("geteQSL", gc, page, pass);
      // Account-level errors will fail every card the same way (GeteQSL has
      // no QTHNickname parameter to disambiguate): stop instead of pacing
      // through the whole inbox. Spec also warns against retrying errors.
      if (containsCI(page, "No match on Username/Password") ||
          containsCI(page, "overlapping accounts")) {
        s_status = "eQSL: wrong callsign/password (or overlapping accounts)";
        Serial.printf("[eqsl] %s\n", s_status.c_str());
        s_run = false; vTaskDelete(nullptr); return;
      }
    }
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

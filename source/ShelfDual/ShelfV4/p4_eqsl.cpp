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

static volatile bool s_run = false, s_stop = false, s_force = false;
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
// ---- HTTP body reader: full / chunked, completeness-checked ----
// 2026-12-20: DownloadInBox kept returning exactly 5791 bytes ending
// right after "Here is your Inbox/Archive in ADIF format" -- the ADIF
// link is in the part of the page that never arrived, and the old
// reader treated that truncated page as a complete HTTP 200. The
// server pauses while it builds the ADIF file, and the old loop
// (HTTP/1.0, no Content-Length/chunked parsing, connected()/available()
// polling, unchecked String.concat) gave up during that pause.
// NetworkClientSecure::available() closes the connection when its
// mbedtls probe times out, so polling it is not a safe idle wait.
// This reader therefore: asks HTTP/1.1 + Connection: close, parses
// Content-Length / Transfer-Encoding: chunked, dechunks
// incrementally, gives the socket a 90 s idle timeout (the connect()
// timeout argument is what sets SO_RCVTIMEO; Stream::setTimeout does
// not), reserves the body up front and verifies every append, and
// reports truncation distinctly instead of returning a partial page
// as success. Return codes: HTTP code, -1 connect, -2 too large,
// -3 append/alloc failed, -4 truncated (framing promised more than
// arrived), -5 bad chunk framing.
static const int EQSL_IDLE_MS = 90000;
struct ChunkDec {
  enum { SIZE, DATA, DATA_CRLF, TRAILER, DONE } state = SIZE;
  long remain = 0;
  String line;
  int crlf = 0;                 // 0 = expect CR or LF, 1 = expect LF
  bool error = false;
  bool done() const { return state == DONE; }
  // Feed raw bytes; decoded bytes are appended to out (append-checked).
  bool feed(const uint8_t* buf, int n, String& out) {
    for (int i = 0; i < n && state != DONE && !error; i++) {
      char ch = (char)buf[i];
      if (state == SIZE || state == TRAILER) {
        if (ch == '\n') {
          String l = line; line = "";
          if (l.endsWith("\r")) l = l.substring(0, l.length() - 1);
          l.trim();
          if (state == TRAILER) { if (!l.length()) state = DONE; continue; }
          int semi = l.indexOf(';');
          if (semi >= 0) l = l.substring(0, semi);
          l.trim();
          if (!l.length()) { error = true; break; }
          char* endp = nullptr;
          long v = strtol(l.c_str(), &endp, 16);
          if (!endp || *endp || v < 0) { error = true; break; }
          remain = v;
          state = remain > 0 ? DATA : TRAILER;
        } else {
          line += ch;
          if (line.length() > 128) error = true;
        }
      } else if (state == DATA) {
        int take = remain < (long)(n - i) ? (int)remain : n - i;
        size_t before = out.length();
        out.concat((const char*)buf + i, take);
        if (out.length() != before + (size_t)take) return false;
        i += take - 1;
        remain -= take;
        if (remain == 0) { state = DATA_CRLF; crlf = 0; }
      } else if (state == DATA_CRLF) {
        if (crlf == 0 && ch == '\r') crlf = 1;
        else if (ch == '\n') state = SIZE;
        else error = true;
      }
    }
    return !error;
  }
};
struct HttpHead { int code = -1; long contentLength = -1; bool chunked = false; };
// Read status line + headers (already-connected client, request sent).
static bool readHttpHead(WiFiClient& c, HttpHead& h) {
  String line = c.readStringUntil('\n');
  if (!line.length()) return false;
  h.code = line.substring(9, 12).toInt();
  unsigned long start = millis();
  while (millis() - start < (unsigned long)EQSL_IDLE_MS) {
    line = c.readStringUntil('\n');
    if (line.length() <= 1) return true;          // blank line: end of headers
    String low = line; low.toLowerCase();
    if (low.startsWith("content-length:"))
      h.contentLength = low.substring(15).toInt();
    else if (low.startsWith("transfer-encoding:") && low.indexOf("chunked") >= 0)
      h.chunked = true;
  }
  return false;
}
// Stream the body to a sink: sink(decoded, len) returns false on
// append/write failure or cap exceeded (distinguished by caller via
// its own flags). Returns code / -3 / -4 / -5 as above; *received (if
// given) gets the decoded byte count. A body with neither
// Content-Length nor chunking ends at EOF (Connection: close).
template <typename Sink>
static int readHttpBody(WiFiClient& c, const HttpHead& h, Sink sink,
                        size_t* received = nullptr) {
  ChunkDec dec;
  String decoded;
  size_t total = 0;
  unsigned long lastByte = millis();
  uint8_t buf[2048];
  while (true) {
    bool complete = h.chunked ? dec.done()
                    : (h.contentLength >= 0 && total >= (size_t)h.contentLength);
    if (complete) break;
    int want = (int)sizeof buf;
    if (!h.chunked && h.contentLength >= 0) {
      long left = h.contentLength - (long)total;
      if (left < want) want = (int)left;
    }
    int n = c.read(buf, want);
    if (n > 0) {
      lastByte = millis();
      if (h.chunked) {
        decoded = "";
        if (!dec.feed(buf, n, decoded))
          return dec.error ? -5 : -3;
        if (decoded.length() &&
            !sink((const uint8_t*)decoded.c_str(), decoded.length()))
          return -3;
        total += decoded.length();
      } else {
        if (!sink(buf, n)) return -3;
        total += n;
      }
      continue;
    }
    // No data right now. read() blocks inside the TLS probe up to the
    // socket timeout, so reaching here disconnected means EOF, a
    // peer close, or that timeout firing during a server pause.
    if (!c.connected()) {
      if (h.chunked || h.contentLength >= 0) {
        bool complete2 = h.chunked ? dec.done()
                         : total >= (size_t)h.contentLength;
        if (!complete2) {
          Serial.printf("[eqsl] http truncated: got %u of %ld bytes%s\n",
                        (unsigned)total, h.contentLength,
                        h.chunked ? " (chunked, no terminal chunk)" : "");
          if (received) *received = total;
          return -4;
        }
      }
      break;                                      // EOF ends an unframed body
    }
    if (millis() - lastByte > (unsigned long)EQSL_IDLE_MS) {
      Serial.printf("[eqsl] http idle timeout after %u bytes\n", (unsigned)total);
      if (received) *received = total;
      return (h.chunked || h.contentLength >= 0) ? -4 : h.code;
    }
    delay(10);
  }
  if (received) *received = total;
  return h.code;
}
// HTTPS GET to www.eqsl.cc; body capped. Returns HTTP code or negative
// (see reader codes above).
static int httpsGet(const String& path, String& body, size_t cap) {
  WiFiClientSecure c;
  c.setInsecure();   // no CA bundle on device; TLS still encrypts credentials
  c.setTimeout(EQSL_IDLE_MS);
  if (!c.connect("www.eqsl.cc", 443, EQSL_IDLE_MS)) return -1;
  c.printf("GET %s HTTP/1.1\r\nHost: www.eqsl.cc\r\nUser-Agent: TheShelf/1.22 (AC9HP)\r\n"
           "Accept-Encoding: identity\r\nConnection: close\r\n\r\n", path.c_str());
  HttpHead h;
  if (!readHttpHead(c, h)) return -1;
  body = "";
  size_t want = h.contentLength > 0 ? (size_t)h.contentLength : 16384;
  if (want > cap) want = cap;
  body.reserve(want + 1);
  bool tooLarge = false;
  size_t received = 0;
  int rc = readHttpBody(c, h, [&](const uint8_t* p, size_t n) {
    if (body.length() + n > cap) { tooLarge = true; return false; }
    size_t before = body.length();
    body.concat((const char*)p, n);
    return body.length() == before + n;
  }, &received);
  Serial.printf("[eqsl] http %d cl=%ld chunked=%d body=%u rc=%d\n",
                h.code, h.contentLength, h.chunked ? 1 : 0,
                (unsigned)body.length(), rc);
  if (tooLarge) return -2;
  return rc;
}
static bool httpsGetFile(const String& url, const String& dest) {
  // url: https://www.eqsl.cc/... or http://... (image link from GeteQSL page)
  bool https = url.startsWith("https://");
  String rest = url.substring(https ? 8 : 7);
  int sl = rest.indexOf('/'); if (sl < 0) return false;
  String host = rest.substring(0, sl), path = rest.substring(sl);
  WiFiClientSecure tls; WiFiClient plain; WiFiClient* c = https ? (WiFiClient*)&tls : &plain;
  if (https) tls.setInsecure();
  c->setTimeout(EQSL_IDLE_MS);
  if (!c->connect(host.c_str(), https ? 443 : 80, EQSL_IDLE_MS)) return false;
  // Ask for JPEG explicitly: the board cannot decode AVIF/WebP, and a
  // content-negotiating server/CDN must not hand us a modern format
  // under a .jpg name (magic is verified below either way).
  c->printf("GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: TheShelf/1.22 (AC9HP)\r\n"
            "Accept: image/jpeg, image/png\r\n"
            "Accept-Encoding: identity\r\nConnection: close\r\n\r\n",
            path.c_str(), host.c_str());
  HttpHead h;
  if (!readHttpHead(*c, h) || h.code != 200) return false;
  File f = store->open(dest, "w");
  if (!f) return false;
  size_t total = 0; bool jpeg = false, png = false, tooLarge = false; uint8_t magic[12] = {0}; uint8_t tail[12] = {0};
  int rc = readHttpBody(*c, h, [&](const uint8_t* p, size_t n) {
    if (total == 0) { jpeg = n > 2 && p[0] == 0xFF && p[1] == 0xD8;
      png = n > 4 && p[0] == 0x89 && p[1] == 'P' && p[2] == 'N' && p[3] == 'G';
      memcpy(magic, p, n < 12 ? n : 12); }
    if (total + n > 8 * 1024 * 1024) { tooLarge = true; return false; }
    if (f.write(p, n) != n) return false;
    if (n >= 12) memcpy(tail, p + n - 12, 12);
    else { memmove(tail, tail + n, 12 - n); memcpy(tail + 12 - n, p, n); }
    total += n;
    return true;
  });
  f.close();
  Serial.printf("[eqsl] file http %d cl=%ld chunked=%d bytes=%u rc=%d\n",
                h.code, h.contentLength, h.chunked ? 1 : 0,
                (unsigned)total, rc);
  bool wantPng = dest.endsWith(".png");
  // Whole file, not just the head: a truncated card (JPEG without its FFD9
  // end marker, PNG without IEND) must not be kept and then skipped forever.
  bool tailOk = wantPng ? !memcmp(tail + 4, "IEND", 4)
                        : (tail[10] == 0xFF && tail[11] == 0xD9);
  if (rc != 200 || tooLarge || (wantPng ? !png : !jpeg) || total < 1000 || !tailOk) {
    // Name what actually arrived (e.g. ftyp....avif) so a format change
    // at eQSL is diagnosable from the log instead of a silent failure.
    Serial.printf("[eqsl] card rejected: not %s, magic %02x%02x%02x%02x %.4s%.4s\n",
                  wantPng ? "PNG" : "JPEG", magic[0], magic[1], magic[2], magic[3],
                  (const char*)magic + 4, (const char*)magic + 8);
    store->remove(dest);
    return false;
  }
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
// ---- Broad DownloadInBox ADIF extraction + failure diagnostics ----
// 2026-12-20: Wayne's device got HTTP 200, 5791 bytes, titled
// "Download InBox - eQSL.cc", but findLink(body, ".adi") found nothing and
// the old log snippet was only the JS head, so we could not tell a
// not-logged-in/error page from a success page whose link shape findLink
// misses (onclick / javascript:popupPrintPage('...') / entities / .TXT
// twin only). Per DownloadInBox.txt (rev 2025-10-12) success says "Your
// ADIF log file has been built" with .ADI and .TXT twins (identical
// contents) in ../DownloadedFiles/. The scan below therefore looks at the
// WHOLE body, not just href/src attributes.
static int indexOfCI(const String& hay, const char* needle, int from = 0) {
  if (from < 0) from = 0;
  if (from >= (int)hay.length()) return -1;
  int at = lowerOf(hay.substring(from)).indexOf(lowerOf(String(needle)));
  return at < 0 ? -1 : from + at;
}
static int countCI(const String& hay, const char* needle) {
  int n = 0, from = 0;
  while (true) {
    int at = indexOfCI(hay, needle, from);
    if (at < 0) return n;
    n++; from = at + (int)String(needle).length();
  }
}
static bool eqslBuilt(const String& body) {
  // NB: "Here is your Inbox/Archive in ADIF format" is only the page
  // template heading -- it is present on error pages too, and on the
  // header-only page eQSL returns when the inbox build dies server-side
  // (2026-12-20: complete Content-Length 5791, template + ad, then
  // nothing). Success is only the spec string below.
  return containsCI(body, "Your ADIF log file has been built");
}
static bool eqslNotLoggedIn(const String& body) {
  return containsCI(body, "not yet logged in") ||
         containsCI(body, "Please go to the Login Page");
}
// Scrub the password (raw + URL-encoded) and any Password=/pass= value
// out of anything headed for the log. Request URLs are never logged.
static String scrubForLog(String s, const String& secret) {
  if (secret.length()) { s.replace(secret, "***"); s.replace(urlEnc(secret), "***"); }
  const char* keys[2] = {"password=", "pass="};
  for (int k = 0; k < 2; k++) {
    int from = 0;
    while (true) {
      int at = indexOfCI(s, keys[k], from);
      if (at < 0) break;
      int v = at + (int)String(keys[k]).length(), e = v;
      while (e < (int)s.length() && s[e] != '&' && s[e] != '"' && s[e] != '\'' &&
             s[e] != ' ' && s[e] != '<' && s[e] != '>' && s[e] != '\r' && s[e] != '\n') e++;
      s = s.substring(0, v) + "***" + s.substring(e);
      from = v + 3;
    }
  }
  return s;
}
// Decode &amp; &quot; &#39; &#x27; etc. in one pass (so &amp;quot; stays
// the literal text &quot;, not a quote).
static String unescapeEntities(const String& s) {
  String o;
  for (size_t i = 0; i < s.length(); i++) {
    if (s[i] != '&') { o += s[i]; continue; }
    int semi = s.indexOf(';', i + 1);
    if (semi < 0 || semi - (int)i > 10) { o += s[i]; continue; }
    String ent = lowerOf(s.substring(i + 1, semi));
    char dec = 0;
    if (ent == "amp") dec = '&';
    else if (ent == "quot") dec = '"';
    else if (ent == "apos" || ent == "#39" || ent == "#x27") dec = '\'';
    else if (ent == "lt") dec = '<';
    else if (ent == "gt") dec = '>';
    else if (ent == "#38" || ent == "#x26") dec = '&';
    else if (ent == "#34" || ent == "#x22") dec = '"';
    if (!dec) { o += s[i]; continue; }
    o += dec; i = semi;
  }
  return o;
}
static bool urlTokenStop(char c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '"' ||
         c == '\'' || c == '`' || c == '<' || c == '>' || c == '(' ||
         c == ')' || c == '[' || c == ']' || c == '{' || c == '}' || c == '|';
}
// Extract the URL-ish token surrounding an anchor match (a
// "downloadedfiles" / ".adi" / ".txt" hit anywhere in the body:
// attributes, onclick, JS strings, plain text) and clean it up.
static String tokenAround(const String& body, int anchor) {
  int l = anchor, r = anchor;
  while (l > 0 && !urlTokenStop(body[l - 1])) l--;
  while (r < (int)body.length() && !urlTokenStop(body[r])) r++;
  String tok = unescapeEntities(body.substring(l, r));
  tok.replace("\\/", "/");
  // Strip an attribute/assignment prefix glued to an unquoted value
  // (href=../DownloadedFiles/x.ADI, location=...): only an '=' before
  // the anchor part of the token, with no '/' before it, so a query
  // string after the extension is preserved.
  int rel = anchor - l;
  String low = lowerOf(tok);
  int dl = low.indexOf("downloadedfiles");
  int extAt = low.indexOf(".adi");
  int txtAt = low.indexOf(".txt");
  if (extAt < 0 || (txtAt >= 0 && txtAt < extAt)) extAt = txtAt;
  int anchorRel = dl >= 0 ? dl : extAt;
  if (anchorRel < 0) anchorRel = rel;
  int eq = -1;
  for (int i = 0; i < anchorRel && i < (int)tok.length(); i++)
    if (tok[i] == '=') eq = i;
  if (eq >= 0 && tok.substring(0, eq).indexOf('/') < 0) tok = tok.substring(eq + 1);
  // Strip a javascript:/function: style prefix glued on without quotes
  // or parentheses (a real http(s):// URL is kept whole).
  low = lowerOf(tok);
  if (!low.startsWith("http://") && !low.startsWith("https://")) {
    int colon = tok.indexOf(':');
    int slash = tok.indexOf('/');
    if (colon > 0 && (slash < 0 || colon < slash) &&
        (dl > colon || extAt > colon))
      tok = tok.substring(colon + 1);
  }
  // Trim wrapping punctuation and sentence punctuation.
  while (tok.length() && (tok[0] == '<' || tok[0] == '"' || tok[0] == '\'' ||
         tok[0] == '(' || tok[0] == '[' || tok[0] == '{' || tok[0] == ','))
    tok = tok.substring(1);
  while (tok.length()) {
    char c = tok[tok.length() - 1];
    if (c == '>' || c == '"' || c == '\'' || c == ')' || c == ']' ||
        c == '}' || c == '.' || c == ',' || c == ';' || c == ':' ||
        c == '!' || c == '?')
      tok = tok.substring(0, tok.length() - 1);
    else break;
  }
  // Comma/semicolon-delimited tail after the extension: cut there.
  low = lowerOf(tok);
  extAt = low.indexOf(".adi");
  txtAt = low.indexOf(".txt");
  if (extAt < 0 || (txtAt >= 0 && txtAt < extAt)) extAt = txtAt;
  if (extAt >= 0) {
    size_t after = extAt + 4;
    if (after < tok.length() && (tok[after] == ',' || tok[after] == ';'))
      tok = tok.substring(0, after);
  }
  tok.trim();
  return tok;
}
// A candidate must name a real file: a basename before .adi/.txt (so a
// script's endsWith('.txt') or accept=".adi" mention is rejected). A
// bare .txt is only trusted as the ADIF twin when it sits in
// DownloadedFiles or the page says the log was built; otherwise an
// error page's unrelated .txt link would mask a credentials failure.
static int adifCandidateScore(const String& tok, bool built) {
  String low = lowerOf(tok);
  int adiAt = low.indexOf(".adi"), txtAt = low.indexOf(".txt");
  int extAt = adiAt >= 0 ? adiAt : txtAt;
  if (extAt <= 0) return -1;
  if (tok.indexOf(' ') >= 0 || tok.length() > 512) return -1;
  // basename: characters between the last '/' before the extension
  int slash = -1;
  for (int i = 0; i < extAt; i++) if (tok[i] == '/') slash = i;
  if (extAt - slash < 2) return -1;          // "/.adi" or ".adi": no name
  bool inDl = low.indexOf("downloadedfiles") >= 0;
  if (adiAt < 0 && !inDl && !built) return -1;
  int score = 0;
  if (inDl) score += 100;
  if (adiAt >= 0) score += 50; else score += 10;
  String pathPart = low;
  int cut = pathPart.indexOf('?'); if (cut >= 0) pathPart = pathPart.substring(0, cut);
  cut = pathPart.indexOf('#'); if (cut >= 0) pathPart = pathPart.substring(0, cut);
  if (pathPart.endsWith(".adi") || pathPart.endsWith(".txt")) score += 20;
  if (low.startsWith("http://") || low.startsWith("https://") ||
      tok.startsWith("/") || tok.startsWith("../") || tok.startsWith("./") ||
      tok.indexOf('/') >= 0)
    score += 5;
  return score;
}
// Whole-body fallback when findLink(".adi") misses: scan for
// DownloadedFiles and .adi/.txt tokens anywhere, prefer
// DownloadedFiles + .adi, accept the .txt twin as fallback.
static String findAdifLinkBroad(const String& body) {
  bool built = eqslBuilt(body);
  const char* anchors[3] = {"downloadedfiles", ".adi", ".txt"};
  String best; int bestScore = -1;
  for (int a = 0; a < 3; a++) {
    int from = 0;
    while (true) {
      int at = indexOfCI(body, anchors[a], from);
      if (at < 0) break;
      from = at + 1;
      String tok = tokenAround(body, at);
      int score = adifCandidateScore(tok, built);
      if (score > bestScore) { bestScore = score; best = tok; }
    }
  }
  return bestScore >= 0 ? best : String("");
}
// Tag-stripped snippet around the first occurrence of a marker.
static String snippetAround(const String& body, const char* marker,
                            const String& secret) {
  int at = indexOfCI(body, marker);
  if (at < 0) return String("(absent)");
  int start = at > 60 ? at - 60 : 0;
  return textSnippet(scrubForLog(body.substring(start, start + 320), secret),
                     secret, 160);
}
// Failure diagnostics: which page did eQSL actually return? Markers,
// counts, marker snippets and the first few href/src values tell a
// not-logged-in page from a built page with an odd link shape from an
// error page, without ever logging the password or a request URL.
static void logInboxDiag(const String& body, const String& secret) {
  Serial.printf("[eqsl] inbox diag: len=%u built=%d notLoggedIn=%d noSuchUserPass=%d "
                "error=%d downloadedFiles=%d adi=%d txt=%d href=%d\n",
                (unsigned)body.length(),
                eqslBuilt(body) ? 1 : 0,
                eqslNotLoggedIn(body) ? 1 : 0,
                containsCI(body, "No such Username/Password") ? 1 : 0,
                containsCI(body, "Error:") ? 1 : 0,
                containsCI(body, "DownloadedFiles") ? 1 : 0,
                countCI(body, ".adi"), countCI(body, ".txt"),
                countCI(body, "href"));
  Serial.printf("[eqsl] inbox diag ADIF: %s\n",
                snippetAround(body, "ADIF", secret).c_str());
  Serial.printf("[eqsl] inbox diag logged-in: %s\n",
                snippetAround(body, "logged in", secret).c_str());
  Serial.printf("[eqsl] inbox diag Error: %s\n",
                snippetAround(body, "Error", secret).c_str());
  // Up to 6 href/src values, truncated and scrubbed.
  String low = lowerOf(body);
  int shown = 0;
  for (size_t i = 0; i + 3 <= low.length() && shown < 6; i++) {
    size_t attrLen = 0;
    if (low.startsWith("href", i)) attrLen = 4;
    else if (low.startsWith("src", i)) attrLen = 3;
    else continue;
    if (i > 0 && (isalnum((uint8_t)low[i - 1]) || low[i - 1] == '-' || low[i - 1] == '_'))
      continue;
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
      val = body.substring(j + 1, e);
      i = e;
    } else {
      size_t e = j;
      while (e < low.length() && !urlTokenStop(low[e])) e++;
      val = body.substring(j, e);
      i = e > j ? e - 1 : j;
    }
    val = scrubForLog(val, secret);
    val.replace("\r", " "); val.replace("\n", " ");
    if (val.length() > 120) val = val.substring(0, 120) + "...";
    Serial.printf("[eqsl] inbox diag link[%d]: %s\n", shown, val.c_str());
    shown++;
  }
  if (!shown) Serial.println("[eqsl] inbox diag link: (no href/src values)");
  Serial.printf("[eqsl] inbox diag tail: %s\n",
                textSnippet(body.substring(body.length() > 600 ? body.length() - 600 : 0),
                            secret, 200).c_str());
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

// One DownloadInBox request (+ ADIF file fetch). extra = extra query
// params ("" or "&LimitDateLo=...&LimitDateHi=..."). Returns 1 = ADIF in
// adifOut, 0 = server gave no ADIF link (header-only page / 50000-record
// refusal / empty window: caller may retry with a narrower date window),
// -1 = fatal (credentials/connect), status already set/logged.
static int fetchInboxAdif(const String& user, const String& pass,
                          const String& qth, const String& extra,
                          const char* label, String& adifOut) {
  // Spec example + every logger (CQRLog/HRD) always sends QTHNickname
  // (empty is fine) and RcvdSince; omitting both got Wayne a header-only
  // page with no main content at all. Match the known-good shape.
  String path = "/qslcard/DownloadInBox.cfm?UserName=" + urlEnc(user) +
                "&Password=" + urlEnc(pass) +
                "&QTHNickname=" + urlEnc(qth) + "&RcvdSince=19000101" + extra;
  String body;
  int code = httpsGet(path, body, 512 * 1024);
  if ((code == -1 || code == -4) && !s_stop) {
    Serial.printf("[eqsl] inbox %s HTTP %d, retrying once\n", label, code);
    delay(3000);
    code = httpsGet(path, body, 512 * 1024);
  }
  String adiUrl = code == 200 ? unescapeEntities(findLink(body, ".adi")) : String("");
  bool linkOk = adiUrl.length() &&
                adifCandidateScore(adiUrl, eqslBuilt(body)) >= 0 &&
                adiUrl.indexOf('(') < 0 && adiUrl.indexOf('\'') < 0 &&
                adiUrl.indexOf('"') < 0 && adiUrl.indexOf(' ') < 0;
  if (code == 200 && !linkOk) {
    String broad = findAdifLinkBroad(body);
    if (broad.length()) adiUrl = broad; else adiUrl = "";
  }
  if (code != 200 || adiUrl.isEmpty()) {
    if (containsCI(body, "No such Username/Password")) {
      s_status = "eQSL: wrong callsign/password (or QTH nickname)"; logFail("inbox", code, body, pass); return -1;
    }
    if (eqslNotLoggedIn(body)) {
      s_status = "eQSL: not logged in (credentials not accepted)"; logFail("inbox", code, body, pass); return -1;
    }
    if (code == -1) { s_status = "eQSL: connect failed (check Wi-Fi, try again)"; return -1; }
    // Header-only / 50000-record refusal / built-but-no-link: not fatal,
    // a narrower LimitDate window may succeed where the whole inbox dies.
    Serial.printf("[eqsl] inbox %s: no ADIF link (http %d, %u bytes, built=%d, 50k=%d)\n",
                  label, code, (unsigned)body.length(), eqslBuilt(body) ? 1 : 0,
                  containsCI(body, "50000") ? 1 : 0);
    if (body.length()) logInboxDiag(body, pass);
    return 0;
  }
  adiUrl = resolveEqslUrl(adiUrl);
  String p = adiUrl.substring(adiUrl.indexOf('/', 8));
  int ac = httpsGet(p, adifOut, 4 * 1024 * 1024);
  if ((ac == -1 || ac == -4) && !s_stop) { delay(3000); ac = httpsGet(p, adifOut, 4 * 1024 * 1024); }
  if (ac != 200) {
    Serial.printf("[eqsl] inbox %s: ADIF fetch http %d\n", label, ac);
    return 0;
  }
  Serial.printf("[eqsl] inbox %s: ADIF %u bytes\n", label, (unsigned)adifOut.length());
  return 1;
}
// A card already on the card is only worth skipping if it is whole:
// right magic for its extension, a sane size, and its end marker. Bad
// files (truncated download, AVIF/WebP saved as .jpg, zero-byte) are
// removed and fetched again instead of being skipped forever.
static bool cardFileValid(const String& path) {
  File f = store->open(path, "r");
  if (!f) return false;
  size_t n = f.size();
  if (n < 1000) { f.close(); return false; }
  uint8_t head[8] = {0}, tail[12] = {0};
  bool ok = f.read(head, 8) == 8 && f.seek(n - 12) && f.read(tail, 12) == 12;
  f.close();
  if (!ok) return false;
  if (path.endsWith(".png"))
    return head[0] == 0x89 && head[1] == 'P' && head[2] == 'N' && head[3] == 'G' &&
           !memcmp(tail + 4, "IEND", 4);
  return head[0] == 0xFF && head[1] == 0xD8 && tail[10] == 0xFF && tail[11] == 0xD9;
}
// Download card graphics for every record in one ADIF chunk. Existing
// valid files are skipped (unless force), so overlapping windows are
// harmless. Returns false on an account-level GeteQSL error (every card
// would fail the same way).
static bool processAdifCards(const String& adif, const String& user,
                             const String& pass, int& total, int& got,
                             int& skipped, int& failed, int& repaired) {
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
    String dest = "/eQSL/" + safe + "_" + date + "_" + time.substring(0, 4) + "_" + band + "_" + mode + ".jpg";
    String pngDest = dest.substring(0, dest.length() - 4) + ".png";
    if (!s_force) {
      bool haveJpg = store->exists(dest), havePng = store->exists(pngDest);
      if ((haveJpg && cardFileValid(dest)) || (havePng && cardFileValid(pngDest))) { skipped++; continue; }
      if (haveJpg || havePng) {   // bad/corrupt: remove and fetch it again
        Serial.printf("[eqsl] card %s: existing file bad/corrupt, removing and re-downloading\n", call.c_str());
        if (haveJpg) store->remove(dest);
        if (havePng) store->remove(pngDest);
        repaired++;
      }
    }
    s_status = "eQSL: " + String(got + skipped + failed + 1) + " " + call + " (paced 11s/card)";
    String gp = "/qslcard/GeteQSL.cfm?Username=" + urlEnc(user) + "&Password=" + urlEnc(pass) +
                "&CallsignFrom=" + urlEnc(call) +
                "&QSOYear=" + date.substring(0, 4) + "&QSOMonth=" + date.substring(4, 6) +
                "&QSODay=" + date.substring(6, 8) + "&QSOHour=" + time.substring(0, 2) +
                "&QSOMinute=" + time.substring(2, 4) + "&QSOBand=" + urlEnc(band) +
                "&QSOMode=" + urlEnc(mode);
    String page;
    int gc = httpsGet(gp, page, 256 * 1024);
    String img = gc == 200 ? findLink(page, ".jpg") : String("");
    if (img.isEmpty() && gc == 200) img = findLink(page, ".jpeg");
    if (img.isEmpty() && gc == 200) {           // PNG cards display too
      img = findLink(page, ".png");
      if (img.length()) dest = dest.substring(0, dest.length() - 4) + ".png";
    }
    if (img.isEmpty() && gc == 200 &&
        (findLink(page, ".avif").length() || findLink(page, ".webp").length()))
      Serial.printf("[eqsl] card %s: only AVIF/WebP graphic offered, board cannot decode it\n", call.c_str());
    bool ok = false;
    if (gc == 200 && img.length()) ok = httpsGetFile(resolveEqslUrl(img), dest);
    if (ok) got++;
    else {
      failed++;
      Serial.printf("[eqsl] card failed %s\n", call.c_str());
      logFail("geteQSL", gc, page, pass);
      if (containsCI(page, "No match on Username/Password") ||
          containsCI(page, "overlapping accounts")) {
        s_status = "eQSL: wrong callsign/password (or overlapping accounts)";
        Serial.printf("[eqsl] %s\n", s_status.c_str());
        return false;
      }
    }
    for (int i = 0; i < 110 && !s_stop; i++) delay(100);   // slower than 6/min
  }
  return true;
}
static void eqslTaskRun(void* arg) {
  s_run = true; s_stop = false;
  Preferences pr; String user, pass, qth;
  if (pr.begin("eqsl", true)) {
    user = pr.getString("call", ""); pass = pr.getString("pass", "");
    qth = pr.getString("qth", ""); pr.end();
  }
  user.trim(); qth.trim();   // password untouched: spaces/case may matter
  if (!user.length() || !pass.length()) { s_status = "eQSL: set callsign + password in Settings"; s_run = false; return; }
  mkdirs("/eQSL");
  int total = 0, got = 0, skipped = 0, failed = 0, repaired = 0;
  s_status = "eQSL: fetching inbox list...";
  String adif;
  int r = fetchInboxAdif(user, pass, qth, "", "all", adif);
  if (r < 0) { s_run = false; return; }
  if (r == 1) {
    processAdifCards(adif, user, pass, total, got, skipped, failed, repaired);
  } else {
    // Whole-inbox build died server-side (header-only page, or the
    // 50000-records-at-once refusal). Walk LimitDateLo/Hi windows,
    // newest year first; a year that still fails is split in halves,
    // then quarters. Empty years just return no link and are skipped.
    Serial.println("[eqsl] whole inbox failed; trying per-year windows");
    for (int year = 2027; year >= 1998 && !s_stop; year--) {
      // spans: [loMonth, hiMonth] halves/quarters tried only on failure
      const int spans[7][2] = {{1,12},{1,6},{7,12},{1,3},{4,6},{7,9},{10,12}};
      bool yearDone = false;
      for (int sp = 0; sp < 7 && !s_stop; sp++) {
        if (sp == 1 && yearDone) break;          // whole year worked
        if (sp == 3 && yearDone) break;          // halves worked
        char extra[96], label[24];
        snprintf(extra, sizeof(extra),
                 "&LimitDateLo=%02d%%2F01%%2F%d&LimitDateHi=%02d%%2F31%%2F%d",
                 spans[sp][0], year, spans[sp][1], year);
        snprintf(label, sizeof(label), "%d/%d-%d", year, spans[sp][0], spans[sp][1]);
        s_status = "eQSL: fetching inbox " + String(label) + "...";
        String chunk;
        int rr = fetchInboxAdif(user, pass, qth, extra, label, chunk);
        if (rr < 0) { s_run = false; return; }
        if (rr == 1) {
          if (!processAdifCards(chunk, user, pass, total, got, skipped, failed, repaired)) {
            s_run = false; return;
          }
          if (sp == 0 || sp == 2) yearDone = true;
        }
        delay(2000);   // pace DownloadInBox builds too
      }
    }
  }
  s_status = "eQSL: done " + String(got) + " new, " + String(skipped) + " already had, " +
             String(repaired) + " repaired, " + String(failed) + " failed of " + String(total);
  Serial.printf("[eqsl] %s\n", s_status.c_str());
  s_run = false;
}
// Task entry: eqslTaskRun's locals are destroyed before the task deletes itself (deleting inside leaked them).
static void eqslTask(void* arg) { eqslTaskRun(arg); vTaskDelete(nullptr); }
void eqslStartDownload(bool force) {
  if (s_run) { eqslStopDownload(); return; }
  s_force = force;
  xTaskCreatePinnedToCore(eqslTask, "eqsl", 12288, nullptr, 2, nullptr, 0);
}
#endif

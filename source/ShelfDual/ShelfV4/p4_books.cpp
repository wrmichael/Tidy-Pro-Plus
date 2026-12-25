// LibriVox (public-domain audiobooks, librivox.org API; audio from archive.org)
// and Project Gutenberg (gutenberg.org OPDS search + plain-text files;
// gutendex.com kept only as a fallback - it was timing out at 25-30 s on
// every search on 2026-12-20, while OPDS answered 'Alice' in under 1 s
// with Alice's Adventures in Wonderland, id 11, as the first book).
// Downloads run in a background task, skip existing files (resumable), one at a
// time with pauses between catalog requests. Playback resumes chapter+position.
#if defined(SHELF_P4)
#include "shelf.h"
#include "p4_books.h"
#include "p4_speaker.h"
#include <WiFiClientSecure.h>
#include <Preferences.h>
#include <algorithm>

static volatile bool s_busy = false;
static String s_status = "Books: idle";
String booksStatus() { return s_status; }

static String urlEnc(const String& s) {
  String o; const char* hex = "0123456789ABCDEF";
  for (size_t i = 0; i < s.length(); i++) { char c = s[i];
    if (isalnum((uint8_t)c) || c=='-'||c=='_'||c=='.'||c=='~') o += c;
    else { o += '%'; o += hex[(uint8_t)c>>4]; o += hex[(uint8_t)c&15]; } }
  return o;
}
static String safeName(String s) {
  for (size_t i = 0; i < s.length(); i++) if (strchr("/\\:*?\"<>|", s[i])) s[i] = '-';
  s.trim(); if (s.length() > 80) s = s.substring(0, 80);
  return s.length() ? s : String("book");
}
// HTTPS GET (follows up to 3 redirects), body capped.
// -1 connect, -2 too big, -3 timeout/no data. Overall 25 s deadline:
// gutendex search bodies are huge (summaries) and slow; the old loop could
// sit in "Searching..." forever on a stalled TLS connection.
static int httpsGet(String url, String& body, size_t cap) {
  uint32_t deadline = millis() + 25000;
  for (int hop = 0; hop < 4; hop++) {
    bool https = url.startsWith("https://");
    String rest = url.substring(https ? 8 : 7);
    int sl = rest.indexOf('/'); if (sl < 0) return -1;
    String host = rest.substring(0, sl), path = rest.substring(sl);
    WiFiClientSecure tls; WiFiClient plain; WiFiClient* c = https ? (WiFiClient*)&tls : &plain;
    if (https) tls.setInsecure();
    c->setTimeout(12000);
    if (!c->connect(host.c_str(), https ? 443 : 80)) return -1;
    c->printf("GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: TheShelf/1.22 (AC9HP)\r\n\r\n", path.c_str(), host.c_str());
    String line = c->readStringUntil('\n');
    int code = line.substring(9, 12).toInt();
    String loc; bool chunked = false;
    while (c->connected()) { line = c->readStringUntil('\n'); if (line.length() <= 1) break;
      String ll = line; ll.toLowerCase();
      if (ll.startsWith("location:")) { loc = line.substring(9); loc.trim(); }
      if (ll.indexOf("transfer-encoding:") >= 0 && ll.indexOf("chunked") >= 0) chunked = true; }
    if ((code == 301 || code == 302 || code == 307 || code == 308) && loc.length()) {
      url = loc.startsWith("http") ? loc : (https ? "https://" : "http://") + host + loc; continue;
    }
    body = ""; body.reserve(std::min<size_t>(cap, 512 * 1024));
    uint8_t buf[4096]; uint32_t lastData = millis();
    if (chunked) {   // de-chunk (some catalog CDNs chunk even for HTTP/1.0)
      for (;;) {
        if ((int32_t)(millis() - deadline) > 0) return -3;
        String sz = c->readStringUntil('\n'); sz.trim();
        long chunk = strtol(sz.c_str(), nullptr, 16);
        if (chunk <= 0) break;
        long left = chunk;
        while (left > 0) {
          if ((int32_t)(millis() - deadline) > 0) return -3;
          int n = c->read(buf, std::min<long>(sizeof buf, left));
          if (n > 0) { if (body.length() + n > cap) return -2; body.concat((char*)buf, n); left -= n; lastData = millis(); }
          else if (!c->connected() && !c->available()) return -3; else delay(5);
        }
        c->readStringUntil('\n');   // trailing CRLF
      }
      return code;
    }
    while (c->connected() || c->available()) {
      if ((int32_t)(millis() - deadline) > 0 || millis() - lastData > 12000) return -3;
      int n = c->read(buf, sizeof buf);
      if (n > 0) { if (body.length() + n > cap) return -2; body.concat((char*)buf, n); lastData = millis(); }
      else if (!c->connected()) break; else delay(5);
    }
    return code;
  }
  return -1;
}
static bool httpsGetFile(String url, const String& dest) {
  for (int hop = 0; hop < 4; hop++) {
    bool https = url.startsWith("https://");
    String rest = url.substring(https ? 8 : 7);
    int sl = rest.indexOf('/'); if (sl < 0) return false;
    String host = rest.substring(0, sl), path = rest.substring(sl);
    WiFiClientSecure tls; WiFiClient plain; WiFiClient* c = https ? (WiFiClient*)&tls : &plain;
    if (https) tls.setInsecure();
    c->setTimeout(30000);
    if (!c->connect(host.c_str(), https ? 443 : 80)) return false;
    c->printf("GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: TheShelf/1.22 (AC9HP)\r\n\r\n", path.c_str(), host.c_str());
    String line = c->readStringUntil('\n');
    int code = line.substring(9, 12).toInt(); String loc;
    while (c->connected()) { line = c->readStringUntil('\n'); if (line.length() <= 1) break;
      if (line.startsWith("Location:") || line.startsWith("location:")) { loc = line.substring(9); loc.trim(); } }
    if ((code == 301 || code == 302 || code == 307 || code == 308) && loc.length()) {
      url = loc.startsWith("http") ? loc : (https ? "https://" : "http://") + host + loc; continue;
    }
    if (code != 200) return false;
    File f = store->open(dest, "w"); if (!f) return false;
    uint8_t buf[8192]; size_t total = 0; uint32_t lastData = millis();
    while (millis() - lastData < 30000) {
      int n = c->read(buf, sizeof buf);
      if (n > 0) { f.write(buf, n); total += n; lastData = millis(); }
      else if (!c->connected() && !c->available()) break;
      else delay(5);
    }
    f.close();
    if (total < 1000) { store->remove(dest); return false; }
    return true;
  }
  return false;
}

// ---- Project Gutenberg via OPDS (gutenberg.org), gutendex as fallback
struct BookHit { String id, title, author, extra; };
static String xmlUnesc(String s) {
  s.replace("&lt;", "<"); s.replace("&gt;", ">"); s.replace("&quot;", "\"");
  s.replace("&apos;", "'"); s.replace("&#39;", "'"); s.replace("&amp;", "&");
  return s;
}
static String xmlTag(const String& xml, const char* tag) {
  String open = String("<") + tag, close = String("</") + tag + ">";
  int a = xml.indexOf(open); if (a < 0) return "";
  int gt = xml.indexOf('>', a); if (gt < 0) return "";
  int b = xml.indexOf(close, gt); if (b < 0) return "";
  return xmlUnesc(xml.substring(gt + 1, b));
}
// Parse OPDS search entries: book entries have <id>.../ebooks/<n>.opds</id>,
// <title> and <content type="text">author</content>. The leading Authors /
// Subjects navigation entries (search.opds ids) are skipped.
static int opdsParse(const String& xml, std::vector<BookHit>& hits, int maxHits) {
  int pos = 0, added = 0;
  while ((int)hits.size() < maxHits) {
    int a = xml.indexOf("<entry>", pos); if (a < 0) break;
    int b = xml.indexOf("</entry>", a); if (b < 0) break;
    String e = xml.substring(a, b); pos = b + 8;
    String idUrl = xmlTag(e, "id");
    int eb = idUrl.indexOf("/ebooks/");
    if (eb < 0 || !idUrl.endsWith(".opds") || idUrl.indexOf("search.opds") >= 0) continue;
    String id = idUrl.substring(eb + 8, idUrl.length() - 5);
    bool numeric = id.length() > 0;
    for (size_t i = 0; i < id.length(); i++) if (!isdigit((uint8_t)id[i])) numeric = false;
    if (!numeric) continue;
    String title = xmlTag(e, "title"); title.trim();
    if (!title.length()) continue;
    String author = xmlTag(e, "content"); author.trim();
    hits.push_back({id, title, author, "Project Gutenberg #" + id});
    added++;
  }
  return added;
}
static int opdsSearch(const String& q, std::vector<BookHit>& hits, int maxHits) {
  String body;
  String u = "https://www.gutenberg.org/ebooks/search.opds/?query=" + urlEnc(q);
  int code = httpsGet(u, body, 1024 * 1024);
  Serial.printf("[books] gutenberg OPDS code %d body %u\n", code, (unsigned)body.length());
  if (code != 200) return code;
  opdsParse(body, hits, maxHits);
  return 200;
}

// ---- download task (kind: 0 LibriVox id, 1 Gutenberg id)
static String s_dlId; static int s_dlKind = 0;
static void dlTaskRun(void* arg) {
  s_busy = true;
  if (s_dlKind == 0) {
    s_status = "LibriVox: fetching chapter list...";
    String body;
    String url = "https://librivox.org/api/feed/audiobooks/?id=" + s_dlId + "&extended=1&format=json";
    if (httpsGet(url, body, 2 * 1024 * 1024) != 200) { s_status = "LibriVox: catalog fetch failed"; s_busy = false; return; }
    JsonDocument doc(&psAlloc);
    if (deserializeJson(doc, body)) { s_status = "LibriVox: bad catalog data"; s_busy = false; return; }
    JsonObject book = doc["books"][0];
    String title = safeName(book["title"] | "audiobook");
    String dir = "/Books/LibriVox/" + title;
    mkdirs(dir);
    int got = 0, skipped = 0, failed = 0, n = 0;
    for (JsonObject sec : book["sections"].as<JsonArray>()) {
      n++;
      String listen = sec["listen_url"] | "";
      String stitle = safeName(sec["title"] | "chapter");
      char num[8]; snprintf(num, sizeof num, "%03d", n);
      String dest = dir + "/" + num + " - " + stitle + ".mp3";
      if (store->exists(dest)) { skipped++; continue; }
      if (!listen.length()) { failed++; continue; }
      s_status = "LibriVox: " + title + " chapter " + String(n) + "...";
      if (httpsGetFile(listen, dest)) got++; else failed++;
      delay(1000);
    }
    s_status = "LibriVox: " + title + " - " + String(got) + " new, " + String(skipped) +
               " already had, " + String(failed) + " failed";
  } else {
    // Title from the book's OPDS entry, text from the standard cache URL
    // (cache/epub/<id>/pg<id>.txt). Gutendex only if that fails.
    s_status = "Gutenberg: fetching book info...";
    String title, txt = "https://www.gutenberg.org/cache/epub/" + s_dlId + "/pg" + s_dlId + ".txt";
    {
      String body;
      if (httpsGet("https://www.gutenberg.org/ebooks/" + s_dlId + ".opds", body, 512 * 1024) == 200) {
        std::vector<BookHit> hits;
        if (opdsParse(body, hits, 1)) title = hits[0].title;
        if (!title.length()) {   // single-book feed: title may be the feed title
          int a = body.indexOf("<entry>");
          if (a >= 0) title = xmlTag(body.substring(a), "title");
        }
      }
    }
    if (!title.length()) title = "Gutenberg " + s_dlId;
    title = safeName(title);
    mkdirs("/Books/Gutenberg");
    String dest = "/Books/Gutenberg/" + title + ".txt";
    if (store->exists(dest)) s_status = "Gutenberg: already have " + title;
    else {
      s_status = "Gutenberg: downloading " + title + "...";
      bool ok = httpsGetFile(txt, dest);
      if (!ok) {   // fallback: ask gutendex for a plain-text format URL
        String body;
        if (httpsGet("https://gutendex.com/books/" + s_dlId, body, 512 * 1024) == 200) {
          JsonDocument doc(&psAlloc);
          if (!deserializeJson(doc, body))
            for (JsonPair kv : doc["formats"].as<JsonObject>()) {
              String k = kv.key().c_str();
              if (k.startsWith("text/plain")) { txt = kv.value().as<String>(); if (k.indexOf("utf-8") >= 0) break; }
            }
          if (txt.length()) ok = httpsGetFile(txt, dest);
        }
      }
      s_status = ok ? "Gutenberg: saved " + title : "Gutenberg: download failed";
    }
  }
  Serial.printf("[books] %s\n", s_status.c_str());
  s_busy = false;
}
// Task entry: dlTaskRun's locals are destroyed before the task deletes itself (deleting inside leaked them).
static void dlTask(void* arg) { dlTaskRun(arg); vTaskDelete(nullptr); }
static bool startDl(int kind, const String& id) {
  if (s_busy || !id.length()) return false;
  s_dlKind = kind; s_dlId = id;
  xTaskCreatePinnedToCore(dlTask, "books", 16384, nullptr, 2, nullptr, 0);
  return true;
}

static const char BOOKS_PAGE[] PROGMEM = R"HTML(<!doctype html><meta name=viewport content='width=device-width,initial-scale=1'>
<title>The Shelf - books</title>
<body style='font:16px/1.5 system-ui,sans-serif;background:#241B2F;color:#F0E9E3;max-width:760px;margin:24px auto;padding:0 16px'>
<nav style='margin-bottom:8px'><a href='/' style='color:#7EE8D8;margin-right:14px'>The Shelf</a><a href='/radio' style='color:#7EE8D8;margin-right:14px'>Radio</a><a href='/books' style='color:#7EE8D8;margin-right:14px'>Books</a><a href='/read' style='color:#7EE8D8'>Read</a></nav>
<h2 style='font-family:Georgia,serif'>Free library books</h2>
<p><b>LibriVox</b> audiobooks (public domain, read by volunteers) download chapter
MP3s to Books/LibriVox and play on the speaker with resume. <b>Project Gutenberg</b>
texts download to Books/Gutenberg: read them on the board's screen or on the <a href='/read' style='color:#7EE8D8'>Read</a> page, with read aloud.</p>
<p><input id=q size=34 placeholder='title or author'> <button id=lv>Search LibriVox</button>
<button id=pg>Search Gutenberg</button></p>
<p id=stat></p><div id=res></div>
<h3>On the shelf</h3><div id=local></div>
<script>
const $=id=>document.getElementById(id);
async function search(kind){stat.textContent='Searching...';res.innerHTML='';
 const j=await(await fetch('/api/books/search?kind='+kind+'&q='+encodeURIComponent(q.value))).json();
 stat.textContent=j.length?j.length+' found':'Nothing found.';
 res.innerHTML=j.map(b=>'<p><b>'+b.title+'</b> - '+b.author+' <small>'+b.extra+'</small> '+
  '<button onclick="dl(\''+kind+'\',\''+b.id+'\')">Download</button></p>').join('');}
async function dl(kind,id){const j=await(await fetch('/api/books/download?kind='+kind+'&id='+id,{method:'POST'})).json();
 stat.textContent=j.status;poll();}
async function poll(){const j=await(await fetch('/api/books/status')).json();stat.textContent=j.status;
 if(j.busy)setTimeout(poll,3000);else localBooks();}
async function localBooks(){const j=await(await fetch('/api/books/local')).json();
 local.innerHTML=j.map(b=>'<p>'+b.name+' <small>'+b.extra+'</small> '+
  (b.kind=='lv'?'<button onclick="play(\''+b.path.replace(/'/g,"\\'")+'\')">Play / resume</button>':'<a href="/read?book='+encodeURIComponent(b.path)+'"><button>Read</button></a>')+'</p>').join('')||'None yet.';}
async function play(p){await fetch('/api/books/play?dir='+encodeURIComponent(p),{method:'POST'});
 stat.textContent='Playing on the speaker (resumes where you left off).';}
lv.onclick=()=>search('lv');pg.onclick=()=>search('pg');localBooks();poll();
</script></body>)HTML";


// ---- read aloud pieces + saved reading positions (shared by the touch reader and /read)
String ttsAccent() { String v = "en"; Preferences pr; if (pr.begin("shelfui", true)) { v = pr.getString("ttsacc", "en"); pr.end(); } return v; }
size_t ttsBuild(const String& raw, uint32_t base, std::vector<String>& urls, std::vector<TtsSpan>& spans, size_t maxPieces) {
  String tl = ttsAccent();
  const char* hex = "0123456789ABCDEF";
  size_t i = 0, pieces = 0;
  while (i < raw.length() && pieces < maxPieces) {
    String clean; bool lastSpace = true; size_t j = i, cutRaw = 0, cutClean = 0, spRaw = 0, spClean = 0;
    while (j < raw.length() && clean.length() < 170) {
      char c = raw[j++];
      if (c == '_' || c == '*' || c == '#') continue;
      if ((uint8_t)c < 32 || c == '\t') c = ' ';
      if (c == ' ' && lastSpace) continue;
      clean += c; lastSpace = c == ' ';
      if (c == ' ') {
        spRaw = j; spClean = clean.length();
        if (clean.length() >= 2 && strchr(".!?", clean[clean.length() - 2])) { cutRaw = j; cutClean = clean.length(); }
      }
    }
    if (j < raw.length()) {                      // more text: cut at a good place
      if (cutRaw && cutClean >= 60) { j = cutRaw; clean.remove(cutClean); }
      else if (spRaw) { j = spRaw; clean.remove(spClean); }
    }
    clean.trim();
    if (clean.length()) {
      String enc;
      for (size_t k = 0; k < clean.length(); k++) {
        uint8_t c = clean[k];
        if (isalnum(c) || c == '.' || c == ',' || c == '\'' || c == '-' || c == '!' || c == '?') enc += (char)c;
        else { enc += '%'; enc += hex[c >> 4]; enc += hex[c & 15]; }
      }
      urls.push_back("https://translate.googleapis.com/translate_tts?ie=UTF-8&client=tw-ob&tl=" + tl + "&q=" + enc);
      spans.push_back({base + (uint32_t)i, base + (uint32_t)j});
      pieces++;
    }
    i = j;
  }
  return i;
}
String readerPosKey(char kind, const String& path) {
  uint32_t h = 2166136261u; for (size_t i = 0; i < path.length(); i++) { h ^= (uint8_t)path[i]; h *= 16777619u; }
  char k[12]; snprintf(k, sizeof k, "%c%08x", kind, (unsigned)h); return k;
}

// ---- on-screen search (same catalogs as the web page)
bool booksBusy() { return s_busy; }
static std::vector<BookHit> s_hits; static String s_searchQ; static int s_searchKind = 0;
static volatile bool s_searchBusy = false;
int booksSearchCount() { return s_searchBusy ? -1 : (int)s_hits.size(); }
bool booksSearchResult(int i, String& id, String& title, String& author, String& extra) {
  if (i < 0 || i >= (int)s_hits.size()) return false;
  id = s_hits[i].id; title = s_hits[i].title; author = s_hits[i].author; extra = s_hits[i].extra; return true;
}
static void searchTaskRun(void* arg) {
  s_hits.clear();
  String body;
  if (s_searchKind == 0) {
    String u = "https://librivox.org/api/feed/audiobooks/?format=json&limit=20&title=" + urlEnc("^" + s_searchQ);
    if (httpsGet(u, body, 1024 * 1024) == 200) {
      JsonDocument doc(&psAlloc);
      if (!deserializeJson(doc, body))
        for (JsonObject b : doc["books"].as<JsonArray>()) {
          String author;
          for (JsonObject a : b["authors"].as<JsonArray>()) { if (author.length()) author += ", ";
            author += String(a["first_name"] | "") + " " + String(a["last_name"] | ""); }
          s_hits.push_back({String(b["id"] | ""), String(b["title"] | ""), author,
                            String(b["num_sections"] | "") + " chapters, " + String(b["totaltime"] | "")});
          if (s_hits.size() >= 12) break;
        }
    }
  } else {
    // OPDS first (fast, ~60 KB). Gutendex only as a fallback: it returns
    // 32 full records incl. long summaries (body can pass 1 MB) and was
    // timing out entirely on 2026-12-20.
    int code = opdsSearch(s_searchQ, s_hits, 12);
    if (s_hits.empty()) {
      s_status = "Gutenberg: trying backup catalog...";
      code = httpsGet("https://gutendex.com/books/?languages=en&search=" + urlEnc(s_searchQ),
                      body, 4 * 1024 * 1024);
      Serial.printf("[books] gutendex fallback code %d body %u\n", code, (unsigned)body.length());
      if (code == 200) {
        JsonDocument filter(&psAlloc);
        filter["results"][0]["id"] = true; filter["results"][0]["title"] = true;
        filter["results"][0]["authors"][0]["name"] = true; filter["results"][0]["download_count"] = true;
        JsonDocument doc(&psAlloc);
        if (!deserializeJson(doc, body, DeserializationOption::Filter(filter)))
          for (JsonObject b : doc["results"].as<JsonArray>()) {
            String author;
            for (JsonObject a : b["authors"].as<JsonArray>()) { if (author.length()) author += ", "; author += String(a["name"] | ""); }
            s_hits.push_back({String(b["id"] | 0), String(b["title"] | ""), author,
                              String(b["download_count"] | 0) + " downloads"});
            if (s_hits.size() >= 12) break;
          }
      }
      if (s_hits.empty() && code != 200) {
        s_status = String("Gutenberg search failed (") +
                   (code == -3 ? "timed out" : code == -2 ? "result too big" : code == -1 ? "no connection" : "HTTP " + String(code)) +
                   ") - tap Search Gutenberg to retry";
        s_searchBusy = false; return;
      }
    }
  }
  if (s_searchKind && s_hits.empty()) s_status = "Gutenberg: no matches for " + s_searchQ;
  else s_status = String(s_searchKind ? "Gutenberg" : "LibriVox") + ": " + String(s_hits.size()) + " results for " + s_searchQ;
  Serial.printf("[books] %s\n", s_status.c_str());
  s_searchBusy = false;
}
// Task entry: searchTaskRun's locals are destroyed before the task deletes itself (deleting inside leaked them).
static void searchTask(void* arg) { searchTaskRun(arg); vTaskDelete(nullptr); }
void booksSearchStart(int kind, const String& q) {
  if (s_searchBusy) return;
  s_searchKind = kind; s_searchQ = q; s_searchBusy = true;
  s_status = "Searching...";
  if (xTaskCreatePinnedToCore(searchTask, "booksearch", 24576, nullptr, 2, nullptr, 0) != pdPASS) s_searchBusy = false;
}
bool booksDownloadStart(int kind, const String& id) { return startDl(kind, id); }

bool handleBooksApi(AsyncWebServerRequest* r, const String& url, WebRequestMethod m) {
  if (url == "/books" && m == HTTP_GET) { r->send_P(200, "text/html; charset=utf-8", BOOKS_PAGE); return true; }
  if (url == "/api/books/status") {
    sendJson(r, 200, String("{\"busy\":") + (s_busy ? "true" : "false") + ",\"status\":\"" + jsonEsc(s_status) + "\"}");
    return true;
  }
  if (url == "/api/books/search" && m == HTTP_GET) {
    String kind = r->hasParam("kind") ? r->getParam("kind")->value() : "lv";
    String q = r->hasParam("q") ? r->getParam("q")->value() : "";
    String body, out = "[";
    if (kind == "lv") {
      String u = "https://librivox.org/api/feed/audiobooks/?format=json&limit=20&title=" + urlEnc("^" + q);
      if (httpsGet(u, body, 1024 * 1024) != 200) { sendJson(r, 200, "[]"); return true; }
      JsonDocument doc(&psAlloc);
      if (!deserializeJson(doc, body))
        for (JsonObject b : doc["books"].as<JsonArray>()) {
          String author;
          for (JsonObject a : b["authors"].as<JsonArray>()) { if (author.length()) author += ", ";
            author += String(a["first_name"] | "") + " " + String(a["last_name"] | ""); }
          if (out.length() > 1) out += ",";
          out += "{\"id\":\"" + String(b["id"] | "") + "\",\"title\":\"" + jsonEsc(b["title"] | "") +
                 "\",\"author\":\"" + jsonEsc(author) + "\",\"extra\":\"" +
                 jsonEsc(String(b["num_sections"] | "") + " chapters, " + String(b["totaltime"] | "")) + "\"}";
        }
    } else {
      std::vector<BookHit> hits;
      opdsSearch(q, hits, 20);
      for (auto& h : hits) {
        if (out.length() > 1) out += ",";
        out += "{\"id\":\"" + h.id + "\",\"title\":\"" + jsonEsc(h.title) +
               "\",\"author\":\"" + jsonEsc(h.author) + "\",\"extra\":\"" + jsonEsc(h.extra) + "\"}";
      }
      if (!hits.empty()) { sendJson(r, 200, out + "]"); return true; }
      String u = "https://gutendex.com/books/?languages=en&search=" + urlEnc(q);
      int code = httpsGet(u, body, 4 * 1024 * 1024);
      if (code != 200) { s_status = "Gutenberg search failed (" + String(code) + ") - retry"; sendJson(r, 200, "[]"); return true; }
      JsonDocument filter(&psAlloc);
      filter["results"][0]["id"] = true; filter["results"][0]["title"] = true;
      filter["results"][0]["authors"][0]["name"] = true; filter["results"][0]["download_count"] = true;
      JsonDocument doc(&psAlloc);
      if (!deserializeJson(doc, body, DeserializationOption::Filter(filter)))
        for (JsonObject b : doc["results"].as<JsonArray>()) {
          String author;
          for (JsonObject a : b["authors"].as<JsonArray>()) { if (author.length()) author += ", "; author += String(a["name"] | ""); }
          if (out.length() > 1) out += ",";
          out += "{\"id\":\"" + String(b["id"] | 0) + "\",\"title\":\"" + jsonEsc(b["title"] | "") +
                 "\",\"author\":\"" + jsonEsc(author) + "\",\"extra\":\"" +
                 jsonEsc(String(b["download_count"] | 0) + " downloads") + "\"}";
        }
    }
    sendJson(r, 200, out + "]"); return true;
  }
  if (url == "/api/books/download" && m == HTTP_POST) {
    String kind = r->hasParam("kind") ? r->getParam("kind")->value() : "lv";
    String id = r->hasParam("id") ? r->getParam("id")->value() : "";
    bool ok = startDl(kind == "pg" ? 1 : 0, id);
    sendJson(r, 200, String("{\"ok\":") + (ok ? "true" : "false") + ",\"status\":\"" +
             jsonEsc(ok ? "Download started..." : "Busy - one download at a time") + "\"}");
    return true;
  }
  if (url == "/api/books/local" && m == HTTP_GET) {
    String out = "[";
    std::vector<DirEnt> v;
    if (listDir("/Books/LibriVox", v))
      for (auto& e : v) if (e.dir) {
        std::vector<DirEnt> ch; listDir("/Books/LibriVox/" + e.name, ch);
        int n = 0; for (auto& c : ch) if (!c.dir) n++;
        if (out.length() > 1) out += ",";
        out += "{\"kind\":\"lv\",\"name\":\"" + jsonEsc(e.name) + "\",\"path\":\"" +
               jsonEsc("/Books/LibriVox/" + e.name) + "\",\"extra\":\"" + String(n) + " chapters\"}";
      }
    v.clear();
    if (listDir("/Books/Gutenberg", v))
      for (auto& e : v) if (!e.dir && e.name.endsWith(".txt")) {
        if (out.length() > 1) out += ",";
        out += "{\"kind\":\"pg\",\"name\":\"" + jsonEsc(e.name) + "\",\"path\":\"" +
               jsonEsc("/Books/Gutenberg/" + e.name) + "\",\"extra\":\"read on screen\"}";
      }
    sendJson(r, 200, out + "]"); return true;
  }
  if (url == "/api/books/play" && m == HTTP_POST) {
    String dir = r->hasParam("dir") ? r->getParam("dir")->value() : "";
    std::vector<DirEnt> v; std::vector<String> paths;
    if (listDir(dir, v)) {
      std::sort(v.begin(), v.end(), [](const DirEnt& a, const DirEnt& b) { return a.name < b.name; });
      for (auto& e : v) if (!e.dir && spkCanPlay(e.name)) paths.push_back(dir + "/" + e.name);
    }
    if (paths.empty()) { sendErr(r, 404, "No chapters there yet"); return true; }
    Preferences pr; int idx = 0; uint32_t pos = 0;
    if (pr.begin("lvresume", true)) {
      if (pr.getString("dir", "") == dir) { idx = pr.getInt("idx", 0); pos = pr.getUInt("pos", 0); }
      pr.end();
    }
    if (idx < 0 || idx >= (int)paths.size()) { idx = 0; pos = 0; }
    spkPlayListAt(paths, idx, pos);
    sendJson(r, 200, "{\"ok\":true}"); return true;
  }
  return false;
}
#endif

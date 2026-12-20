// Windows share (SMB) source for The Shelf (Tidy-Pro-Plus new version).
//
// Browse a Windows/Samba share read-only and play from it:
//   /smb                    settings + browse page (served by the board itself,
//                           because the Shelf web app in the www partition is a
//                           ready-made image we can't add pages to)
//   GET  /api/smb/config    current settings (never returns the password)
//   POST /api/smb/config    save settings {host,share,domain,user,pass}
//   GET  /api/smb/list?path=Music
//   POST /api/smb/play      {path} -> the P4 speaker (mp3/wav/midi)
//   GET  /api/smb/stream?path=Videos/clip.mp4   ranged stream for the browser
//                           (music and video play in the browser from here)
//
// Credentials live only on the device (NVS "smb" namespace, same as the Wi-Fi
// password). Each request opens its own SMB connection, so the speaker, a
// browser stream and a listing never fight over one session. Protocol core:
// smb2.cpp (SMB 2.0.2/2.1, NTLMv2, signing; read-only by design).
#include "shelf.h"
#include "smb_shelf.h"
#include "smb2.h"
#include <WiFi.h>
#include <Preferences.h>
#include <lwip/sockets.h>
#include <lwip/netdb.h>
#include <esp_random.h>
#include <sys/time.h>
#include <memory>
#if defined(SHELF_P4)
#include "p4_speaker.h"
#endif

namespace {

struct SmbCfg { String host, share, domain, user, pass; };

SmbCfg loadCfg() {
  SmbCfg c;
  Preferences p;
  if (p.begin("smb", true)) {
    c.host = p.getString("host", ""); c.share = p.getString("share", "");
    c.domain = p.getString("domain", ""); c.user = p.getString("user", "");
    c.pass = p.getString("pass", "");
    p.end();
  }
  return c;
}
bool saveCfg(const SmbCfg& c) {
  Preferences p;
  if (!p.begin("smb", false)) return false;
  p.putString("host", c.host); p.putString("share", c.share);
  p.putString("domain", c.domain); p.putString("user", c.user);
  if (c.pass.length()) p.putString("pass", c.pass);   // blank = keep the old one
  p.end();
  return true;
}

// ---- socket hooks for the portable client
struct SockCtx { int fd = -1; };
bool sockConnect(void* v, const char* host, uint16_t port) {
  auto* c = (SockCtx*)v;
  addrinfo hints{}; hints.ai_socktype = SOCK_STREAM; hints.ai_family = AF_INET;
  addrinfo* res = nullptr;
  char ps[8]; snprintf(ps, sizeof ps, "%u", port);
  if (getaddrinfo(host, ps, &hints, &res) != 0 || !res) return false;
  c->fd = socket(res->ai_family, SOCK_STREAM, 0);
  bool ok = c->fd >= 0 && connect(c->fd, res->ai_addr, res->ai_addrlen) == 0;
  freeaddrinfo(res);
  if (!ok) { if (c->fd >= 0) close(c->fd); c->fd = -1; return false; }
  timeval tv{8, 0};
  setsockopt(c->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  setsockopt(c->fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
  int one = 1; setsockopt(c->fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
  return true;
}
bool sockWrite(void* v, const uint8_t* d, size_t n) {
  auto* c = (SockCtx*)v;
  while (n) { int w = send(c->fd, d, n, 0); if (w <= 0) return false; d += w; n -= w; }
  return true;
}
bool sockRead(void* v, uint8_t* d, size_t n) {
  auto* c = (SockCtx*)v;
  while (n) { int r = recv(c->fd, d, n, 0); if (r <= 0) return false; d += r; n -= r; }
  return true;
}
void sockClose(void* v) { auto* c = (SockCtx*)v; if (c->fd >= 0) close(c->fd); c->fd = -1; }
void sockRandom(void*, uint8_t* out, size_t n) { esp_fill_random(out, n); }
uint64_t sockTime(void*) { timeval tv; gettimeofday(&tv, nullptr); return tv.tv_sec; }

// One live SMB connection + its socket. Heap-held so streams/readers can own it.
struct Conn {
  SockCtx sock;
  Smb2Client client;
  Conn() : client(SmbHooks{sockConnect, sockWrite, sockRead, sockClose, sockRandom, sockTime, &sock}) {}
  bool open(std::string& err) {
    SmbCfg c = loadCfg();
    if (!c.host.length() || !c.share.length()) { err = "set the Windows share up first (host + share name)"; return false; }
    if (!staOK && !apActive) { err = "not on Wi-Fi yet"; return false; }
    return client.connect(c.host.c_str(), c.share.c_str(), c.domain.c_str(),
                          c.user.c_str(), c.pass.c_str(), err);
  }
};

String param(AsyncWebServerRequest* r, const char* name) {
  return r->hasParam(name) ? r->getParam(name)->value() : String();
}

const char* kPage = R"HTML(<!doctype html><html><head><meta charset=utf-8>
<meta name=viewport content="width=device-width,initial-scale=1">
<title>The Shelf - Windows share</title>
<style>body{font-family:system-ui,sans-serif;margin:1em;max-width:44em}label{display:block;margin:.4em 0}
input{width:100%;padding:.4em}button{padding:.4em 1em;margin:.3em .3em .3em 0}
.row{padding:.35em;border-bottom:1px solid #ccc}.row a{text-decoration:none}
#msg{white-space:pre-wrap;color:#a00}video,audio{width:100%}</style></head><body>
<h2>Windows share</h2>
<p>Read-only. The password is stored on the board only.</p>
<label>Computer (name or IP)<input id=host></label>
<label>Share name<input id=share placeholder="Music"></label>
<label>Domain / workgroup (blank for a local account)<input id=domain></label>
<label>User<input id=user></label>
<label>Password (blank keeps the saved one)<input id=pass type=password></label>
<button onclick=save()>Save</button><button onclick=browse('')>Browse</button>
<div id=msg></div><div id=player></div><div id=list></div>
<script>
let cur='';
async function j(u,o){const r=await fetch(u,o);const t=await r.text();
 try{return JSON.parse(t)}catch(e){throw new Error(t||r.status)}}
async function load(){try{const c=await j('/api/smb/config');
 for(const k of['host','share','domain','user'])document.getElementById(k).value=c[k]||'';
 if(c.hasPass)document.getElementById('pass').placeholder='saved';
 }catch(e){msg(e)}}
function msg(e){document.getElementById('msg').textContent=e?String(e.message||e):''}
async function save(){msg('');try{await j('/api/smb/config',{method:'POST',
 headers:{'Content-Type':'application/json'},body:JSON.stringify({
 host:host.value.trim(),share:share.value.trim(),domain:domain.value.trim(),
 user:user.value.trim(),pass:pass.value})});pass.value='';msg('Saved.');browse('');
 }catch(e){msg(e)}}
function esc(s){return s.replace(/[&<>"]/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;'}[c]))}
async function browse(path){msg('');cur=path;list.innerHTML='Loading...';
 try{const d=await j('/api/smb/list?path='+encodeURIComponent(path));
  let h=path?'<div class=row><a href=# onclick="browse(\''+
   esc(path.split('/').slice(0,-1).join('/'))+'\');return false">.. up</a></div>':'';
  for(const e of d.entries){const p=path?path+'/'+e.name:e.name;
   h+='<div class=row>'+(e.dir?'<a href=# onclick="browse(\''+esc(p)+'\');return false">&#128193; '+esc(e.name)+'</a>'
    :esc(e.name)+' <small>'+e.size+' bytes</small> '+
     '<button onclick="play(\''+esc(p)+'\')">Play here</button>'+
     '<button onclick="speaker(\''+esc(p)+'\')">Speaker</button>')+'</div>'}
  list.innerHTML=h||'Empty.';
 }catch(e){list.innerHTML='';msg(e)}}
function play(p){const u='/api/smb/stream?path='+encodeURIComponent(p);
 const v=/\.(mp4|m4v|webm|mov|mkv|avi)$/i.test(p);
 player.innerHTML=v?'<video controls autoplay src="'+u+'"></video>'
  :'<audio controls autoplay src="'+u+'"></audio>'}
async function speaker(p){msg('');try{await j('/api/smb/play',{method:'POST',
 headers:{'Content-Type':'application/json'},body:JSON.stringify({path:p})});
 msg('Playing on the speaker: '+p)}catch(e){msg(e)}}
load();
</script></body></html>)HTML";

}  // namespace

#if defined(SHELF_P4)
// Speaker reader over SMB: own connection, sequential reads with a small cache.
struct SmbReader : SpkReader {
  std::shared_ptr<Conn> conn;
  Smb2Client::File file;
  uint64_t at = 0;
  bool open(const String& path, String& err) {
    conn = std::make_shared<Conn>();
    std::string e;
    if (!conn->open(e)) { err = e.c_str(); return false; }
    if (!conn->client.openFile(path.c_str(), file, e)) { err = e.c_str(); return false; }
    return true;
  }
  int read(uint8_t* buf, int n) override {
    std::string e;
    int got = conn->client.readFile(file, at, buf, n, e);
    if (got > 0) at += got;
    return got < 0 ? 0 : got;
  }
  bool seek(uint64_t pos) override { at = pos; return true; }
  uint64_t size() override { return file.size; }
  uint64_t pos() override { return at; }
  ~SmbReader() override { if (conn && file.open) conn->client.closeFile(file); }
};
SpkReader* smbOpenReader(const String& path, String& err) {
  auto* r = new SmbReader();
  if (!r->open(path, err)) { delete r; return nullptr; }
  return r;
}
#endif

bool handleSmbApi(AsyncWebServerRequest* r, const String& url, WebRequestMethod m) {
  if (url == "/smb" && m == HTTP_GET) {
    r->send(200, "text/html; charset=utf-8", kPage);
    return true;
  }
  if (!url.startsWith("/api/smb/")) return false;

  if (url == "/api/smb/config" && m == HTTP_GET) {
    SmbCfg c = loadCfg();
    String body = String("{\"host\":\"") + jsonEsc(c.host) + "\",\"share\":\"" + jsonEsc(c.share) +
                  "\",\"domain\":\"" + jsonEsc(c.domain) + "\",\"user\":\"" + jsonEsc(c.user) +
                  "\",\"hasPass\":" + (c.pass.length() ? "true" : "false") + "}";
    sendJson(r, 200, body);
    return true;
  }
  if (url == "/api/smb/config" && m == HTTP_POST) {
    JsonDocument doc;
    if (!parseBody(r, doc)) { sendErr(r, 400, "Bad settings."); return true; }
    SmbCfg c;
    c.host = doc["host"] | ""; c.share = doc["share"] | "";
    c.domain = doc["domain"] | ""; c.user = doc["user"] | ""; c.pass = doc["pass"] | "";
    c.host.trim(); c.share.trim();
    while (c.share.startsWith("/") || c.share.startsWith("\\")) c.share.remove(0, 1);
    if (!saveCfg(c)) { sendErr(r, 500, "Couldn't save."); return true; }
    Serial.printf("[smb] share set to \\\\%s\\%s (user %s)\n", c.host.c_str(), c.share.c_str(), c.user.c_str());
    sendJson(r, 200, "{\"ok\":true}");
    return true;
  }
  if (url == "/api/smb/list" && m == HTTP_GET) {
    String path = param(r, "path");
    auto conn = std::make_shared<Conn>();
    std::string err;
    if (!conn->open(err)) { sendErr(r, 502, err.c_str()); return true; }
    std::vector<SmbEntry> entries;
    if (!conn->client.list(path.c_str(), entries, err)) { sendErr(r, 502, err.c_str()); return true; }
    String body = "{\"path\":\"" + jsonEsc(path) + "\",\"entries\":[";
    bool first = true;
    for (auto& e : entries) {
      if (!first) body += ",";
      first = false;
      body += "{\"name\":\"" + jsonEsc(String(e.name.c_str())) + "\",\"dir\":" + (e.dir ? "true" : "false") +
              ",\"size\":" + String((uint64_t)e.size) + ",\"mtime\":" + String((uint64_t)e.mtimeMs) + "}";
    }
    body += "]}";
    sendBody(r, 200, "application/json", std::move(body));
    return true;
  }
  if (url == "/api/smb/play" && m == HTTP_POST) {
#if defined(SHELF_P4)
    JsonDocument doc;
    if (!parseBody(r, doc)) { sendErr(r, 400, "Bad request."); return true; }
    String path = doc["path"] | "";
    if (!path.length() || !spkCanPlay(path)) {
      sendErr(r, 400, "The speaker plays MP3, Opus, WAV and MIDI. Use Play here for other files.");
      return true;
    }
    std::vector<String> list = {"smb:" + path};
    spkPlayList(list, 0, false);
    screenShowing("Windows share", path);
    sendJson(r, 200, "{\"ok\":true}");
#else
    sendErr(r, 501, "No speaker on this board. Use Play here.");
#endif
    return true;
  }
  if (url == "/api/smb/stream" && m == HTTP_GET) {
    String path = param(r, "path");
    if (!path.length()) { sendErr(r, 400, "No file."); return true; }
    auto conn = std::make_shared<Conn>();
    std::string err;
    if (!conn->open(err)) { sendErr(r, 502, err.c_str()); return true; }
    auto file = std::make_shared<Smb2Client::File>();
    if (!conn->client.openFile(path.c_str(), *file, err)) { sendErr(r, 502, err.c_str()); return true; }
    uint64_t size = file->size, start = 0, end = size ? size - 1 : 0;
    bool ranged = false;
    if (r->hasHeader("Range") && size > 0) {
      String rg = r->header("Range");
      if (rg.startsWith("bytes=")) {
        rg = rg.substring(6);
        int dash = rg.indexOf('-');
        String a = rg.substring(0, dash), b = rg.substring(dash + 1);
        int comma = b.indexOf(','); if (comma >= 0) b = b.substring(0, comma);
        if (!a.length()) { uint64_t suf = strtoull(b.c_str(), nullptr, 10); start = suf >= size ? 0 : size - suf; }
        else { start = strtoull(a.c_str(), nullptr, 10); if (b.length()) end = strtoull(b.c_str(), nullptr, 10); }
        if (end >= size) end = size - 1;
        if (start > end) {
          AsyncWebServerResponse* res = r->beginResponse(416, "text/plain", "range");
          res->addHeader("Content-Range", String("bytes */") + String(size));
          r->send(res);
          return true;
        }
        ranged = true;
      }
    }
    uint64_t len = size ? end - start + 1 : 0;
    AsyncWebServerResponse* res = r->beginResponse(mimeFor(path), (size_t)len,
      [conn, file, start, len](uint8_t* buf, size_t maxLen, size_t index) mutable -> size_t {
        if (index >= len) return 0;
        size_t want = std::min<size_t>({maxLen, (size_t)(len - index), 8192});
        std::string e;
        int got = conn->client.readFile(*file, start + index, buf, want, e);
        return got > 0 ? (size_t)got : 0;
      });
    res->addHeader("Accept-Ranges", "bytes");
    res->addHeader("Cache-Control", "no-cache");
    if (ranged) {
      res->setCode(206);
      res->addHeader("Content-Range", String("bytes ") + String(start) + "-" + String(end) + "/" + String(size));
    }
    r->send(res);
    return true;
  }
  sendErr(r, 404, "Not found");
  return true;
}

// The Shelf for Heltec V4 - the six shelves (Pictures, Music, Videos, Games, Programs, Books)
// Mirrors the file routes in The Shelf's server.js so its own web app works unchanged.
#include "shelf.h"
#if defined(SHELF_P4)
#include "kiwi_relay_py.h"
#endif
#if defined(SHELF_P4)
#include "p4_speaker.h"
#include "p4_books.h"
#endif
#if CONFIG_IDF_TARGET_ESP32
#include <esp32/rom/miniz.h>
#elif CONFIG_IDF_TARGET_ESP32P4
#include "miniz.h"            // ESP-IDF 5 / ESP32-P4: the ROM's miniz header lives here
#else
#include <esp32s3/rom/miniz.h>
#endif
#include <algorithm>
#include <map>

static const char* PLAYS_FILE = DATA_ROOT "/play-counts.json";
static const char* META_FILE  = DATA_ROOT "/music-meta.json";

static String catDir(const String& cat) { return "/" + cat; }
// Relative path under a shelf with each segment sanitized ("Album/pic.avif"):
// listFiles returns subfolder names, so delete/rename must not flatten them
// to the shelf root (in-place photo conversion deletes the original).
static String safeRelPath(String rel) {
  rel.replace("\\", "/");
  String clean; int depth = 0;
  while (rel.length() && depth < 8) {
    int i = rel.indexOf('/');
    String seg = sanitizeFilename(i < 0 ? rel : rel.substring(0, i));
    rel = i < 0 ? "" : rel.substring(i + 1);
    if (seg.length() && seg != "file") { clean += (clean.length() ? "/" : "") + seg; depth++; }
  }
  return clean;
}

static uint32_t gen = 0;
uint32_t artGen() { if (!gen) gen = esp_random() | 1; return gen; }   // fresh after a restart
void bumpArtGen() { gen = artGen() + 1; }
static String thumbPath(const char* kind, const String& cat, const String& name) {
  return String(DATA_ROOT "/") + kind + "/" + fnvHex(cat + "/" + name) + ".jpg";
}
static bool thumbable(const String& cat) { return cat == "Games" || cat == "Programs" || cat == "Books"; }

// Files under a shelf, including Artist/Album/... subfolders (folder upload):
// names come back relative ("Artist/Album/track.mp3"), depth-capped.
static void listDirRecursive(const String& dir, std::vector<DirEnt>& out, const String& prefix = "", int depth = 0) {
  std::vector<DirEnt> v; listDir(dir, v);
  for (auto& e : v) {
    if (e.name.startsWith(".")) continue;
    if (e.dir) { if (depth < 3) listDirRecursive(dir + "/" + e.name, out, prefix + e.name + "/", depth + 1); }
    else { e.name = prefix + e.name; out.push_back(std::move(e)); }
    if (out.size() > 20000) return;
  }
}

// ------------------------------------------------------------ category counts (cached)
static int counts[NUM_CATEGORIES] = {-1, -1, -1, -1, -1, -1, -1, -1, -1};
void invalidateCounts() { for (int& c : counts) c = -1; statsDirty = true; }
static int countDirRecursive(const String& dir, int depth) {
  // Count in place, one entry at a time: building a DirEnt list just to count it
  // allocated a small internal-RAM String per file (Music alone is ~2,000), and
  // /api/categories recounts every shelf after each upload/edit/delete.
  int n = 0;
  std::vector<String> subs;
  forEachEntry(dir, [&](const char* name, uint64_t, bool isDir) {
    if (name[0] == '.') return true;
    if (isDir) { if (depth < 3) subs.push_back(dir + "/" + name); }
    else n++;
    return true;
  });
  for (auto& s : subs) n += countDirRecursive(s, depth + 1);
  return n;
}
int countCategory(const String& cat) {
  for (int i = 0; i < NUM_CATEGORIES; i++) if (cat == CATEGORIES[i]) {
    if (counts[i] >= 0) return counts[i];
    return counts[i] = countDirRecursive(catDir(cat), 0);
  }
  return 0;
}

// ------------------------------------------------------------ play counts
static int bumpPlay(const String& cat, const String& name) {
  FsGuard g;
  JsonDocument doc(&psAlloc);
  if (!loadJsonFile(PLAYS_FILE, doc) || !doc.is<JsonObject>()) doc.to<JsonObject>();
  String key = cat + "/" + name;
  int n = (doc[key] | 0) + 1;
  doc[key] = n;
  saveJsonFile(PLAYS_FILE, doc);
  return n;
}

// Moves everything The Shelf remembers about a file (plays, thumbnails, art, game cache)
// when it's renamed, moved or deleted. to* empty = forget it.
static void migrateExtras(const String& fc, const String& fn, const String& tc, const String& tn) {
  FsGuard g;
  JsonDocument doc(&psAlloc);
  if (loadJsonFile(PLAYS_FILE, doc) && doc.is<JsonObject>()) {
    String k = fc + "/" + fn;
    if (doc[k].is<int>()) {
      int v = doc[k]; doc.remove(k);
      if (tc.length()) doc[tc + "/" + tn] = v;
      saveJsonFile(PLAYS_FILE, doc);
    }
  }
  for (const char* kind : {"video-thumbs", "file-thumbs", "album-art"}) {
    String a = thumbPath(kind, fc, fn);
    if (!store->exists(a)) continue;
    if (tc.length()) moveFile(a, thumbPath(kind, tc, tn)); else store->remove(a);
    bumpArtGen();
  }
  String cache = String(PLAY_ROOT "/") + md5hex(fc + "/" + fn);
  if (store->exists(cache)) removeAll(cache);
  if (isSongShelf(fc) || isSongShelf(tc)) markMusicDirty();
  invalidateCounts();
}

// Songs shrunk to Opus used to sit on Music beside the MP3s: at start-up they move to the Music (Opus)
// shelf, with their plays and album art.
void moveOpusOffMusic() {
  std::vector<String> names;
  forEachEntry("/Music", [&](const char* name, uint64_t, bool dir) {
    if (!dir) { String n = name; String e = extOf(n); e.toLowerCase(); if (e == "opus") names.push_back(n); }
    return names.size() < 2000;
  });
  if (names.empty()) return;
  mkdirs("/Opus");
  int moved = 0;
  for (auto& n : names) {
    String to = uniqueName("/Opus", n);
    if (!moveFile("/Music/" + n, "/Opus/" + to)) continue;
    migrateExtras("Music", n, "Opus", to);
    moved++;
  }
  Serial.printf("[shelf] moved %d Opus song%s from Music to the Music (Opus) shelf\n", moved, moved == 1 ? "" : "s");
}

// eQSL cards used to download into Pictures/eQSL, so Photo Slide/Photo Frame (which scan
// Pictures recursively) mixed cards in with photographs. Cards now have their own eQSL shelf
// at the card root: at start-up everything under Pictures/eQSL moves there, subfolders kept,
// name clashes renamed, and the old folder is removed once empty. Runs every boot, so cards
// dropped back into Pictures/eQSL (old web page, PC copy) are swept out again.
static void moveEqslDir(const String& from, const String& to, int& moved) {
  std::vector<DirEnt> v; listDir(from, v, 3000);
  for (auto& e : v) {
    if (e.name.startsWith(".")) continue;
    if (e.dir) { mkdirs(to + "/" + e.name); moveEqslDir(from + "/" + e.name, to + "/" + e.name, moved); }
    else if (moveFile(from + "/" + e.name, to + "/" + uniqueName(to, e.name))) moved++;
  }
  store->rmdir(from);   // only succeeds once empty
}
void moveEqslOutOfPictures() {
  if (!store->exists("/Pictures/eQSL")) return;
  mkdirs("/eQSL");
  int moved = 0;
  moveEqslDir("/Pictures/eQSL", "/eQSL", moved);
  if (moved) { invalidateCounts(); Serial.printf("[shelf] moved %d eQSL card%s from Pictures/eQSL to the eQSL shelf\n", moved, moved == 1 ? "" : "s"); }
}

// ------------------------------------------------------------ listing
struct Entry { String name; uint64_t size; uint64_t mt; };

// The list is sent a piece at a time (one file's entry, then the next), so even a big shelf
// never needs the whole answer in memory at once: a plain ESP32 has no PSRAM, and building
// ~100 KB for 238 songs in one block didn't fit there.
struct ListState {
  String cat;
  std::vector<DirEnt> v;
  std::vector<uint64_t> haveArt, haveThumb;
  JsonDocument plays{&psAlloc}, meta{&psAlloc};
  size_t i = 0;              // next entry to write
  String chunk; size_t pos = 0;
  bool opened = false, closed = false;
  bool reader = false;       // counted in musicReaders while this list is being sent
  ~ListState() { if (reader) musicReaders--; }
};

// A song whose header doesn't match its extension is corrupt (truncated or
// hybrid mass-upload, wrong bytes under the name): flag it in the listing so
// the web UI can mark it for re-upload instead of silently failing to play.
// Cached by name+size+mtime; only the first bytes are read.
static bool audioHeaderBad(const String& cat, const DirEnt& e) {
  String ext = extOf(e.name); ext.toLowerCase();
  static const char* const EXTS[] = {"mp3","opus","ogg","oga","wav","flac","m4a","aac","mid","midi",nullptr};
  bool known = false; for (int i = 0; EXTS[i]; i++) if (ext == EXTS[i]) known = true;
  if (!known) return false;
  if (e.size < 1024) return true;
  static std::map<String,bool> cache;
  String key = cat + "/" + e.name + "|" + String((unsigned long long)e.size) + "|" + String((unsigned long long)e.mtimeMs);
  auto it = cache.find(key);
  if (it != cache.end()) return it->second;
  uint8_t h[512]; int n = 0;
  { FsGuard g; File f = store->open(catDir(cat) + "/" + e.name, FILE_READ);
    if (f) { n = f.read(h, sizeof h); f.close(); } }
  bool ok = false;
  auto has = [&](const char* magic, int at) {
    size_t m = strlen(magic); return n >= at + (int)m && !memcmp(h + at, magic, m); };
  auto find = [&](const char* magic, int within) {
    size_t m = strlen(magic);
    for (int i = 0; i + (int)m <= n && i < within; i++) if (!memcmp(h + i, magic, m)) return true;
    return false; };
  if (ext == "mp3") ok = has("ID3", 0) || find("\xff\xfb", 256) || find("\xff\xf3", 256) || find("\xff\xf2", 256);
  else if (ext == "opus") ok = has("OggS", 0) && find("OpusHead", 128);
  else if (ext == "ogg" || ext == "oga") ok = has("OggS", 0);
  else if (ext == "wav") ok = has("RIFF", 0) && has("WAVE", 8);
  else if (ext == "flac") ok = has("fLaC", 0);
  else if (ext == "m4a") ok = has("ftyp", 4);
  else if (ext == "aac") ok = has("ADIF", 0) || has("ftyp", 4) || (n > 1 && h[0] == 0xFF && (h[1] & 0xF6) == 0xF0);
  else if (ext == "mid" || ext == "midi") ok = has("MThd", 0);
  if (cache.size() > 4096) cache.clear();
  cache[key] = !ok;
  return !ok;
}

static void entryJson(ListState& s, const DirEnt& e, String& o) {
  const String& cat = s.cat;
  String url = "/shared/" + cat + "/";
  for (size_t i = 0; i < e.name.length(); i++) {
    uint8_t c = e.name[i];
    if (isalnum(c) || strchr("-_.!~*'()/", c)) url += (char)c;
    else { char b[4]; snprintf(b, sizeof b, "%%%02X", c); url += b; }
  }
  StrOut so(o); StrOut* out = &so;
  int pc = s.plays[cat + "/" + e.name] | 0;
  out->printf("{\"name\":\"%s\",\"size\":%llu,\"sizeLabel\":\"%s\",\"modified\":%llu,\"added\":%llu,"
              "\"kind\":\"%s\",\"ext\":\"%s\",\"url\":\"%s\",\"plays\":%d",
              jsonEsc(e.name).c_str(), (unsigned long long)e.size, humanSize(e.size).c_str(),
              (unsigned long long)e.mtimeMs, (unsigned long long)e.mtimeMs, fileKind(e.name).c_str(), jsonEsc(extOf(e.name)).c_str(),
              jsonEsc(url).c_str(), pc);
  if (isSongShelf(cat)) {
    if (audioHeaderBad(cat, e)) out->print(",\"bad\":true");
    String art = thumbPath("album-art", cat, e.name);
    if (hasHash(s.haveArt, art.substring(art.lastIndexOf('/') + 1))) out->printf(",\"artUrl\":\"/data-files/album-art/%s?v=%llx-%x\"", art.substring(art.lastIndexOf('/') + 1).c_str(), (unsigned long long)e.mtimeMs, artGen());
    else out->print(",\"artUrl\":null");
    const char* a = s.meta[cat == "Opus" ? "Opus/" + e.name : e.name]["a"] | (const char*)nullptr;
    if (a && *a) out->printf(",\"artist\":\"%s\"", jsonEsc(a).c_str()); else out->print(",\"artist\":null");
  }
  if (cat == "Videos" || thumbable(cat)) {
    const char* kind = cat == "Videos" ? "video-thumbs" : "file-thumbs";
    String t = thumbPath(kind, cat, e.name);
    if (hasHash(s.haveThumb, t.substring(t.lastIndexOf('/') + 1))) out->printf(",\"thumbUrl\":\"/data-files/%s/%s?v=%llx-%x\"", kind, t.substring(t.lastIndexOf('/') + 1).c_str(), (unsigned long long)e.mtimeMs, artGen());
    else out->print(",\"thumbUrl\":null");
  }
  out->print("}");
}

// fills the network's buffer from the list, writing entries as they're needed
static size_t fillList(ListState& s, uint8_t* buf, size_t maxLen) {
  size_t n = 0;
  while (n < maxLen) {
    if (s.pos < s.chunk.length()) {
      size_t k = std::min(maxLen - n, (size_t)(s.chunk.length() - s.pos));
      memcpy(buf + n, s.chunk.c_str() + s.pos, k); s.pos += k; n += k; continue;
    }
    s.chunk = ""; s.pos = 0;
    if (!s.opened) { s.opened = true; s.chunk = "["; continue; }
    if (s.i < s.v.size()) {
      if (s.i) s.chunk = ",";
      try { entryJson(s, s.v[s.i], s.chunk); } catch (...) { s.chunk = s.i ? "," : ""; s.chunk += "{\"name\":\"\"}"; }
      s.i++; continue;
    }
    if (!s.closed) { s.closed = true; s.chunk = "]"; continue; }
    break;
  }
  return n;
}

static void listFiles(AsyncWebServerRequest* r, const String& cat) {
  auto s = std::make_shared<ListState>();
  s->cat = cat;
  if (isSongShelf(cat)) { musicReaders++; s->reader = true; }   // the background scan waits
  listDirRecursive(catDir(cat), s->v);
  s->v.erase(std::remove_if(s->v.begin(), s->v.end(), [](const DirEnt& e) { return e.dir || e.name.startsWith("."); }), s->v.end());
  // which songs/videos/games already have art or a thumbnail: one look at each folder
  if (isSongShelf(cat)) s->haveArt = dirHashes(DATA_ROOT "/album-art");
  if (cat == "Videos") s->haveThumb = dirHashes(DATA_ROOT "/video-thumbs");
  else if (thumbable(cat)) s->haveThumb = dirHashes(DATA_ROOT "/file-thumbs");
  std::sort(s->v.begin(), s->v.end(), [](const DirEnt& a, const DirEnt& b) { return a.mtimeMs > b.mtimeMs; });
  loadJsonFile(PLAYS_FILE, s->plays);
  // Artists from the songs' tags. Without PSRAM (a plain ESP32) the whole file doesn't fit next to
  // everything else, so the list goes without them there (most songs are named "Artist - Title").
  if (isSongShelf(cat) && ESP.getPsramSize() > 0) loadJsonFile(META_FILE, s->meta);
  AsyncWebServerResponse* res = r->beginChunkedResponse("application/json",
    [s](uint8_t* buf, size_t maxLen, size_t) -> size_t { return fillList(*s, buf, maxLen); });
  res->addHeader("Cache-Control", "no-store");
  r->send(res);
}

// ------------------------------------------------------------ uploads (multipart)

static UploadCtx* uploadOf(AsyncWebServerRequest* r) {
  UploadCtx* u = (UploadCtx*)r->_tempObject;
  return (u && u->magic == UPLOAD_MAGIC) ? u : nullptr;
}

// Writes whatever is waiting in the buffer, in one big block (far quicker on an SD card than
// the ~1.4 KB pieces the network hands us), then makes it stick so the file's size on the card
// is up to date. If the card refuses the block, reopen the file and put the block back where
// it belongs, up to 3 more times, before giving up on the upload.
static bool uploadFlush(AsyncWebServerRequest* r, UploadCtx* u) {
  if (!u->fill) return true;
  bool ok = writeBlockRetry(r->_tempFile, u->full, u->buf, u->fill, u->synced);
  if (ok) u->retries = 0;
  u->fill = 0;
  return ok;
}
static void uploadFail(AsyncWebServerRequest* r, UploadCtx* u, uint8_t err) {
  u->err = err; u->fill = 0;
  if (r->_tempFile) r->_tempFile.close();
  if (u->full[0]) store->remove(u->full);
}

void handleUploadPart(AsyncWebServerRequest* r, const String& filename, size_t index, uint8_t* data, size_t len, bool final) {
  UploadCtx* u = uploadOf(r);
  if (!u) {
    if (r->_tempObject) return;
    u = (UploadCtx*)cardBufAlloc(sizeof(UploadCtx) + UPLOAD_BUF);
    if (u) memset(u, 0, sizeof(UploadCtx));
    if (!u) return;
    u->magic = UPLOAD_MAGIC;
    u->media = r->url() == "/api/portal/posts/media";
    r->_tempObject = u;
    // The web server drops a connection after 3 s without new data. A big upload can pause
    // longer than that while the card catches up, so give it 30 s.
    if (r->client()) r->client()->setRxTimeout(30);
  }
  if (index == 0) {
    if (r->_tempFile) { uploadFlush(r, u); r->_tempFile.close(); }
    if (u->err) return;
    String dir, name;
    if (u->media) {
      String e = extOf(filename);
      String kind = fileKind(filename);
      if (kind != "image" && kind != "video") { u->err = 3; return; }
      if (e == "svg") { u->err = 3; return; }
      strlcpy(u->mediaType, kind == "video" ? "video" : "image", sizeof u->mediaType);
      dir = DATA_ROOT "/portal-media";
      name = uuid4() + "." + (e.length() ? e : String(kind == "video" ? "webm" : "png"));
    } else {
      String cat = r->hasParam("category", true) ? r->getParam("category", true)->value() : "";
      if (!isCategory(cat)) { u->err = 1; return; }
      // an .opus song headed for Music goes on the Opus shelf, an MP3 etc. dropped on Opus goes to Music
      { String e = extOf(filename); e.toLowerCase();
        if (cat == "Music" && e == "opus") cat = "Opus";
        else if (cat == "Opus" && e != "opus" && fileKind(filename) == "audio") cat = "Music"; }
      strlcpy(u->cat, cat.c_str(), sizeof u->cat);
      dir = catDir(cat);
      // Folder upload (/upload-folder): a relpath form field before the file keeps
      // Artist/Album/... under the shelf and skips files already there (err 5),
      // so a whole library can be sent at once and re-sent to resume.
      String rel = r->hasParam("relpath", true) ? r->getParam("relpath", true)->value() : "";
      if (rel.length()) {
        rel.replace("\\", "/");
        String clean; int depth = 0;
        for (int i = 0; i <= (int)rel.length(); i++) {
          if (i == (int)rel.length() || rel[i] == '/') {
            String seg = sanitizeFilename(rel.substring(0, i));
            rel = rel.substring(i + 1); i = -1;
            if (seg.length() && seg != "file" && depth < 8) { clean += (clean.length() ? "/" : "") + seg; depth++; }
            if (!rel.length()) break;
          }
        }
        int sl = clean.lastIndexOf('/');
        name = sl >= 0 ? clean.substring(sl + 1) : clean;
        if (sl > 0) dir += "/" + clean.substring(0, sl);
        if (!name.length()) { u->err = 1; return; }
        mkdirs(dir);
        String full = dir + "/" + name;
        if (full.length() >= sizeof u->full) { u->err = 4; return; }
        if (store->exists(full)) {
          File ex = store->open(full, FILE_READ);
          uint64_t esz = ex ? ex.size() : 0; if (ex) ex.close();
          if (esz > 0) { strlcpy(u->saved, clean.c_str(), sizeof u->saved); u->err = 5; return; }
        }
        strlcpy(u->saved, clean.c_str(), sizeof u->saved);
      } else name = uniqueName(dir, sanitizeFilename(filename));
    }
    mkdirs(dir);
    if (!u->saved[0]) strlcpy(u->saved, name.c_str(), sizeof u->saved);
    u->fill = 0; u->synced = 0;
    strlcpy(u->full, (dir + "/" + name).c_str(), sizeof u->full);
    r->_tempFile = store->open(u->full, FILE_WRITE);
    if (!r->_tempFile) { u->err = 4; Serial.printf("[shelf] upload FAIL create %s\n", u->full); return; }
    u->bytes = 0; u->lastLogMB = 0;
    Serial.printf("[shelf] upload start %s/%s\n", u->cat, u->saved);
  }
  if (u->err || !r->_tempFile) return;
  u->bytes += len;
  if (u->bytes >> 20 != u->lastLogMB) { u->lastLogMB = u->bytes >> 20;
    Serial.printf("[shelf] upload %s %lu MB\n", u->saved, (unsigned long)u->lastLogMB); }
  while (len) {
    size_t n = std::min(len, (size_t)UPLOAD_BUF - u->fill);
    memcpy(u->buf + u->fill, data, n); u->fill += n; data += n; len -= n;
    if (u->fill == UPLOAD_BUF && !uploadFlush(r, u)) { uploadFail(r, u, 2); return; }
  }
  if (final) {
    if (!uploadFlush(r, u)) { uploadFail(r, u, 2); return; }
    r->_tempFile.close(); u->count++;
  }
}

void filesUploadDone(AsyncWebServerRequest* r) {
  UploadCtx* u = uploadOf(r);
  if (!u || (!u->count && !u->err)) return sendErr(r, 400, "No file was received.");
  if (u->err == 5) return sendJson(r, 200, String("{\"skipped\":[\"") + jsonEsc(u->saved) + "\"]}");
  if (u->err == 1) return sendErr(r, 400, "Invalid category");
  if (u->err == 4) return sendErr(r, 500, "Couldn't create the file on the " + String(onSD ? "microSD card. Check the card's wiring, or try a shorter file name." : "board's flash."));
  if (u->err) return sendErr(r, 500, onSD ? "Writing to the microSD card failed partway. Check that the card isn't full and the wires are snug, then try again."
                                          : "Couldn't save the file -- the board's storage is full. Fit a microSD card for more room.");
  invalidateCounts();
  if (isSongShelf(String(u->cat))) markMusicDirty();   // tag/art rescan; Songs screen rescans on open
  Serial.printf("[shelf] upload saved %s/%s (%d file, %lu bytes)\n", u->cat, u->saved, u->count, (unsigned long)u->bytes);
  sendJson(r, 200, String("{\"uploaded\":[\"") + jsonEsc(u->saved) + "\"]}");
}


// ------------------------------------------------------------ chunked resumable uploads
// POST /api/upload-chunk?category=&name=&relpath=&offset=&total=  (raw body, <=512 KB)
// GET  /api/upload-status?category=&name=&relpath=&total=
// A dropped connection used to lose the whole file (one multipart POST).
// Now the browser sends 256 KB chunks with retry; bytes land in
// "<final>.part" at their offset (rewriting a chunk is idempotent, so a
// lost response is safe), and the last chunk renames .part into place.
// Re-sending the same file resumes from the .part size. A final file that
// already exists at full size answers skipped (folder-upload resume).
#define CHUNK_MAGIC 0x5348434Bu
struct ChunkCtx {
  uint32_t magic;
  int code;                    // 0 ok, else HTTP error to answer
  uint32_t crc; bool hasCrc;
  uint64_t offset, total, have;
  size_t fill;
  uint32_t synced;
  bool done, skipped;
  char cat[16];
  char saved[160];
  char part[240];
  char finalPath[240];
  uint8_t buf[1];              // UPLOAD_BUF bytes
};
static ChunkCtx* chunkOf(AsyncWebServerRequest* r) {
  ChunkCtx* c = (ChunkCtx*)r->_tempObject;
  return (c && c->magic == CHUNK_MAGIC) ? c : nullptr;
}
bool isChunkUpload(const String& url) { return url == "/api/upload-chunk"; }
// Resolve category/name/relpath to a final path, mirroring handleUploadPart.
static bool chunkTarget(AsyncWebServerRequest* r, String& cat, String& finalPath, String& saved) {
  cat = r->hasParam("category") ? r->getParam("category")->value() : "";
  if (!isCategory(cat)) return false;
  String name = r->hasParam("name") ? r->getParam("name")->value() : "";
  String rel = r->hasParam("relpath") ? r->getParam("relpath")->value() : "";
  { String e = extOf(name.length() ? name : rel); e.toLowerCase();
    if (cat == "Music" && e == "opus") cat = "Opus";
    else if (cat == "Opus" && e != "opus" && fileKind(name) == "audio") cat = "Music"; }
  String dir = catDir(cat);
  if (rel.length()) {
    rel.replace("\\", "/");
    String clean; int depth = 0;
    for (int i = 0; i <= (int)rel.length(); i++) {
      if (i == (int)rel.length() || rel[i] == '/') {
        String seg = sanitizeFilename(rel.substring(0, i));
        rel = rel.substring(i + 1); i = -1;
        if (seg.length() && seg != "file" && depth < 8) { clean += (clean.length() ? "/" : "") + seg; depth++; }
        if (!rel.length()) break;
      }
    }
    int sl = clean.lastIndexOf('/');
    String nm = sl >= 0 ? clean.substring(sl + 1) : clean;
    if (!nm.length()) return false;
    if (sl > 0) dir += "/" + clean.substring(0, sl);
    saved = clean;
    finalPath = dir + "/" + nm;
  } else {
    if (!name.length()) return false;
    String nm = sanitizeFilename(name);
    saved = nm;
    finalPath = dir + "/" + nm;
  }
  return finalPath.length() < 230;
}
// CRC32 (IEEE) of a whole file, streamed: mass uploads verify the landed
// bytes against the browser's CRC before .part becomes the final file, so a
// truncated/hybrid upload is rejected and retried, never listed as good.
static uint32_t crc32Update(uint32_t crc, const uint8_t* d, size_t n) {
  crc = ~crc;
  for (size_t i = 0; i < n; i++) {
    crc ^= d[i];
    for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(crc & 1));
  }
  return ~crc;
}
static bool fileCrc32(const String& p, uint32_t& out) {
  FsGuard g;
  File f = store->open(p, FILE_READ);
  if (!f) return false;
  uint8_t buf[1024]; uint32_t crc = 0; int n;
  while ((n = f.read(buf, sizeof buf)) > 0) crc = crc32Update(crc, buf, n);
  f.close(); out = crc; return true;
}
// The .part sidecar records which file (total+CRC) the partial bytes belong
// to. Resuming a stale .part from a different file under the same name used
// to splice two files into one corrupt hybrid of exactly the right size.
static bool partMatches(const String& part, uint64_t total, bool hasCrc, uint32_t crc) {
  if (!hasCrc) return true;                       // old client: size-only resume
  File f = store->open(part + ".meta", FILE_READ);
  if (!f) return false;
  char buf[48] = {0}; f.read((uint8_t*)buf, sizeof buf - 1); f.close();
  unsigned long long t = 0; unsigned long c = 0;
  return sscanf(buf, "%llu %lu", &t, &c) == 2 && t == total && (uint32_t)c == crc;
}
static void partWriteMeta(const String& part, uint64_t total, uint32_t crc) {
  File f = store->open(part + ".meta", FILE_WRITE);
  if (f) { f.printf("%llu %lu", (unsigned long long)total, (unsigned long)crc); f.close(); }
}
static uint64_t fileSizeOf(const String& p) {
  if (!store->exists(p)) return 0;
  File f = store->open(p, FILE_READ);
  uint64_t n = f ? f.size() : 0;
  if (f) f.close();
  return n;
}
static bool chunkStatus(AsyncWebServerRequest* r) {
  String cat, finalPath, saved;
  if (!chunkTarget(r, cat, finalPath, saved)) { sendErr(r, 400, "Invalid category or name"); return true; }
  uint64_t total = r->hasParam("total") ? strtoull(r->getParam("total")->value().c_str(), nullptr, 10) : 0;
  bool hasCrc = r->hasParam("crc");
  uint32_t crc = hasCrc ? (uint32_t)strtoul(r->getParam("crc")->value().c_str(), nullptr, 10) : 0;
  uint64_t fin = fileSizeOf(finalPath);
  bool done = total && fin == total;
  if (done && hasCrc) { uint32_t fc; done = fileCrc32(finalPath, fc) && fc == crc; }
  uint64_t have = done ? total : fileSizeOf(finalPath + ".part");
  if (have > total && total) have = 0;                 // stale .part from a different file
  if (have && !partMatches(finalPath + ".part", total, hasCrc, crc)) have = 0;
  sendJson(r, 200, String("{\"have\":") + (unsigned long long)have + ",\"done\":" + (done ? "true" : "false") +
                   ",\"skipped\":" + (done ? "true" : "false") + "}");
  return true;
}
void chunkBody(AsyncWebServerRequest* r, uint8_t* data, size_t len, size_t index, size_t total) {
  if (index == 0) {
    if (r->_tempObject) return;
    ChunkCtx* c = (ChunkCtx*)cardBufAlloc(sizeof(ChunkCtx) + UPLOAD_BUF);
    if (!c) return;
    memset(c, 0, sizeof(ChunkCtx));
    c->magic = CHUNK_MAGIC;
    r->_tempObject = c;
    if (r->client()) r->client()->setRxTimeout(30);
    if (!canWrite(r)) { c->code = 403; return; }
    String cat, finalPath, saved;
    if (!chunkTarget(r, cat, finalPath, saved)) { c->code = 400; return; }
    c->offset = r->hasParam("offset") ? strtoull(r->getParam("offset")->value().c_str(), nullptr, 10) : UINT64_MAX;
    c->total = r->hasParam("total") ? strtoull(r->getParam("total")->value().c_str(), nullptr, 10) : 0;
    if (!c->total || c->offset >= c->total || total > 512 * 1024 || c->offset + total > c->total) { c->code = 400; return; }
    strlcpy(c->cat, cat.c_str(), sizeof c->cat);
    strlcpy(c->saved, saved.c_str(), sizeof c->saved);
    strlcpy(c->finalPath, finalPath.c_str(), sizeof c->finalPath);
    strlcpy(c->part, (finalPath + ".part").c_str(), sizeof c->part);
    c->hasCrc = r->hasParam("crc");
    c->crc = c->hasCrc ? (uint32_t)strtoul(r->getParam("crc")->value().c_str(), nullptr, 10) : 0;
    uint64_t fin = fileSizeOf(finalPath);
    if (fin == c->total) {
      uint32_t fc;
      if (!c->hasCrc || (fileCrc32(finalPath, fc) && fc == c->crc)) {
        c->skipped = true; c->done = true; c->have = c->total; return;
      }   // same size, wrong bytes: fall through and re-upload over it
    }
    uint64_t have = fileSizeOf(c->part);
    if (have > c->total || (have && !partMatches(c->part, c->total, c->hasCrc, c->crc))) {
      store->remove(c->part); store->remove(String(c->part) + ".meta"); have = 0;
    }
    if (c->offset > have) { c->code = 409; c->have = have; return; }   // client resyncs to have
    // offset <= have: fresh chunk, or a retry rewriting bytes already saved
    String dir = finalPath.substring(0, finalPath.lastIndexOf('/'));
    mkdirs(dir);
    r->_tempFile = store->open(c->part, store->exists(c->part) ? "r+" : "w+");
    if (!r->_tempFile || !r->_tempFile.seek((uint32_t)c->offset)) {
      c->code = 500;
      Serial.printf("[shelf] chunk FAIL open %s\n", c->part);
      return;
    }
    c->synced = (uint32_t)c->offset;
    if (c->hasCrc) partWriteMeta(c->part, c->total, c->crc);
    if (c->offset == 0) Serial.printf("[shelf] chunk upload start %s/%s (%llu bytes)\n", c->cat, c->saved, (unsigned long long)c->total);
  }
  ChunkCtx* c = chunkOf(r);
  if (!c || c->code || c->skipped || !r->_tempFile) return;
  size_t n0 = len;
  while (len) {
    size_t n = std::min(len, (size_t)UPLOAD_BUF - c->fill);
    memcpy(c->buf + c->fill, data, n); c->fill += n; data += n; len -= n;
    if (c->fill == UPLOAD_BUF) {
      if (!writeBlockRetry(r->_tempFile, c->part, c->buf, c->fill, c->synced)) { c->code = 500; return; }
      c->fill = 0;
    }
  }
  if (index + n0 >= total) {
    if (c->fill && !writeBlockRetry(r->_tempFile, c->part, c->buf, c->fill, c->synced)) { c->code = 500; return; }
    c->fill = 0;
    r->_tempFile.flush(); r->_tempFile.close();
    c->have = c->offset + total;
    if (c->offset + total >= c->total) {
      uint64_t partSize = fileSizeOf(c->part);
      uint32_t pc = 0;
      if (partSize != c->total || (c->hasCrc && (!fileCrc32(c->part, pc) || pc != c->crc))) {
        Serial.printf("[shelf] chunk upload REJECT %s/%s size %llu/%llu crc %lu/%lu - discarding .part\n",
                      c->cat, c->saved, (unsigned long long)partSize, (unsigned long long)c->total,
                      (unsigned long)pc, (unsigned long)c->crc);
        store->remove(c->part); store->remove(String(c->part) + ".meta");
        c->code = 422; c->have = 0; return;
      }
      if (store->exists(c->finalPath)) store->remove(c->finalPath);
      if (!store->rename(c->part, c->finalPath)) { c->code = 500; return; }
      store->remove(String(c->finalPath) + ".part.meta");
      c->done = true; c->have = c->total;
      invalidateCounts();
      if (isSongShelf(String(c->cat))) markMusicDirty();
      Serial.printf("[shelf] chunk upload saved %s/%s (%llu bytes)\n", c->cat, c->saved, (unsigned long long)c->total);
    }
  }
}
static bool chunkDone(AsyncWebServerRequest* r) {
  ChunkCtx* c = chunkOf(r);
  if (!c) { sendErr(r, 400, "No chunk was received."); return true; }
  if (r->_tempFile) r->_tempFile.close();
  if (c->code == 409) {
    sendJson(r, 409, String("{\"have\":") + (unsigned long long)c->have + ",\"error\":\"resync\"}");
    return true;
  }
  if (c->code == 422) {
    sendJson(r, 422, "{\"have\":0,\"error\":\"checksum mismatch - re-upload from the start\"}");
    return true;
  }
  if (c->code) { sendErr(r, c->code, c->code == 403 ? "Read-only mode is on." : "Chunk upload failed; retrying is safe."); return true; }
  sendJson(r, 200, String("{\"have\":") + (unsigned long long)c->have + ",\"done\":" + (c->done ? "true" : "false") +
                   ",\"skipped\":" + (c->skipped ? "true" : "false") +
                   ",\"uploaded\":[\"" + jsonEsc(c->saved) + "\"]}");
  return true;
}

// ------------------------------------------------------------ zipped HTML games
// A tiny unzip (stored + deflate) using the inflate that's built into the ESP32-S3 ROM.
static uint32_t rd16(const uint8_t* p) { return p[0] | (p[1] << 8); }
static uint32_t rd32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }

static bool inflateEntry(File& zf, File& out, size_t compSize) {
  tinfl_decompressor* d = (tinfl_decompressor*)psAlloc.allocate(sizeof(tinfl_decompressor));
  uint8_t* dict = (uint8_t*)psAlloc.allocate(TINFL_LZ_DICT_SIZE);
  uint8_t* in = (uint8_t*)psAlloc.allocate(4096);  // PSRAM, not internal
  bool ok = d && dict && in;
  if (ok) {
    tinfl_init(d);
    size_t inAvail = 0, inPos = 0, dictOfs = 0, left = compSize; uint32_t spins = 0;
    for (;;) {
      if (inAvail == 0 && left) { int n = zf.read(in, std::min((size_t)4096, left)); if (n <= 0) { ok = false; break; } inAvail = n; inPos = 0; left -= n; }
      size_t inBytes = inAvail, outBytes = TINFL_LZ_DICT_SIZE - dictOfs;
      tinfl_status st = tinfl_decompress(d, in + inPos, &inBytes, dict, dict + dictOfs, &outBytes,
                                         left ? TINFL_FLAG_HAS_MORE_INPUT : 0);
      inPos += inBytes; inAvail -= inBytes;
      if (outBytes && out.write(dict + dictOfs, outBytes) != outBytes) { ok = false; break; }
      dictOfs = (dictOfs + outBytes) & (TINFL_LZ_DICT_SIZE - 1);
      if (st == TINFL_STATUS_DONE) break;
      if ((++spins & 31) == 0) delay(1);
      if (st < 0) { ok = false; break; }
      if (st == TINFL_STATUS_NEEDS_MORE_INPUT && !left && !inAvail) { ok = false; break; }
    }
  }
  free(d); psAlloc.deallocate(dict); free(in);
  return ok;
}

static bool unzipTo(const String& zipPath, const String& destDir) {
  File zf = store->open(zipPath, FILE_READ);
  if (!zf) return false;
  size_t size = zf.size();
  if (size < 22) { zf.close(); return false; }
  // find the End Of Central Directory record
  size_t scan = std::min(size, (size_t)(65535 + 22));
  uint8_t* tail = (uint8_t*)psAlloc.allocate(scan);
  if (!tail) { zf.close(); return false; }
  zf.seek(size - scan); zf.read(tail, scan);
  int eocd = -1;
  for (int i = scan - 22; i >= 0; i--) if (rd32(tail + i) == 0x06054b50) { eocd = i; break; }
  if (eocd < 0) { psAlloc.deallocate(tail); zf.close(); return false; }
  uint32_t entries = rd16(tail + eocd + 10), cdSize = rd32(tail + eocd + 12), cdOfs = rd32(tail + eocd + 16);
  psAlloc.deallocate(tail);
  if (cdOfs + cdSize > size) { zf.close(); return false; }
  uint8_t* cd = (uint8_t*)psAlloc.allocate(cdSize);
  if (!cd) { zf.close(); return false; }
  zf.seek(cdOfs); zf.read(cd, cdSize);
  bool ok = true;
  size_t p = 0;
  for (uint32_t i = 0; i < entries && p + 46 <= cdSize; i++) {
    if (rd32(cd + p) != 0x02014b50) { ok = false; break; }
    uint32_t method = rd16(cd + p + 10), csize = rd32(cd + p + 20), nlen = rd16(cd + p + 28),
             xlen = rd16(cd + p + 30), clen = rd16(cd + p + 32), lho = rd32(cd + p + 42);
    String name; name.reserve(nlen);
    for (uint32_t k = 0; k < nlen && p + 46 + k < cdSize; k++) name += (char)cd[p + 46 + k];
    p += 46 + nlen + xlen + clen;
    name.replace("\\", "/");
    if (name.endsWith("/") || name.indexOf("..") >= 0 || name.startsWith("/") || name.startsWith("__MACOSX")) continue;
    String outPath = destDir + "/" + name;
    mkdirs(outPath.substring(0, outPath.lastIndexOf('/')));
    uint8_t lh[30];
    zf.seek(lho);
    if (zf.read(lh, 30) != 30 || rd32(lh) != 0x04034b50) { ok = false; break; }
    zf.seek(lho + 30 + rd16(lh + 26) + rd16(lh + 28));
    File out = store->open(outPath, FILE_WRITE);
    if (!out) { ok = false; break; }
    bool good;
    if (method == 0) {
      static uint8_t buf[4096]; size_t left = csize; good = true;
      while (left) { int n = zf.read(buf, std::min(left, sizeof buf)); if (n <= 0 || out.write(buf, n) != (size_t)n) { good = false; break; } left -= n; }
    } else if (method == 8) good = inflateEntry(zf, out, csize);
    else good = false;
    out.close();
    if (!good) { ok = false; break; }
    delay(1);
  }
  psAlloc.deallocate(cd);
  zf.close();
  return ok;
}

static String findEntryHtml(const String& dir, int depth = 0) {
  if (depth > 6) return "";
  File d = store->open(dir);
  if (!d || !d.isDirectory()) return "";
  std::vector<String> files, dirs;
  File c = d.openNextFile();
  while (c) {
    String n = c.name();
    if (c.isDirectory()) { if (!n.startsWith(".") && n != "__MACOSX") dirs.push_back(n); }
    else files.push_back(n);
    c.close(); c = d.openNextFile();
  }
  d.close();
  for (auto& f : files) { String l = f; l.toLowerCase(); if (l == "index.html") return dir + "/" + f; }
  for (auto& f : files) { String l = f; l.toLowerCase(); if (l.endsWith(".html")) return dir + "/" + f; }
  std::sort(dirs.begin(), dirs.end());
  for (auto& s : dirs) { String x = findEntryHtml(dir + "/" + s, depth + 1); if (x.length()) return x; }
  return "";
}

static String encodePathSegments(const String& rel) {
  String o;
  for (size_t i = 0; i < rel.length(); i++) {
    uint8_t c = rel[i];
    if (isalnum(c) || strchr("-_.!~*'()/", c)) o += (char)c;
    else { char b[4]; snprintf(b, sizeof b, "%%%02X", c); o += b; }
  }
  return o;
}

static void playInfo(AsyncWebServerRequest* r) {
  String cat = r->hasParam("category") ? r->getParam("category")->value() : "";
  if (!isCategory(cat)) return sendErr(r, 400, "Invalid category");
  String name = sanitizeFilename(r->hasParam("name") ? r->getParam("name")->value() : "");
  String path = catDir(cat) + "/" + name;
  if (!store->exists(path)) return sendErr(r, 404, "File not found");
  String e = extOf(name);
  if (e == "html" || e == "htm") return sendJson(r, 200, "{\"url\":\"/shared/" + cat + "/" + jsonEsc(encodePathSegments(name)) + "\"}");
  if (e == "zip") {
    String id = md5hex(cat + "/" + name);
    String dest = String(PLAY_ROOT "/") + id;
    if (!store->exists(dest)) {
      mkdirs(dest);
      if (!unzipTo(path, dest)) { removeAll(dest); return sendErr(r, 500, "Could not open this zip file."); }
    }
    String entry = findEntryHtml(dest);
    if (!entry.length()) return sendErr(r, 400, "Couldn't find an index.html inside this zip.");
    String rel = entry.substring(dest.length() + 1);
    return sendJson(r, 200, "{\"url\":\"/play/" + id + "/" + jsonEsc(encodePathSegments(rel)) + "\"}");
  }
  sendErr(r, 400, "This file type can't be run in the app \xE2\x80\x94 try downloading it instead.");
}


// ------------------------------------------------------------ folder upload page
// Firmware-served (like /smb) so it works without rebuilding the web app image:
// pick a whole library folder, files queue one at a time with progress, each
// keeping its Artist/Album relative path; ones already on the shelf are skipped.
static const char FOLDER_PAGE[] PROGMEM = R"HTML(<!doctype html><meta name=viewport content='width=device-width,initial-scale=1'>
<title>The Shelf - folder upload</title>
<body style='font:16px/1.5 system-ui,sans-serif;background:#241B2F;color:#F0E9E3;max-width:720px;margin:24px auto;padding:0 16px'>
<h2 style='font-family:Georgia,serif'>Upload a whole folder</h2>
<p>Pick your music library folder (the one holding the artist folders). Every file
uploads into the shelf keeping its <b>Artist/Album</b> folders. Files already there
are skipped, so you can run it again to resume. Keep this page open until it finishes.
Pictures are scaled in this browser to fit the board screen (1024x600, JPEG) first,
so they load fast on the board; smaller photos are left as they are.</p>
<p>Shelf: <select id=cat><option>Music</option><option>MIDI</option><option>Pictures</option>
<option>Videos</option><option>Books</option><option>Games</option><option>Programs</option></select>
<label><input type=checkbox id=drop checked> Drop the picked folder's own name
(keep Artist/Album)</label></p>
<p><input type=file id=pick webkitdirectory directory multiple></p>
<p><button id=go disabled style='font-size:17px;padding:10px 22px'>Upload</button>
<button id=stop disabled style='font-size:17px;padding:10px 22px'>Stop</button></p>
<progress id=bar value=0 max=100 style='width:100%;height:22px'></progress>
<p id=stat>Pick a folder first.</p><pre id=log style='white-space:pre-wrap;font-size:13px;max-height:300px;overflow:auto'></pre>
<script>
let files=[],stopped=false;
const $=id=>document.getElementById(id);
$('pick').onchange=e=>{files=[...e.target.files].filter(f=>!f.name.startsWith('.'));
 const mb=(files.reduce((n,f)=>n+f.size,0)/1048576).toFixed(0);
 $('stat').textContent=files.length+' files, '+mb+' MB. Ready.';$('go').disabled=!files.length;};
function rel(f){let p=f.webkitRelativePath||f.name;
 if($('drop').checked&&p.includes('/'))p=p.slice(p.indexOf('/')+1);return p;}
const sleep=ms=>new Promise(r=>setTimeout(r,ms));
async function fetchT(url,opts,ms){const ctl=new AbortController();const to=setTimeout(()=>ctl.abort(),ms);
 try{return await fetch(url,{...(opts||{}),signal:ctl.signal});}finally{clearTimeout(to);}}
const crcTab=(()=>{const t=new Uint32Array(256);for(let i=0;i<256;i++){let c=i;for(let k=0;k<8;k++)c=c&1?0xEDB88320^(c>>>1):c>>>1;t[i]=c>>>0;}return t;})();
async function fileCrc(f){let crc=0xFFFFFFFF;const CH=1024*1024;
 for(let o=0;o<f.size;o+=CH){const b=new Uint8Array(await f.slice(o,Math.min(f.size,o+CH)).arrayBuffer());
  for(let i=0;i<b.length;i++)crc=crcTab[(crc^b[i])&255]^(crc>>>8);}
 return (crc^0xFFFFFFFF)>>>0;}
async function uploadChunked(f,rp){
 const CH=256*1024,qs='category='+encodeURIComponent($('cat').value)+'&name='+encodeURIComponent(f.name)
  +'&relpath='+encodeURIComponent(rp||rel(f))+'&total='+f.size+'&crc='+await fileCrc(f);
 let offset=0;
 const status=async()=>{const st=await(await fetchT('/api/upload-status?'+qs,{},10000)).json();
  if(st.done)return st;offset=Math.min(st.have||0,f.size);return null;};
 try{const d=await status();if(d)return'skipped';}catch(e){}
 let fails=0;
 while(offset<f.size&&!stopped){
  const end=Math.min(f.size,offset+CH);
  try{
   const res=await fetchT('/api/upload-chunk?'+qs+'&offset='+offset,{method:'POST',body:f.slice(offset,end)},60000);
   const j=await res.json().catch(()=>({}));
   if(res.status===409){offset=Math.min(j.have||0,f.size);continue;}
   if(res.status===422){offset=0;if(++fails>24)return'failed';continue;}  // landed bytes failed CRC: resend whole file
   if(!res.ok)throw new Error(j.error||('HTTP '+res.status));
   if(j.done)return j.skipped?'skipped':'saved';
   offset=Math.max(end,Math.min(j.have||end,f.size));fails=0;
   $('stat').textContent=cur+' / '+files.length+'  '+(rp||rel(f))+'  '+Math.round(100*offset/f.size)+'%';
  }catch(e){
   // Keep retrying through a board reboot / Wi-Fi rejoin (~minutes), resyncing
   // from the .part size each time: never restart the file, let alone the folder.
   if(++fails>24)return'failed';
   $('log').textContent='connection dropped, retrying '+(rp||rel(f))+' ('+fails+')\n'+$('log').textContent.slice(0,4000);
   await sleep(Math.min(15000,1000*Math.pow(2,Math.min(fails,4))));
   try{const d=await status();if(d)return'skipped';}catch(_){}
  }
 }
 return stopped?'failed':'saved';}
const prepared=new Map();
async function shrinkPic(f){
 // Fit within the 1024x600 board screen, JPEG q0.85, never upscale (PNG kept
 // only if it encodes smaller). Anything undecodable here (HEIC in Chrome)
 // uploads as-is; the main web page shrinker handles those.
 if($('cat').value!='Pictures'||!/\.(jpe?g|png|webp|bmp|avif)$/i.test(f.name))return null;
 try{
  const img=await createImageBitmap(f,{imageOrientation:'from-image'});
  const sc=Math.min(1,1024/img.width,600/img.height);
  if(sc>=1&&/\.jpe?g$/i.test(f.name)){img.close&&img.close();return null;}
  const w=Math.max(1,Math.round(img.width*sc)),h=Math.max(1,Math.round(img.height*sc));
  const cv=document.createElement('canvas');cv.width=w;cv.height=h;
  const g=cv.getContext('2d');g.drawImage(img,0,0,w,h);img.close&&img.close();
  const jpg=async()=>{g.globalCompositeOperation='destination-over';g.fillStyle='#fff';g.fillRect(0,0,w,h);
   g.globalCompositeOperation='source-over';
   return new Promise(r=>cv.toBlob(r,'image/jpeg',0.85));};
  let blob,ext='.jpg';
  if(/\.png$/i.test(f.name)){
   const png=await new Promise(r=>cv.toBlob(r,'image/png'));
   const j=await jpg();
   if(png&&j&&png.size<j.size){blob=png;ext='.png';}else blob=j;
  }else blob=await jpg();
  if(!blob||(sc>=1&&blob.size>=f.size))return null;
  const name=f.name.replace(/\.[^.]+$/,'')+ext;
  return {file:new File([blob],name,{type:blob.type}),
          rel:rel(f).replace(/[^/]*$/,name),note:' ('+w+'x'+h+')'};
 }catch(e){return null;}
}
async function send(f,i){
 if(!f.size)return'skipped';
 if(!prepared.has(i))prepared.set(i,await shrinkPic(f));
 const pr=prepared.get(i);
 const up=pr?pr.file:f, rp=pr?pr.rel:rel(f);
 const r=await uploadChunked(up,rp).catch(()=>'failed');
 if(pr&&r=='saved')$('log').textContent='scaled '+rel(f)+' '+Math.round(f.size/1024)+' KB -> '
  +Math.round(up.size/1024)+' KB'+pr.note+'\n'+$('log').textContent.slice(0,4000);
 return r;
}
let cur=0;
$('stop').onclick=()=>{stopped=true;};
$('go').onclick=async()=>{stopped=false;$('go').disabled=true;$('stop').disabled=false;
 let saved=0,skipped=0,done=new Set(),remaining=files.map((f,i)=>i);
 // Up to 3 passes, each over ONLY the files still missing: completed files are
 // never re-sent (the board also answers skipped for full-size files, and a
 // part file resumes from its .part size), so a drop never restarts the folder.
 for(let pass=1;pass<=3&&remaining.length&&!stopped;pass++){
  if(pass>1){$('stat').textContent='Retrying '+remaining.length+' missing file(s), pass '+pass+'...';await sleep(5000);}
  const still=[];
  for(const i of remaining){if(stopped){still.push(i);continue;}
   cur=done.size+1;const f=files[i];
   const r=await send(f,i);
   if(r=='saved'){saved++;done.add(i);}
   else if(r=='skipped'){skipped++;done.add(i);}
   else still.push(i);
   $('bar').value=Math.round(100*done.size/files.length);
   $('log').textContent=r+'  '+rel(f)+'\n'+$('log').textContent.slice(0,4000);}
  remaining=still;}
 const failed=remaining.map(i=>rel(files[i]));
 $('stat').textContent=(stopped?'Stopped. ':'Done. ')+saved+' saved, '+skipped+
  ' skipped (already there), '+failed.length+' failed.'+
  (failed.length?' Run it again: only the missing ones are retried.':'');
 if(failed.length)$('log').textContent='FAILED:\n'+failed.join('\n')+'\n'+$('log').textContent;
 $('go').disabled=false;$('stop').disabled=true;};
</script></body>)HTML";

// ------------------------------------------------------------ router
// url: /api/files..., /api/categories, /api/upload, /api/play-info
bool handleFilesApi(AsyncWebServerRequest* r, const String& url, WebRequestMethod m) {
#if defined(SHELF_P4)
  if (handleBooksApi(r, url, m)) return true;
  if (handleWebMediaApi(r, url, m)) return true;   // /radio, /read (p4_webmedia.cpp)
#endif
  // the version label under "Check for updates" and in About (The Shelf's app.js asks for this)
  if (url == "/api/app/current" && m == HTTP_GET) {
    sendJson(r, 200, "{\"version\":\"" FW_VERSION "\",\"build\":null,\"board\":\"" BOARD_NAME "\"}"); return true;
  }
  if (url == "/api/categories" && m == HTTP_GET) {
    String s = "[";
    for (int i = 0; i < NUM_CATEGORIES; i++) { if (i) s += ","; s += String("{\"name\":\"") + CATEGORIES[i] + "\",\"count\":" + countCategory(CATEGORIES[i]) + "}"; }
    sendJson(r, 200, s + "]"); return true;
  }
  if (url == "/api/files" && m == HTTP_GET) {
    String cat = r->hasParam("category") ? r->getParam("category")->value() : "";
    if (!isCategory(cat)) { sendErr(r, 400, "Invalid category"); return true; }
    listFiles(r, cat); return true;
  }
  if (url == "/api/upload" && m == HTTP_POST) { filesUploadDone(r); return true; }
  if (url == "/api/upload-chunk" && m == HTTP_POST) { chunkDone(r); return true; }
  if (url == "/api/upload-status" && m == HTTP_GET) { chunkStatus(r); return true; }
  if (url == "/upload-folder" && m == HTTP_GET) { r->send_P(200, "text/html; charset=utf-8", FOLDER_PAGE); return true; }
#if defined(SHELF_P4)
  if (url == "/api/speaker" && m == HTTP_GET) {
    sendJson(r, 200, String("{\"muted\":") + (spkMuted() ? "true" : "false") + ",\"vol\":" + spkVol() +
             ",\"active\":" + (spkActive() ? "true" : "false") + ",\"title\":\"" + jsonEsc(spkTitle()) + "\"}");
    return true;
  }
  if (url == "/api/speaker" && m == HTTP_POST) {
    JsonDocument b(&psAlloc); if (!parseBody(r, b)) { sendErr(r, 400, "Invalid request"); return true; }
    if (b["muted"].is<bool>()) spkSetMuted(b["muted"]);
    if (b["vol"].is<int>()) spkSetVol(b["vol"]);
    sendJson(r, 200, String("{\"muted\":") + (spkMuted() ? "true" : "false") + ",\"vol\":" + spkVol() + "}");
    return true;
  }
  if (url == "/speaker" && m == HTTP_GET) {
    r->send(200, "text/html; charset=utf-8",
      "<!doctype html><meta name=viewport content='width=device-width,initial-scale=1'><title>The Shelf speaker</title>"
      "<body style='font:17px/1.5 system-ui,sans-serif;background:#241B2F;color:#F0E9E3;max-width:560px;margin:32px auto;padding:0 16px'>"
      "<h2 style='font-family:Georgia,serif'>Device speaker</h2>"
      "<p>Web-page playback plays in your browser. This switch is the board's own speaker "
      "(Songs / Radio on the touch screen).</p><p id=st>...</p>"
      "<p><button id=t style='font-size:18px;padding:12px 26px'>Toggle speaker</button></p>"
      "<p>Volume <input type=range id=v min=0 max=100></p>"
      "<script>async function load(){const j=await(await fetch('/api/speaker')).json();"
      "st.textContent='Speaker '+(j.muted?'OFF':'ON')+', volume '+j.vol+'%'+(j.active?', playing: '+j.title:'');v.value=j.vol;}"
      "t.onclick=async()=>{const j=await(await fetch('/api/speaker')).json();"
      "await fetch('/api/speaker',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({muted:!j.muted})});load();};"
      "v.onchange=async()=>{await fetch('/api/speaker',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({vol:+v.value})});load();};"
      "load();</script></body>");
    return true;
  }
#endif
#if defined(SHELF_P4)
  if (url == "/api/websdr" && m == HTTP_GET) {
    sendJson(r, 200, String("{\"relay\":\"") + jsonEsc(kiwiCfg("relay", "")) + "\",\"host\":\"" +
             jsonEsc(kiwiCfg("host", "ab9mq.hopto.org")) + "\",\"port\":\"" + jsonEsc(kiwiCfg("port", "8073")) + "\"}");
    return true;
  }
  if (url == "/api/websdr" && m == HTTP_POST) {
    JsonDocument b(&psAlloc); if (!parseBody(r, b)) { sendErr(r, 400, "Invalid request"); return true; }
    if (b["relay"].is<const char*>()) kiwiCfgSet("relay", b["relay"].as<String>());
    if (b["host"].is<const char*>()) kiwiCfgSet("host", b["host"].as<String>());
    if (b["port"].is<const char*>()) kiwiCfgSet("port", b["port"].as<String>());
    sendJson(r, 200, "{\"ok\":true}"); return true;
  }
  if (url == "/kiwi-relay.py" && m == HTTP_GET) {
    AsyncWebServerResponse* res = r->beginResponse(200, "text/x-python", (const uint8_t*)KIWI_RELAY_PY, strlen(KIWI_RELAY_PY));
    res->addHeader("Content-Disposition", "attachment; filename=kiwi-relay.py");
    r->send(res); return true;
  }
  if (url == "/websdr" && m == HTTP_GET) {
    r->send(200, "text/html; charset=utf-8",
      "<!doctype html><meta name=viewport content='width=device-width,initial-scale=1'><title>KiwiSDR relay</title>"
      "<body style='font:17px/1.5 system-ui,sans-serif;background:#241B2F;color:#F0E9E3;max-width:560px;margin:32px auto;padding:0 16px'>"
      "<h2 style='font-family:Georgia,serif'>KiwiSDR via PC relay</h2>"
      "<p>Run <b>kiwi-relay.py</b> on a PC on this Wi-Fi. It makes one personal KiwiSDR "
      "connection (identified as AC9HP) and re-serves audio to The Shelf. WebSDR has no "
      "sanctioned third-party clients, so it stays browser-only at websdr.org.</p>"
      "<p><a href='/kiwi-relay.py' download style='color:#7EE8D8;font-size:19px'><b>Download kiwi-relay.py</b></a> (run: <code>python kiwi-relay.py</code>)<br>"
      "<a href='https://github.com/wrmichael/Tidy-Pro-Plus' style='color:#7EE8D8'>Relay + source on GitHub</a></p>"
      "<p><b>1.</b> Download + run kiwi-relay.py on PC (same Wi-Fi, allow Python in Windows Firewall).<br>"
      "<b>2.</b> Enter that PC\'s LAN IP below (ipconfig). <b>3.</b> Kiwi host prefilled (AB9MQ, Illinois) or pick at kiwisdr.com/public. <b>4.</b> Save, then Play.</p>"
      "<p>PC relay IP<br><input id=relay size=24 placeholder='192.168.68.10'></p>"
      "<p>KiwiSDR host (from kiwisdr.com/public)<br><input id=host size=36 placeholder='example.kiwisdr.com'></p>"
      "<p>KiwiSDR port<br><input id=port size=8 value=8073></p>"
      "<p><button id=save style='font-size:18px;padding:12px 26px'>Save</button> <span id=st></span></p>"
      "<p>Then Radio / SWL &rarr; KiwiSDR on the touch screen: freq, mode, bandwidth, Play.</p>"
      "<script>async function load(){const j=await(await fetch('/api/websdr')).json();"
      "relay.value=j.relay;host.value=j.host;port.value=j.port;}"
      "save.onclick=async()=>{await fetch('/api/websdr',{method:'POST',headers:{'Content-Type':'application/json'},"
      "body:JSON.stringify({relay:relay.value.trim(),host:host.value.trim(),port:port.value.trim()})});st.textContent='Saved.';};"
      "load();</script></body>");
    return true;
  }
#endif
  if ((url == "/log" || url == "/api/log") && m == HTTP_GET) {
    // Newest /Logs/shelf-*.txt (serial+IDF log on SD, kept 7 days).
    // Head (crash report / end of last run lives there) + tail, so a
    // crash isn't scrolled off by a long current run (3.6.85).
    // ?prev=1 = the run before this one.
    std::vector<DirEnt> v; listDir("/Logs", v);
    std::vector<DirEnt> logs;
    for (auto& e : v) if (!e.dir && e.name.startsWith("shelf-") && e.name.endsWith(".txt")) logs.push_back(e);
    std::sort(logs.begin(), logs.end(), [](const DirEnt& a, const DirEnt& b){
      return a.mtimeMs != b.mtimeMs ? a.mtimeMs > b.mtimeMs : a.name > b.name; });
    int pick = (r->hasParam("prev") && logs.size() > 1) ? 1 : 0;
    if (logs.empty()) { r->send(404, "text/plain", "No log file yet (needs a microSD card)."); return true; }
    String best = logs[pick].name;
    File f = store->open("/Logs/" + best, FILE_READ);
    if (!f) { r->send(404, "text/plain", "Log file unreadable."); return true; }
    size_t size = f.size();
    // ?off=N[&len=M]: raw piece of the log (M up to 48 KB), size in X-Log-Size, so the whole
    // file can be fetched over Wi-Fi in parts - head+tail hides hours of a long run.
    if (url == "/api/log" && r->hasParam("off")) {
      size_t off = (size_t)r->getParam("off")->value().toInt();
      size_t len = r->hasParam("len") ? (size_t)r->getParam("len")->value().toInt() : 49152;
      if (len == 0 || len > 49152) len = 49152;
      if (off > size) off = size;
      if (len > size - off) len = size - off;
      String chunk; chunk.reserve(len + 1);
      char cb[1024]; int n; f.seek(off);
      while (len && (n = f.read((uint8_t*)cb, std::min<size_t>(sizeof cb, len))) > 0) { chunk.concat(cb, n); len -= n; }
      f.close();
      AsyncWebServerResponse* resp = r->beginResponse(200, "text/plain; charset=utf-8", chunk);
      resp->addHeader("X-Log-Size", String((unsigned)size));
      resp->addHeader("X-Log-Name", best);
      r->send(resp);
      return true;
    }
    const size_t HEAD = 8192, TAIL = 57344;
    String body; body.reserve(HEAD + TAIL + 512);
    extern const char* crashLastText();
    const char* crash = crashLastText();
    body += "=== The Shelf v" FW_VERSION " log: /Logs/" + best + " (" + String((unsigned)size) + " bytes";
    if (logs.size() > 1) body += pick ? ", previous run" : ", newest; ?prev=1 for previous run";
    body += ") ===\n";
    if (crash && crash[0]) body += String("=== last run crashed: ") + crash + " ===\n";
    char buf[1024]; int got;
    if (size > HEAD + TAIL) {
      size_t left = HEAD;
      while (left && (got = f.read((uint8_t*)buf, std::min<size_t>(sizeof buf, left))) > 0) { body.concat(buf, got); left -= got; }
      body += "\n=== ... middle omitted ... ===\n";
      f.seek(size - TAIL);
    }
    while ((got = f.read((uint8_t*)buf, sizeof buf)) > 0) body.concat(buf, got);
    f.close();
    if (url == "/api/log") { r->send(200, "text/plain; charset=utf-8", body); return true; }
    String esc; esc.reserve(body.length() + 512);
    for (size_t i = 0; i < body.length(); i++) { char c = body[i];
      if (c == '&') esc += "&amp;"; else if (c == '<') esc += "&lt;"; else esc += c; }
    r->send(200, "text/html; charset=utf-8",
      "<!doctype html><meta name=viewport content='width=device-width,initial-scale=1'><title>The Shelf log</title>"
      "<body style='font:14px/1.45 monospace;background:#1b1426;color:#F0E9E3;margin:16px'>"
      "<h2 style='font-family:Georgia,serif'>The Shelf log</h2><p><a style='color:#F2B441' href='/api/log'>raw text</a> - "
      "<a style='color:#F2B441' href='/log?prev=1'>previous run</a> - reload for newest</p><pre style='white-space:pre-wrap'>" + esc + "</pre></body>");
    return true;
  }
  if (url == "/api/play-info" && m == HTTP_GET) { playInfo(r); return true; }
  if (url == "/api/files/move" && m == HTTP_POST) {
    JsonDocument b(&psAlloc);
    if (!parseBody(r, b)) { sendErr(r, 400, "Invalid request"); return true; }
    String fc = b["fromCategory"] | "", tc = b["toCategory"] | "", nm = b["name"] | "";
    if (!isCategory(fc) || !isCategory(tc)) { sendErr(r, 400, "Invalid category"); return true; }
    if (fc == tc) { sendJson(r, 200, "{\"moved\":\"" + jsonEsc(nm) + "\"}"); return true; }
    String safe = sanitizeFilename(nm);
    if (!store->exists(catDir(fc) + "/" + safe)) { sendErr(r, 404, "File not found"); return true; }
    mkdirs(catDir(tc));
    String fin = uniqueName(catDir(tc), safe);
    if (!moveFile(catDir(fc) + "/" + safe, catDir(tc) + "/" + fin)) { sendErr(r, 500, "Could not move file"); return true; }
    migrateExtras(fc, safe, tc, fin);
    sendJson(r, 200, "{\"moved\":\"" + jsonEsc(fin) + "\",\"category\":\"" + tc + "\"}");
    return true;
  }
  if (!url.startsWith("/api/files/")) return false;

  // /api/files/:category/...
  String rest = url.substring(11);
  int s1 = rest.indexOf('/');
  String cat = s1 < 0 ? rest : rest.substring(0, s1);
  String tail = s1 < 0 ? "" : rest.substring(s1 + 1);
  if (!isCategory(cat)) { sendErr(r, 400, "Invalid category"); return true; }

  // Delete ALL files on this shelf (Wayne 2026-12-21, while formats settle):
  // recursive, includes subfolders and sidecars (.part/.meta/.wav), stops
  // playback first for audio shelves. Web UI guards with type-DELETE confirm.
  if (tail == "delete-all" && m == HTTP_DELETE) {
#if defined(SHELF_P4)
    if (cat == "Music" || cat == "Opus" || cat == "MIDI") spkStop();
#endif
    int deleted = 0, failed = 0;
    std::function<void(const String&, int)> wipe = [&](const String& dir, int depth) {
      std::vector<DirEnt> v; listDir(dir, v, 20000);
      for (auto& e : v) {
        String p = dir + "/" + e.name;
        if (e.dir) { if (depth < 6) { wipe(p, depth + 1); store->rmdir(p); } }
        else if (store->remove(p)) deleted++; else failed++;
      }
    };
    { FsGuard g; wipe(catDir(cat), 0); }
    bumpArtGen();
    Serial.printf("[shelf] delete-all %s: %d deleted, %d failed\n", cat.c_str(), deleted, failed);
    sendJson(r, 200, String("{\"deleted\":") + deleted + ",\"failed\":" + failed + "}");
    return true;
  }
  // whole-shelf actions
  if ((tail == "video-thumbs" || tail == "file-thumbs") && m == HTTP_DELETE) bumpArtGen();
  if (tail == "video-thumbs" && m == HTTP_DELETE && cat == "Videos") {
    int n = 0; File d = store->open(DATA_ROOT "/video-thumbs");
    std::vector<String> v; if (d) { File c = d.openNextFile(); while (c) { v.push_back(c.path()); c.close(); c = d.openNextFile(); } d.close(); }
    for (auto& p : v) if (store->remove(p)) n++;
    sendJson(r, 200, String("{\"cleared\":") + n + "}"); return true;
  }
  if (tail == "file-thumbs" && m == HTTP_DELETE) {
    if (!thumbable(cat)) { sendErr(r, 400, "This shelf does not support thumbnails."); return true; }
    int n = 0; File d = store->open(catDir(cat));
    std::vector<String> v; if (d) { File c = d.openNextFile(); while (c) { v.push_back(c.name()); c.close(); c = d.openNextFile(); } d.close(); }
    for (auto& nm : v) if (store->remove(thumbPath("file-thumbs", cat, nm))) n++;
    sendJson(r, 200, String("{\"cleared\":") + n + "}"); return true;
  }
  if (tail == "album-art" && m == HTTP_DELETE) {
    bumpArtGen();
    sendErr(r, 501, "Album art comes from your songs' own tags on the board, so there's nothing to clear."); return true;
  }
  if (tail == "fetch-album-art" || tail == "remove-duplicates" || tail == "standardize-names" || tail == "export" || tail == "download-all") {
    sendErr(r, 501, "That tool isn't available on this board. Use The Shelf on a computer for it."); return true;
  }

  // per-file actions: :name or :name/<action>
  String name, action;
  int s2 = tail.lastIndexOf('/');
  static const char* const ACTIONS[] = {"play", "edit", "thumbnail", "tags", "fetch-art", nullptr};
  if (s2 > 0) {
    String a = tail.substring(s2 + 1);
    for (int i = 0; ACTIONS[i]; i++) if (a == ACTIONS[i]) { action = a; name = tail.substring(0, s2); }
  }
  if (!action.length()) name = tail;
  String safe = sanitizeFilename(name);
  String path = catDir(cat) + "/" + safe;

  if (!action.length() && m == HTTP_DELETE) {
    String rel = safeRelPath(name);
    String delPath = catDir(cat) + "/" + rel;
    if (!rel.length() || !store->exists(delPath) || !store->remove(delPath)) { sendErr(r, 404, "File not found"); return true; }
    migrateExtras(cat, rel, "", "");
    sendJson(r, 200, "{\"deleted\":\"" + jsonEsc(rel) + "\"}");
    return true;
  }
  if (!action.length() && m == HTTP_PUT) {
    String rel = safeRelPath(name);
    path = catDir(cat) + "/" + rel;
    if (!store->exists(path)) { sendErr(r, 404, "File not found"); return true; }
    JsonDocument b(&psAlloc);
    String nn = parseBody(r, b) ? String(b["newName"] | "") : String("");
    nn.trim();
    if (!nn.length()) { sendErr(r, 400, "A new name is required."); return true; }
    String clean = sanitizeFilename(nn);
    String oe = extOf(safe);
    if (!extOf(clean).length() && oe.length()) clean += "." + oe;
    if (clean == safe) { sendJson(r, 200, "{\"renamed\":\"" + jsonEsc(safe) + "\"}"); return true; }
    int rsl = rel.lastIndexOf('/');
    String np = catDir(cat) + "/" + (rsl > 0 ? rel.substring(0, rsl + 1) : "") + clean;
    String a = clean, bb = safe; a.toLowerCase(); bb.toLowerCase();
    if (store->exists(np) && a != bb) { sendErr(r, 409, "\"" + clean + "\" already exists in this shelf."); return true; }
    if (!moveFile(path, np)) { sendErr(r, 500, "Could not rename the file."); return true; }
    migrateExtras(cat, safe, cat, clean);
    sendJson(r, 200, "{\"renamed\":\"" + jsonEsc(clean) + "\"}");
    return true;
  }
  if (action == "play" && m == HTTP_POST) {
    if (!store->exists(path)) { sendErr(r, 404, "File not found"); return true; }
    sendJson(r, 200, String("{\"plays\":") + bumpPlay(cat, safe) + "}");
    screenShowing(cat, safe);                       // the screen shows what was opened
    return true;
  }
  if (action == "edit" && m == HTTP_POST) {
    if (cat != "Pictures") { sendErr(r, 400, "Only pictures can be edited this way."); return true; }
    if (!store->exists(path)) { sendErr(r, 404, "File not found"); return true; }
    JsonDocument f(&psAlloc); f["saveAs"] = true;
    JsonDocument b(&psAlloc); parseBody(r, b, &f);
    bool copy = String(b["saveAs"] | "") == "copy";
    String tmp = String(TMP_ROOT "/edit-") + esp_random() + ".img";
    if (!bodyDataUrlToFile(r, "imageData", tmp, 20u * 1024 * 1024)) { sendErr(r, 400, "Invalid image data"); return true; }
    String fin = safe;
    if (copy) {
      int dot = safe.lastIndexOf('.');
      String base = dot > 0 ? safe.substring(0, dot) : safe, ext = dot > 0 ? safe.substring(dot) : "";
      fin = base + " (edited)" + ext;
      for (int i = 1; store->exists(catDir(cat) + "/" + fin); i++) fin = base + " (edited " + i + ")" + ext;
    }
    if (!moveFile(tmp, catDir(cat) + "/" + fin)) { store->remove(tmp); sendErr(r, 500, "Could not save the picture."); return true; }
    invalidateCounts();
    sendJson(r, 200, "{\"saved\":\"" + jsonEsc(fin) + "\",\"mode\":\"" + (copy ? "copy" : "overwrite") + "\"}");
    return true;
  }
  if (action == "thumbnail") {
    bool video = cat == "Videos", music = isSongShelf(cat);    // Music: the song's cover art
    if (!video && !music && !thumbable(cat)) { sendErr(r, 400, "This shelf does not support thumbnails."); return true; }
    const char* kind = video ? "video-thumbs" : music ? "album-art" : "file-thumbs";
    String tp = thumbPath(kind, cat, safe);
    if (m == HTTP_DELETE) {
      bool had = store->exists(tp); if (had) { store->remove(tp); bumpArtGen(); }
      sendJson(r, 200, String("{\"removed\":") + (had ? "true" : "false") + "}"); return true;
    }
    if (m == HTTP_POST) {
      if (!store->exists(path)) { sendErr(r, 404, "File not found"); return true; }
      mkdirs(String(DATA_ROOT "/") + kind);
      String tmp = tp + ".part";
      if (!bodyDataUrlToFile(r, "imageData", tmp, 10u * 1024 * 1024)) { sendErr(r, 400, "Invalid image data"); return true; }
      moveFile(tmp, tp);
      bumpArtGen();
      sendJson(r, 200, String("{\"saved\":true,\"thumbUrl\":\"/data-files/") + kind + "/" + tp.substring(tp.lastIndexOf('/') + 1) + "?v=" + (uint32_t)(nowMs() / 1000) + "\"}");
      return true;
    }
  }
  if (action == "tags" && m == HTTP_GET && isSongShelf(cat)) {
    JsonDocument meta(&psAlloc); loadJsonFile(META_FILE, meta);
    String mk = cat == "Opus" ? "Opus/" + safe : safe;
    const char* a = meta[mk]["a"] | "";
    const char* t = meta[mk]["t"] | "";
    sendJson(r, 200, String("{\"title\":\"") + jsonEsc(t) + "\",\"artist\":\"" + jsonEsc(a) + "\",\"album\":\"\",\"year\":\"\",\"track\":\"\",\"genre\":\"\",\"readOnly\":true}");
    return true;
  }
  if (action == "tags" || action == "fetch-art") {
    sendErr(r, 501, "Editing tags and looking up album art need The Shelf on a computer. The board shows the art and artist already inside your songs.");
    return true;
  }
  return false;
}

// ------------------------------------------------------------ serving content
static const char* const DATA_DIRS[] = {"album-art", "video-thumbs", "file-thumbs", "drawings", "portal-media", nullptr};

bool serveContent(AsyncWebServerRequest* r, const String& url) {
  if (url.indexOf("..") >= 0) { r->send(400, "text/plain", "Bad path"); return true; }
  if (url.startsWith("/shared/")) {
    String rest = url.substring(8);
    int s = rest.indexOf('/');
    String cat = s < 0 ? rest : rest.substring(0, s);
    String name = s < 0 ? "" : rest.substring(s + 1);
    if (!isCategory(cat) || !name.length() || name.startsWith(".") || name.indexOf("/.") >= 0) { r->send(404, "text/plain", "Not found"); return true; }
    sendFileRanged(r, catDir(cat) + "/" + name);
    return true;
  }
  if (url.startsWith("/play/")) {
    String rest = url.substring(6);
    if (rest.indexOf("/.") >= 0 || rest.startsWith(".")) { r->send(404, "text/plain", "Not found"); return true; }
    sendFileRanged(r, String(PLAY_ROOT "/") + rest);
    return true;
  }
  if (url.startsWith("/data-files/")) {
    String rest = url.substring(12);
    int s = rest.indexOf('/');
    String dir = s < 0 ? "" : rest.substring(0, s), file = s < 0 ? "" : rest.substring(s + 1);
    bool okDir = false; for (int i = 0; DATA_DIRS[i]; i++) if (dir == DATA_DIRS[i]) okDir = true;
    String k = fileKind(file);
    if (!okDir || file.indexOf('/') >= 0 || file.startsWith(".") || extOf(file) == "svg" || (k != "image" && k != "video" && k != "audio")) {
      r->send(404, "text/plain", "Not found"); return true;
    }
    sendFileRanged(r, String(DATA_ROOT "/") + dir + "/" + file, false, r->hasParam("v"));
    return true;
  }
  return false;
}

// The Shelf on the ESP32-P4: web pages for what the touch screen has.
//   /radio  internet radio (channels list, Radio Browser categories incl. Shortwave, search):
//           play on the board speaker or in the browser; now-playing controls
//   /read   Project Gutenberg texts from Books/Gutenberg: read in the browser, with
//           read aloud on the board speaker (same voice as the touch reader, line highlighted)
//           or in the browser (its own voices and speed). Shares the saved place with the
//           touch reader (NVS "reader", readerPosKey).
// /books (LibriVox + Gutenberg search/download) is in p4_books.cpp.
#if defined(SHELF_P4)
#include "shelf.h"
#include "p4_books.h"
#include "p4_ham.h"
#include "p4_speaker.h"
#include <Preferences.h>

static const char WEB_TITLE_READ[] = "Read aloud (web)";   // speaker title while /read speaks

static const char MEDIA_CSS[] PROGMEM = R"CSS(
body{font:16px/1.5 system-ui,sans-serif;background:#241B2F;color:#F0E9E3;max-width:860px;margin:20px auto;padding:0 14px}
h2,h3{font-family:Georgia,serif;margin:.6em 0 .3em}a{color:#7EE8D8}
button,select,input{font:inherit;padding:6px 12px;border-radius:8px;border:1px solid #6b5a80;background:#3a2d4a;color:#F0E9E3}
button{cursor:pointer}button:hover{background:#4d3c62}.row{display:flex;gap:8px;flex-wrap:wrap;align-items:center;margin:8px 0}
.st{padding:8px 0;border-bottom:1px solid #3a2d4a;display:flex;gap:8px;align-items:center}.st .n{flex:1}.st small{color:#b9a9c9}
#np{background:#32263f;border-radius:10px;padding:10px 14px;position:sticky;top:0;z-index:2}
nav a{margin-right:14px})CSS";

static const char RADIO_PAGE[] PROGMEM = R"HTML(<!doctype html><meta name=viewport content='width=device-width,initial-scale=1'>
<title>The Shelf - radio</title><link rel=stylesheet href='/media.css'>
<nav><a href='/'>The Shelf</a><a href='/radio'>Radio</a><a href='/books'>Books</a><a href='/read'>Read</a><a href='/websdr'>WebSDR</a></nav>
<h2>Radio</h2>
<div id=np><div id=npt>Board speaker: ...</div>
<div class=row><button id=tg>Pause / play</button><button id=sp>Stop</button>
Volume <input type=range id=vol min=0 max=100 style='width:160px'> <span id=here></span></div></div>
<div class=row><select id=cat></select> <input id=q size=22 placeholder='station name'> <button id=go>Search</button>
<button id=upd title='Download the latest channels list to the SD card'>Update channels</button></div>
<p id=stat></p><div id=list></div>
<audio id=au></audio>
<script>
const CATS=[['Channels (SD/GitHub)','#ch'],['Shortwave','shortwave'],['Indiana','state:Indiana'],['Popular',''],['News','news'],['Talk','talk'],
['Public Radio','public radio'],['NPR','npr'],['Ham Radio','name:Amateur Radio'],['Weather','weather'],['Sports','sports'],['Classical','classical'],
['Jazz','jazz'],['Blues','blues'],['Rock','rock'],['Classic Rock','classic rock'],['Metal','metal'],['Pop','pop'],['Country','country'],['Oldies','oldies'],
['70s','70s'],['80s','80s'],['90s','90s'],['Dance','dance'],['Electronic','electronic'],['Ambient','ambient'],['Hip Hop','hip hop'],['R&B Soul','soul'],
['Reggae','reggae'],['Folk','folk'],['Bluegrass','bluegrass'],['Christian','christian'],['Gospel','gospel'],['Latin','latin'],['World','world music'],
['Comedy','comedy'],['College','college'],['SomaFM','name:SomaFM'],['BBC','name:BBC']];
const $=i=>document.getElementById(i),esc=s=>String(s).replace(/[&<>"']/g,c=>'&#'+c.charCodeAt(0)+';');
let rows=[],ver=-1;
cat.innerHTML=CATS.map((c,i)=>'<option value='+i+'>'+esc(c[0])+'</option>').join('');
const P=(u)=>fetch(u,{method:'POST'}).then(r=>r.json()).catch(()=>({}));
function show(l){rows=l;list.innerHTML=l.map((s,i)=>'<div class=st><span class=n><b>'+esc(s[0])+'</b> <small>'+esc(s[2]||'')+'</small></span>'+
 '<button onclick=board('+i+')>On the board</button><button onclick=local('+i+')>Here</button></div>').join('')||'<p>Nothing here.</p>';}
async function load(){const c=CATS[cat.value];stat.textContent='Loading...';list.innerHTML='';
 if(c[1]=='#ch'&&!q.value){const j=await(await fetch('/api/radio/channels')).json();stat.textContent=j.list.length+' channels. '+(j.list.length?'':'Tap Update channels to download the list.');show(j.list);return;}
 await P(q.value?'/api/radio/fetch?q='+encodeURIComponent(q.value):'/api/radio/fetch?tag='+encodeURIComponent(c[1]=='#ch'?'':c[1]));ver=-1;poll();}
async function poll(){const j=await(await fetch('/api/radio/stations')).json();stat.textContent=j.status||'';
 if(j.busy){setTimeout(poll,1500);return;}show(j.list);}
function board(i){const s=rows[i];au.pause();here.textContent='';P('/api/player?act=play&url='+encodeURIComponent(s[1])+'&title='+encodeURIComponent(s[0])).then(np);}
function local(i){const s=rows[i];au.src=s[1];au.play().then(()=>here.textContent='Playing here: '+s[0]+' (stop: Stop)').catch(e=>here.textContent='This browser could not play it: '+e.message);}
async function np(){const j=await(await fetch('/api/player')).json();
 npt.textContent='Board speaker: '+(j.active?(j.paused?'paused - ':'playing - ')+j.title:j.opening?'starting...':'stopped')+(j.err?' ('+j.err+')':'')+(j.muted?' [speaker switched off]':'');
 if(document.activeElement!==vol)vol.value=j.vol;}
tg.onclick=()=>P('/api/player?act=toggle').then(np);
sp.onclick=()=>{au.pause();here.textContent='';P('/api/player?act=stop').then(np);};
vol.onchange=()=>P('/api/player?act=vol&v='+vol.value).then(np);
go.onclick=load;cat.onchange=()=>{q.value='';load();};q.onkeydown=e=>{if(e.key=='Enter')load();};
upd.onclick=async()=>{stat.textContent='Downloading the channels list...';await P('/api/radio/channels/update');setTimeout(()=>{cat.value=0;q.value='';load();},6000);};
cat.value=1;load();np();setInterval(np,4000);
</script>)HTML";

static const char READ_PAGE[] PROGMEM = R"HTML(<!doctype html><meta name=viewport content='width=device-width,initial-scale=1'>
<title>The Shelf - read</title><link rel=stylesheet href='/media.css'>
<style>#txt{white-space:pre-wrap;font:19px/1.6 Georgia,serif;background:#2c2238;padding:14px 18px;border-radius:10px;min-height:50vh}
#txt mark{background:#7EE8D8;color:#241B2F;border-radius:3px}</style>
<nav><a href='/'>The Shelf</a><a href='/radio'>Radio</a><a href='/books'>Books</a><a href='/read'>Read</a></nav>
<div id=pick><h2>Read</h2><p>Project Gutenberg books on the shelf (download more on <a href='/books'>Books</a>).
Your place is shared with the reader on the board's screen.</p><div id=bl>Loading...</div></div>
<div id=rd hidden><h3 id=bt></h3>
<div id=np class=row style='position:sticky;top:0;background:#241B2F;z-index:2;padding:6px 0'>
<button id=pv>&lt; Page</button><button id=nx>Page &gt;</button><span id=pg></span>
<select id=mode><option value=b>Read aloud on the board speaker</option><option value=l>Read aloud in this browser</option></select>
<button id=ra>Read aloud</button><button id=rs title='Back to the beginning of the book'>Restart</button><button id=cl>Books</button></div>
<div class=row id=bopt>Board voice <select id=acc><option value=en>US English</option><option value=en-GB>British</option>
<option value=en-AU>Australian</option><option value=en-IN>Indian</option></select></div>
<div class=row id=lopt hidden>Voice <select id=vo></select> Speed <input type=range id=rate min=0.6 max=2 step=0.1 value=1 style='width:120px'> <span id=rv>1.0x</span></div>
<p id=msg></p><div id=txt></div></div>
<script>
const $=i=>document.getElementById(i),esc=s=>String(s).replace(/[&<>"']/g,c=>'&#'+c.charCodeAt(0)+';');
const P=u=>fetch(u,{method:'POST'}).then(r=>r.json()).catch(()=>({}));
const PAGE=3000;let book='',off=0,next=0,size=0,text='',bmap=[],hist=[],reading=false,rmode='b',spans=[],used=0,ends=0,lastIdx=-2,timer=0,lq=[],lpos=0;
function bytemap(t){const m=[];let b=0;for(let i=0;i<t.length;i++){m.push(b);const c=t.codePointAt(i);b+=c<128?1:c<2048?2:c<65536?3:4;if(c>65535){m.push(b);i++;}}m.push(b);return m;}
function ci(byte){byte-=off;let lo=0,hi=bmap.length-1;while(lo<hi){const mid=(lo+hi)>>1;if(bmap[mid]<byte)lo=mid+1;else hi=mid;}return lo;}
function hl(s,e){if(s<0){txt.innerHTML=esc(text);return;}const a=ci(s),b=ci(e);
 txt.innerHTML=esc(text.slice(0,a))+'<mark id=cur>'+esc(text.slice(a,b))+'</mark>'+esc(text.slice(b));
 const c=$('cur');if(c){const r=c.getBoundingClientRect();if(r.top<80||r.bottom>innerHeight-20)c.scrollIntoView({block:'center',behavior:'smooth'});}}
async function books(){const j=await(await fetch('/api/books/local')).json();const g=j.filter(b=>b.kind=='pg');
 bl.innerHTML=g.map(b=>'<div class=st><span class=n>'+esc(b.name.replace(/\.txt$/,''))+'</span><button data-p="'+esc(b.path)+'">Read</button></div>').join('')||'No books yet - get some on <a href=/books>Books</a>.';
 bl.querySelectorAll('button').forEach(x=>x.onclick=()=>openBook(x.dataset.p));}
async function openBook(p){book=p;hist=[];stopRead();const j=await(await fetch('/api/read/pos?path='+encodeURIComponent(p))).json();
 bt.textContent=p.split('/').pop().replace(/\.txt$/,'');pick.hidden=true;rd.hidden=false;history.replaceState(0,'','/read?book='+encodeURIComponent(p));
 await page(j.off||0);if(j.ra>=0&&j.ra>=off&&j.ra<next){msg.textContent='Read aloud stopped here last time - Read aloud carries on.';hl(j.ra,j.ra+1);lpos=j.ra;}else lpos=-1;}
async function page(o){const r=await fetch('/api/read/text?path='+encodeURIComponent(book)+'&off='+o+'&len='+PAGE);
 text=await r.text();off=+r.headers.get('X-Off');next=+r.headers.get('X-Next');size=+r.headers.get('X-Size');bmap=bytemap(text);
 pg.textContent=' '+Math.round(100*off/Math.max(1,size))+'% ';hl(-1);msg.textContent='';P('/api/read/pos?path='+encodeURIComponent(book)+'&off='+off);scrollTo(0,0);}
async function turn(d){if(d>0){if(next>=size){msg.textContent='End of the book.';return false;}hist.push(off);await page(next);}
 else{await page(hist.length?hist.pop():Math.max(0,off-PAGE));}return true;}
// ---- board speaker: the board speaks a page in pieces; poll which piece plays
async function sayFrom(s){const j=await P('/api/read/say?path='+encodeURIComponent(book)+'&off='+s+'&end='+next);
 if(!j.ok){msg.textContent=j.error||'Could not start read aloud.';stopRead();return;}
 spans=j.spans;used=j.used;ends=j.ends;lastIdx=-2;}
async function tick(){if(!reading||rmode!='b')return;const j=await(await fetch('/api/player')).json().catch(()=>null);if(!j||!reading)return;
 if(j.ends!=ends){ends=j.ends;if(used<next)await sayFrom(used);else if(await turn(1))await sayFrom(off);else stopRead();return;}
 if(j.title!='Read aloud (web)'&&!j.opening){if(Date.now()-reading>5000){stopRead();msg.textContent='Read aloud stopped - Read aloud carries on.';}return;}
 if(j.idx>=0&&j.idx<spans.length&&j.idx!=lastIdx){lastIdx=j.idx;hl(spans[j.idx][0],spans[j.idx][1]);lpos=spans[j.idx][0];
  P('/api/read/pos?path='+encodeURIComponent(book)+'&off='+off+'&ra='+lpos);}}
// ---- this browser's own voices
function voices(){const v=speechSynthesis.getVoices();vo.innerHTML=v.map((x,i)=>'<option value='+i+(x.default?' selected':'')+'>'+esc(x.name+' ('+x.lang+')')+'</option>').join('');}
function lspeak(){if(!reading)return;if(!lq.length){turn(1).then(ok=>{if(ok&&reading)lstart(off);else stopRead();});return;}
 const q=lq.shift(),u=new SpeechSynthesisUtterance(text.slice(ci(q[0]),ci(q[1])));const v=speechSynthesis.getVoices()[vo.value];if(v)u.voice=v;
 u.rate=+rate.value;u.onend=()=>lspeak();u.onerror=()=>{};hl(q[0],q[1]);lpos=q[0];P('/api/read/pos?path='+encodeURIComponent(book)+'&off='+off+'&ra='+lpos);speechSynthesis.speak(u);}
function lstart(from){lq=[];const re=/[^.!?\n]+(?:[.!?]+["'\u201d\u2019)]*|\n+|$)/g;let m;while((m=re.exec(text))&&m[0].length){const s=off+bmap[m.index],e=off+bmap[m.index+m[0].length];if(e>from&&m[0].trim())lq.push([Math.max(s,from),e]);}
 speechSynthesis.cancel();lspeak();}
function stopRead(){if(reading&&rmode=='b')P('/api/player?act=stopread');reading=false;speechSynthesis&&speechSynthesis.cancel();clearInterval(timer);ra.textContent='Read aloud';}
ra.onclick=async()=>{if(reading){stopRead();msg.textContent='Stopped - Read aloud carries on from here.';return;}
 reading=Date.now();rmode=mode.value;ra.textContent='Stop reading';msg.textContent='';const from=lpos>=off&&lpos<next?lpos:off;
 if(mode.value=='b'){await sayFrom(from);timer=setInterval(tick,700);}else lstart(from);};
let rsArm=0;rs.onclick=async()=>{if(Date.now()-rsArm>5000){rsArm=Date.now();rs.textContent='Sure?';setTimeout(()=>rs.textContent='Restart',5000);return;}
 rs.textContent='Restart';stopRead();hist=[];lpos=-1;await page(0);P('/api/read/pos?path='+encodeURIComponent(book)+'&off=0&ra=-1');};
pv.onclick=async()=>{const r=reading;stopRead();lpos=-1;await turn(-1);if(r)ra.onclick();};
nx.onclick=async()=>{const r=reading;stopRead();lpos=-1;if(await turn(1)&&r)ra.onclick();};
cl.onclick=()=>{stopRead();rd.hidden=true;pick.hidden=false;history.replaceState(0,'','/read');books();};
mode.onchange=()=>{stopRead();bopt.hidden=mode.value!='b';lopt.hidden=mode.value=='b';localStorage.readMode=mode.value;};
acc.onchange=()=>P('/api/read/accent?tl='+acc.value);rate.oninput=()=>{rv.textContent=(+rate.value).toFixed(1)+'x';localStorage.readRate=rate.value;};
if(!window.speechSynthesis)mode.options[1].disabled=true;else{voices();speechSynthesis.onvoiceschanged=voices;}
if(localStorage.readMode&&window.speechSynthesis)mode.value=localStorage.readMode;if(localStorage.readRate)rate.value=localStorage.readRate;mode.onchange();rate.oninput();
fetch('/api/read/accent').then(r=>r.json()).then(j=>acc.value=j.tl);
const qb=new URLSearchParams(location.search).get('book');books();if(qb)openBook(qb);
</script>)HTML";

static String qparam(AsyncWebServerRequest* r, const char* k) { return r->hasParam(k) ? r->getParam(k)->value() : String(); }
static bool bookPathOk(const String& p) { return p.startsWith("/Books/") && p.indexOf("..") < 0 && p.endsWith(".txt"); }
static void stationsJson(String& out, bool channels) {
  int n = channels ? radioChannelCount() : radioStationCount();
  out.reserve(64 + n * 220);                    // one big block: lands in PSRAM, not internal RAM
  RadioStation s;
  for (int i = 0; i < n; i++) {
    if (!(channels ? radioChannelAt(i, s) : radioStationAt(i, s))) break;
    if (i) out += ',';
    out += "[\""; out += jsonEsc(s.name); out += "\",\""; out += jsonEsc(s.url); out += "\",\""; out += jsonEsc(s.info); out += "\"]";
  }
}
// One stretch of a book from the card: up to len bytes from off, cut back to the last
// whitespace (so no word or UTF-8 character is split) unless it reaches the end.
static bool readBookText(const String& path, uint32_t off, uint32_t len, String& out, uint32_t& next, uint32_t& size) {
  FsGuard g; if (!store) return false;
  File f = store->open(path, "r"); if (!f) return false;
  size = f.size(); if (off > size) off = size;
  f.seek(off); out = ""; out.reserve(len + 1);
  while (out.length() < len && f.available()) out += (char)f.read();
  f.close();
  next = off + out.length();
  if (next < size) {
    int cut = -1;
    for (int i = (int)out.length() - 1; i > (int)out.length() / 2; i--) if (out[i] == ' ' || out[i] == '\n') { cut = i + 1; break; }
    if (cut > 0) { out.remove(cut); next = off + cut; }
  }
  return true;
}

bool handleWebMediaApi(AsyncWebServerRequest* r, const String& url, WebRequestMethod m) {
  if (m == HTTP_GET && url == "/media.css") { r->send_P(200, "text/css", MEDIA_CSS); return true; }
  if (m == HTTP_GET && url == "/radio") { r->send_P(200, "text/html; charset=utf-8", RADIO_PAGE); return true; }
  if (m == HTTP_GET && url == "/read") { r->send_P(200, "text/html; charset=utf-8", READ_PAGE); return true; }

  // ---- board speaker
  if (url == "/api/player" && m == HTTP_GET) {
    uint32_t pos = 0, len = 0; spkTime(pos, len);
    sendJson(r, 200, String("{\"active\":") + (spkActive() ? "true" : "false") + ",\"opening\":" + (spkOpening() ? "true" : "false") +
             ",\"paused\":" + (spkPaused() ? "true" : "false") + ",\"title\":\"" + jsonEsc(spkTitle()) + "\",\"err\":\"" + jsonEsc(spkError()) +
             "\",\"pos\":" + pos + ",\"len\":" + len + ",\"vol\":" + spkVol() + ",\"muted\":" + (spkMuted() ? "true" : "false") +
             ",\"idx\":" + spkListIndex() + ",\"ends\":" + spkListEnds() + "}");
    return true;
  }
  if (url == "/api/player" && m == HTTP_POST) {
    String act = qparam(r, "act");
    if (act == "play") {
      String u = qparam(r, "url"), t = qparam(r, "title");
      if (!(u.startsWith("http://") || u.startsWith("https://")) || u.length() > 440) { sendErr(r, 400, "Not a stream address"); return true; }
      spkPlayUrl(u, t.length() ? t.substring(0, 79) : String("Web radio"));
    } else if (act == "stop") spkStop();
    else if (act == "stopread") { if (spkTitle() == WEB_TITLE_READ) spkStop(); }
    else if (act == "toggle") spkToggle();
    else if (act == "next") spkNext();
    else if (act == "prev") spkPrev();
    else if (act == "vol") spkSetVol(constrain(qparam(r, "v").toInt(), 0, 100));
    else { sendErr(r, 400, "Unknown action"); return true; }
    sendJson(r, 200, "{\"ok\":true}");
    return true;
  }

  // ---- radio lists (the same lists as the touch screen's Radio/SWL screen)
  if (url == "/api/radio/channels" && m == HTTP_GET) {
    if (!radioChannelCount()) radioLoadChannels();
    String l; stationsJson(l, true);
    sendJson(r, 200, "{\"list\":[" + l + "]}");
    return true;
  }
  if (url == "/api/radio/channels/update" && m == HTTP_POST) { radioUpdateChannels(); sendJson(r, 200, "{\"ok\":true}"); return true; }
  if (url == "/api/radio/fetch" && m == HTTP_POST) {
    if (radioBusy()) { sendJson(r, 200, "{\"ok\":false}"); return true; }
    if (r->hasParam("q")) radioFetchSearch(qparam(r, "q")); else radioFetchTag(qparam(r, "tag"));
    sendJson(r, 200, "{\"ok\":true}");
    return true;
  }
  if (url == "/api/radio/stations" && m == HTTP_GET) {
    bool busy = radioBusy();
    String l; if (!busy) stationsJson(l, false);
    sendJson(r, 200, String("{\"busy\":") + (busy ? "true" : "false") + ",\"ver\":" + radioVersion() +
             ",\"status\":\"" + jsonEsc(radioStatus()) + "\",\"list\":[" + l + "]}");
    return true;
  }

  // ---- reader
  if (url == "/api/read/text" && m == HTTP_GET) {
    String p = qparam(r, "path");
    if (!bookPathOk(p)) { sendErr(r, 400, "Not a book"); return true; }
    uint32_t off = (uint32_t)qparam(r, "off").toInt(), len = constrain(qparam(r, "len").toInt(), 200, 12000), next = 0, size = 0;
    String t;
    if (!readBookText(p, off, len, t, next, size)) { sendErr(r, 404, "Book not found"); return true; }
    AsyncWebServerResponse* resp = r->beginResponse(200, "text/plain; charset=utf-8", t);
    resp->addHeader("X-Off", String(off > size ? size : off)); resp->addHeader("X-Next", String(next)); resp->addHeader("X-Size", String(size));
    resp->addHeader("Cache-Control", "no-store");
    r->send(resp);
    return true;
  }
  if (url == "/api/read/pos") {
    String p = qparam(r, "path");
    if (!bookPathOk(p)) { sendErr(r, 400, "Not a book"); return true; }
    String ko = readerPosKey('o', p), ka = readerPosKey('a', p);
    Preferences pr;
    if (m == HTTP_POST) {
      if (pr.begin("reader", false)) {
        if (r->hasParam("off")) { pr.putUInt(ko.c_str(), (uint32_t)qparam(r, "off").toInt()); pr.putString("file", p); pr.putUInt("off", (uint32_t)qparam(r, "off").toInt()); }
        if (r->hasParam("ra")) { long a = qparam(r, "ra").toInt(); pr.putUInt(ka.c_str(), a < 0 ? UINT32_MAX : (uint32_t)a); }
        pr.end();
      }
      sendJson(r, 200, "{\"ok\":true}");
      return true;
    }
    uint32_t o = 0, a = UINT32_MAX;
    if (pr.begin("reader", true)) {
      if (pr.isKey(ko.c_str())) o = pr.getUInt(ko.c_str(), 0);
      else if (pr.getString("file", "") == p) o = pr.getUInt("off", 0);
      if (pr.isKey(ka.c_str())) a = pr.getUInt(ka.c_str(), UINT32_MAX);
      pr.end();
    }
    sendJson(r, 200, String("{\"off\":") + o + ",\"ra\":" + (a == UINT32_MAX ? String(-1) : String(a)) + "}");
    return true;
  }
  if (url == "/api/read/say" && m == HTTP_POST) {
    String p = qparam(r, "path");
    if (!bookPathOk(p)) { sendErr(r, 400, "Not a book"); return true; }
    uint32_t off = (uint32_t)qparam(r, "off").toInt(), end = (uint32_t)qparam(r, "end").toInt();
    if (end <= off) end = off + 3000;
    uint32_t len = end - off; if (len > 8000) len = 8000;
    String t; uint32_t next = 0, size = 0;
    if (!readBookText(p, off, len, t, next, size)) { sendErr(r, 404, "Book not found"); return true; }
    if (next == off + len) t.remove(len);       // speak exactly [off, end): the page the browser shows
    std::vector<String> urls; std::vector<TtsSpan> spans;
    size_t used = ttsBuild(t, off, urls, spans);
    if (urls.empty()) { sendJson(r, 200, String("{\"ok\":false,\"error\":\"Nothing to read here.\"}")); return true; }
    uint32_t endsBefore = spkListEnds();
    spkPlayUrls(urls, WEB_TITLE_READ);
    String out = String("{\"ok\":true,\"used\":") + (off + (uint32_t)used) + ",\"ends\":" + endsBefore + ",\"spans\":[";
    for (size_t i = 0; i < spans.size(); i++) { if (i) out += ','; out += '['; out += spans[i].s; out += ','; out += spans[i].e; out += ']'; }
    sendJson(r, 200, out + "]}");
    return true;
  }
  if (url == "/api/read/accent") {
    if (m == HTTP_POST) {
      String tl = qparam(r, "tl");
      if (tl != "en" && tl != "en-GB" && tl != "en-AU" && tl != "en-IN") { sendErr(r, 400, "Unknown voice"); return true; }
      Preferences pr; if (pr.begin("shelfui", false)) { pr.putString("ttsacc", tl); pr.end(); }
    }
    sendJson(r, 200, "{\"tl\":\"" + jsonEsc(ttsAccent()) + "\"}");
    return true;
  }
  return false;
}
#endif

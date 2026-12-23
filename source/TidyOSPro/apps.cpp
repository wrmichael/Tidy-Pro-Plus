// TidyOS apps: Calculator, Neat Lite, Tidy Lite, Ready Lite, Steady Lite,
//              Browser, Files, Settings, System
#include "screen.h"
#include "crashlog.h"
#include "update.h"
#include <sys/stat.h>
#include <dirent.h>
#include <algorithm>
#include <WiFi.h>
#include <math.h>
#include "core.h"
#include "style.h"
#include "xlsx.h"
#include "officeread.h"
#include "widgets.h"
#include "input.h"
#include "net.h"
#include "tidy_print.h"
#include "spell.h"
#include "shelfmsg.h"
#include "rf_engine.h"
#include "fileserver.h"

using namespace fabgl;

// ====================================================================== base window

class AppFrame : public uiFrame {
public:
  AppFrame(const char * title, Point pos, Size size, AppFrame ** slot)
    : uiFrame(gApp->rootWindow(), title, pos, size, false), m_slot(slot)
  {
    applyStyle(this);
    frameProps().hasMaximizeButton = false;
    frameProps().hasMinimizeButton = true;          // minimizes to the taskbar
    frameProps().resizeable        = false;
    *slot = this;
    Point o = clientOrigin(this);
    cx = o.X + 6;
    cy = o.Y + 6;
  }

  void processEvent(uiEvent * e) override {
    if (e->id == UIEVT_MINIMIZE) { taskbarMinimize(this); return; }
    if (e->id == UIEVT_CLOSE) {
      if (m_closing) return;                 // a second close (double click on X): already on it
      m_closing = true;
      if (!canClose()) { m_closing = false; return; }
      if (m_timer) { gApp->killTimer(m_timer); m_timer = nullptr; }
      onClosing();
      *m_slot = nullptr;
      taskbarForget(this);
      gApp->destroyWindow(this);
      return;
    }
    uiFrame::processEvent(e);
  }

  void open() { bringToFront(this); }
  void startTimer(int ms) { m_timer = gApp->setTimer(this, ms); }

  virtual bool canClose() { return true; }
  virtual void onClosing() {}

  uiButton * button(const char * t, int x, int y, int w, int h = 22) { return S(new uiButton(this, t, Point(x, y), Size(w, h))); }
  uiLabel  * label(const char * t, int x, int y, int w = 0, int h = 0) { return S(new uiLabel(this, t, Point(x, y), Size(w, h))); }
  uiTextEdit * edit(const char * t, int x, int y, int w, int h = 22) { return S(new uiTextEdit(this, t, Point(x, y), Size(w, h))); }

  int cx, cy;     // top-left of usable area

protected:
  AppFrame ** m_slot;
  uiTimerHandle m_timer = nullptr;
  bool m_closing = false;
};

static int s_cascade = 0;
static Point nextPos(int w, int h)
{
  int x = 180 + (s_cascade % 6) * 18, y = 12 + (s_cascade % 6) * 14;
  ++s_cascade;
  if (x + w > SCREEN_W) x = SCREEN_W - w;
  if (y + h > SCREEN_H - 22) y = imax(0, SCREEN_H - 22 - h);
  return Point(x, y);
}

static std::string joinPath(const char * dir, const char * name)
{
  std::string p = dir;
  if (p.empty() || p.back() != '/') p += '/';
  return p + name;
}

// ---------------------------------------------------------------- file picker
// A light file dialog: the list reads the folder from the card each time it draws, so no
// list of files is kept in memory (FabGL's own dialog needed ~10 KB and often wasn't usable).
// Lists a folder (hidden "." names left out). The internal flash (SPIFFS) has no real folders: a file
// "Pictures/x.png" is just a name with a slash in it (and an empty "Pictures/.Pictures" keeps an empty
// folder). There the first part of such names shows as one folder, so flash folders look like any others.
static void forEachEntry(const std::string & dir, std::function<bool(const char *, bool)> cb)
{
  DIR * d = opendir(dir.c_str());
  if (!d) return;
  bool flash = dir.compare(0, strlen(FLASH_MOUNT), FLASH_MOUNT) == 0;
  std::vector<std::string> seen;
  struct dirent * e;
  while ((e = readdir(d)) != nullptr) {
    const char * nm = e->d_name;
    const char * sl = flash ? strchr(nm, '/') : nullptr;
    if (sl) {
      std::string f(nm, sl - nm);
      if (f.empty() || f[0] == '.' || std::find(seen.begin(), seen.end(), f) != seen.end()) continue;
      seen.push_back(f);
      if (!cb(f.c_str(), true)) break;
      continue;
    }
    if (nm[0] == '.') continue;
    if (!strcmp(nm, "view.raw") || !strcmp(nm, "doodle-undo.bin")) continue;   // TidyOS's own scratch files (Pictures, Doodle)
    if (!cb(nm, e->d_type == DT_DIR)) break;
  }
  closedir(d);
}

class FileList : public uiControl {
public:
  static const int RH = 18;
  std::string dir;
  int top = 0, sel = -1, count = 0;
  int clickRow = -1; uint32_t clickAt = 0, openedAt = 0;   // our own double-click (see the mouse handling)
  bool multi = false;                     // "Select several": clicking a file ticks it (folders still open)
  std::vector<std::string> marked;        // the ticked files' names (in this folder)
  bool isMarked(const std::string & n) { return std::find(marked.begin(), marked.end(), n) != marked.end(); }
  void toggleMark(const std::string & n) { auto it = std::find(marked.begin(), marked.end(), n); if (it == marked.end()) marked.push_back(n); else marked.erase(it); }
  std::function<void(const std::string &, bool isDir, bool twice)> onPick;

  FileList(uiWindow * p, Point pos, Size sz) : uiControl(p, pos, sz, true, 0) {
    windowStyle().borderSize = 1;
    windowStyle().borderColor = T.shadow;
    windowStyle().activeBorderColor = T.shadow;
    windowStyle().focusedBorderColor = T.accent;
    windowProps().focusable = true;
  }
  bool hasUp() { return dir != SD_MOUNT && dir != FLASH_MOUNT && dir != FLASH_HOME && dir.size() > 1; }
  int rows() { return imax(1, clientRect(uiOrigin::Window).height() / RH); }
  // entry i (".." first when there is a parent folder); streams the folder every time
  bool entry(int i, std::string & name, bool & isDir) {
    if (hasUp()) { if (i == 0) { name = ".."; isDir = true; return true; } --i; }
    bool found = false;
    forEachEntry(dir, [&](const char * nm, bool dirp) { if (i-- == 0) { name = nm; isDir = dirp; found = true; return false; } return true; });
    return found;
  }
  int countAll() {
    int n = hasUp() ? 1 : 0;
    forEachEntry(dir, [&](const char *, bool) { ++n; return true; });
    return n;
  }
  // the rows on show, kept between repaints: reading the folder and every file's size from the storage for
  // each repaint made the list flash two or three times (a second or two) after a move or a closed dialog
  struct Row { std::string nm; bool dir; long sz; };
  std::vector<Row> rowsShown;
  int shownTop = -1, shownRows = 0;
  void setDir(const std::string & d) { if (d != dir) marked.clear(); dir = d; top = 0; sel = -1; count = countAll(); shownTop = -1; repaint(); }
  void scroll(int by) { int t = imax(0, imin(count - rows(), top + by)); if (t != top) { top = t; repaint(); } }
  // highlight the entry with this name (e.g. the song now playing) and scroll it into view; "" or not here = none
  void selectName(const std::string & nm) {
    int i = hasUp() ? 1 : 0, found = -1;
    if (!nm.empty()) {
      DIR * d = opendir(dir.c_str());
      if (d) {
        struct dirent * e;
        while ((e = readdir(d)) != nullptr) { if (e->d_name[0] == '.') continue; if (nm == e->d_name) { found = i; break; } ++i; }
        closedir(d);
      }
    }
    if (found == sel) return;
    sel = found;
    if (sel >= 0 && sel < top) top = sel;
    if (sel >= 0 && sel >= top + rows()) top = sel - rows() + 1;
    repaint();
  }

  void processEvent(uiEvent * e) override {
    uiControl::processEvent(e);
    switch (e->id) {
      case UIEVT_PAINT: {
        Rect cr = clientRect(uiOrigin::Window);
        beginPaint(e, cr);
        auto cv = canvas();
        cv->setBrushColor(T.win);
        cv->fillRectangle(cr);
        // walk the folder once for the visible rows
        int row = 0, idx = 0;
        if (shownTop != top || shownRows != rows()) {       // (re)read the rows on show, once
          rowsShown.clear();
          int sk = top, want = rows();
          if (hasUp()) { if (sk > 0) --sk; else rowsShown.push_back({ "..", true, -1 }); }
          forEachEntry(dir, [&](const char * nm, bool dirp) {
            if ((int)rowsShown.size() >= want) return false;
            if (sk > 0) { --sk; return true; }
            rowsShown.push_back({ nm, dirp, dirp ? -1 : fileSize(joinPath(dir.c_str(), nm).c_str()) });
            return true;
          });
          shownTop = top; shownRows = want;
        }
        auto drawRow = [&](const char * nm, bool isDir, long sz) {
          int y = cr.Y1 + row * RH;
          bool mk = multi && !isDir && isMarked(nm);
          bool s = multi ? mk : idx == sel;
          cv->setBrushColor(s ? T.accent : T.win);
          if (s) cv->fillRectangle(cr.X1, y, cr.X2, y + RH - 1);
          cv->setPenColor(s ? T.accentText : T.text);
          char b[80];
          std::string shown = toLatin1(nm);                 // accented letters (é, ü) as the font has them
          if (multi && !isDir) snprintf(b, sizeof(b), "%s %s", mk ? "[x]" : "[  ]", shown.c_str());
          else snprintf(b, sizeof(b), isDir ? "[%s]" : "%s", shown.c_str());
          // the size, on the right (files only)
          int nameRight = cr.X2 - 6;
          if (!isDir) {
            if (sz >= 0) {
              char z[16];
              if (sz < 1024) snprintf(z, sizeof(z), "%ld B", sz);
              else if (sz < 1024L * 1024) snprintf(z, sizeof(z), "%ld KB", (sz + 1023) / 1024);
              else snprintf(z, sizeof(z), "%.1f MB", sz / 1048576.0);
              int zw = cv->textExtent(&FONT_std_12, z);
              cv->setPenColor(s ? T.accentText : (T.shadow == T.win ? T.text : T.shadow));
              cv->drawText(&FONT_std_12, cr.X2 - 6 - zw, y + 3, z);
              cv->setPenColor(s ? T.accentText : T.text);
              nameRight = cr.X2 - 6 - zw - 10;
            }
          }
          std::string nmT = b;                              // a long name stops short of the size
          while (nmT.size() > 4 && cr.X1 + 6 + cv->textExtent(&FONT_std_14, nmT.c_str()) > nameRight) { nmT.resize(nmT.size() - 4); nmT += "..."; }
          cv->drawText(&FONT_std_14, cr.X1 + 6, y + 2, nmT.c_str());
          ++row;
        };
        idx = top;
        for (auto & r : rowsShown) { drawRow(r.nm.c_str(), r.dir, r.sz); ++idx; }
        if (count == 0 || (count == 1 && hasUp() && row <= 1)) {
          cv->setPenColor(T.shadow); cv->setBrushColor(T.win);
          cv->drawText(&FONT_std_12, cr.X1 + 6, cr.Y1 + row * RH + 4, "(no files here)");
        }
        break;
      }
      case UIEVT_MOUSEBUTTONDOWN:
      case UIEVT_DBLCLICK: {
        app()->setFocusedWindow(this);
        Rect cr = clientRect(uiOrigin::Window);
        int i = top + (e->params.mouse.status.Y - cr.Y1) / RH;
        std::string nm; bool isDir = false;
        if (i < count && entry(i, nm, isDir)) {
          if (multi && !isDir) {                          // several-select: a click ticks or unticks the file
            if (e->id == UIEVT_DBLCLICK) break;
            toggleMark(nm); sel = i; repaint();
            if (onPick) onPick(nm, false, false);
            break;
          }
          if (e->id == UIEVT_DBLCLICK && (isDir || i != sel)) break;   // folders open on the first click
          // a double click, counted here too: FabGL's needs both clicks at the very same pixel within 250 ms,
          // which a click from the browser (Wi-Fi delays) or a tap on a phone almost never manages, so
          // double-clicking a song (or anything) in Files often did nothing. Now: a second click on the same
          // row within 0.7 s opens it, and FabGL's own double click is ignored if that already happened.
          bool twice = false;
          if (e->id == UIEVT_DBLCLICK) twice = millis() - openedAt > 700;
          else if (!isDir && i == sel && clickRow == i && millis() - clickAt < 700) twice = true;
          if (e->id == UIEVT_MOUSEBUTTONDOWN) { clickRow = twice ? -1 : i; clickAt = millis(); }
          if (twice) openedAt = millis();
          if (e->id == UIEVT_DBLCLICK && !twice) break;
          sel = i; repaint();
          if (onPick) onPick(nm, isDir, twice);
        }
        break;
      }
      case UIEVT_MOUSEWHEEL:
        scroll(-e->params.mouse.status.wheelDelta * 3);
        break;
      case UIEVT_KEYDOWN: {
        int vk = e->params.key.VK;
        int ns = sel;
        if (vk == VK_DOWN) ns = imin(count - 1, sel + 1);
        else if (vk == VK_UP) ns = imax(0, sel - 1);
        else if (vk == VK_PAGEDOWN) ns = imin(count - 1, sel + rows());
        else if (vk == VK_PAGEUP) ns = imax(0, sel - rows());
        else if (vk == VK_RETURN && sel >= 0) { std::string nm; bool isDir; if (entry(sel, nm, isDir) && onPick) onPick(nm, isDir, true); break; }
        else break;
        if (ns != sel && ns >= 0) {
          sel = ns;
          if (sel < top) top = sel;
          if (sel >= top + rows()) top = sel - rows() + 1;
          repaint();
          std::string nm; bool isDir;
          if (entry(sel, nm, isDir) && !isDir && onPick) onPick(nm, false, false);
        }
        break;
      }
      default: break;
    }
  }
};

// returns full path or "" when cancelled
std::string askFile(const char * title, const char * okText, const char * defName, const std::string & startDir)
{
  const int W = 400, H = 336;
  auto f = new uiFrame(gApp->rootWindow(), title, Point((SCREEN_W - W) / 2, (SCREEN_H - 22 - H) / 2), Size(W, H), false);
  applyStyle(f);
  f->frameProps().resizeable = false;
  f->frameProps().hasMaximizeButton = false;
  f->frameProps().hasMinimizeButton = false;
  Point o = clientOrigin(f);
  int x = o.X + 8, y = o.Y + 6;
  auto where = S(new uiLabel(f, "", Point(x, y), Size(W - 24, 16)));
  where->labelStyle().textFont = &FONT_std_12;
  auto list = new FileList(f, Point(x, y + 20), Size(W - 60, FileList::RH * 10 + 2));
  auto up = S(new uiButton(f, "Up", Point(x + W - 54, y + 20), Size(36, 26)));
  auto dn = S(new uiButton(f, "Dn", Point(x + W - 54, y + 20 + FileList::RH * 10 - 24), Size(36, 26)));
  y += 20 + FileList::RH * 10 + 10;
  S(new uiLabel(f, "Name:", Point(x, y + 4), Size(48, 18)));
  auto name = S(new uiTextEdit(f, defName ? defName : "", Point(x + 52, y), Size(W - 76, 24)));
  y += 34;
  auto ok = S(new uiButton(f, okText, Point(x + W - 196, y), Size(84, 26)));
  auto cancel = S(new uiButton(f, "Cancel", Point(x + W - 104, y), Size(84, 26)));
  auto showDir = [&]() { char b[96]; snprintf(b, sizeof(b), "Folder: %s", list->dir.c_str()); where->setText(b); where->repaint(); };
  list->onPick = [&](const std::string & nm, bool isDir, bool twice) {
    if (isDir) {
      std::string d = list->dir;
      if (nm == "..") { size_t p = d.rfind('/'); d = p > 0 ? d.substr(0, p) : d; }
      else d = joinPath(d.c_str(), nm.c_str());
      list->setDir(d);
      showDir();
      return;
    }
    name->setText(nm.c_str()); name->repaint();
    if (twice) f->exitModal(1);
  };
  up->onClick = [&]() { list->scroll(-8); };
  dn->onClick = [&]() { list->scroll(8); };
  ok->onClick = [&]() { f->exitModal(1); };
  cancel->onClick = [&]() { f->exitModal(0); };
  f->onKeyUp = [&](uiKeyEventInfo const & k) {
    if (k.VK == VK_ESCAPE) f->exitModal(0);
    else if ((k.VK == VK_RETURN || k.VK == VK_KP_ENTER) && gApp->focusedWindow() == name) f->exitModal(1);
  };
  std::string d = startDir.empty() ? documentsDir() : startDir;
  DIR * test = opendir(d.c_str());
  if (test) closedir(test); else d = documentsDir();
  list->dir = d;
  list->count = list->countAll();
  showDir();
  gApp->setFocusedWindow(name);
  int r = gApp->showModalWindow(f);
  std::string nm = name->text() ? name->text() : "";
  std::string dir = list->dir;
  gApp->destroyWindow(f);
  while (!nm.empty() && nm.back() == ' ') nm.pop_back();
  if (r != 1 || nm.empty()) return "";
  if (nm[0] == '/') return nm;
  return joinPath(dir.c_str(), nm.c_str());
}

static std::string dirOf(const std::string & path)
{
  size_t p = path.rfind('/');
  return p == std::string::npos ? documentsDir() : path.substr(0, p);
}

static std::string baseName(const std::string & path)
{
  size_t p = path.rfind('/');
  return p == std::string::npos ? path : path.substr(p + 1);
}

// ====================================================================== Calculator

class CalcApp : public AppFrame {
public:
  static AppFrame * inst;
  uiLabel * disp;
  double acc = 0;
  char   op = 0;
  std::string cur = "0";
  bool   fresh = true;

  CalcApp() : AppFrame("Calculator", Point(200, 60), Size(236, 318), &inst) {
    disp = label("0", cx, cy, 216, 40);
    disp->labelStyle().textFont = &FONT_std_24;
    disp->labelStyle().textAlign = uiHAlign::Right;
    disp->labelStyle().backgroundColor = T.face;
    static const char * keys[20] = { "C", "<-", "%", "/", "7", "8", "9", "*", "4", "5", "6", "-",
                                     "1", "2", "3", "+", "+/-", "0", ".", "=" };
    for (int i = 0; i < 20; ++i) {
      auto b = button(keys[i], cx + (i % 4) * 55, cy + 48 + (i / 4) * 46, 51, 42);
      b->buttonStyle().textFont = &FONT_std_18;
      b->setFocusIndex(-1);
      if (i == 19 || (i % 4 == 3 && i > 0)) { b->buttonStyle().backgroundColor = T.accent; b->buttonStyle().textColor = T.accentText; }
      b->onClick = [this, i]() { press(keys[i]); gApp->setFocusedWindow(nullptr); };
    }
    onKeyDown = [this](uiKeyEventInfo const & k) {
      char c = k.ASCII;
      if (c >= '0' && c <= '9') { char s[2] = { c, 0 }; press(s); }
      else if (c == '.' || c == ',') press(".");
      else if (c == '+' || c == '-' || c == '*' || c == '/' || c == '%') { char s[2] = { c, 0 }; press(s); }
      else if (c == '=' || k.VK == VK_RETURN || k.VK == VK_KP_ENTER) press("=");
      else if (k.VK == VK_BACKSPACE) press("<-");
      else if (k.VK == VK_ESCAPE || k.VK == VK_DELETE || c == 'c' || c == 'C') press("C");
    };
  }

  double val() { return atof(cur.c_str()); }

  void show(double v) {
    if (isnan(v) || isinf(v)) { cur = "Error"; }
    else {
      char b[32];
      snprintf(b, sizeof(b), "%.10g", v);
      cur = b;
    }
    disp->setText(cur.c_str());
    disp->repaint();
  }

  double apply(double a, char o, double b) {
    switch (o) {
      case '+': return a + b;
      case '-': return a - b;
      case '*': return a * b;
      case '/': return b == 0 ? NAN : a / b;
    }
    return b;
  }

  void press(const char * k) {
    if (cur == "Error" && k[0] != 'C') { cur = "0"; fresh = true; op = 0; }
    if (isdigit((unsigned char)k[0]) || k[0] == '.') {
      if (fresh) { cur = (k[0] == '.') ? "0." : k; fresh = false; }
      else {
        if (k[0] == '.' && cur.find('.') != std::string::npos) return;
        if (cur.size() >= 14) return;
        if (cur == "0" && k[0] != '.') cur = k; else cur += k;
      }
    } else if (!strcmp(k, "C")) { cur = "0"; acc = 0; op = 0; fresh = true; }
    else if (!strcmp(k, "<-")) { if (!fresh && cur.size() > 1) cur.pop_back(); else { cur = "0"; fresh = true; } }
    else if (!strcmp(k, "+/-")) { if (cur[0] == '-') cur.erase(0, 1); else if (cur != "0") cur = "-" + cur; }
    else if (!strcmp(k, "%")) { show(val() / 100); fresh = true; return; }
    else if (!strcmp(k, "=")) { if (op) { acc = apply(acc, op, val()); op = 0; show(acc); } fresh = true; return; }
    else {   // operator
      if (op && !fresh) { acc = apply(acc, op, val()); show(acc); }
      else if (!op) acc = val();
      op = k[0];
      fresh = true;
      return;
    }
    disp->setText(cur.c_str());
    disp->repaint();
  }
};
AppFrame * CalcApp::inst = nullptr;

void openCalculator()
{
  if (!CalcApp::inst) new CalcApp();
  CalcApp::inst->open();
}

// ====================================================================== Speaker (ESP32-P4 board only)
// Plays MIDI songs on the board's own speaker (ES8311 + amplifier): the 20 songs built into the firmware to
// test it, and any .mid files in the Music or MIDI folders. The board's MIDI synthesiser is in p4_board.cpp.
#ifdef TIDYOS_P4
#include "p4_board.h"
#include "midi_songs.h"
class SpeakerApp : public AppFrame {
public:
  static AppFrame * inst;
  uiListBox * list;
  uiLabel * now, * stat, * volLbl;
  uiSlider * vol;
  std::vector<std::string> files;      // .mid files found, after the built-in songs
  bool playAll = false;
  int playing = -1;

  SpeakerApp() : AppFrame("Speaker", nextPos(440, 410), Size(440, 410), &inst) {
    label("Songs built in to test the speaker, and .mid files in Music or MIDI:", cx, cy, 420, 16);
    list = S(new uiListBox(this, Point(cx, cy + 20), Size(420, 240)));
    list->items().takeStrings();
    list->listBoxStyle().itemHeight = 18;
    list->onDblClick = [this]() { play(list->firstSelectedItem(), false); };
    int y = cy + 268;
    button("Play", cx, y, 70)->onClick = [this]() { play(list->firstSelectedItem() < 0 ? 0 : list->firstSelectedItem(), false); };
    button("Play all", cx + 76, y, 80)->onClick = [this]() { play(list->firstSelectedItem() < 0 ? 0 : list->firstSelectedItem(), true); };
    button("Stop", cx + 162, y, 70)->onClick = [this]() { playAll = false; playing = -1; p4Stop(); };
    button("Test chime", cx + 238, y, 96)->onClick = [this]() { playAll = false; playing = -1; p4PlayTestTone(); };
    button("Rescan", cx + 340, y, 80)->onClick = [this]() { fill(); };
    y += 32;
    label("Volume", cx, y + 3, 54, 16);
    vol = S(new uiSlider(this, Point(cx + 58, y + 1), Size(300, 20), uiOrientation::Horizontal));
    vol->setup(0, 100, 10);
    vol->sliderStyle().backgroundColor    = T.win;
    vol->sliderStyle().slideColor         = T.face;
    vol->sliderStyle().rangeColor         = T.accent;
    vol->sliderStyle().gripColor          = T.text;
    vol->sliderStyle().mouseOverGripColor = T.accent;
    vol->sliderStyle().ticksColor         = T.shadow;
    vol->setPosition(p4Volume());
    vol->onChange = [this]() { p4SetVolume(vol->position()); showVol(); };
    volLbl = label("", cx + 366, y + 3, 54, 16);
    showVol();
    y += 28;
    now = label("", cx, y, 420, 18);
    now->labelStyle().textFont = &FONT_std_14;
    stat = label("", cx, y + 22, 420, 16);
    fill();
    onTimer = [this](uiTimerHandle) { tick(); };
    startTimer(300);
    tick();
  }

  void showVol() { char b[12]; snprintf(b, sizeof(b), "%d%%", p4Volume()); volLbl->setText(b); volLbl->repaint(); }

  static void scan(const std::string & dir, std::vector<std::string> & out) {
    DIR * d = opendir(dir.c_str());
    if (!d) return;
    struct dirent * e;
    while ((e = readdir(d)) != nullptr && out.size() < 200) {
      if (e->d_type == DT_DIR) continue;
      const char * x = fileExt(e->d_name);
      if (!strcmp(x, "mid") || !strcmp(x, "midi")) out.push_back(dir + "/" + e->d_name);
    }
    closedir(d);
  }

  void fill() {
    files.clear();
    scan(FLASH_HOME "/Music", files);
    scan(FLASH_HOME "/MIDI", files);
    if (gSDMounted) { scan(SD_MOUNT "/Music", files); scan(SD_MOUNT "/MIDI", files); scan(SD_MOUNT "/Documents", files); }
    std::sort(files.begin(), files.end());
    list->items().clear();
    char b[128];
    for (int i = 0; i < BUILTIN_SONG_COUNT; ++i) {
      snprintf(b, sizeof(b), "%2d  %s  (%s)", i + 1, BUILTIN_SONGS[i].title, BUILTIN_SONGS[i].by);
      list->items().append(b);
    }
    for (auto & f : files) { snprintf(b, sizeof(b), "     %s", f.c_str() + f.find_last_of('/') + 1); list->items().append(b); }
    list->selectItem(playing >= 0 && playing < count() ? playing : 0);
    list->repaint();
  }

  int count() { return BUILTIN_SONG_COUNT + (int)files.size(); }

  void play(int i, bool all) {
    if (i < 0 || i >= count()) return;
    playAll = all;
    playing = i;
    bool ok = i < BUILTIN_SONG_COUNT ? p4PlayMidi(BUILTIN_SONGS[i].data, BUILTIN_SONGS[i].len, BUILTIN_SONGS[i].title)
                                     : p4PlayMidiFile(files[i - BUILTIN_SONG_COUNT]);
    if (!ok) { stat->setText(p4AudioOk() ? "That file couldn't be played (is it a MIDI file?)" : p4AudioStatus().c_str()); stat->repaint(); playing = -1; return; }
    list->selectItem(i);
    list->repaint();
  }

  uint32_t quiet = 0;
  void tick() {
    uint32_t pos, len;
    p4SongTime(pos, len);
    char b[160];
    std::string t = p4SongTitle();
    if (p4Playing()) {
      snprintf(b, sizeof(b), "Playing: %s   %u:%02u / %u:%02u", t.c_str(), (unsigned)(pos / 60000), (unsigned)(pos / 1000 % 60), (unsigned)(len / 60000), (unsigned)(len / 1000 % 60));
      quiet = 0;
    } else {
      snprintf(b, sizeof(b), "%s", p4AudioOk() ? "Stopped. Pick a song and press Play (or double-click it)." : p4AudioStatus().c_str());
      // "Play all": on to the next one once this one has finished (a moment after, so a new song can start)
      if (playAll && playing >= 0 && ++quiet >= 2) {
        quiet = 0;
        if (playing + 1 < count()) play(playing + 1, true); else { playAll = false; playing = -1; }
      }
    }
    if (strcmp(now->text(), b)) { now->setText(b); now->repaint(); }
    snprintf(b, sizeof(b), "%s - %d built-in, %d file%s%s", p4AudioStatus().c_str(), BUILTIN_SONG_COUNT, (int)files.size(), files.size() == 1 ? "" : "s", playAll ? " - playing them all" : "");
    if (strcmp(stat->text(), b)) { stat->setText(b); stat->repaint(); }
  }

  void onClosing() override { }       // (the song keeps playing after the window closes: Stop stops it)
};
AppFrame * SpeakerApp::inst = nullptr;

void openSpeaker()
{
  if (!SpeakerApp::inst) new SpeakerApp();
  SpeakerApp::inst->open();
}
#endif
#ifndef TIDYOS_V3                   // (boards with PSRAM: the V4s, the XIAO and the P4)
#include "builder_app.h"            // Builder: make your own apps, the Visual Basic way
#endif

// ====================================================================== Neat Lite (text editor)

// Neat Lite: a small word processor. Fonts, sizes (slider), bold, underline, alignment,
// paragraph spacing; saves .rtf (opens in Word / LibreOffice) or plain .txt.
#include "richtext.h"

class NeatApp : public AppFrame {
public:
  static AppFrame * inst;
  RichText * rt;
  uiLabel *  saved;
  uiButton * fontBtn, * boldBtn, * underBtn, * alignBtn[3], * linesBtn, * colorBtn;
  uiSlider * sizeSl;
  uiLabel  * sizeLbl, * afterLbl;
  std::string path;
  bool dirty = false;
  bool updating = false;

  NeatApp() : AppFrame("Neat Lite - Untitled", Point(4, 4), Size(632, 452), &inst) {
    // row 1: file
    button("New",      cx,       cy, 44)->onClick = [this]() { newDoc(); };
    button("Save",     cx + 48,  cy, 44)->onClick = [this]() { save(); };
    button("Open",     cx + 96,  cy, 46)->onClick = [this]() { openDoc(); };
    button("Save as",  cx + 146, cy, 60)->onClick = [this]() { saveAs(); };
    button("Print",    cx + 210, cy, 46)->onClick = [this]() { print(); };
    button("Spelling", cx + 260, cy, 70)->onClick = [this]() { spelling(); };
    auto hint = label("Ctrl+B bold   Ctrl+U underline", cx + 338, cy + 4, 200, 16);
    hint->labelStyle().textFont = &FONT_std_12;
    saved = makeSavedLight(this, cx + 546, cy + 2);

    // row 2: text
    int y = cy + 26;
    fontBtn = button("", cx, y, 120);
    fontBtn->onClick = [this]() { rt->setFont((rt->styleHere().font + 1) % richFontCount()); refreshBar(); focusText(); };
    boldBtn = button("B", cx + 124, y, 26);
    boldBtn->buttonStyle().textFont = &FONT_std_16;
    boldBtn->onClick = [this]() { rt->toggleFlag(RS_BOLD); refreshBar(); focusText(); };
    underBtn = button("U", cx + 154, y, 26);
    underBtn->onClick = [this]() { rt->toggleFlag(RS_UNDER); refreshBar(); focusText(); };
    label("Size", cx + 188, y + 4, 30, 16);
    sizeSl = S(new uiSlider(this, Point(cx + 220, y + 1), Size(190, 20), uiOrientation::Horizontal));
    sizeSl->setup(8, 48, 8);
    sizeSl->sliderStyle().backgroundColor    = T.win;
    sizeSl->sliderStyle().slideColor         = T.face;
    sizeSl->sliderStyle().rangeColor         = T.accent;
    sizeSl->sliderStyle().gripColor          = T.text;
    sizeSl->sliderStyle().mouseOverGripColor = T.accent;
    sizeSl->sliderStyle().ticksColor         = T.shadow;
    sizeSl->onChange = [this]() { if (!updating) { rt->setSize(sizeSl->position()); refreshBar(); } };
    sizeLbl = label("", cx + 414, y + 4, 42, 16);
    static const char * al[3] = { "Left", "Centre", "Right" };
    for (int i = 0; i < 3; ++i) {
      alignBtn[i] = button(al[i], cx + 462 + i * 54, y, 50);
      alignBtn[i]->onClick = [this, i]() { rt->paraAlign(i); refreshBar(); focusText(); };
    }

    // row 3: paragraph
    y = cy + 52;
    label("Paragraph:", cx, y + 4, 74, 16);
    label("space after", cx + 76, y + 4, 70, 16)->labelStyle().textFont = &FONT_std_12;
    button("-", cx + 148, y, 24)->onClick = [this]() { rt->paraAfter(-4); refreshBar(); focusText(); };
    afterLbl = label("", cx + 176, y + 4, 44, 16);
    button("+", cx + 222, y, 24)->onClick = [this]() { rt->paraAfter(4); refreshBar(); focusText(); };
    linesBtn = button("", cx + 256, y, 110);
    linesBtn->onClick = [this]() {
      int sp = rt->doc.paras[rt->cur.p].spacing;
      rt->paraSpacing(sp == 100 ? 150 : sp == 150 ? 200 : 100);
      refreshBar(); focusText();
    };
    colorBtn = button("", cx + 374, y, 118);
    colorBtn->onClick = [this]() {
      if (gColors == 2) { gApp->messageBox("Neat", "Colours need the 4 or 8 colour screen.", "OK", nullptr, nullptr, uiMessageBoxIcon::Info); return; }
      int n = gColors >= 8 ? RCOLOR_COUNT : 3;        // 4-colour screen: black, blue, gray
      rt->setColor((rt->styleHere().color + 1) % n);
      refreshBar(); focusText();
    };
    auto tip = label("Select text to style part", cx + 498, y + 4, 120, 16);
    tip->labelStyle().textFont = &FONT_std_12;

    rt = new RichText(this, Point(cx, cy + 78), Size(618, 344));
    rt->isMisspelled = [](const std::string & w) { return !spellIsWord(w); };
    rt->onModified = [this]() { if (!dirty) { dirty = true; setSavedLight(saved, false); } };
    rt->onSelChange = [this]() { refreshBar(); };
    rt->onKey = [this](uiKeyEventInfo const & k) {
      if (!k.CTRL) return false;
      if (k.VK == VK_s || k.VK == VK_S) { save(); return true; }
      if (k.VK == VK_o || k.VK == VK_O) { openDoc(); return true; }
      if (k.VK == VK_n || k.VK == VK_N) { newDoc(); return true; }
      if (k.VK == VK_p || k.VK == VK_P) { print(); return true; }
      if (k.VK == VK_PLUS || k.VK == VK_EQUALS || k.VK == VK_KP_PLUS) { rt->setSize(rt->styleHere().size + 2); refreshBar(); return true; }
      if (k.VK == VK_MINUS || k.VK == VK_KP_MINUS) { rt->setSize(rt->styleHere().size - 2); refreshBar(); return true; }
      return false;
    };
    refreshBar();
  }

  void focusText() { gApp->setFocusedWindow(rt); }

  static void mark(uiButton * b, bool on) {
    b->buttonStyle().backgroundColor = on ? T.accent : T.face;
    b->buttonStyle().textColor       = on ? T.accentText : T.text;
    b->repaint();
  }

  void refreshBar() {
    updating = true;
    RStyle st = rt->styleHere();
    char b[40];
    snprintf(b, sizeof(b), "Font: %s", richFontName(st.font));
    fontBtn->setText(b); fontBtn->repaint();
    mark(boldBtn, st.flags & RS_BOLD);
    mark(underBtn, st.flags & RS_UNDER);
    if (sizeSl->position() != st.size) sizeSl->setPosition(st.size);
    snprintf(b, sizeof(b), "%d px", st.size);
    sizeLbl->setText(b); sizeLbl->repaint();
    const RPara & P = rt->doc.paras[rt->doc.clamp(rt->cur).p];
    for (int i = 0; i < 3; ++i) mark(alignBtn[i], P.align == i);
    snprintf(b, sizeof(b), "%d px", P.after);
    afterLbl->setText(b); afterLbl->repaint();
    snprintf(b, sizeof(b), "Lines: %s", P.spacing == 200 ? "double" : P.spacing == 150 ? "1.5" : "single");
    linesBtn->setText(b); linesBtn->repaint();
    int col = st.color < RCOLOR_COUNT ? st.color : 0;
    snprintf(b, sizeof(b), "Colour: %s", RCOLORS[col].name);
    colorBtn->setText(b);
    colorBtn->buttonStyle().textColor = col == 2 ? T.text : RichText::textColor(col);   // gray on a gray button wouldn't show
    colorBtn->repaint();
    updating = false;
  }

  std::string docTitle() { return path.empty() ? std::string("Untitled") : baseName(path); }

  void print() {
    PrintDoc d;
    d.title = docTitle();
    for (size_t p = 0; p < rt->doc.paras.size(); ++p) d.lines.push_back(rt->doc.text(p));
    printDialog(d);
  }

  // next misspelled word at or after `from` (stops at `stop` if given)
  bool findNext(RPos from, RPos stop, bool useStop, RPos & a, RPos & b) {
    for (int p = from.p; p < (int)rt->doc.paras.size(); ++p) {
      std::string l = rt->doc.text(p);
      int i = p == from.p ? from.o : 0, n = l.size();
      while (i < n) {
        while (i < n && !isalpha((unsigned char)l[i])) ++i;
        int st = i;
        while (i < n && (isalpha((unsigned char)l[i]) || (l[i] == '\'' && i + 1 < n && isalpha((unsigned char)l[i + 1])))) ++i;
        if (useStop && !(RPos(p, st) < stop)) return false;
        if (i > st && !spellIsWord(l.substr(st, i - st))) { a = RPos(p, st); b = RPos(p, i); return true; }
      }
    }
    return false;
  }

  // 0 stop, 1 change, 2 ignore, 3 add
  int spellAsk(const std::string & word, std::string & replacement) {
    std::vector<std::string> sug;
    spellSuggest(word, sug, 6);
    auto f = new uiFrame(gApp->rootWindow(), "Spelling", Point(276, 226), Size(356, 226), false);
    applyStyle(f);
    f->frameProps().resizeable = false;
    f->frameProps().hasMaximizeButton = false;
    f->frameProps().hasMinimizeButton = false;
    Point o = clientOrigin(f);
    int x = o.X + 8, y = o.Y + 6;
    S(new uiLabel(f, "Not in the dictionary:", Point(x, y), Size(150, 18)));
    auto wl = S(new uiLabel(f, word.c_str(), Point(x + 150, y - 2), Size(186, 22)));
    wl->labelStyle().textFont = &FONT_std_18;
    wl->labelStyle().textColor = T.warn;
    y += 26;
    auto list = S(new uiListBox(f, Point(x, y), Size(200, 132)));
    list->items().takeStrings();
    for (auto & w : sug) list->items().append(w.c_str());
    if (sug.empty()) list->items().append("(no suggestions)");
    else list->selectItem(0);
    auto change = S(new uiButton(f, "Change",            Point(x + 210, y),       Size(126, 26)));
    auto ignore = S(new uiButton(f, "Ignore",            Point(x + 210, y + 34),  Size(126, 26)));
    auto add    = S(new uiButton(f, "Add to dictionary", Point(x + 210, y + 68),  Size(126, 26)));
    auto stop   = S(new uiButton(f, "Stop",              Point(x + 210, y + 106), Size(126, 26)));
    change->onClick = [f]() { f->exitModal(1); };
    ignore->onClick = [f]() { f->exitModal(2); };
    add->onClick    = [f]() { f->exitModal(3); };
    stop->onClick   = [f]() { f->exitModal(0); };
    list->onDblClick = [f]() { f->exitModal(1); };
    int r = gApp->showModalWindow(f);
    int i = list->firstSelectedItem();
    replacement = (i >= 0 && i < (int)sug.size()) ? sug[i] : "";
    gApp->destroyWindow(f);
    if (r == 1 && replacement.empty()) r = 2;
    return r;
  }

  void spelling() {
    RPos start = rt->cur, at = start;
    bool wrapped = false;
    int fixed = 0;
    for (;;) {
      RPos a, b;
      bool found = findNext(at, start, wrapped, a, b);
      if (!found) {
        if (!wrapped && start != RPos(0, 0)) { wrapped = true; at = RPos(0, 0); continue; }
        break;
      }
      rt->hlA = a; rt->hlB = b;
      rt->selectRange(a, a);
      std::string word = rt->doc.plainRange(a, b), rep;
      int r = spellAsk(word, rep);
      if (r == 0) break;
      if (r == 1) {
        rt->selectRange(a, b);
        rt->replaceSel(rep);
        at = RPos(a.p, a.o + rep.size());
        if (wrapped) start = rt->doc.clamp(start);
        ++fixed;
      } else {
        if (r == 2) spellIgnore(word);
        if (r == 3) spellAddWord(word);
        at = b;
      }
    }
    rt->hlA = rt->hlB = RPos();
    rt->repaint();
    char b[80];
    snprintf(b, sizeof(b), fixed ? "Spell check done. %d word%s fixed." : "Spell check done.", fixed, fixed == 1 ? "" : "s");
    gApp->messageBox("Spelling", b, "OK", nullptr, nullptr, uiMessageBoxIcon::Info);
    focusText();
  }

  void setPath(const std::string & p) {
    path = p;
    setTitle(("Neat Lite - " + docTitle()).c_str());
    repaint();
  }

  static bool isRtf(const std::string & p) { return strcasecmp(fileExt(p.c_str()), "rtf") == 0; }

  void loadFile(const char * p) {
    const char * ext = fileExt(p);
    if (!strcasecmp(ext, "docx") || !strcasecmp(ext, "doc")) {      // Word: bring in the text
      std::string text, err;
      bool ok = !strcasecmp(ext, "docx") ? office::readDocx(p, text, err) : office::readDoc(p, text, err);
      if (!ok) { gApp->messageBox("Neat", ("Couldn't open that Word file: " + err).c_str(), "OK", nullptr, nullptr, uiMessageBoxIcon::Error); return; }
      { StrSource in(text); rt->load(in); }
      std::string asRtf = std::string(p).substr(0, std::string(p).rfind('.')) + ".rtf";
      if (fileSize(asRtf.c_str()) >= 0) asRtf = std::string(p).substr(0, std::string(p).rfind('.')) + " (from Word).rtf";
      setPath(asRtf);                                    // saving makes an .rtf next to it; the Word file is left alone
      dirty = true;
      setSavedLight(saved, false);
      focusText();
      gApp->messageBox("Neat", "Opened the text of the Word file (formatting isn't kept). Save writes it as .rtf next to the original.", "OK", nullptr, nullptr, uiMessageBoxIcon::Info);
      return;
    }
    // Read straight from the file in small pieces: only the document itself takes RAM.
    long sz = fileSize(p);
    if (sz > 200 * 1024 || (sz > 0 && (size_t)sz * 2 + 24000 > ramBiggest())) {
      gApp->messageBox("Neat", "That file is too big for the free memory.", "OK", nullptr, nullptr, uiMessageBoxIcon::Error);
      return;
    }
    FILE * f = fopen(p, "rb");
    if (!f) { gApp->messageBox("Neat", "Could not open that file.", "OK", nullptr, nullptr, uiMessageBoxIcon::Error); return; }
    { FileSource in(f); rt->load(in); }
    fclose(f);
    setPath(p);
    dirty = false;
    setSavedLight(saved, true);
    focusText();
  }

  bool askSave() {    // true = go on
    if (!dirty) return true;
    auto r = gApp->messageBox("Neat", "Save your changes first?", "Save", "Don't save", "Cancel", uiMessageBoxIcon::Question);
    if (r == uiMessageBoxResult::Button1) return save();
    return r == uiMessageBoxResult::Button2;
  }

  void newDoc() {
    if (!askSave()) return;
    rt->setPlain("");
    setPath("");
    dirty = false;
    setSavedLight(saved, true);
    focusText();
  }

  void openDoc() {
    if (!askSave()) return;
    std::string p = askFile("Open document", "Open", "", path.empty() ? documentsDir() : dirOf(path));
    if (!p.empty()) loadFile(p.c_str());
  }

  bool save() {
    if (path.empty()) return saveAs();
    if (!isRtf(path) && rt->doc.hasFormatting(rt->normal)) {
      auto r = gApp->messageBox("Neat", "A .txt file can't keep fonts and sizes.", "Save as .rtf", "Plain text", "Cancel", uiMessageBoxIcon::Question);
      if (r == uiMessageBoxResult::Button3 || r == uiMessageBoxResult::Cancel) return false;
      if (r == uiMessageBoxResult::Button1) {
        std::string p = path;
        size_t dot = p.rfind('.');
        if (dot != std::string::npos && dot > p.rfind('/')) p.erase(dot);
        setPath(p + ".rtf");
      }
    }
    bool rtf = isRtf(path);
    if (!writeFileWith(path.c_str(), [&](RSink & o) { if (rtf) rt->doc.writeRtf(o); else rt->doc.writePlain(o); })) {
      gApp->messageBox("Neat", "Could not save the document.", "OK", nullptr, nullptr, uiMessageBoxIcon::Error);
      return false;
    }
    dirty = false;
    setSavedLight(saved, true);
    return true;
  }

  bool saveAs() {
    std::string p = askFile("Save document", "Save", path.empty() ? "note.rtf" : baseName(path).c_str(), path.empty() ? documentsDir() : dirOf(path));
    if (p.empty()) return false;
    if (!strlen(fileExt(p.c_str()))) p += ".rtf";
    setPath(p);
    return save();
  }

  bool canClose() override { return askSave(); }
};
AppFrame * NeatApp::inst = nullptr;

void openNeat(const char * path)
{
  if (!NeatApp::inst) new NeatApp();
  auto n = (NeatApp*)NeatApp::inst;
  n->open();
  if (path) { if (n->askSave()) n->loadFile(path); }
  else gApp->setFocusedWindow(n->rt);
}

// ====================================================================== a small right-click menu

class PopMenu : public uiFrame {
public:
  std::function<void(int)> onPick;
  int picked = -1;
  bool closing = false;

  PopMenu(int sx, int sy, const std::vector<std::string> & items, std::function<void(int)> pick)
    : uiFrame(gApp->rootWindow(), "", Point(sx, sy), Size(60, 60), false), onPick(pick) {
    applyStyle(this);
    frameProps().hasMaximizeButton = false;
    frameProps().hasMinimizeButton = false;
    frameProps().hasCloseButton = false;
    frameProps().resizeable = false;
    frameProps().moveable = false;
    Point o = clientOrigin(this);
    int w = 180, y = o.Y + 3;
    for (int i = 0; i < (int)items.size(); ++i) {
      auto b = new uiButton(this, items[i].c_str(), Point(o.X + 3, y), Size(w, 22));
      applyStyle(b);
      b->onClick = [this, i]() { choose(i); };
      y += 24;
    }
    int W = w + 6 + o.X * 2, H = y + 3;
    sx = imin(sx, SCREEN_W - W); sy = imin(sy, SCREEN_H - 22 - H);
    gApp->reshapeWindow(this, Rect(sx, sy, sx + W - 1, sy + H - 1));
    gApp->showWindow(this, true);
    gApp->setActiveWindow(this);
  }
  void choose(int i) {
    if (closing) return;
    closing = true; picked = i;
    uiEvent e(this, UIEVT_CLOSE);
    gApp->postEvent(&e);
  }
  void processEvent(uiEvent * e) override {
    if (e->id == UIEVT_DEACTIVATE && !closing) {            // clicked somewhere else: just go away
      closing = true;
      uiEvent c(this, UIEVT_CLOSE);
      gApp->postEvent(&c);
    }
    if (e->id == UIEVT_CLOSE) {
      auto f = onPick; int i = picked;
      gApp->destroyWindow(this);
      if (f && i >= 0) f(i);                    // after the menu is gone (it may open a message box)
      return;
    }
    uiFrame::processEvent(e);
  }
};

// ====================================================================== Tidy Lite (spreadsheet)

class SheetApp : public AppFrame {
public:
  static AppFrame * inst;
  Sheet       sheet;
  SheetGrid * grid;
  uiLabel *   cellLbl;
  uiLabel *   saved;
  uiLabel *   nameLbl;
  std::string path;
  bool        dirty = false;

  SheetApp() : AppFrame("Tidy Lite", Point(4, 6), Size(632, 450), &inst) {
    button("New",     cx,       cy, 44)->onClick = [this]() { newDoc(); };
    button("Open",    cx + 48,  cy, 46)->onClick = [this]() { openDoc(); };
    nameLbl = label("Untitled", cx + 102, cy + 3, 220, 18);
    button("Save",    cx + 326, cy, 44)->onClick = [this]() { save(); };       // kept apart from New/Open
    button("Save as", cx + 374, cy, 60)->onClick = [this]() { saveAs(); };
    button("Print",   cx + 438, cy, 46)->onClick = [this]() { print(); };
    saved = makeSavedLight(this, cx + 542, cy + 2);
    int y2 = cy + 28;
    button("Left",     cx,       y2, 40)->onClick = [this]() { setAlign(1); };
    button("Center",   cx + 44,  y2, 54)->onClick = [this]() { setAlign(2); };
    button("Right",    cx + 102, y2, 44)->onClick = [this]() { setAlign(3); };
    button("Auto sum", cx + 152, y2, 70)->onClick = [this]() { autoSum(); };
    button("Check box", cx + 228, y2, 76)->onClick = [this]() { grid->toggleChecks(); gApp->setFocusedWindow(grid); };
    bandBtn = button("", cx + 310, y2, 100);
    bandBtn->onClick = [this]() { gSet.tidyBands = !gSet.tidyBands; settingsSave(); applyView(); };
    freezeBtn = button("", cx + 416, y2, 126);
    freezeBtn->onClick = [this]() { gSet.tidyFreeze = !gSet.tidyFreeze; settingsSave(); applyView(); };
    cellLbl = label("A1:", cx, cy + 56, 612, 18);
    cellLbl->labelStyle().backgroundColor = T.face;
    grid = new SheetGrid(this, Point(cx, cy + 78), Size(614, 312), &sheet);
    label("Click a letter or number to pick a column or row; drag its edge to resize. Right-click to insert or delete.",
          cx, cy + 394, 612, 16)->labelStyle().textFont = &FONT_std_12;
    applyView();
    grid->onSelect = [this]() { updateCell(); };
    grid->onRightClick = [this](int sx, int sy) { rightMenu(sx, sy); };
    grid->onModified = [this]() { if (!dirty) { dirty = true; setSavedLight(saved, false); } };
    grid->onKey = [this](uiKeyEventInfo const & k) {
      if (!k.CTRL) return false;
      if (k.VK == VK_s || k.VK == VK_S) { grid->commit(); save(); return true; }
      if (k.VK == VK_o || k.VK == VK_O) { openDoc(); return true; }
      if (k.VK == VK_p || k.VK == VK_P) { grid->commit(); print(); return true; }
      return false;
    };
    updateCell();
  }

  void print() {
    grid->commit();
    int maxR = -1, maxC = -1;
    for (auto & kv : sheet.cells) { maxR = imax(maxR, kv.first / Sheet::COLS); maxC = imax(maxC, kv.first % Sheet::COLS); }
    PrintDoc d;
    d.title = path.empty() ? std::string("Untitled sheet") : baseName(path);
    if (maxR < 0) { d.lines.push_back("(empty sheet)"); printDialog(d); return; }
    // column widths from the shown values
    std::vector<int> w(maxC + 1, 3);
    for (int r = 0; r <= maxR; ++r)
      for (int c = 0; c <= maxC; ++c) { bool n; w[c] = imax(w[c], imin(16, (int)sheet.display(r, c, n).size())); }
    std::string head = "    ";
    for (int c = 0; c <= maxC; ++c) { std::string h(1, 'A' + c); head += " " + h + std::string(w[c] - 1, ' '); }
    d.lines.push_back(head.substr(0, 80));
    d.lines.push_back(std::string(imin(80, (int)head.size()), '-'));
    for (int r = 0; r <= maxR; ++r) {
      char rn[8];
      snprintf(rn, sizeof(rn), "%3d ", r + 1);
      std::string line = rn;
      for (int c = 0; c <= maxC; ++c) {
        bool isNum;
        std::string v = sheet.display(r, c, isNum).substr(0, w[c]);
        std::string pad(w[c] - v.size(), ' ');
        line += " " + (isNum ? pad + v : v + pad);
      }
      while (!line.empty() && line.back() == ' ') line.pop_back();
      d.lines.push_back(line.substr(0, 80));
    }
    if ((int)head.size() > 80) d.lines.push_back("(columns past the page edge were left off)");
    printDialog(d);
  }

  uiButton * bandBtn;
  uiButton * freezeBtn;

  void applyView() {
    grid->bands = gSet.tidyBands;
    grid->freezeTop = gSet.tidyFreeze;
    bandBtn->setText(gSet.tidyBands ? "Shading: on" : "Shading: off");
    freezeBtn->setText(gSet.tidyFreeze ? "Freeze row 1: on" : "Freeze row 1: off");
    bandBtn->repaint(); freezeBtn->repaint();
    grid->repaint();
    gApp->setFocusedWindow(grid);
  }

  void markDirty() { if (!dirty) { dirty = true; setSavedLight(saved, false); } }

  // picked cells only (a whole row / column stops at the filled part of the sheet)
  void pickedBounds(int & R1, int & R2, int & C1, int & C2) {
    int lastR = 0, lastC = 0;
    for (auto & kv : sheet.cells) { lastR = imax(lastR, kv.first / Sheet::COLS); lastC = imax(lastC, kv.first % Sheet::COLS); }
    R1 = grid->r1(); R2 = grid->r2(); C1 = grid->c1(); C2 = grid->c2();
    if (grid->allRows()) R2 = imax(R1, lastR);
    if (grid->allCols()) C2 = imax(C1, lastC);
  }

  void setAlign(int a) {
    grid->commit();
    int R1, R2, C1, C2;
    pickedBounds(R1, R2, C1, C2);
    if (grid->allRows()) {                              // whole columns: one setting per column (new rows get it too)
      for (int c = grid->c1(); c <= grid->c2(); ++c) {
        sheet.colAlign[c] = a;
        for (auto it = sheet.align.begin(); it != sheet.align.end(); ) { if (it->first % Sheet::COLS == c) it = sheet.align.erase(it); else ++it; }
      }
    } else {
      if (grid->allCols()) C2 = Sheet::COLS - 1;
      for (int r = R1; r <= R2; ++r)
        for (int c = C1; c <= C2; ++c) sheet.align[Sheet::key(r, c)] = a;
    }
    markDirty();
    grid->repaint();
    gApp->setFocusedWindow(grid);
  }

  // Auto sum: a picked range gets totals under each column (or right of a single row);
  // one cell gets the sum of the numbers right above it (or to its left)
  void autoSum() {
    grid->commit();
    auto isNum = [this](int r, int c) { bool n = false; std::string v = sheet.display(r, c, n); return n && !v.empty(); };
    int R1, R2, C1, C2;
    pickedBounds(R1, R2, C1, C2);
    char f[40];
    int putR = -1, putC = -1;
    if (!grid->isRange()) {
      int r = grid->selR, c = grid->selC, top = r, left = c;
      while (top > 0 && isNum(top - 1, c)) --top;
      while (left > 0 && isNum(r, left - 1)) --left;
      if (top < r) snprintf(f, sizeof(f), "=SUM(%s:%s)", Sheet::cellName(top, c).c_str(), Sheet::cellName(r - 1, c).c_str());
      else if (left < c) snprintf(f, sizeof(f), "=SUM(%s:%s)", Sheet::cellName(r, left).c_str(), Sheet::cellName(r, c - 1).c_str());
      else { cellLbl->setText("Auto sum: no numbers above or to the left of this cell."); cellLbl->repaint(); return; }
      sheet.set(r, c, f);
      putR = r; putC = c;
    } else if (R2 > R1) {                                  // totals under each column
      if (R2 + 1 >= Sheet::ROWS) return;
      for (int c = C1; c <= C2; ++c) {
        snprintf(f, sizeof(f), "=SUM(%s:%s)", Sheet::cellName(R1, c).c_str(), Sheet::cellName(R2, c).c_str());
        sheet.set(R2 + 1, c, f);
      }
      putR = R2 + 1; putC = C1;
    } else {                                               // one row: total on the right
      if (C2 + 1 >= Sheet::COLS) return;
      snprintf(f, sizeof(f), "=SUM(%s:%s)", Sheet::cellName(R1, C1).c_str(), Sheet::cellName(R1, C2).c_str());
      sheet.set(R1, C2 + 1, f);
      putR = R1; putC = C2 + 1;
    }
    grid->selR = putR; grid->selC = putC; grid->collapse();
    markDirty();
    grid->repaint();
    updateCell();
    gApp->setFocusedWindow(grid);
  }

  // right-click: insert / delete the picked rows or columns
  void rightMenu(int sx, int sy) {
    bool cols = grid->allRows() && !grid->allCols(), rows = grid->allCols() && !grid->allRows();
    int nr = rows ? grid->r2() - grid->r1() + 1 : 1, nc = cols ? grid->c2() - grid->c1() + 1 : 1;
    int r0 = rows ? grid->r1() : grid->selR, c0 = cols ? grid->c1() : grid->selC;
    char a[40], b[40], c[40], d[40];
    snprintf(a, sizeof(a), nr > 1 ? "Insert %d rows above" : "Insert row above", nr);
    snprintf(b, sizeof(b), nr > 1 ? "Delete %d rows" : "Delete row", nr);
    snprintf(c, sizeof(c), nc > 1 ? "Insert %d columns left" : "Insert column left", nc);
    snprintf(d, sizeof(d), nc > 1 ? "Delete %d columns" : "Delete column", nc);
    std::vector<std::string> items;
    std::vector<int> ids;
    if (!cols) { items.push_back(a); ids.push_back(0); items.push_back(b); ids.push_back(1); }
    if (!rows) { items.push_back(c); ids.push_back(2); items.push_back(d); ids.push_back(3); }
    items.push_back("Clear");     ids.push_back(4);
    items.push_back("Check box"); ids.push_back(5);
    new PopMenu(sx, sy, items, [this, ids, nr, nc, r0, c0](int i) { doMenu(ids[i], nr, nc, r0, c0); });
  }

  void doMenu(int id, int nr, int nc, int r0, int c0) {
    if (id == 4) {                                   // clear the picked cells
      bool any = false;
      for (int r = grid->r1(); r <= grid->r2(); ++r)
        for (int c = grid->c1(); c <= grid->c2(); ++c)
          if (!sheet.raw(r, c).empty()) { sheet.set(r, c, ""); any = true; }
      if (any && !dirty) { dirty = true; setSavedLight(saved, false); }
      grid->repaint(); updateCell(); gApp->setFocusedWindow(grid);
      return;
    }
    if (id == 5) { grid->toggleChecks(); gApp->setFocusedWindow(grid); return; }
    bool rows = id < 2, ins = id == 0 || id == 2;
    int n = rows ? nr : nc, at = rows ? r0 : c0;
    if (ins && sheet.wouldDrop(rows, n) &&
        gApp->messageBox("Tidy", rows ? "The bottom rows have data that would be pushed off the sheet. Insert anyway?"
                                      : "The last columns have data that would be pushed off the sheet. Insert anyway?",
                         "Insert", "Cancel", nullptr, uiMessageBoxIcon::Warning) != uiMessageBoxResult::Button1) return;
    sheet.shift(rows, at, ins ? n : -n);
    if (ins) { if (rows) grid->selectRows(at, at + n - 1); else grid->selectCols(at, at + n - 1); }
    else { if (rows) grid->selR = at; else grid->selC = at; grid->collapse(); }
    if (!dirty) { dirty = true; setSavedLight(saved, false); }
    grid->repaint();
    updateCell();
    gApp->setFocusedWindow(grid);
  }

  void updateCell() {
    if (grid->isRange() && !grid->editing) {                 // a range: name it, with its total and how many are filled
      double sum = 0; int filled = 0, ticks = 0, boxes = 0;
      for (int r = grid->r1(); r <= grid->r2(); ++r)
        for (int c = grid->c1(); c <= grid->c2(); ++c) {
          const std::string & v = sheet.raw(r, c);
          if (v.empty()) continue;
          ++filled;
          int st = Sheet::checkState(v);
          if (st >= 0) { ++boxes; ticks += st; continue; }
          bool err = false; sum += sheet.value(r, c, err);
        }
      char b[120];
      std::string nm = Sheet::cellName(grid->r1(), grid->c1()) + ":" + Sheet::cellName(grid->r2(), grid->c2());
      if (boxes) snprintf(b, sizeof(b), "%s   %d of %d ticked", nm.c_str(), ticks, boxes);
      else snprintf(b, sizeof(b), "%s   Sum %s   Count %d", nm.c_str(), fmtNum(sum).c_str(), filled);
      cellLbl->setText(b);
      cellLbl->repaint();
      return;
    }
    std::string s = Sheet::cellName(grid->selR, grid->selC) + ":  " + (grid->editing ? grid->edit + "_" : sheet.raw(grid->selR, grid->selC));
    cellLbl->setText(s.c_str());
    cellLbl->repaint();
  }

  // column widths and row heights live beside the sheet (a .csv has no room for them)
  static std::string sizesFile(const std::string & p) { return dataPath(("tidy-" + baseName(p) + ".sizes").c_str()); }
  void saveSizes() {
    if (path.empty()) return;
    std::string f = sizesFile(path);
    if (sheet.sizesDefault()) { remove(f.c_str()); return; }
    writeFileWith(f.c_str(), [&](RSink & o) {
      char b[8];
      o.put("w"); for (int c = 0; c < Sheet::COLS; ++c) { snprintf(b, sizeof(b), " %d", sheet.colW[c]); o.put(b); }
      o.put("\nh"); for (int r = 0; r < Sheet::ROWS; ++r) { snprintf(b, sizeof(b), " %d", sheet.rowH[r]); o.put(b); }
      o.put("\nc"); for (int c = 0; c < Sheet::COLS; ++c) { snprintf(b, sizeof(b), " %d", sheet.colAlign[c]); o.put(b); }
      o.put("\na");
      for (auto & kv : sheet.align) { char t[24]; snprintf(t, sizeof(t), " %d %d", kv.first, kv.second); o.put(t); }
      o.put("\n");
    });
  }
  void loadSizes() {
    sheet.resetSizes();
    std::string t;
    if (path.empty() || !readFileStr(sizesFile(path).c_str(), t, 32 * 1024)) return;
    const char * p = t.c_str();
    while (*p) {
      char kind = *p++;
      int i = 0;
      while (*p && *p != '\n') {
        char * e; long v = strtol(p, &e, 10);
        if (e == p) { ++p; continue; }
        p = e;
        if (kind == 'w' && i < Sheet::COLS && v >= 16 && v <= 250) sheet.colW[i] = v;
        if (kind == 'h' && i < Sheet::ROWS && v >= 12 && v <= 64) sheet.rowH[i] = v;
        if (kind == 'c' && i < Sheet::COLS && v >= 0 && v <= 3) sheet.colAlign[i] = v;
        if (kind == 'a') {                              // pairs: cell key, alignment
          static long k;
          if (i % 2 == 0) k = v;
          else if (k >= 0 && k < Sheet::ROWS * Sheet::COLS && v >= 1 && v <= 3) sheet.align[(int)k] = (uint8_t)v;
        }
        ++i;
      }
      if (*p) ++p;
    }
    sheet.sizesChanged = false;
  }

  void setPath(const std::string & p) {
    path = p;
    nameLbl->setText(p.empty() ? "Untitled" : baseName(p).c_str());
    nameLbl->repaint();
  }

  bool askSave() {
    grid->commit();
    if (!dirty) return true;
    auto r = gApp->messageBox("Tidy", "Save your changes first?", "Save", "Don't save", "Cancel", uiMessageBoxIcon::Question);
    if (r == uiMessageBoxResult::Button1) return save();
    return r == uiMessageBoxResult::Button2;
  }

  void loadFile(const char * p) {
    long sz = fileSize(p);
    if (sz > 128 * 1024 || (sz > 0 && (size_t)sz * 3 + 24000 > ramBiggest())) {
      gApp->messageBox("Tidy", "That file is too big for the free memory.", "OK", nullptr, nullptr, uiMessageBoxIcon::Error);
      return;
    }
    if (!strcasecmp(fileExt(p), "xlsx")) {                 // Excel: the first worksheet, as values
      std::string err;
      sheet.cells.clear();
      bool ok = office::readXlsx(p, [&](int r, int c, const std::string & v) { if (r < Sheet::ROWS && c < Sheet::COLS) sheet.set(r, c, v); }, err);
      if (!ok) { gApp->messageBox("Tidy", ("Couldn't open that Excel file: " + err).c_str(), "OK", nullptr, nullptr, uiMessageBoxIcon::Error); return; }
    } else {
      FILE * f = fopen(p, "rb");
      if (!f) { gApp->messageBox("Tidy", "Could not open that file.", "OK", nullptr, nullptr, uiMessageBoxIcon::Error); return; }
      { FileSource in(f); sheet.readCSV(in); }
      fclose(f);
    }
    path = p;
    loadSizes();
    grid->selR = grid->selC = grid->topR = grid->leftC = 0; grid->collapse();
    grid->repaint();
    setPath(p);
    dirty = false;
    setSavedLight(saved, true);
    updateCell();
    gApp->setFocusedWindow(grid);
  }

  void newDoc() {
    if (!askSave()) return;
    sheet.cells.clear();
    sheet.resetSizes();
    grid->selR = grid->selC = grid->topR = grid->leftC = 0; grid->collapse();
    grid->repaint();
    setPath("");
    dirty = false;
    setSavedLight(saved, true);
    updateCell();
  }

  void openDoc() {
    if (!askSave()) return;
    std::string p = askFile("Open sheet (.csv or .xlsx)", "Open", "", path.empty() ? documentsDir() : dirOf(path));
    if (!p.empty()) loadFile(p.c_str());
  }

  bool save() {
    grid->commit();
    if (path.empty()) return saveAs();
    bool ok;
    if (!strcasecmp(fileExt(path.c_str()), "xlsx")) {      // Excel: the values (formulas are saved as their results)
      int maxR = 0, maxC = 0;
      for (auto & kv : sheet.cells) { maxR = imax(maxR, kv.first / Sheet::COLS + 1); maxC = imax(maxC, kv.first % Sheet::COLS + 1); }
      std::vector<int> widths(imax(1, maxC));
      for (int c = 0; c < maxC; ++c) widths[c] = imax(8, sheet.colW[c] / 7);
      ok = xlsx::write(path.c_str(), "Sheet1", imax(1, maxR), imax(1, maxC), widths.data(), [&](int r, int c, bool & num) {
        bool n = false; std::string v = sheet.display(r, c, n); num = n && !v.empty() && v != "#ERR"; return v; });
    } else ok = writeFileWith(path.c_str(), [&](RSink & o) { sheet.writeCSV(o); });
    if (!ok) {
      gApp->messageBox("Tidy", "Could not save. Is the SD card in?", "OK", nullptr, nullptr, uiMessageBoxIcon::Error);
      return false;
    }
    saveSizes();
    dirty = false;
    setSavedLight(saved, true);
    return true;
  }

  bool saveAs() {
    std::string p = askFile("Save sheet", "Save", path.empty() ? "sheet.csv" : baseName(path).c_str(), path.empty() ? documentsDir() : dirOf(path));
    if (p.empty()) return false;
    if (strcasecmp(fileExt(p.c_str()), "csv") && strcasecmp(fileExt(p.c_str()), "xlsx")) p += ".csv";
    setPath(p);
    return save();
  }

  bool canClose() override { return askSave(); }
};
AppFrame * SheetApp::inst = nullptr;

void openTidy(const char * path)
{
  if (!SheetApp::inst) new SheetApp();
  auto t = (SheetApp*)SheetApp::inst;
  t->open();
  if (path) { if (t->askSave()) t->loadFile(path); }
  else gApp->setFocusedWindow(t->grid);
}

// ====================================================================== Ready Lite (to-do list)

class ReadyApp : public AppFrame {
public:
  static AppFrame * inst;
  uiTextEdit * newTask;
  uiListBox *  list;
  uiLabel *    progress;
  uiLabel *    saved;
  std::vector<std::pair<bool, std::string>> items;

  ReadyApp() : AppFrame("Ready Lite - To do", nextPos(420, 380), Size(420, 380), &inst) {
    newTask = edit("", cx, cy, 300);
    button("Add", cx + 306, cy, 96)->onClick = [this]() { add(); };
    newTask->onKeyType = [this](uiKeyEventInfo const & k) { if (k.VK == VK_RETURN || k.VK == VK_KP_ENTER) add(); };
    list = S(new uiListBox(this, Point(cx, cy + 30), Size(402, 240)));
    list->items().takeStrings();
    list->listBoxStyle().itemHeight = 18;
    list->onDblClick = [this]() { toggle(); };
    button("Done / undo", cx,       cy + 278, 110)->onClick = [this]() { toggle(); };
    button("Delete",      cx + 116, cy + 278, 80)->onClick  = [this]() { del(); };
    button("Clear done",  cx + 202, cy + 278, 100)->onClick = [this]() { clearDone(); };
    button("Print",       cx + 308, cy + 278, 94)->onClick  = [this]() {
      PrintDoc d;
      d.title = "To do";
      for (auto & it : items) d.lines.push_back(std::string(it.first ? "[x] " : "[ ] ") + it.second);
      if (items.empty()) d.lines.push_back("(nothing on the list)");
      printDialog(d);
    };
    progress = label("", cx, cy + 310, 320, 18);
    saved = makeSavedLight(this, cx + 332, cy + 310);
    load();
    refresh();
    gApp->setFocusedWindow(newTask);
  }

  void load() {
    std::string s;
    items.clear();
    if (!readFileStr(dataPath("ready.txt").c_str(), s)) return;
    size_t st = 0;
    for (size_t i = 0; i <= s.size(); ++i)
      if (i == s.size() || s[i] == '\n') {
        std::string l = s.substr(st, i - st);
        st = i + 1;
        if (l.size() >= 2 && l[1] == '|') items.push_back({ l[0] == '1', l.substr(2) });
      }
  }

  void save() {
    std::string s;
    for (auto & it : items) s += std::string(it.first ? "1|" : "0|") + it.second + "\n";
    setSavedLight(saved, writeFileStr(dataPath("ready.txt").c_str(), s));
  }

  void refresh(int sel = -1) {
    list->items().clear();
    int done = 0;
    for (auto & it : items) {
      std::string l = std::string(it.first ? "[x] " : "[ ] ") + it.second;
      list->items().append(l.c_str());
      if (it.first) ++done;
    }
    if (sel >= 0 && sel < (int)items.size()) list->selectItem(sel);
    list->repaint();
    char b[80];
    if (items.empty()) snprintf(b, sizeof(b), "Nothing to do yet - add your first task!");
    else if (done == (int)items.size()) snprintf(b, sizeof(b), "All %d done. Nice work!", done);
    else snprintf(b, sizeof(b), "%d of %d done", done, (int)items.size());
    progress->setText(b);
    progress->repaint();
  }

  void add() {
    std::string t = newTask->text();
    if (t.empty()) return;
    items.push_back({ false, t });
    newTask->setText("");
    newTask->repaint();
    save();
    refresh(items.size() - 1);
  }

  void toggle() {
    int i = list->firstSelectedItem();
    if (i < 0 || i >= (int)items.size()) return;
    items[i].first = !items[i].first;
    save();
    refresh(i);
  }

  void del() {
    int i = list->firstSelectedItem();
    if (i < 0 || i >= (int)items.size()) return;
    items.erase(items.begin() + i);
    save();
    refresh(imin(i, (int)items.size() - 1));
  }

  void clearDone() {
    items.erase(std::remove_if(items.begin(), items.end(), [](const std::pair<bool, std::string> & p) { return p.first; }), items.end());
    save();
    refresh();
  }
};
AppFrame * ReadyApp::inst = nullptr;

void openReady()
{
  if (!ReadyApp::inst) new ReadyApp();
  ReadyApp::inst->open();
}

// ====================================================================== Steady Lite (bills)

struct Bill { std::string name; double amount; int day; bool paid; };

class SteadyApp : public AppFrame {
public:
  static AppFrame * inst;
  uiTextEdit * nameEd, * amtEd, * dayEd;
  uiListBox *  list;
  uiLabel *    summary, * cheer, * saved;
  std::vector<Bill> bills;

  SteadyApp() : AppFrame("Steady Lite - Bills", nextPos(540, 410), Size(540, 410), &inst) {
    label("Bill", cx, cy + 3, 30, 18);
    nameEd = edit("", cx + 30, cy, 190);
    label("$", cx + 228, cy + 3, 12, 18);
    amtEd = edit("", cx + 240, cy, 80);
    label("Due day", cx + 328, cy + 3, 56, 18);
    dayEd = edit("", cx + 386, cy, 36);
    button("Add", cx + 428, cy, 92)->onClick = [this]() { add(); };
    dayEd->onKeyType = [this](uiKeyEventInfo const & k) { if (k.VK == VK_RETURN || k.VK == VK_KP_ENTER) add(); };
    list = S(new uiListBox(this, Point(cx, cy + 30), Size(520, 230)));
    list->items().takeStrings();
    list->listBoxStyle().itemHeight = 18;
    list->listBoxStyle().textFont = &FONT_8x14;
    list->onDblClick = [this]() { togglePaid(); };
    button("Paid / not paid", cx,       cy + 268, 130)->onClick = [this]() { togglePaid(); };
    button("Delete",          cx + 136, cy + 268, 80)->onClick  = [this]() { del(); };
    button("New month",       cx + 222, cy + 268, 100)->onClick = [this]() { newMonth(); };
    button("Print",           cx + 328, cy + 268, 70)->onClick  = [this]() {
      PrintDoc d;
      d.title = "Bills";
      for (int i = 0; i < list->items().count(); ++i) d.lines.push_back(list->items().get(i));
      d.lines.push_back("");
      d.lines.push_back(summary->text());
      d.lines.push_back(cheer->text());
      printDialog(d);
    };
    saved = makeSavedLight(this, cx + 450, cy + 270);
    summary = label("", cx, cy + 300, 520, 18);
    cheer   = label("", cx, cy + 322, 520, 18);
    cheer->labelStyle().textColor = T.accent;
    load();
    refresh();
    gApp->setFocusedWindow(nameEd);
  }

  void load() {
    std::string s;
    bills.clear();
    if (!readFileStr(dataPath("steady.csv").c_str(), s)) return;
    Sheet tmp;
    tmp.fromCSV(s);
    for (int r = 0; r < Sheet::ROWS; ++r) {
      const std::string & n = tmp.raw(r, 0);
      if (n.empty()) continue;
      bills.push_back({ n, atof(tmp.raw(r, 1).c_str()), atoi(tmp.raw(r, 2).c_str()), tmp.raw(r, 3) == "1" });
    }
  }

  void save() {
    Sheet tmp;
    for (size_t i = 0; i < bills.size() && i < (size_t)Sheet::ROWS; ++i) {
      char b[32];
      tmp.set(i, 0, bills[i].name);
      snprintf(b, sizeof(b), "%.2f", bills[i].amount); tmp.set(i, 1, b);
      tmp.set(i, 2, std::to_string(bills[i].day));
      tmp.set(i, 3, bills[i].paid ? "1" : "0");
    }
    setSavedLight(saved, writeFileWith(dataPath("steady.csv").c_str(), [&](RSink & o) { tmp.writeCSV(o); }));
  }

  static const char * suffix(int d) {
    if (d >= 11 && d <= 13) return "th";
    switch (d % 10) { case 1: return "st"; case 2: return "nd"; case 3: return "rd"; default: return "th"; }
  }

  void refresh(int sel = -1) {
    std::stable_sort(bills.begin(), bills.end(), [](const Bill & a, const Bill & b) { return a.day < b.day; });
    list->items().clear();
    double total = 0, paid = 0;
    int npaid = 0;
    for (auto & b : bills) {
      char line[96];
      char nm[25];
      strlcpy(nm, b.name.c_str(), sizeof(nm));
      snprintf(line, sizeof(line), "%-5s %-24s %10s   due %2d%s", b.paid ? "PAID" : "", nm, fmtMoney(b.amount).c_str(), b.day, suffix(b.day));
      list->items().append(line);
      total += b.amount;
      if (b.paid) { paid += b.amount; ++npaid; }
    }
    if (sel >= 0 && sel < (int)bills.size()) list->selectItem(sel);
    list->repaint();
    std::string s = "This month: " + fmtMoney(total) + " total   " + fmtMoney(paid) + " paid   " + fmtMoney(total - paid) + " left";
    summary->setText(s.c_str());
    summary->repaint();
    char c[100];
    if (bills.empty()) snprintf(c, sizeof(c), "Add your bills above. A plan is the first step - you've got this!");
    else if (npaid == 0) snprintf(c, sizeof(c), "%d bills on the plan. Pay the first one and watch this fill up.", (int)bills.size());
    else if (npaid < (int)bills.size()) snprintf(c, sizeof(c), "%d of %d paid - keep going, you're making real progress!", npaid, (int)bills.size());
    else snprintf(c, sizeof(c), "Every bill is paid this month. Great job!");
    cheer->setText(c);
    cheer->repaint();
  }

  void add() {
    std::string n = nameEd->text();
    if (n.empty()) { gApp->setFocusedWindow(nameEd); return; }
    double a = atof(amtEd->text());
    int d = atoi(dayEd->text());
    if (d < 1 || d > 31) d = 1;
    bills.push_back({ n, a, d, false });
    nameEd->setText(""); amtEd->setText(""); dayEd->setText("");
    nameEd->repaint(); amtEd->repaint(); dayEd->repaint();
    save();
    refresh();
    gApp->setFocusedWindow(nameEd);
  }

  void togglePaid() {
    int i = list->firstSelectedItem();
    if (i < 0 || i >= (int)bills.size()) return;
    bills[i].paid = !bills[i].paid;
    save();
    refresh(i);
  }

  void del() {
    int i = list->firstSelectedItem();
    if (i < 0 || i >= (int)bills.size()) return;
    if (gApp->messageBox("Steady", "Delete this bill?", "Delete", "Cancel", nullptr, uiMessageBoxIcon::Question) != uiMessageBoxResult::Button1) return;
    bills.erase(bills.begin() + i);
    save();
    refresh();
  }

  void newMonth() {
    if (gApp->messageBox("Steady", "Start a new month? All bills go back to not paid.", "Yes", "Cancel", nullptr, uiMessageBoxIcon::Question) != uiMessageBoxResult::Button1) return;
    for (auto & b : bills) b.paid = false;
    save();
    refresh();
  }
};
AppFrame * SteadyApp::inst = nullptr;

void openSteady()
{
  if (!SteadyApp::inst) new SteadyApp();
  SteadyApp::inst->open();
}

// ====================================================================== Browser

class BrowserApp : public AppFrame {
public:
  static AppFrame * inst;
  uiTextEdit * urlEd;
  uiLabel *    status;
  TextArea *   view;
  std::vector<std::string> links;
  std::vector<std::string> history;
  std::string  current;

  BrowserApp() : AppFrame("Browser", Point(4, 4), Size(632, 452), &inst) {
    button("<",    cx,      cy, 28)->onClick = [this]() { back(); };
    button("Home", cx + 32, cy, 48)->onClick = [this]() { go(gSet.home.c_str(), true); };
    urlEd = edit("", cx + 84, cy, 470);
    button("Go",   cx + 558, cy, 54)->onClick = [this]() { goTyped(); };
    urlEd->onKeyType = [this](uiKeyEventInfo const & k) { if (k.VK == VK_RETURN || k.VK == VK_KP_ENTER) goTyped(); };
    status = label("Type an address or some words to search, then press Enter.", cx, cy + 27, 612, 16);
    status->labelStyle().textFont = &FONT_std_12;
    view = new TextArea(this, Point(cx, cy + 46), Size(614, 374), false);
    view->onClickChar = [this](int r, int c) { clickAt(r, c); };
    view->onKey = [this](uiKeyEventInfo const & k) {
      if (k.VK == VK_BACKSPACE || (k.LALT && k.VK == VK_LEFT)) { back(); return true; }
      if (k.CTRL && (k.VK == VK_l || k.VK == VK_L)) { gApp->setFocusedWindow(urlEd); return true; }
      return false;
    };
    std::vector<std::string> intro = {
      "TidyOS Browser",
      "",
      "* Type a web address (example: frogfind.com) or a few words to search.",
      "* Click a [number] after a link to follow it, or type the number in the",
      "  address box and press Enter.",
      "* Backspace goes back.  Ctrl+L jumps to the address box.",
      "",
      "Pages are shown as plain text. For the best results, run the TidyOS",
      "browser helper (tidyos_proxy.py) on your Pi or The Shelf and enter its",
      "address in Settings.  Without it, secure sites open through FrogFind.",
    };
    view->setLines(std::move(intro));
    startTimer(250);
    onTimer = [this](uiTimerHandle) { poll(); };
    gApp->setFocusedWindow(urlEd);
  }

  void goTyped() {
    std::string t = urlEd->text();
    bool num = !t.empty() && t.size() < 4;
    for (char c : t) if (!isdigit((unsigned char)c)) num = false;
    if (num) { follow(atoi(t.c_str())); return; }
    go(urlFromInput(t).c_str(), true);
  }

  void go(const char * url, bool push) {
    if (!url || !*url) return;
    if (fetchState() == FETCH_BUSY) return;
    if (push && !current.empty()) {
      history.push_back(current);
      if (history.size() > 25) history.erase(history.begin());
    }
    current = url;
    urlEd->setText(url);
    urlEd->repaint();
    status->setText("Loading...");
    status->repaint();
    fetchStart(url);
  }

  void back() {
    if (history.empty()) return;
    std::string u = history.back();
    history.pop_back();
    go(u.c_str(), false);
  }

  void follow(int n) {
    if (n < 1 || n > (int)links.size()) { status->setText("No link with that number."); status->repaint(); return; }
    go(links[n - 1].c_str(), true);
  }

  void clickAt(int r, int c) {
    if (r < 0 || r >= (int)view->lines.size()) return;
    const std::string & l = view->lines[r];
    // marker under the click?
    int s = imin(c, (int)l.size() - 1);
    for (int i = s; i >= 0 && i > s - 6; --i) {
      if (l[i] == '[') {
        int e = l.find(']', i);
        if (e != (int)std::string::npos && e >= c) {
          int n = atoi(l.c_str() + i + 1);
          if (n > 0) { follow(n); return; }
        }
        break;
      }
    }
    // otherwise first marker to the right on this line
    size_t p = l.find('[', imax(0, c));
    if (p != std::string::npos && (int)p - c < 40 && isdigit((unsigned char)l[p + 1])) {
      int n = atoi(l.c_str() + p + 1);
      if (n > 0) follow(n);
    }
  }

  void poll() {
    FetchState st = fetchState();
    if (st != FETCH_DONE && st != FETCH_ERROR) return;
    std::string r = fetchTake();
    std::vector<std::string> lines;
    links.clear();
    if (st == FETCH_ERROR) {
      status->setText("Could not load the page.");
      status->repaint();
      wrapText(r, view->visCols(), lines);
      view->setLines(std::move(lines));
      return;
    }
    std::string title, finalUrl;
    size_t sep = r.find("\n---\n");
    std::string head = sep == std::string::npos ? "" : r.substr(0, sep);
    size_t bodyStart = sep == std::string::npos ? 0 : sep + 5;
    size_t lk = r.find("\n#LINKS#\n", bodyStart);
    if (lk != std::string::npos) {
      size_t p = lk + 9;
      while (p < r.size()) {
        size_t e = r.find('\n', p);
        if (e == std::string::npos) e = r.size();
        std::string l = r.substr(p, e - p);
        p = e + 1;
        size_t sp = l.find(' ');
        if (sp != std::string::npos) links.push_back(l.substr(sp + 1));
      }
    }
    size_t t = head.find("TITLE: ");
    if (t != std::string::npos) title = head.substr(t + 7, head.find('\n', t) - t - 7);
    // cut the page text out in place instead of copying it
    if (lk != std::string::npos) r.erase(lk);
    r.erase(0, bodyStart);
    wrapText(r, view->visCols(), lines);
    std::string().swap(r);
    view->setLines(std::move(lines));
    setTitle(title.empty() ? "Browser" : (std::string("Browser - ") + title.substr(0, 60)).c_str());
    repaint();
    char b[64];
    snprintf(b, sizeof(b), "%d links.  Click a [number] to follow it.", (int)links.size());
    status->setText(b);
    status->repaint();
    gApp->setFocusedWindow(view);
  }
};
AppFrame * BrowserApp::inst = nullptr;

void openBrowser(const char * url)
{
  if (!BrowserApp::inst) new BrowserApp();
  auto b = (BrowserApp*)BrowserApp::inst;
  b->open();
  if (url) b->go(url, true);
}

// ====================================================================== Files

void openDoodleFile(const char * path);     // doodle_app.h
void openPictures(const char * file);       // media_apps.h
void openMusicFile(const char * file);
std::string bmpToPNG(const char * src, const char * dst);   // shot.cpp
static bool isMusicFileName(const char * n) { const char * e = fileExt(n); return !strcmp(e, "mp3") || !strcmp(e, "m4a") || !strcmp(e, "wav") || !strcmp(e, "ogg") || !strcmp(e, "opus") || !strcmp(e, "mid") || !strcmp(e, "midi"); }

void openCleanup();

class FilesApp : public AppFrame {
public:
  static AppFrame * inst;
  FileList * fl;
  uiLabel * info;
  uiButton * shareBtn;
  std::string selName;
  bool selDir = false;

  void updateShare() {
    shareBtn->setText(fileServerOn() ? "Wi-Fi sharing: ON" : "Wi-Fi sharing: off");
    shareBtn->buttonStyle().backgroundColor = fileServerOn() ? T.accent : T.face;
    shareBtn->buttonStyle().textColor = fileServerOn() ? T.accentText : T.text;
    shareBtn->repaint();
    updateInfo();
  }

  uiButton * multiBtn;
  FilesApp() : AppFrame("Files", nextPos(470, 420), Size(470, 420), &inst) {
    fl = new FileList(this, Point(cx, cy), Size(320, FileList::RH * 19 + 2));
    fl->onPick = [this](const std::string & nm, bool isDir, bool twice) {
      if (isDir) { goInto(nm); return; }
      selName = nm; selDir = false;
      updateInfo();
      if (twice) openSel();
    };
    fl->setDir(gSDMounted ? SD_MOUNT : FLASH_HOME);
    int bx = cx + 328;
    button("Open",       bx, cy,       122)->onClick = [this]() { openSel(); };
    button("New folder", bx, cy + 28,  122)->onClick = [this]() { newFolder(); };
    button("Rename",     bx, cy + 56,  122)->onClick = [this]() { rename(); };
    button("Delete",     bx, cy + 84,  122)->onClick = [this]() { del(); };
    button("Move to...", bx, cy + 112, 122)->onClick = [this]() { moveSel(); };
    multiBtn = button("Select several", bx, cy + 140, 122);
    multiBtn->onClick = [this]() { setMulti(!fl->multi); };
    button("Clean up...", bx, cy + 168, 122)->onClick = []() { openCleanup(); };
    button("New note",   bx, cy + 196, 60)->onClick = []() { openNeat(nullptr); };
    button("New sheet",  bx + 62, cy + 196, 60)->onClick = []() { openTidy(nullptr); };
    button("BMP to PNG", bx, cy + 226, 122)->onClick = [this]() { toPNG(); };
    shareBtn = button("", bx, cy + 262, 122, 36);
    shareBtn->onClick = [this]() { fileServerSet(!fileServerOn()); updateShare(); };
    button("Scroll up",  bx, cy + 304, 122)->onClick = [this]() { fl->scroll(-10); };
    button("Scroll down", bx, cy + 332, 122)->onClick = [this]() { fl->scroll(10); };
    info = label("", cx, cy + 362, 440, 18);
    info->labelStyle().textFont = &FONT_std_12;
    updateShare();
  }

  void setMulti(bool on) {
    fl->multi = on; fl->marked.clear(); fl->repaint();
    multiBtn->setText(on ? "Select: ON" : "Select several");
    multiBtn->buttonStyle().backgroundColor = on ? T.accent : T.face;
    multiBtn->buttonStyle().textColor = on ? T.accentText : T.text;
    multiBtn->repaint();
    info->setText(on ? "Click files to tick them, then Move to... or Delete. Click Select: ON to stop." : ""); info->repaint();
    if (!on) updateInfo();
  }

  // moves one file; between the SD card and the board's own storage it's copied, checked, then deleted
  static bool moveFile(const std::string & from, const std::string & to) {
    remove(to.c_str());
    if (::rename(from.c_str(), to.c_str()) == 0) return true;
    FILE * a = fopen(from.c_str(), "rb"), * b = a ? fopen(to.c_str(), "wb") : nullptr;
    long want = fileSize(from.c_str()), got = 0;
    bool ok = a && b;
    if (ok) {
      std::vector<uint8_t> buf(4096);
      size_t n;
      while ((n = fread(buf.data(), 1, buf.size(), a)) > 0) { if (fwrite(buf.data(), 1, n, b) != n) { ok = false; break; } got += n; }
    }
    if (a) fclose(a);
    if (b) fclose(b);
    ok = ok && got == want;
    if (ok) remove(from.c_str()); else remove(to.c_str());
    return ok;
  }

  void goInto(const std::string & nm) {
    std::string d = fl->dir;
    if (nm == "..") { size_t p = d.rfind('/'); if (p > 0) d = d.substr(0, p); }
    else d = joinPath(d.c_str(), nm.c_str());
    fl->setDir(d);
    selName.clear();
    updateInfo();
  }

  std::string selPath() { return joinPath(fl->dir.c_str(), selName.c_str()); }

  void openSel() {
    if (selName.empty()) { info->setText("Click a file first, then Open (or double-click it)."); info->repaint(); return; }
    std::string p = selPath();
    const char * e = fileExt(p.c_str());
    if (!strcasecmp(e, "csv") || !strcasecmp(e, "tsv") || !strcasecmp(e, "xlsx")) openTidy(p.c_str());
    else if (!strcasecmp(e, "png") || !strcasecmp(e, "bmp") || !strcasecmp(e, "jpg") || !strcasecmp(e, "jpeg")) openPictures(p.c_str());
    else if (isMusicFileName(p.c_str())) openMusicFile(p.c_str());
    else openNeat(p.c_str());
  }

  void newFolder() {
    char n[32] = "";
    if (gApp->inputBox("New folder", "Name", n, sizeof(n) - 1, "Create", "Cancel") == uiMessageBoxResult::Button1 && n[0]) {
      makeFolder(joinPath(fl->dir.c_str(), n));
      fl->setDir(fl->dir);
    }
  }

  void rename() {
    if (selName.empty()) return;
    char n[48];
    strlcpy(n, selName.c_str(), sizeof(n));
    if (gApp->inputBox("Rename", "New name", n, sizeof(n) - 1, "Rename", "Cancel") == uiMessageBoxResult::Button1 && n[0]) {
      if (::rename(selPath().c_str(), joinPath(fl->dir.c_str(), n).c_str()) != 0)
        gApp->messageBox("Rename", fl->dir.compare(0, strlen(FLASH_MOUNT), FLASH_MOUNT) == 0
                         ? "Couldn't rename it. On the internal flash a name can be 31 characters with its folder, and folders can't be renamed."
                         : "Couldn't rename it.", "OK", nullptr, nullptr, uiMessageBoxIcon::Warning);
      selName = n;
      fl->setDir(fl->dir);
      updateInfo();
    }
  }

  // BMP to PNG: the clicked .bmp, or every ticked one, saved as a much smaller .png beside it; the BMPs go
  // once they've all been converted (asked once)
  void toPNG() {
    std::vector<std::string> names = fl->multi ? fl->marked : std::vector<std::string>();
    if (names.empty() && !selName.empty() && !selDir) names.push_back(selName);
    std::vector<std::string> bmps;
    for (auto & n : names) { const char * e = fileExt(n.c_str()); if (!strcmp(e, "bmp")) bmps.push_back(n); }
    if (bmps.empty()) { info->setText("Click a .bmp picture first (or tick several with Select several)."); info->repaint(); return; }
    long before = 0, after = 0; int ok = 0; std::string err;
    remove(dataPath("view.raw").c_str());          // Pictures' cache: its room on the flash goes to the PNGs
    std::vector<std::string> done;
    for (size_t k = 0; k < bmps.size(); ++k) {
      char b[90]; snprintf(b, sizeof(b), "Converting %d of %d: %.40s", (int)k + 1, (int)bmps.size(), bmps[k].c_str());
      info->setText(b); info->repaint();
      std::string src = joinPath(fl->dir.c_str(), bmps[k].c_str());
      std::string dst = fitFlashName(src.substr(0, src.size() - 4) + ".png");
      std::string e = bmpToPNG(src.c_str(), dst.c_str());
      if (!e.empty()) { err = bmps[k] + ": " + e; continue; }
      long a = fileSize(src.c_str()), z = fileSize(dst.c_str());
      if (z >= a) { remove(dst.c_str()); continue; }        // a photo that doesn't shrink: leave it as it was
      before += a; after += z; ++ok; done.push_back(src);
    }
    char m[220];
    if (!ok) {
      snprintf(m, sizeof(m), "%s", err.empty() ? "Nothing converted - those pictures wouldn't get any smaller as PNG." : err.substr(0, 200).c_str());
      info->setText(m); info->repaint(); fl->setDir(fl->dir); return;
    }
    snprintf(m, sizeof(m), "Made %d PNG%s: %ld KB instead of %ld KB. Delete the old BMP%s to free %ld KB?", ok, ok == 1 ? "" : "s",
             (after + 1023) / 1024, (before + 1023) / 1024, ok == 1 ? "" : "s", (before - after) / 1024);
    bool del = gApp->messageBox("BMP to PNG", m, "Delete BMPs", "Keep them", nullptr, uiMessageBoxIcon::Question) == uiMessageBoxResult::Button1;
    if (del) for (auto & p : done) remove(p.c_str());
    selName.clear(); fl->marked.clear();
    fl->setDir(fl->dir);
    snprintf(m, sizeof(m), "Converted %d to PNG (%ld KB, was %ld KB)%s%s", ok, (after + 1023) / 1024, (before + 1023) / 1024,
             del ? " - BMPs deleted" : "", err.empty() ? "" : " - one couldn't be converted");
    info->setText(m); info->repaint();
  }
  // Move to...: pick the folder (and, if you like, a new name) in the file picker. With several ticked, they all go
  // to the folder picked (the name in the picker doesn't matter then).
  void moveSel() {
    std::vector<std::string> names = fl->multi ? fl->marked : std::vector<std::string>();
    if (names.empty() && !selName.empty() && !fl->multi) names.push_back(selName);
    if (names.empty()) { info->setText(fl->multi ? "Tick some files first, then Move to..." : "Click a file first, then Move to..."); info->repaint(); return; }
    std::string title = names.size() == 1 ? "Move " + names[0] + " to..." : "Move " + std::to_string(names.size()) + " files to... (pick the folder)";
    std::string to = askFile(title.c_str(), "Move here", names[0].c_str(), fl->dir);
    if (to.empty()) return;
    std::string destDir = dirOf(to);
    int moved = 0, failed = 0, shortened = 0;
    for (size_t i = 0; i < names.size(); ++i) {
      std::string from = joinPath(fl->dir.c_str(), names[i].c_str());
      std::string dest = names.size() == 1 ? to : joinPath(destDir.c_str(), names[i].c_str());
      std::string fit = fitFlashName(dest);        // (a name too long for where it's going is shortened)
      if (fit != dest) { dest = fit; ++shortened; }
      if (dest == from) continue;
      if (fileSize(dest.c_str()) >= 0) {
        std::string q = names[i] + " is already there. Replace it?";
        if (gApp->messageBox("Move", q.c_str(), "Replace", "Skip", nullptr, uiMessageBoxIcon::Question) != uiMessageBoxResult::Button1) continue;
      }
      if (names.size() > 1) { char b[80]; snprintf(b, sizeof(b), "Moving %d of %d: %.40s", (int)i + 1, (int)names.size(), names[i].c_str()); info->setText(b); info->repaint(); }
      if (moveFile(from, dest)) ++moved; else ++failed;
    }
    selName.clear();
    fl->marked.clear();
    fl->setDir(fl->dir);
    char b[140];
    snprintf(b, sizeof(b), "Moved %d file%s to %.50s%s%s", moved, moved == 1 ? "" : "s", destDir.c_str(),
             shortened ? " (long names shortened)" : "",
             failed ? (gFlashMounted && destDir.compare(0, strlen(FLASH_MOUNT), FLASH_MOUNT) == 0 ? " - some didn't fit: the flash is full" : " - some couldn't be moved") : "");
    info->setText(b); info->repaint();
    storageChanged();
  }

  void del() {
    if (fl->multi) {                               // several ticked: delete them all (after asking once)
      if (fl->marked.empty()) { info->setText("Tick some files first, then Delete."); info->repaint(); return; }
      std::string q = "Delete " + std::to_string(fl->marked.size()) + " ticked file" + (fl->marked.size() == 1 ? "" : "s") + "?";
      if (gApp->messageBox("Delete", q.c_str(), "Delete", "Cancel", nullptr, uiMessageBoxIcon::Warning) != uiMessageBoxResult::Button1) return;
      int bad = 0;
      for (auto & n : fl->marked) if (remove(joinPath(fl->dir.c_str(), n.c_str()).c_str()) != 0) ++bad;
      fl->marked.clear(); fl->setDir(fl->dir); updateInfo(); storageChanged();
      if (bad) gApp->messageBox("Delete", "Some files couldn't be deleted (open in another app, like Music?).", "OK", nullptr, nullptr, uiMessageBoxIcon::Warning);
      return;
    }
    if (selName.empty()) return;
    std::string q = std::string("Delete \"") + selName + "\"?";
    if (gApp->messageBox("Delete", q.c_str(), "Delete", "Cancel", nullptr, uiMessageBoxIcon::Warning) == uiMessageBoxResult::Button1) {
      bool gone = remove(selPath().c_str()) == 0 || rmdir(selPath().c_str()) == 0;
      if (!gone) gApp->messageBox("Delete", "Couldn't delete it. (Is it open in another app, like Music? A folder has to be empty.)", "OK", nullptr, nullptr, uiMessageBoxIcon::Warning);
      selName.clear();
      fl->setDir(fl->dir);
      updateInfo();
      storageChanged();
    }
  }

  void updateInfo() {
    int64_t total = 0, used = 0;
    bool sd = strncmp(fl->dir.c_str(), SD_MOUNT, strlen(SD_MOUNT)) == 0;
    char b[110];
    std::string url = fileServerUrl();
    if (!selName.empty()) {
      long sz = fileSize(selPath().c_str());
      snprintf(b, sizeof(b), "%.50s   %ld bytes   (double-click or Open)", selName.c_str(), sz);
    } else if (!url.empty())
      snprintf(b, sizeof(b), "Sharing on Wi-Fi: open %s in a browser", url.c_str());
    else if (sd ? FileBrowser::getFSInfo(DriveType::SDCard, 0, &total, &used) : internalFSInfo(total, used))
    {
      auto sz = [](int64_t v, char * o, size_t n) {          // KB under a megabyte
        if (v >= 1000LL << 20) snprintf(o, n, "%.1f GB", v / 1073741824.0);
        else if (v >= 1LL << 20) snprintf(o, n, "%.2f MB", v / 1048576.0);
        else snprintf(o, n, "%lld KB", (long long)(v >> 10));
      };
      char fr[20], to[20]; sz(total - used, fr, sizeof(fr)); sz(total, to, sizeof(to));
      snprintf(b, sizeof(b), "%.50s   %s free of %s", fl->dir.c_str(), fr, to);
    }
    else
      snprintf(b, sizeof(b), "%s", fl->dir.c_str());
    info->setText(b);
    info->repaint();
  }
};
AppFrame * FilesApp::inst = nullptr;

// ---------------------------------------------------------------- Clean up (from Files)
// Looks through all of the board's storage (or the SD card) for space that can safely be given back, shows
// what it found with its size, and deletes only the groups that are ticked.
class CleanupApp : public AppFrame {
public:
  static AppFrame * inst;
  enum { G_PART, G_UPDATE, G_INCOMING, G_TWINS, G_DUPES, G_EMPTY, NG };
  struct Group { std::vector<std::string> paths; int64_t bytes = 0; };
  Group g[NG];
  uiCheckBox * cb[NG];
  uiLabel * lb[NG], * head, * big, * status;
  uiButton * whereBtn;
  bool onSd = false;
  std::vector<std::pair<long, std::string>> biggest;

  CleanupApp() : AppFrame("Clean up", nextPos(520, 400), Size(520, 400), &inst) {
    head = label("", cx, cy, 340, 18);
    whereBtn = button("", cx + 350, cy - 2, 150);
    whereBtn->onClick = [this]() { if (gSDMounted) { onSd = !onSd; scan(); } };
    int y = cy + 28;
    for (int i = 0; i < NG; ++i) {
      cb[i] = S(new uiCheckBox(this, Point(cx, y + 1), Size(16, 16)));
      lb[i] = label("", cx + 22, y, 480, 18);
      y += 24;
    }
    label("Biggest files (delete them in Files if you don't need them):", cx, y + 6, 480, 18);
    big = label("", cx, y + 26, 490, 92);
    big->labelStyle().textFont = &FONT_std_12;
    y += 124;
    button("Look again", cx, y, 110)->onClick = [this]() { scan(); };
    button("Clean up ticked", cx + 118, y, 150)->onClick = [this]() { clean(); };
    status = label("", cx, y + 30, 490, 18);
    onSd = gSDMounted;
    scan();
  }

  std::string root() { return onSd ? SD_MOUNT : FLASH_MOUNT; }
  static bool isBigAudio(const std::string & n) {
    const char * e = fileExt(n.c_str());
    return !strcasecmp(e, "mp3") || !strcasecmp(e, "wav") || !strcasecmp(e, "m4a") || !strcasecmp(e, "flac") || !strcasecmp(e, "aac");
  }
  static std::string stemOf(const std::string & n) { size_t d = n.rfind('.'); return d == std::string::npos ? n : n.substr(0, d); }
  static uint32_t fileHash(const std::string & p) {
    FILE * f = fopen(p.c_str(), "rb");
    if (!f) return 0;
    std::vector<uint8_t> buf(4096);
    uint32_t h = 2166136261u; size_t n;
    while ((n = fread(buf.data(), 1, buf.size(), f)) > 0) for (size_t i = 0; i < n; ++i) h = (h ^ buf[i]) * 16777619u;
    fclose(f);
    return h | 1;
  }
  struct FileInfo { std::string path; long size; };
  std::vector<FileInfo> files;
  std::vector<std::string> dirs;
  void walk(const std::string & d, int depth) {
    if (depth > 8) return;
    DIR * dd = opendir(d.c_str());
    if (!dd) return;
    struct dirent * e;
    std::vector<std::string> subs;
    while ((e = readdir(dd)) != nullptr) {
      if (e->d_name[0] == '.' || !strcmp(e->d_name, "System Volume Information")) continue;
      std::string p = d + "/" + e->d_name;
      if (e->d_type == DT_DIR) subs.push_back(p);
      else files.push_back({ p, fileSize(p.c_str()) });
    }
    closedir(dd);
    for (auto & sd : subs) { dirs.push_back(sd); walk(sd, depth + 1); }
  }
  void add(int gi, const std::string & p, long sz) { g[gi].paths.push_back(p); g[gi].bytes += sz; }

  void scan() {
    status->setText("Looking..."); status->repaint();
    for (auto & x : g) { x.paths.clear(); x.bytes = 0; }
    files.clear(); dirs.clear(); biggest.clear();
    std::string r = root();
    walk(r, 0);
    std::string home = onSd ? std::string(SD_MOUNT) : std::string(FLASH_HOME);
    for (auto & f : files) {
      const std::string & p = f.path;
      if (p.size() > 5 && p.compare(p.size() - 5, 5, ".part") == 0) add(G_PART, p, f.size);
      else if (p == r + "/tidyos/update.bin") add(G_UPDATE, p, f.size);
      else if (p.compare(0, home.size() + 10, home + "/Incoming/") == 0) add(G_INCOMING, p, f.size);
    }
    // songs that also have a shrunk .opus copy in the same folder (same name): the big one can go
    for (auto & f : files) {
      std::string n = baseName(f.path);
      if (!isBigAudio(n)) continue;
      std::string twin = dirOf(f.path) + "/" + stemOf(n) + ".opus";
      for (auto & o : files) if (o.path == twin) { add(G_TWINS, f.path, f.size); break; }
    }
    // exact copies: same size, then the same contents; the one with the shortest path stays
    {
      std::vector<FileInfo> sorted = files;
      std::sort(sorted.begin(), sorted.end(), [](const FileInfo & a, const FileInfo & b) { return a.size < b.size; });
      for (size_t i = 0; i < sorted.size();) {
        size_t j = i; while (j < sorted.size() && sorted[j].size == sorted[i].size) ++j;
        if (j - i > 1 && sorted[i].size > 0) {
          std::vector<std::pair<uint32_t, std::string>> hs;
          for (size_t k = i; k < j; ++k) hs.push_back({ fileHash(sorted[k].path), sorted[k].path });
          std::sort(hs.begin(), hs.end(), [](const std::pair<uint32_t, std::string> & a, const std::pair<uint32_t, std::string> & b) {
            return a.first != b.first ? a.first < b.first : a.second.size() < b.second.size(); });
          for (size_t k = 1; k < hs.size(); ++k)
            if (hs[k].first == hs[k - 1].first && hs[k].first) {
              bool dup = false; for (auto & q : g[G_TWINS].paths) if (q == hs[k].second) dup = true;
              if (!dup) add(G_DUPES, hs[k].second, sorted[i].size);
            }
        }
        i = j;
      }
    }
    // empty folders (not the main ones)
    for (auto & d : dirs) {
      std::string n = baseName(d);
      if (d == home || n == "Music" || n == "Pictures" || n == "Documents" || n == "MIDI" || n == "tidyos" || n == "TidyPro") continue;
      bool empty = true;
      DIR * dd = opendir(d.c_str());
      if (dd) { struct dirent * e; while ((e = readdir(dd)) != nullptr) if (e->d_name[0] != '.') { empty = false; break; } closedir(dd); }
      if (empty) add(G_EMPTY, d, 0);
    }
    // the biggest files
    for (auto & f : files) biggest.push_back({ f.size, f.path });
    std::sort(biggest.begin(), biggest.end(), [](const std::pair<long, std::string> & a, const std::pair<long, std::string> & b) { return a.first > b.first; });
    show();
  }

  static std::string sz(int64_t b) { char t[24]; if (b >= 1048576) snprintf(t, sizeof(t), "%.1f MB", b / 1048576.0); else snprintf(t, sizeof(t), "%u KB", (unsigned)((b + 1023) / 1024)); return t; }
  void show() {
    int64_t t = 0, u = 0;
    bool have = onSd ? FileBrowser::getFSInfo(DriveType::SDCard, 0, &t, &u) : internalFSInfo(t, u);
    std::string h = std::string(onSd ? "SD card" : "Board storage") + (have ? ": " + sz(t - u) + " free of " + sz(t) : "");
    head->setText(h.c_str()); head->repaint();
    whereBtn->setText(gSDMounted ? (onSd ? "Look at the board" : "Look at the SD card") : "(no SD card)"); whereBtn->repaint();
    static const char * NAME[NG] = { "Unfinished copies (.part files from a copy that stopped)",
      "An old update download (tidyos/update.bin)", "Files dropped on the desktop, still in Incoming",
      "Songs that also have a shrunk Opus copy (the big one goes)", "Exact copies of other files (one of each stays)",
      "Empty folders" };
    int64_t all = 0;
    for (int i = 0; i < NG; ++i) {
      char b[160];
      if (i == G_EMPTY) snprintf(b, sizeof(b), "%s: %d", NAME[i], (int)g[i].paths.size());
      else snprintf(b, sizeof(b), "%s: %d, %s", NAME[i], (int)g[i].paths.size(), sz(g[i].bytes).c_str());
      lb[i]->setText(b); lb[i]->repaint();
      bool safe = i != G_INCOMING;                     // (dropped files may still be wanted: not ticked to start with)
      cb[i]->setChecked(!g[i].paths.empty() && safe); cb[i]->repaint();
      if (cb[i]->checked()) all += g[i].bytes;
    }
    std::string bl;
    for (size_t i = 0; i < biggest.size() && i < 5; ++i) {
      std::string p = biggest[i].second.substr(root().size());
      if (p.size() > 60) p = "..." + p.substr(p.size() - 57);
      bl += sz(biggest[i].first) + "   " + p + "\n";
    }
    big->setText(bl.c_str()); big->repaint();
    status->setText(all ? ("Ticked: " + sz(all) + " can be freed. Untick anything you want to keep.").c_str() : "Nothing that needs cleaning up."); status->repaint();
  }

  void clean() {
    int64_t freed = 0; int n = 0;
    for (int i = 0; i < NG; ++i) {
      if (!cb[i]->checked()) continue;
      if (i == G_EMPTY) { for (auto it = g[i].paths.rbegin(); it != g[i].paths.rend(); ++it) if (rmdir(it->c_str()) == 0) ++n; continue; }
      for (auto & p : g[i].paths) { long s2 = fileSize(p.c_str()); if (remove(p.c_str()) == 0) { freed += s2 > 0 ? s2 : 0; ++n; } }
    }
    scan();
    storageChanged();
    std::string m = "Cleaned up: " + std::to_string(n) + " item" + (n == 1 ? "" : "s") + ", " + sz(freed) + " freed.";
    status->setText(m.c_str()); status->repaint();
    if (FilesApp::inst) ((FilesApp *)FilesApp::inst)->fl->setDir(((FilesApp *)FilesApp::inst)->fl->dir);
  }
};
AppFrame * CleanupApp::inst = nullptr;

void openCleanup()
{
  if (!CleanupApp::inst) new CleanupApp();
  CleanupApp::inst->open();
}

void openFiles()
{
  if (!FilesApp::inst) new FilesApp();
  FilesApp::inst->open();
}

void openFilesAt(const char * dir)
{
  openFiles();
  if (FilesApp::inst) ((FilesApp *)FilesApp::inst)->fl->setDir(dir);
}

// ====================================================================== Settings

class SettingsApp : public AppFrame {
public:
  static AppFrame * inst;
  uiTextEdit * ssidEd, * passEd, * proxyEd, * homeEd, * tzEd;
  uiListBox  * nets, * devs;
  uiLabel    * wifiLbl, * btLbl;
  uiButton   * hotBtn = nullptr;
  uiCheckBox * dstCb, * shareCb;
  uiLabel    * shareLbl;
  uiButton   * colorsBtn;
  std::vector<std::string> scan;
  bool scanning = false;
  // the network list: saved ones marked with *
  void fillNets() {
    nets->items().clear();
    std::string pw;
    for (auto & s : scan) nets->items().append(((netSavedPassword(s, pw) ? "* " : "   ") + s).c_str());
    nets->repaint();
  }
  void showSaved() { netSavedList(scan); fillNets(); }
  int  devCount = -1;
  int  colors;

  SettingsApp() : AppFrame("Settings", Point(20, 2), Size(600, 454), &inst) {
    colors = gSet.colors;
    int y = cy;
    head("Wi-Fi", y);
    label("Network",  cx, y + 22, 70, 18);
    ssidEd = edit(gSet.ssid.c_str(), cx + 72, y + 19, 200);
    label("Password", cx, y + 48, 70, 18);
    passEd = edit(gSet.pass.c_str(), cx + 72, y + 45, 200);
    passEd->textEditProps().passwordMode = true;
    button("Connect",       cx + 72,  y + 71, 96)->onClick = [this]() {
      if (screenApOn() && !netConnected()) {
        std::string m = std::string("Next: put this device on ") + ssidEd->text() + ", open " + boardHost() + ".local";
        if (gApp->messageBox("Joining your Wi-Fi", m.c_str(), "Join", "Cancel", nullptr, uiMessageBoxIcon::Info) != uiMessageBoxResult::Button1) return;
      }
      netConnect(ssidEd->text(), passEd->text());
      settingsSave();
#ifdef TIDYOS_HTML5
      hotBtn->setText("Run TidyOS Hotspot"); hotBtn->repaint();   // (Connect switches hotspot-only mode off)
#endif
    };
    button("Find networks", cx + 290, y + 19, 120)->onClick = [this]() { netScanStart(); scanning = true; setWifiText("Looking for networks..."); };
#ifdef TIDYOS_HTML5
    hotBtn = button(gSet.hotspot ? "Hotspot: ON" : "Run TidyOS Hotspot", cx + 416, y + 19, 170);
    hotBtn->onClick = [this]() {
      if (!gSet.hotspot) {
        char m[200];
        snprintf(m, sizeof(m), "TidyOS leaves your Wi-Fi and runs its own. Join \"%s\" (password %s), open 10.1.1.250. Phones keep their own internet.", SCREEN_AP_NAME, SCREEN_AP_PASS);
        if (gApp->messageBox("TidyOS Hotspot", m, "Start", "Cancel", nullptr, uiMessageBoxIcon::Info) != uiMessageBoxResult::Button1) return;
      }
      screenHotspot(!gSet.hotspot);
      settingsSave();
      hotBtn->setText(gSet.hotspot ? "Hotspot: ON" : "Run TidyOS Hotspot");
      hotBtn->repaint();
      setWifiText(gSet.hotspot ? "Hotspot running" : "Hotspot off");
    };
#endif
    nets = S(new uiListBox(this, Point(cx + 290, y + 45), Size(296, 64)));
    nets->items().takeStrings();
    nets->onChange = [this]() {
      int i = nets->firstSelectedItem();
      if (i >= 0 && i < (int)scan.size()) {
        ssidEd->setText(scan[i].c_str()); ssidEd->repaint();
        std::string pw;
        if (netSavedPassword(scan[i], pw)) { passEd->setText(pw.c_str()); passEd->repaint(); setWifiText("Saved - press Connect"); }
        else gApp->setFocusedWindow(passEd);
      }
    };
    // remembered networks (up to 5): TidyOS joins whichever one it finds
    button("Forget", cx + 176, y + 71, 70)->onClick = [this]() {
      std::string n = ssidEd->text();
      std::string pw;
      if (n.empty() || !netSavedPassword(n, pw)) { setWifiText("Pick a saved (*) network first"); return; }
      netForget(n);
      showSaved();
      setWifiText(("Forgot " + n).substr(0, 40).c_str());
    };
    showSaved();
    wifiLbl = label("", cx + 72, y + 97, 216, 16);
    wifiLbl->labelStyle().textFont = &FONT_std_12;

    y += 116;
    head("Bluetooth keyboard and mouse", y);
    button("Find devices", cx,       y + 19, 110)->onClick = [this]() { inputStartPairScan(12); devCount = -1; };
    button("Pair",         cx,       y + 45, 110)->onClick = [this]() { int i = devs->firstSelectedItem(); if (i >= 0) inputPair(i); };
    button("Forget all",   cx,       y + 71, 110)->onClick = [this]() {
      if (gApp->messageBox("Bluetooth", "Forget every paired keyboard and mouse?", "Forget", "Cancel", nullptr, uiMessageBoxIcon::Warning) == uiMessageBoxResult::Button1)
        inputForgetAll();
    };
    devs = S(new uiListBox(this, Point(cx + 118, y + 19), Size(468, 54)));
    devs->items().takeStrings();
    devs->onDblClick = [this]() { int i = devs->firstSelectedItem(); if (i >= 0) inputPair(i); };
    btLbl = label("", cx + 118, y + 76, 468, 18);
    btLbl->labelStyle().textFont = &FONT_std_12;

    y += 100;
    head("Browser", y);
    label("Helper address", cx, y + 22, 100, 18);
    proxyEd = edit(gSet.proxy.c_str(), cx + 104, y + 19, 180);
    label("(Pi / The Shelf, e.g. 192.168.1.50:8088 - leave empty to skip)", cx + 290, y + 22, 300, 18)->labelStyle().textFont = &FONT_std_12;
    label("Home page", cx, y + 48, 100, 18);
    homeEd = edit(gSet.home.c_str(), cx + 104, y + 45, 300);

    y += 74;
    head("Clock and screen", y);
    label("UTC offset (hours)", cx, y + 22, 120, 18);
    char tz[12];
    snprintf(tz, sizeof(tz), "%g", gSet.tzHours10 / 10.0);
    tzEd = edit(tz, cx + 124, y + 19, 50);
    dstCb = S(new uiCheckBox(this, Point(cx + 186, y + 22), Size(16, 16)));
    dstCb->setChecked(gSet.dst);
    label("Daylight saving", cx + 208, y + 22, 110, 18);
    colorsBtn = button("", cx + 330, y + 19, 256);
#ifdef TIDYOS_P4
    colorsBtn->onClick = [this]() { colors = colors == 0 ? 16 : colors == 16 ? 8 : colors == 8 ? 4 : colors == 4 ? 2 : 0; showColors(); };   // Auto (16) -> 16 -> 8 -> 4 -> black & white
#else
    colorsBtn->onClick = [this]() { colors = colors == 0 ? 4 : colors == 4 ? 8 : colors == 8 ? 2 : 0; showColors(); };   // Auto -> 4 -> 8 -> black & white
#endif
    showColors();

    y += 50;
    head("File sharing", y);
    shareCb = S(new uiCheckBox(this, Point(cx, y + 22), Size(16, 16)));
    shareCb->setChecked(fileServerOn());
    shareCb->onChange = [this]() { fileServerSet(shareCb->checked()); };
    label("Share the SD card on Wi-Fi (open the address in any browser)", cx + 22, y + 22, 380, 18);
    shareLbl = label("", cx + 404, y + 22, 182, 18);
    shareLbl->labelStyle().textColor = T.accent;

    y += 48;
    button("Save",           cx + 300, y, 136, 26)->onClick = [this]() { saveAll(); gApp->messageBox("Settings", "Saved. (Colours apply after a restart.)", "OK", nullptr, nullptr, uiMessageBoxIcon::Info); };
    button("Save + restart", cx + 450, y, 136, 26)->onClick = [this]() { saveAll(); delay(300); ESP.restart(); };
    button("Check for updates", cx, y, 150, 26)->onClick = [this]() {
      if (!updateLoaderPresent()) {
        gApp->messageBox("Updates", "Install once from the web flasher to enable this.", "OK", nullptr, nullptr, uiMessageBoxIcon::Info);
        return;
      }
      if (gApp->messageBox("Updates", 
#ifdef TIDYOS_V4
        "Restart and check GitHub? Uses Wi-Fi - or, on the TidyOS hotspot, this browser's internet (keep this page open)."
#else
        "Restart and check GitHub? Needs Wi-Fi and the SD card."
#endif
        , "Check", "Cancel", nullptr, uiMessageBoxIcon::Question) == uiMessageBoxResult::Button1) {
        saveAll();
        updateRequest();
      }
    };
#ifdef TIDYOS_V4
    button("Update using phone", cx + 156, y, 136, 26)->onClick = [this]() { updateViaPhone(); };
#else
    label("Colours apply after restart.", cx + 156, y + 5, 140, 18)->labelStyle().textFont = &FONT_std_12;
#endif

    startTimer(500);
    onTimer = [this](uiTimerHandle) { tick(); };
    tick();
  }

  void head(const char * t, int y) {
    auto l = label(t, cx, y, 586, 16);
    l->labelStyle().backgroundColor = T.accent;
    l->labelStyle().textColor = T.accentText;
    l->labelStyle().textFont = &FONT_std_12;
  }

  void showColors() {
    char b[64];
    if (colors == 0) snprintf(b, sizeof(b), "Colours: Auto (now %d)", gColors);
    else if (colors == 4) snprintf(b, sizeof(b), "Colours: 4, more free memory (now %d)", gColors);
    else if (colors == 2) snprintf(b, sizeof(b), "Colours: black & white (now %d)", gColors);
    else snprintf(b, sizeof(b), "Colours: %d (now %d)", colors, gColors);
    colorsBtn->setText(b);
    colorsBtn->repaint();
  }

  void setWifiText(const char * t) { wifiLbl->setText(t); wifiLbl->repaint(); }

#ifdef TIDYOS_V4
  // Settings > Update using phone: the update comes over the internet of the phone (or laptop) showing this desktop
  void updateViaPhone() {
    if (!updateLoaderPresent()) { gApp->messageBox("Updates", "Install once from the web flasher to enable this.", "OK", nullptr, nullptr, uiMessageBoxIcon::Info); return; }
    if (!screenViewer()) {
      gApp->messageBox("Update using phone",
        "Open this desktop on your phone first: join the board's hotspot (or the same Wi-Fi) and go to http://10.1.1.250 "
        "(or the board's Wi-Fi address). Then press Update using phone on that page.", "OK", nullptr, nullptr, uiMessageBoxIcon::Info);
      return;
    }
    gApp->showWindow(this, true);
    int code = updatePhoneCheck();
    if (code != 200) {
      char m[420];
      snprintf(m, sizeof(m), "Your phone couldn't reach GitHub (%d).\n\n"
               "On the TidyOS hotspot set to Reach TidyOS, the phone has no internet while it's joined. Settings > Run TidyOS Hotspot: "
               "turn it off and on again and choose Keep phone internet, rejoin the Wi-Fi on the phone, open http://10.1.1.250 and try again.\n\n"
               "Otherwise check that the phone has mobile data or other internet.", code);
      gApp->messageBox("Update using phone", m, "OK", nullptr, nullptr, uiMessageBoxIcon::Warning);
      return;
    }
    if (gApp->messageBox("Update using phone",
          "Your phone can reach GitHub. Restart and update through it?\n\n"
          "Keep this page open and in front on the phone, with the screen on (about 3 MB: a few minutes). "
          "If there's no newer version it just restarts.", "Update", "Cancel", nullptr, uiMessageBoxIcon::Question) == uiMessageBoxResult::Button1) {
      saveAll();
      updateRequestPhone();
    }
  }
#endif

  void saveAll() {
    gSet.ssid  = ssidEd->text();
    gSet.pass  = passEd->text();
    gSet.proxy = proxyEd->text();
    gSet.proxy.trim();
    if (gSet.proxy.startsWith("http://")) gSet.proxy = gSet.proxy.substring(7);
    while (gSet.proxy.endsWith("/")) gSet.proxy.remove(gSet.proxy.length() - 1);
    gSet.home  = homeEd->text();
    gSet.tzHours10 = (int)lround(atof(tzEd->text()) * 10);
    gSet.dst   = dstCb->checked();
    gSet.colors = colors;
    settingsSave();
    netApplyClock();
  }

  void tick() {
    if (scanning) {
      int n = netScanResults(scan);
      if (n >= 0) {
        scanning = false;
        fillNets();
        setWifiText(n ? "Pick your network" : "No networks found");
      }
    } else {
      std::string why = netJoinProblem();
      setWifiText(netConnected() ? "Connected!" : !why.empty() ? why.c_str() : (gSet.ssid.length() ? "Not connected" : ""));
    }
    int n = inputFoundCount();
    if (n != devCount) {
      devCount = n;
      int sel = devs->firstSelectedItem();
      devs->items().clear();
      for (int i = 0; i < n; ++i) {
        FoundDev d;
        if (!inputGetFound(i, d)) continue;
        std::string l = d.name + (d.isKbd ? "  (keyboard)" : d.isMouse ? "  (mouse)" : "") + (d.bonded ? "  - paired before" : "");
        devs->items().append(l.c_str());
      }
      if (sel >= 0 && sel < n) devs->selectItem(sel);
      devs->repaint();
    }
    std::string u = fileServerUrl();
    std::string sh = fileServerOn() ? (u.empty() ? std::string("waiting for Wi-Fi") : u) : std::string("off");
    if (sh != shareLbl->text()) { shareLbl->setText(sh.c_str()); shareLbl->repaint(); }
    std::string s = inputStatus();
    if (inputScanning()) s += "   (searching - put the device in pairing mode)";
    btLbl->setText(s.c_str());
    btLbl->repaint();
  }
};
AppFrame * SettingsApp::inst = nullptr;

void openSettings()
{
  if (!SettingsApp::inst) new SettingsApp();
  SettingsApp::inst->open();
}

// ====================================================================== Task Manager -> see taskmgr section at the end

// ====================================================================== Messages (The Shelf + Coms mesh)

static std::string clockText(uint64_t t)
{
  if (!t) return "";
  time_t s = t / 1000;
  struct tm tmv;
  localtime_r(&s, &tmv);
  char b[24];
  int h = tmv.tm_hour % 12; if (!h) h = 12;
  time_t now = time(nullptr);
  struct tm tn;
  localtime_r(&now, &tn);
  if (tn.tm_yday == tmv.tm_yday && tn.tm_year == tmv.tm_year) snprintf(b, sizeof(b), "%d:%02d %s", h, tmv.tm_min, tmv.tm_hour < 12 ? "AM" : "PM");
  else snprintf(b, sizeof(b), "%d/%d %d:%02d%s", tmv.tm_mon + 1, tmv.tm_mday, h, tmv.tm_min, tmv.tm_hour < 12 ? "a" : "p");
  return b;
}

class MessagesApp : public AppFrame {
public:
  static AppFrame * inst;
  uiButton *   shelfBtn, * comsBtn, * addBtn;
  uiTextEdit * nameEd, * msgEd;
  uiListBox *  list;
  uiLabel *    listHead, * status, * convHead;
  TextArea *   view;
  bool         coms = false;
  uint32_t     seen = 0;
  std::vector<MsgPeer> peers;
  std::string  current;      // selected peer id

  MessagesApp() : AppFrame("Messages", Point(10, 10), Size(620, 442), &inst) {
    shelfBtn = button("The Shelf (Wi-Fi)",     cx,       cy, 150);
    comsBtn  = button(rf::radioOk() ? "Coms mesh 2.4 + 900" : "Coms mesh (2.4 GHz)", cx + 154, cy, 160);
    shelfBtn->onClick = [this]() { setMode(false); };
    comsBtn->onClick  = [this]() { setMode(true); };
    label("My name", cx + 326, cy + 3, 56, 18);
    nameEd = edit(msgMyName().c_str(), cx + 384, cy, 150);
    button("Save", cx + 538, cy, 62)->onClick = [this]() { msgSetName(nameEd->text()); status->setText("Name saved."); status->repaint(); };

    listHead = label("", cx, cy + 30, 186, 18);
    list = S(new uiListBox(this, Point(cx, cy + 50), Size(186, 286)));
    list->items().takeStrings();
    list->listBoxStyle().itemHeight = 18;
    list->onChange = [this]() { pick(); };
    addBtn = button("Add by address", cx, cy + 342, 186);
    addBtn->onClick = [this]() {
      if (coms) {                                    // on the mesh: this button turns 900 MHz (LoRa) on and off
        if (rf::radioOk()) { coms900Set(!gSet.mesh900); setMode(true); }
        return;
      }
      char a[48] = "";
      if (gApp->inputBox("Add a Shelf", "Address (like 192.168.1.20 or pi.local:8080)", a, sizeof(a) - 1, "Add", "Cancel") == uiMessageBoxResult::Button1 && a[0]) {
        msgAddAddress(a);
        status->setText("Checking that address...");
        status->repaint();
      }
    };

    convHead = label("", cx + 194, cy + 30, 406, 18);
    view = new TextArea(this, Point(cx + 194, cy + 50), Size(406, 286), false);
    view->setFocusIndex(-1);
    msgEd = edit("", cx + 194, cy + 342, 330);
    button("Send", cx + 528, cy + 342, 72)->onClick = [this]() { send(); };
    msgEd->onKeyType = [this](uiKeyEventInfo const & k) { if (k.VK == VK_RETURN || k.VK == VK_KP_ENTER) send(); };
    status = label("", cx, cy + 372, 600, 32);
    status->labelStyle().textFont = &FONT_std_12;

    startTimer(500);
    onTimer = [this](uiTimerHandle) { tick(); };
    setMode(false);
  }

  void setMode(bool c) {
    coms = c;
    shelfBtn->buttonStyle().backgroundColor = c ? T.face : T.accent;
    shelfBtn->buttonStyle().textColor       = c ? T.text : T.accentText;
    comsBtn->buttonStyle().backgroundColor  = c ? T.accent : T.face;
    comsBtn->buttonStyle().textColor        = c ? T.accentText : T.text;
    shelfBtn->repaint(); comsBtn->repaint();
    addBtn->setText(c ? (rf::radioOk() ? (gSet.mesh900 ? "900 MHz LoRa: ON" : "900 MHz LoRa: OFF") : "(boards found by radio)") : "Add by address");
    addBtn->repaint();
    listHead->setText(c ? "Boards on the mesh" : "Shelves");
    listHead->repaint();
    seen = 0;
    tick();
    gApp->setFocusedWindow(msgEd);
  }

  void pick() {
    if (coms) return;
    int i = list->firstSelectedItem();
    if (i >= 0 && i < (int)peers.size()) { current = peers[i].id; showConversation(); }
  }

  void showLines(const std::vector<ChatLine> & chat, bool showHops) {
    std::vector<std::string> lines;
    int w = view->visCols();
    for (auto & c : chat) {
      std::string head = (c.in ? c.who : std::string("Me")) + "  " + clockText(c.t);
      if (showHops && c.in && c.hops) head += "  (" + std::to_string(c.hops) + " hop" + (c.hops == 1 ? ")" : "s)");
      if (showHops && !c.in && c.receipts) head += "  - received by " + std::to_string(c.receipts);
      if (c.failed) head += "  - NOT DELIVERED";
      lines.push_back(c.in ? head : std::string(">> ") + head);
      wrapText(c.text, w - 2, lines);
      lines.push_back("");
    }
    if (chat.empty()) lines.push_back(coms ? "No mesh messages yet." : "No messages yet. Say hello!");
    int vr = view->visRows();
    view->setLines(std::move(lines));
    view->top = imax(0, (int)view->lines.size() - vr);
    view->repaint();
  }

  void showConversation() {
    std::vector<ChatLine> chat;
    std::string name;
    for (auto & p : peers) if (p.id == current) name = p.name + (p.online ? "  (online)" : "  (offline)");
    convHead->setText(name.empty() ? "Pick a Shelf on the left" : name.c_str());
    convHead->repaint();
    if (!current.empty()) msgConversation(current, chat);
    showLines(chat, false);
  }

  void tick() {
    uint32_t v = msgVersion();
    if (coms) {
      char b[160];
      int ch = comsChannel();
      if (rf::radioOk())                             // a V4: 2.4 GHz and 900 MHz, one mesh (same packets and rules as the Shelf boards)
        snprintf(b, sizeof(b), comsUp() ? "2.4 GHz on Wi-Fi channel %d (Shelf boards on the same channel).\n%s" : "The mesh is off (Switches turns it on).\n%s", ch, coms900Status().c_str());
      else
        snprintf(b, sizeof(b), comsUp() ? "Coms mesh on Wi-Fi channel %d. Shelf boards must be on the same channel to hear each other\n(boards on their own Wi-Fi use channel 1; boards on your home Wi-Fi use its channel)." : "The 2.4 GHz radio couldn't start the mesh.", ch);
      if (strcmp(status->text(), b)) { status->setText(b); status->repaint(); }
    } else {
      std::string st = msgStatus();
      if (st != status->text()) { status->setText(st.c_str()); status->repaint(); }
    }
    if (v == seen) return;
    seen = v;
    if (coms) {
      std::vector<std::string> members;
      comsMembers(members);
      list->items().clear();
      for (auto & m : members) list->items().append(m.c_str());
      if (members.empty()) list->items().append("(none heard yet)");
      list->repaint();
      convHead->setText("Everyone on the mesh");
      convHead->repaint();
      std::vector<ChatLine> chat;
      comsLog(chat);
      comsMarkRead();
      showLines(chat, true);
    } else {
      msgPeers(peers);
      int sel = -1;
      list->items().clear();
      for (size_t i = 0; i < peers.size(); ++i) {
        std::string l = std::string(peers[i].online ? "* " : "  ") + peers[i].name;
        if (peers[i].unread) l += "  (" + std::to_string(peers[i].unread) + ")";
        list->items().append(l.c_str());
        if (peers[i].id == current) sel = i;
      }
      if (peers.empty()) list->items().append("(looking for Shelves...)");
      if (sel < 0 && !peers.empty() && current.empty()) { sel = 0; current = peers[0].id; }
      if (sel >= 0) list->selectItem(sel);
      list->repaint();
      showConversation();
    }
  }

  void send() {
    std::string t = msgEd->text();
    if (t.empty()) return;
    if (coms) comsSend(t);
    else {
      if (current.empty()) { status->setText("Pick who to send to first."); status->repaint(); return; }
      msgSend(current, t);
      status->setText("Sending...");
      status->repaint();
    }
    msgEd->setText("");
    msgEd->repaint();
    gApp->setFocusedWindow(msgEd);
  }
};
AppFrame * MessagesApp::inst = nullptr;

void openMessages()
{
  if (!msgWanted()) {
    gApp->messageBox("Messages", "Shelf messages are off. Turn them on at start-up.", "OK", nullptr, nullptr, uiMessageBoxIcon::Info);
    return;
  }
  if (!msgStarted() && netReachable()) msgBegin();          // on the hotspot too (work, the car): the Coms mesh needs no home Wi-Fi
  if (msgPaused()) msgResume();        // Optimize paused it: opening Messages brings it back
  if (!msgStarted()) {
    gApp->messageBox("Messages", "Messages start once Wi-Fi is up (home Wi-Fi, or the TidyOS hotspot).", "OK", nullptr, nullptr, uiMessageBoxIcon::Info);
    return;
  }
  if (!MessagesApp::inst) new MessagesApp();
  MessagesApp::inst->open();
}

// ====================================================================== Rugged Lite (grid-down guide, from the Tidy Suite's Rugged)

#include "rugged_data.h"

class RuggedApp : public AppFrame {
public:
  static AppFrame * inst;
  uiButton * tabs[4];
  uiPanel  * panes[4] = { nullptr, nullptr, nullptr, nullptr };   // built the first time each tab is opened (saves RAM)
  int        tab = 0;

  // guide + cards
  uiListBox * cardList = nullptr, * guideList = nullptr;
  TextArea  * cardView = nullptr, * guideView = nullptr;
  uiTextEdit * search = nullptr;
  std::vector<int> guideRows;

  // supplies
  std::string  supVal[7];
  uiTextEdit * sup[7] = {};
  uiLabel    * supOut[4] = {}, * nextJob = nullptr;

  // barter
  uiListBox  * haveList = nullptr, * needList = nullptr, * tradeList = nullptr;
  uiTextEdit * haveEd, * needEd, * tWho, * tGave, * tGot;
  std::vector<std::string> have, need, trades;
  uiLabel    * saved;

  uiPanel * pane(int i) {
    auto p = new uiPanel(this, Point(cx, cy + 30), Size(612, 384), false);
    p->panelStyle().backgroundColor = T.win;
    p->windowStyle().borderSize = 0;
    panes[i] = p;
    return p;
  }
  template <class W> W * add(uiPanel * p, W * w) { applyStyle(w); return w; }

  RuggedApp() : AppFrame("Rugged Lite - when the grid is down", Point(4, 4), Size(632, 452), &inst) {
    static const char * names[4] = { "If this happens", "Field guide", "How long can we last?", "Barter board" };
    static const int    widths[4] = { 120, 100, 170, 110 };
    int x = cx;
    for (int i = 0; i < 4; ++i) {
      tabs[i] = button(names[i], x, cy, widths[i]);
      tabs[i]->onClick = [this, i]() { show(i); };
      x += widths[i] + 4;
    }
    saved = makeSavedLight(this, cx + 542, cy + 2);
    load();
    show(0);
  }

  void build(int i) {
    if (panes[i]) return;
    auto p = pane(i);
    if (i == 0) build0(p); else if (i == 1) build1(p); else if (i == 2) build2(p); else build3(p);
  }

  void build0(uiPanel * p) {
    // ---- If this happens
    cardList = add(p, new uiListBox(p, Point(0, 0), Size(200, 384)));
    cardList->items().takeStrings();
    for (int i = 0; i < RUG_QUICK_COUNT; ++i) cardList->items().append(RUG_QUICK[i].title);
    cardView = new TextArea(p, Point(206, 0), Size(406, 384), false);
    cardList->onChange = [this]() { showCard(); };
    cardList->selectItem(0);
    showCard();

  }

  void build1(uiPanel * p) {
    // ---- Field guide
    add(p, new uiLabel(p, "Search", Point(0, 3), Size(46, 18)));
    search = add(p, new uiTextEdit(p, "", Point(48, 0), Size(152, 22)));
    search->onChange = [this]() { filterGuide(); };
    guideList = add(p, new uiListBox(p, Point(0, 28), Size(200, 356)));
    guideList->items().takeStrings();
    guideView = new TextArea(p, Point(206, 0), Size(406, 384), false);
    guideList->onChange = [this]() { showGuide(); };
    filterGuide();

  }

  void build2(uiPanel * p) {
    // ---- How long can we last?
    static const char * supNames[7] = { "People", "Water stored (gallons)", "Food on hand (days of meals)", "Firewood (armloads)",
                                        "Armloads burned per day", "Fuel (gallons gas/propane)", "Fuel used per day (gallons)" };
    for (int i = 0; i < 7; ++i) {
      add(p, new uiLabel(p, supNames[i], Point(0, 6 + i * 32), Size(200, 18)));
      sup[i] = add(p, new uiTextEdit(p, supVal[i].c_str(), Point(204, 3 + i * 32), Size(80, 24)));
      sup[i]->onChange = [this, i]() { supVal[i] = sup[i]->text(); calc(); };
    }
    static const char * outNames[4] = { "Water", "Food", "Firewood", "Fuel" };
    for (int i = 0; i < 4; ++i) {
      supOut[i] = add(p, new uiLabel(p, outNames[i], Point(320, 6 + i * 44), Size(280, 36)));
      supOut[i]->labelStyle().textFont = &FONT_std_22;
    }
    nextJob = add(p, new uiLabel(p, "", Point(320, 190), Size(290, 40)));
    nextJob->labelStyle().textFont = &FONT_std_14;
    add(p, new uiLabel(p, "Water: about 1 gallon per person per day for drinking and cooking.", Point(0, 240), Size(600, 18)))->labelStyle().textFont = &FONT_std_12;
    add(p, new uiLabel(p, "Anything under 7 days is shown as the next job.", Point(0, 258), Size(600, 18)))->labelStyle().textFont = &FONT_std_12;
    add(p, new uiButton(p, "Print", Point(0, 290), Size(100, 24)))->onClick = [this]() {
      PrintDoc d;
      d.title = "How long can we last";
      static const char * nm[7] = { "People", "Water (gal)", "Food (days)", "Firewood (armloads)", "Armloads per day", "Fuel (gal)", "Fuel per day" };
      for (int i = 0; i < 7; ++i) d.lines.push_back(std::string(nm[i]) + ": " + supVal[i]);
      d.lines.push_back("");
      for (int i = 0; i < 4; ++i) d.lines.push_back(supOut[i]->text());
      d.lines.push_back(nextJob->text());
      printDialog(d);
    };

    calc();
  }

  void build3(uiPanel * p) {
    // ---- Barter board
    add(p, new uiLabel(p, "We have / can do", Point(0, 0), Size(196, 18)));
    haveList = add(p, new uiListBox(p, Point(0, 20), Size(196, 150)));
    haveEd = add(p, new uiTextEdit(p, "", Point(0, 176), Size(140, 22)));
    add(p, new uiButton(p, "Add", Point(144, 176), Size(52, 22)))->onClick = [this]() { addTo(have, haveEd, haveList); };
    add(p, new uiButton(p, "Remove", Point(0, 204), Size(196, 22)))->onClick = [this]() { removeFrom(have, haveList); };

    add(p, new uiLabel(p, "We need", Point(206, 0), Size(196, 18)));
    needList = add(p, new uiListBox(p, Point(206, 20), Size(196, 150)));
    needEd = add(p, new uiTextEdit(p, "", Point(206, 176), Size(140, 22)));
    add(p, new uiButton(p, "Add", Point(350, 176), Size(52, 22)))->onClick = [this]() { addTo(need, needEd, needList); };
    add(p, new uiButton(p, "Remove", Point(206, 204), Size(196, 22)))->onClick = [this]() { removeFrom(need, needList); };

    add(p, new uiLabel(p, "Trades made", Point(412, 0), Size(200, 18)));
    tradeList = add(p, new uiListBox(p, Point(412, 20), Size(200, 150)));
    add(p, new uiLabel(p, "Who", Point(412, 179), Size(36, 18)));
    tWho = add(p, new uiTextEdit(p, "", Point(450, 176), Size(162, 22)));
    add(p, new uiLabel(p, "Gave", Point(412, 205), Size(36, 18)));
    tGave = add(p, new uiTextEdit(p, "", Point(450, 202), Size(162, 22)));
    add(p, new uiLabel(p, "Got", Point(412, 231), Size(36, 18)));
    tGot = add(p, new uiTextEdit(p, "", Point(450, 228), Size(162, 22)));
    add(p, new uiButton(p, "Log trade", Point(450, 256), Size(162, 22)))->onClick = [this]() { logTrade(); };
    add(p, new uiButton(p, "Remove", Point(412, 284), Size(200, 22)))->onClick = [this]() { removeFrom(trades, tradeList); };
    add(p, new uiLabel(p, "Fair trades build trust. Keep a record so nobody argues later.", Point(0, 240), Size(400, 18)))->labelStyle().textFont = &FONT_std_12;
    add(p, new uiButton(p, "Print barter board", Point(0, 284), Size(196, 22)))->onClick = [this]() {
      PrintDoc d;
      d.title = "Barter board";
      d.lines.push_back("WE HAVE / CAN DO");
      for (auto & s : have) d.lines.push_back(" * " + s);
      d.lines.push_back(""); d.lines.push_back("WE NEED");
      for (auto & s : need) d.lines.push_back(" * " + s);
      d.lines.push_back(""); d.lines.push_back("TRADES MADE");
      for (auto & s : trades) d.lines.push_back(" * " + s);
      printDialog(d);
    };
    for (auto l : { haveList, needList, tradeList }) l->items().takeStrings();
    refill(haveList, have);
    refill(needList, need);
    refill(tradeList, trades);
  }

  void show(int i) {
    if (!panes[i] && ramFree() < 16000) {
      gApp->messageBox("Low memory", "Not enough memory for this tab. Close an app first.", "OK", nullptr, nullptr, uiMessageBoxIcon::Warning);
      return;
    }
    build(i);
    tab = i;
    for (int k = 0; k < 4; ++k) {
      if (panes[k]) gApp->showWindow(panes[k], k == i);
      tabs[k]->buttonStyle().backgroundColor = k == i ? T.accent : T.face;
      tabs[k]->buttonStyle().textColor       = k == i ? T.accentText : T.text;
      tabs[k]->repaint();
    }
    if (i == 1) gApp->setFocusedWindow(search);
  }

  void showText(TextArea * v, const char * title, const char * body) {
    std::vector<std::string> lines;
    lines.push_back(title);
    lines.push_back(std::string(strlen(title), '='));
    lines.push_back("");
    wrapText(body, v->visCols() - 1, lines);
    v->setLines(std::move(lines));
  }

  void showCard() {
    int i = cardList->firstSelectedItem();
    if (i >= 0 && i < RUG_QUICK_COUNT) showText(cardView, RUG_QUICK[i].title, RUG_QUICK[i].body);
  }

  void filterGuide() {
    std::string q = search->text();
    for (auto & c : q) c = tolower(c);
    guideRows.clear();
    guideList->items().clear();
    const char * lastCat = "";
    for (int i = 0; i < RUG_GUIDE_COUNT; ++i) {
      const RugEntry & g = RUG_GUIDE[i];
      if (!q.empty()) {
        std::string hay = std::string(g.title) + " " + g.keys + " " + g.cat;
        for (auto & c : hay) c = tolower(c);
        if (hay.find(q) == std::string::npos && !strcasestr(g.body, q.c_str())) continue;
      }
      if (strcmp(lastCat, g.cat)) {
        guideList->items().append((std::string("- ") + g.cat + " -").c_str());
        guideRows.push_back(-1);
        lastCat = g.cat;
      }
      guideList->items().append((std::string("  ") + g.title).c_str());
      guideRows.push_back(i);
    }
    guideList->repaint();
  }

  void showGuide() {
    int r = guideList->firstSelectedItem();
    if (r < 0 || r >= (int)guideRows.size() || guideRows[r] < 0) return;
    const RugEntry & g = RUG_GUIDE[guideRows[r]];
    showText(guideView, g.title, g.body);
  }

  void calc() {
    if (!panes[2]) return;
    double v[7];
    for (int i = 0; i < 7; ++i) v[i] = atof(supVal[i].c_str());
    double ppl = v[0] < 1 ? 1 : v[0];
    double days[4] = { v[1] / ppl, v[2], v[4] > 0 ? v[3] / v[4] : -1, v[6] > 0 ? v[5] / v[6] : -1 };
    static const char * nm[4] = { "Water", "Food", "Firewood", "Fuel" };
    int worst = -1;
    for (int i = 0; i < 4; ++i) {
      char b[64];
      if (days[i] < 0) snprintf(b, sizeof(b), "%s:  -", nm[i]);
      else snprintf(b, sizeof(b), days[i] >= 10 ? "%s:  %.0f days" : "%s:  %.1f days", nm[i], days[i]);
      supOut[i]->labelStyle().textColor = (days[i] >= 0 && days[i] < 7) ? T.warn : T.text;
      supOut[i]->setText(b);
      supOut[i]->repaint();
      if (days[i] >= 0 && days[i] < 7 && (worst < 0 || days[i] < days[worst])) worst = i;
    }
    std::string nj = worst < 0 ? std::string("Nothing under a week. Keep building.") : std::string("Next job: ") + nm[worst] + " (under a week).";
    nextJob->setText(nj.c_str());
    nextJob->repaint();
    save();
  }

  // ---- barter helpers
  void refill(uiListBox * l, const std::vector<std::string> & v) {
    if (!l) return;
    l->items().clear();
    for (auto & s : v) l->items().append(s.c_str());
    l->repaint();
  }
  void addTo(std::vector<std::string> & v, uiTextEdit * e, uiListBox * l) {
    std::string t = e->text();
    if (t.empty()) return;
    for (auto & c : t) if (c == '|') c = '/';
    v.push_back(t);
    e->setText(""); e->repaint();
    refill(l, v);
    save();
  }
  void removeFrom(std::vector<std::string> & v, uiListBox * l) {
    int i = l->firstSelectedItem();
    if (i < 0 || i >= (int)v.size()) return;
    v.erase(v.begin() + i);
    refill(l, v);
    save();
  }
  void logTrade() {
    std::string who = tWho->text(), gave = tGave->text(), got = tGot->text();
    if (who.empty() && gave.empty() && got.empty()) return;
    time_t now = time(nullptr);
    struct tm tmv;
    localtime_r(&now, &tmv);
    char d[12] = "";
    if (tmv.tm_year > 100) snprintf(d, sizeof(d), "%d/%d ", tmv.tm_mon + 1, tmv.tm_mday);
    std::string t = std::string(d) + who + ": gave " + gave + ", got " + got;
    for (auto & c : t) if (c == '|') c = '/';
    trades.insert(trades.begin(), t);
    for (auto e : { tWho, tGave, tGot }) { e->setText(""); e->repaint(); }
    refill(tradeList, trades);
    save();
  }

  bool loading = false;

  void save() {
    if (loading) return;
    std::string s;
    for (int i = 0; i < 7; ++i) s += std::string("S|") + std::to_string(i) + "|" + supVal[i] + "\n";
    for (auto & x : have)   s += "H|" + x + "\n";
    for (auto & x : need)   s += "N|" + x + "\n";
    for (auto & x : trades) s += "T|" + x + "\n";
    setSavedLight(saved, writeFileStr(dataPath("rugged.txt").c_str(), s));
  }

  void load() {
    loading = true;
    std::string s;
    if (readFileStr(dataPath("rugged.txt").c_str(), s)) {
      size_t st = 0;
      for (size_t i = 0; i <= s.size(); ++i)
        if (i == s.size() || s[i] == '\n') {
          std::string l = s.substr(st, i - st);
          st = i + 1;
          if (l.size() < 2 || l[1] != '|') continue;
          std::string v = l.substr(2);
          if (l[0] == 'S') { int k = atoi(v.c_str()); size_t b = v.find('|'); if (k >= 0 && k < 7 && b != std::string::npos) supVal[k] = v.substr(b + 1); }
          else if (l[0] == 'H') have.push_back(v);
          else if (l[0] == 'N') need.push_back(v);
          else if (l[0] == 'T') trades.push_back(v);
        }
    }
    loading = false;
  }
};
AppFrame * RuggedApp::inst = nullptr;

void openRugged()
{
  if (!RuggedApp::inst) new RuggedApp();
  RuggedApp::inst->open();
}

// ====================================================================== Task Manager

#include <esp_freertos_hooks.h>
#include <esp_system.h>
#include <esp_ota_ops.h>
#include <esp_wifi.h>
#include <nvs.h>
#include <dirent.h>
#include "ping/ping_sock.h"
#include "freertos/task_snapshot.h"
#include "lwip/inet.h"

// ---- CPU load from idle time: each core's idle task counts while it has nothing to do
static volatile uint32_t s_idleCount[2] = { 0, 0 };
static bool idleHook0() { s_idleCount[0]++; return false; }
static bool idleHook1() { s_idleCount[1]++; return false; }

// ---- CPU test: keeps one core busy (pausing 1 ms in every 96 so the watchdog stays happy)
static volatile bool     s_burn[2] = { false, false };
static volatile uint32_t s_burnOps[2] = { 0, 0 };
static volatile bool     s_burnAlive[2] = { false, false };
static volatile float    s_burnSink;
static void burnTaskBody(void * arg)
{
  int c = (int)(intptr_t)arg;
  float x = 1.0001f;
  uint32_t t0 = millis();
  while (s_burn[c] && millis() - t0 < 60000) {
    uint32_t until = millis() + 95;
    while ((int32_t)(until - millis()) > 0) {
      for (int i = 0; i < 1000; ++i) x = x * 1.0000001f + 0.0000001f;
      s_burnOps[c] += 1000;
    }
    s_burnSink = x;
    vTaskDelay(1);
  }
  s_burn[c] = false;
  s_burnAlive[c] = false;
  return;
}

// runs the task, then ends it - after the body's locals are destroyed (vTaskDelete
// inside the body would skip their destructors and leak their memory)
static void burnTask(void * arg) { burnTaskBody(arg); vTaskDelete(nullptr); }
static bool burnStart(int c)
{
  if (s_burnAlive[c]) return true;
  s_burn[c] = s_burnAlive[c] = true;
  s_burnOps[c] = 0;
  if (xTaskCreatePinnedToCore(burnTask, c ? "cputest1" : "cputest0", 2048, (void *)(intptr_t)c, 1, nullptr, c) != pdPASS) {
    s_burn[c] = s_burnAlive[c] = false;
    return false;
  }
  return true;
}

// ---- ping to the router
static esp_ping_handle_t s_ping = nullptr;
static volatile int s_pingMs = -1, s_pingSent = 0, s_pingLost = 0;
static void pingOk(esp_ping_handle_t h, void *) { uint32_t t = 0; esp_ping_get_profile(h, ESP_PING_PROF_TIMEGAP, &t, sizeof(t)); s_pingMs = t; s_pingSent++; }
static void pingTimeout(esp_ping_handle_t, void *) { s_pingLost++; s_pingSent++; }

class Graph : public uiControl {
public:
  static const int N = 60;
  float a[N], b[N];       // two series (b < 0 = unused)
  int n = 0;
  bool two;
  RGB888 ca, cb;
  Graph(uiWindow * p, Point pos, Size sz, bool twoLines) : uiControl(p, pos, sz, true, 0), two(twoLines) {
    windowStyle().borderSize = 1; windowStyle().borderColor = T.shadow; windowStyle().activeBorderColor = T.shadow;
    setFocusIndex(-1);
    ca = T.accent; cb = T.text;
    for (int i = 0; i < N; ++i) a[i] = b[i] = -1;
  }
  void push(float va, float vb = -1) {
    memmove(a, a + 1, sizeof(float) * (N - 1)); memmove(b, b + 1, sizeof(float) * (N - 1));
    a[N - 1] = va; b[N - 1] = vb;
    repaint();
  }
  void processEvent(uiEvent * e) override {
    uiControl::processEvent(e);
    if (e->id != UIEVT_PAINT) return;
    Rect r = clientRect(uiOrigin::Window);
    beginPaint(e, r);
    auto cv = canvas();
    cv->setBrushColor(T.win);
    cv->fillRectangle(r.X1, r.Y1, r.X2, r.Y2);
    cv->setPenColor(T.face);
    for (int k = 1; k < 4; ++k) { int y = r.Y1 + r.height() * k / 4; cv->drawLine(r.X1, y, r.X2, y); }
    for (int k = 1; k < 6; ++k) { int x = r.X1 + r.width() * k / 6; cv->drawLine(x, r.Y1, x, r.Y2); }
    auto plot = [&](float * v, RGB888 c) {
      cv->setPenColor(c);
      int px = -1, py = 0;
      for (int i = 0; i < N; ++i) {
        if (v[i] < 0) { px = -1; continue; }
        int x = r.X1 + (r.width() - 1) * i / (N - 1);
        int y = r.Y2 - (int)((r.height() - 1) * fmin(100, v[i]) / 100);
        if (px >= 0) { cv->drawLine(px, py, x, y); cv->drawLine(px, py - 1, x, y - 1); }
        px = x; py = y;
      }
    };
    if (two) plot(b, cb);
    plot(a, ca);
  }
};

static std::string kb(uint64_t v) { char b[24]; if (v >= 10ULL << 20) snprintf(b, sizeof(b), "%.1f MB", v / 1048576.0); else snprintf(b, sizeof(b), "%.1f KB", v / 1024.0); return b; }

static std::string bar(double frac, int width = 24)
{
  int n = (int)(fmax(0, fmin(1, frac)) * width + 0.5);
  return "[" + std::string(n, '\xDB') + std::string(width - n, '\xB0') + "]";
}

static void dirSize(const std::string & path, uint64_t & bytes, int & files, int depth = 0)
{
  DIR * d = opendir(path.c_str());
  if (!d) return;
  struct dirent * e;
  while ((e = readdir(d)) != nullptr) {
    std::string n = e->d_name;
    if (n == "." || n == "..") continue;
    std::string full = path + "/" + n;
    if (e->d_type == DT_DIR) { if (depth < 4) dirSize(full, bytes, files, depth + 1); }
    else { struct stat st; if (stat(full.c_str(), &st) == 0) bytes += st.st_size; ++files; }
  }
  closedir(d);
}

static const char * taskInfo(const char * n)
{
  static const char * const map[][2] = {
    { "loopTask", "TidyOS desktop and apps" }, { "IDLE", "Idle (free time)" }, { "IDLE0", "Idle core 0" }, { "IDLE1", "Idle core 1" },
    { "nimble_host", "Bluetooth host" }, { "btController", "Bluetooth radio" }, { "ble", "Keyboard/mouse manager" },
    { "cputest0", "CPU test (core 0)" }, { "cputest1", "CPU test (core 1)" }, { "keyrep", "Key repeat" }, { "serkbd", "Serial keyboard" }, { "wifi", "Wi-Fi driver" }, { "tiT", "TCP/IP network" },
    { "sys_evt", "System events" }, { "esp_timer", "System timers" }, { "Tmr Svc", "Timer service" }, { "ipc0", "Core 0 helper" },
    { "ipc1", "Core 1 helper" }, { "shelfmsg", "Shelf messaging + mesh" }, { "fileweb", "File sharing server" },
    { "fetch", "Browser download" }, { "led", "Status light" }, { "print", "Printing" }, { "findprn", "Printer search" }, { "mdns", ".local name" },
    { "ping", "Router ping" }, { "msgadd", "Shelf lookup" }, { "FabGL", "Screen drawing" },
  };
  for (auto & m : map) if (!strcmp(m[0], n)) return m[1];
  return "";
}

class TaskManagerApp : public AppFrame {
public:
  static AppFrame * inst;
  uiButton * tabs[6];
  uiPanel  * panes[6];
  int        tab = 0;
  Graph    * cpuGraph, * ramGraph;
  uiLabel  * cpuLbl[2], * ramLbl, * summary, * summary2, * testLbl;
  uiButton * testBtn[2];
  uint32_t lastOps[2] = { 0, 0 };
  uiListBox * appList;
  std::vector<uiFrame *> appWins;
  TextArea * tasksView, * netView, * storeView, * powerView;
  uint32_t lastIdle[2] = { 0, 0 };
  float maxIdle[2] = { 1, 1 };
  int ticks = 0;
  bool hooks = false;

  uiPanel * pane(int i) {
    auto p = new uiPanel(this, Point(cx, cy + 30), Size(612, 386), false);
    p->panelStyle().backgroundColor = T.win;
    p->windowStyle().borderSize = 0;
    return panes[i] = p;
  }
  template <class W> W * add(W * w) { applyStyle(w); return w; }

  TaskManagerApp() : AppFrame("Task Manager", Point(4, 4), Size(632, 452), &inst) {
    static const char * names[6] = { "Performance", "Apps", "Tasks", "Network", "Storage", "Power & info" };
    int x = cx;
    for (int i = 0; i < 6; ++i) {
      int w = (i == 5) ? 100 : 98;
      tabs[i] = button(names[i], x, cy, w);
      tabs[i]->onClick = [this, i]() { show(i); };
      x += w + 4;
    }
    // Performance
    auto p = pane(0);
    add(new uiLabel(p, "CPU  (blue = core 0: radios,  black = core 1: screen + apps)", Point(0, 0), Size(612, 18)));
    cpuGraph = new Graph(p, Point(0, 20), Size(430, 130), true);
    for (int c = 0; c < 2; ++c) {
      cpuLbl[c] = add(new uiLabel(p, "", Point(440, 30 + c * 34), Size(112, 26))); cpuLbl[c]->labelStyle().textFont = &FONT_std_18;
      testBtn[c] = add(new uiButton(p, "Test", Point(556, 30 + c * 34), Size(56, 26)));
      testBtn[c]->onClick = [this, c]() {
        if (s_burnAlive[c]) s_burn[c] = false;
        else if (!burnStart(c)) gApp->messageBox("CPU test", "Not enough memory to start the test.", "OK", nullptr, nullptr, uiMessageBoxIcon::Warning);
        lastOps[c] = 0;
        showTests();
      };
    }
    testLbl = add(new uiLabel(p, "Test runs a core flat out (stops after 60 s)", Point(440, 100), Size(172, 46)));
    testLbl->labelStyle().textFont = &FONT_std_12;
    add(new uiLabel(p, "Memory in use (RAM)", Point(0, 160), Size(300, 18)));
    ramGraph = new Graph(p, Point(0, 180), Size(430, 110), false);
    ramLbl = add(new uiLabel(p, "", Point(440, 190), Size(170, 26))); ramLbl->labelStyle().textFont = &FONT_std_18;
    summary = add(new uiLabel(p, "", Point(0, 300), Size(612, 16)));
    summary->labelStyle().textFont = &FONT_std_12;
    summary2 = add(new uiLabel(p, "", Point(0, 316), Size(612, 16)));
    summary2->labelStyle().textFont = &FONT_std_12;
    // Apps
    p = pane(1);
    add(new uiLabel(p, "Open apps", Point(0, 0), Size(300, 18)));
    appList = add(new uiListBox(p, Point(0, 20), Size(440, 300)));
    appList->items().takeStrings();
    add(new uiButton(p, "Switch to", Point(450, 20), Size(150, 26)))->onClick = [this]() {
      int i = appList->firstSelectedItem();
      if (i >= 0 && i < (int)appWins.size()) bringToFront(appWins[i]);
    };
    add(new uiButton(p, "End task", Point(450, 54), Size(150, 26)))->onClick = [this]() {
      int i = appList->firstSelectedItem();
      if (i >= 0 && i < (int)appWins.size()) { uiEvent evt(appWins[i], UIEVT_CLOSE); gApp->postEvent(&evt); }
    };
    add(new uiLabel(p, "End task closes the app. Apps with unsaved work ask first.", Point(0, 330), Size(600, 18)))->labelStyle().textFont = &FONT_std_12;
    add(new uiLabel(p, "Tip: Ctrl+Shift+Esc opens the Task Manager from anywhere.", Point(0, 350), Size(600, 18)))->labelStyle().textFont = &FONT_std_12;
    // Tasks, Network, Storage, Power: text views
    // the four text tabs share one panel and one text view (saves memory)
    p = pane(2); tasksView = new TextArea(p, Point(0, 0), Size(612, 386), false);
    panes[3] = panes[4] = panes[5] = p;
    netView = storeView = powerView = tasksView;

    // CPU meters
    esp_register_freertos_idle_hook_for_cpu(idleHook0, 0);
    esp_register_freertos_idle_hook_for_cpu(idleHook1, 1);
    hooks = true;
    lastIdle[0] = s_idleCount[0]; lastIdle[1] = s_idleCount[1];
    startTimer(1000);
    onTimer = [this](uiTimerHandle) { tick(); };
    show(0);
  }

  void showTests() {
    char b[96] = "";
    int n = 0;
    for (int c = 0; c < 2; ++c) {
      bool on = s_burnAlive[c];
      testBtn[c]->setText(on ? "Stop" : "Test");
      testBtn[c]->buttonStyle().backgroundColor = on ? T.accent : T.face;
      testBtn[c]->buttonStyle().textColor = on ? T.accentText : T.text;
      testBtn[c]->repaint();
      if (on) {
        uint32_t ops = s_burnOps[c], d = ops - lastOps[c];
        lastOps[c] = ops;
        n += snprintf(b + n, sizeof(b) - n, "Core %d: %.1f M sums/s\n", c, d / 1e6f);
      }
    }
    testLbl->setText(n ? b : "Test runs a core flat out (stops after 60 s)");
    testLbl->repaint();
  }

  void onClosing() override {
    s_burn[0] = s_burn[1] = false;
    if (hooks) { esp_deregister_freertos_idle_hook_for_cpu(idleHook0, 0); esp_deregister_freertos_idle_hook_for_cpu(idleHook1, 1); hooks = false; }
    stopPing();
  }

  void startPing() {
    if (s_ping || !netConnected()) return;
    esp_ping_config_t cfg = ESP_PING_DEFAULT_CONFIG();
    ip_addr_t gw;
    if (!ipaddr_aton(WiFi.gatewayIP().toString().c_str(), &gw)) return;
    cfg.target_addr = gw;
    cfg.count = ESP_PING_COUNT_INFINITE;
    cfg.interval_ms = 2000;
    cfg.timeout_ms = 1500;
    cfg.task_stack_size = 2560;
    esp_ping_callbacks_t cbs = {};
    cbs.on_ping_success = pingOk;
    cbs.on_ping_timeout = pingTimeout;
    s_pingMs = -1; s_pingSent = s_pingLost = 0;
    if (esp_ping_new_session(&cfg, &cbs, &s_ping) == ESP_OK) esp_ping_start(s_ping);
    else s_ping = nullptr;
  }
  void stopPing() { if (s_ping) { esp_ping_stop(s_ping); esp_ping_delete_session(s_ping); s_ping = nullptr; } }

  void show(int i) {
    if (i >= 2 && i != tab) { tasksView->setLines(std::vector<std::string>()); tasksView->top = 0; }
    tab = i;
    int pi = i >= 2 ? 2 : i;
    for (int k = 0; k < 3; ++k) gApp->showWindow(panes[k], k == pi);
    if (i == 3) startPing(); else stopPing();         // the router ping only matters on the Network tab
    for (int k = 0; k < 6; ++k) {
      tabs[k]->buttonStyle().backgroundColor = k == i ? T.accent : T.face;
      tabs[k]->buttonStyle().textColor       = k == i ? T.accentText : T.text;
      tabs[k]->repaint();
    }
    refresh(true);
  }

  void tick() {
    // CPU: compare this second's idle count with the most we've seen in one second
    float load[2];
    for (int c = 0; c < 2; ++c) {
      uint32_t now = s_idleCount[c], d = now - lastIdle[c];
      lastIdle[c] = now;
      if (d > maxIdle[c]) maxIdle[c] = d;
      load[c] = maxIdle[c] > 1 ? 100.0f * (1.0f - d / maxIdle[c]) : 0;
      maxIdle[c] *= 0.9995f;                 // slowly forget, in case the quiet moment was unusual
    }
    if (++ticks < 2) { load[0] = load[1] = -1; }
    cpuGraph->push(load[0], load[1]);
    if (s_burnAlive[0] || s_burnAlive[1] || testBtn[0]->text()[0] == 'S' || testBtn[1]->text()[0] == 'S') showTests();
    char b[64];
    for (int c = 0; c < 2; ++c) {
      if (load[c] < 0) snprintf(b, sizeof(b), "Core %d: ...", c);
      else snprintf(b, sizeof(b), "Core %d: %d%%", c, (int)(load[c] + 0.5f));
      cpuLbl[c]->setText(b); cpuLbl[c]->repaint();
    }
    size_t total = heap_caps_get_total_size(MALLOC_CAP_8BIT), freeB = ramFree();
    float ramPct = total ? 100.0f * (total - freeB) / total : 0;
    ramGraph->push(ramPct);
    snprintf(b, sizeof(b), "%d%% used", (int)(ramPct + 0.5f));
    ramLbl->setText(b); ramLbl->repaint();
    if (tab == 3 && !s_ping && netConnected()) startPing();
    refresh(false);
  }

  void refresh(bool force) {
    if (tab == 0) perfSummary();
    else if (tab == 1) listApps();
    else if (tab == 2 && (force || ticks % 2 == 0)) listTasks();
    else if (tab == 3) network();
    else if (tab == 4 && (force || ticks % 5 == 0)) storage();
    else if (tab == 5 && (force || ticks % 2 == 0)) power();
  }

  static void setLinesKeep(TextArea * v, std::vector<std::string> && l) { int t = v->top; v->setLines(std::move(l)); v->top = imin(t, imax(0, (int)v->lines.size() - 1)); v->repaint(); }

  void perfSummary() {
    char b[300];
    uint32_t up = millis() / 1000;
    snprintf(b, sizeof(b), "Up %uh %02um %02us    CPU %u MHz x 2 cores    Tasks running: %u",
             up / 3600, (up / 60) % 60, up % 60, (unsigned)getCpuFrequencyMhz(), (unsigned)uxTaskGetNumberOfTasks());
    summary->setText(b); summary->repaint();
    snprintf(b, sizeof(b), "Free RAM %s   (biggest piece %s, lowest ever %s)",
             kb(ramFree()).c_str(), kb(ramBiggest()).c_str(), kb(ramLowest()).c_str());
    summary2->setText(b); summary2->repaint();
  }

  void listApps() {
    std::vector<uiFrame *> wins;
    for (uiWindow * w = gApp->rootWindow()->firstChild(); w; w = w->next())
      if (w->objectType().uiFrame && w->state().visible && w != this) wins.push_back((uiFrame *)w);
    bool same = wins == appWins;
    appWins = wins;
    if (same && appList->items().count() == (int)wins.size()) return;
    int sel = appList->firstSelectedItem();
    appList->items().clear();
    for (auto w : appWins) appList->items().append(w->title() ? w->title() : "(window)");
    if (sel >= 0 && sel < (int)appWins.size()) appList->selectItem(sel);
    appList->repaint();
  }

  void listTasks() {
    // everything about each task is copied while the scheduler waits, so a task that ends meanwhile (Nic Sweep's
    // scan, a download) can't be read after it's gone - that crashed the old stack report in the log
    struct TI { TaskHandle_t h; char name[16]; UBaseType_t prio; uint32_t stack; eTaskState state; BaseType_t core; };
    UBaseType_t n = uxTaskGetNumberOfTasks() + 4;
    std::vector<TaskSnapshot_t> snap(n);
    std::vector<TI> st(n);
    UBaseType_t tcb = 0, got = 0;
    vTaskSuspendAll();
    n = uxTaskGetSnapshotAll(snap.data(), snap.size(), &tcb);
    for (UBaseType_t i = 0; i < n; ++i) {
      TaskHandle_t h = (TaskHandle_t)snap[i].pxTCB;
      TI & t = st[got++];
      t.h = h; strlcpy(t.name, pcTaskGetName(h), sizeof(t.name));
      t.prio = uxTaskPriorityGet(h); t.stack = (uint32_t)uxTaskGetStackHighWaterMark(h); t.state = eTaskGetState(h);
      t.core = xTaskGetAffinity(h);
    }
    xTaskResumeAll();
    st.resize(got);
    std::sort(st.begin(), st.end(), [](const TI & a, const TI & b) { return a.prio > b.prio; });
    std::vector<std::string> l;
    char b[120];
    snprintf(b, sizeof(b), "%u tasks running on 2 cores (FreeRTOS)", (unsigned)n); l.push_back(b);
    l.push_back("");
    l.push_back("Task          Core Prio  Stack left  State     What it does");
    l.push_back("------------- ---- ----  ----------  --------  ---------------------------");
    static const char * states[] = { "Running", "Ready", "Waiting", "Paused", "Ending", "?" };
    for (size_t i = 0; i < st.size(); ++i) {
      BaseType_t core = st[i].core;
      char cs[6];
      if (core == tskNO_AFFINITY) strcpy(cs, "any"); else snprintf(cs, sizeof(cs), "%d", (int)core);
      int sidx = st[i].state <= eDeleted ? st[i].state : 5;
      snprintf(b, sizeof(b), "%-13.13s %4s %4u  %7u B  %-8s  %s", st[i].name, cs, (unsigned)st[i].prio,
               (unsigned)st[i].stack, states[sidx], taskInfo(st[i].name));
      l.push_back(b);
    }
    l.push_back("");
    l.push_back("Stack left = the least free stack space each task has had (low = close to running out).");
    setLinesKeep(tasksView, std::move(l));
  }

  void network() {
    std::vector<std::string> l;
    char b[140];
    bool on = netConnected();
    l.push_back("WI-FI");
    if (on) {
      int rssi = WiFi.RSSI();
      int bars = rssi >= -55 ? 4 : rssi >= -65 ? 3 : rssi >= -75 ? 2 : rssi >= -85 ? 1 : 0;
      snprintf(b, sizeof(b), "  Network     %s", WiFi.SSID().c_str()); l.push_back(b);
      snprintf(b, sizeof(b), "  Signal      %d dBm  %s  %s", rssi, bar(bars / 4.0, 8).c_str(), bars >= 3 ? "good" : bars == 2 ? "fair" : "weak"); l.push_back(b);
      snprintf(b, sizeof(b), "  Channel     %d   (2.4 GHz)    Router %s", (int)WiFi.channel(), WiFi.BSSIDstr().c_str()); l.push_back(b);
      snprintf(b, sizeof(b), "  Address     %s  (%s.local)", WiFi.localIP().toString().c_str(), boardHost().c_str()); l.push_back(b);
      snprintf(b, sizeof(b), "  Subnet      %s    Gateway %s", WiFi.subnetMask().toString().c_str(), WiFi.gatewayIP().toString().c_str()); l.push_back(b);
      snprintf(b, sizeof(b), "  DNS         %s", WiFi.dnsIP().toString().c_str()); l.push_back(b);
      if (s_pingMs >= 0) snprintf(b, sizeof(b), "  Router ping %d ms    lost %d of %d", (int)s_pingMs, (int)s_pingLost, (int)s_pingSent);
      else snprintf(b, sizeof(b), "  Router ping waiting...");
      l.push_back(b);
    } else {
      l.push_back(gSet.ssid.length() ? "  Not connected - trying to join " + std::string(gSet.ssid.c_str()) : "  Not set up - open Settings to join your Wi-Fi");
    }
    snprintf(b, sizeof(b), "  This board  MAC %s", WiFi.macAddress().c_str()); l.push_back(b);
    int8_t pw = 0; esp_wifi_get_max_tx_power(&pw);
    snprintf(b, sizeof(b), "  Radio power %.1f dBm", pw / 4.0); l.push_back(b);
    l.push_back("");
    l.push_back("TIDYOS TRAFFIC SINCE START");
    snprintf(b, sizeof(b), "  Received    %s", kb(gNetRx).c_str()); l.push_back(b);
    snprintf(b, sizeof(b), "  Sent        %s", kb(gNetTx).c_str()); l.push_back(b);
    l.push_back("");
    l.push_back("SHELVES AND MESH");
    std::vector<MsgPeer> peers;
    msgPeers(peers);
    int onl = 0; for (auto & p : peers) if (p.online) ++onl;
    snprintf(b, sizeof(b), "  Shelves     %d online, %d known", onl, (int)peers.size()); l.push_back(b);
    for (auto & p : peers) if (p.online) { snprintf(b, sizeof(b), "    * %-24.24s %s:%d", p.name.c_str(), p.ip.c_str(), p.port); l.push_back(b); }
    int sent = 0, heard = 0;
    comsCounts(sent, heard);
    std::vector<std::string> mem;
    comsMembers(mem);
    snprintf(b, sizeof(b), "  Coms mesh   %s, channel %d, %d boards, %d sent, %d heard", comsUp() ? "on" : "off", comsChannel(), (int)mem.size(), sent, heard); l.push_back(b);
    std::string u = fileServerUrl();
    l.push_back("  File share  " + (u.empty() ? std::string(fileServerOn() ? "on (waiting for Wi-Fi)" : "off") : "on at " + u));
    l.push_back("  Helper      " + (gSet.proxy.length() ? std::string(gSet.proxy.c_str()) : std::string("not set (browser uses FrogFind)")));
    l.push_back("");
    l.push_back("BLUETOOTH");
    snprintf(b, sizeof(b), "  %d keyboard(s), %d mouse/mice connected", inputKeyboards(), inputMice()); l.push_back(b);
    l.push_back("  " + inputStatus());
    setLinesKeep(netView, std::move(l));
  }

  void storage() {
    std::vector<std::string> l;
    char b[140];
    int64_t total = 0, used = 0;
    l.push_back("SD CARD");
    if (gSDMounted && FileBrowser::getFSInfo(DriveType::SDCard, 0, &total, &used)) {
      snprintf(b, sizeof(b), "  %s  %s used of %s  (%s free)", bar(total ? (double)used / total : 0).c_str(), kb(used).c_str(), kb(total).c_str(), kb(total - used).c_str()); l.push_back(b);
      l.push_back(std::string("  Wiring      ") + gSDWiring);
      uint64_t bytes = 0; int files = 0;
      dirSize(SD_MOUNT "/Documents", bytes, files);
      snprintf(b, sizeof(b), "  Documents   %d files, %s", files, kb(bytes).c_str()); l.push_back(b);
      bytes = 0; files = 0;
      dirSize(SD_MOUNT "/tidyos", bytes, files);
      snprintf(b, sizeof(b), "  TidyOS data %d files, %s (lists, bills, messages, settings)", files, kb(bytes).c_str()); l.push_back(b);
    } else l.push_back(gSet.sdOn ? "  No SD card found (check the card and wiring)" : "  Switched off (Switches icon, or the start-up window)");
    if (internalFSInfo(total, used)) {
      l.push_back(""); l.push_back(internalIsShared() ? "BOARD STORAGE (shared with The Shelf; TidyOS Pro's files are in TidyPro)" : "INTERNAL STORAGE (in use while the SD card is off or missing)");
      snprintf(b, sizeof(b), "  %s  %s used of %s", bar(total ? (double)used / total : 0).c_str(), kb(used).c_str(), kb(total).c_str()); l.push_back(b);
    }
    l.push_back("");
    l.push_back("FLASH CHIP");
    uint32_t flash = ESP.getFlashChipSize();
    const esp_partition_t * app = esp_ota_get_running_partition();
    uint32_t sketch = ESP.getSketchSize();
    snprintf(b, sizeof(b), "  Size        %s at %u MHz", kb(flash).c_str(), (unsigned)(ESP.getFlashChipSpeed() / 1000000)); l.push_back(b);
    if (app) { snprintf(b, sizeof(b), "  TidyOS      %s  %s of %s", bar((double)sketch / app->size).c_str(), kb(sketch).c_str(), kb(app->size).c_str()); l.push_back(b); }
    l.push_back("              (includes the 78,000-word dictionary and the Rugged guide)");
    nvs_stats_t ns;
    if (nvs_get_stats(nullptr, &ns) == ESP_OK) {
      snprintf(b, sizeof(b), "  Settings    %s  %u of %u slots", bar(ns.total_entries ? (double)ns.used_entries / ns.total_entries : 0).c_str(), (unsigned)ns.used_entries, (unsigned)ns.total_entries);
      l.push_back(b);
    }
    l.push_back("");
    l.push_back("MEMORY (RAM)");
    size_t tot = heap_caps_get_total_size(MALLOC_CAP_8BIT), fr = ramFree();
    snprintf(b, sizeof(b), "  %s  %s used of %s", bar(tot ? (double)(tot - fr) / tot : 0).c_str(), kb(tot - fr).c_str(), kb(tot).c_str()); l.push_back(b);
    int fb = gColors == 16 ? 640 * 480 / 2 : gColors == 8 ? 640 * 480 * 3 / 8 : gColors == 2 ? 640 * 480 / 8 : 640 * 480 / 4;
    snprintf(b, sizeof(b), "  Screen      %s  (640x480, %d colours)", kb(fb).c_str(), gColors); l.push_back(b);
    snprintf(b, sizeof(b), "  Free        %s   biggest piece %s   lowest ever %s", kb(fr).c_str(), kb(ramBiggest()).c_str(), kb(ramLowest()).c_str()); l.push_back(b);
    snprintf(b, sizeof(b), "  DMA-able    %s free", kb(heap_caps_get_free_size(MALLOC_CAP_DMA)).c_str()); l.push_back(b);
    { size_t ps = heap_caps_get_total_size(MALLOC_CAP_SPIRAM); if (ps) { snprintf(b, sizeof(b), "  PSRAM       %s free of %s", kb(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)).c_str(), kb(ps).c_str()); l.push_back(b); } else l.push_back("  Extra RAM   none (this board has no PSRAM)"); }
    setLinesKeep(storeView, std::move(l));
  }

  void power() {
    std::vector<std::string> l;
    char b[140];
    // rough current estimate from what is switched on (this board has no power sensor)
    int ma = 45 + (getCpuFrequencyMhz() >= 240 ? 20 : 0);          // two busy cores (the screen keeps one busy)
    bool wifiOn = netConnected();
    if (wifiOn) ma += ecoWifiNaps() ? 15 : 45; else if (gSet.ssid.length()) ma += 70;    // searching costs more than staying connected
#ifdef TIDYOS_HTML5
    int bt = 0;
#else
    int bt = inputKeyboards() + inputMice();
#endif
    ma += bt * 8 + (inputScanning() ? 25 : 0);
    if (comsUp()) ma += 5;
    if (gSDMounted) ma += 3;
    l.push_back("POWER (estimate - the NodeMCU has no power meter)");
    snprintf(b, sizeof(b), "  About %d mA at 3.3 V = about %.2f W  (%.2f W from USB at 5 V)", ma, ma * 3.3 / 1000, ma * 5.0 / 1000 * 1.1); l.push_back(b);
    snprintf(b, sizeof(b), "  A 10,000 mAh power bank would last roughly %.0f hours", 10000.0 * 3.7 * 0.85 / (ma * 5.0 * 1.1)); l.push_back(b);
#ifdef TIDYOS_HTML5
    l.push_back("  The phone or PC showing TidyOS uses its own power.");
#else
    l.push_back("  The VGA monitor uses its own power (often 10-25 W) - by far the biggest draw.");
#endif
    l.push_back("");
    l.push_back("  What's using power:");
    snprintf(b, sizeof(b), "    CPU         %u MHz, both cores", (unsigned)getCpuFrequencyMhz()); l.push_back(b);
    l.push_back(std::string("    Wi-Fi       ") + (wifiOn ? "connected" : screenStaPaused() ? "not looking (a device is on the hotspot)" : gSet.ssid.length() ? "searching" : "idle"));
#ifdef TIDYOS_HTML5
    l.push_back(std::string("    Browser     ") + (screenViewer() ? "connected" : "none"));
#else
    snprintf(b, sizeof(b), "    Bluetooth   %d device(s)%s", bt, inputScanning() ? ", scanning" : ""); l.push_back(b);
#endif
    l.push_back(std::string("    Mesh        ") + (comsUp() ? "listening" : "off"));
#ifndef TIDYOS_P4
    l.push_back(std::string("    Power saving ") + (!gSet.eco ? "off (Switches turns it on)" : ecoActive() ? (ecoWifiNaps() ? "resting: slower CPU, Wi-Fi naps" : "resting: slower CPU") : "on - rests after 2 quiet minutes (looking here keeps it awake)"));
#endif
    l.push_back("");
    float t = temperatureRead();
    if (t > 0 && fabs(t - 53.33f) > 0.05f) { snprintf(b, sizeof(b), "  Chip temperature  about %.0f C  (rough)", t); l.push_back(b); }
    else l.push_back("  Chip temperature  not available on this chip");
    l.push_back("");
    l.push_back("THIS BOARD");
    snprintf(b, sizeof(b), "  Chip        %s rev %d, %d cores", ESP.getChipModel(), (int)ESP.getChipRevision(), (int)ESP.getChipCores()); l.push_back(b);
    snprintf(b, sizeof(b), "  TidyOS      %s    ESP-IDF %s", TIDYOS_VERSION, ESP.getSdkVersion()); l.push_back(b);
    uint32_t up = millis() / 1000;
    snprintf(b, sizeof(b), "  Up time     %ud %uh %02um", up / 86400, (up / 3600) % 24, (up / 60) % 60); l.push_back(b);
    static const char * rr[] = { "unknown", "power on", "external pin", "restart", "crash", "crash (interrupt)", "crash (task)", "watchdog", "deep sleep", "low voltage (brownout)", "SDIO" };
    extern int gResetReason;
    int r = gResetReason;
    l.push_back(std::string("  Last start  ") + (r >= 0 && r <= 10 ? rr[r] : "other"));
    if (r == ESP_RST_BROWNOUT) l.push_back("  -> The power dipped. Try a better USB cable or power supply.");
    if (r == ESP_RST_TASK_WDT || r == ESP_RST_INT_WDT || r == ESP_RST_WDT) l.push_back("  -> A part of TidyOS stopped answering and the watchdog restarted the board.");
    std::string ct = crashText();
    if (!ct.empty()) {
      l.push_back("");
      l.push_back("LAST CRASH (also saved in tidyos/crash.txt)");
      std::vector<std::string> w;
      wrapText(ct, powerView->visCols() - 3, w);
      for (auto & x : w) l.push_back("  " + x);
      l.push_back("  A photo of this helps find the bug.");
    }
    setLinesKeep(powerView, std::move(l));
  }
};
AppFrame * TaskManagerApp::inst = nullptr;


// ====================================================================== About TidyOS (click the logo on the bar)
// Text kept in flash (costs no RAM); a small view word-wraps and scrolls it. "#" starts a heading line.
static const char ABOUT_TEXT[] =
"#A real computer on a $5 chip\n"
"TidyOS turns one ESP32 board - smaller than a stick of gum - into a full desktop computer: windows, a mouse, "
"a word processor, a spreadsheet, bills, a to-do list, pictures, music, a web browser, a password safe, "
"messages, games and more. Any phone, tablet or PC on the Wi-Fi becomes its screen, keyboard and mouse.\n"
"#Real multitasking\n"
"This is not one program pretending. TidyOS runs on FreeRTOS, a real-time operating system with preemptive "
"multitasking: the scheduler switches tasks a thousand times a second across BOTH processor cores. Music plays, "
"the screen streams to your browser, Wi-Fi keeps working, the little OLED updates and your apps all run at once, "
"and no app can hog the machine. The CPU graph by the clock shows the two cores at work.\n"
"#Half a megabyte\n"
"The whole system lives in about 520 KB of memory - half a megabyte, the same as a 1984 Macintosh 512K. Of that, "
"only about 245 KB is left for the system and every open app together, after Wi-Fi and the screen take their share. "
"Every buffer, picture and window is squeezed to fit: pictures are cached 4 bits a pixel, documents stream from storage "
"instead of sitting in memory, and the Optimize button hands memory back the moment it's not needed.\n"
"#Two ways to see it: VGA and HTML5\n"
"VGA edition: the ESP32 makes a real 640 x 480 VGA monitor signal by itself. A handful of resistors on its pins form a "
"tiny digital-to-analogue converter, and the chip's I2S hardware pours pixels out with DMA at 25 million a second, "
"with exact sync pulses, while the processors keep running your apps. A Bluetooth keyboard and mouse connect to it "
"wirelessly. No graphics card, no video chip - just timing done right.\n"
"HTML5 edition: no monitor at all. The board keeps its screen in memory and streams it over Wi-Fi to a web page in any "
"browser - phone, tablet or PC. It works out which small pieces of the screen changed (by fingerprinting every row in "
"pieces) and sends only those, compressed, many times a second, so it stays smooth on a little chip. Your keyboard "
"and mouse travel back the other way, key by key and click by click, as if they were plugged in.\n"
"Sound goes too: songs stream from the board's own little web server and play in the browser, MIDI music is read on "
"the board and played by a synthesizer written into the page, and the clock's alarm beeps through your speakers. "
"Files drag and drop from your computer onto the desktop, pictures can open in full colour, and the page even fetches "
"weather, headlines and stock prices for the board. A $5 chip with no screen, no speaker and no keyboard ends up with "
"all three, on any device you already own.\n"
"#Smaller and smarter, not bigger\n"
"When space is tight, the answer is better squeezing, not more hardware. Screenshots and pictures save as PNG through "
"TidyOS's own compressor: a whole screen in about 15 KB instead of 900 KB as a BMP, every pixel exact - and the BMP to PNG "
"button shrinks old pictures the same way. Music can be Opus, the modern codec that sounds like an MP3 at about a third "
"of the size: the flasher page turns MP3, WAV and FLAC into Opus right in your browser, keeping the title, artist and "
"cover, so a 3.8 MB song becomes about 1.4 MB and photos shrink from megabytes to a couple of hundred KB. "
"MIDI songs are only a few KB each and still fill the room with music. The spelling dictionary, the world map and the "
"field guides are packed to a fraction of their size, and documents load a piece at a time. That is how a computer "
"with half a megabyte of memory and a few megabytes of storage holds a whole office, a jukebox and a game shelf.\n"
"#About 23,000 lines of code\n"
"Around 23,000 lines of C++ make up the system and its apps, plus about 3,000 more of built-in data (a spelling "
"dictionary, a world map, field guides). Its own PNG picture compressor and reader, MIDI player, spreadsheet engine, "
"Excel and Word readers, encryption (AES-256 and PBKDF2 in Latch), a web server, a screen streamer and a sunlit-earth "
"map are all written to run in a few kilobytes each.\n"
"#Made possible by 2026 tech\n"
"Modern hardware does the heavy lifting: a dual-core 240 MHz chip with Wi-Fi and Bluetooth built in, costing less than "
"a sandwich. Modern software does the rest: the web browser is the display, so no screen or keyboard has to be wired up. "
"And it was built with AI - Claude helped write, test and tune the code piece by piece, hunting down crashes, memory "
"leaks and wasted bytes, to make a stable machine out of very little. This is experimental code, pushed hard.\n"
"#Compared with a 1984 Macintosh 512K\n"
"Macintosh 512K: Motorola 68000 at 7.8 MHz, one task at a time, 512 KB of memory, 400 KB floppy disk, "
"512 x 342 black-and-white screen, no networking built in, a 60 watt power supply, 16.5 lb (7.5 kg), and $3,195 "
"(about $9,800 today).\n"
"ESP32 running TidyOS: two cores at 240 MHz - very roughly 500 times the processing power - preemptive multitasking, "
"520 KB of memory, 4 MB of flash plus an SD card of many gigabytes, a 640 x 480 colour desktop, Wi-Fi and Bluetooth, "
"about half a watt, a few grams, and about $5.\n"
"Around a hundred times less power than the Mac, for far more computer.\n"
"#A mesh radio network with no towers\n"
"Switch on the Coms mesh and TidyOS boards talk straight to each other over 2.4 GHz using ESP-NOW, with no router, "
"no internet and no phone network. Every board that hears a message passes it on, so a message hops from board to "
"board - up to 255 hops - and a delivery receipt comes back the same way. One board reaches a few hundred feet "
"through a house, much further in the open; put one up high - an attic, a tower, a hilltop - with a clear line of "
"sight and it can link whole neighbourhoods. With enough boards spread out, a message can cross a town or a city, "
"carried by $5 chips running on power banks and sunlight. It speaks the same language as the Shelf boards, so they "
"join the same mesh.\n"
"#Built for when the grid goes down\n"
"Half a watt means it runs for days on a phone power bank: a common 10,000 mAh bank (about 37 watt-hours) keeps it "
"going roughly three days non-stop. A small 5-10 watt solar panel runs it all day and refills the bank. It needs no "
"internet: it makes its own Wi-Fi hotspot, so any phone or tablet nearby becomes its screen. Write and print "
"documents, keep lists, bills and passwords, read field guides, check the time around the world, play music and "
"games, and pass messages over the mesh - on less power than a night light.\n"
"#This board\n";

class AboutView : public uiControl {
public:
  int top = 0;               // first line shown
  std::string live;          // the live facts about this board, added at the end
  std::function<void()> onScroll;   // brings the live facts up to date before a redraw
  // the wrapped lines, worked out once (and again when the live facts change): word by word, each word measured once
  struct Line { uint8_t head, part; uint16_t off, len; };      // a piece of the text (no copies: saves RAM)
  std::vector<Line> lines;
  bool stale = true;
  AboutView(uiWindow * p, Point pos, Size sz) : uiControl(p, pos, sz, true, 0) {
    windowStyle().borderSize = 1; windowStyle().borderColor = T.shadow;
    windowStyle().activeBorderColor = T.shadow; windowStyle().focusedBorderColor = T.shadow;
    windowProps().focusable = true;
  }
  void setLive(const std::string & s) { if (s != live) { live = s; stale = true; } }
  static const int SB = 14;                        // the scroll bar on the right
  bool dragging = false; int dragDy = 0;
  // the thumb's place on the bar (y1, y2), from where the text is scrolled to
  void thumb(const Rect & cr, int & y1, int & y2) {
    int n = imax(1, (int)lines.size()), rows = rowsShown(), h = cr.height() - 2;
    int th = imax(20, h * imin(rows, n) / n);
    int range = imax(1, n - rows);
    y1 = cr.Y1 + 1 + (h - th) * imin(top, range) / range; y2 = y1 + th - 1;
  }
  void drawBar(Canvas * cv, const Rect & cr) {
    int x1 = cr.X2 - SB + 1, x2 = cr.X2;
    cv->setBrushColor(T.face); cv->fillRectangle(x1, cr.Y1, x2, cr.Y2);
    cv->setPenColor(T.shadow); cv->drawLine(x1, cr.Y1, x1, cr.Y2);
    int y1, y2; thumb(cr, y1, y2);
    cv->setBrushColor(dragging ? T.accent : T.shadow); cv->fillRectangle(x1 + 3, y1, x2 - 2, y2);
  }
  void scrollTo(int t) { t = imax(0, imin(imax(0, (int)lines.size() - rowsShown()), t)); if (t != top) { top = t; if (onScroll) onScroll(); repaint(); } }
  int rowsShown() { return clientRect(uiOrigin::Window).height() / 16; }
  void scroll(int by) { int t = imax(0, imin(imax(0, (int)lines.size() - rowsShown()), top + by)); if (t != top) { top = t; if (onScroll) onScroll(); repaint(); } }
  const char * src(int part) { return part == 0 ? ABOUT_TEXT : live.c_str(); }
  void wrapPara(Canvas * cv, int part, size_t start, size_t n, bool head, int width) {
    const fabgl::FontInfo * f = head ? &FONT_std_16 : &FONT_std_14;
    const char * p = src(part) + start;
    int spW = cv->textExtent(f, " ");
    char w[64];
    long ls = -1; size_t le = 0; int curW = 0;       // the line so far: [ls, le)
    size_t i = 0;
    while (i < n) {
      while (i < n && p[i] == ' ') ++i;
      size_t s = i; while (i < n && p[i] != ' ') ++i;
      if (i == s) break;
      size_t wl = imin((int)(i - s), (int)sizeof(w) - 1); memcpy(w, p + s, wl); w[wl] = 0;
      int ww = cv->textExtent(f, w);
      if (ls >= 0 && curW + spW + ww > width) { lines.push_back({ (uint8_t)head, (uint8_t)part, (uint16_t)(start + ls), (uint16_t)(le - ls) }); ls = -1; curW = 0; }
      if (ls < 0) { ls = s; curW = ww; } else curW += spW + ww;
      le = i;
    }
    if (ls >= 0) lines.push_back({ (uint8_t)head, (uint8_t)part, (uint16_t)(start + ls), (uint16_t)(le - ls) });
  }
  void build(Canvas * cv, int width) {
    lines.clear();
    for (int part = 0; part < 2; ++part) {
      const char * base = src(part), * t = base;
      while (*t) {
        const char * e = strchr(t, '\n'); size_t n = e ? (size_t)(e - t) : strlen(t);
        bool head = n && t[0] == '#';
        if (head) { if (!lines.empty()) lines.push_back({ 0, 0, 0, 0 }); wrapPara(cv, part, t + 1 - base, n - 1, true, width); }
        else if (n) wrapPara(cv, part, t - base, n, false, width);
        t += n; if (*t == '\n') ++t;
      }
    }
    stale = false;
  }
  void processEvent(uiEvent * e) override {
    uiControl::processEvent(e);
    if (e->id == UIEVT_MOUSEWHEEL) { scroll(-e->params.mouse.status.wheelDelta * 2); return; }
    if (e->id == UIEVT_KEYDOWN) {
      int vk = e->params.key.VK;
      if (vk == VK_DOWN) scroll(1); else if (vk == VK_UP) scroll(-1);
      else if (vk == VK_PAGEDOWN || vk == VK_SPACE) scroll(rowsShown() - 2); else if (vk == VK_PAGEUP) scroll(-(rowsShown() - 2));
      return;
    }
    if (e->id == UIEVT_MOUSEBUTTONDOWN || e->id == UIEVT_MOUSEMOVE || e->id == UIEVT_MOUSEBUTTONUP) {
      Rect cr = clientRect(uiOrigin::Window);
      int mx = e->params.mouse.status.X, my = e->params.mouse.status.Y;
      int y1, y2; thumb(cr, y1, y2);
      int range = imax(1, (int)lines.size() - rowsShown()), h = cr.height() - 2 - (y2 - y1 + 1);
      if (e->id == UIEVT_MOUSEBUTTONDOWN && mx > cr.X2 - SB) {
        if (my < y1) scroll(-(rowsShown() - 2));            // above the thumb: a page up
        else if (my > y2) scroll(rowsShown() - 2);          // below: a page down
        else { dragging = true; dragDy = my - y1; repaint(); }
      } else if (e->id == UIEVT_MOUSEMOVE && dragging && h > 0) {
        scrollTo((my - dragDy - cr.Y1 - 1) * range / h);
      } else if (e->id == UIEVT_MOUSEBUTTONUP && dragging) { dragging = false; repaint(); }
      return;
    }
    if (e->id != UIEVT_PAINT) return;
    Rect cr = clientRect(uiOrigin::Window);
    beginPaint(e, cr);
    auto cv = canvas();
    if (stale) build(cv, cr.width() - 20 - SB);
    cv->setBrushColor(T.win);
    cv->fillRectangle(cr);
    int rows = rowsShown();
    char t[160];
    for (int k = top; k < (int)lines.size() && k < top + rows; ++k) {
      if (!lines[k].len) continue;
      size_t n = imin((int)lines[k].len, (int)sizeof(t) - 1);
      memcpy(t, src(lines[k].part) + lines[k].off, n); t[n] = 0;
      cv->setBrushColor(T.win);
      cv->setPenColor(lines[k].head ? T.accent : T.text);
      cv->drawText(lines[k].head ? &FONT_std_16 : &FONT_std_14, cr.X1 + 10, cr.Y1 + 2 + (k - top) * 16, t);
    }
    drawBar(cv, cr);
  }
};

class AboutApp : public AppFrame {
public:
  static AppFrame * inst;
  AboutView * view;
  uiLabel * pos;
  char liveBuf[640];
  AboutApp() : AppFrame("About TidyOS", Point(40, 20), Size(560, 420), &inst) {
    view = new AboutView(this, Point(cx, cy), Size(536, 336));
    int by = cy + 344;
    button("Scroll up", cx, by, 110)->onClick = [this]() { view->scroll(-5); };     // a few lines at a time
    button("Scroll down", cx + 116, by, 110)->onClick = [this]() { view->scroll(5); };
    button("Close", cx + 536 - 80, by, 80)->onClick = [this]() { uiEvent ev(this, UIEVT_CLOSE); gApp->postEvent(&ev); };
    refresh();
    view->onScroll = [this]() { refresh(); };       // (no timer: redrawing every few seconds made it flash)
  }
  void refresh() {
    char * b = liveBuf;                             // (part of the window: kept off the small UI stack, gone when closed)
    char net[64] = "Not on home Wi-Fi.";
    if (WiFi.status() == WL_CONNECTED) { IPAddress ip = WiFi.localIP(); snprintf(net, sizeof(net), "On Wi-Fi at %u.%u.%u.%u, signal %d dBm.", ip[0], ip[1], ip[2], ip[3], (int)WiFi.RSSI()); }
    unsigned long up = (unsigned long)(esp_timer_get_time() / 1000000ULL);
    int64_t t = 0, u = 0; char fl[48] = "";
    if (gFlashMounted && FileBrowser::getFSInfo(DriveType::SPIFFS, 0, &t, &u)) snprintf(fl, sizeof(fl), ", %u KB of its own storage free", (unsigned)((t - u) / 1024));
    snprintf(b, sizeof(liveBuf),
      "TidyOS " TIDYOS_VERSION ", board %s. Chip: %s revision %d, %d cores at %u MHz. Flash chip: %u MB%s. "
      "Memory: %u KB free of %u KB right now, %u KB the lowest it's been. Running %uh %um without a restart. "
      "Screen: %d colours. %s\n",
      boardId().c_str(), ESP.getChipModel(), (int)ESP.getChipRevision(), (int)ESP.getChipCores(), (unsigned)getCpuFrequencyMhz(),
      (unsigned)(ESP.getFlashChipSize() >> 20), fl,
      (unsigned)(ramFree() / 1024), (unsigned)(heap_caps_get_total_size(MALLOC_CAP_8BIT) / 1024),
      (unsigned)(heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT) / 1024), (unsigned)(up / 3600), (unsigned)(up / 60 % 60),
      gColors, net);
    view->setLive(b);
  }
};
AppFrame * AboutApp::inst = nullptr;

void openAbout()
{
  if (!AboutApp::inst) new AboutApp();
  AboutApp::inst->open();
}

void openSystem()
{
  if (!TaskManagerApp::inst) new TaskManagerApp();
  TaskManagerApp::inst->open();
}

// ====================================================================== Ping
// Saved list of addresses (IPs or names). Start pings every one of them about once a second,
// round and round, until Stop. Each line shows up/down, last time, average, min/max and loss;
// the log below shows every reply like "ping -t".

#include "lwip/sockets.h"
#include "lwip/inet_chksum.h"
#include "lwip/prot/icmp.h"
#include "lwip/prot/ip4.h"
#include "lwip/netdb.h"
#include <mutex>

struct PingTarget {
  std::string addr;
  uint32_t ip = 0;          // network order, 0 = not resolved
  int sent = 0, got = 0, last = -1, minMs = 0, maxMs = 0, streakLost = 0;
  uint64_t sumMs = 0;
  bool up = false, seen = false;
};

static std::vector<PingTarget> s_pt;
// log: a fixed ring of lines (no memory is asked for while pinging)
static char   (*s_plog)[60] = nullptr;    // 48 lines, only allocated once Ping is opened
static uint32_t s_plogN = 0;              // lines written so far
static std::mutex s_pmx;
static volatile bool s_pRun = false, s_pTaskAlive = false;
static volatile int  s_pChanged = 0;

static void plog(const std::string & l)
{
  time_t now = time(nullptr);
  struct tm tmv; localtime_r(&now, &tmv);
  char t[16] = "";
  if (tmv.tm_year > 100) snprintf(t, sizeof(t), "%02d:%02d:%02d ", tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
  if (!s_plog) return;
  snprintf(s_plog[s_plogN % 48], sizeof(s_plog[0]), "%s%s", t, l.c_str());
  s_plogN++;
}

static uint32_t resolveHost(const std::string & h)
{
  ip4_addr_t a;
  if (ip4addr_aton(h.c_str(), &a)) return a.addr;
  struct addrinfo hints = {}, * res = nullptr;
  hints.ai_family = AF_INET;
  if (getaddrinfo(h.c_str(), nullptr, &hints, &res) != 0 || !res) return 0;
  uint32_t ip = ((struct sockaddr_in *)res->ai_addr)->sin_addr.s_addr;
  freeaddrinfo(res);
  return ip;
}

// one echo request; returns round-trip ms or -1
static int pingOnce(int sock, uint32_t ip, uint16_t seq, int timeoutMs)
{
  uint8_t pkt[sizeof(struct icmp_echo_hdr) + 32];
  auto * h = (struct icmp_echo_hdr *)pkt;
  ICMPH_TYPE_SET(h, ICMP_ECHO);
  ICMPH_CODE_SET(h, 0);
  h->id = htons(0x7D1D);
  h->seqno = htons(seq);
  for (int i = 0; i < 32; ++i) pkt[sizeof(*h) + i] = 'a' + (i % 26);
  h->chksum = 0;
  h->chksum = inet_chksum(pkt, sizeof(pkt));
  struct sockaddr_in to = {};
  to.sin_family = AF_INET;
  to.sin_addr.s_addr = ip;
  int64_t t0 = esp_timer_get_time();
  if (sendto(sock, pkt, sizeof(pkt), 0, (struct sockaddr *)&to, sizeof(to)) < 0) return -1;
  gNetTx += sizeof(pkt) + 20;
  uint8_t buf[128];
  for (;;) {
    int left = timeoutMs - (int)((esp_timer_get_time() - t0) / 1000);
    if (left <= 0) return -1;
    struct timeval tv = { left / 1000, (left % 1000) * 1000 };
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    struct sockaddr_in from; socklen_t fl = sizeof(from);
    int n = recvfrom(sock, buf, sizeof(buf), 0, (struct sockaddr *)&from, &fl);
    if (n <= 0) return -1;
    gNetRx += n;
    auto * iph = (struct ip_hdr *)buf;
    int hl = IPH_HL_BYTES(iph);
    if (n < hl + (int)sizeof(struct icmp_echo_hdr)) continue;
    auto * r = (struct icmp_echo_hdr *)(buf + hl);
    if (from.sin_addr.s_addr == ip && ICMPH_TYPE(r) == ICMP_ER && r->id == htons(0x7D1D) && r->seqno == htons(seq)) {
      int ms = (int)((esp_timer_get_time() - t0) / 1000);
      return ms < 1 ? 1 : ms;
    }
  }
}

static void pingTaskBody(void * arg)
{
  int sock = socket(AF_INET, SOCK_RAW, IPPROTO_ICMP);
  uint16_t seq = 1;
  while (s_pRun && sock >= 0) {
    uint32_t cycle = millis();
    size_t n;
    { std::lock_guard<std::mutex> lk(s_pmx); n = s_pt.size(); }
    if (n == 0 || !netConnected()) { vTaskDelay(pdMS_TO_TICKS(500)); continue; }
    for (size_t i = 0; i < n && s_pRun; ++i) {
      std::string addr; uint32_t ip;
      { std::lock_guard<std::mutex> lk(s_pmx); if (i >= s_pt.size()) break; addr = s_pt[i].addr; ip = s_pt[i].ip; }
      if (!ip) ip = resolveHost(addr);
      int ms = ip ? pingOnce(sock, ip, seq++, 1000) : -1;
      std::lock_guard<std::mutex> lk(s_pmx);
      if (i >= s_pt.size() || s_pt[i].addr != addr) break;     // list changed meanwhile
      PingTarget & t = s_pt[i];
      t.ip = ip;
      t.sent++;
      bool wasUp = t.up, wasSeen = t.seen;
      t.seen = true;
      if (ms >= 0) {
        t.got++; t.last = ms; t.sumMs += ms; t.streakLost = 0;
        if (t.got == 1 || ms < t.minMs) t.minMs = ms;
        if (ms > t.maxMs) t.maxMs = ms;
        t.up = true;
        char b[96]; snprintf(b, sizeof(b), "Reply from %s: time=%d ms", addr.c_str(), ms);
        plog(b);
        if (wasSeen && !wasUp) plog("*** " + addr + " is back UP");
      } else {
        t.last = -1; t.streakLost++;
        if (t.streakLost >= 2) t.up = false;           // two misses in a row = down (one can be a fluke)
        plog(ip ? "Request timed out: " + addr : "Can't find " + addr + " (name lookup failed)");
        if (wasUp && !t.up) plog("*** " + addr + " is DOWN");
      }
      s_pChanged++;
    }
    int rest = 1000 - (int)(millis() - cycle);
    if (rest > 0) vTaskDelay(pdMS_TO_TICKS(rest));
  }
  if (sock >= 0) close(sock);
  else { std::lock_guard<std::mutex> lk(s_pmx); plog("Could not open a ping socket"); s_pChanged++; }
  s_pRun = false;
  s_pTaskAlive = false;
  return;
}

// runs the task, then ends it - after the body's locals are destroyed (vTaskDelete
// inside the body would skip their destructors and leak their memory)
static void pingTask(void * arg) { pingTaskBody(arg); vTaskDelete(nullptr); }

class PingApp : public AppFrame {
public:
  static AppFrame * inst;
  uiTextEdit * addrEd;
  uiListBox  * list;
  TextArea   * logView;
  uiButton   * startBtn;
  uiLabel    * summary;
  int lastChanged = -1;
  bool wasRunning = false;

  PingApp() : AppFrame("Ping", Point(20, 10), Size(600, 440), &inst) {
    if (!s_plog) s_plog = (char (*)[60])calloc(48, 60);
    label("Address (IP or name)", cx, cy + 3, 140, 18);
    addrEd = edit("", cx + 142, cy, 190);
    button("Add", cx + 338, cy, 60)->onClick = [this]() { addTarget(); };
    button("Remove", cx + 404, cy, 70)->onClick = [this]() { removeTarget(); };
    startBtn = button("Start", cx + 480, cy, 106);
    startBtn->onClick = [this]() { if (s_pRun) stop(); else start(); };
    addrEd->onKeyType = [this](uiKeyEventInfo const & k) { if (k.VK == VK_RETURN || k.VK == VK_KP_ENTER) addTarget(); };

    list = S(new uiListBox(this, Point(cx, cy + 30), Size(586, 150)));
    list->items().takeStrings();
    list->listBoxStyle().textFont = &FONT_8x14;      // monospace so the columns line up
    list->listBoxStyle().itemHeight = 18;
    summary = label("", cx, cy + 186, 586, 18);
    summary->labelStyle().textFont = &FONT_std_12;
    logView = new TextArea(this, Point(cx, cy + 206), Size(586, 178), false);

    button("Clear stats", cx, cy + 388, 100)->onClick = [this]() {
      std::lock_guard<std::mutex> lk(s_pmx);
      for (auto & t : s_pt) { auto a = t.addr; t = PingTarget(); t.addr = a; }
      s_plogN = 0; s_pChanged++;
    };
    load();
    refresh(true);
    startTimer(500);
    onTimer = [this](uiTimerHandle) { refresh(false); };
  }

  void load() {
    std::lock_guard<std::mutex> lk(s_pmx);
    if (!s_pt.empty()) return;                      // already loaded (app reopened while pinging)
    std::string s;
    if (readFileStr(dataPath("ping.txt").c_str(), s)) {
      size_t st = 0;
      for (size_t i = 0; i <= s.size(); ++i)
        if (i == s.size() || s[i] == '\n') {
          std::string l = s.substr(st, i - st); st = i + 1;
          while (!l.empty() && (l.back() == '\r' || l.back() == ' ')) l.pop_back();
          if (!l.empty()) { PingTarget t; t.addr = l; s_pt.push_back(t); }
        }
    }
    if (s_pt.empty()) {                             // a useful start: the router and a public DNS server
      if (netConnected()) { PingTarget r; r.addr = WiFi.gatewayIP().toString().c_str(); s_pt.push_back(r); }
      PingTarget g; g.addr = "8.8.8.8"; s_pt.push_back(g);
    }
  }

  void save() {
    std::string s;
    { std::lock_guard<std::mutex> lk(s_pmx); for (auto & t : s_pt) s += t.addr + "\n"; }
    writeFileStr(dataPath("ping.txt").c_str(), s);
  }

  void addTarget() {
    std::string a = addrEd->text();
    while (!a.empty() && a.back() == ' ') a.pop_back();
    while (!a.empty() && a[0] == ' ') a.erase(0, 1);
    if (a.empty()) return;
    {
      std::lock_guard<std::mutex> lk(s_pmx);
      for (auto & t : s_pt) if (t.addr == a) return;
      PingTarget t; t.addr = a; s_pt.push_back(t); s_pChanged++;
    }
    addrEd->setText(""); addrEd->repaint();
    save();
    refresh(true);
  }

  void removeTarget() {
    int i = list->firstSelectedItem();
    {
      std::lock_guard<std::mutex> lk(s_pmx);
      if (i < 0 || i >= (int)s_pt.size()) return;
      s_pt.erase(s_pt.begin() + i); s_pChanged++;
    }
    save();
    refresh(true);
  }

  void start() {
    if (s_pTaskAlive) return;
    if (!netConnected()) { gApp->messageBox("Ping", "Join a Wi-Fi network first (Settings).", "OK", nullptr, nullptr, uiMessageBoxIcon::Warning); return; }
    s_pRun = true; s_pTaskAlive = true;
    { std::lock_guard<std::mutex> lk(s_pmx); plog("--- started ---"); s_pChanged++; }
    xTaskCreatePinnedToCore(pingTask, "ping", 6144, nullptr, 1, nullptr, 0);
    refresh(true);
  }

  void stop() {
    s_pRun = false;
    { std::lock_guard<std::mutex> lk(s_pmx); plog("--- stopped ---"); s_pChanged++; }
    refresh(true);
  }

  void refresh(bool force) {
    bool running = s_pRun;
    if (running != wasRunning || force) {
      wasRunning = running;
      startBtn->setText(running ? "Stop" : "Start");
      startBtn->buttonStyle().backgroundColor = running ? T.accent : T.face;
      startBtn->buttonStyle().textColor = running ? T.accentText : T.text;
      startBtn->repaint();
    }
    int ch = s_pChanged;
    if (ch == lastChanged && !force) return;
    lastChanged = ch;
    std::vector<std::string> rows, logl;
    int up = 0, down = 0;
    {
      std::lock_guard<std::mutex> lk(s_pmx);
      for (auto & t : s_pt) {
        char b[160];
        const char * st = !t.seen ? "  --  " : t.up ? "  UP  " : " DOWN ";
        if (t.seen) (t.up ? up : down)++;
        int loss = t.sent ? (t.sent - t.got) * 100 / t.sent : 0;
        if (t.got)
          snprintf(b, sizeof(b), "%s%-17.17s last%4s avg%4d min%4d max%4d ms lost %d%%/%d", st, t.addr.c_str(),
                   t.last >= 0 ? (std::to_string(t.last)).c_str() : "--", (int)(t.sumMs / t.got), t.minMs, t.maxMs, loss, t.sent);
        else
          snprintf(b, sizeof(b), "%s%-17.17s %s", st, t.addr.c_str(), t.sent ? (std::string("no replies, ") + std::to_string(t.sent) + " sent").c_str() : "not pinged yet");
        rows.push_back(b);
      }
      // only the lines that fit in the log box
      uint32_t show = s_plog ? imin(imin((int)s_plogN, 48), logView->visRows()) : 0;
      for (uint32_t i = s_plogN - show; i < s_plogN; ++i) logl.push_back(s_plog[i % 48]);
    }
    int sel = list->firstSelectedItem();
    list->items().clear();
    for (auto & r : rows) list->items().append(r.c_str());
    if (sel >= 0 && sel < (int)rows.size()) list->selectItem(sel);
    list->repaint();
    char b[120];
    snprintf(b, sizeof(b), "%s   %d up, %d down, %d addresses   (saved in tidyos/ping.txt)", running ? "Pinging every second..." : "Stopped.", up, down, (int)rows.size());
    summary->setText(b); summary->repaint();
    logView->setLines(std::move(logl));
    logView->scrollTo(0);
    logView->repaint();
  }
};
AppFrame * PingApp::inst = nullptr;

void openPing()
{
  if (!PingApp::inst) new PingApp();
  PingApp::inst->open();
}

// ====================================================================== Switches
// Things that cost memory, each with an on/off switch. All off by default, because the ESP32
// is short of RAM. Remembered after a restart.
//   SD card        ~23 KB  (card driver + file system). Off: files go to internal flash.
//   Wireless mesh  a few KB (ESP-NOW for The Shelf's Coms mesh)
//   Status light   ~2 KB   (the little task that fades it)

#include "led.h"
void oledBegin();     // oled.h (built into core.cpp)
bool oledInlineLive();
void oledStop();
void deskNewsSet(bool on);   // desk_panel.h
void deskPanelRefresh();

class SwitchesApp : public AppFrame {
public:
  static AppFrame * inst;
#ifdef TIDYOS_P4
  static const int N = 7, PITCH = 56, BTN_H = 38;
#elif defined(TIDYOS_XIAO)
  static const int N = 9, PITCH = 43, BTN_H = 28;        // (9th: Bluetooth)
#else
  static const int N = 8, PITCH = 49, BTN_H = 34;        // (8th: power saving)
#endif
  uiButton * sw[N];
  uiLabel  * note[N];
  uiLabel  * sdInfo, * mem;

  SwitchesApp() : AppFrame("Switches", Point(110, 4), Size(420, 452), &inst) {
#if defined(TIDYOS_P4)
    static const char * names[N] = { "SD card", "Wireless mesh", "7\" screen", "Touch screen", "OLED sleep", "CPU graph", "Desktop panel" };   // (no LED, OLED or GPS header)
#elif defined(TIDYOS_XIAO)
    static const char * names[N] = { "SD card", "Wireless mesh", "VGA monitor", "OLED screen", "OLED sleep", "CPU graph", "Desktop panel", "Power saving", "Bluetooth" };   // (no LED or GPS header)
#elif defined(TIDYOS_V3)
    static const char * names[N] = { "SD card", "Wireless mesh", "Status light", "OLED screen", "OLED sleep", "CPU graph", "Desktop panel", "Power saving" };   // (a V3 has no GPS header)
#else
    static const char * names[N] = { "SD card", "Wireless mesh", "Status light", "GPS module", "OLED sleep", "CPU graph", "Desktop panel", "Power saving" };
#endif
    for (int i = 0; i < N; ++i) {
      int y = cy + 4 + i * PITCH;
      auto l = label(names[i], cx + 4, y + (BTN_H - 22) / 2, 150, 24);
      l->labelStyle().textFont = &FONT_std_18;
      sw[i] = button("", cx + 250, y, 150, BTN_H);
      sw[i]->buttonStyle().textFont = &FONT_std_18;
      sw[i]->onClick = [this, i]() { flip(i); };
      note[i] = label("", cx + 4, y + BTN_H + 1, 400, 14);
      note[i]->labelStyle().textFont = &FONT_std_12;
    }
    sdInfo = label("", cx + 100, cy + 4 + (BTN_H - 12) / 2, 145, 15);   // (beside "SD card")   // (left of the next row's button)
    sdInfo->labelStyle().textFont = &FONT_std_12;
    mem = label("", cx + 4, cy + 4 + N * PITCH, 400, 18);
    mem->labelStyle().textFont = &FONT_std_12;
    refresh();
    startTimer(1000);
    onTimer = [this](uiTimerHandle) { refresh(); };
  }

  void flip(int i) {
    if (i == 0) {
      if (gSDMounted) {
        if (gApp->messageBox("SD card", "Turn the SD card off? Close documents from it first.",
                             "Turn off", "Cancel", nullptr, uiMessageBoxIcon::Question) != uiMessageBoxResult::Button1) return;
        sdTurnOff();
      } else {
        if (ramFree() < 30000) {
          gApp->messageBox("SD card", "Not enough memory to turn the card on. Close an app.", "OK", nullptr, nullptr, uiMessageBoxIcon::Warning);
          return;
        }
        sw[0]->setText("Looking..."); sw[0]->repaint();
        if (!sdTurnOn())
          gApp->messageBox("SD card", "No card found. Check it's in and formatted FAT32.",
                           "OK", nullptr, nullptr, uiMessageBoxIcon::Warning);
      }
    } else if (i == 1) {
      gSet.meshOn = !gSet.meshOn;
      settingsSave();
      comsSetOn(gSet.meshOn);
    } else if (i == 2) {
#if defined(TIDYOS_P4)
      p4SetScreenFit(p4ScreenFit() ? 0 : 1);
#elif defined(TIDYOS_XIAO)
      if (const char * no = gSet.vgaOn ? nullptr : vgaBlocked()) {
        gApp->messageBox("VGA monitor", no, "OK", nullptr, nullptr, uiMessageBoxIcon::Warning);
        return;
      }
      gSet.vgaOn = !gSet.vgaOn;
      settingsSave();
      vgaS3SetOn(gSet.vgaOn);
#else
      gSet.ledOn = !gSet.ledOn;
      settingsSave();
      ledSetOn(gSet.ledOn);
#endif
    } else if (i == 3) {
#if defined(TIDYOS_P4)
      p4TouchCalibrate();                        // (the targets come up on the screen)
      return;
#elif defined(TIDYOS_XIAO)
      oledCycle();
#elif defined(TIDYOS_V3)
      gSet.oledOn = !gSet.oledOn;
#else
      gSet.gpsOn = !gSet.gpsOn;
#endif
      settingsSave();
    } else if (i == 4) {
      gSet.oledSleep = !gSet.oledSleep;
      settingsSave();
    } else if (i == 5) {
      gSet.cpuGraph = !gSet.cpuGraph;           // the CPU history box by the clock
      settingsSave();
      storageChanged();                          // (repaints the taskbar)
    } else if (i == 7) {
      gSet.eco = !gSet.eco;                     // power saving
      settingsSave();
#ifdef TIDYOS_XIAO
    } else if (i == 8) {
      gSet.btOn = !gSet.btOn;                   // (takes effect at the next start)
      settingsSave();
#endif
    } else {
      gSet.tidyPanel = !gSet.tidyPanel;         // the desktop's right-hand panel: TidyOS's or Pro's
      settingsSave();
      deskPanelRefresh();
    }
    refresh();
  }

  void show(int i, bool on, const char * onText, const char * offText) {
    sw[i]->setText(on ? onText : offText);
    sw[i]->buttonStyle().backgroundColor = on ? T.accent : T.face;
    sw[i]->buttonStyle().textColor       = on ? T.accentText : T.text;
    sw[i]->repaint();
  }
  void set(uiLabel * l, const std::string & t) { l->setText(t.c_str()); l->repaint(); }

  void refresh() {
    show(0, gSDMounted, "ON", gSet.sdOn ? "ON (no card)" : "OFF");
    if (gSDMounted) {
      int64_t total = 0, used = 0;
      FileBrowser::getFSInfo(DriveType::SDCard, 0, &total, &used);
      char b[120];
      snprintf(b, sizeof(b), "%s free of %s", kb(total - used).c_str(), kb(total).c_str());
      set(note[0], std::string("Documents are on the card (wiring ") + gSDWiring + "). Uses ~15 KB of memory.");
      set(sdInfo, b);
    } else {
      set(note[0], "Off: files go to internal storage. Saves ~15 KB of memory.");
      set(sdInfo, "");
    }
    show(1, gSet.meshOn, "ON", "OFF");
    if (gSet.meshOn && !msgStarted()) set(note[1], "Starts once Wi-Fi is up (home or the TidyOS hotspot). Coms boards nearby.");
    else set(note[1], gSet.meshOn ? (rf::radioOk() && gSet.mesh900 ? "Talking with Coms boards nearby (2.4 GHz + 900 MHz LoRa)." : "Talking with Coms boards nearby (2.4 GHz). Uses a few KB.") : "Off: no Coms mesh. Shelf messages on Wi-Fi still work.");
#if defined(TIDYOS_P4)
    show(2, p4ScreenFit() == 0, "Sharp", "Stretched");
    set(note[2], p4ScreenFit() == 0 ? "640x480 pixel for pixel, crisp text, dark border round it." : "Fills the screen's height (800x600), smoothed: bigger, slightly soft.");
#elif defined(TIDYOS_XIAO)
    show(2, gSet.vgaOn, "ON", "OFF");
    set(note[2], gSet.vgaOn ? "640x480, 8 colours on D0-D3 + D6. Uses ~7 KB and a little CPU." : "Off: the desktop is only in the browser. D0-D3 + D6 left alone.");
#else
    show(2, gSet.ledOn, "ON", "OFF");
    set(note[2], gSet.ledOn ? "Breathing = ready, flicker = SD card busy. Uses ~2 KB." : "Off: the white LED stays dark. Saves ~2 KB.");
#endif
#if defined(TIDYOS_P4)
    show(3, false, "", p4TouchOk() ? "Set up" : "Not found");
    set(note[3], p4TouchOk() ? "Tap 3 targets so taps land under your finger (also the Touch Setup icon)." : "No touch controller answered at start-up.");
#elif defined(TIDYOS_XIAO)
    show(3, gSet.oledOn, oledChoice(), "OFF");
    set(note[3], std::string(oledChoiceNote()) + (gSet.oledPins && gSet.oledOn && !oledInlineLive() ? ". From the next start." : ""));
#elif defined(TIDYOS_V3)
    show(3, gSet.oledOn, "ON", "OFF");
    set(note[3], gSet.oledOn ? "The board's own screen. Off saves ~10 KB (next start)." : "Off: the board's screen stays dark, ~10 KB saved (next start).");
#else
    show(3, gSet.gpsOn, "ON", "OFF");
    set(note[3], !gSet.gpsOn ? "Off: no GPS search at start-up. Takes effect next start." :
                 rf::gnssRunning() ? "GPS found on the header." : "No GPS found at start-up (or the SD card uses its pins).");
#endif
    show(4, gSet.oledSleep, "ON", "OFF");
#ifdef TIDYOS_P4
    set(note[4], "No OLED on this board: nothing to do.");
    if (0)
#endif
    set(note[4], gSet.oledSleep ? "The board's screen goes off after 5 min (not while music plays). PRG wakes it." : "Off: the board's screen stays on (dims after 30 min).");
    show(5, gSet.cpuGraph, "ON", "OFF");
    set(note[5], gSet.cpuGraph ? "The last 40 s of CPU use, by the clock. Click it for Task Manager." : "Off: no CPU box by the clock.");
    show(6, gSet.tidyPanel, "TidyOS", "Pro");
    set(note[6], gSet.tidyPanel ? "TidyOS's: world time, affirmation, news, stocks, System Info." : "Pro's: field conditions, HF bands, news and stocks above the map.");
#ifndef TIDYOS_P4
    show(7, gSet.eco, "ON", "OFF");
    set(note[7], !gSet.eco ? "Off: always full speed. On: rests when quiet, runs cooler." : ecoActive() ? "Resting now: slower CPU, Wi-Fi naps. Any key or click wakes it." : "Rests after 2 quiet minutes: slower CPU, Wi-Fi naps. Runs cooler.");
#endif
#ifdef TIDYOS_XIAO
    show(8, gSet.btOn, "ON", "OFF");
    set(note[8], gSet.btOn != inputBluetoothOn() ? "Restart to finish switching Bluetooth." :
                 gSet.btOn ? "Bluetooth keyboard + mouse. Off: more memory for Wi-Fi." : "Off: no Bluetooth keyboard or mouse. More memory for Wi-Fi.");
#endif
    char b[80];
    snprintf(b, sizeof(b), "Free memory now: %u KB   (switches are remembered)", (unsigned)(ramFree() / 1024));
    set(mem, b);
  }
};
AppFrame * SwitchesApp::inst = nullptr;

void openSwitches()
{
  if (!SwitchesApp::inst) new SwitchesApp();
  SwitchesApp::inst->open();
}

#include "doodle_app.h"
#include "media_apps.h"
#include "netscan_app.h"
#include "tidy_stream.h"
#include "rf_apps.h"
#include "clock_apps.h"
#include "latch_app.h"
#ifdef TIDYOS_HTML5
#include "web_apps.h"          // HTML Games / HTML Programs (browser edition only)
#endif
#include "gitstore_app.h"

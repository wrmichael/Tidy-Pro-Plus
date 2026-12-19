// ====================================================================== Builder (ESP32-P4 board)
// Make your own little apps, the Visual Basic way: put buttons, labels, text boxes, check boxes, lists,
// picture boxes and timers on a form, double-click one to write what it does in BASIC, press Run.
//   Builder window: the form (drag things to move them, the corner to resize), the properties, Output
//   Code window:    the program, as Subs named after the control and the event (Command1_Click)
//   Run:            the form comes up as a real window; its events call the Subs
// The BASIC is a small Visual Basic: Dim, Const, If / ElseIf / Else / End If (and one-line If), For / Next,
// Do / Loop (While, Until), While / Wend, Select Case, Sub, Function, Exit, End, arrays, MsgBox, InputBox,
// string and maths functions, RGB / QBColor, Debug.Print, and the controls' properties and methods.
// Included by apps.cpp (it uses AppFrame, askFile and TextArea from there).

#include <map>
#include <cmath>
#include <time.h>
#include <algorithm>
#if defined(TIDYOS_P4) || defined(TIDYOS_XIAO)
#define BUILDER_SQLITE 1                                 // SQLite (libraries/Sqlite3Esp32) for the Db... functions (the V4s
                                                         // have too little firmware room: there it waits for SD-card plugins)
#include <sqlite3.h>
#endif

namespace tvb {

// ---------------------------------------------------------------- values
struct VbError { int line; std::string msg; };
struct VbEnd {};                                           // the End statement
[[noreturn]] static void fail(const std::string & m) { throw VbError{ -1, m }; }

static std::string lower(std::string s) { for (auto & c : s) c = tolower((unsigned char)c); return s; }
static std::string numStr(double v)
{
  char b[40];
  if (std::isfinite(v) && v == floor(v) && fabs(v) < 1e15) snprintf(b, sizeof(b), "%lld", (long long)v);
  else snprintf(b, sizeof(b), "%.12g", v);
  return b;
}
static bool numericStr(const std::string & s, double * out = nullptr)
{
  const char * p = s.c_str();
  while (*p == ' ') ++p;
  if (!*p) return false;
  char * e;
  double v = strtod(p, &e);
  while (*e == ' ') ++e;
  if (*e) return false;
  if (out) *out = v;
  return true;
}

struct Val {
  uint8_t kind = 0;                                        // 0 empty, 1 number, 2 text
  double n = 0;
  std::string s;
  Val() {}
  Val(double d) : kind(1), n(d) {}
  Val(int d) : kind(1), n(d) {}
  Val(const std::string & t) : kind(2), s(t) {}
  Val(const char * t) : kind(2), s(t) {}
  bool isStr() const { return kind == 2; }
  std::string text() const { return kind == 2 ? s : kind == 1 ? numStr(n) : std::string(); }
  double num() const {
    if (kind == 1) return n;
    if (kind == 0) return 0;
    double v;
    if (numericStr(s, &v)) return v;
    if (s.empty()) return 0;
    fail("\"" + s.substr(0, 30) + "\" is text, not a number (Val() turns text into a number)");
  }
  bool truth() const { return num() != 0; }
};

// ---------------------------------------------------------------- tokens
enum TT : uint8_t { T_NUM, T_STR, T_ID, T_OP };
struct Tok { TT t; std::string s; double n; Tok(TT t_, std::string s_ = std::string(), double n_ = 0) : t(t_), s(std::move(s_)), n(n_) {} };

static std::vector<Tok> lex(const std::string & line, int lineNo)
{
  std::vector<Tok> out;
  size_t i = 0, n = line.size();
  while (i < n) {
    char c = line[i];
    if (c == ' ' || c == '\t' || c == '\r') { ++i; continue; }
    if (c == '\'') break;                                  // comment
    if (c == '"') {
      std::string s;
      ++i;
      while (i < n) {
        if (line[i] == '"') { if (i + 1 < n && line[i + 1] == '"') { s += '"'; i += 2; continue; } break; }
        s += line[i++];
      }
      if (i >= n) throw VbError{ lineNo, "a text in quotes isn't closed (missing \")" };
      ++i;
      out.push_back({ T_STR, s });
      continue;
    }
    bool prevValue = !out.empty() && (out.back().t != T_OP || out.back().s == ")");
    if (isdigit((unsigned char)c) || (c == '.' && i + 1 < n && isdigit((unsigned char)line[i + 1]) && !prevValue)) {
      char * e;
      double v = strtod(line.c_str() + i, &e);
      i = e - line.c_str();
      while (i < n && strchr("!#%&@", line[i]) && (i + 1 >= n || !isalnum((unsigned char)line[i + 1]))) ++i;   // type marks: 5#, 3&
      out.push_back({ T_NUM, "", v });
      continue;
    }
    if (c == '&' && i + 2 < n && (line[i + 1] == 'H' || line[i + 1] == 'h') && isxdigit((unsigned char)line[i + 2])) {
      i += 2;
      long long v = 0;
      while (i < n && isxdigit((unsigned char)line[i])) { char d = tolower(line[i++]); v = v * 16 + (isdigit((unsigned char)d) ? d - '0' : d - 'a' + 10); }
      if (i < n && line[i] == '&') ++i;
      out.push_back({ T_NUM, "", (double)v });
      continue;
    }
    if (isalpha((unsigned char)c) || c == '_') {
      size_t j = i;
      while (j < n && (isalnum((unsigned char)line[j]) || line[j] == '_')) ++j;
      std::string id = lower(line.substr(i, j - i));
      if (j < n && (line[j] == '$' || line[j] == '%')) ++j;  // Left$, count%
      i = j;
      if (id == "rem" && out.empty()) break;
      out.push_back({ T_ID, id });
      continue;
    }
    std::string op(1, c);
    if (i + 1 < n) {
      std::string two = line.substr(i, 2);
      if (two == "<=" || two == ">=" || two == "<>") op = two;
    }
    if (!strchr("+-*/\\^&=<>(),.;:", c)) throw VbError{ lineNo, std::string("this character isn't BASIC: ") + c };
    out.push_back({ T_OP, op });
    i += op.size();
  }
  return out;
}

// ---------------------------------------------------------------- statements
enum SK : uint8_t { S_PLAIN, S_IF, S_ELSEIF, S_ELSE, S_ENDIF, S_FOR, S_NEXT, S_DO, S_LOOP, S_WHILE, S_WEND, S_SELECT, S_CASE, S_ENDSELECT, S_SUB, S_ENDSUB };
struct Stmt { int line; std::vector<Tok> t; SK k = S_PLAIN; int a = -1, b = -1; int encFor = -1, encDo = -1; };
struct Proc { std::string name; int start = 0, end = 0; std::vector<std::string> params; bool func = false; };
struct Var { Val v; std::vector<Val> arr; bool isArr = false; };
struct ForState { std::string var; double end = 0, step = 1; };
struct Frame { std::map<std::string, Var> loc; std::map<int, ForState> fors; std::string fn; Val ret; };

static bool isId(const Tok & t, const char * s) { return t.t == T_ID && t.s == s; }
static bool isOp(const Tok & t, const char * s) { return t.t == T_OP && t.s == s; }

// what the program asks of the form and its controls
struct Host {
  virtual ~Host() {}
  virtual bool isObject(const std::string & n) = 0;
  virtual Val getProp(const std::string & obj, const std::string & prop, std::vector<Val> & args) = 0;
  virtual void setProp(const std::string & obj, const std::string & prop, const Val & v) = 0;
  virtual Val method(const std::string & obj, const std::string & m, std::vector<Val> & args) = 0;
  virtual void print(const std::string & s) = 0;
};

enum { R_NORMAL, R_RETURN, R_EXITFOR, R_EXITDO };

#ifdef BUILDER_SQLITE
// ---------------------------------------------------------------- SQLite: one open database at a time
static sqlite3 * s_db = nullptr;
static std::vector<std::string> s_cols;                    // the last DbQuery's answer
static std::vector<std::vector<Val>> s_rows;
static const size_t DB_MAX_ROWS = 10000;
static void dbClose() { if (s_db) { sqlite3_close(s_db); s_db = nullptr; } s_cols.clear(); s_rows.clear(); }
static sqlite3 * dbNeed() { if (!s_db) fail("open a database first, like DbOpen \"notes.db\""); return s_db; }
[[noreturn]] static void dbFail() { fail(std::string("SQL: ") + sqlite3_errmsg(s_db)); }
static void dbBind(sqlite3_stmt * st, std::vector<Val> & a, size_t from)
{
  for (size_t i = from; i < a.size(); ++i) {
    int k = (int)(i - from) + 1, rc;
    if (a[i].kind == 0) rc = sqlite3_bind_null(st, k);
    else if (a[i].kind == 2) rc = sqlite3_bind_text(st, k, a[i].s.c_str(), -1, SQLITE_TRANSIENT);
    else {
      double v = a[i].n;
      rc = v == floor(v) && fabs(v) < 9e15 ? sqlite3_bind_int64(st, k, (sqlite3_int64)v) : sqlite3_bind_double(st, k, v);
    }
    if (rc != SQLITE_OK) { sqlite3_finalize(st); dbFail(); }
  }
}
static Val dbValue(sqlite3_stmt * st, int c)
{
  switch (sqlite3_column_type(st, c)) {
    case SQLITE_INTEGER: return Val((double)sqlite3_column_int64(st, c));
    case SQLITE_FLOAT:   return Val(sqlite3_column_double(st, c));
    case SQLITE_TEXT:    return Val(std::string((const char *)sqlite3_column_text(st, c), sqlite3_column_bytes(st, c)));
    case SQLITE_BLOB:    return Val("");
    default:             return Val();                     // NULL: empty
  }
}
#else
static void dbClose() {}
#endif

class Interp {
public:
  std::vector<Stmt> st;
  std::map<std::string, Proc> procs;
  std::map<std::string, Var> globals;
  Host * host = nullptr;
  Frame * fr = nullptr;
  int depth = 0, curLine = 0;
  uint32_t steps = 0, startMs = 0;

  // ---- load: lines -> statements, block matching, Subs
  void load(const std::string & code) {
    st.clear(); procs.clear(); globals.clear();
    std::vector<std::string> lines;
    { std::string cur; for (char c : code) { if (c == '\n') { lines.push_back(cur); cur.clear(); } else cur += c; } lines.push_back(cur); }
    std::string acc; int accLine = 0;
    for (size_t ln = 0; ln < lines.size(); ++ln) {
      std::string L = lines[ln];
      while (!L.empty() && (L.back() == '\r' || L.back() == ' ' || L.back() == '\t')) L.pop_back();
      if (acc.empty()) accLine = ln + 1;
      if (L.size() >= 2 && L.back() == '_' && L[L.size() - 2] == ' ') { acc += L.substr(0, L.size() - 1) + " "; continue; }   // " _" carries on
      acc += L;
      std::vector<Tok> t = lex(acc, accLine);
      acc.clear();
      // split on ':' - but a one-line If keeps the rest of its line
      std::vector<Tok> part;
      bool inlineIf = false;
      for (size_t k = 0; k < t.size(); ++k) {
        if (part.empty() && isId(t[k], "if")) {
          size_t th = k; while (th < t.size() && !isId(t[th], "then")) ++th;
          if (th + 1 < t.size()) inlineIf = true;
        }
        if (isOp(t[k], ":") && !inlineIf) { if (!part.empty()) addStmt(accLine, part); part.clear(); continue; }
        part.push_back(t[k]);
      }
      if (!part.empty()) addStmt(accLine, part);
    }
    match();
  }

  void addStmt(int line, std::vector<Tok> & t) {
    // Private / Public in front of Sub, Function, Const, Dim
    if (t.size() > 1 && (isId(t[0], "private") || isId(t[0], "public") || isId(t[0], "global"))) {
      if (isId(t[1], "sub") || isId(t[1], "function") || isId(t[1], "const") || isId(t[1], "dim")) t.erase(t.begin());
      else t[0].s = "dim";
    }
    Stmt s; s.line = line; s.t = t;
    const std::string & a = t[0].t == T_ID ? t[0].s : std::string();
    const std::string b = t.size() > 1 && t[1].t == T_ID ? t[1].s : std::string();
    if (a == "if") { s.k = isId(t.back(), "then") ? S_IF : S_PLAIN; }
    else if (a == "elseif") s.k = S_ELSEIF;
    else if (a == "else" && b == "if") { s.k = S_ELSEIF; s.t.erase(s.t.begin()); s.t[0].s = "elseif"; }
    else if (a == "else") s.k = S_ELSE;
    else if (a == "endif" || (a == "end" && b == "if")) s.k = S_ENDIF;
    else if (a == "end" && (b == "sub" || b == "function")) s.k = S_ENDSUB;
    else if (a == "end" && b == "select") s.k = S_ENDSELECT;
    else if (a == "for") s.k = S_FOR;
    else if (a == "next") s.k = S_NEXT;
    else if (a == "do") s.k = S_DO;
    else if (a == "loop") s.k = S_LOOP;
    else if (a == "while") s.k = S_WHILE;
    else if (a == "wend") s.k = S_WEND;
    else if (a == "select") s.k = S_SELECT;
    else if (a == "case") s.k = S_CASE;
    else if (a == "sub" || a == "function") s.k = S_SUB;
    st.push_back(std::move(s));
  }

  [[noreturn]] void err(int line, const std::string & m) { throw VbError{ line, m }; }

  static std::vector<Val> splitText(const std::string & s, const std::string & d, int limit, int cmp) {
    std::vector<Val> out;
    if (s.empty()) return out;
    if (d.empty()) { out.push_back(Val(s)); return out; }
    std::string hs = cmp == 1 ? lower(s) : s, nd = cmp == 1 ? lower(d) : d;
    size_t from = 0;
    for (;;) {
      if (limit > 0 && (int)out.size() == limit - 1) break;
      size_t p = hs.find(nd, from);
      if (p == std::string::npos) break;
      out.push_back(Val(s.substr(from, p - from)));
      from = p + d.size();
    }
    out.push_back(Val(s.substr(from)));
    return out;
  }

  void match() {
    // each open block: its first statement and, for If / Select, its ElseIf / Else / Case parts
    std::vector<std::vector<int>> stk;
    std::vector<int> fors, dos;
    int curProc = -1;
    auto top = [&]() -> SK { return stk.empty() ? S_PLAIN : st[stk.back()[0]].k; };
    for (int i = 0; i < (int)st.size(); ++i) {
      Stmt & s = st[i];
      s.encFor = fors.empty() ? -1 : fors.back();
      s.encDo = dos.empty() ? -1 : dos.back();
      switch (s.k) {
        case S_SUB: {
          if (curProc >= 0) err(s.line, "a Sub or Function starts before the last one ended (End Sub missing?)");
          if (!stk.empty()) err(s.line, "a Sub can't start inside an If or a loop");
          curProc = i;
          Proc p;
          p.func = isId(s.t[0], "function");
          if (s.t.size() < 2 || s.t[1].t != T_ID) err(s.line, "the Sub needs a name");
          p.name = s.t[1].s;
          p.start = i;
          for (size_t k = 2; k < s.t.size(); ++k) {
            const Tok & t = s.t[k];
            if (t.t != T_ID) continue;
            if (t.s == "byval" || t.s == "byref" || t.s == "optional" || t.s == "paramarray") continue;
            if (t.s == "as") { ++k; continue; }
            if (isOp(s.t[k - 1], "=")) continue;
            p.params.push_back(t.s);
          }
          if (procs.count(p.name)) err(s.line, "there are two Subs called " + s.t[1].s);
          procs[p.name] = p;
          break;
        }
        case S_ENDSUB:
          if (curProc < 0) err(s.line, "End Sub without a Sub");
          if (!stk.empty()) err(st[stk.back()[0]].line, blockName(top()) + " isn't closed before End Sub");
          procs[st[curProc].t[1].s].end = i;
          st[curProc].a = i;
          curProc = -1;
          break;
        case S_IF: case S_FOR: case S_DO: case S_WHILE: case S_SELECT:
          stk.push_back({ i });
          if (s.k == S_FOR) fors.push_back(i);
          if (s.k == S_DO || s.k == S_WHILE) dos.push_back(i);
          break;
        case S_ELSEIF: case S_ELSE:
          if (top() != S_IF) err(s.line, std::string(s.k == S_ELSE ? "Else" : "ElseIf") + " without a block If (an If ... Then with nothing after Then)");
          if (st[stk.back().back()].k == S_ELSE) err(s.line, "nothing can come after Else in an If");
          st[stk.back().back()].a = i;
          stk.back().push_back(i);
          break;
        case S_ENDIF:
          if (top() != S_IF) err(s.line, "End If without an If");
          st[stk.back().back()].a = i;
          for (int m : stk.back()) st[m].b = i;
          stk.pop_back();
          break;
        case S_CASE:
          if (top() != S_SELECT) err(s.line, "Case without a Select Case");
          st[stk.back().back()].a = i;
          stk.back().push_back(i);
          break;
        case S_ENDSELECT:
          if (top() != S_SELECT) err(s.line, "End Select without a Select Case");
          st[stk.back().back()].a = i;
          for (int m : stk.back()) st[m].b = i;
          stk.pop_back();
          break;
        case S_NEXT:
          if (top() != S_FOR) err(s.line, "Next without a For");
          s.a = stk.back()[0]; st[s.a].a = i; stk.pop_back(); fors.pop_back();
          break;
        case S_LOOP:
          if (top() != S_DO) err(s.line, "Loop without a Do");
          s.a = stk.back()[0]; st[s.a].a = i; stk.pop_back(); dos.pop_back();
          break;
        case S_WEND:
          if (top() != S_WHILE) err(s.line, "Wend without a While");
          s.a = stk.back()[0]; st[s.a].a = i; stk.pop_back(); dos.pop_back();
          break;
        default: break;
      }
    }
    if (!stk.empty()) err(st[stk.back()[0]].line, blockName(top()) + " isn't closed");
    if (curProc >= 0) err(st[curProc].line, "this Sub has no End Sub");
  }
  static std::string blockName(SK k) {
    switch (k) {
      case S_IF: case S_ELSEIF: case S_ELSE: return "this If (End If missing?)";
      case S_FOR: return "this For (Next missing?)";
      case S_DO: return "this Do (Loop missing?)";
      case S_WHILE: return "this While (Wend missing?)";
      default: return "this Select Case (End Select missing?)";
    }
  }

  // ---- running
  void tick() {
    if ((++steps & 1023) == 0 && millis() - startMs > 8000)
      fail("it ran for 8 seconds without finishing (an endless loop?), so the program was stopped");
  }

  // the statements outside any Sub: Dim, Const and so on, once at the start
  void runGlobals() {
    startMs = millis();
    fr = nullptr;
    for (int i = 0; i < (int)st.size(); ++i) {
      if (st[i].k == S_SUB) { i = st[i].a; continue; }
      curLine = st[i].line;
      if (st[i].k != S_PLAIN) err(st[i].line, "only Dim, Const and the like can go outside a Sub (put this inside one)");
      exec(st[i].t, 0, st[i].t.size(), i);
    }
  }

  bool has(const std::string & name) { return procs.count(lower(name)) > 0; }
  int paramCount(const std::string & name) { auto it = procs.find(lower(name)); return it == procs.end() ? 0 : it->second.params.size(); }

  Val callProc(const Proc & p, std::vector<Val> & args) {
#ifdef TIDYOS_P4
    if (depth > 60) fail("too many Subs calling Subs (one keeps calling itself?)");
#else
    if (depth > 30) fail("too many Subs calling Subs (one keeps calling itself?)");                   // (a smaller stack)
#endif
    Frame f;
    for (size_t i = 0; i < p.params.size(); ++i) f.loc[p.params[i]].v = i < args.size() ? args[i] : Val();
    if (p.func) f.fn = p.name;
    Frame * saved = fr;
    int savedLine = curLine;
    fr = &f;
    ++depth;
    try { body(p.start + 1, p.end); }
    catch (...) { --depth; fr = saved; throw; }
    --depth;
    fr = saved;
    curLine = savedLine;
    return f.ret;
  }

  void body(int from, int to) {
    int pc = from;
    while (pc < to) {
      tick();
      Stmt & s = st[pc];
      curLine = s.line;
      switch (s.k) {
        case S_IF: pc = cond(s.t, 1, thenAt(s.t), s.line) ? pc + 1 : chain(s.a); break;
        case S_ELSEIF: case S_ELSE: pc = s.b + 1; break;         // the part before ran: done with this If
        case S_ENDIF: ++pc; break;
        case S_FOR: {
          // For v = a To b [Step c]
          if (s.t.size() < 4 || s.t[1].t != T_ID || !isOp(s.t[2], "=")) err(s.line, "write it as: For i = 1 To 10");
          int toAt = find(s.t, 3, "to");
          if (toAt < 0) err(s.line, "the For needs To (For i = 1 To 10)");
          int stepAt = find(s.t, toAt + 1, "step");
          Val a = eval(s.t, 3, toAt);
          Val b = eval(s.t, toAt + 1, stepAt < 0 ? s.t.size() : stepAt);
          double step = stepAt < 0 ? 1 : eval(s.t, stepAt + 1, s.t.size()).num();
          ForState fs; fs.var = s.t[1].s; fs.end = b.num(); fs.step = step;
          assign(fs.var, Val(a.num()));
          double v = a.num();
          fors()[pc] = fs;
          pc = (step >= 0 ? v <= fs.end : v >= fs.end) ? pc + 1 : s.a + 1;
          break;
        }
        case S_NEXT: {
          ForState & fs = fors()[s.a];
          double v = readVar(fs.var).num() + fs.step;
          assign(fs.var, Val(v));
          pc = (fs.step >= 0 ? v <= fs.end : v >= fs.end) ? s.a + 1 : pc + 1;
          break;
        }
        case S_DO: case S_WHILE: {
          bool go = true;
          if (s.k == S_WHILE) go = cond(s.t, 1, s.t.size(), s.line);
          else if (s.t.size() > 1) {
            if (isId(s.t[1], "while")) go = cond(s.t, 2, s.t.size(), s.line);
            else if (isId(s.t[1], "until")) go = !cond(s.t, 2, s.t.size(), s.line);
            else err(s.line, "after Do comes While or Until");
          }
          pc = go ? pc + 1 : s.a + 1;
          break;
        }
        case S_LOOP: {
          if (s.t.size() > 1) {
            bool again;
            if (isId(s.t[1], "while")) again = cond(s.t, 2, s.t.size(), s.line);
            else if (isId(s.t[1], "until")) again = !cond(s.t, 2, s.t.size(), s.line);
            else err(s.line, "after Loop comes While or Until");
            pc = again ? s.a : pc + 1;
          } else pc = s.a;
          break;
        }
        case S_WEND: pc = s.a; break;
        case S_SELECT: {
          if (s.t.size() < 3 || !isId(s.t[1], "case")) err(s.line, "write it as: Select Case x");
          Val v = eval(s.t, 2, s.t.size());
          int j = s.a;
          pc = -1;
          while (st[j].k == S_CASE) {
            if (caseMatch(st[j], v)) { pc = j + 1; break; }
            j = st[j].a;
          }
          if (pc < 0) pc = j + 1;                               // (End Select)
          break;
        }
        case S_CASE: pc = s.b + 1; break;
        case S_ENDSELECT: ++pc; break;
        case S_SUB: err(s.line, "a Sub can't go inside another Sub (End Sub missing?)");
        case S_ENDSUB: return;
        default: {
          int r = exec(s.t, 0, s.t.size(), pc);
          if (r == R_RETURN) return;
          if (r == R_EXITFOR) { if (s.encFor < 0) err(s.line, "Exit For outside a For"); pc = st[s.encFor].a + 1; break; }
          if (r == R_EXITDO) { if (s.encDo < 0) err(s.line, "Exit Do outside a Do"); pc = st[s.encDo].a + 1; break; }
          ++pc;
        }
      }
    }
  }
  std::map<int, ForState> & fors() { static std::map<int, ForState> g; return fr ? fr->fors : g; }

  static int thenAt(const std::vector<Tok> & t) { for (size_t i = 0; i < t.size(); ++i) if (isId(t[i], "then")) return i; return t.size(); }
  static int find(const std::vector<Tok> & t, int from, const char * kw) {
    int depthP = 0;
    for (int i = from; i < (int)t.size(); ++i) {
      if (isOp(t[i], "(")) ++depthP; else if (isOp(t[i], ")")) --depthP;
      else if (depthP == 0 && isId(t[i], kw)) return i;
    }
    return -1;
  }
  bool cond(const std::vector<Tok> & t, int a, int b, int line) {
    if (a >= b) err(line, "a condition is missing");
    return eval(t, a, b).truth();
  }
  int chain(int j) {                                       // an If was false: find the part that runs
    while (true) {
      Stmt & c = st[j];
      curLine = c.line;
      if (c.k == S_ELSEIF) { if (cond(c.t, 1, thenAt(c.t), c.line)) return j + 1; j = c.a; continue; }
      return j + 1;                                        // Else or End If
    }
  }
  bool caseMatch(Stmt & c, const Val & v) {
    if (c.t.size() >= 2 && isId(c.t[1], "else")) return true;
    int i = 1, n = c.t.size();
    while (i < n) {
      int e = i, d = 0;
      while (e < n && !(d == 0 && isOp(c.t[e], ","))) { if (isOp(c.t[e], "(")) ++d; else if (isOp(c.t[e], ")")) --d; ++e; }
      bool hit;
      if (isId(c.t[i], "is") && i + 1 < e) {
        std::string op = c.t[i + 1].s;
        Val w = eval(c.t, i + 2, e);
        hit = compare(v, w, op);
      } else {
        int to = find(c.t, i, "to");
        if (to >= 0 && to < e) hit = compare(v, eval(c.t, i, to), ">=") && compare(v, eval(c.t, to + 1, e), "<=");
        else hit = compare(v, eval(c.t, i, e), "=");
      }
      if (hit) return true;
      i = e + 1;
    }
    return false;
  }

  // ---- variables
  Var * findVar(const std::string & n) {
    if (fr) { auto it = fr->loc.find(n); if (it != fr->loc.end()) return &it->second; }
    auto g = globals.find(n);
    return g == globals.end() ? nullptr : &g->second;
  }
  Var & varW(const std::string & n) {
    Var * v = findVar(n);
    if (v) return *v;
    return fr ? fr->loc[n] : globals[n];
  }
  Val readVar(const std::string & n) { Var * v = findVar(n); return v ? v->v : Val(); }
  void assign(const std::string & n, const Val & v) {
    if (fr && !fr->fn.empty() && n == fr->fn && !findVar(n)) { fr->ret = v; return; }   // a Function's answer
    if (host && host->isObject(n)) fail(n + " is a control: set one of its properties, like " + n + ".Caption = ...");
    Var & x = varW(n);
    if (x.isArr) fail(n + " is a list (array): give the number in brackets, like " + n + "(1) = ...");
    x.v = v;
  }

  // ---- one simple statement (tokens a..b); stmtIdx for messages
  int exec(const std::vector<Tok> & t, int a, int b, int stmtIdx) {
    if (a >= b) return R_NORMAL;
    const Tok & f = t[a];
    if (f.t != T_ID) fail("a statement can't start with " + (f.t == T_OP ? f.s : std::string("a number or text")));
    const std::string & k = f.s;
    if (k == "dim" || k == "redim" || k == "static") { dim(t, a + 1, b, k == "redim"); return R_NORMAL; }
    if (k == "const") {
      int i = a + 1;
      while (i < b) {
        if (t[i].t != T_ID) fail("Const needs a name: Const MAX = 10");
        std::string nm = t[i].s; ++i;
        if (i < b && isId(t[i], "as")) i += 2;
        if (i >= b || !isOp(t[i], "=")) fail("Const needs = and a value");
        int e = i + 1, d = 0;
        while (e < b && !(d == 0 && isOp(t[e], ","))) { if (isOp(t[e], "(")) ++d; else if (isOp(t[e], ")")) --d; ++e; }
        varW(nm).v = eval(t, i + 1, e);
        i = e + 1;
      }
      return R_NORMAL;
    }
    if (k == "let" || k == "set") return exec(t, a + 1, b, stmtIdx);
    if (k == "if") {                                       // one-line If x Then a [Else b]
      int th = a; while (th < b && !isId(t[th], "then")) ++th;
      if (th >= b) fail("the If needs Then");
      int el = -1;
      for (int i = th + 1; i < b; ++i) if (isId(t[i], "else")) { el = i; break; }
      bool yes = cond(t, a + 1, th, curLine);
      return yes ? seq(t, th + 1, el < 0 ? b : el, stmtIdx) : (el < 0 ? R_NORMAL : seq(t, el + 1, b, stmtIdx));
    }
    if (k == "exit") {
      std::string w = a + 1 < b && t[a + 1].t == T_ID ? t[a + 1].s : "";
      if (w == "sub" || w == "function") return R_RETURN;
      if (w == "for") return R_EXITFOR;
      if (w == "do" || w == "while") return R_EXITDO;
      fail("Exit what? Exit Sub, Exit Function, Exit For or Exit Do");
    }
    if (k == "end" && a + 1 == b) throw VbEnd();
    if (k == "unload") throw VbEnd();
    if (k == "stop") throw VbEnd();
    if (k == "randomize") { randomSeed(a + 1 < b ? (uint32_t)eval(t, a + 1, b).num() : esp_random()); return R_NORMAL; }
    if (k == "beep" || k == "doevents" || k == "option") return R_NORMAL;
    if (k == "print") { host->print(printList(t, a + 1, b)); return R_NORMAL; }
    if (k == "call") {
      if (a + 1 >= b || t[a + 1].t != T_ID) fail("Call needs a Sub's name");
      return exec(t, a + 1, b, stmtIdx);
    }
    // obj.member ...
    if (a + 2 < b && isOp(t[a + 1], ".") && t[a + 2].t == T_ID && (host->isObject(k) || k == "debug")) {
      std::string m = t[a + 2].s;
      int i = a + 3;
      if (k == "debug") {
        if (m != "print") fail("Debug can only Print");
        host->print(printList(t, i, b));
        return R_NORMAL;
      }
      // property = value, or property(i) = value
      int eq = -1;
      if (i < b && isOp(t[i], "=")) eq = i;
      else if (i < b && isOp(t[i], "(")) { int c = close(t, i, b); if (c + 1 < b && isOp(t[c + 1], "=")) eq = c + 1; }
      if (eq >= 0) { host->setProp(k, m, eval(t, eq + 1, b)); return R_NORMAL; }
      std::vector<Val> args;
      if (m == "pset" || m == "line" || m == "circle") gfxArgs(t, i, b, args);
      else if (m == "print") args.push_back(Val(printList(t, i, b)));
      else argList(t, i, b, args);
      host->method(k, m, args);
      return R_NORMAL;
    }
    // parts = Split(text [, delimiter [, limit [, compare]]]): makes parts a list
    if (a + 3 < b && isOp(t[a + 1], "=") && isId(t[a + 2], "split") && isOp(t[a + 3], "(") && !procs.count("split") && close(t, a + 3, b) == b - 1) {
      std::vector<Val> args;
      argList(t, a + 3, b, args);
      if (args.empty()) fail("Split needs the text, like parts = Split(s, \",\")");
      if (host && host->isObject(k)) fail(k + " is a control: Split goes into a variable, like parts = Split(s, \",\")");
      Var & v = varW(k);
      v.isArr = true; v.v = Val();
      v.arr = splitText(args[0].text(), args.size() > 1 ? args[1].text() : std::string(" "),
                        args.size() > 2 ? (int)args[2].num() : -1, args.size() > 3 ? (int)args[3].num() : 0);
      return R_NORMAL;
    }
    // x = value / x(i) = value
    if (a + 1 < b && isOp(t[a + 1], "=")) { assign(k, eval(t, a + 2, b)); return R_NORMAL; }
    // Mid(s, start [, length]) = text
    if (k == "mid" && a + 1 < b && isOp(t[a + 1], "(") && !procs.count("mid")) {
      int c = close(t, a + 1, b);
      if (c + 1 < b && isOp(t[c + 1], "=")) {
        if (!(a + 4 < c && t[a + 2].t == T_ID && isOp(t[a + 3], ","))) fail("write it as: Mid(s, 2, 1) = \"x\" (s is a variable)");
        std::string vn = t[a + 2].s;
        std::vector<Val> args;
        argList(t, a + 4, c, args);
        if (args.empty()) fail("Mid needs a start");
        std::string repl = eval(t, c + 2, b).text(), sv = readVar(vn).text();
        int st0 = (int)args[0].num() - 1;
        if (st0 < 0 || st0 >= (int)sv.size()) fail("Mid: start " + numStr(st0 + 1) + " is outside the text (1 to " + numStr(sv.size()) + ")");
        int len = args.size() > 1 && args[1].kind != 0 ? std::max(0, (int)args[1].num()) : (int)repl.size();
        len = std::min({ len, (int)repl.size(), (int)sv.size() - st0 });
        assign(vn, Val(sv.substr(0, st0) + repl.substr(0, len) + sv.substr(st0 + len)));
        return R_NORMAL;
      }
    }
    if (a + 1 < b && isOp(t[a + 1], "(")) {
      int c = close(t, a + 1, b);
      if (c + 1 < b && isOp(t[c + 1], "=")) {
        Var * v = findVar(k);
        if (!v || !v->isArr) fail(k + " isn't a list: Dim it first, like Dim " + k + "(10)");
        int ix = index(*v, eval(t, a + 2, c));
        v->arr[ix] = eval(t, c + 2, b);
        return R_NORMAL;
      }
    }
    // a Sub, or a built-in used as a statement (MsgBox "hi")
    std::vector<Val> args;
    argList(t, a + 1, b, args);
    auto p = procs.find(k);
    if (p != procs.end()) { callProc(p->second, args); return R_NORMAL; }
    Val r;
    if (builtin(k, args, r)) return R_NORMAL;
#ifndef BUILDER_SQLITE
    if (k.compare(0, 2, "db") == 0 && (k == "dbopen" || k == "dbexec" || k == "dbclose")) fail("this board's TidyOS has no SQLite (the P4 and the XIAO have it)");
#endif
    if (a + 1 == b && findVar(k)) fail(k + " on its own doesn't do anything (did you mean " + k + " = something?)");
    fail("there's no Sub called " + k);
  }
  int seq(const std::vector<Tok> & t, int a, int b, int idx) {      // statements split by ':'
    int s = a;
    for (int i = a; i <= b; ++i) {
      if (i == b || isOp(t[i], ":")) {
        int r = exec(t, s, i, idx);
        if (r != R_NORMAL) return r;
        s = i + 1;
      }
    }
    return R_NORMAL;
  }
  void dim(const std::vector<Tok> & t, int a, int b, bool re) {
    int i = a;
    if (i < b && isId(t[i], "preserve")) ++i;
    while (i < b) {
      if (t[i].t != T_ID) fail("Dim needs a name: Dim score");
      std::string nm = t[i].s; ++i;
      Var & v = (fr ? fr->loc[nm] : globals[nm]);
      if (i < b && isOp(t[i], "(")) {
        int c = close(t, i, b);
        int n = c > i + 1 ? (int)eval(t, i + 1, c).num() : 0;
        if (n < 0 || n > 100000) fail("a list can hold 0 to 100000");
        v.isArr = true;
        v.arr.resize(n + 1);
        i = c + 1;
      } else if (!re) { v.isArr = false; v.v = Val(); }
      if (i < b && isId(t[i], "as")) { i += 2; if (i < b && isOp(t[i], "*")) i += 2; }
      if (i < b && isOp(t[i], ",")) ++i;
      else if (i < b) fail("Dim: something unexpected after " + nm);
    }
  }
  static int close(const std::vector<Tok> & t, int open, int b) {
    int d = 0;
    for (int i = open; i < b; ++i) { if (isOp(t[i], "(")) ++d; else if (isOp(t[i], ")") && --d == 0) return i; }
    fail("a bracket isn't closed");
  }
  int index(Var & v, const Val & i) {
    int ix = (int)floor(i.num() + 0.5);
    if (ix < 0 || ix >= (int)v.arr.size()) fail("number " + numStr(ix) + " is outside the list (0 to " + numStr(v.arr.size() - 1) + ")");
    return ix;
  }
  // arguments: (a, b) or a, b
  void argList(const std::vector<Tok> & t, int a, int b, std::vector<Val> & out) {
    if (a >= b) return;
    if (isOp(t[a], "(") && close(t, a, b) == b - 1) { a++; b--; }
    int s = a, d = 0;
    for (int i = a; i <= b; ++i) {
      if (i < b && isOp(t[i], "(")) ++d;
      else if (i < b && isOp(t[i], ")")) --d;
      else if (i == b || (d == 0 && isOp(t[i], ","))) {
        out.push_back(s < i ? eval(t, s, i) : Val());
        s = i + 1;
      }
    }
  }
  // PSet (x, y), c   Line (x1, y1)-(x2, y2), c, BF   Circle (x, y), r, c  (plain x, y lists work too)
  void gfxArgs(const std::vector<Tok> & t, int a, int b, std::vector<Val> & out) {
    int i = a;
    while (i < b) {
      if (isOp(t[i], ",") || isOp(t[i], "-")) { ++i; continue; }
      if (isId(t[i], "b") || isId(t[i], "bf")) { out.push_back(Val(t[i].s)); ++i; continue; }
      if (isOp(t[i], "(")) {
        int c = close(t, i, b);
        int comma = -1, d = 0;
        for (int k = i + 1; k < c; ++k) { if (isOp(t[k], "(")) ++d; else if (isOp(t[k], ")")) --d; else if (d == 0 && isOp(t[k], ",")) { comma = k; break; } }
        if (comma > 0 && (c + 1 >= b || isOp(t[c + 1], ",") || isOp(t[c + 1], "-"))) {
          out.push_back(eval(t, i + 1, comma));
          out.push_back(eval(t, comma + 1, c));
          i = c + 1;
          continue;
        }
      }
      int e = i, d = 0;
      while (e < b && !(d == 0 && isOp(t[e], ","))) { if (isOp(t[e], "(")) ++d; else if (isOp(t[e], ")")) --d; ++e; }
      out.push_back(eval(t, i, e));
      i = e;
    }
  }
  std::string printList(const std::vector<Tok> & t, int a, int b) {
    std::string out;
    int s = a, d = 0;
    for (int i = a; i <= b; ++i) {
      if (i < b && isOp(t[i], "(")) ++d;
      else if (i < b && isOp(t[i], ")")) --d;
      else if (i == b || (d == 0 && (isOp(t[i], ";") || isOp(t[i], ",")))) {
        if (s < i) out += eval(t, s, i).text();
        if (i < b && isOp(t[i], ",")) out += "    ";
        s = i + 1;
      }
    }
    return out;
  }

  // ---- expressions
  struct Cur { const std::vector<Tok> & t; int i, e; };
  Val eval(const std::vector<Tok> & t, int a, int b) {
    if (a >= b) fail("a value is missing");
    Cur c{ t, a, b };
    Val v = orE(c);
    if (c.i < c.e) fail("didn't expect " + (t[c.i].t == T_OP ? "\"" + t[c.i].s + "\"" : t[c.i].t == T_ID ? t[c.i].s : std::string("that")) + " here");
    return v;
  }
  bool at(Cur & c, const char * op) { return c.i < c.e && c.t[c.i].t == T_OP && c.t[c.i].s == op; }
  bool atId(Cur & c, const char * w) { return c.i < c.e && c.t[c.i].t == T_ID && c.t[c.i].s == w; }
  static long long ll(const Val & v) { return (long long)floor(v.num() + 0.5); }
  Val orE(Cur & c) {
    Val v = andE(c);
    while (atId(c, "or") || atId(c, "xor")) { bool x = c.t[c.i].s == "xor"; ++c.i; Val w = andE(c); v = Val((double)(x ? (ll(v) ^ ll(w)) : (ll(v) | ll(w)))); }
    return v;
  }
  Val andE(Cur & c) { Val v = notE(c); while (atId(c, "and")) { ++c.i; Val w = notE(c); v = Val((double)(ll(v) & ll(w))); } return v; }
  Val notE(Cur & c) { if (atId(c, "not")) { ++c.i; return Val((double)~ll(notE(c))); } return cmpE(c); }
  static bool compare(const Val & x, const Val & y, const std::string & op) {
    int r;
    double a = 0, b = 0;
    bool nums;
    if (x.isStr() && y.isStr()) nums = false;                       // two texts: compared as text
    else nums = (!x.isStr() || numericStr(x.s, &a)) && (!y.isStr() || numericStr(y.s, &b));
    if (nums) { a = x.isStr() ? a : x.num(); b = y.isStr() ? b : y.num(); r = a < b ? -1 : a > b ? 1 : 0; }
    else { int q = x.text().compare(y.text()); r = q < 0 ? -1 : q > 0 ? 1 : 0; }
    if (op == "=") return r == 0;
    if (op == "<>") return r != 0;
    if (op == "<") return r < 0;
    if (op == ">") return r > 0;
    if (op == "<=") return r <= 0;
    if (op == ">=") return r >= 0;
    fail("can't compare with " + op);
  }
  Val cmpE(Cur & c) {
    Val v = catE(c);
    while (c.i < c.e && c.t[c.i].t == T_OP) {
      const std::string & o = c.t[c.i].s;
      if (o != "=" && o != "<>" && o != "<" && o != ">" && o != "<=" && o != ">=") break;
      std::string op = o; ++c.i;
      Val w = catE(c);
      v = Val(compare(v, w, op) ? -1 : 0);
    }
    return v;
  }
  Val catE(Cur & c) { Val v = addE(c); while (at(c, "&")) { ++c.i; Val w = addE(c); v = Val(v.text() + w.text()); } return v; }
  Val addE(Cur & c) {
    Val v = modE(c);
    while (at(c, "+") || at(c, "-")) {
      bool plus = c.t[c.i].s == "+"; ++c.i;
      Val w = modE(c);
      bool text = plus && ((v.isStr() && w.isStr()) || (v.isStr() && !numericStr(v.s)) || (w.isStr() && !numericStr(w.s)));
      if (text) v = Val(v.text() + w.text());                       // "a" + "b" joins them, like &
      else v = Val(plus ? v.num() + w.num() : v.num() - w.num());
    }
    return v;
  }
  Val modE(Cur & c) {
    Val v = idivE(c);
    while (atId(c, "mod")) { ++c.i; Val w = idivE(c); long long d = ll(w); if (!d) fail("Mod by zero"); v = Val((double)(ll(v) % d)); }
    return v;
  }
  Val idivE(Cur & c) {
    Val v = mulE(c);
    while (at(c, "\\")) { ++c.i; Val w = mulE(c); long long d = ll(w); if (!d) fail("division by zero"); v = Val((double)(ll(v) / d)); }
    return v;
  }
  Val mulE(Cur & c) {
    Val v = unE(c);
    while (at(c, "*") || at(c, "/")) {
      bool mul = c.t[c.i].s == "*"; ++c.i;
      Val w = unE(c);
      if (mul) v = Val(v.num() * w.num());
      else { if (w.num() == 0) fail("division by zero"); v = Val(v.num() / w.num()); }
    }
    return v;
  }
  Val unE(Cur & c) {
    if (at(c, "-")) { ++c.i; return Val(-unE(c).num()); }
    if (at(c, "+")) { ++c.i; return Val(unE(c).num()); }
    return powE(c);
  }
  Val powE(Cur & c) {
    Val v = prim(c);
    while (at(c, "^")) {
      ++c.i;
      bool neg = false;
      if (at(c, "-")) { neg = true; ++c.i; }
      Val w = prim(c);
      v = Val(pow(v.num(), neg ? -w.num() : w.num()));
    }
    return v;
  }
  void callArgs(Cur & c, std::vector<Val> & args) {        // (a, b, ...) when there are brackets
    if (!at(c, "(")) return;
    int cl = close(c.t, c.i, c.e);
    argList(c.t, c.i + 1, cl, args);
    c.i = cl + 1;
  }
  Val prim(Cur & c) {
    if (c.i >= c.e) fail("a value is missing at the end");
    const Tok & k = c.t[c.i];
    if (k.t == T_NUM) { ++c.i; return Val(k.n); }
    if (k.t == T_STR) { ++c.i; return Val(k.s); }
    if (k.t == T_OP) {
      if (k.s == "(") { int cl = close(c.t, c.i, c.e); Val v = eval(c.t, c.i + 1, cl); c.i = cl + 1; return v; }
      fail("didn't expect \"" + k.s + "\" here");
    }
    std::string n = k.s;
    ++c.i;
    if (n == "true") return Val(-1);
    if (n == "false") return Val(0);
    if (at(c, ".") && c.i + 1 < c.e && c.t[c.i + 1].t == T_ID && host->isObject(n)) {
      std::string m = c.t[c.i + 1].s;
      c.i += 2;
      std::vector<Val> args;
      callArgs(c, args);
      return host->getProp(n, m, args);
    }
    Val cv;
    if (constant(n, cv)) return cv;
    auto p = procs.find(n);
    if (p != procs.end()) {
      std::vector<Val> args;
      callArgs(c, args);
      return callProc(p->second, args);
    }
    if (n == "join" && at(c, "(") && c.i + 2 < c.e && c.t[c.i + 1].t == T_ID && (isOp(c.t[c.i + 2], ")") || isOp(c.t[c.i + 2], ","))) {
      Var * av = findVar(c.t[c.i + 1].s);
      if (!av || !av->isArr) fail(c.t[c.i + 1].s + " isn't a list (Join needs one, like Join(parts, \",\"))");
      int cl = close(c.t, c.i, c.e);
      std::string d = isOp(c.t[c.i + 2], ",") ? eval(c.t, c.i + 3, cl).text() : std::string(" ");
      c.i = cl + 1;
      std::string out;
      for (size_t j = 0; j < av->arr.size(); ++j) { if (j) out += d; out += av->arr[j].text(); }
      return Val(out);
    }
    if ((n == "ubound" || n == "lbound") && at(c, "(") && c.i + 2 < c.e && c.t[c.i + 1].t == T_ID && isOp(c.t[c.i + 2], ")")) {
      Var * av = findVar(c.t[c.i + 1].s);
      if (!av || !av->isArr) fail(c.t[c.i + 1].s + " isn't a list (Dim it like Dim " + c.t[c.i + 1].s + "(10))");
      c.i += 3;
      return Val(n == "lbound" ? 0.0 : (double)av->arr.size() - 1);
    }
    Var * v = findVar(n);
    if (v && v->isArr) {
      if (!at(c, "(")) fail(n + " is a list: say which one, like " + n + "(1)");
      int cl = close(c.t, c.i, c.e);
      Val ix = eval(c.t, c.i + 1, cl);
      c.i = cl + 1;
      return v->arr[index(*v, ix)];
    }
    if (v) return v->v;
    std::vector<Val> args;
    bool br = at(c, "(");
    callArgs(c, args);
    Val r;
    if (builtin(n, args, r)) return r;
#ifndef BUILDER_SQLITE
    if (n.compare(0, 2, "db") == 0 && (n == "dbquery" || n == "dbfield" || n == "dbrows" || n == "dbcols" || n == "dbcolname" || n == "dblastid"))
      fail("this board's TidyOS has no SQLite (the P4 and the XIAO have it)");
#endif
    if (br) fail("there's no function called " + n);
    if (host->isObject(n)) fail(n + " is a control: use one of its properties, like " + n + ".Caption");
    if (fr && n == fr->fn) return fr->ret;
    return Val();                                          // a variable not set yet: empty
  }

  bool constant(const std::string & n, Val & v) {
    static const struct { const char * n; double v; } K[] = {
      { "vbblack", 0x000000 }, { "vbred", 0x0000FF }, { "vbgreen", 0x00FF00 }, { "vbyellow", 0x00FFFF }, { "vbblue", 0xFF0000 },
      { "vbmagenta", 0xFF00FF }, { "vbcyan", 0xFFFF00 }, { "vbwhite", 0xFFFFFF },
      { "vbokonly", 0 }, { "vbokcancel", 1 }, { "vbyesnocancel", 3 }, { "vbyesno", 4 },
      { "vbcritical", 16 }, { "vbquestion", 32 }, { "vbexclamation", 48 }, { "vbinformation", 64 },
      { "vbok", 1 }, { "vbcancel", 2 }, { "vbyes", 6 }, { "vbno", 7 }, { "vbchecked", 1 }, { "vbunchecked", 0 },
      { "pi", M_PI }, { "vbbinarycompare", 0 }, { "vbtextcompare", 1 },
    };
    for (auto & k : K) if (n == k.n) { v = Val(k.v); return true; }
    if (n == "vbcrlf" || n == "vbnewline" || n == "vblf" || n == "vbcr") { v = Val("\n"); return true; }
    if (n == "vbtab") { v = Val("    "); return true; }
    return false;
  }

  bool builtin(const std::string & n, std::vector<Val> & a, Val & r) {
    auto need = [&](size_t k) { if (a.size() < k) fail(n + " needs " + numStr(k) + (k == 1 ? " value" : " values")); };
    auto S = [&](size_t i) { return i < a.size() ? a[i].text() : std::string(); };
    auto N = [&](size_t i) { return i < a.size() ? a[i].num() : 0.0; };
    if (n == "msgbox") {
      need(1);
      int flags = (int)N(1);
      std::string title = a.size() > 2 ? S(2) : "Builder";
      uiMessageBoxIcon ic = (flags & 0x70) == 16 ? uiMessageBoxIcon::Error : (flags & 0x70) == 32 ? uiMessageBoxIcon::Question :
                            (flags & 0x70) == 48 ? uiMessageBoxIcon::Warning : uiMessageBoxIcon::Info;
      int kind = flags & 7;
      std::string msg = S(0);
      for (auto & ch : msg) if (ch == '\n') ch = ' ';
      uiMessageBoxResult res;
      if (kind == 1) res = gApp->messageBox(title.c_str(), msg.c_str(), "OK", "Cancel", nullptr, ic);
      else if (kind == 4) res = gApp->messageBox(title.c_str(), msg.c_str(), "Yes", "No", nullptr, ic);
      else if (kind == 3) res = gApp->messageBox(title.c_str(), msg.c_str(), "Yes", "No", "Cancel", ic);
      else res = gApp->messageBox(title.c_str(), msg.c_str(), "OK", nullptr, nullptr, ic);
      int b = res == uiMessageBoxResult::Button1 ? 1 : res == uiMessageBoxResult::Button2 ? 2 : res == uiMessageBoxResult::Button3 ? 3 : 0;
      r = Val(kind == 1 ? (b == 1 ? 1 : 2) : kind == 4 ? (b == 1 ? 6 : 7) : kind == 3 ? (b == 1 ? 6 : b == 2 ? 7 : 2) : 1);
      startMs = millis();                                  // (time spent reading doesn't count as running)
      return true;
    }
    if (n == "inputbox") {
      need(1);
      char buf[256];
      snprintf(buf, sizeof(buf), "%s", S(2).c_str());
      std::string title = a.size() > 1 && !S(1).empty() ? S(1) : "Builder";
      auto res = gApp->inputBox(title.c_str(), S(0).c_str(), buf, sizeof(buf) - 1, "OK", "Cancel");
      r = Val(res == uiMessageBoxResult::Button1 ? std::string(buf) : std::string());
      startMs = millis();
      return true;
    }
    if (n == "abs") { need(1); r = Val(fabs(N(0))); return true; }
    if (n == "sqr") { need(1); if (N(0) < 0) fail("Sqr of a number below 0"); r = Val(sqrt(N(0))); return true; }
    if (n == "sin") { need(1); r = Val(sin(N(0))); return true; }
    if (n == "cos") { need(1); r = Val(cos(N(0))); return true; }
    if (n == "tan") { need(1); r = Val(tan(N(0))); return true; }
    if (n == "atn") { need(1); r = Val(atan(N(0))); return true; }
    if (n == "exp") { need(1); r = Val(exp(N(0))); return true; }
    if (n == "log") { need(1); if (N(0) <= 0) fail("Log of a number 0 or below"); r = Val(log(N(0))); return true; }
    if (n == "int") { need(1); r = Val(floor(N(0))); return true; }
    if (n == "fix") { need(1); r = Val(trunc(N(0))); return true; }
    if (n == "sgn") { need(1); r = Val(N(0) > 0 ? 1 : N(0) < 0 ? -1 : 0); return true; }
    if (n == "round") { need(1); double m = pow(10, N(1)); r = Val(round(N(0) * m) / m); return true; }
    if (n == "cint" || n == "clng") { need(1); r = Val(floor(N(0) + 0.5)); return true; }
    if (n == "cdbl" || n == "csng" || n == "val") {
      need(1);
      if (n == "val") { r = Val(atof(S(0).c_str())); return true; }
      r = Val(N(0)); return true;
    }
    if (n == "cstr") { need(1); r = Val(S(0)); return true; }
    if (n == "str") { need(1); double v = N(0); r = Val((v >= 0 ? " " : "") + numStr(v)); return true; }
    if (n == "rnd") { r = Val((double)(esp_random() >> 8) / 16777216.0); return true; }
    if (n == "len") { need(1); r = Val((double)S(0).size()); return true; }
    if (n == "left") { need(2); int k = imax(0, (int)N(1)); r = Val(S(0).substr(0, k)); return true; }
    if (n == "right") { need(2); std::string s = S(0); int k = imax(0, imin((int)s.size(), (int)N(1))); r = Val(s.substr(s.size() - k)); return true; }
    if (n == "mid") {
      need(2);
      std::string s = S(0);
      int st0 = (int)N(1) - 1;
      if (st0 < 0) fail("Mid starts at 1");
      if (st0 >= (int)s.size()) { r = Val(""); return true; }
      r = Val(a.size() > 2 ? s.substr(st0, imax(0, (int)N(2))) : s.substr(st0));
      return true;
    }
    if (n == "ucase") { need(1); std::string s = S(0); for (auto & ch : s) ch = toupper((unsigned char)ch); r = Val(s); return true; }
    if (n == "lcase") { need(1); r = Val(lower(S(0))); return true; }
    if (n == "trim" || n == "ltrim" || n == "rtrim") {
      need(1);
      std::string s = S(0);
      if (n != "rtrim") s.erase(0, s.find_first_not_of(' ') == std::string::npos ? s.size() : s.find_first_not_of(' '));
      if (n != "ltrim") { while (!s.empty() && s.back() == ' ') s.pop_back(); }
      r = Val(s); return true;
    }
    if (n == "instr") {                                   // InStr([start,] text, find [, compare])
      need(2);
      int from = 0; std::string h, nd;
      if (a.size() >= 3) { from = imax(0, (int)N(0) - 1); h = S(1); nd = S(2); } else { h = S(0); nd = S(1); }
      if (a.size() >= 4 && (int)N(3) == 1) { h = lower(h); nd = lower(nd); }
      size_t p = from > (int)h.size() ? std::string::npos : h.find(nd, from);
      r = Val(p == std::string::npos ? 0.0 : (double)(p + 1)); return true;
    }
    if (n == "instrrev") {                                // InStrRev(text, find [, start [, compare]])
      need(2);
      std::string h = S(0), nd = S(1);
      int st = a.size() > 2 && a[2].kind != 0 ? (int)N(2) : -1;
      if (st == -1) st = h.size();
      if (st < 1 && !h.empty()) fail("InStrRev: start is 1 or more (or -1 for the end)");
      if (a.size() > 3 && (int)N(3) == 1) { h = lower(h); nd = lower(nd); }
      if (st > (int)h.size()) { r = Val(0); return true; }
      if (nd.empty()) { r = Val(st); return true; }
      size_t p = h.substr(0, st).rfind(nd);
      r = Val(p == std::string::npos ? 0.0 : (double)(p + 1)); return true;
    }
    if (n == "replace") {                                 // Replace(text, find, with [, start [, count [, compare]]])
      need(3);
      std::string s = S(0), f = S(1), w = S(2);
      int st = a.size() > 3 && a[3].kind != 0 ? (int)N(3) : 1;
      int cnt = a.size() > 4 && a[4].kind != 0 ? (int)N(4) : -1;
      bool ci = a.size() > 5 && (int)N(5) == 1;
      if (st < 1) fail("Replace: start is 1 or more");
      s = (size_t)(st - 1) < s.size() ? s.substr(st - 1) : std::string();
      if (f.empty() || cnt == 0) { r = Val(s); return true; }
      std::string hs = ci ? lower(s) : s, nd = ci ? lower(f) : f, out;
      size_t from = 0;
      while (cnt != 0) {
        size_t p = hs.find(nd, from);
        if (p == std::string::npos) break;
        out += s.substr(from, p - from) + w;
        from = p + f.size();
        if (cnt > 0) --cnt;
      }
      r = Val(out + s.substr(from)); return true;
    }
    if (n == "strreverse") { need(1); std::string s = S(0); std::reverse(s.begin(), s.end()); r = Val(s); return true; }
    if (n == "strcomp") {
      need(2);
      std::string x = S(0), y = S(1);
      if (a.size() > 2 && (int)N(2) == 1) { x = lower(x); y = lower(y); }
      int q = x.compare(y);
      r = Val(q < 0 ? -1 : q > 0 ? 1 : 0); return true;
    }
    if (n == "oct") { need(1); char b[32]; snprintf(b, sizeof(b), "%llo", (unsigned long long)(long long)N(0)); r = Val(b); return true; }
    if (n == "split") fail("Split makes a list: put it in a variable on its own, like parts = Split(s, \",\")");
    if (n == "join") fail("Join needs a list's name, like Join(parts, \",\")");
    if (n == "readfile") {                                // ReadFile(name), or ReadFile("") to pick one
      std::string p = a.empty() ? std::string() : S(0);
      while (!p.empty() && p.back() == ' ') p.pop_back();
      while (!p.empty() && p[0] == ' ') p.erase(0, 1);
      std::string shown = p;
      if (p.empty()) {
        p = askFile("Open a file", "Open", "", documentsDir());
        startMs = millis();                               // (time spent choosing doesn't count as running)
        if (p.empty()) { r = Val(""); return true; }
        shown = p;
      } else if (p[0] != '/') p = documentsDir() + "/" + p;
      FILE * f = fopen(p.c_str(), "rb");
      if (!f) fail("ReadFile: can't find " + shown);
      fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
      if (sz > 1024 * 1024) { fclose(f); fail("ReadFile: " + shown + " is bigger than 1 MB"); }
      std::string t(sz > 0 ? sz : 0, 0);
      size_t got = sz > 0 ? fread(&t[0], 1, sz, f) : 0;
      fclose(f);
      t.resize(got);
      r = Val(t); return true;
    }
    if (n == "writefile") {                               // WriteFile name, text
      if (a.size() < 2) fail("WriteFile needs a file name and the text, like WriteFile \"log.txt\", t");
      std::string p = S(0);
      if (p.empty()) fail("WriteFile needs a file name");
      if (p[0] != '/') p = documentsDir() + "/" + p;
      std::string t = S(1);
      if (!writeFileWith(p.c_str(), [&](RSink & o) { o.put(t); })) fail("WriteFile: couldn't write " + S(0));
      r = Val(-1); return true;
    }
    if (n == "chr" || n == "chrw") { need(1); r = Val(std::string(1, (char)(int)N(0))); return true; }
    if (n == "asc" || n == "ascw") { need(1); std::string s = S(0); if (s.empty()) fail("Asc of empty text"); r = Val((double)(uint8_t)s[0]); return true; }
    if (n == "space") { need(1); r = Val(std::string(imax(0, imin(1000, (int)N(0))), ' ')); return true; }
    if (n == "string") { need(2); std::string ch = a[1].isStr() ? S(1).substr(0, 1) : std::string(1, (char)(int)N(1)); r = Val(std::string(imax(0, imin(1000, (int)N(0))), ch.empty() ? ' ' : ch[0])); return true; }
    if (n == "hex") { need(1); char b[24]; snprintf(b, sizeof(b), "%llX", (long long)N(0)); r = Val(b); return true; }
    if (n == "isnumeric") { need(1); r = Val(!a[0].isStr() || numericStr(a[0].s) ? -1 : 0); return true; }
    if (n == "iif") { need(3); r = a[0].truth() ? a[1] : a[2]; return true; }
    if (n == "rgb") { need(3); auto cl = [](double v) { return (long)imax(0, imin(255, (int)v)); }; r = Val((double)(cl(N(0)) | cl(N(1)) << 8 | cl(N(2)) << 16)); return true; }
    if (n == "qbcolor") {
      need(1);
      static const uint32_t QB[16] = { 0x000000, 0x800000, 0x008000, 0x808000, 0x000080, 0x800080, 0x008080, 0xC0C0C0,
                                       0x808080, 0xFF0000, 0x00FF00, 0xFFFF00, 0x0000FF, 0xFF00FF, 0x00FFFF, 0xFFFFFF };
      r = Val((double)QB[(int)N(0) & 15]); return true;
    }
    if (n == "ubound" || n == "lbound") {
      if (a.size() < 1) fail(n + " needs a list");
      fail(n + ": give the list's name on its own, like UBound(scores)");
    }
    if (n == "timer") { time_t t = time(nullptr); struct tm lt; localtime_r(&t, &lt); r = Val(lt.tm_hour * 3600 + lt.tm_min * 60 + lt.tm_sec + (millis() % 1000) / 1000.0); return true; }
    if (n == "now" || n == "time" || n == "date") {
      time_t t = time(nullptr); struct tm lt; localtime_r(&t, &lt);
      char b[40];
      if (n == "time") strftime(b, sizeof(b), "%H:%M:%S", &lt);
      else if (n == "date") strftime(b, sizeof(b), "%m/%d/%Y", &lt);
      else strftime(b, sizeof(b), "%m/%d/%Y %H:%M:%S", &lt);
      r = Val(b); return true;
    }
    if (n == "format") {
      need(1);
      std::string f = S(1);
      if (f.empty()) { r = Val(S(0)); return true; }
      size_t dot = f.find('.');
      int dec = 0;
      if (dot != std::string::npos) for (size_t i = dot + 1; i < f.size() && (f[i] == '0' || f[i] == '#'); ++i) ++dec;
      char b[48]; snprintf(b, sizeof(b), "%.*f", dec, N(0));
      r = Val(b); return true;
    }
#ifdef BUILDER_SQLITE
    if (n == "dbopen") {
      need(1);
      std::string p = S(0);
      if (p.empty()) fail("DbOpen needs a file name, like DbOpen \"notes.db\"");
      if (p[0] != '/') p = documentsDir() + "/" + p;
      dbClose();
      if (sqlite3_open(p.c_str(), &s_db) != SQLITE_OK) { std::string m = s_db ? sqlite3_errmsg(s_db) : "out of memory"; dbClose(); fail("DbOpen " + S(0) + ": " + m); }
      r = Val(-1); return true;
    }
    if (n == "dbclose") { dbClose(); r = Val(0); return true; }
    if (n == "dbexec") {
      need(1);
      sqlite3 * d = dbNeed();
      if (a.size() == 1) { if (sqlite3_exec(d, S(0).c_str(), nullptr, nullptr, nullptr) != SQLITE_OK) dbFail(); }
      else {
        sqlite3_stmt * st;
        if (sqlite3_prepare_v2(d, S(0).c_str(), -1, &st, nullptr) != SQLITE_OK) dbFail();
        dbBind(st, a, 1);
        int rc;
        while ((rc = sqlite3_step(st)) == SQLITE_ROW) {}
        sqlite3_finalize(st);
        if (rc != SQLITE_DONE) dbFail();
      }
      r = Val((double)sqlite3_changes(d)); return true;
    }
    if (n == "dbquery") {
      need(1);
      sqlite3 * d = dbNeed();
      sqlite3_stmt * st;
      if (sqlite3_prepare_v2(d, S(0).c_str(), -1, &st, nullptr) != SQLITE_OK) dbFail();
      dbBind(st, a, 1);
      s_cols.clear(); s_rows.clear();
      int nc = sqlite3_column_count(st);
      for (int c = 0; c < nc; ++c) s_cols.push_back(sqlite3_column_name(st, c));
      int rc;
      while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
        if (s_rows.size() >= DB_MAX_ROWS) { sqlite3_finalize(st); s_rows.clear(); fail("DbQuery: more than 10000 rows came back (add a LIMIT)"); }
        std::vector<Val> row;
        for (int c = 0; c < nc; ++c) row.push_back(dbValue(st, c));
        s_rows.push_back(std::move(row));
      }
      sqlite3_finalize(st);
      if (rc != SQLITE_DONE) dbFail();
      r = Val((double)s_rows.size()); return true;
    }
    if (n == "dbrows") { r = Val((double)s_rows.size()); return true; }
    if (n == "dbcols") { r = Val((double)s_cols.size()); return true; }
    if (n == "dbcolname") {
      need(1);
      int i = (int)N(0);
      if (i < 0 || i >= (int)s_cols.size()) fail("DbColName(" + numStr(i) + "): the answer has " + numStr(s_cols.size()) + " columns (0 to " + numStr((double)s_cols.size() - 1) + ")");
      r = Val(s_cols[i]); return true;
    }
    if (n == "dbfield") {
      need(2);
      int row = (int)N(0);
      if (row < 0 || row >= (int)s_rows.size()) fail("DbField: row " + numStr(row) + " isn't in the answer (it has " + numStr(s_rows.size()) + " rows, from 0)");
      int c = -1;
      if (a[1].isStr()) {
        std::string w = lower(a[1].s);
        for (size_t k = 0; k < s_cols.size(); ++k) if (lower(s_cols[k]) == w) { c = k; break; }
        if (c < 0) fail("DbField: the answer has no column called " + a[1].s);
      } else { c = (int)N(1); if (c < 0 || c >= (int)s_cols.size()) fail("DbField: column " + numStr(c) + " isn't in the answer (it has " + numStr(s_cols.size()) + ", from 0)"); }
      r = s_rows[row][c]; return true;
    }
    if (n == "dblastid") { r = Val((double)sqlite3_last_insert_rowid(dbNeed())); return true; }
#endif
    return false;
  }
};

// UBound / LBound need the list itself, not its value: handled before the generic call
}  // namespace tvb

// ---------------------------------------------------------------- the form, as designed
enum { BC_BUTTON, BC_LABEL, BC_TEXT, BC_CHECK, BC_LIST, BC_PIC, BC_TIMER, BC_COUNT };
static const char * const BC_TYPE[BC_COUNT]   = { "Button", "Label", "TextBox", "CheckBox", "ListBox", "Picture", "Timer" };
static const char * const BC_PREFIX[BC_COUNT] = { "Command", "Label", "Text", "Check", "List", "Picture", "Timer" };
static const char * const BC_EVENT[BC_COUNT]  = { "Click", "Click", "Change", "Click", "Click", "MouseDown", "Timer" };
static const int BC_W[BC_COUNT] = { 100, 120, 150, 120, 150, 200, 26 }, BC_H[BC_COUNT] = { 28, 20, 24, 20, 100, 140, 26 };

struct BCtl { int type = 0; std::string name, text; int x = 8, y = 8, w = 100, h = 28, interval = 1000; };
struct BProject {
  std::string caption = "Form1";
  int w = 420, h = 300;
  std::vector<BCtl> ctls;
  std::string code;
};

static RGB888 vbColor(double v) { uint32_t c = (uint32_t)(long long)v; return RGB888(c & 255, (c >> 8) & 255, (c >> 16) & 255); }
static uint32_t vbFrom(RGB888 c) { return c.R | c.G << 8 | c.B << 16; }
static uint8_t to222(uint32_t c) { return ((c & 255) >> 6) | (((c >> 8) & 255) >> 6) << 2 | (((c >> 16) & 255) >> 6) << 4; }
static RGB888 from222(uint8_t p) { return RGB888((p & 3) * 85, ((p >> 2) & 3) * 85, ((p >> 4) & 3) * 85); }

// ---------------------------------------------------------------- a picture box (keeps its picture)
class BPic : public uiControl {
public:
  int W, H;
  std::vector<uint8_t> px;                                 // RGB222, one byte a pixel
  uint32_t back = 0xFFFFFF, fore = 0x000000, fill = 0x000000;
  int fillStyle = 1;                                       // 0 solid, 1 see-through (as in Visual Basic)
  int curX = 0, curY = 0;
  Rect dirty = Rect(1, 1, 0, 0);
  std::function<void(const char *, int, int, int)> onMouse;  // event, button, x, y

  BPic(uiWindow * p, Point pos, Size sz) : uiControl(p, pos, sz, true, 0), W(sz.width), H(sz.height) {
    windowStyle().borderSize = 0;
    px.assign((size_t)W * H, to222(back));
  }
  void mark(int x0, int y0, int x1, int y1) {
    x0 = imax(0, x0); y0 = imax(0, y0); x1 = imin(W - 1, x1); y1 = imin(H - 1, y1);
    if (x0 > x1 || y0 > y1) return;
    if (dirty.X1 > dirty.X2) dirty = Rect(x0, y0, x1, y1);
    else dirty = Rect(imin(dirty.X1, x0), imin(dirty.Y1, y0), imax(dirty.X2, x1), imax(dirty.Y2, y1));
  }
  void flush() {
    if (dirty.X1 > dirty.X2) return;
    Rect cr = clientRect(uiOrigin::Window);
    repaint(Rect(cr.X1 + dirty.X1, cr.Y1 + dirty.Y1, cr.X1 + dirty.X2, cr.Y1 + dirty.Y2));
    dirty = Rect(1, 1, 0, 0);
  }
  void pset(int x, int y, uint8_t c) { if (x >= 0 && y >= 0 && x < W && y < H) { px[y * W + x] = c; mark(x, y, x, y); } }
  void hline(int x0, int x1, int y, uint8_t c) {
    if (y < 0 || y >= H) return;
    if (x0 > x1) std::swap(x0, x1);
    x0 = imax(0, x0); x1 = imin(W - 1, x1);
    if (x0 > x1) return;
    memset(&px[y * W + x0], c, x1 - x0 + 1);
    mark(x0, y, x1, y);
  }
  void cls() { std::fill(px.begin(), px.end(), to222(back)); mark(0, 0, W - 1, H - 1); curX = curY = 0; }
  void line(int x0, int y0, int x1, int y1, uint8_t c) {
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1, dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1, e = dx + dy;
    for (int n = 0; n < 4000; ++n) {
      pset(x0, y0, c);
      if (x0 == x1 && y0 == y1) break;
      int e2 = 2 * e;
      if (e2 >= dy) { e += dy; x0 += sx; }
      if (e2 <= dx) { e += dx; y0 += sy; }
    }
  }
  void box(int x0, int y0, int x1, int y1, uint8_t c, bool filled) {
    if (x0 > x1) std::swap(x0, x1);
    if (y0 > y1) std::swap(y0, y1);
    if (filled) { for (int y = imax(0, y0); y <= imin(H - 1, y1); ++y) hline(x0, x1, y, c); return; }
    hline(x0, x1, y0, c); hline(x0, x1, y1, c); line(x0, y0, x0, y1, c); line(x1, y0, x1, y1, c);
  }
  void circle(int cx, int cy, int r, uint8_t c) {
    if (r < 0) r = -r;
    if (r > 2000) r = 2000;
    if (fillStyle == 0) {
      uint8_t f = to222(fill);
      for (int dy = -r; dy <= r; ++dy) { int dx = (int)sqrtf((float)(r * r - dy * dy)); hline(cx - dx, cx + dx, cy + dy, f); }
    }
    int x = r, y = 0, e = 1 - r;
    while (x >= y) {
      pset(cx + x, cy + y, c); pset(cx - x, cy + y, c); pset(cx + x, cy - y, c); pset(cx - x, cy - y, c);
      pset(cx + y, cy + x, c); pset(cx - y, cy + x, c); pset(cx + y, cy - x, c); pset(cx - y, cy - x, c);
      ++y;
      if (e < 0) e += 2 * y + 1; else { --x; e += 2 * (y - x) + 1; }
    }
  }
  void print(const std::string & s, uint8_t c) {           // text in the 8x14 font, at CurrentX / CurrentY
    const FontInfo * f = &FONT_8x14;
    for (char ch : s) {
      if (ch == '\n') { curX = 0; curY += f->height; continue; }
      const uint8_t * g = f->data + (uint8_t)ch * f->height;
      for (int r = 0; r < f->height; ++r) for (int b = 0; b < 8; ++b) if (g[r] & (0x80 >> b)) pset(curX + b, curY + r, c);
      curX += 8;
    }
    curX = 0; curY += f->height;
  }
  void processEvent(uiEvent * e) override {
    uiControl::processEvent(e);
    switch (e->id) {
      case UIEVT_PAINT: {
        Rect cr = clientRect(uiOrigin::Window);
        beginPaint(e, cr);
        auto cv = canvas();
        Rect r = e->params.rect;
        int y0 = imax(0, r.Y1 - cr.Y1), y1 = imin(H - 1, r.Y2 - cr.Y1), x0 = imax(0, r.X1 - cr.X1), x1 = imin(W - 1, r.X2 - cr.X1);
        for (int y = y0; y <= y1; ++y) {
          const uint8_t * row = &px[y * W];
          int x = x0;
          while (x <= x1) {
            int s = x; uint8_t c = row[x];
            while (x <= x1 && row[x] == c) ++x;
            cv->setPenColor(from222(c));
            cv->drawLine(cr.X1 + s, cr.Y1 + y, cr.X1 + x - 1, cr.Y1 + y);
          }
        }
        break;
      }
      case UIEVT_MOUSEBUTTONDOWN: case UIEVT_MOUSEBUTTONUP: case UIEVT_MOUSEMOVE: {
        Rect cr = clientRect(uiOrigin::Window);
        int x = e->params.mouse.status.X - cr.X1, y = e->params.mouse.status.Y - cr.Y1;
        int b = e->params.mouse.status.buttons.left ? 1 : 0;
        if (onMouse) onMouse(e->id == UIEVT_MOUSEBUTTONDOWN ? "mousedown" : e->id == UIEVT_MOUSEBUTTONUP ? "mouseup" : "mousemove",
                             e->id == UIEVT_MOUSEBUTTONUP ? 1 : b, x, y);
        break;
      }
      default: break;
    }
  }
};

// ---------------------------------------------------------------- the form, running
class BuilderApp;
class BRun : public uiFrame, public tvb::Host {
public:
  struct RC { BCtl d; uiWindow * w = nullptr; uiLabel * cap = nullptr; BPic * pic = nullptr; uiTimerHandle th = nullptr; bool enabled = true; bool visible = true; RGB888 fore, back; };
  std::vector<RC> rc;
  tvb::Interp vm;
  BuilderApp * owner;
  int ox = 0, oy = 0;                                      // the client area's corner, in window coordinates
  bool closing = false, ended = false;
  std::function<void(const std::string &)> out;
  std::function<void(int, const std::string &)> onError;
  std::function<void()> onGone;

  BRun(BuilderApp * o, const BProject & p) : uiFrame(gApp->rootWindow(), p.caption.c_str(), Point(40, 30), Size(p.w + 20, p.h + 40), false), owner(o) {
    applyStyle(this);
    frameProps().hasMaximizeButton = false;
    frameProps().hasMinimizeButton = false;
    frameProps().resizeable = false;
    Rect cr = clientRect(uiOrigin::Window);
    // make the inside exactly the form's size
    int fw = p.w + (size().width - cr.width()), fh = p.h + (size().height - cr.height());
    int x = imax(0, (SCREEN_W - fw) / 2), y = imax(0, (SCREEN_H - 22 - fh) / 2);
    gApp->reshapeWindow(this, Rect(x, y, x + fw - 1, y + fh - 1));
    cr = clientRect(uiOrigin::Window);
    ox = cr.X1; oy = cr.Y1;
    for (auto & d : p.ctls) {
      RC c; c.d = d;
      Point pt(ox + d.x, oy + d.y);
      switch (d.type) {
        case BC_BUTTON: { auto b = S(new uiButton(this, d.text.c_str(), pt, Size(d.w, d.h))); c.w = b; std::string nm = d.name; b->onClick = [this, nm]() { fire(nm + "_click"); }; break; }
        case BC_LABEL: {
          auto l = S(new uiLabel(this, d.text.c_str(), pt, Size(d.w, d.h)));
          c.w = l; c.fore = l->labelStyle().textColor; c.back = l->labelStyle().backgroundColor;
          std::string nm = d.name;
          l->onClick = [this, nm]() { fire(nm + "_click"); };
          break;
        }
        case BC_TEXT: { auto t = S(new uiTextEdit(this, d.text.c_str(), pt, Size(d.w, d.h))); c.w = t; std::string nm = d.name; t->onChange = [this, nm]() { fire(nm + "_change"); }; break; }
        case BC_CHECK: {
          auto k = S(new uiCheckBox(this, pt, Size(16, 16)));
          c.w = k;
          c.cap = S(new uiLabel(this, d.text.c_str(), Point(pt.X + 22, pt.Y), Size(imax(10, d.w - 22), imax(16, d.h))));
          std::string nm = d.name;
          k->onChange = [this, nm]() { fire(nm + "_click"); };
          break;
        }
        case BC_LIST: { auto l = S(new uiListBox(this, pt, Size(d.w, d.h))); l->items().takeStrings(); c.w = l; std::string nm = d.name; l->onChange = [this, nm]() { fire(nm + "_click"); }; l->onDblClick = [this, nm]() { fire(nm + "_dblclick"); }; break; }
        case BC_PIC: {
          auto pc = new BPic(this, pt, Size(d.w, d.h));
          c.w = pc; c.pic = pc;
          std::string nm = d.name;
          pc->onMouse = [this, nm](const char * ev, int b, int x, int y) {
            std::string sub = nm + "_" + ev;
            std::vector<tvb::Val> a;
            int k = vm.paramCount(sub);
            if (k >= 4) { a.push_back(b); a.push_back(0); a.push_back(x); a.push_back(y); }
            else if (k == 3) { a.push_back(b); a.push_back(x); a.push_back(y); }
            else { a.push_back(x); a.push_back(y); }
            if (!strcmp(ev, "mousemove") && !vm.has(sub)) return;
            fire(sub, a);
            if (!strcmp(ev, "mouseup")) fire(nm + "_click");
          };
          break;
        }
        case BC_TIMER: c.enabled = true; break;
      }
      rc.push_back(c);
    }
    onTimer = [this](uiTimerHandle h) {
      for (auto & c : rc) if (c.th == h) { if (vm.depth == 0) fire(c.d.name + "_timer"); return; }
    };
  }

  RC * find(const std::string & n) { for (auto & c : rc) if (tvb::lower(c.d.name) == n) return &c; return nullptr; }
  bool isObject(const std::string & n) override { return n == "me" || n == "form" || n == "form1" || find(n) != nullptr; }

  void startTimers() {
    for (auto & c : rc) if (c.d.type == BC_TIMER) setTimerOn(c);
  }
  void setTimerOn(RC & c) {
    if (c.th) { gApp->killTimer(c.th); c.th = nullptr; }
    if (c.enabled && c.d.interval > 0 && !closing) c.th = gApp->setTimer(this, imax(15, c.d.interval));
  }

  bool start(const std::string & code) {
    try {
      vm.host = this;
      vm.load(code);
      vm.runGlobals();
    } catch (tvb::VbError & e) { reportError(e.line > 0 ? e.line : vm.curLine, e.msg); return false; }
    catch (tvb::VbEnd &) { return false; }
    gApp->showWindow(this, true);
    gApp->setActiveWindow(this);
    fire("form_load");
    startTimers();
    return true;
  }

  void fire(const std::string & sub) { std::vector<tvb::Val> a; fire(sub, a); }
  void fire(const std::string & sub, std::vector<tvb::Val> & args) {
    if (closing || ended) return;
    auto p = vm.procs.find(tvb::lower(sub));
    if (p == vm.procs.end()) return;
    if (vm.depth == 0) { vm.startMs = millis(); vm.steps = 0; }
    try { vm.callProc(p->second, args); }
    catch (tvb::VbError & e) { vm.depth = 0; vm.fr = nullptr; reportError(e.line > 0 ? e.line : vm.curLine, e.msg); stop(); }
    catch (tvb::VbEnd &) { vm.depth = 0; vm.fr = nullptr; stop(); }
    for (auto & c : rc) if (c.pic) c.pic->flush();
  }
  void reportError(int line, const std::string & m) { ended = true; if (onError) onError(line, m); }
  void stop() {
    ended = true;
    for (auto & c : rc) if (c.th) { gApp->killTimer(c.th); c.th = nullptr; }
    uiEvent e(this, UIEVT_CLOSE);
    gApp->postEvent(&e);
  }

  void processEvent(uiEvent * e) override {
    if (e->id == UIEVT_CLOSE) {
      if (closing) return;
      closing = true;
      for (auto & c : rc) if (c.th) { gApp->killTimer(c.th); c.th = nullptr; }
      tvb::dbClose();                                       // the database is complete on the card
      if (onGone) onGone();
      gApp->destroyWindow(this);
      return;
    }
    uiFrame::processEvent(e);
  }

  // ---- properties
  static tvb::Val num(double v) { return tvb::Val(v); }
  tvb::Val getProp(const std::string & o, const std::string & p, std::vector<tvb::Val> & a) override {
    if (o == "me" || o == "form" || o == "form1") {
      if (p == "caption") return tvb::Val(title() ? title() : "");
      if (p == "width" || p == "scalewidth") return num(clientRect(uiOrigin::Window).width());
      if (p == "height" || p == "scaleheight") return num(clientRect(uiOrigin::Window).height());
      tvb::fail("a form has no " + p + " (it has Caption, Width, Height)");
    }
    RC & c = *find(o);
    const std::string & n = c.d.name;
    if (p == "name") return tvb::Val(n);
    if (p == "left") return num(c.d.x);
    if (p == "top") return num(c.d.y);
    if (p == "width" || p == "scalewidth") return num(c.d.w);
    if (p == "height" || p == "scaleheight") return num(c.d.h);
    if (p == "visible") return num(c.visible ? -1 : 0);
    if (p == "enabled") return num(c.enabled ? -1 : 0);
    switch (c.d.type) {
      case BC_BUTTON: if (p == "caption") return tvb::Val(((uiButton *)c.w)->text()); break;
      case BC_LABEL:
        if (p == "caption") return tvb::Val(((uiLabel *)c.w)->text());
        if (p == "forecolor") return num(vbFrom(c.fore));
        if (p == "backcolor") return num(vbFrom(c.back));
        break;
      case BC_TEXT: if (p == "text") return tvb::Val(((uiTextEdit *)c.w)->text()); break;
      case BC_CHECK:
        if (p == "value") return num(((uiCheckBox *)c.w)->checked() ? 1 : 0);
        if (p == "caption") return tvb::Val(c.cap->text());
        break;
      case BC_LIST: {
        auto l = (uiListBox *)c.w;
        if (p == "listindex") return num(l->firstSelectedItem());
        if (p == "listcount") return num(l->items().count());
        if (p == "text") { int i = l->firstSelectedItem(); return tvb::Val(i >= 0 ? l->items().get(i) : ""); }
        if (p == "list") {
          if (a.empty()) tvb::fail(n + ".List needs a number: " + n + ".List(0)");
          int i = (int)a[0].num();
          if (i < 0 || i >= l->items().count()) tvb::fail(n + ".List(" + tvb::numStr(i) + "): there are only " + tvb::numStr(l->items().count()) + " in the list");
          return tvb::Val(l->items().get(i));
        }
        break;
      }
      case BC_PIC: {
        auto pc = c.pic;
        if (p == "backcolor") return num(pc->back);
        if (p == "forecolor") return num(pc->fore);
        if (p == "fillcolor") return num(pc->fill);
        if (p == "fillstyle") return num(pc->fillStyle);
        if (p == "currentx") return num(pc->curX);
        if (p == "currenty") return num(pc->curY);
        if (p == "point") {
          if (a.size() < 2) tvb::fail(n + ".Point needs x and y");
          int x = (int)a[0].num(), y = (int)a[1].num();
          if (x < 0 || y < 0 || x >= pc->W || y >= pc->H) return num(-1);
          return num(vbFrom(from222(pc->px[y * pc->W + x])));
        }
        break;
      }
      case BC_TIMER: if (p == "interval") return num(c.d.interval); break;
    }
    tvb::fail(n + " (a " + BC_TYPE[c.d.type] + ") has no " + p);
  }

  void setProp(const std::string & o, const std::string & p, const tvb::Val & v) override {
    if (o == "me" || o == "form" || o == "form1") {
      if (p == "caption") { setTitle(v.text().c_str()); return; }
      tvb::fail("on a form you can set the Caption");
    }
    RC & c = *find(o);
    const std::string & n = c.d.name;
    auto place = [&]() {
      if (c.w) gApp->reshapeWindow(c.w, Rect(ox + c.d.x, oy + c.d.y, ox + c.d.x + (c.d.type == BC_CHECK ? 15 : c.d.w - 1), oy + c.d.y + (c.d.type == BC_CHECK ? 15 : c.d.h - 1)));
      if (c.cap) gApp->reshapeWindow(c.cap, Rect(ox + c.d.x + 22, oy + c.d.y, ox + c.d.x + c.d.w - 1, oy + c.d.y + imax(16, c.d.h) - 1));
    };
    if (p == "left") { c.d.x = (int)v.num(); place(); return; }
    if (p == "top") { c.d.y = (int)v.num(); place(); return; }
    if ((p == "width" || p == "height") && c.d.type == BC_PIC) tvb::fail("a picture box's size is set on the form, not while running");
    if (p == "width") { c.d.w = imax(4, (int)v.num()); place(); return; }
    if (p == "height") { c.d.h = imax(4, (int)v.num()); place(); return; }
    if (p == "visible") { c.visible = v.truth(); if (c.w) gApp->showWindow(c.w, c.visible); if (c.cap) gApp->showWindow(c.cap, c.visible); return; }
    if (p == "enabled") { c.enabled = v.truth(); if (c.d.type == BC_TIMER) setTimerOn(c); return; }
    switch (c.d.type) {
      case BC_BUTTON: if (p == "caption") { ((uiButton *)c.w)->setText(v.text().c_str()); c.w->repaint(); return; } break;
      case BC_LABEL: {
        auto l = (uiLabel *)c.w;
        if (p == "caption") { l->setText(v.text().c_str()); l->repaint(); return; }
        if (p == "forecolor") { c.fore = vbColor(v.num()); l->labelStyle().textColor = c.fore; l->repaint(); return; }
        if (p == "backcolor") { c.back = vbColor(v.num()); l->labelStyle().backgroundColor = c.back; l->repaint(); return; }
        break;
      }
      case BC_TEXT: if (p == "text") { ((uiTextEdit *)c.w)->setText(v.text().c_str()); c.w->repaint(); fire(n + "_change"); return; } break;
      case BC_CHECK:
        if (p == "value") { ((uiCheckBox *)c.w)->setChecked(v.num() != 0); c.w->repaint(); return; }
        if (p == "caption") { c.cap->setText(v.text().c_str()); c.cap->repaint(); return; }
        break;
      case BC_LIST:
        if (p == "listindex") { auto l = (uiListBox *)c.w; int i = (int)v.num(); if (i < 0) l->deselectAll(); else if (i < l->items().count()) l->selectItem(i); l->repaint(); return; }
        break;
      case BC_PIC: {
        auto pc = c.pic;
        if (p == "backcolor") { pc->back = (uint32_t)v.num(); pc->cls(); return; }
        if (p == "forecolor") { pc->fore = (uint32_t)v.num(); return; }
        if (p == "fillcolor") { pc->fill = (uint32_t)v.num(); return; }
        if (p == "fillstyle") { pc->fillStyle = (int)v.num(); return; }
        if (p == "currentx") { pc->curX = (int)v.num(); return; }
        if (p == "currenty") { pc->curY = (int)v.num(); return; }
        break;
      }
      case BC_TIMER: if (p == "interval") { c.d.interval = (int)v.num(); setTimerOn(c); return; } break;
    }
    tvb::fail(n + " (a " + BC_TYPE[c.d.type] + ") has no " + p + " to set");
  }

  tvb::Val method(const std::string & o, const std::string & m, std::vector<tvb::Val> & a) override {
    if (o == "me" || o == "form" || o == "form1") tvb::fail("a form has no " + m);
    RC & c = *find(o);
    const std::string & n = c.d.name;
    auto N = [&](size_t i) { if (i >= a.size()) tvb::fail(n + "." + m + " needs more values"); return a[i].num(); };
    if (m == "setfocus") { if (c.w) gApp->setFocusedWindow(c.w); return tvb::Val(); }
    if (m == "move") {
      c.d.x = (int)N(0);
      if (a.size() > 1) c.d.y = (int)N(1);
      std::vector<tvb::Val> none;
      setProp(o, "left", tvb::Val(c.d.x));
      return tvb::Val();
    }
    if (c.d.type == BC_LIST) {
      auto l = (uiListBox *)c.w;
      if (m == "additem") {
        if (a.empty()) tvb::fail(n + ".AddItem needs something to add");
        if (a.size() > 1) l->items().insert(imax(0, imin(l->items().count(), (int)N(1))), a[0].text().c_str());
        else l->items().append(a[0].text().c_str());
        l->repaint(); return tvb::Val();
      }
      if (m == "removeitem") { int i = (int)N(0); if (i < 0 || i >= l->items().count()) tvb::fail(n + ".RemoveItem: no item " + tvb::numStr(i)); l->items().remove(i); l->repaint(); return tvb::Val(); }
      if (m == "clear") { l->items().clear(); l->repaint(); return tvb::Val(); }
    }
    if (c.d.type == BC_PIC) {
      auto pc = c.pic;
      auto col = [&](size_t i) { return to222(i < a.size() && !a[i].isStr() ? (uint32_t)a[i].num() : pc->fore); };
      if (m == "cls") { pc->cls(); return tvb::Val(); }
      if (m == "pset") { pc->pset((int)N(0), (int)N(1), col(2)); return tvb::Val(); }
      if (m == "line") {
        std::string flag = a.size() && a.back().isStr() ? tvb::lower(a.back().s) : "";
        if (!flag.empty()) a.pop_back();
        if (a.size() == 2) { a.insert(a.begin(), tvb::Val(pc->curY)); a.insert(a.begin(), tvb::Val(pc->curX)); }   // Line -(x, y)
        int x0 = (int)N(0), y0 = (int)N(1), x1 = (int)N(2), y1 = (int)N(3);
        if (flag == "b" || flag == "bf") pc->box(x0, y0, x1, y1, col(4), flag == "bf");
        else pc->line(x0, y0, x1, y1, col(4));
        pc->curX = x1; pc->curY = y1;
        return tvb::Val();
      }
      if (m == "circle") { pc->circle((int)N(0), (int)N(1), (int)N(2), col(3)); return tvb::Val(); }
      if (m == "print") {
        std::string s;
        for (auto & v : a) s += v.text();
        pc->print(s, to222(pc->fore));
        return tvb::Val();
      }
    }
    tvb::fail(n + " (a " + BC_TYPE[c.d.type] + ") can't " + m);
  }

  void print(const std::string & s) override { if (out) out(s); }
};

// ---------------------------------------------------------------- the design surface
class BDesign : public uiControl {
public:
  BProject * p;
  int sel = -1;                                             // -1: the form itself
  int mode = 0, grabX = 0, grabY = 0;                       // 1 moving, 2 sizing a control, 3 sizing the form
  std::function<void()> onSelect, onChanged, onRunKey;
  std::function<void(int)> onOpenCode;                       // control index, -1 = the form

  BDesign(uiWindow * parent, Point pos, Size sz, BProject * pr) : uiControl(parent, pos, sz, true, 0), p(pr) {
    windowStyle().borderSize = 1;
    windowStyle().borderColor = T.shadow;
    windowStyle().activeBorderColor = T.shadow;
    windowStyle().focusedBorderColor = T.accent;
    windowProps().focusable = true;
  }
  static Rect rectOf(const BCtl & c) { return Rect(c.x, c.y, c.x + c.w - 1, c.y + c.h - 1); }
  int hit(int x, int y) {
    for (int i = (int)p->ctls.size() - 1; i >= 0; --i) { Rect r = rectOf(p->ctls[i]); if (x >= r.X1 && x <= r.X2 && y >= r.Y1 && y <= r.Y2) return i; }
    return -1;
  }
  void processEvent(uiEvent * e) override {
    uiControl::processEvent(e);
    Rect cr = clientRect(uiOrigin::Window);
    switch (e->id) {
      case UIEVT_PAINT: {
        beginPaint(e, cr);
        auto cv = canvas();
        cv->setBrushColor(T.shadow);
        cv->fillRectangle(cr);
        int fx = cr.X1, fy = cr.Y1;
        int fw = imin(p->w, cr.width()), fh = imin(p->h, cr.height());
        cv->setBrushColor(T.win);
        cv->fillRectangle(fx, fy, fx + fw - 1, fy + fh - 1);
        cv->setPenColor(T.face);                            // a dotted grid, to line things up
        for (int y = 8; y < fh; y += 8) for (int x = 8; x < fw; x += 8) cv->setPixel(fx + x, fy + y);
        // the form's resize handle
        cv->setBrushColor(sel < 0 ? T.accent : T.text);
        cv->fillRectangle(fx + fw - 7, fy + fh - 7, fx + fw - 1, fy + fh - 1);
        for (int i = 0; i < (int)p->ctls.size(); ++i) {
          const BCtl & c = p->ctls[i];
          int x0 = fx + c.x, y0 = fy + c.y, x1 = x0 + c.w - 1, y1 = y0 + c.h - 1;
          const char * t = c.text.c_str();
          auto centred = [&](const char * s) {
            int w = cv->textExtent(&FONT_std_14, s);
            cv->drawText(&FONT_std_14, x0 + (c.w - w) / 2, y0 + (c.h - 14) / 2, s);
          };
          cv->setPenColor(T.text);
          switch (c.type) {
            case BC_BUTTON:
              cv->setBrushColor(T.face); cv->fillRectangle(x0, y0, x1, y1);
              cv->setPenColor(T.shadow); cv->drawRectangle(x0, y0, x1, y1);
              cv->setPenColor(T.text); centred(t);
              break;
            case BC_LABEL:
              cv->drawText(&FONT_std_14, x0, y0 + 2, t);
              break;
            case BC_TEXT: case BC_LIST: case BC_PIC:
              cv->setBrushColor(T.win); cv->fillRectangle(x0, y0, x1, y1);
              cv->setPenColor(T.shadow); cv->drawRectangle(x0, y0, x1, y1);
              cv->setPenColor(c.type == BC_TEXT ? T.text : T.shadow);
              if (c.type == BC_TEXT) cv->drawText(&FONT_std_14, x0 + 4, y0 + (c.h - 14) / 2, t);
              else { cv->drawText(&FONT_std_12, x0 + 4, y0 + 3, c.name.c_str()); }
              break;
            case BC_CHECK:
              cv->setBrushColor(T.win); cv->fillRectangle(x0, y0 + 2, x0 + 13, y0 + 15);
              cv->setPenColor(T.text); cv->drawRectangle(x0, y0 + 2, x0 + 13, y0 + 15);
              cv->drawText(&FONT_std_14, x0 + 20, y0 + 2, t);
              break;
            case BC_TIMER:
              cv->setBrushColor(T.face); cv->fillRectangle(x0, y0, x1, y1);
              cv->setPenColor(T.text); cv->drawRectangle(x0, y0, x1, y1);
              cv->drawEllipse(x0 + c.w / 2, y0 + c.h / 2, c.w - 8, c.h - 8);
              cv->drawLine(x0 + c.w / 2, y0 + c.h / 2, x0 + c.w / 2, y0 + 6);
              cv->drawLine(x0 + c.w / 2, y0 + c.h / 2, x0 + c.w / 2 + 5, y0 + c.h / 2);
              break;
          }
          if (i == sel) {
            cv->setPenColor(T.accent);
            cv->drawRectangle(x0 - 1, y0 - 1, x1 + 1, y1 + 1);
            cv->setBrushColor(T.accent);
            if (c.type != BC_TIMER) cv->fillRectangle(x1 - 5, y1 - 5, x1 + 1, y1 + 1);
          }
        }
        break;
      }
      case UIEVT_MOUSEBUTTONDOWN: {
        app()->setFocusedWindow(this);
        int x = e->params.mouse.status.X - cr.X1, y = e->params.mouse.status.Y - cr.Y1;
        int i = hit(x, y);
        mode = 0;
        if (sel >= 0 && sel < (int)p->ctls.size() && p->ctls[sel].type != BC_TIMER) {
          Rect r = rectOf(p->ctls[sel]);
          if (x >= r.X2 - 6 && x <= r.X2 + 2 && y >= r.Y2 - 6 && y <= r.Y2 + 2) { mode = 2; grabX = x - r.X2; grabY = y - r.Y2; break; }
        }
        if (i >= 0) { sel = i; mode = 1; grabX = x - p->ctls[i].x; grabY = y - p->ctls[i].y; }
        else if (x >= p->w - 8 && x <= p->w + 2 && y >= p->h - 8 && y <= p->h + 2) { sel = -1; mode = 3; }
        else sel = -1;
        repaint();
        if (onSelect) onSelect();
        break;
      }
      case UIEVT_MOUSEMOVE: {
        if (!mode || !e->params.mouse.status.buttons.left) break;
        int x = e->params.mouse.status.X - cr.X1, y = e->params.mouse.status.Y - cr.Y1;
        auto snap = [](int v) { return (v + 2) / 4 * 4; };
        if (mode == 3) {
          p->w = imax(120, imin(cr.width(), snap(x)));
          p->h = imax(80, imin(cr.height(), snap(y)));
        } else if (sel >= 0) {
          BCtl & c = p->ctls[sel];
          if (mode == 1) {
            c.x = imax(0, imin(p->w - 8, snap(x - grabX)));
            c.y = imax(0, imin(p->h - 8, snap(y - grabY)));
          } else {
            c.w = imax(12, snap(x - grabX - c.x + 1));
            c.h = imax(12, snap(y - grabY - c.y + 1));
          }
        }
        repaint();
        if (onSelect) onSelect();
        break;
      }
      case UIEVT_MOUSEBUTTONUP:
        if (mode && onChanged) onChanged();
        mode = 0;
        break;
      case UIEVT_DBLCLICK: {
        int x = e->params.mouse.status.X - cr.X1, y = e->params.mouse.status.Y - cr.Y1;
        if (onOpenCode) onOpenCode(hit(x, y));
        break;
      }
      case UIEVT_KEYDOWN:
        if (e->params.key.VK == VK_F5 && onRunKey) { onRunKey(); break; }
        if (e->params.key.VK == VK_DELETE && sel >= 0) { p->ctls.erase(p->ctls.begin() + sel); sel = -1; repaint(); if (onSelect) onSelect(); if (onChanged) onChanged(); }
        break;
      default: break;
    }
  }
};

// ---------------------------------------------------------------- the code window
class BuilderCode : public AppFrame {
public:
  static AppFrame * inst;
  TextArea * ed;
  std::function<void()> onRun, onEdited;
  BuilderCode() : AppFrame("Builder - Code", Point(14, 8), Size(612, 446), &inst) {
    button("Run (F5)", cx, cy, 80)->onClick = [this]() { if (onRun) onRun(); };
    button("Close", cx + 86, cy, 60)->onClick = [this]() { uiEvent e(this, UIEVT_CLOSE); gApp->postEvent(&e); };
    auto h = label("Sub Command1_Click() ... End Sub runs when Command1 is clicked.  Debug.Print shows in Output.", cx + 154, cy + 4, 440, 16);
    h->labelStyle().textFont = &FONT_std_12;
    ed = new TextArea(this, Point(cx, cy + 28), Size(596, 380), true);
    ed->onModified = [this]() { if (onEdited) onEdited(); };
    ed->onKey = [this](uiKeyEventInfo const & k) {
      if (k.VK == VK_F5) { if (onRun) onRun(); return true; }
      if (k.VK == VK_TAB) {                               // Tab: four spaces
        std::string & L = ed->lines[ed->crow];
        L.insert(imin((int)L.size(), ed->ccol), "    ");
        ed->ccol += 4; ed->modified = true;
        if (onEdited) onEdited();
        ed->repaint();
        return true;
      }
      return false;
    };
  }
  void goLine(int line, int col = 0) {
    line = imax(0, imin((int)ed->lines.size() - 1, line));
    ed->crow = line; ed->ccol = imin(col, (int)ed->lines[line].size());
    ed->scrollTo(imax(0, line - 4));
    ed->repaint();
    gApp->setFocusedWindow(ed);
  }
};
AppFrame * BuilderCode::inst = nullptr;

// ---------------------------------------------------------------- the Builder window
static const char * const BUILDER_DEMO =
  "TidyBuilder 1\n"
  "Form|Builder demo|420|300\n"
  "Label|Label1|Hello! Click the button.|12|12|260|20|0\n"
  "Button|Command1|Click me|12|40|100|28|0\n"
  "TextBox|Text1||12|84|150|24|0\n"
  "Button|Command2|Add to list|168|82|104|28|0\n"
  "ListBox|List1||12|120|260|100|0\n"
  "CheckBox|Check1|Bounce the ball|12|232|160|20|0\n"
  "Picture|Picture1||284|12|124|208|0\n"
  "Timer|Timer1||380|244|26|26|50\n"
  "Code:\n"
  "' Builder demo: a counter, a list, drawing with a finger or the mouse, and a bouncing ball\n"
  "Dim clicks\n"
  "Dim bx, by, dx, dy\n"
  "\n"
  "Sub Form_Load()\n"
  "    bx = 30: by = 30: dx = 3: dy = 2\n"
  "    Check1.Value = 1\n"
  "    Picture1.FillStyle = 0\n"
  "    Debug.Print \"The form is up\"\n"
  "End Sub\n"
  "\n"
  "Sub Command1_Click()\n"
  "    clicks = clicks + 1\n"
  "    Label1.Caption = \"You clicked \" & clicks & \" time\" & IIf(clicks = 1, \"\", \"s\")\n"
  "End Sub\n"
  "\n"
  "Sub Command2_Click()\n"
  "    If Trim(Text1.Text) = \"\" Then\n"
  "        MsgBox \"Type something in the box first.\", vbInformation, \"Builder demo\"\n"
  "    Else\n"
  "        List1.AddItem Text1.Text\n"
  "        Text1.Text = \"\"\n"
  "    End If\n"
  "End Sub\n"
  "\n"
  "Sub List1_Click()\n"
  "    Label1.Caption = \"Picked: \" & List1.Text\n"
  "End Sub\n"
  "\n"
  "Sub Timer1_Timer()\n"
  "    If Check1.Value = 0 Then Exit Sub\n"
  "    Picture1.FillColor = Picture1.BackColor          ' rub out the old ball\n"
  "    Picture1.Circle (bx, by), 9, Picture1.BackColor\n"
  "    bx = bx + dx: by = by + dy\n"
  "    If bx < 10 Or bx > Picture1.Width - 10 Then dx = -dx\n"
  "    If by < 10 Or by > Picture1.Height - 10 Then dy = -dy\n"
  "    Picture1.FillColor = QBColor(12)\n"
  "    Picture1.Circle (bx, by), 9, QBColor(4)\n"
  "End Sub\n"
  "\n"
  "Sub Picture1_MouseMove(Button, Shift, X, Y)\n"
  "    If Button = 1 Then Picture1.Line (X - 1, Y - 1)-(X + 1, Y + 1), vbBlue, BF\n"
  "End Sub\n";

class BuilderApp : public AppFrame {
public:
  static AppFrame * inst;
  BProject proj;
  BDesign * des;
  uiTextEdit * eName, * eText, * eX, * eY, * eW, * eH, * eInt;
  uiLabel * lType, * lText, * lInt;
  uiListBox * output;
  std::string path;
  bool dirty = false;
  BRun * run = nullptr;

  BuilderApp() : AppFrame("Builder - Untitled", Point(4, 4), Size(632, 452), &inst) {
    int x = cx;
    auto tb = [&](const char * t, int w, std::function<void()> f) { button(t, x, cy, w)->onClick = f; x += w + 4; };
    tb("New", 40, [this]() { newProj(); });
    tb("Open", 44, [this]() { openProj(); });
    tb("Save", 42, [this]() { save(); });
    tb("Save as", 58, [this]() { saveAs(); });
    tb("Demo", 46, [this]() { if (askSave()) { loadText(BUILDER_DEMO); path.clear(); setTitleFor(); dirty = true; } });
    x += 8;
    tb("Run (F5)", 66, [this]() { runIt(); });
    tb("Code", 46, [this]() { openCode(-2); });
    tb("Delete", 52, [this]() { delSel(); });
    // the toolbox
    x = cx;
    label("Add:", x, cy + 30, 30, 16);
    x += 32;
    for (int i = 0; i < BC_COUNT; ++i) {
      int w = i == BC_TIMER ? 50 : i == BC_PIC ? 56 : i == BC_LABEL ? 50 : 66;
      button(BC_TYPE[i], x, cy + 26, w)->onClick = [this, i]() { add(i); };
      x += w + 4;
    }
    des = new BDesign(this, Point(cx, cy + 54), Size(440, 340), &proj);
    des->onSelect = [this]() { showProps(); };
    des->onChanged = [this]() { dirty = true; };
    des->onOpenCode = [this](int i) { openCode(i); };
    des->onRunKey = [this]() { runIt(); };
    // properties
    int px = cx + 448, py = cy + 54;
    auto hd = label("Properties", px, py, 168, 16); hd->labelStyle().backgroundColor = T.accent; hd->labelStyle().textColor = T.accentText; hd->labelStyle().textFont = &FONT_std_12;
    lType = label("Form", px, py + 18, 168, 16); lType->labelStyle().textFont = &FONT_std_12;
    label("Name", px, py + 40, 50, 16)->labelStyle().textFont = &FONT_std_12;
    eName = edit("", px + 52, py + 36, 116);
    lText = label("Caption", px, py + 66, 50, 16); lText->labelStyle().textFont = &FONT_std_12;
    eText = edit("", px + 52, py + 62, 116);
    label("Left", px, py + 92, 30, 16)->labelStyle().textFont = &FONT_std_12;
    eX = edit("", px + 30, py + 88, 52);
    label("Top", px + 88, py + 92, 26, 16)->labelStyle().textFont = &FONT_std_12;
    eY = edit("", px + 116, py + 88, 52);
    label("Width", px, py + 118, 34, 16)->labelStyle().textFont = &FONT_std_12;
    eW = edit("", px + 30, py + 114, 52);
    label("Height", px + 86, py + 118, 30, 16)->labelStyle().textFont = &FONT_std_12;
    eH = edit("", px + 116, py + 114, 52);
    lInt = label("Interval ms", px, py + 144, 64, 16); lInt->labelStyle().textFont = &FONT_std_12;
    eInt = edit("", px + 70, py + 140, 98);
    button("Apply", px, py + 166, 64)->onClick = [this]() { apply(); };
    button("Code", px + 70, py + 166, 98)->onClick = [this]() { openCode(des->sel); };
    auto ho = label("Output", px, py + 196, 168, 16); ho->labelStyle().backgroundColor = T.accent; ho->labelStyle().textColor = T.accentText; ho->labelStyle().textFont = &FONT_std_12;
    output = S(new uiListBox(this, Point(px, py + 214), Size(168, 126)));
    output->items().takeStrings();
    output->listBoxStyle().itemHeight = 14;
    output->listBoxStyle().textFont = &FONT_std_12;
    onKeyUp = [this](uiKeyEventInfo const & k) {
      if (k.VK == VK_F5) runIt();
      else if ((k.VK == VK_RETURN || k.VK == VK_KP_ENTER) && gApp->focusedWindow() != des) apply();
    };
    newProjNoAsk();
  }

  void setTitleFor() {
    std::string t = "Builder - " + (path.empty() ? std::string("Untitled") : baseName(path));
    setTitle(t.c_str());
    repaint();
  }
  void log(const std::string & s) {
    if (output->items().count() > 200) output->items().remove(0);
    output->items().append(s.substr(0, 120).c_str());
    output->selectItem(output->items().count() - 1);
    output->repaint();
  }

  // ---- project <-> text
  std::string toText() {
    pullCode();
    std::string o = "TidyBuilder 1\n";
    auto clean = [](std::string s) { for (auto & c : s) if (c == '|' || c == '\n' || c == '\r') c = c == '|' ? '/' : ' '; return s; };
    o += "Form|" + clean(proj.caption) + "|" + std::to_string(proj.w) + "|" + std::to_string(proj.h) + "\n";
    for (auto & c : proj.ctls)
      o += std::string(BC_TYPE[c.type]) + "|" + clean(c.name) + "|" + clean(c.text) + "|" + std::to_string(c.x) + "|" + std::to_string(c.y) + "|" +
           std::to_string(c.w) + "|" + std::to_string(c.h) + "|" + std::to_string(c.type == BC_TIMER ? c.interval : 0) + "\n";
    o += "Code:\n" + proj.code;
    return o;
  }
  bool loadText(const std::string & s) {
    BProject p;
    size_t pos = 0;
    auto nextLine = [&](std::string & L) { if (pos >= s.size()) return false; size_t e = s.find('\n', pos); if (e == std::string::npos) e = s.size(); L = s.substr(pos, e - pos); pos = e + 1; if (!L.empty() && L.back() == '\r') L.pop_back(); return true; };
    std::string L;
    if (!nextLine(L) || L.compare(0, 12, "TidyBuilder ") != 0) return false;
    while (nextLine(L)) {
      if (L == "Code:") { p.code = pos < s.size() ? s.substr(pos) : ""; break; }
      std::vector<std::string> f;
      { size_t a = 0; while (true) { size_t b = L.find('|', a); f.push_back(L.substr(a, b == std::string::npos ? std::string::npos : b - a)); if (b == std::string::npos) break; a = b + 1; } }
      if (f[0] == "Form" && f.size() >= 4) { p.caption = f[1]; p.w = imax(120, imin(440, atoi(f[2].c_str()))); p.h = imax(80, imin(340, atoi(f[3].c_str()))); continue; }
      for (int t = 0; t < BC_COUNT; ++t) if (f[0] == BC_TYPE[t] && f.size() >= 8) {
        BCtl c; c.type = t; c.name = f[1]; c.text = f[2]; c.x = atoi(f[3].c_str()); c.y = atoi(f[4].c_str());
        c.w = imax(4, atoi(f[5].c_str())); c.h = imax(4, atoi(f[6].c_str())); c.interval = t == BC_TIMER ? atoi(f[7].c_str()) : 1000;
        if (t == BC_TIMER) { c.w = c.h = 26; }
        p.ctls.push_back(c);
      }
    }
    proj = p;
    des->sel = -1;
    des->repaint();
    showProps();
    if (BuilderCode::inst) { ((BuilderCode *)BuilderCode::inst)->ed->setText(proj.code); ((BuilderCode *)BuilderCode::inst)->ed->repaint(); }
    dirty = false;
    return true;
  }
  void pullCode() {
    if (BuilderCode::inst) proj.code = ((BuilderCode *)BuilderCode::inst)->ed->getText();
  }

  // ---- files
  bool askSave() {
    if (!dirty) return true;
    auto r = gApp->messageBox("Builder", "Save your changes first?", "Save", "Don't save", "Cancel", uiMessageBoxIcon::Question);
    if (r == uiMessageBoxResult::Button1) return save();
    return r == uiMessageBoxResult::Button2;
  }
  void newProjNoAsk() {
    BProject p;
    p.code = "' Double-click something on the form to write what it does.\n"
             "' Then press Run. Try Demo to see an example.\n\n"
             "Sub Form_Load()\n\nEnd Sub\n";
    proj = p;
    path.clear();
    des->sel = -1;
    des->repaint();
    if (BuilderCode::inst) { ((BuilderCode *)BuilderCode::inst)->ed->setText(proj.code); ((BuilderCode *)BuilderCode::inst)->ed->repaint(); }
    showProps();
    setTitleFor();
    dirty = false;
  }
  void newProj() { if (askSave()) newProjNoAsk(); }
  void openProj() {
    if (!askSave()) return;
    std::string p = askFile("Open a Builder app", "Open", "", path.empty() ? documentsDir() : dirOf(path));
    if (p.empty()) return;
    long sz = fileSize(p.c_str());
    if (sz <= 0 || sz > 256 * 1024) { gApp->messageBox("Builder", "That file is empty or too big.", "OK", nullptr, nullptr, uiMessageBoxIcon::Error); return; }
    std::string s(sz, 0);
    FILE * f = fopen(p.c_str(), "rb");
    if (!f) { gApp->messageBox("Builder", "Could not open that file.", "OK", nullptr, nullptr, uiMessageBoxIcon::Error); return; }
    size_t got = fread(&s[0], 1, sz, f);
    fclose(f);
    s.resize(got);
    if (!loadText(s)) { gApp->messageBox("Builder", "That isn't a Builder app (.tvb).", "OK", nullptr, nullptr, uiMessageBoxIcon::Error); return; }
    path = p;
    setTitleFor();
  }
  bool save() {
    if (path.empty()) return saveAs();
    std::string s = toText();
    if (!writeFileWith(path.c_str(), [&](RSink & o) { o.put(s); })) { gApp->messageBox("Builder", "Could not save.", "OK", nullptr, nullptr, uiMessageBoxIcon::Error); return false; }
    dirty = false;
    log("Saved " + baseName(path));
    return true;
  }
  bool saveAs() {
    std::string p = askFile("Save the Builder app", "Save", path.empty() ? "myapp.tvb" : baseName(path).c_str(), path.empty() ? documentsDir() : dirOf(path));
    if (p.empty()) return false;
    if (!strlen(fileExt(p.c_str()))) p += ".tvb";
    path = p;
    setTitleFor();
    return save();
  }
  bool canClose() override {
    if (!askSave()) return false;
    if (run) { run->onGone = nullptr; run->out = nullptr; run->onError = nullptr; uiEvent e(run, UIEVT_CLOSE); gApp->postEvent(&e); run = nullptr; }
    if (BuilderCode::inst) { ((BuilderCode *)BuilderCode::inst)->onRun = nullptr; ((BuilderCode *)BuilderCode::inst)->onEdited = nullptr; }
    if (BuilderCode::inst) { uiEvent e(BuilderCode::inst, UIEVT_CLOSE); gApp->postEvent(&e); }
    return true;
  }

  // ---- editing the form
  std::string freeName(int type) {
    for (int n = 1;; ++n) {
      std::string nm = std::string(BC_PREFIX[type]) + std::to_string(n);
      bool used = false;
      for (auto & c : proj.ctls) if (tvb::lower(c.name) == tvb::lower(nm)) used = true;
      if (!used) return nm;
    }
  }
  void add(int type) {
    BCtl c;
    c.type = type;
    c.name = freeName(type);
    c.text = type == BC_BUTTON || type == BC_LABEL || type == BC_CHECK ? c.name : "";
    c.w = BC_W[type]; c.h = BC_H[type];
    // put it somewhere free-ish
    int n = proj.ctls.size();
    c.x = imin(proj.w - c.w, 12 + (n % 5) * 16); c.y = imin(proj.h - c.h, 12 + (n % 7) * 28);
    if (c.x < 0) c.x = 0;
    if (c.y < 0) c.y = 0;
    proj.ctls.push_back(c);
    des->sel = proj.ctls.size() - 1;
    des->repaint();
    showProps();
    dirty = true;
  }
  void delSel() {
    if (des->sel < 0) return;
    proj.ctls.erase(proj.ctls.begin() + des->sel);
    des->sel = -1;
    des->repaint();
    showProps();
    dirty = true;
  }
  static void setE(uiTextEdit * e, const std::string & s) { e->setText(s.c_str()); e->repaint(); }
  void showProps() {
    int s = des->sel;
    if (s < 0 || s >= (int)proj.ctls.size()) {
      lType->setText("The form"); lText->setText("Caption");
      setE(eName, "Form1"); setE(eText, proj.caption);
      setE(eX, "0"); setE(eY, "0"); setE(eW, std::to_string(proj.w)); setE(eH, std::to_string(proj.h)); setE(eInt, "");
    } else {
      BCtl & c = proj.ctls[s];
      std::string ty = std::string("A ") + BC_TYPE[c.type] + "  (events: " + BC_EVENT[c.type] + ")";
      lType->setText(ty.c_str());
      lText->setText(c.type == BC_TEXT ? "Text" : c.type == BC_LIST || c.type == BC_PIC || c.type == BC_TIMER ? "(none)" : "Caption");
      setE(eName, c.name); setE(eText, c.text);
      setE(eX, std::to_string(c.x)); setE(eY, std::to_string(c.y)); setE(eW, std::to_string(c.w)); setE(eH, std::to_string(c.h));
      setE(eInt, c.type == BC_TIMER ? std::to_string(c.interval) : "");
    }
    lType->repaint(); lText->repaint();
  }
  void apply() {
    int s = des->sel;
    auto I = [](uiTextEdit * e, int d) { const char * t = e->text(); return t && *t ? atoi(t) : d; };
    if (s < 0 || s >= (int)proj.ctls.size()) {
      proj.caption = eText->text() ? eText->text() : "";
      proj.w = imax(120, imin(440, I(eW, proj.w)));
      proj.h = imax(80, imin(340, I(eH, proj.h)));
    } else {
      BCtl & c = proj.ctls[s];
      std::string nm = eName->text() ? eName->text() : "";
      bool okName = !nm.empty() && (isalpha((unsigned char)nm[0]));
      for (char ch : nm) if (!isalnum((unsigned char)ch) && ch != '_') okName = false;
      for (int i = 0; i < (int)proj.ctls.size(); ++i) if (i != s && tvb::lower(proj.ctls[i].name) == tvb::lower(nm)) okName = false;
      if (!okName) gApp->messageBox("Builder", "A name is letters and numbers (no spaces), starts with a letter, and isn't used twice.", "OK", nullptr, nullptr, uiMessageBoxIcon::Warning);
      else if (nm != c.name) { renameSubs(c.name, nm); c.name = nm; }
      if (c.type != BC_LIST && c.type != BC_PIC && c.type != BC_TIMER) c.text = eText->text() ? eText->text() : "";
      c.x = imax(0, I(eX, c.x)); c.y = imax(0, I(eY, c.y));
      if (c.type != BC_TIMER) { c.w = imax(12, I(eW, c.w)); c.h = imax(12, I(eH, c.h)); }
      if (c.type == BC_TIMER) c.interval = imax(0, I(eInt, c.interval));
    }
    dirty = true;
    des->repaint();
    showProps();
  }
  // renaming Command1 to OkButton: its Subs follow (Sub Command1_Click -> Sub OkButton_Click)
  void renameSubs(const std::string & from, const std::string & to) {
    pullCode();
    std::string lc = tvb::lower(proj.code), key = tvb::lower(from) + "_";
    std::string out;
    size_t i = 0;
    while (i < proj.code.size()) {
      size_t p = lc.find(key, i);
      if (p == std::string::npos) { out += proj.code.substr(i); break; }
      bool start = p == 0 || !(isalnum((unsigned char)lc[p - 1]) || lc[p - 1] == '_' || lc[p - 1] == '.');
      out += proj.code.substr(i, p - i);
      out += start ? to + "_" : proj.code.substr(p, key.size());
      i = p + key.size();
    }
    proj.code = out;
    if (BuilderCode::inst) { ((BuilderCode *)BuilderCode::inst)->ed->setText(proj.code); ((BuilderCode *)BuilderCode::inst)->ed->repaint(); }
  }

  // ---- code
  BuilderCode * codeWin() {
    if (!BuilderCode::inst) {
      auto c = new BuilderCode();
      c->ed->setText(proj.code);
      c->onRun = [this]() { runIt(); };
      c->onEdited = [this]() { dirty = true; };
    }
    auto c = (BuilderCode *)BuilderCode::inst;
    c->open();
    return c;
  }
  // i: a control (its main event), -1 the form (Form_Load), -2 just show the code
  void openCode(int i) {
    pullCode();
    std::string sub;
    if (i == -1) sub = "Form_Load()";
    else if (i >= 0 && i < (int)proj.ctls.size()) {
      const BCtl & c = proj.ctls[i];
      sub = c.name + "_" + BC_EVENT[c.type];
      sub += c.type == BC_PIC ? "(Button, Shift, X, Y)" : "()";
    }
    auto w = codeWin();
    if (sub.empty()) { gApp->setFocusedWindow(w->ed); return; }
    std::string head = tvb::lower("sub " + sub.substr(0, sub.find('(')));
    auto & L = w->ed->lines;
    for (int k = 0; k < (int)L.size(); ++k) {
      std::string t = tvb::lower(L[k]);
      size_t a = t.find_first_not_of(' ');
      if (a != std::string::npos && t.compare(a, head.size(), head) == 0 && (t.size() == a + head.size() || t[a + head.size()] == '(' || t[a + head.size()] == ' ')) { w->goLine(k + 1, 4); return; }
    }
    // not there yet: add it at the end
    if (!L.empty() && !L.back().empty()) L.push_back("");
    L.push_back("Sub " + sub);
    L.push_back("    ");
    L.push_back("End Sub");
    w->ed->modified = true;
    dirty = true;
    w->goLine(L.size() - 2, 4);
  }

  // ---- run
  void runIt() {
    pullCode();
    if (run) { uiEvent e(run, UIEVT_CLOSE); gApp->postEvent(&e); run = nullptr; }
    log("Running " + proj.caption + "...");
    auto r = new BRun(this, proj);
    r->out = [this](const std::string & s) { log(s); };
    r->onError = [this](int line, const std::string & m) {
      char b[48]; snprintf(b, sizeof(b), "Line %d: ", line);
      log(std::string("Error, ") + b + m);
      std::string msg = std::string(b) + m;
      auto res = gApp->messageBox("Builder - your program stopped", msg.c_str(), "Show the line", "OK", nullptr, uiMessageBoxIcon::Error);
      if (res == uiMessageBoxResult::Button1) { auto w = codeWin(); w->goLine(line - 1, 0); }
    };
    r->onGone = [this, r]() { if (run == r) run = nullptr; log("Stopped."); };
    run = r;
    if (!r->start(proj.code)) { if (run == r) run = nullptr; uiEvent e(r, UIEVT_CLOSE); gApp->postEvent(&e); }
  }
};
AppFrame * BuilderApp::inst = nullptr;

void openBuilder()
{
  if (!BuilderApp::inst) new BuilderApp();
  BuilderApp::inst->open();
}

// SPDX-License-Identifier: GPL-2.0-or-later
// `titan mcp`: a Model Context Protocol server on stdin/stdout, so coding agents
// such as Claude Code and Codex can write, assemble, run and debug MIPS programs.
//
// If the Titan IDE is open (it records its port in ~/.titan/gui.json), every tool
// call goes to that window's simulator, and the IDE shows what the agent does.
// Otherwise the server runs its own simulator in the current folder. Either way
// the tools use the IDE's HTTP API, so there is one implementation of each action.
#include "mcp.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#include "gui.h"

namespace {

// ---------------------------------------------------------------- JSON

struct J {
  enum Type { Null, Bool, Num, Str, Arr, Obj } t = Null;
  bool b = false;
  double n = 0;
  std::string s;
  std::vector<J> a;
  std::vector<std::pair<std::string, J>> o;

  static J str(const std::string& v) { J j; j.t = Str; j.s = v; return j; }
  static J num(double v) { J j; j.t = Num; j.n = v; return j; }
  static J boolean(bool v) { J j; j.t = Bool; j.b = v; return j; }
  static J arr() { J j; j.t = Arr; return j; }
  static J obj() { J j; j.t = Obj; return j; }

  const J* get(const std::string& k) const {
    for (const auto& kv : o) if (kv.first == k) return &kv.second;
    return nullptr;
  }
  const J& operator[](const std::string& k) const {
    static const J none;
    const J* p = get(k);
    return p ? *p : none;
  }
  J& set(const std::string& k, J v) {
    for (auto& kv : o) if (kv.first == k) { kv.second = std::move(v); return *this; }
    o.emplace_back(k, std::move(v));
    return *this;
  }
  J& push(J v) { a.push_back(std::move(v)); return *this; }
  std::string strOr(const std::string& d) const { return t == Str ? s : d; }
  double numOr(double d) const { return t == Num ? n : d; }
  bool boolOr(bool d) const { return t == Bool ? b : d; }
};

struct Parser {
  const std::string& s;
  size_t i = 0;
  bool ok = true;
  explicit Parser(const std::string& text) : s(text) {}
  void ws() { while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) i++; }
  bool lit(const char* w) {
    size_t n = strlen(w);
    if (s.compare(i, n, w) != 0) return ok = false;
    i += n;
    return true;
  }
  static void utf8(std::string& out, uint32_t c) {
    if (c < 0x80) out += static_cast<char>(c);
    else if (c < 0x800) { out += static_cast<char>(0xC0 | (c >> 6)); out += static_cast<char>(0x80 | (c & 63)); }
    else if (c < 0x10000) {
      out += static_cast<char>(0xE0 | (c >> 12)); out += static_cast<char>(0x80 | ((c >> 6) & 63));
      out += static_cast<char>(0x80 | (c & 63));
    } else {
      out += static_cast<char>(0xF0 | (c >> 18)); out += static_cast<char>(0x80 | ((c >> 12) & 63));
      out += static_cast<char>(0x80 | ((c >> 6) & 63)); out += static_cast<char>(0x80 | (c & 63));
    }
  }
  uint32_t hex4() {
    if (i + 4 > s.size()) { ok = false; return 0; }
    uint32_t v = static_cast<uint32_t>(strtoul(s.substr(i, 4).c_str(), nullptr, 16));
    i += 4;
    return v;
  }
  std::string string() {
    std::string out;
    i++;  // opening quote
    while (i < s.size() && s[i] != '"') {
      char c = s[i++];
      if (c != '\\') { out += c; continue; }
      if (i >= s.size()) break;
      char e = s[i++];
      switch (e) {
        case 'n': out += '\n'; break;
        case 't': out += '\t'; break;
        case 'r': out += '\r'; break;
        case 'b': out += '\b'; break;
        case 'f': out += '\f'; break;
        case 'u': {
          uint32_t c1 = hex4();
          if (c1 >= 0xD800 && c1 < 0xDC00 && s.compare(i, 2, "\\u") == 0) {
            i += 2;
            uint32_t c2 = hex4();
            c1 = 0x10000 + ((c1 - 0xD800) << 10) + (c2 - 0xDC00);
          }
          utf8(out, c1);
          break;
        }
        default: out += e;
      }
    }
    if (i >= s.size()) ok = false;
    i++;  // closing quote
    return out;
  }
  J value() {
    ws();
    J j;
    if (i >= s.size()) { ok = false; return j; }
    char c = s[i];
    if (c == '{') {
      j.t = J::Obj;
      i++; ws();
      if (i < s.size() && s[i] == '}') { i++; return j; }
      while (ok) {
        ws();
        if (i >= s.size() || s[i] != '"') { ok = false; break; }
        std::string k = string();
        ws();
        if (i >= s.size() || s[i] != ':') { ok = false; break; }
        i++;
        j.o.emplace_back(k, value());
        ws();
        if (i < s.size() && s[i] == ',') { i++; continue; }
        if (i < s.size() && s[i] == '}') { i++; break; }
        ok = false;
      }
    } else if (c == '[') {
      j.t = J::Arr;
      i++; ws();
      if (i < s.size() && s[i] == ']') { i++; return j; }
      while (ok) {
        j.a.push_back(value());
        ws();
        if (i < s.size() && s[i] == ',') { i++; continue; }
        if (i < s.size() && s[i] == ']') { i++; break; }
        ok = false;
      }
    } else if (c == '"') { j.t = J::Str; j.s = string(); }
    else if (c == 't') { lit("true"); j = J::boolean(true); }
    else if (c == 'f') { lit("false"); j = J::boolean(false); }
    else if (c == 'n') { lit("null"); }
    else {
      char* end = nullptr;
      double v = strtod(s.c_str() + i, &end);
      if (end == s.c_str() + i) { ok = false; return j; }
      i = static_cast<size_t>(end - s.c_str());
      j = J::num(v);
    }
    return j;
  }
};

bool parseJson(const std::string& text, J& out) {
  Parser p(text);
  out = p.value();
  p.ws();
  return p.ok && p.i == text.size();
}

void escape(std::string& out, const std::string& s) {
  out += '"';
  for (unsigned char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); out += b; }
        else out += static_cast<char>(c);
    }
  }
  out += '"';
}

// indent < 0: one line.
void dump(std::string& out, const J& j, int indent = -1, int depth = 0) {
  auto nl = [&](int d) { if (indent >= 0) { out += '\n'; out.append(static_cast<size_t>(d * indent), ' '); } };
  switch (j.t) {
    case J::Null: out += "null"; break;
    case J::Bool: out += j.b ? "true" : "false"; break;
    case J::Num: {
      char b[32];
      if (std::isfinite(j.n) && j.n == std::floor(j.n) && std::fabs(j.n) < 1e15) snprintf(b, sizeof b, "%.0f", j.n);
      else snprintf(b, sizeof b, "%.17g", j.n);
      out += b;
      break;
    }
    case J::Str: escape(out, j.s); break;
    case J::Arr: {
      out += '[';
      bool simple = true;
      for (const auto& v : j.a) if (v.t == J::Arr || v.t == J::Obj) simple = false;
      for (size_t k = 0; k < j.a.size(); k++) {
        if (k) out += simple && indent >= 0 ? ", " : ",";
        if (!simple) nl(depth + 1);
        dump(out, j.a[k], indent, depth + 1);
      }
      if (!simple && !j.a.empty()) nl(depth);
      out += ']';
      break;
    }
    case J::Obj:
      out += '{';
      for (size_t k = 0; k < j.o.size(); k++) {
        if (k) out += ',';
        nl(depth + 1);
        escape(out, j.o[k].first);
        out += indent >= 0 ? ": " : ":";
        dump(out, j.o[k].second, indent, depth + 1);
      }
      if (!j.o.empty()) nl(depth);
      out += '}';
      break;
  }
}

std::string toText(const J& j, int indent = -1) { std::string s; dump(s, j, indent); return s; }

// ---------------------------------------------------------------- simulator API

std::string urlEncode(const std::string& s) {
  std::string out;
  for (unsigned char c : s) {
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~' || c == '/') out += static_cast<char>(c);
    else { char b[4]; snprintf(b, sizeof b, "%%%02X", c); out += b; }
  }
  return out;
}

struct ApiError : std::runtime_error { using std::runtime_error::runtime_error; };

// Talks to the open IDE if there is one, otherwise to a simulator in this process.
class Api {
 public:
  // "app" or "standalone"; decided on first use.
  std::string mode() { connect(); return port_ ? "app" : "standalone"; }
  std::string takeNotice() { std::string n = notice_; notice_.clear(); return n; }

  J call(const std::string& method, const std::string& target, const std::string& body = "") {
    std::string raw = callRaw(method, target, body);
    J j;
    if (!parseJson(raw, j)) throw ApiError("unexpected reply from the simulator");
    return j;
  }
  std::string callRaw(const std::string& method, const std::string& target, const std::string& body = "") {
    connect();
    std::string out;
    int code = 0;
    if (port_) {
      code = guiApiRemote(port_, method, target, body, out);
      if (code == 0) {  // the IDE was closed: carry on with our own simulator
        port_ = 0;
        notice_ = "The Titan app is no longer reachable, so this session switched to its own simulator "
                  "(assemble the program again).";
      }
    }
    if (!port_ && code == 0) code = guiApiLocal(method, target, body, out);
    if (code != 200) {
      J e;
      std::string msg = parseJson(out, e) && e["error"].t == J::Str ? e["error"].s : "error " + std::to_string(code);
      throw ApiError(msg);
    }
    return out;
  }

 private:
  void connect() {
    if (tried_) return;
    tried_ = true;
    // The IDE's chat panel names its own window; otherwise use the IDE opened last.
    const char* env = getenv("TITAN_GUI_PORT");
    int p = env && atoi(env) > 0 ? atoi(env) : guiDiscoveredPort();
    std::string out;
    if (p > 0 && guiApiRemote(p, "GET", "/api/config", "", out) == 200) port_ = p;
  }
  bool tried_ = false;
  int port_ = 0;
  std::string notice_;
};

const char* kRegs[32] = {"zero", "at", "v0", "v1", "a0", "a1", "a2", "a3", "t0", "t1", "t2", "t3", "t4", "t5", "t6", "t7",
                         "s0",   "s1", "s2", "s3", "s4", "s5", "s6", "s7", "t8", "t9", "k0", "k1", "gp", "sp", "fp", "ra"};

std::string hex32(uint32_t v) { char b[16]; snprintf(b, sizeof b, "0x%08x", v); return b; }
uint32_t u32(const J& j) { return static_cast<uint32_t>(static_cast<int64_t>(j.numOr(0)) & 0xffffffffu); }
std::string regText(uint32_t v) {
  return hex32(v) + " (" + std::to_string(static_cast<int32_t>(v)) + ")";
}
// Registers of a non-MIPS target: [name, bits, value] triples (64-bit values arrive as strings).
uint64_t genericValue(const J& v) {
  return v.t == J::Str ? strtoull(v.s.c_str(), nullptr, 10) : static_cast<uint64_t>(v.n);
}
std::string genericText(int bits, uint64_t v) {
  char b[64];
  if (bits > 32) snprintf(b, sizeof b, "0x%016llx (%lld)", static_cast<unsigned long long>(v), static_cast<long long>(v));
  else snprintf(b, sizeof b, "0x%08x (%d)", static_cast<uint32_t>(v), static_cast<int32_t>(v));
  return b;
}
std::string tail(const std::string& s, size_t n) {
  return s.size() <= n ? s : "…" + s.substr(s.size() - n);
}

struct Row { uint32_t addr; int line; std::string basic, source; bool main; };

class Tools {
 public:
  J list();
  J call(const std::string& name, const J& args);
  std::string notice() { return api_.takeNotice(); }

 private:
  Api api_;
  std::vector<Row> rows_;
  std::map<std::string, uint32_t> symbols_;
  std::set<uint32_t> bps_;

  J state(size_t con = 0) { return api_.call("GET", "/api/state?con=" + std::to_string(con)); }

  void loadListing() {
    J l = api_.call("GET", "/api/listing");
    rows_.clear();
    symbols_.clear();
    for (const J& r : l["rows"].a)
      if (r.a.size() >= 6)
        rows_.push_back({u32(r.a[0]), static_cast<int>(r.a[3].numOr(0)), r.a[2].s, r.a[4].s, r.a[5].numOr(0) != 0});
    for (const J& sy : l["symbols"].a)
      if (sy.a.size() >= 2) symbols_[sy.a[0].s] = u32(sy.a[1]);
  }
  const Row* rowAt(uint32_t pc) {
    if (rows_.empty()) loadListing();
    for (const auto& r : rows_) if (r.addr == pc) return &r;
    return nullptr;
  }

  // Waits while the program runs; pauses it after `seconds`. Returns the last state.
  J waitStopped(double seconds, size_t con, bool* timedOut = nullptr) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(static_cast<int64_t>(seconds * 1000));
    for (;;) {
      J st = state(con);
      if (st["status"].s != "running") return st;
      if (std::chrono::steady_clock::now() > deadline) {
        api_.call("POST", "/api/pause");
        if (timedOut) *timedOut = true;
        for (int k = 0; k < 200; k++) {
          st = state(con);
          if (st["status"].s != "running") return st;
          std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return st;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
  }

  static std::string statusWord(const std::string& s) {
    if (s == "done") return "finished";
    if (s == "input") return "waiting_for_input";
    if (s == "empty") return "no_program";
    return s;  // ready, running, paused, error
  }

  J where(const J& st) {
    J w = J::obj();
    if (st["pc"].t != J::Num) return w;
    uint32_t pc = u32(st["pc"]);
    w.set("pc", J::str(hex32(pc)));
    if (const Row* r = rowAt(pc)) {
      w.set("line", J::num(r->line));
      w.set("instruction", J::str(r->basic));
      if (!r->source.empty()) w.set("source", J::str(r->source));
    }
    return w;
  }

  J summary(const J& st, size_t con, bool withOutput) {
    J out = J::obj();
    out.set("status", J::str(statusWord(st["status"].s)));
    if (!st["message"].s.empty()) out.set("message", J::str(st["message"].s));
    if (st["steps"].t == J::Num) out.set("instructions_executed", J::num(st["steps"].n));
    if (st["status"].s == "paused" || st["status"].s == "error" || st["status"].s == "input" || st["status"].s == "ready")
      out.set("stopped_at", where(st));
    if (withOutput) out.set("output", J::str(tail(st["con"].s, 20000)));
    (void)con;
    return out;
  }

  J registers(const J& st, bool withFloat) {
    J regs = J::obj();
    if (st["r"].t != J::Arr && st["regs"].t == J::Arr) {  // another target: its own register list
      for (const J& r : st["regs"].a) regs.set(r.a[0].s, J::str(genericText(static_cast<int>(r.a[1].n), genericValue(r.a[2]))));
      return regs;
    }
    for (int i = 0; i < 32 && i < static_cast<int>(st["r"].a.size()); i++)
      regs.set(std::string("$") + kRegs[i], J::str(regText(u32(st["r"].a[i]))));
    regs.set("hi", J::str(regText(u32(st["hi"]))));
    regs.set("lo", J::str(regText(u32(st["lo"]))));
    regs.set("pc", J::str(hex32(u32(st["pc"]))));
    if (withFloat) {
      J f = J::obj();
      for (int i = 0; i < 32 && i < static_cast<int>(st["f"].a.size()); i++) {
        uint32_t bits = u32(st["f"].a[i]);
        float v;
        memcpy(&v, &bits, 4);
        char b[48];
        snprintf(b, sizeof b, "%s (%g)", hex32(bits).c_str(), static_cast<double>(v));
        f.set("$f" + std::to_string(i), J::str(b));
      }
      regs.set("float", f);
    }
    return regs;
  }

  uint32_t resolveAddress(const std::string& a) {
    std::string s = a;
    while (!s.empty() && isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    while (!s.empty() && isspace(static_cast<unsigned char>(s.front()))) s.erase(0, 1);
    if (s.empty()) throw ApiError("address is empty");
    if (s[0] == '$') {
      J st = state();
      std::string n = s.substr(1);
      if (st["r"].t != J::Arr && st["regs"].t == J::Arr) {
        for (char& c : n) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
        for (const J& r : st["regs"].a)
          if (r.a[0].s == n) return static_cast<uint32_t>(genericValue(r.a[2]));
        throw ApiError("unknown register " + s);
      }
      for (int i = 0; i < 32; i++)
        if (n == kRegs[i] || n == std::to_string(i)) return u32(st["r"].a[static_cast<size_t>(i)]);
      throw ApiError("unknown register " + s);
    }
    if (isdigit(static_cast<unsigned char>(s[0])) || s[0] == '-') return static_cast<uint32_t>(strtoll(s.c_str(), nullptr, 0));
    loadListing();
    auto it = symbols_.find(s);
    if (it == symbols_.end()) throw ApiError("no label named " + s + " (assemble the program first)");
    return it->second;
  }

  J assemble(const J& args);
  J run(const J& args);
  J step(const J& args);
  J sendInput(const J& args);
  J readMemory(const J& args);
  J setBreakpoints(const J& args);
};

J Tools::assemble(const J& args) {
  std::string path = args["path"].strOr("");
  if (path.empty()) throw ApiError("path is required");
  std::string src = api_.callRaw("GET", "/api/file?path=" + urlEncode(path));
  std::string q = "/api/assemble?path=" + urlEncode(path) + "&args=" + urlEncode(args["args"].strOr("")) +
                  "&sm=" + (args["start_at_main"].boolOr(true) ? "1" : "0") +
                  "&db=" + (args["delayed_branching"].boolOr(false) ? "1" : "0") +
                  "&target=" + urlEncode(args["target"].strOr(""));
  J r = api_.call("POST", q, src);
  bps_.clear();
  J out = J::obj();
  out.set("ok", J::boolean(r["ok"].b));
  out.set("errors", r["errors"]);
  out.set("warnings", r["warnings"]);
  if (r["ok"].b) {
    loadListing();
    out.set("instructions", J::num(static_cast<double>(rows_.size())));
    J labels = J::obj();
    int n = 0;
    for (const auto& kv : symbols_) {
      if (n++ >= 200) break;
      labels.set(kv.first, J::str(hex32(kv.second)));
    }
    out.set("labels", labels);
    out.set("next", J::str("Call run to execute it, or set_breakpoints / step to debug."));
  }
  return out;
}

J Tools::run(const J& args) {
  J st = state();
  std::string s = st["status"].s;
  if (s == "empty") throw ApiError("no program is assembled; call assemble first");
  if (s == "running") throw ApiError("the program is already running; call pause or wait");
  if (s == "done" || s == "error") { api_.call("POST", "/api/reset"); st = state(); }
  size_t con = static_cast<size_t>(st["conEnd"].numOr(0));
  std::string input = args["input"].strOr("");
  if (!input.empty()) api_.call("POST", "/api/input", input);
  if (s != "input") api_.call("POST", "/api/run?speed=0");
  else std::this_thread::sleep_for(std::chrono::milliseconds(30));
  bool timedOut = false;
  double secs = std::max(0.1, std::min(120.0, args["timeout_seconds"].numOr(10)));
  st = waitStopped(secs, con, &timedOut);
  J out = summary(st, con, true);
  if (timedOut)
    out.set("note", J::str("Paused after " + std::to_string(static_cast<int>(secs)) +
                           " s (an endless loop?). Call run again to continue, or get_state to look around."));
  if (st["status"].s == "input")
    out.set("note", J::str("The program is waiting for keyboard input: call send_input with the text."));
  return out;
}

J Tools::step(const J& args) {
  int count = std::max(1, std::min(10000, static_cast<int>(args["count"].numOr(1))));
  J before = state();
  std::string s = before["status"].s;
  if (s == "empty") throw ApiError("no program is assembled; call assemble first");
  if (s == "done" || s == "error") throw ApiError("the program has ended; call reset to start over");
  size_t con = static_cast<size_t>(before["conEnd"].numOr(0));
  J st = before;
  int done = 0;
  while (done < count) {
    api_.call("POST", "/api/step");
    st = waitStopped(5, con);
    done++;
    std::string ns = st["status"].s;
    if (ns != "paused" && ns != "ready") break;
  }
  J out = summary(st, con, true);
  out.set("steps_taken", J::num(done));
  J changed = J::obj();
  if (st["r"].t != J::Arr && st["regs"].t == J::Arr && before["regs"].t == J::Arr) {
    for (size_t i = 0; i < st["regs"].a.size() && i < before["regs"].a.size(); i++) {
      const J& a = before["regs"].a[i];
      const J& b = st["regs"].a[i];
      if (genericValue(a.a[2]) != genericValue(b.a[2]))
        changed.set(b.a[0].s, J::str(genericText(static_cast<int>(b.a[1].n), genericValue(a.a[2])) + " -> " +
                                      genericText(static_cast<int>(b.a[1].n), genericValue(b.a[2]))));
    }
    out.set("changed_registers", changed);
    out.set("stopped_at", where(st));
    return out;
  }
  for (size_t i = 0; i < 32 && i < st["r"].a.size() && i < before["r"].a.size(); i++)
    if (u32(st["r"].a[i]) != u32(before["r"].a[i]))
      changed.set(std::string("$") + kRegs[i], J::str(regText(u32(before["r"].a[i])) + " -> " + regText(u32(st["r"].a[i]))));
  if (u32(st["hi"]) != u32(before["hi"])) changed.set("hi", J::str(regText(u32(st["hi"]))));
  if (u32(st["lo"]) != u32(before["lo"])) changed.set("lo", J::str(regText(u32(st["lo"]))));
  out.set("changed_registers", changed);
  out.set("stopped_at", where(st));
  return out;
}

J Tools::sendInput(const J& args) {
  std::string text = args["text"].strOr("");
  if (text.empty() || text.back() != '\n') text += '\n';
  J st = state();
  size_t con = static_cast<size_t>(st["conEnd"].numOr(0));
  bool waiting = st["status"].s == "input";
  api_.call("POST", "/api/input", text);
  if (!waiting) {
    J out = summary(st, con, false);
    out.set("note", J::str("The input is queued; the program reads it when it next asks for input (run continues it)."));
    return out;
  }
  // Let the program pick the text up, then wait for it to stop or ask again.
  auto t0 = std::chrono::steady_clock::now();
  double steps0 = st["steps"].numOr(0);
  while (std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(300)) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    J s2 = state(con);
    if (s2["status"].s != "input" || s2["steps"].numOr(0) != steps0) break;
  }
  bool timedOut = false;
  st = waitStopped(std::max(0.1, std::min(120.0, args["timeout_seconds"].numOr(10))), con, &timedOut);
  J out = summary(st, con, true);
  if (timedOut) out.set("note", J::str("Paused after the time limit; call run to continue."));
  return out;
}

J Tools::readMemory(const J& args) {
  uint32_t addr = resolveAddress(args["address"].t == J::Num ? std::to_string(static_cast<int64_t>(args["address"].n))
                                                              : args["address"].strOr(""));
  int count = std::max(1, std::min(1024, static_cast<int>(args["count"].numOr(16))));
  std::string fmt = args["format"].strOr("hex");
  uint32_t start = addr & ~3u;
  uint32_t base = start & ~31u;
  int rows = static_cast<int>((start - base + static_cast<uint32_t>(count) * 4 + 31) / 32);
  J m = api_.call("GET", "/api/memory?addr=" + std::to_string(base) + "&rows=" + std::to_string(std::min(rows, 256)));
  std::vector<uint32_t> words;
  size_t first = (start - base) / 4;
  for (size_t k = first; k < m["words"].a.size() && words.size() < static_cast<size_t>(count); k++)
    words.push_back(u32(m["words"].a[k]));
  J out = J::obj();
  out.set("address", J::str(hex32(start)));
  if (fmt == "ascii") {
    std::string text;
    for (uint32_t w : words)
      for (int b = 0; b < 4; b++) {
        unsigned char c = static_cast<unsigned char>((w >> (8 * b)) & 0xff);
        text += c == 0 ? "\\0" : (c >= 32 && c < 127) || c == '\n' ? std::string(1, static_cast<char>(c)) : ".";
      }
    out.set("ascii", J::str(text));
  } else {
    J lines = J::arr();
    for (size_t k = 0; k < words.size(); k += 4) {
      std::string line = hex32(start + static_cast<uint32_t>(k) * 4) + ":";
      for (size_t q = k; q < k + 4 && q < words.size(); q++)
        line += " " + (fmt == "decimal" ? std::to_string(static_cast<int32_t>(words[q])) : hex32(words[q]));
      lines.push(J::str(line));
    }
    out.set("words", lines);
  }
  return out;
}

J Tools::setBreakpoints(const J& args) {
  if (state()["status"].s == "empty") throw ApiError("no program is assembled; call assemble first");
  for (uint32_t a : bps_) api_.call("POST", "/api/breakpoint?addr=" + std::to_string(a) + "&on=0");
  bps_.clear();
  loadListing();
  J set = J::arr(), missing = J::arr();
  for (const J& l : args["lines"].a) {
    int line = static_cast<int>(l.numOr(-1));
    const Row* hit = nullptr;
    for (const auto& r : rows_) if (r.main && r.line == line) { hit = &r; break; }
    if (!hit) { missing.push(J::num(line)); continue; }
    api_.call("POST", "/api/breakpoint?addr=" + std::to_string(hit->addr) + "&on=1");
    bps_.insert(hit->addr);
    set.push(J::str("line " + std::to_string(line) + " at " + hex32(hit->addr)));
  }
  J out = J::obj();
  out.set("breakpoints", set);
  if (!missing.a.empty()) {
    out.set("no_code_on_lines", missing);
    out.set("note", J::str("Those lines hold no instruction (blank, comment, label or data); pick another line."));
  }
  return out;
}

J schema(std::initializer_list<std::pair<const char*, const char*>> props, std::initializer_list<const char*> required = {}) {
  // props: name -> JSON schema text
  J s = J::obj();
  s.set("type", J::str("object"));
  J p = J::obj();
  for (const auto& kv : props) {
    J v;
    parseJson(kv.second, v);
    p.set(kv.first, v);
  }
  s.set("properties", p);
  J r = J::arr();
  for (const char* k : required) r.push(J::str(k));
  if (!r.a.empty()) s.set("required", r);
  s.set("additionalProperties", J::boolean(false));
  return s;
}

J tool(const char* name, const char* title, const char* desc, J inputSchema, bool readOnly) {
  J t = J::obj();
  t.set("name", J::str(name));
  t.set("title", J::str(title));
  t.set("description", J::str(desc));
  t.set("inputSchema", std::move(inputSchema));
  J ann = J::obj();
  ann.set("readOnlyHint", J::boolean(readOnly));
  ann.set("destructiveHint", J::boolean(false));
  ann.set("openWorldHint", J::boolean(false));
  t.set("annotations", ann);
  return t;
}

J Tools::list() {
  J tools = J::arr();
  tools.push(tool("get_workspace", "Workspace",
                  "The folder the simulator works in, its .asm/.s files, whether the Titan app window is connected, "
                  "and the status of the loaded program.",
                  schema({}), true));
  tools.push(tool("read_file", "Read file", "Read a .asm or .s file from the workspace (path relative to it).",
                  schema({{"path", R"J({"type":"string","description":"Path relative to the workspace, e.g. lab1/sum.asm"})J"}}, {"path"}), true));
  tools.push(tool("write_file", "Write file",
                  "Create or overwrite a .asm or .s file in the workspace. Missing folders are created. "
                  "If the Titan app is open, it shows the file.",
                  schema({{"path", R"J({"type":"string","description":"Path relative to the workspace; must end in .asm or .s"})J"},
                          {"content", R"J({"type":"string","description":"The whole file"})J"}}, {"path", "content"}), false));
  tools.push(tool("open_folder", "Open folder", "Make another folder (absolute path) the workspace.",
                  schema({{"path", R"J({"type":"string","description":"Absolute folder path"})J"}}, {"path"}), false));
  tools.push(tool("assemble", "Assemble",
                  "Assemble a file from the workspace and load it into the simulator (MARS-compatible MIPS32 by default; "
                  "also, when built in, boards whose memory and instruction set are enforced (stm32f1, rp2040, pi-zero, pi4, esp32c3) and "
                  "instruction sets without hardware limits (thumb, arm, aarch64, x86, rv32), chosen with target or a 'target: id' comment). "
                  "On MIPS: pseudo-instructions and MARS syscalls; other targets use svc/ecall/int 0x80 services 1, 4, 5, 10, 11, 12, 17. Returns errors with line numbers, or the labels and their addresses.",
                  schema({{"path", R"J({"type":"string","description":"File to assemble, relative to the workspace"})J"},
                          {"args", R"J({"type":"string","description":"Program arguments passed in $a0/$a1, as on a command line"})J"},
                          {"start_at_main", R"J({"type":"boolean","description":"Start at the label main (default true)"})J"},
                          {"delayed_branching", R"J({"type":"boolean","description":"Simulate the branch delay slot (default false)"})J"},
                          {"target", R"J({"type":"string","description":"Machine to simulate: mips (default), thumb, rp2040, arm, aarch64, x86, rv32 or esp32c3. Omit to use a 'target: id' comment in the file."})J"}},
                         {"path"}), false));
  tools.push(tool("run", "Run",
                  "Run the loaded program until it finishes, hits a breakpoint, needs input, fails, or the time limit "
                  "pauses it. Continues from where a paused program stopped; restarts a finished one. Returns the console output.",
                  schema({{"input", R"J({"type":"string","description":"Text to queue for the program's read syscalls (end lines with \\n)"})J"},
                          {"timeout_seconds", R"J({"type":"number","description":"Pause after this many seconds (default 10, max 120)"})J"}}), false));
  tools.push(tool("step", "Step",
                  "Execute one or more instructions and report which registers changed and where execution stopped.",
                  schema({{"count", R"J({"type":"integer","description":"Instructions to execute (default 1, max 10000)"})J"}}), false));
  tools.push(tool("send_input", "Send input",
                  "Type a line of input for a program waiting on a read syscall; it then continues running.",
                  schema({{"text", R"J({"type":"string","description":"The line to type (a newline is added)"})J"},
                          {"timeout_seconds", R"J({"type":"number","description":"How long to let it run afterwards (default 10)"})J"}}, {"text"}), false));
  tools.push(tool("pause", "Pause", "Pause a running program.", schema({}), false));
  tools.push(tool("reset", "Reset", "Reload the assembled program so it can run again from the start.", schema({}), false));
  tools.push(tool("backstep", "Backstep",
                  "Undo the last instructions executed (up to 2,000 are recorded while backstep is enabled).",
                  schema({{"count", R"J({"type":"integer","description":"Instructions to undo (default 1)"})J"}}), false));
  tools.push(tool("get_state", "Registers and status",
                  "Program status, the current line, all general registers, hi/lo, pc, and the recent console output.",
                  schema({{"include_float", R"J({"type":"boolean","description":"Also return the $f registers (default false)"})J"}}), true));
  tools.push(tool("read_memory", "Read memory",
                  "Read words of simulated memory at an address, label or register (e.g. 0x10010000, array, $sp).",
                  schema({{"address", R"J({"type":["string","integer"],"description":"Hex or decimal address, a label, or a register such as $sp"})J"},
                          {"count", R"J({"type":"integer","description":"Words to read (default 16, max 1024)"})J"},
                          {"format", R"J({"type":"string","enum":["hex","decimal","ascii"],"description":"How to show the words (default hex)"})J"}},
                         {"address"}), true));
  tools.push(tool("set_breakpoints", "Set breakpoints",
                  "Replace the breakpoints set through this tool with breakpoints on these source lines of the assembled file.",
                  schema({{"lines", R"J({"type":"array","items":{"type":"integer"},"description":"Source line numbers; [] clears them"})J"}}, {"lines"}), false));
  J r = J::obj();
  r.set("tools", tools);
  return r;
}

J Tools::call(const std::string& name, const J& args) {
  if (name == "get_workspace") {
    J st = state();
    J files = api_.call("GET", "/api/files");
    J out = J::obj();
    out.set("connected_to_app", J::boolean(api_.mode() == "app"));
    out.set("folder", st["agent"]["cwd"]);
    out.set("files", files);
    out.set("loaded_program", J::str(st["path"].s));
    out.set("status", J::str(statusWord(st["status"].s)));
    if (api_.mode() != "app")
      out.set("note", J::str("The Titan app is not open, so this runs a simulator of its own in the folder above. "
                             "Open the app first to watch the work there."));
    return out;
  }
  if (name == "read_file") return J::str(api_.callRaw("GET", "/api/file?path=" + urlEncode(args["path"].strOr(""))));
  if (name == "write_file") {
    std::string path = args["path"].strOr("");
    api_.call("POST", "/api/save?path=" + urlEncode(path), args["content"].strOr(""));
    return J::str("Saved " + path);
  }
  if (name == "open_folder") {
    J r = api_.call("POST", "/api/openfolder?path=" + urlEncode(args["path"].strOr("")));
    rows_.clear(); bps_.clear();
    J out = J::obj();
    out.set("folder", r["cwd"]);
    out.set("files", api_.call("GET", "/api/files"));
    return out;
  }
  if (name == "assemble") return assemble(args);
  if (name == "run") return run(args);
  if (name == "step") return step(args);
  if (name == "send_input") return sendInput(args);
  if (name == "pause") {
    api_.call("POST", "/api/pause");
    return summary(waitStopped(2, 0), 0, false);
  }
  if (name == "reset") {
    api_.call("POST", "/api/reset");
    return summary(state(), 0, false);
  }
  if (name == "backstep") {
    int count = std::max(1, std::min(2000, static_cast<int>(args["count"].numOr(1))));
    int undone = 0;
    while (undone < count && api_.call("POST", "/api/backstep")["ok"].b) undone++;
    J st = state();
    J out = summary(st, 0, false);
    out.set("undone", J::num(undone));
    out.set("stopped_at", where(st));
    if (undone < count) out.set("note", J::str("No more history to undo (backstep keeps the last 2,000 instructions)."));
    return out;
  }
  if (name == "get_state") {
    J st = state();
    J out = summary(st, 0, false);
    out.set("file", J::str(st["path"].s));
    if (st["target"].t == J::Str) out.set("target", J::str(st["target"].s));
    if (st["r"].t == J::Arr || st["regs"].t == J::Arr) {
      out.set("stopped_at", where(st));
      out.set("registers", registers(st, args["include_float"].boolOr(false)));
    }
    out.set("recent_output", J::str(tail(st["con"].s, 4000)));
    return out;
  }
  if (name == "read_memory") return readMemory(args);
  if (name == "set_breakpoints") return setBreakpoints(args);
  throw ApiError("unknown tool " + name);
}

// ---------------------------------------------------------------- JSON-RPC over stdio

void send(const J& msg) {
  std::string line = toText(msg);
  line += '\n';
  fwrite(line.data(), 1, line.size(), stdout);
  fflush(stdout);
}

J reply(const J& id, J result) {
  J m = J::obj();
  m.set("jsonrpc", J::str("2.0"));
  m.set("id", id);
  m.set("result", std::move(result));
  return m;
}

J rpcError(const J& id, int code, const std::string& message) {
  J m = J::obj();
  m.set("jsonrpc", J::str("2.0"));
  m.set("id", id);
  J e = J::obj();
  e.set("code", J::num(code));
  e.set("message", J::str(message));
  m.set("error", e);
  return m;
}

const char* kInstructions =
    "Tools for a MARS-compatible MIPS32 assembler and simulator. Typical flow: write_file (or read_file) -> "
    "assemble -> run, or set_breakpoints / step to debug, with get_state and read_memory to inspect. Programs use "
    "MARS syscalls ($v0 = 1 print int, 4 print string, 5 read int, 8 read string, 10 exit, ...). "
    "If the Titan app is open, every action shows there live; get_workspace says which folder is in use.";

}  // namespace

int runMcp() {
#ifdef _WIN32
  _setmode(_fileno(stdin), _O_BINARY);
  _setmode(_fileno(stdout), _O_BINARY);
#endif
  Tools tools;
  std::string line;
  while (std::getline(std::cin, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.find_first_not_of(" \t") == std::string::npos) continue;
    J msg;
    if (!parseJson(line, msg) || msg.t != J::Obj) { send(rpcError(J(), -32700, "parse error")); continue; }
    const J* id = msg.get("id");
    std::string method = msg["method"].strOr("");
    if (!id) continue;  // a notification (notifications/initialized, cancelled, ...)
    if (method == "initialize") {
      J r = J::obj();
      std::string v = msg["params"]["protocolVersion"].strOr("2025-06-18");
      r.set("protocolVersion", J::str(v));
      J caps = J::obj();
      caps.set("tools", J::obj());
      r.set("capabilities", caps);
      J info = J::obj();
      info.set("name", J::str("titan"));
      info.set("title", J::str("Titan MIPS simulator"));
      info.set("version", J::str("1.2"));
      r.set("serverInfo", info);
      r.set("instructions", J::str(kInstructions));
      send(reply(*id, r));
    } else if (method == "ping") {
      send(reply(*id, J::obj()));
    } else if (method == "tools/list") {
      send(reply(*id, tools.list()));
    } else if (method == "tools/call") {
      std::string name = msg["params"]["name"].strOr("");
      J result = J::obj();
      J content = J::arr();
      J text = J::obj();
      text.set("type", J::str("text"));
      try {
        J out = tools.call(name, msg["params"]["arguments"]);
        std::string body = out.t == J::Str ? out.s : toText(out, 2);
        std::string n = tools.notice();
        text.set("text", J::str(n.empty() ? body : n + "\n\n" + body));
        result.set("isError", J::boolean(false));
      } catch (const std::exception& e) {
        text.set("text", J::str(std::string("Error: ") + e.what()));
        result.set("isError", J::boolean(true));
      }
      content.push(text);
      result.set("content", content);
      send(reply(*id, result));
    } else {
      send(rpcError(*id, -32601, "method not found: " + method));
    }
  }
  return 0;
}

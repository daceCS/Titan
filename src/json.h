// SPDX-License-Identifier: GPL-2.0-or-later
// A small JSON value, parser and writer, used by the MCP server and the board files.
#pragma once
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace json {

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

inline bool parseJson(const std::string& text, J& out) {
  Parser p(text);
  out = p.value();
  p.ws();
  return p.ok && p.i == text.size();
}

inline void escape(std::string& out, const std::string& s) {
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
inline void dump(std::string& out, const J& j, int indent = -1, int depth = 0) {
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

inline std::string toText(const J& j, int indent = -1) { std::string s; dump(s, j, indent); return s; }

}  // namespace json

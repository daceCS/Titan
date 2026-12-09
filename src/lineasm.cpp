// SPDX-License-Identifier: GPL-2.0-or-later
#include "lineasm.h"

#include <cctype>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>

std::string trimStr(const std::string& s) {
  size_t a = s.find_first_not_of(" \t\r\n");
  if (a == std::string::npos) return "";
  size_t b = s.find_last_not_of(" \t\r\n");
  return s.substr(a, b - a + 1);
}

namespace {

bool isIdentStart(char c) { return isalpha(static_cast<unsigned char>(c)) || c == '_' || c == '.' || c == '$'; }
bool isIdentChar(char c) { return isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '.' || c == '$'; }

bool parseNumber(const std::string& t, int64_t& v) {
  if (t.empty()) return false;
  if (t.size() >= 3 && t[0] == '\'' && t.back() == '\'') {
    v = static_cast<unsigned char>(t[1]);
    if (t[1] == '\\' && t.size() == 4) v = t[2] == 'n' ? 10 : t[2] == 't' ? 9 : t[2] == '0' ? 0 : t[2];
    return true;
  }
  const char* p = t.c_str();
  bool neg = false;
  if (*p == '-') { neg = true; p++; } else if (*p == '+') p++;
  if (!*p) return false;
  char* end = nullptr;
  int base = 10;
  if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) base = 16;
  else if (p[0] == '0' && (p[1] == 'b' || p[1] == 'B')) { base = 2; p += 2; }
  unsigned long long u = strtoull(p, &end, base == 2 ? 2 : 0);
  if (end == p || *end) return false;
  v = neg ? -static_cast<int64_t>(u) : static_cast<int64_t>(u);
  return true;
}

// Splits a statement list at commas outside quotes and brackets.
std::vector<std::string> splitArgs(const std::string& s) {
  std::vector<std::string> out;
  std::string cur;
  bool q = false;
  char qc = 0;
  for (size_t i = 0; i < s.size(); i++) {
    char c = s[i];
    if (q) {
      cur += c;
      if (c == '\\' && i + 1 < s.size()) cur += s[++i];
      else if (c == qc) q = false;
    } else if (c == '"' || c == '\'') {
      q = true;
      qc = c;
      cur += c;
    } else if (c == ',') {
      out.push_back(trimStr(cur));
      cur.clear();
    } else cur += c;
  }
  if (!trimStr(cur).empty() || !out.empty()) out.push_back(trimStr(cur));
  return out;
}

bool parseString(const std::string& t, std::string& out) {
  if (t.size() < 2 || t[0] != '"' || t.back() != '"') return false;
  out.clear();
  for (size_t i = 1; i + 1 < t.size(); i++) {
    char c = t[i];
    if (c == '\\' && i + 2 < t.size()) {
      char n = t[++i];
      switch (n) {
        case 'n': out += '\n'; break;
        case 't': out += '\t'; break;
        case 'r': out += '\r'; break;
        case '0': out += '\0'; break;
        case '\\': out += '\\'; break;
        case '"': out += '"'; break;
        default: out += n;
      }
    } else out += c;
  }
  return true;
}

struct Stmt {
  int file = 0, line = 0;
  std::string text;          // instruction or directive, trimmed
  int litPool = -1, litIndex = -1;  // `ldr rd, =expr`: which pool and which slot
  int poolId = -1;                  // this statement is that pool (.ltorg)
  std::string litReg;
  std::vector<std::string> labels;
  bool inText = true;
};

std::string stripComment(const std::string& line, const std::vector<std::string>& marks) {
  bool q = false;
  char qc = 0;
  for (size_t i = 0; i < line.size(); i++) {
    char c = line[i];
    if (q) {
      if (c == '\\') i++;
      else if (c == qc) q = false;
      continue;
    }
    if (c == '"' || (c == '\'' && i + 2 < line.size() && line[i + 2] == '\'')) { q = true; qc = c; continue; }
    for (const auto& m : marks)
      if (line.compare(i, m.size(), m) == 0) return line.substr(0, i);
  }
  return line;
}

}  // namespace

bool evalExpr(const std::string& s0, const SymbolResolver& resolve, int64_t& out) {
  std::string s = trimStr(s0);
  if (s.empty()) return false;
  if (parseNumber(s, out)) return true;
  // label [+-] number
  size_t i = 0;
  if (!isIdentStart(s[0])) return false;
  while (i < s.size() && isIdentChar(s[i])) i++;
  std::string name = s.substr(0, i);
  uint64_t v;
  if (!resolve(name, v)) return false;
  int64_t base = static_cast<int64_t>(v);
  std::string rest = trimStr(s.substr(i));
  if (rest.empty()) { out = base; return true; }
  if (rest[0] != '+' && rest[0] != '-') return false;
  int64_t n;
  if (!parseNumber(trimStr(rest.substr(1)), n)) return false;
  out = rest[0] == '+' ? base + n : base - n;
  return true;
}

Program assembleLines(const std::vector<std::string>& files, const std::map<std::string, std::string>* sources,
                      const LineDialect& d) {
  Program p;
  p.files = files;
  p.locals.resize(1);
  std::vector<Stmt> stmts;
  std::vector<std::string> globls;

  // ---- parse
  for (size_t fi = 0; fi < files.size(); fi++) {
    std::string src;
    if (sources && sources->count(files[fi])) src = sources->at(files[fi]);
    else {
      std::ifstream in(files[fi], std::ios::binary);
      if (!in) { p.errors.push_back("cannot read " + files[fi]); return p; }
      std::stringstream ss;
      ss << in.rdbuf();
      src = ss.str();
    }
    std::istringstream lines(src);
    std::string raw;
    int ln = 0;
    bool inText = true;
    std::vector<std::string> pending;
    while (std::getline(lines, raw)) {
      ln++;
      std::string line = trimStr(stripComment(raw, d.comments));
      // leading labels
      for (;;) {
        size_t i = 0;
        if (line.empty() || !isIdentStart(line[0])) break;
        while (i < line.size() && isIdentChar(line[i])) i++;
        if (i < line.size() && line[i] == ':') {
          pending.push_back(line.substr(0, i));
          line = trimStr(line.substr(i + 1));
        } else break;
      }
      if (line.empty()) continue;
      if (line[0] == '.') {
        std::string dir = line.substr(0, line.find_first_of(" \t"));
        std::string rest = trimStr(line.substr(dir.size()));
        if (dir == ".text") { inText = true; continue; }
        if (dir == ".data" || dir == ".bss" || dir == ".rodata") { inText = false; continue; }
        if (dir == ".globl" || dir == ".global") { for (auto& a : splitArgs(rest)) globls.push_back(a); continue; }
        if (dir == ".section") { inText = rest.find("text") != std::string::npos; continue; }
        if (dir == ".syntax" || dir == ".arch" || dir == ".cpu" || dir == ".thumb" || dir == ".arm" || dir == ".code" ||
            dir == ".type" || dir == ".size" || dir == ".file" || dir == ".option" || dir == ".intel_syntax" ||
            dir == ".att_syntax" || dir == ".thumb_func" || dir == ".fpu")
          continue;
      }
      Stmt s;
      s.file = static_cast<int>(fi);
      s.line = ln;
      s.text = line;
      s.labels = pending;
      s.inText = inText;
      pending.clear();
      stmts.push_back(s);
    }
    if (!pending.empty()) {  // labels at the end of the file
      Stmt s;
      s.file = static_cast<int>(fi);
      s.line = ln;
      s.inText = inText;
      s.labels = pending;
      stmts.push_back(s);
    }
  }

  // Literal pools: each `ldr rd, =expr` uses the next .ltorg after it, or an implicit pool at
  // the end of the text.
  std::vector<std::vector<std::string>> pools;
  if (d.literals != LiteralPool::None) {
    std::vector<size_t> poolStmt;  // index of each pool's statement
    for (size_t i = 0; i < stmts.size(); i++)
      if (stmts[i].text == ".ltorg" || stmts[i].text == ".pool") poolStmt.push_back(i);
    Stmt end;
    end.text = ".ltorg";
    end.inText = true;
    stmts.push_back(end);
    poolStmt.push_back(stmts.size() - 1);
    pools.resize(poolStmt.size());
    for (size_t k = 0; k < poolStmt.size(); k++) stmts[poolStmt[k]].poolId = static_cast<int>(k);
    for (size_t i = 0; i < stmts.size(); i++) {
      Stmt& s = stmts[i];
      if (s.text.size() < 5 || !(s.text[0] == 'l' || s.text[0] == 'L') || !(s.text[1] == 'd' || s.text[1] == 'D') ||
          !(s.text[2] == 'r' || s.text[2] == 'R') || !isspace(static_cast<unsigned char>(s.text[3])))
        continue;
      std::string rest = trimStr(s.text.substr(3));
      size_t comma = rest.find(',');
      if (comma == std::string::npos) continue;
      std::string ex = trimStr(rest.substr(comma + 1));
      if (ex.empty() || ex[0] != '=') continue;
      s.litReg = trimStr(rest.substr(0, comma));
      ex = trimStr(ex.substr(1));
      size_t k = 0;
      while (poolStmt[k] < i) k++;
      s.litPool = static_cast<int>(k);
      auto& v = pools[k];
      size_t idx = 0;
      while (idx < v.size() && v[idx] != ex) idx++;
      if (idx == v.size()) v.push_back(ex);
      s.litIndex = static_cast<int>(idx);
    }
  }

  // Names that are defined somewhere in the program; anything else is not a symbol
  // (a register, say) and never resolves, even while sizing.
  std::set<std::string> defined;
  for (const auto& s : stmts) {
    for (const auto& l : s.labels) defined.insert(l);
    if (s.text.rfind(".equ", 0) == 0 || s.text.rfind(".set", 0) == 0 || s.text.rfind(".equiv", 0) == 0) {
      std::string rest = trimStr(s.text.substr(s.text.find_first_of(" \t") == std::string::npos ? s.text.size() : s.text.find_first_of(" \t")));
      defined.insert(trimStr(rest.substr(0, rest.find(','))));
    }
  }

  // ---- layout loop
  auto isDirective = [](const std::string& t) { return !t.empty() && t[0] == '.'; };
  std::map<std::string, uint64_t> syms;
  std::vector<uint32_t> addrOf(stmts.size());
  std::vector<std::vector<uint8_t>> enc(stmts.size());
  std::vector<std::string> errs;
  uint32_t textEnd = d.textBase, dataEnd = d.dataBase;
  bool settled = false, strictNext = false;

  auto align = [](uint32_t a, uint32_t n) { return n > 1 ? (a + n - 1) / n * n : a; };

  // Each pass lays the program out using the labels of the previous pass. When the
  // labels stop changing, one strict pass checks that every symbol resolves.
  for (int iter = 0; iter < 16 && !settled; iter++) {
    bool strict = strictNext;
    std::map<std::string, uint64_t> now;
    errs.clear();
    uint32_t tc = d.textBase, dc = d.dataBase;
    for (size_t i = 0; i < stmts.size(); i++) {
      Stmt& s = stmts[i];
      uint32_t& cur = s.inText ? tc : dc;
      std::vector<uint8_t>& out = enc[i];
      out.clear();
      std::string head = s.text.empty() ? "" : s.text.substr(0, s.text.find_first_of(" \t"));
      bool al = isDirective(s.text) && (head == ".align" || head == ".balign" || head == ".p2align");
      if (!s.text.empty() && !isDirective(s.text) && s.inText) cur = align(cur, d.instrAlign);
      if (al) {
        std::string a = trimStr(s.text.substr(head.size()));
        int64_t n = 0;
        parseNumber(a, n);
        uint32_t bound = head == ".balign" ? static_cast<uint32_t>(n) : 1u << (n & 31);
        cur = align(cur, bound);
      }
      addrOf[i] = cur;
      for (const auto& l : s.labels) now[l] = cur;
      if (s.text.empty() || al) continue;
      SymbolResolver res = [&](const std::string& name, uint64_t& v) {
        auto it = syms.find(name);
        if (it != syms.end()) { v = it->second; return true; }
        if (strict || !defined.count(name)) return false;
        v = cur;  // lenient: just something nearby, for sizing
        return true;
      };
      std::string err;
      if (s.litPool >= 0) {  // ldr rd, =expr  ->  ldr rd, [pc, #offset to its pool slot]
        auto pit = syms.find("\x01pool" + std::to_string(s.litPool));
        int64_t slot = (pit != syms.end() ? static_cast<int64_t>(pit->second) : static_cast<int64_t>(cur)) + 4 * s.litIndex;
        int64_t base = d.literals == LiteralPool::Arm ? static_cast<int64_t>(cur) + 8 : (static_cast<int64_t>(cur) + 4) & ~3LL;
        int64_t off = slot - base;
        bool bad = d.literals == LiteralPool::Thumb ? (off < 0 || off > 1020) : (off < -4095 || off > 4095);
        if (bad && strict) err = "literal pool is out of range of this ldr (add .ltorg closer)";
        else {
          std::string t = "ldr " + s.litReg + ", [pc, #" + std::to_string(bad ? 0 : off) + "]";
          if (!d.encode(t, cur, res, out, err) && err.empty()) err = "cannot assemble";
        }
      } else if (s.poolId >= 0) {
        const auto& v = pools[static_cast<size_t>(s.poolId)];
        if (!v.empty()) {
          cur = align(cur, 4);
          addrOf[i] = cur;
          now["\x01pool" + std::to_string(s.poolId)] = cur;
          for (const auto& ex : v) {
            int64_t val = 0;
            if (!evalExpr(ex, res, val)) { err = "cannot evaluate '" + ex + "'"; break; }
            for (int b = 0; b < 4; b++) out.push_back(static_cast<uint8_t>(static_cast<uint64_t>(val) >> (8 * b)));
          }
        }
      } else if (isDirective(s.text)) {
        std::string rest = trimStr(s.text.substr(head.size()));
        auto emit = [&](int64_t v, int n) {
          for (int k = 0; k < n; k++) out.push_back(static_cast<uint8_t>(static_cast<uint64_t>(v) >> (8 * k)));
        };
        if (head == ".word" || head == ".long" || head == ".int" || head == ".4byte" || head == ".half" ||
            head == ".short" || head == ".2byte" || head == ".byte") {
          int n = (head == ".byte") ? 1 : (head == ".half" || head == ".short" || head == ".2byte") ? 2 : 4;
          for (const auto& a : splitArgs(rest)) {
            int64_t v = 0;
            if (!evalExpr(a, res, v)) { err = "cannot evaluate '" + a + "'"; break; }
            emit(v, n);
          }
        } else if (head == ".ascii" || head == ".asciz" || head == ".string") {
          for (const auto& a : splitArgs(rest)) {
            std::string str;
            if (!parseString(a, str)) { err = "expected a quoted string"; break; }
            out.insert(out.end(), str.begin(), str.end());
            if (head != ".ascii") out.push_back(0);
          }
        } else if (head == ".space" || head == ".zero" || head == ".skip") {
          auto a = splitArgs(rest);
          int64_t n = 0, fill = 0;
          if (a.empty() || !evalExpr(a[0], res, n) || n < 0 || n > (1 << 24)) err = "bad size";
          else {
            if (a.size() > 1) evalExpr(a[1], res, fill);
            out.assign(static_cast<size_t>(n), static_cast<uint8_t>(fill));
          }
        } else if (head == ".equ" || head == ".set" || head == ".equiv") {
          auto a = splitArgs(rest);
          int64_t v = 0;
          if (a.size() != 2 || !evalExpr(a[1], res, v)) err = "bad .equ";
          else now[a[0]] = static_cast<uint64_t>(v);
        } else {
          err = "unsupported directive " + head;
        }
      } else {
        if (!d.encode(s.text, cur, res, out, err) && err.empty()) err = "cannot assemble";
      }
      if (!err.empty()) errs.push_back(files[s.file] + " line " + std::to_string(s.line) + ": " + err);
      cur += static_cast<uint32_t>(out.size());
    }
    textEnd = tc;
    dataEnd = dc;
    if (strict && !errs.empty()) break;  // labels were stable, so these errors are real
    if (now == syms) {
      if (strict) settled = true;
      strictNext = true;
    } else {
      syms = now;
      strictNext = false;
    }
  }
  if (!settled && errs.empty()) errs.push_back("instruction sizes did not settle (too many size-dependent branches)");
  if (!errs.empty()) {
    p.errors = errs;
    return p;
  }

  // ---- output
  for (size_t i = 0; i < stmts.size(); i++) {
    const Stmt& s = stmts[i];
    if (enc[i].empty()) continue;
    if (s.inText && !isDirective(s.text)) {
      AssembledWord w;
      w.addr = addrOf[i];
      w.size = static_cast<uint8_t>(enc[i].size() > 255 ? 255 : enc[i].size());
      w.bytes = enc[i];
      w.word = 0;
      for (size_t k = 0; k < 4 && k < enc[i].size(); k++) w.word |= static_cast<uint32_t>(enc[i][k]) << (8 * k);
      w.loc.file = s.file;
      w.loc.line = s.line;
      w.source = s.text;
      w.basic = s.text;
      p.text.push_back(w);
    } else {
      DataChunk c;
      c.addr = addrOf[i];
      c.bytes = enc[i];
      p.data.push_back(c);
    }
  }
  p.textEnd = textEnd;
  p.dataEnd = dataEnd;
  for (const auto& kv : syms) p.locals[0][kv.first] = static_cast<uint32_t>(kv.second);
  for (const auto& g : globls)
    if (p.locals[0].count(g)) p.globals[g] = p.locals[0][g];
  return p;
}

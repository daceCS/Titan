// SPDX-License-Identifier: GPL-2.0-or-later
#include "assembler.h"

#include <cmath>
#include <cstring>
#include <fstream>
#include <functional>
#include <memory>
#include <set>
#include <sstream>
#include <unordered_map>

#include "cpu.h"

namespace {

// ============================================================== lexer

enum TokType {
  T_IDENT, T_DIRECTIVE, T_REG, T_FREG, T_INT, T_REAL, T_STRING,
  T_COLON, T_COMMA, T_LPAREN, T_RPAREN, T_PLUS, T_MINUS, T_MACROARG,
};

struct Token {
  TokType type;
  std::string text;  // identifier / directive name / decoded string
  int64_t ival = 0;
  double rval = 0;
  int col = 0;     // 0-based start column
  int endCol = 0;  // one past end
};

const std::unordered_map<std::string, int>& regNames() {
  static const std::unordered_map<std::string, int> m = {
      {"zero", 0}, {"at", 1}, {"v0", 2}, {"v1", 3}, {"a0", 4}, {"a1", 5}, {"a2", 6}, {"a3", 7},
      {"t0", 8}, {"t1", 9}, {"t2", 10}, {"t3", 11}, {"t4", 12}, {"t5", 13}, {"t6", 14},
      {"t7", 15}, {"s0", 16}, {"s1", 17}, {"s2", 18}, {"s3", 19}, {"s4", 20}, {"s5", 21},
      {"s6", 22}, {"s7", 23}, {"t8", 24}, {"t9", 25}, {"k0", 26}, {"k1", 27}, {"gp", 28},
      {"sp", 29}, {"fp", 30}, {"s8", 30}, {"ra", 31}};
  return m;
}

bool isIdentStart(char c) { return isalpha(static_cast<unsigned char>(c)) || c == '_' || c == '.'; }
bool isIdentChar(char c) { return isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '.'; }

int decodeEscape(const std::string& s, size_t& i) {
  // s[i] is the character after the backslash; advances i past the escape.
  char c = s[i++];
  switch (c) {
    case 'n': return '\n';
    case 't': return '\t';
    case 'r': return '\r';
    case 'b': return '\b';
    case 'f': return '\f';
    case '0': return 0;
    case '\\': return '\\';
    case '\'': return '\'';
    case '"': return '"';
    default: return static_cast<unsigned char>(c);
  }
}

// Returns false and sets err on a lexical error.
bool lexLine(const std::string& s, std::vector<Token>& out, std::string& err, int& errCol) {
  out.clear();
  size_t i = 0, n = s.size();
  while (i < n) {
    char c = s[i];
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') { i++; continue; }
    if (c == '#') break;
    Token t;
    t.col = static_cast<int>(i);
    if (c == '"') {
      t.type = T_STRING;
      i++;
      bool closed = false;
      while (i < n) {
        if (s[i] == '"') { closed = true; i++; break; }
        if (s[i] == '\\' && i + 1 < n) {
          i++;
          t.text.push_back(static_cast<char>(decodeEscape(s, i)));
        } else {
          t.text.push_back(s[i++]);
        }
      }
      if (!closed) { err = "unterminated string"; errCol = t.col; return false; }
    } else if (c == '\'') {
      t.type = T_INT;
      i++;
      if (i >= n) { err = "bad character literal"; errCol = t.col; return false; }
      if (s[i] == '\\' && i + 1 < n) {
        i++;
        t.ival = decodeEscape(s, i);
      } else {
        t.ival = static_cast<unsigned char>(s[i++]);
      }
      if (i >= n || s[i] != '\'') { err = "bad character literal"; errCol = t.col; return false; }
      i++;
    } else if (c == ',') { t.type = T_COMMA; i++; }
    else if (c == '(') { t.type = T_LPAREN; i++; }
    else if (c == ')') { t.type = T_RPAREN; i++; }
    else if (c == ':') { t.type = T_COLON; i++; }
    else if (c == '+') { t.type = T_PLUS; i++; }
    else if (c == '-') { t.type = T_MINUS; i++; }
    else if (c == '$') {
      size_t j = i + 1;
      while (j < n && isIdentChar(s[j])) j++;
      std::string name = s.substr(i + 1, j - i - 1);
      i = j;
      if (name.empty()) { err = "invalid register"; errCol = t.col; return false; }
      if (name.size() >= 2 && name[0] == 'f' && name != "fp" &&
          name.find_first_not_of("0123456789", 1) == std::string::npos) {
        int v = atoi(name.c_str() + 1);
        if (v > 31) { err = "invalid floating point register $" + name; errCol = t.col; return false; }
        t.type = T_FREG;
        t.ival = v;
      } else if (name.find_first_not_of("0123456789") == std::string::npos) {
        int v = atoi(name.c_str());
        if (v > 31) { err = "invalid register $" + name; errCol = t.col; return false; }
        t.type = T_REG;
        t.ival = v;
      } else {
        auto it = regNames().find(name);
        if (it == regNames().end()) { err = "invalid register $" + name; errCol = t.col; return false; }
        t.type = T_REG;
        t.ival = it->second;
      }
      t.text = "$" + name;
    } else if (c == '%') {
      size_t j = i + 1;
      while (j < n && isIdentChar(s[j])) j++;
      t.type = T_MACROARG;
      t.text = s.substr(i, j - i);
      i = j;
    } else if (isdigit(static_cast<unsigned char>(c))) {
      size_t j = i;
      if (c == '0' && i + 1 < n && (s[i + 1] == 'x' || s[i + 1] == 'X')) {
        j = i + 2;
        while (j < n && isxdigit(static_cast<unsigned char>(s[j]))) j++;
        if (j == i + 2) { err = "bad hex literal"; errCol = t.col; return false; }
        t.type = T_INT;
        t.ival = static_cast<int64_t>(strtoull(s.substr(i + 2, j - i - 2).c_str(), nullptr, 16));
        if (s.substr(i + 2, j - i - 2).size() > 8) { err = "hex literal too large"; errCol = t.col; return false; }
      } else if (c == '0' && i + 1 < n && (s[i + 1] == 'b' || s[i + 1] == 'B') && i + 2 < n &&
                 (s[i + 2] == '0' || s[i + 2] == '1')) {
        j = i + 2;
        while (j < n && (s[j] == '0' || s[j] == '1')) j++;
        t.type = T_INT;
        t.ival = static_cast<int64_t>(strtoull(s.substr(i + 2, j - i - 2).c_str(), nullptr, 2));
      } else {
        while (j < n && isdigit(static_cast<unsigned char>(s[j]))) j++;
        bool real = false;
        if (j < n && s[j] == '.' && j + 1 < n && isdigit(static_cast<unsigned char>(s[j + 1]))) {
          real = true;
          j++;
          while (j < n && isdigit(static_cast<unsigned char>(s[j]))) j++;
        }
        if (j < n && (s[j] == 'e' || s[j] == 'E')) {
          size_t k = j + 1;
          if (k < n && (s[k] == '+' || s[k] == '-')) k++;
          if (k < n && isdigit(static_cast<unsigned char>(s[k]))) {
            real = true;
            j = k;
            while (j < n && isdigit(static_cast<unsigned char>(s[j]))) j++;
          }
        }
        std::string lit = s.substr(i, j - i);
        if (real) {
          t.type = T_REAL;
          t.rval = strtod(lit.c_str(), nullptr);
        } else {
          t.type = T_INT;
          if (lit.size() > 11) { err = "integer literal too large"; errCol = t.col; return false; }
          t.ival = strtoll(lit.c_str(), nullptr, 10);
          if (t.ival > 0xffffffffLL) { err = "integer literal too large"; errCol = t.col; return false; }
        }
      }
      if (j < n && isIdentChar(s[j]) && s[j] != '.') { err = "invalid number"; errCol = t.col; return false; }
      t.text = s.substr(i, j - i);
      i = j;
    } else if (isIdentStart(c)) {
      size_t j = i;
      while (j < n && isIdentChar(s[j])) j++;
      t.text = s.substr(i, j - i);
      t.type = c == '.' ? T_DIRECTIVE : T_IDENT;
      i = j;
    } else {
      err = std::string("unexpected character '") + c + "'";
      errCol = t.col;
      return false;
    }
    t.endCol = static_cast<int>(i);
    out.push_back(t);
  }
  return true;
}

// Replace identifier tokens according to map, preserving the rest of the text.
std::string replaceIdents(const std::string& line, const std::unordered_map<std::string, std::string>& m) {
  if (m.empty()) return line;
  std::vector<Token> toks;
  std::string err;
  int ec;
  if (!lexLine(line, toks, err, ec)) return line;
  std::string out;
  size_t last = 0;
  for (const Token& t : toks) {
    if (t.type != T_IDENT) continue;
    auto it = m.find(t.text);
    if (it == m.end()) continue;
    out += line.substr(last, t.col - last);
    out += it->second;
    last = t.endCol;
  }
  out += line.substr(last);
  return out;
}

// ============================================================== statements

enum SegId { SEG_TEXT, SEG_DATA, SEG_KTEXT, SEG_KDATA, SEG_EXTERN, NSEG };

struct Operand {
  enum Kind { REG, FREG, IMM, LABEL, MEM, REAL } kind;
  int reg = -1;  // REG/FREG, or MEM base register
  int64_t imm = 0;
  double real = 0;
  std::string label;  // LABEL, or MEM with a symbolic offset
};

struct InstrStmt {
  SegId seg;
  uint32_t addr;
  std::string mnem;
  std::vector<Operand> ops;
  SourceLoc loc;
  int col;
  int scope;
  std::string source;
  int size;
};

struct Fixup {
  size_t chunk;
  size_t offset;
  std::string label;
  int64_t off;
  SourceLoc loc;
  int scope;
};

struct MacroDef {
  std::string name;
  std::vector<std::string> params;
  std::vector<std::string> body;
  std::set<std::string> localLabels;
};

struct AsmError {
  std::string msg;
};

[[noreturn]] void bad(const std::string& m) { throw AsmError{m}; }

inline bool fitsS16(int64_t v) { return v >= -32768 && v <= 32767; }
inline bool fitsU16(int64_t v) { return v >= 0 && v <= 65535; }
// Normalizes a parsed literal to its signed 32-bit value.
inline int64_t as32(int64_t v) { return static_cast<int32_t>(static_cast<uint32_t>(v)); }

uint32_t encR(int rs, int rt, int rd, int sa, int funct) {
  return (static_cast<uint32_t>(rs) << 21) | (rt << 16) | (rd << 11) | ((sa & 31) << 6) | funct;
}
uint32_t encI(int op, int rs, int rt, int64_t imm) {
  return (static_cast<uint32_t>(op) << 26) | (rs << 21) | (rt << 16) |
         (static_cast<uint32_t>(imm) & 0xffff);
}
uint32_t encS2(int rs, int rt, int rd, int funct) { return (28u << 26) | encR(rs, rt, rd, 0, funct); }
uint32_t encF(int fmt, int ft, int fs, int fd, int funct) {
  return (17u << 26) | (fmt << 21) | (ft << 16) | (fs << 11) | (fd << 6) | funct;
}
uint32_t hiAdj(uint32_t a) { return ((a + 0x8000u) >> 16) & 0xffff; }
uint32_t hiOf(uint32_t a) { return a >> 16; }
uint32_t loOf(uint32_t a) { return a & 0xffff; }

constexpr int AT = 1;

// ============================================================== instruction expansion

struct Ctx {
  const std::vector<Operand>& ops;
  std::vector<uint32_t>& out;
  uint32_t pc0;
  bool pass2;
  std::function<uint32_t(const std::string&)> addrOf;

  size_t n() const { return ops.size(); }
  void want(size_t k) const {
    if (ops.size() != k) bad("Too few or incorrectly formatted operands. Expected " + std::to_string(k));
  }
  bool is(size_t i, Operand::Kind k) const { return i < ops.size() && ops[i].kind == k; }
  int R(size_t i) const {
    if (!is(i, Operand::REG)) bad("operand " + std::to_string(i + 1) + " must be a register");
    return ops[i].reg;
  }
  int F(size_t i) const {
    if (!is(i, Operand::FREG)) bad("operand " + std::to_string(i + 1) + " must be a floating point register");
    return ops[i].reg;
  }
  int FD(size_t i) const {
    int r = F(i);
    if (r & 1) bad("floating point register " + std::to_string(r) + " must be even-numbered for double precision");
    return r;
  }
  int64_t I(size_t i) const {
    if (!is(i, Operand::IMM)) bad("operand " + std::to_string(i + 1) + " must be an integer immediate");
    return as32(ops[i].imm);
  }
  uint32_t pc() const { return pc0 + 4 * static_cast<uint32_t>(out.size()); }
  void emit(uint32_t w) { out.push_back(w); }

  uint32_t labelAddr(const Operand& o) const {
    if (!pass2) return 0;
    return addrOf(o.label) + static_cast<uint32_t>(o.imm);
  }
  // Branch offset field for operand i (label or literal offset).
  uint32_t branchOff(size_t i) const {
    const Operand& o = ops.at(i);
    if (o.kind == Operand::IMM) return static_cast<uint32_t>(o.imm) & 0xffff;
    if (o.kind != Operand::LABEL) bad("operand " + std::to_string(i + 1) + " must be a branch label");
    if (!pass2) return 0;
    int64_t target = labelAddr(o);
    int64_t off = (target - (static_cast<int64_t>(pc()) + 4)) >> 2;
    if (!fitsS16(off)) bad("branch target " + o.label + " is out of range");
    return static_cast<uint32_t>(off) & 0xffff;
  }
  uint32_t jumpField(size_t i) const {
    const Operand& o = ops.at(i);
    uint32_t a;
    if (o.kind == Operand::IMM)
      a = static_cast<uint32_t>(o.imm);
    else if (o.kind == Operand::LABEL)
      a = labelAddr(o);
    else
      bad("operand " + std::to_string(i + 1) + " must be a jump target label");
    if (pass2 && ((a & 0xf0000000u) != ((pc() + 4) & 0xf0000000u)))
      bad("jump target is not in the same 256MB region");
    return (a >> 2) & 0x3ffffff;
  }

  // Load a 32-bit constant into register rd (MARS li expansion).
  void loadImm(int rd, int64_t v) {
    v = as32(v);
    if (fitsS16(v))
      emit(encI(9, 0, rd, v));  // addiu
    else if (fitsU16(v))
      emit(encI(13, 0, rd, v));  // ori
    else {
      emit(encI(15, 0, AT, hiOf(static_cast<uint32_t>(v))));  // lui $at
      emit(encI(13, AT, rd, loOf(static_cast<uint32_t>(v))));  // ori
    }
  }
  // Load a constant into $at for use by a following instruction.
  void loadAt(int64_t v) {
    v = as32(v);
    if (fitsS16(v))
      emit(encI(8, 0, AT, v));  // addi $at,$0,v
    else if (fitsU16(v))
      emit(encI(13, 0, AT, v));
    else {
      emit(encI(15, 0, AT, hiOf(static_cast<uint32_t>(v))));
      emit(encI(13, AT, AT, loOf(static_cast<uint32_t>(v))));
    }
  }
  // Load/store with any MARS addressing mode. reg is rt (or ft).
  void memOp(int opcode, int reg, size_t i) {
    if (i >= ops.size()) bad("Too few operands: missing memory address");
    if (ops.size() != i + 1) bad("Too many operands");
    const Operand& o = ops[i];
    if (o.kind == Operand::MEM && o.label.empty()) {
      int64_t off = as32(o.imm);
      if (fitsS16(off)) {
        emit(encI(opcode, o.reg, reg, off));
      } else {
        uint32_t a = static_cast<uint32_t>(off);
        emit(encI(15, 0, AT, hiAdj(a)));
        emit(encR(AT, o.reg, AT, 0, 33));  // addu $at,$at,base
        emit(encI(opcode, AT, reg, loOf(a)));
      }
    } else if (o.kind == Operand::IMM) {
      int64_t off = as32(o.imm);
      if (fitsS16(off)) {
        emit(encI(opcode, 0, reg, off));
      } else {
        uint32_t a = static_cast<uint32_t>(off);
        emit(encI(15, 0, AT, hiAdj(a)));
        emit(encI(opcode, AT, reg, loOf(a)));
      }
    } else if (o.kind == Operand::LABEL) {
      uint32_t a = labelAddr(o);
      emit(encI(15, 0, AT, hiAdj(a)));
      emit(encI(opcode, AT, reg, loOf(a)));
    } else if (o.kind == Operand::MEM) {
      uint32_t a = labelAddr(o);
      emit(encI(15, 0, AT, hiAdj(a)));
      emit(encR(AT, o.reg, AT, 0, 33));
      emit(encI(opcode, AT, reg, loOf(a)));
    } else {
      bad("operand " + std::to_string(i + 1) + " must be a memory address");
    }
  }
};

using Handler = std::function<void(Ctx&)>;

const std::unordered_map<std::string, Handler>& handlers() {
  static std::unordered_map<std::string, Handler> H;
  if (!H.empty()) return H;

  // ---- 3-register ALU ops with immediate pseudo forms.
  struct Alu { const char* name; int funct; int immOp; bool immUnsigned; bool hasImmForm; };
  static const Alu alu[] = {
      {"add", 32, 8, false, true},   {"addu", 33, 9, false, true}, {"sub", 34, -1, false, true},
      {"subu", 35, -1, false, true}, {"and", 36, 12, true, true},  {"or", 37, 13, true, true},
      {"xor", 38, 14, true, true},   {"nor", 39, -1, false, true}, {"slt", 42, 10, false, true},
      {"sltu", 43, 11, false, true},
  };
  for (const Alu& a : alu) {
    Alu A = a;
    H[A.name] = [A](Ctx& c) {
      if (c.n() == 3 && c.is(2, Operand::REG)) {
        c.emit(encR(c.R(1), c.R(2), c.R(0), 0, A.funct));
        return;
      }
      if (c.n() == 2 && c.is(1, Operand::REG)) {  // "add $t0,$t1" == add $t0,$t0,$t1
        c.emit(encR(c.R(0), c.R(1), c.R(0), 0, A.funct));
        return;
      }
      int rd, rs;
      int64_t v;
      if (c.n() == 3) {
        rd = c.R(0); rs = c.R(1); v = c.I(2);
      } else {
        c.want(2);
        rd = c.R(0); rs = rd; v = c.I(1);
      }
      if (A.immOp >= 0 && (A.immUnsigned ? fitsU16(v) : fitsS16(v))) {
        c.emit(encI(A.immOp, rs, rd, v));
        return;
      }
      c.loadAt(v);
      c.emit(encR(rs, AT, rd, 0, A.funct));
    };
  }
  // ---- explicit immediate instructions (with 32-bit pseudo forms).
  struct Imm { const char* name; int op; bool isUnsigned; int funct; };
  static const Imm imms[] = {
      {"addi", 8, false, 32}, {"addiu", 9, false, 33}, {"slti", 10, false, 42},
      {"sltiu", 11, false, 43}, {"andi", 12, true, 36}, {"ori", 13, true, 37}, {"xori", 14, true, 38},
  };
  for (const Imm& m : imms) {
    Imm M = m;
    H[M.name] = [M](Ctx& c) {
      int rt, rs;
      int64_t v;
      if (c.n() == 2) { rt = c.R(0); rs = rt; v = c.I(1); }
      else { c.want(3); rt = c.R(0); rs = c.R(1); v = c.I(2); }
      if (M.isUnsigned ? fitsU16(v) : fitsS16(v)) {
        c.emit(encI(M.op, rs, rt, v));
        return;
      }
      c.loadAt(v);
      c.emit(encR(rs, AT, rt, 0, M.funct));
    };
  }
  H["subi"] = [](Ctx& c) {
    c.want(3);
    int rt = c.R(0), rs = c.R(1);
    c.loadAt(c.I(2));
    c.emit(encR(rs, AT, rt, 0, 34));
  };
  H["subiu"] = [](Ctx& c) {
    c.want(3);
    int rt = c.R(0), rs = c.R(1);
    c.loadAt(c.I(2));
    c.emit(encR(rs, AT, rt, 0, 35));
  };
  H["lui"] = [](Ctx& c) {
    c.want(2);
    int64_t v = c.I(1);
    if (!fitsU16(v) && !fitsS16(v)) bad("lui immediate out of range");
    c.emit(encI(15, 0, c.R(0), v));
  };

  // ---- shifts
  struct Sh { const char* name; int funct; int vfunct; };
  static const Sh shifts[] = {{"sll", 0, 4}, {"srl", 2, 6}, {"sra", 3, 7}};
  for (const Sh& s : shifts) {
    Sh S = s;
    H[S.name] = [S](Ctx& c) {
      c.want(3);
      if (c.is(2, Operand::REG)) {
        c.emit(encR(c.R(2), c.R(1), c.R(0), 0, S.vfunct));
        return;
      }
      int64_t sa = c.I(2);
      if (sa < 0 || sa > 31) bad("shift amount must be 0-31");
      c.emit(encR(0, c.R(1), c.R(0), static_cast<int>(sa), S.funct));
    };
  }
  static const Sh vshifts[] = {{"sllv", 4, 0}, {"srlv", 6, 0}, {"srav", 7, 0}};
  for (const Sh& s : vshifts) {
    Sh S = s;
    H[S.name] = [S](Ctx& c) {
      c.want(3);
      c.emit(encR(c.R(2), c.R(1), c.R(0), 0, S.funct));
    };
  }
  H["rol"] = [](Ctx& c) {
    c.want(3);
    int rd = c.R(0), rs = c.R(1);
    if (c.is(2, Operand::REG)) {
      int rt = c.R(2);
      c.emit(encR(0, rt, AT, 0, 35));   // subu $at,$0,rt
      c.emit(encR(AT, rs, AT, 0, 6));   // srlv $at,rs,$at
      c.emit(encR(rt, rs, rd, 0, 4));   // sllv rd,rs,rt
      c.emit(encR(rd, AT, rd, 0, 37));  // or
    } else {
      int sa = static_cast<int>(c.I(2)) & 31;
      c.emit(encR(0, rs, AT, (32 - sa) & 31, 2));
      c.emit(encR(0, rs, rd, sa, 0));
      c.emit(encR(rd, AT, rd, 0, 37));
    }
  };
  H["ror"] = [](Ctx& c) {
    c.want(3);
    int rd = c.R(0), rs = c.R(1);
    if (c.is(2, Operand::REG)) {
      int rt = c.R(2);
      c.emit(encR(0, rt, AT, 0, 35));
      c.emit(encR(AT, rs, AT, 0, 4));   // sllv
      c.emit(encR(rt, rs, rd, 0, 6));   // srlv
      c.emit(encR(rd, AT, rd, 0, 37));
    } else {
      int sa = static_cast<int>(c.I(2)) & 31;
      c.emit(encR(0, rs, AT, (32 - sa) & 31, 0));
      c.emit(encR(0, rs, rd, sa, 2));
      c.emit(encR(rd, AT, rd, 0, 37));
    }
  };

  // ---- multiply / divide
  H["mult"] = [](Ctx& c) { c.want(2); c.emit(encR(c.R(0), c.R(1), 0, 0, 24)); };
  H["multu"] = [](Ctx& c) { c.want(2); c.emit(encR(c.R(0), c.R(1), 0, 0, 25)); };
  H["madd"] = [](Ctx& c) { c.want(2); c.emit(encS2(c.R(0), c.R(1), 0, 0)); };
  H["maddu"] = [](Ctx& c) { c.want(2); c.emit(encS2(c.R(0), c.R(1), 0, 1)); };
  H["msub"] = [](Ctx& c) { c.want(2); c.emit(encS2(c.R(0), c.R(1), 0, 4)); };
  H["msubu"] = [](Ctx& c) { c.want(2); c.emit(encS2(c.R(0), c.R(1), 0, 5)); };
  H["clz"] = [](Ctx& c) { c.want(2); c.emit(encS2(c.R(1), 0, c.R(0), 32)); };
  H["clo"] = [](Ctx& c) { c.want(2); c.emit(encS2(c.R(1), 0, c.R(0), 33)); };
  H["mul"] = [](Ctx& c) {
    c.want(3);
    int rd = c.R(0), rs = c.R(1);
    if (c.is(2, Operand::REG)) {
      c.emit(encS2(rs, c.R(2), rd, 2));
    } else {
      c.loadAt(c.I(2));
      c.emit(encS2(rs, AT, rd, 2));
    }
  };
  H["mulu"] = [](Ctx& c) {
    c.want(3);
    int rd = c.R(0), rs = c.R(1), rt;
    if (c.is(2, Operand::REG)) rt = c.R(2); else { c.loadAt(c.I(2)); rt = AT; }
    c.emit(encR(rs, rt, 0, 0, 25));
    c.emit(encR(0, 0, rd, 0, 18));
  };
  H["mulo"] = [](Ctx& c) {
    c.want(3);
    int rd = c.R(0), rs = c.R(1), rt;
    if (c.is(2, Operand::REG)) rt = c.R(2); else { c.loadAt(c.I(2)); rt = AT; }
    c.emit(encR(rs, rt, 0, 0, 24));      // mult
    c.emit(encR(0, 0, AT, 0, 16));       // mfhi $at
    c.emit(encR(0, 0, rd, 0, 18));       // mflo rd
    c.emit(encR(0, rd, rd, 31, 3));      // sra rd,rd,31
    c.emit(encI(4, AT, rd, 1));          // beq $at,rd,+1
    c.emit(encR(0, 0, 0, 0, 13));        // break
    c.emit(encR(0, 0, rd, 0, 18));       // mflo rd
  };
  H["mulou"] = [](Ctx& c) {
    c.want(3);
    int rd = c.R(0), rs = c.R(1), rt;
    if (c.is(2, Operand::REG)) rt = c.R(2); else { c.loadAt(c.I(2)); rt = AT; }
    c.emit(encR(rs, rt, 0, 0, 25));
    c.emit(encR(0, 0, AT, 0, 16));
    c.emit(encI(4, AT, 0, 1));
    c.emit(encR(0, 0, 0, 0, 13));
    c.emit(encR(0, 0, rd, 0, 18));
  };
  struct Dv { const char* name; int funct; int mf; };
  static const Dv divs[] = {{"div", 26, 18}, {"divu", 27, 18}, {"rem", 26, 16}, {"remu", 27, 16}};
  for (const Dv& d : divs) {
    Dv V = d;
    H[V.name] = [V](Ctx& c) {
      bool isRem = V.mf == 16;
      if (c.n() == 2 && !isRem) {
        c.emit(encR(c.R(0), c.R(1), 0, 0, V.funct));
        return;
      }
      c.want(3);
      int rd = c.R(0), rs = c.R(1);
      if (c.is(2, Operand::REG)) {
        int rt = c.R(2);
        c.emit(encI(5, rt, 0, 1));      // bne rt,$0,+1
        c.emit(encR(0, 0, 0, 0, 13));   // break
        c.emit(encR(rs, rt, 0, 0, V.funct));
      } else {
        c.loadAt(c.I(2));
        c.emit(encR(rs, AT, 0, 0, V.funct));
      }
      c.emit(encR(0, 0, rd, 0, V.mf));
    };
  }
  H["mfhi"] = [](Ctx& c) { c.want(1); c.emit(encR(0, 0, c.R(0), 0, 16)); };
  H["mflo"] = [](Ctx& c) { c.want(1); c.emit(encR(0, 0, c.R(0), 0, 18)); };
  H["mthi"] = [](Ctx& c) { c.want(1); c.emit(encR(c.R(0), 0, 0, 0, 17)); };
  H["mtlo"] = [](Ctx& c) { c.want(1); c.emit(encR(c.R(0), 0, 0, 0, 19)); };
  H["movn"] = [](Ctx& c) { c.want(3); c.emit(encR(c.R(1), c.R(2), c.R(0), 0, 11)); };
  H["movz"] = [](Ctx& c) { c.want(3); c.emit(encR(c.R(1), c.R(2), c.R(0), 0, 10)); };
  for (int tf = 0; tf < 2; tf++) {
    H[tf ? "movt" : "movf"] = [tf](Ctx& c) {
      int cc = 0;
      if (c.n() == 3) cc = static_cast<int>(c.I(2)); else c.want(2);
      if (cc < 0 || cc > 7) bad("condition flag must be 0-7");
      c.emit(encR(c.R(1), (cc << 2) | tf, c.R(0), 0, 1));
    };
  }

  // ---- simple pseudo ops
  H["move"] = [](Ctx& c) { c.want(2); c.emit(encR(0, c.R(1), c.R(0), 0, 33)); };
  H["neg"] = [](Ctx& c) { c.want(2); c.emit(encR(0, c.R(1), c.R(0), 0, 34)); };
  H["negu"] = [](Ctx& c) { c.want(2); c.emit(encR(0, c.R(1), c.R(0), 0, 35)); };
  H["not"] = [](Ctx& c) { c.want(2); c.emit(encR(c.R(1), 0, c.R(0), 0, 39)); };
  H["abs"] = [](Ctx& c) {
    c.want(2);
    int rd = c.R(0), rs = c.R(1);
    c.emit(encR(0, rs, AT, 31, 3));    // sra $at,rs,31
    c.emit(encR(AT, rs, rd, 0, 38));   // xor rd,$at,rs
    c.emit(encR(rd, AT, rd, 0, 35));   // subu rd,rd,$at
  };
  H["li"] = [](Ctx& c) { c.want(2); c.loadImm(c.R(0), c.I(1)); };
  H["la"] = [](Ctx& c) {
    c.want(2);
    int rd = c.R(0);
    const Operand& o = c.ops[1];
    if (o.kind == Operand::LABEL) {
      uint32_t a = c.labelAddr(o);
      c.emit(encI(15, 0, AT, hiOf(a)));
      c.emit(encI(13, AT, rd, loOf(a)));
    } else if (o.kind == Operand::MEM && o.label.empty()) {
      int64_t v = as32(o.imm);
      if (fitsS16(v)) {
        c.emit(encI(8, o.reg, rd, v));
      } else {
        uint32_t a = static_cast<uint32_t>(v);
        c.emit(encI(15, 0, AT, hiOf(a)));
        c.emit(encI(13, AT, AT, loOf(a)));
        c.emit(encR(o.reg, AT, rd, 0, 32));
      }
    } else if (o.kind == Operand::MEM) {
      uint32_t a = c.labelAddr(o);
      c.emit(encI(15, 0, AT, hiOf(a)));
      c.emit(encI(13, AT, AT, loOf(a)));
      c.emit(encR(o.reg, AT, rd, 0, 32));
    } else if (o.kind == Operand::IMM) {
      int64_t v = as32(o.imm);
      if (fitsS16(v)) {
        c.emit(encI(8, 0, rd, v));
      } else {
        uint32_t a = static_cast<uint32_t>(v);
        c.emit(encI(15, 0, AT, hiOf(a)));
        c.emit(encI(13, AT, rd, loOf(a)));
      }
    } else {
      bad("operand 2 must be an address");
    }
  };

  // ---- set pseudo ops
  auto setOp = [](const char* name, bool isUnsigned, int kind) {
    // kind: 0 seq, 1 sne, 2 sge, 3 sgt, 4 sle
    return [isUnsigned, kind](Ctx& c) {
      c.want(3);
      int rd = c.R(0), rs = c.R(1), rt;
      int sltF = isUnsigned ? 43 : 42;
      if (c.is(2, Operand::REG)) {
        rt = c.R(2);
      } else {
        int64_t v = c.I(2);
        if (kind == 2 && fitsS16(v)) {  // sge rd,rs,imm: slti + invert
          c.emit(encI(isUnsigned ? 11 : 10, rs, rd, v));
          c.emit(encI(13, 0, AT, 1));
          c.emit(encR(AT, rd, rd, 0, 35));
          return;
        }
        c.loadAt(v);
        rt = AT;
      }
      switch (kind) {
        case 0:
          c.emit(encR(rs, rt, rd, 0, 35));   // subu rd,rs,rt
          c.emit(encI(13, 0, AT, 1));        // ori $at,$0,1
          c.emit(encR(rd, AT, rd, 0, 43));   // sltu rd,rd,$at
          break;
        case 1:
          c.emit(encR(rs, rt, rd, 0, 35));
          c.emit(encR(0, rd, rd, 0, 43));    // sltu rd,$0,rd
          break;
        case 2:
          c.emit(encR(rs, rt, rd, 0, sltF));
          c.emit(encI(13, 0, AT, 1));
          c.emit(encR(AT, rd, rd, 0, 35));   // subu rd,$at,rd
          break;
        case 3:
          c.emit(encR(rt, rs, rd, 0, sltF));
          break;
        case 4:
          c.emit(encR(rt, rs, rd, 0, sltF));
          c.emit(encI(13, 0, AT, 1));
          c.emit(encR(AT, rd, rd, 0, 35));
          break;
      }
    };
  };
  H["seq"] = setOp("seq", false, 0);
  H["sne"] = setOp("sne", false, 1);
  H["sge"] = setOp("sge", false, 2);
  H["sgeu"] = setOp("sgeu", true, 2);
  H["sgt"] = setOp("sgt", false, 3);
  H["sgtu"] = setOp("sgtu", true, 3);
  H["sle"] = setOp("sle", false, 4);
  H["sleu"] = setOp("sleu", true, 4);

  // ---- branches
  for (int bne = 0; bne < 2; bne++) {
    H[bne ? "bne" : "beq"] = [bne](Ctx& c) {
      c.want(3);
      int rs = c.R(0), rt;
      if (c.is(1, Operand::REG)) rt = c.R(1); else { c.loadAt(c.I(1)); rt = AT; }
      c.emit(encI(bne ? 5 : 4, rs, rt, c.branchOff(2)));
    };
  }
  H["beqz"] = [](Ctx& c) { c.want(2); c.emit(encI(4, c.R(0), 0, c.branchOff(1))); };
  H["bnez"] = [](Ctx& c) { c.want(2); c.emit(encI(5, c.R(0), 0, c.branchOff(1))); };
  H["b"] = [](Ctx& c) { c.want(1); c.emit(encI(1, 0, 1, c.branchOff(0))); };  // bgez $0
  H["blez"] = [](Ctx& c) { c.want(2); c.emit(encI(6, c.R(0), 0, c.branchOff(1))); };
  H["bgtz"] = [](Ctx& c) { c.want(2); c.emit(encI(7, c.R(0), 0, c.branchOff(1))); };
  H["bltz"] = [](Ctx& c) { c.want(2); c.emit(encI(1, c.R(0), 0, c.branchOff(1))); };
  H["bgez"] = [](Ctx& c) { c.want(2); c.emit(encI(1, c.R(0), 1, c.branchOff(1))); };
  H["bltzal"] = [](Ctx& c) { c.want(2); c.emit(encI(1, c.R(0), 16, c.branchOff(1))); };
  H["bgezal"] = [](Ctx& c) { c.want(2); c.emit(encI(1, c.R(0), 17, c.branchOff(1))); };
  H["bal"] = [](Ctx& c) { c.want(1); c.emit(encI(1, 0, 17, c.branchOff(0))); };

  // Compare-and-branch pseudo ops. swap: compare (rt, rs) instead of (rs, rt);
  // onTrue: branch if the slt result is nonzero.
  auto cmpBr = [](bool isUnsigned, bool swap, bool onTrue) {
    return [=](Ctx& c) {
      c.want(3);
      int rs = c.R(0);
      int sltF = isUnsigned ? 43 : 42;
      if (c.is(1, Operand::REG)) {
        int rt = c.R(1);
        if (swap)
          c.emit(encR(rt, rs, AT, 0, sltF));
        else
          c.emit(encR(rs, rt, AT, 0, sltF));
      } else {
        int64_t v = c.I(1);
        if (!swap && fitsS16(v)) {
          c.emit(encI(isUnsigned ? 11 : 10, rs, AT, v));  // slti(u) $at,rs,v
        } else {
          c.loadAt(v);
          if (swap)
            c.emit(encR(AT, rs, AT, 0, sltF));
          else
            c.emit(encR(rs, AT, AT, 0, sltF));
        }
      }
      c.emit(encI(onTrue ? 5 : 4, AT, 0, c.branchOff(2)));
    };
  };
  H["blt"] = cmpBr(false, false, true);
  H["bltu"] = cmpBr(true, false, true);
  H["bge"] = cmpBr(false, false, false);
  H["bgeu"] = cmpBr(true, false, false);
  H["bgt"] = cmpBr(false, true, true);
  H["bgtu"] = cmpBr(true, true, true);
  H["ble"] = cmpBr(false, true, false);
  H["bleu"] = cmpBr(true, true, false);

  // ---- jumps
  H["j"] = [](Ctx& c) {
    c.want(1);
    if (c.is(0, Operand::REG)) { c.emit(encR(c.R(0), 0, 0, 0, 8)); return; }
    c.emit((2u << 26) | c.jumpField(0));
  };
  H["jal"] = [](Ctx& c) {
    if (c.n() == 1 && c.is(0, Operand::REG)) { c.emit(encR(c.R(0), 0, 31, 0, 9)); return; }
    c.want(1);
    c.emit((3u << 26) | c.jumpField(0));
  };
  H["jr"] = [](Ctx& c) { c.want(1); c.emit(encR(c.R(0), 0, 0, 0, 8)); };
  H["jalr"] = [](Ctx& c) {
    if (c.n() == 1) c.emit(encR(c.R(0), 0, 31, 0, 9));
    else { c.want(2); c.emit(encR(c.R(1), 0, c.R(0), 0, 9)); }
  };

  // ---- traps
  struct Tr { const char* name; int funct; int regimm; };
  static const Tr traps[] = {{"tge", 48, 8}, {"tgeu", 49, 9}, {"tlt", 50, 10},
                             {"tltu", 51, 11}, {"teq", 52, 12}, {"tne", 54, 14}};
  for (const Tr& t : traps) {
    Tr T = t;
    H[T.name] = [T](Ctx& c) {
      c.want(2);
      if (c.is(1, Operand::REG))
        c.emit(encR(c.R(0), c.R(1), 0, 0, T.funct));
      else
        c.emit(encI(1, c.R(0), T.regimm, c.I(1)));
    };
    H[std::string(T.name) + "i"] = [T](Ctx& c) {
      c.want(2);
      int64_t v = c.I(1);
      if (!fitsS16(v)) bad("trap immediate out of range");
      c.emit(encI(1, c.R(0), T.regimm, v));
    };
  }

  // ---- system
  H["syscall"] = [](Ctx& c) { c.want(0); c.emit(12); };
  H["break"] = [](Ctx& c) {
    if (c.n() == 0) { c.emit(13); return; }
    c.want(1);
    c.emit((static_cast<uint32_t>(c.I(0) & 0xfffff) << 6) | 13);
  };
  H["eret"] = [](Ctx& c) { c.want(0); c.emit(0x42000018); };
  H["nop"] = [](Ctx& c) { c.want(0); c.emit(0); };
  H["sync"] = [](Ctx& c) { c.emit(15); };
  H["mfc0"] = [](Ctx& c) { c.want(2); c.emit(0x40000000u | (c.R(0) << 16) | (c.R(1) << 11)); };
  H["mtc0"] = [](Ctx& c) { c.want(2); c.emit(0x40800000u | (c.R(0) << 16) | (c.R(1) << 11)); };

  // ---- loads and stores
  struct Ls { const char* name; int op; bool fp; bool dbl; };
  static const Ls ls[] = {
      {"lb", 32, false, false}, {"lh", 33, false, false},  {"lwl", 34, false, false},
      {"lw", 35, false, false}, {"lbu", 36, false, false}, {"lhu", 37, false, false},
      {"lwr", 38, false, false}, {"sb", 40, false, false}, {"sh", 41, false, false},
      {"swl", 42, false, false}, {"sw", 43, false, false}, {"swr", 46, false, false},
      {"ll", 48, false, false}, {"sc", 56, false, false},  {"lwc1", 49, true, false},
      {"l.s", 49, true, false}, {"swc1", 57, true, false}, {"s.s", 57, true, false},
      {"ldc1", 53, true, true}, {"l.d", 53, true, true},   {"sdc1", 61, true, true},
      {"s.d", 61, true, true},
  };
  for (const Ls& l : ls) {
    Ls L = l;
    H[L.name] = [L](Ctx& c) {
      int reg = L.fp ? (L.dbl ? c.FD(0) : c.F(0)) : c.R(0);
      c.memOp(L.op, reg, 1);
    };
  }
  H["ulw"] = [](Ctx& c) {
    c.want(2);
    int rt = c.R(0);
    const Operand& o = c.ops[1];
    if (o.kind != Operand::MEM || !o.label.empty() || !fitsS16(o.imm + 3)) bad("ulw requires offset(base) addressing");
    c.emit(encI(34, o.reg, rt, o.imm + 3));  // lwl
    c.emit(encI(38, o.reg, rt, o.imm));      // lwr
  };
  H["usw"] = [](Ctx& c) {
    c.want(2);
    int rt = c.R(0);
    const Operand& o = c.ops[1];
    if (o.kind != Operand::MEM || !o.label.empty() || !fitsS16(o.imm + 3)) bad("usw requires offset(base) addressing");
    c.emit(encI(42, o.reg, rt, o.imm + 3));  // swl
    c.emit(encI(46, o.reg, rt, o.imm));      // swr
  };

  // ---- coprocessor 1
  H["mfc1"] = [](Ctx& c) { c.want(2); c.emit(0x44000000u | (c.R(0) << 16) | (c.F(1) << 11)); };
  H["mtc1"] = [](Ctx& c) { c.want(2); c.emit(0x44800000u | (c.R(0) << 16) | (c.F(1) << 11)); };
  H["mfc1.d"] = [](Ctx& c) {
    c.want(2);
    int rt = c.R(0), fs = c.FD(1);
    if (rt == 31) bad("register $31 cannot be used: requires a register pair");
    c.emit(0x44000000u | (rt << 16) | (fs << 11));
    c.emit(0x44000000u | ((rt + 1) << 16) | ((fs + 1) << 11));
  };
  H["mtc1.d"] = [](Ctx& c) {
    c.want(2);
    int rt = c.R(0), fs = c.FD(1);
    if (rt == 31) bad("register $31 cannot be used: requires a register pair");
    c.emit(0x44800000u | (rt << 16) | (fs << 11));
    c.emit(0x44800000u | ((rt + 1) << 16) | ((fs + 1) << 11));
  };
  for (int dbl = 0; dbl < 2; dbl++) {
    std::string sfx = dbl ? ".d" : ".s";
    int fmt = dbl ? 17 : 16;
    struct Ar { const char* name; int funct; };
    static const Ar ar3[] = {{"add", 0}, {"sub", 1}, {"mul", 2}, {"div", 3}};
    for (const Ar& a : ar3) {
      int funct = a.funct;
      H[a.name + sfx] = [=](Ctx& c) {
        c.want(3);
        if (dbl)
          c.emit(encF(fmt, c.FD(2), c.FD(1), c.FD(0), funct));
        else
          c.emit(encF(fmt, c.F(2), c.F(1), c.F(0), funct));
      };
    }
    static const Ar ar2[] = {{"sqrt", 4}, {"abs", 5}, {"mov", 6}, {"neg", 7}};
    for (const Ar& a : ar2) {
      int funct = a.funct;
      H[a.name + sfx] = [=](Ctx& c) {
        c.want(2);
        if (dbl)
          c.emit(encF(fmt, 0, c.FD(1), c.FD(0), funct));
        else
          c.emit(encF(fmt, 0, c.F(1), c.F(0), funct));
      };
    }
    static const Ar cvtw[] = {{"round.w", 12}, {"trunc.w", 13}, {"ceil.w", 14}, {"floor.w", 15}, {"cvt.w", 36}};
    for (const Ar& a : cvtw) {
      int funct = a.funct;
      H[a.name + sfx] = [=](Ctx& c) {
        c.want(2);
        c.emit(encF(fmt, 0, dbl ? c.FD(1) : c.F(1), c.F(0), funct));
      };
    }
    static const Ar cmp[] = {{"c.eq", 50}, {"c.lt", 60}, {"c.le", 62}};
    for (const Ar& a : cmp) {
      int funct = a.funct;
      H[a.name + sfx] = [=](Ctx& c) {
        int cc = 0;
        size_t b = 0;
        if (c.n() == 3) { cc = static_cast<int>(c.I(0)); b = 1; } else c.want(2);
        if (cc < 0 || cc > 7) bad("condition flag must be 0-7");
        int fs = dbl ? c.FD(b) : c.F(b), ft = dbl ? c.FD(b + 1) : c.F(b + 1);
        c.emit(encF(fmt, ft, fs, cc << 2, funct));
      };
    }
    for (int tf = 0; tf < 2; tf++) {
      H[(tf ? "movt" : "movf") + sfx] = [=](Ctx& c) {
        int cc = 0;
        if (c.n() == 3) cc = static_cast<int>(c.I(2)); else c.want(2);
        if (cc < 0 || cc > 7) bad("condition flag must be 0-7");
        int fd = dbl ? c.FD(0) : c.F(0), fs = dbl ? c.FD(1) : c.F(1);
        c.emit(encF(fmt, (cc << 2) | tf, fs, fd, 17));
      };
    }
    H["movn" + sfx] = [=](Ctx& c) {
      c.want(3);
      c.emit(encF(fmt, c.R(2), dbl ? c.FD(1) : c.F(1), dbl ? c.FD(0) : c.F(0), 19));
    };
    H["movz" + sfx] = [=](Ctx& c) {
      c.want(3);
      c.emit(encF(fmt, c.R(2), dbl ? c.FD(1) : c.F(1), dbl ? c.FD(0) : c.F(0), 18));
    };
  }
  H["cvt.s.d"] = [](Ctx& c) { c.want(2); c.emit(encF(17, 0, c.FD(1), c.F(0), 32)); };
  H["cvt.s.w"] = [](Ctx& c) { c.want(2); c.emit(encF(20, 0, c.F(1), c.F(0), 32)); };
  H["cvt.d.s"] = [](Ctx& c) { c.want(2); c.emit(encF(16, 0, c.F(1), c.FD(0), 33)); };
  H["cvt.d.w"] = [](Ctx& c) { c.want(2); c.emit(encF(20, 0, c.F(1), c.FD(0), 33)); };
  for (int tf = 0; tf < 2; tf++) {
    H[tf ? "bc1t" : "bc1f"] = [tf](Ctx& c) {
      int cc = 0;
      size_t b = 0;
      if (c.n() == 2) { cc = static_cast<int>(c.I(0)); b = 1; } else c.want(1);
      if (cc < 0 || cc > 7) bad("condition flag must be 0-7");
      c.emit(0x45000000u | (cc << 18) | (tf << 16) | c.branchOff(b));
    };
  }

  // A raw data word placed in the text segment (".word" in .text).
  H[".word"] = [](Ctx& c) {
    for (size_t i = 0; i < c.n(); i++) {
      const Operand& o = c.ops[i];
      if (o.kind == Operand::IMM) c.emit(static_cast<uint32_t>(o.imm));
      else if (o.kind == Operand::LABEL) c.emit(c.labelAddr(o));
      else bad(".word value must be an integer or label");
    }
  };
  return H;
}

// ============================================================== assembler driver

class Assembler {
 public:
  const std::map<std::string, std::string>* sources = nullptr;
  Assembler(Program& p, const AssemblerOptions& o) : prog_(p), opts_(o) {
    seg_[SEG_TEXT] = {layout::TEXT_BASE};
    seg_[SEG_DATA] = {layout::DATA_BASE};
    seg_[SEG_KTEXT] = {layout::KTEXT_BASE};
    seg_[SEG_KDATA] = {layout::KDATA_BASE};
    seg_[SEG_EXTERN] = {layout::EXTERN_BASE};
  }

  void run(const std::vector<std::string>& files) {
    prog_.locals.resize(files.size());
    globlNames_.resize(files.size());
    for (size_t i = 0; i < files.size(); i++) {
      cur_ = SEG_TEXT;
      autoAlign_ = true;
      eqv_.clear();
      macros_.clear();
      processFile(files[i], static_cast<int>(i), 0);
      flushLabels();
    }
    // Promote .globl symbols.
    for (size_t s = 0; s < files.size(); s++) {
      for (const auto& g : globlNames_[s]) {
        auto it = prog_.locals[s].find(g.first);
        if (it == prog_.locals[s].end()) {
          error(g.second, 0, "label \"" + g.first + "\" declared global but not defined");
          continue;
        }
        if (prog_.globals.count(g.first) && prog_.globals[g.first] != it->second)
          error(g.second, 0, "global label \"" + g.first + "\" is defined in more than one file");
        prog_.globals[g.first] = it->second;
      }
    }
    if (!prog_.errors.empty()) return;
    pass2();
  }

 private:
  struct Segment {
    uint32_t cur;
  };

  Program& prog_;
  AssemblerOptions opts_;
  Segment seg_[NSEG];
  SegId cur_ = SEG_TEXT;
  bool autoAlign_ = true;
  std::unordered_map<std::string, std::string> eqv_;
  std::vector<MacroDef> macros_;
  int macroCounter_ = 0;
  std::vector<std::pair<std::string, SourceLoc>> pending_;
  std::vector<InstrStmt> instrs_;
  std::vector<Fixup> fixups_;
  std::vector<std::vector<std::pair<std::string, SourceLoc>>> globlNames_;
  int scope_ = 0;

  void error(const SourceLoc& loc, int col, const std::string& msg) {
    std::ostringstream ss;
    ss << "Error in " << prog_.files[loc.file] << " line " << loc.line;
    if (col > 0) ss << " column " << col;
    ss << ": " << msg;
    prog_.errors.push_back(ss.str());
  }
  void warn(const SourceLoc& loc, const std::string& msg) {
    std::ostringstream ss;
    ss << "Warning in " << prog_.files[loc.file] << " line " << loc.line << ": " << msg;
    if (opts_.warningsAreErrors)
      prog_.errors.push_back(ss.str());
    else
      prog_.warnings.push_back(ss.str());
  }

  int fileIndex(const std::string& path) {
    for (size_t i = 0; i < prog_.files.size(); i++)
      if (prog_.files[i] == path) return static_cast<int>(i);
    prog_.files.push_back(path);
    return static_cast<int>(prog_.files.size() - 1);
  }

  bool isTextSeg(SegId s) const { return s == SEG_TEXT || s == SEG_KTEXT; }

  void defineLabel(const std::string& name, uint32_t addr, const SourceLoc& loc) {
    auto& tab = prog_.locals[scope_];
    if (tab.count(name)) {
      error(loc, 0, "label \"" + name + "\" already defined");
      return;
    }
    tab[name] = addr;
  }

  void flushLabels() {
    for (auto& p : pending_) defineLabel(p.first, seg_[cur_].cur, p.second);
    pending_.clear();
  }

  void alignCur(uint32_t a) {
    uint32_t& c = seg_[cur_].cur;
    c = (c + a - 1) & ~(a - 1);
  }

  // ---- file / line processing

  void processFile(const std::string& path, int scope, int depth) {
    std::unique_ptr<std::istream> inp;
    if (sources && sources->count(path))
      inp.reset(new std::istringstream(sources->at(path)));
    else
      inp.reset(new std::ifstream(path, std::ios::binary));
    std::istream& in = *inp;
    int fi = fileIndex(path);
    if (!in) {
      prog_.errors.push_back("Error: cannot open file " + path);
      return;
    }
    if (depth > 10) {
      prog_.errors.push_back("Error: .include nesting too deep at " + path);
      return;
    }
    scope_ = scope;
    std::string line;
    int lineNo = 0;
    MacroDef* collecting = nullptr;
    SourceLoc macroLoc;
    while (std::getline(in, line)) {
      lineNo++;
      if (!line.empty() && line.back() == '\r') line.pop_back();
      SourceLoc loc{fi, lineNo};
      std::vector<Token> toks;
      std::string err;
      int ec = 0;
      bool lexOk = lexLine(line, toks, err, ec);
      if (collecting) {
        if (lexOk && !toks.empty() && toks[0].type == T_DIRECTIVE && toks[0].text == ".end_macro") {
          collecting = nullptr;
          continue;
        }
        if (lexOk && !toks.empty() && toks[0].type == T_DIRECTIVE && toks[0].text == ".macro") {
          error(loc, 1, "nested macro definitions are not allowed");
          continue;
        }
        collecting->body.push_back(line);
        if (lexOk) {
          for (size_t i = 0; i + 1 < toks.size() && toks[i].type == T_IDENT && toks[i + 1].type == T_COLON; i += 2)
            collecting->localLabels.insert(toks[i].text);
        }
        continue;
      }
      if (lexOk && !toks.empty() && toks[0].type == T_DIRECTIVE && toks[0].text == ".macro") {
        MacroDef m;
        if (toks.size() < 2 || toks[1].type != T_IDENT) {
          error(loc, toks[0].col + 1, ".macro requires a name");
          continue;
        }
        m.name = toks[1].text;
        for (size_t i = 2; i < toks.size(); i++) {
          if (toks[i].type == T_MACROARG) m.params.push_back(toks[i].text);
          else if (toks[i].type == T_COMMA || toks[i].type == T_LPAREN || toks[i].type == T_RPAREN) continue;
          else error(loc, toks[i].col + 1, "invalid macro parameter \"" + toks[i].text + "\"");
        }
        macros_.push_back(m);
        collecting = &macros_.back();
        macroLoc = loc;
        continue;
      }
      if (lexOk && !toks.empty() && toks[0].type == T_DIRECTIVE && toks[0].text == ".end_macro") {
        error(loc, 1, ".end_macro without .macro");
        continue;
      }
      if (lexOk && !toks.empty() && toks[0].type == T_DIRECTIVE && toks[0].text == ".include") {
        if (toks.size() != 2 || toks[1].type != T_STRING) {
          error(loc, toks[0].col + 1, ".include requires a quoted file name");
          continue;
        }
        std::string inc = toks[1].text;
        if (!inc.empty() && inc[0] != '/') {
          size_t slash = path.find_last_of('/');
          if (slash != std::string::npos) inc = path.substr(0, slash + 1) + inc;
        }
        processFile(inc, scope, depth + 1);
        scope_ = scope;
        continue;
      }
      processLine(line, loc, 0);
    }
    if (collecting) error(macroLoc, 1, "macro \"" + collecting->name + "\" has no .end_macro");
  }

  void processLine(const std::string& rawLine, const SourceLoc& loc, int depth) {
    std::string line = rawLine;
    // .eqv definitions and substitution.
    {
      std::vector<Token> t0;
      std::string err;
      int ec;
      if (lexLine(line, t0, err, ec) && !t0.empty() && t0[0].type == T_DIRECTIVE && t0[0].text == ".eqv") {
        if (t0.size() < 3 || t0[1].type != T_IDENT) {
          error(loc, t0[0].col + 1, ".eqv requires a name and a value");
          return;
        }
        std::string val = line.substr(t0[2].col);
        size_t hash = std::string::npos;
        bool inStr = false;
        for (size_t i = 0; i < val.size(); i++) {
          if (val[i] == '"') inStr = !inStr;
          if (val[i] == '#' && !inStr) { hash = i; break; }
        }
        if (hash != std::string::npos) val = val.substr(0, hash);
        while (!val.empty() && isspace(static_cast<unsigned char>(val.back()))) val.pop_back();
        eqv_[t0[1].text] = replaceIdents(val, eqv_);
        return;
      }
    }
    line = replaceIdents(line, eqv_);

    std::vector<Token> toks;
    std::string err;
    int ec = 0;
    if (!lexLine(line, toks, err, ec)) {
      error(loc, ec + 1, err);
      return;
    }
    size_t i = 0;
    while (i + 1 < toks.size() && toks[i].type == T_IDENT && toks[i + 1].type == T_COLON) {
      pending_.push_back({toks[i].text, loc});
      i += 2;
    }
    if (i >= toks.size()) return;
    const Token& first = toks[i];
    std::vector<Token> rest(toks.begin() + i + 1, toks.end());

    try {
      if (first.type == T_DIRECTIVE) {
        directive(first, rest, loc, line);
        return;
      }
      if (first.type != T_IDENT) {
        error(loc, first.col + 1, "\"" + line.substr(first.col, first.endCol - first.col) +
                                      "\" is not a recognized operator");
        return;
      }
      // Macro call?
      if (const MacroDef* m = findMacro(first.text, rest, line)) {
        expandMacro(*m, rest, line, loc, depth);
        return;
      }
      instruction(first, rest, loc, line);
    } catch (AsmError& e) {
      error(loc, first.col + 1, e.msg);
    }
  }

  // Splits macro-call arguments; returns raw text pieces.
  static std::vector<std::string> macroArgs(const std::vector<Token>& rest, const std::string& line, bool byComma) {
    std::vector<Token> t = rest;
    if (t.size() >= 2 && t.front().type == T_LPAREN && t.back().type == T_RPAREN) {
      t.erase(t.begin());
      t.pop_back();
    }
    std::vector<std::string> args;
    if (t.empty()) return args;
    if (byComma) {
      size_t start = 0;
      int depth = 0;
      for (size_t i = 0; i <= t.size(); i++) {
        if (i == t.size() || (t[i].type == T_COMMA && depth == 0)) {
          if (i > start) {
            int b = t[start].col, e = t[i - 1].endCol;
            std::string piece = line.substr(b, e - b);
            if (t[start].type == T_STRING) piece = line.substr(b, e - b);
            args.push_back(piece);
          } else {
            args.push_back("");
          }
          start = i + 1;
        } else if (t[i].type == T_LPAREN) {
          depth++;
        } else if (t[i].type == T_RPAREN) {
          depth--;
        }
      }
    } else {
      for (const Token& tk : t) {
        if (tk.type == T_COMMA) continue;
        args.push_back(line.substr(tk.col, tk.endCol - tk.col));
      }
    }
    return args;
  }

  const MacroDef* findMacro(const std::string& name, const std::vector<Token>& rest, const std::string& line) {
    if (macros_.empty()) return nullptr;
    size_t nComma = macroArgs(rest, line, true).size();
    size_t nTok = macroArgs(rest, line, false).size();
    for (auto it = macros_.rbegin(); it != macros_.rend(); ++it) {
      if (it->name != name) continue;
      if (it->params.size() == nComma || it->params.size() == nTok) return &*it;
    }
    for (auto it = macros_.rbegin(); it != macros_.rend(); ++it)
      if (it->name == name)
        bad("macro \"" + name + "\" called with wrong number of arguments");
    return nullptr;
  }

  void expandMacro(const MacroDef& m, const std::vector<Token>& rest, const std::string& line,
                   const SourceLoc& loc, int depth) {
    if (depth > 100) bad("macro expansion nested too deeply (recursive macro?)");
    std::vector<std::string> args = macroArgs(rest, line, true);
    if (args.size() != m.params.size()) args = macroArgs(rest, line, false);
    int id = ++macroCounter_;
    std::unordered_map<std::string, std::string> labelMap;
    for (const auto& l : m.localLabels) labelMap[l] = l + "_M" + std::to_string(id);
    for (const std::string& bodyLine : m.body) {
      // Substitute %params (longest names first to avoid prefix clashes).
      std::string s;
      for (size_t i = 0; i < bodyLine.size();) {
        if (bodyLine[i] == '%') {
          size_t j = i + 1;
          while (j < bodyLine.size() && isIdentChar(bodyLine[j])) j++;
          std::string pname = bodyLine.substr(i, j - i);
          bool found = false;
          for (size_t p = 0; p < m.params.size(); p++) {
            if (m.params[p] == pname) {
              s += args[p];
              found = true;
              break;
            }
          }
          if (!found) s += pname;
          i = j;
        } else {
          s.push_back(bodyLine[i++]);
        }
      }
      s = replaceIdents(s, labelMap);
      processLine(s, loc, depth + 1);
    }
  }

  // ---- operand parsing

  static std::vector<Operand> parseOperands(const std::vector<Token>& t) {
    std::vector<Operand> ops;
    size_t i = 0;
    auto parseInt = [&](int64_t& v) -> bool {
      size_t j = i;
      int sign = 1;
      if (j < t.size() && (t[j].type == T_PLUS || t[j].type == T_MINUS)) {
        if (t[j].type == T_MINUS) sign = -1;
        j++;
      }
      if (j < t.size() && t[j].type == T_INT) {
        v = sign * t[j].ival;
        i = j + 1;
        return true;
      }
      return false;
    };
    auto parseParenReg = [&](int& reg) -> bool {
      if (i + 2 < t.size() + 0 && t[i].type == T_LPAREN && t[i + 1].type == T_REG && t[i + 2].type == T_RPAREN) {
        reg = static_cast<int>(t[i + 1].ival);
        i += 3;
        return true;
      }
      return false;
    };
    while (i < t.size()) {
      if (t[i].type == T_COMMA) {
        i++;
        continue;
      }
      Operand o;
      int64_t v;
      if (t[i].type == T_REG) {
        o.kind = Operand::REG;
        o.reg = static_cast<int>(t[i].ival);
        i++;
      } else if (t[i].type == T_FREG) {
        o.kind = Operand::FREG;
        o.reg = static_cast<int>(t[i].ival);
        i++;
      } else if (t[i].type == T_REAL ||
                 ((t[i].type == T_MINUS || t[i].type == T_PLUS) && i + 1 < t.size() && t[i + 1].type == T_REAL)) {
        double sgn = 1;
        if (t[i].type == T_MINUS) { sgn = -1; i++; }
        else if (t[i].type == T_PLUS) i++;
        o.kind = Operand::REAL;
        o.real = sgn * t[i].rval;
        i++;
      } else if (t[i].type == T_LPAREN) {
        int reg;
        if (!parseParenReg(reg)) bad("invalid memory operand");
        o.kind = Operand::MEM;
        o.reg = reg;
      } else if (parseInt(v)) {
        int reg;
        if (i < t.size() && parseParenReg(reg)) {
          o.kind = Operand::MEM;
          o.reg = reg;
          o.imm = v;
        } else {
          o.kind = Operand::IMM;
          o.imm = v;
        }
      } else if (t[i].type == T_IDENT) {
        o.kind = Operand::LABEL;
        o.label = t[i].text;
        i++;
        if (i + 1 < t.size() && (t[i].type == T_PLUS || t[i].type == T_MINUS) && t[i + 1].type == T_INT) {
          o.imm = (t[i].type == T_MINUS ? -1 : 1) * t[i + 1].ival;
          i += 2;
        }
        int reg;
        if (i < t.size() && parseParenReg(reg)) {
          o.kind = Operand::MEM;
          o.reg = reg;
        }
      } else if (t[i].type == T_STRING) {
        bad("string operand not allowed here");
      } else {
        bad("invalid operand \"" + t[i].text + "\"");
      }
      ops.push_back(o);
    }
    return ops;
  }

  void instruction(const Token& first, const std::vector<Token>& rest, const SourceLoc& loc, const std::string& line) {
    std::string mnem = first.text;
    for (auto& ch : mnem) ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));
    const auto& H = handlers();
    auto it = H.find(mnem);
    if (it == H.end()) bad("\"" + first.text + "\" is not a recognized operator");
    if (!isTextSeg(cur_)) bad("instruction \"" + first.text + "\" cannot appear in a data segment");
    alignCur(4);
    flushLabels();
    InstrStmt st;
    st.seg = cur_;
    st.addr = seg_[cur_].cur;
    st.mnem = mnem;
    st.ops = parseOperands(rest);
    st.loc = loc;
    st.col = first.col + 1;
    st.scope = scope_;
    st.source = line;
    std::vector<uint32_t> words;
    Ctx c{st.ops, words, st.addr, false, nullptr};
    it->second(c);
    st.size = static_cast<int>(words.size());
    if (!opts_.allowPseudo && st.size > 1 && mnem != ".word")
      bad("pseudo-instruction \"" + mnem + "\" is not allowed (pseudo-instructions disabled)");
    seg_[cur_].cur += 4 * st.size;
    instrs_.push_back(st);
  }

  // ---- directives

  DataChunk& newChunk(uint32_t addr) {
    if (!prog_.data.empty()) {
      DataChunk& last = prog_.data.back();
      if (last.addr + last.bytes.size() == addr) return last;
    }
    prog_.data.push_back(DataChunk{addr, {}});
    return prog_.data.back();
  }

  void emitBytes(const void* p, size_t n) {
    DataChunk& ch = newChunk(seg_[cur_].cur);
    const uint8_t* b = static_cast<const uint8_t*>(p);
    ch.bytes.insert(ch.bytes.end(), b, b + n);
    seg_[cur_].cur += static_cast<uint32_t>(n);
  }

  void setSegment(SegId s, const std::vector<Token>& rest, const SourceLoc& loc) {
    flushLabels();
    cur_ = s;
    autoAlign_ = true;
    if (!rest.empty()) {
      if (rest.size() != 1 || rest[0].type != T_INT) {
        error(loc, rest[0].col + 1, "segment address must be an integer");
        return;
      }
      seg_[s].cur = static_cast<uint32_t>(rest[0].ival);
    }
  }

  void directive(const Token& d, const std::vector<Token>& rest, const SourceLoc& loc, const std::string& line) {
    const std::string& name = d.text;
    if (name == ".text") return setSegment(SEG_TEXT, rest, loc);
    if (name == ".data") return setSegment(SEG_DATA, rest, loc);
    if (name == ".ktext") return setSegment(SEG_KTEXT, rest, loc);
    if (name == ".kdata") return setSegment(SEG_KDATA, rest, loc);
    if (name == ".globl" || name == ".global") {
      for (const Token& t : rest) {
        if (t.type == T_COMMA) continue;
        if (t.type != T_IDENT) bad(".globl requires label names");
        globlNames_[scope_].push_back({t.text, loc});
      }
      return;
    }
    if (name == ".extern") {
      if (rest.size() < 2 || rest[0].type != T_IDENT) bad(".extern requires a label and a size");
      size_t k = 1;
      if (rest[k].type == T_COMMA) k++;
      if (k >= rest.size() || rest[k].type != T_INT) bad(".extern size must be an integer");
      uint32_t& c = seg_[SEG_EXTERN].cur;
      c = (c + 3) & ~3u;
      defineLabel(rest[0].text, c, loc);
      globlNames_[scope_].push_back({rest[0].text, loc});
      c += static_cast<uint32_t>(rest[k].ival);
      return;
    }
    if (name == ".set") {
      warn(loc, ".set directive is ignored");
      return;
    }
    if (name == ".align") {
      if (rest.size() != 1 || rest[0].type != T_INT || rest[0].ival < 0 || rest[0].ival > 3)
        bad(".align requires an integer 0-3");
      if (rest[0].ival == 0) {
        autoAlign_ = false;
        return;
      }
      alignCur(1u << rest[0].ival);
      flushLabels();
      return;
    }
    if (name == ".space") {
      if (rest.size() != 1 || rest[0].type != T_INT || rest[0].ival < 0) bad(".space requires a non-negative integer");
      if (isTextSeg(cur_)) bad(".space cannot appear in the text segment");
      flushLabels();
      seg_[cur_].cur += static_cast<uint32_t>(rest[0].ival);
      return;
    }
    if (name == ".ascii" || name == ".asciiz") {
      if (isTextSeg(cur_)) bad(name + " cannot appear in the text segment");
      flushLabels();
      bool any = false;
      for (const Token& t : rest) {
        if (t.type == T_COMMA) continue;
        if (t.type != T_STRING) bad(name + " requires string literals");
        emitBytes(t.text.data(), t.text.size());
        if (name == ".asciiz") {
          uint8_t z = 0;
          emitBytes(&z, 1);
        }
        any = true;
      }
      if (!any) bad(name + " requires a string");
      return;
    }
    if (name == ".byte" || name == ".half" || name == ".word" || name == ".float" || name == ".double") {
      dataValues(name, rest, loc, line);
      return;
    }
    bad("unrecognized directive \"" + name + "\"");
  }

  void dataValues(const std::string& name, const std::vector<Token>& rest, const SourceLoc& loc, const std::string& line) {
    int size = name == ".byte" ? 1 : name == ".half" ? 2 : name == ".double" ? 8 : 4;
    bool isFloat = name == ".float" || name == ".double";
    if (isTextSeg(cur_)) {
      if (name != ".word") bad(name + " cannot appear in the text segment");
      std::vector<Token> r = rest;
      Token fake;
      fake.type = T_IDENT;
      fake.text = ".word";
      fake.col = 0;
      // Route through the instruction path so label values resolve in pass 2.
      alignCur(4);
      flushLabels();
      InstrStmt st;
      st.seg = cur_;
      st.addr = seg_[cur_].cur;
      st.mnem = ".word";
      st.ops = parseOperands(r);
      st.loc = loc;
      st.col = 1;
      st.scope = scope_;
      st.source = line;
      st.size = static_cast<int>(st.ops.size());
      seg_[cur_].cur += 4 * st.size;
      instrs_.push_back(st);
      return;
    }
    if (autoAlign_) alignCur(static_cast<uint32_t>(size));
    flushLabels();
    size_t i = 0;
    bool any = false;
    while (i < rest.size()) {
      if (rest[i].type == T_COMMA) {
        i++;
        continue;
      }
      // value
      int sign = 1;
      size_t start = i;
      if (rest[i].type == T_MINUS || rest[i].type == T_PLUS) {
        if (rest[i].type == T_MINUS) sign = -1;
        i++;
      }
      if (i >= rest.size()) bad("missing value");
      const Token& v = rest[i];
      bool isLabel = false;
      std::string label;
      int64_t ival = 0, loff = 0;
      double rval = 0;
      if (v.type == T_INT) {
        ival = sign * v.ival;
        rval = static_cast<double>(ival);
        i++;
      } else if (v.type == T_REAL) {
        if (!isFloat) bad(name + " does not accept floating point values");
        rval = sign * v.rval;
        i++;
      } else if (v.type == T_IDENT && size == 4 && !isFloat && sign == 1 && start == i) {
        isLabel = true;
        label = v.text;
        i++;
        if (i + 1 < rest.size() && (rest[i].type == T_PLUS || rest[i].type == T_MINUS) && rest[i + 1].type == T_INT) {
          loff = (rest[i].type == T_MINUS ? -1 : 1) * rest[i + 1].ival;
          i += 2;
        }
      } else {
        bad("invalid value \"" + v.text + "\" for " + name);
      }
      // optional ": count"
      int64_t count = 1;
      if (i + 1 < rest.size() && rest[i].type == T_COLON && rest[i + 1].type == T_INT) {
        count = rest[i + 1].ival;
        i += 2;
      }
      for (int64_t k = 0; k < count; k++) {
        uint8_t buf[8];
        if (isLabel) {
          DataChunk& ch = newChunk(seg_[cur_].cur);
          fixups_.push_back(Fixup{static_cast<size_t>(&ch - &prog_.data[0]), ch.bytes.size(), label, loff, loc, scope_});
          uint32_t z = 0;
          memcpy(buf, &z, 4);
          emitBytes(buf, 4);
        } else if (name == ".float") {
          float fv = static_cast<float>(rval);
          memcpy(buf, &fv, 4);
          emitBytes(buf, 4);
        } else if (name == ".double") {
          memcpy(buf, &rval, 8);
          emitBytes(buf, 8);
        } else {
          int64_t lim = size == 1 ? 0xff : size == 2 ? 0xffff : 0xffffffffLL;
          int64_t neglim = size == 1 ? -128 : size == 2 ? -32768 : INT32_MIN;
          if (ival > lim || ival < neglim) warn(loc, "value " + std::to_string(ival) + " truncated to fit " + name);
          uint32_t u = static_cast<uint32_t>(ival);
          memcpy(buf, &u, size);
          emitBytes(buf, size);
        }
      }
      any = true;
    }
    if (!any) bad(name + " requires at least one value");
  }

  // ---- pass 2

  uint32_t resolve(const std::string& label, int scope) {
    auto& tab = prog_.locals[scope];
    auto it = tab.find(label);
    if (it != tab.end()) return it->second;
    auto g = prog_.globals.find(label);
    if (g != prog_.globals.end()) return g->second;
    bad("Symbol \"" + label + "\" not found in symbol table");
  }

  void pass2() {
    const auto& H = handlers();
    for (const InstrStmt& st : instrs_) {
      std::vector<uint32_t> words;
      int scope = st.scope;
      Ctx c{st.ops, words, st.addr, true, [this, scope](const std::string& l) { return resolve(l, scope); }};
      try {
        H.at(st.mnem)(c);
      } catch (AsmError& e) {
        error(st.loc, st.col, e.msg);
        continue;
      }
      if (static_cast<int>(words.size()) != st.size) {
        error(st.loc, st.col, "internal error: expansion size changed between passes");
        continue;
      }
      for (size_t k = 0; k < words.size(); k++) {
        AssembledWord w;
        w.addr = st.addr + 4 * static_cast<uint32_t>(k);
        w.word = words[k];
        w.loc = st.loc;
        w.source = st.source;
        prog_.text.push_back(w);
        if (st.seg == SEG_TEXT) prog_.textEnd = std::max(prog_.textEnd, w.addr + 4);
        else prog_.ktextEnd = std::max(prog_.ktextEnd, w.addr + 4);
      }
    }
    for (const Fixup& f : fixups_) {
      try {
        uint32_t a = resolve(f.label, f.scope) + static_cast<uint32_t>(f.off);
        memcpy(&prog_.data[f.chunk].bytes[f.offset], &a, 4);
      } catch (AsmError& e) {
        error(f.loc, 0, e.msg);
      }
    }
    for (const DataChunk& ch : prog_.data)
      prog_.dataEnd = std::max<uint32_t>(prog_.dataEnd, ch.addr + static_cast<uint32_t>(ch.bytes.size()));
  }
};

}  // namespace

bool Program::lookup(const std::string& name, uint32_t& addr) const {
  auto g = globals.find(name);
  if (g != globals.end()) {
    addr = g->second;
    return true;
  }
  if (!locals.empty()) {
    auto l = locals[0].find(name);
    if (l != locals[0].end()) {
      addr = l->second;
      return true;
    }
  }
  return false;
}

std::string Program::describe(uint32_t addr) const {
  for (const AssembledWord& w : text) {
    if (w.addr == addr) {
      std::ostringstream ss;
      ss << files[w.loc.file] << " line " << w.loc.line;
      return ss.str();
    }
  }
  return "";
}

Program assemble(const std::vector<std::string>& files, const AssemblerOptions& opts,
                 const std::map<std::string, std::string>* sources) {
  Program p;
  p.textEnd = layout::TEXT_BASE;
  p.ktextEnd = layout::KTEXT_BASE;
  for (const auto& f : files) p.files.push_back(f);
  Assembler a(p, opts);
  a.sources = sources;
  a.run(files);
  return p;
}

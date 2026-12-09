// SPDX-License-Identifier: GPL-2.0-or-later
#include "rv32asm.h"

#include <cctype>
#include <cstdlib>
#include <cstring>
#include <map>

namespace {

const char* const kAbi[32] = {"zero", "ra", "sp", "gp", "tp",  "t0", "t1", "t2", "s0", "s1", "a0",
                              "a1",   "a2", "a3", "a4", "a5",  "a6", "a7", "s2", "s3", "s4", "s5",
                              "s6",   "s7", "s8", "s9", "s10", "s11", "t3", "t4", "t5", "t6"};

std::string lowerStr(std::string s) {
  for (auto& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
  return s;
}

struct Enc {
  std::vector<uint8_t>& out;
  void word(uint32_t w) {
    for (int i = 0; i < 4; i++) out.push_back(static_cast<uint8_t>(w >> (8 * i)));
  }
};

uint32_t rType(uint32_t f7, int rs2, int rs1, uint32_t f3, int rd, uint32_t op) {
  return (f7 << 25) | (rs2 << 20) | (rs1 << 15) | (f3 << 12) | (rd << 7) | op;
}
uint32_t iType(int32_t imm, int rs1, uint32_t f3, int rd, uint32_t op) {
  return ((static_cast<uint32_t>(imm) & 0xfff) << 20) | (rs1 << 15) | (f3 << 12) | (rd << 7) | op;
}
uint32_t sType(int32_t imm, int rs2, int rs1, uint32_t f3, uint32_t op) {
  uint32_t u = static_cast<uint32_t>(imm);
  return (((u >> 5) & 0x7f) << 25) | (rs2 << 20) | (rs1 << 15) | (f3 << 12) | ((u & 0x1f) << 7) | op;
}
uint32_t bType(int32_t imm, int rs2, int rs1, uint32_t f3) {
  uint32_t u = static_cast<uint32_t>(imm);
  return (((u >> 12) & 1) << 31) | (((u >> 5) & 0x3f) << 25) | (rs2 << 20) | (rs1 << 15) | (f3 << 12) |
         (((u >> 1) & 0xf) << 8) | (((u >> 11) & 1) << 7) | 0x63;
}
uint32_t uType(uint32_t imm20, int rd, uint32_t op) { return ((imm20 & 0xfffff) << 12) | (rd << 7) | op; }
uint32_t jType(int32_t imm, int rd) {
  uint32_t u = static_cast<uint32_t>(imm);
  return (((u >> 20) & 1) << 31) | (((u >> 1) & 0x3ff) << 21) | (((u >> 11) & 1) << 20) | (((u >> 12) & 0xff) << 12) |
         (rd << 7) | 0x6f;
}

struct RDef { uint32_t f7, f3; };
const std::map<std::string, RDef> kR = {
    {"add", {0, 0}},  {"sub", {0x20, 0}}, {"sll", {0, 1}},   {"slt", {0, 2}},    {"sltu", {0, 3}},
    {"xor", {0, 4}},  {"srl", {0, 5}},    {"sra", {0x20, 5}}, {"or", {0, 6}},     {"and", {0, 7}},
    {"mul", {1, 0}},  {"mulh", {1, 1}},   {"mulhsu", {1, 2}}, {"mulhu", {1, 3}},  {"div", {1, 4}},
    {"divu", {1, 5}}, {"rem", {1, 6}},    {"remu", {1, 7}}};
const std::map<std::string, uint32_t> kI = {{"addi", 0}, {"slti", 2}, {"sltiu", 3}, {"xori", 4}, {"ori", 6}, {"andi", 7}};
const std::map<std::string, uint32_t> kShiftI = {{"slli", 1}, {"srli", 5}, {"srai", 5}};
const std::map<std::string, uint32_t> kLoad = {{"lb", 0}, {"lh", 1}, {"lw", 2}, {"lbu", 4}, {"lhu", 5}};
const std::map<std::string, uint32_t> kStore = {{"sb", 0}, {"sh", 1}, {"sw", 2}};
const std::map<std::string, uint32_t> kBranch = {{"beq", 0}, {"bne", 1}, {"blt", 4}, {"bge", 5}, {"bltu", 6}, {"bgeu", 7}};

}  // namespace

int rv32RegNumber(const std::string& name) {
  std::string n = lowerStr(name);
  if (n == "fp") return 8;
  for (int i = 0; i < 32; i++)
    if (n == kAbi[i]) return i;
  if (n.size() >= 2 && n[0] == 'x' && isdigit(static_cast<unsigned char>(n[1]))) {
    char* e = nullptr;
    long v = strtol(n.c_str() + 1, &e, 10);
    if (!*e && v >= 0 && v < 32) return static_cast<int>(v);
  }
  return -1;
}

bool rv32Encode(const std::string& stmt, uint32_t addr, const SymbolResolver& resolve, std::vector<uint8_t>& out,
                std::string& err) {
  Enc e{out};
  size_t sp = stmt.find_first_of(" \t");
  std::string op = lowerStr(stmt.substr(0, sp));
  std::string rest = sp == std::string::npos ? "" : trimStr(stmt.substr(sp));
  std::vector<std::string> a;
  {  // split at commas outside parentheses
    std::string cur;
    int depth = 0;
    for (char c : rest) {
      if (c == '(') depth++;
      if (c == ')') depth--;
      if (c == ',' && depth == 0) { a.push_back(trimStr(cur)); cur.clear(); }
      else cur += c;
    }
    if (!trimStr(cur).empty()) a.push_back(trimStr(cur));
  }

  auto fail = [&](const std::string& m) { err = m; return false; };
  auto reg = [&](size_t i, int& r) {
    if (i >= a.size() || (r = rv32RegNumber(a[i])) < 0) { err = "expected a register in operand " + std::to_string(i + 1); return false; }
    return true;
  };
  // Immediate, label, or %hi(sym) / %lo(sym).
  auto value = [&](const std::string& t, int64_t& v) -> bool {
    std::string s = trimStr(t);
    bool hi = s.rfind("%hi(", 0) == 0, lo = s.rfind("%lo(", 0) == 0;
    if (hi || lo) {
      if (s.back() != ')') return false;
      int64_t x;
      if (!evalExpr(s.substr(4, s.size() - 5), resolve, x)) return false;
      v = hi ? static_cast<int64_t>((static_cast<uint32_t>(x) + 0x800) >> 12) : ((x & 0xfff) ^ 0x800) - 0x800;
      return true;
    }
    return evalExpr(s, resolve, v);
  };
  auto imm = [&](size_t i, int64_t& v) {
    if (i >= a.size() || !value(a[i], v)) { err = "bad or undefined immediate in operand " + std::to_string(i + 1); return false; }
    return true;
  };
  auto target = [&](size_t i, int64_t& off) {  // pc-relative
    int64_t t;
    if (i >= a.size() || !evalExpr(a[i], resolve, t)) { err = "undefined label in operand " + std::to_string(i + 1); return false; }
    off = t - static_cast<int64_t>(addr);
    return true;
  };
  // off(rs1) or (rs1)
  auto mem = [&](size_t i, int64_t& off, int& rs1) {
    if (i >= a.size()) { err = "expected a memory operand"; return false; }
    const std::string& s = a[i];
    size_t lp = s.find('('), rp = s.rfind(')');
    if (lp == std::string::npos || rp == std::string::npos || rp < lp) { err = "expected offset(register)"; return false; }
    std::string o = trimStr(s.substr(0, lp));
    off = 0;
    if (!o.empty() && !value(o, off)) { err = "bad offset"; return false; }
    rs1 = rv32RegNumber(trimStr(s.substr(lp + 1, rp - lp - 1)));
    if (rs1 < 0) { err = "bad base register"; return false; }
    return true;
  };
  auto fits12 = [](int64_t v) { return v >= -2048 && v <= 2047; };
  auto need = [&](size_t n) {
    if (a.size() != n) { err = op + " takes " + std::to_string(n) + " operand(s)"; return false; }
    return true;
  };

  int rd, rs1, rs2;
  int64_t v, off;

  if (kR.count(op)) {
    if (!need(3) || !reg(0, rd) || !reg(1, rs1) || !reg(2, rs2)) return false;
    e.word(rType(kR.at(op).f7, rs2, rs1, kR.at(op).f3, rd, 0x33));
    return true;
  }
  if (kI.count(op)) {
    if (!need(3) || !reg(0, rd) || !reg(1, rs1) || !imm(2, v)) return false;
    if (!fits12(v)) return fail("immediate " + std::to_string(v) + " does not fit in 12 bits");
    e.word(iType(static_cast<int32_t>(v), rs1, kI.at(op), rd, 0x13));
    return true;
  }
  if (kShiftI.count(op)) {
    if (!need(3) || !reg(0, rd) || !reg(1, rs1) || !imm(2, v)) return false;
    if (v < 0 || v > 31) return fail("shift amount must be 0-31");
    e.word(iType(static_cast<int32_t>(v) | (op == "srai" ? 0x400 : 0), rs1, kShiftI.at(op), rd, 0x13));
    return true;
  }
  if (kLoad.count(op)) {
    if (!need(2) || !reg(0, rd) || !mem(1, off, rs1)) return false;
    if (!fits12(off)) return fail("offset does not fit in 12 bits");
    e.word(iType(static_cast<int32_t>(off), rs1, kLoad.at(op), rd, 0x03));
    return true;
  }
  if (kStore.count(op)) {
    if (!need(2) || !reg(0, rs2) || !mem(1, off, rs1)) return false;
    if (!fits12(off)) return fail("offset does not fit in 12 bits");
    e.word(sType(static_cast<int32_t>(off), rs2, rs1, kStore.at(op), 0x23));
    return true;
  }
  auto branch = [&](uint32_t f3, int r1, int r2, size_t ti) {
    if (!target(ti, off)) return false;
    if (off < -4096 || off > 4094 || (off & 1)) return fail("branch target out of range");
    e.word(bType(static_cast<int32_t>(off), r2, r1, f3));
    return true;
  };
  if (kBranch.count(op)) {
    if (!need(3) || !reg(0, rs1) || !reg(1, rs2)) return false;
    return branch(kBranch.at(op), rs1, rs2, 2);
  }
  if (op == "beqz" || op == "bnez" || op == "bltz" || op == "bgez" || op == "blez" || op == "bgtz") {
    if (!need(2) || !reg(0, rs1)) return false;
    if (op == "beqz") return branch(0, rs1, 0, 1);
    if (op == "bnez") return branch(1, rs1, 0, 1);
    if (op == "bltz") return branch(4, rs1, 0, 1);
    if (op == "bgez") return branch(5, rs1, 0, 1);
    if (op == "blez") return branch(5, 0, rs1, 1);
    return branch(4, 0, rs1, 1);  // bgtz
  }
  if (op == "bgt" || op == "ble" || op == "bgtu" || op == "bleu") {
    if (!need(3) || !reg(0, rs1) || !reg(1, rs2)) return false;
    uint32_t f3 = op == "bgt" ? 4 : op == "ble" ? 5 : op == "bgtu" ? 6 : 7;
    return branch(f3, rs2, rs1, 2);  // swapped operands
  }
  if (op == "lui" || op == "auipc") {
    if (!need(2) || !reg(0, rd) || !imm(1, v)) return false;
    if (v < -(1 << 19) || v > 0xfffff) return fail("immediate does not fit in 20 bits");
    e.word(uType(static_cast<uint32_t>(v), rd, op == "lui" ? 0x37 : 0x17));
    return true;
  }
  if (op == "jal") {
    if (a.size() == 1) { rd = 1; if (!target(0, off)) return false; }
    else if (!need(2) || !reg(0, rd) || !target(1, off)) return false;
    if (off < -(1 << 20) || off >= (1 << 20) || (off & 1)) return fail("jump target out of range");
    e.word(jType(static_cast<int32_t>(off), rd));
    return true;
  }
  if (op == "j") {
    if (!need(1) || !target(0, off)) return false;
    if (off < -(1 << 20) || off >= (1 << 20) || (off & 1)) return fail("jump target out of range");
    e.word(jType(static_cast<int32_t>(off), 0));
    return true;
  }
  if (op == "jalr") {
    if (a.size() == 1) { if (!reg(0, rs1)) return false; e.word(iType(0, rs1, 0, 1, 0x67)); return true; }
    if (a.size() == 2 && a[1].find('(') != std::string::npos) {
      if (!reg(0, rd) || !mem(1, off, rs1)) return false;
      e.word(iType(static_cast<int32_t>(off), rs1, 0, rd, 0x67));
      return true;
    }
    if (a.size() == 2) { if (!reg(0, rd) || !reg(1, rs1)) return false; e.word(iType(0, rs1, 0, rd, 0x67)); return true; }
    if (!need(3) || !reg(0, rd) || !reg(1, rs1) || !imm(2, v)) return false;
    e.word(iType(static_cast<int32_t>(v), rs1, 0, rd, 0x67));
    return true;
  }
  if (op == "jr") { if (!need(1) || !reg(0, rs1)) return false; e.word(iType(0, rs1, 0, 0, 0x67)); return true; }
  if (op == "ret") { if (!need(0)) return false; e.word(iType(0, 1, 0, 0, 0x67)); return true; }
  if (op == "nop") { if (!need(0)) return false; e.word(iType(0, 0, 0, 0, 0x13)); return true; }
  if (op == "ecall") { if (!need(0)) return false; e.word(0x00000073); return true; }
  if (op == "ebreak") { if (!need(0)) return false; e.word(0x00100073); return true; }
  if (op == "fence") { e.word(0x0ff0000f); return true; }
  if (op == "mv") { if (!need(2) || !reg(0, rd) || !reg(1, rs1)) return false; e.word(iType(0, rs1, 0, rd, 0x13)); return true; }
  if (op == "not") { if (!need(2) || !reg(0, rd) || !reg(1, rs1)) return false; e.word(iType(-1, rs1, 4, rd, 0x13)); return true; }
  if (op == "neg") { if (!need(2) || !reg(0, rd) || !reg(1, rs2)) return false; e.word(rType(0x20, rs2, 0, 0, rd, 0x33)); return true; }
  if (op == "seqz") { if (!need(2) || !reg(0, rd) || !reg(1, rs1)) return false; e.word(iType(1, rs1, 3, rd, 0x13)); return true; }
  if (op == "snez") { if (!need(2) || !reg(0, rd) || !reg(1, rs2)) return false; e.word(rType(0, rs2, 0, 3, rd, 0x33)); return true; }
  if (op == "sltz") { if (!need(2) || !reg(0, rd) || !reg(1, rs1)) return false; e.word(rType(0, 0, rs1, 2, rd, 0x33)); return true; }
  if (op == "sgtz") { if (!need(2) || !reg(0, rd) || !reg(1, rs2)) return false; e.word(rType(0, rs2, 0, 2, rd, 0x33)); return true; }
  if (op == "li") {
    if (!need(2) || !reg(0, rd)) return false;
    if (!evalExpr(a[1], resolve, v)) return fail("li needs a number or a defined constant (.equ)");
    if (v < -2147483648LL || v > 4294967295LL) return fail("li value does not fit in 32 bits");
    int32_t x = static_cast<int32_t>(static_cast<uint32_t>(v));
    if (fits12(x)) { e.word(iType(x, 0, 0, rd, 0x13)); return true; }
    uint32_t hi = (static_cast<uint32_t>(x) + 0x800) >> 12;
    int32_t lo = x - static_cast<int32_t>(hi << 12);
    e.word(uType(hi, rd, 0x37));
    e.word(iType(lo, rd, 0, rd, 0x13));
    return true;
  }
  if (op == "la") {  // pc-relative, always two instructions so sizes never depend on the symbol
    if (!need(2) || !reg(0, rd) || !target(1, off)) return false;
    uint32_t hi = (static_cast<uint32_t>(off) + 0x800) >> 12;
    int32_t lo = static_cast<int32_t>(off) - static_cast<int32_t>(hi << 12);
    e.word(uType(hi, rd, 0x17));
    e.word(iType(lo, rd, 0, rd, 0x13));
    return true;
  }
  if (op == "call" || op == "tail") {
    if (!need(1) || !target(0, off)) return false;
    uint32_t hi = (static_cast<uint32_t>(off) + 0x800) >> 12;
    int32_t lo = static_cast<int32_t>(off) - static_cast<int32_t>(hi << 12);
    int link = op == "call" ? 1 : 0, tmp = op == "call" ? 1 : 6;
    e.word(uType(hi, tmp, 0x17));
    e.word(iType(lo, tmp, 0, link, 0x67));
    return true;
  }
  return fail("unknown instruction '" + op + "'");
}

// SPDX-License-Identifier: GPL-2.0-or-later
#include "disasm.h"

#include <cstdio>

const char* const kRegNames[32] = {"$zero", "$at", "$v0", "$v1", "$a0", "$a1", "$a2", "$a3",
                                   "$t0",   "$t1", "$t2", "$t3", "$t4", "$t5", "$t6", "$t7",
                                   "$s0",   "$s1", "$s2", "$s3", "$s4", "$s5", "$s6", "$s7",
                                   "$t8",   "$t9", "$k0", "$k1", "$gp", "$sp", "$fp", "$ra"};

namespace {

std::string R(uint32_t r) { return kRegNames[r & 31]; }
std::string F(uint32_t r) { return "$f" + std::to_string(r & 31); }
std::string hex(uint32_t v) {
  char b[16];
  snprintf(b, sizeof b, "0x%08x", v);
  return b;
}
std::string hex16(uint32_t v) {
  char b[16];
  snprintf(b, sizeof b, "0x%04x", v & 0xffff);
  return b;
}
std::string op3(const char* m, const std::string& a, const std::string& b, const std::string& c) {
  return std::string(m) + " " + a + ", " + b + ", " + c;
}
std::string op2(const char* m, const std::string& a, const std::string& b) {
  return std::string(m) + " " + a + ", " + b;
}

}  // namespace

std::string disassemble(uint32_t w, uint32_t pc) {
  uint32_t op = w >> 26, rs = (w >> 21) & 31, rt = (w >> 16) & 31, rd = (w >> 11) & 31,
           sa = (w >> 6) & 31, fn = w & 63;
  int32_t simm = static_cast<int16_t>(w & 0xffff);
  std::string s16 = std::to_string(simm);
  std::string target = hex(pc + 4 + (static_cast<uint32_t>(simm) << 2));
  std::string mem = s16 + "(" + R(rs) + ")";
  if (w == 0) return "nop";
  switch (op) {
    case 0: {
      switch (fn) {
        case 0: return op3("sll", R(rd), R(rt), std::to_string(sa));
        case 1: return op3((rt & 1) ? "movt" : "movf", R(rd), R(rs), std::to_string(rt >> 2));
        case 2: return op3("srl", R(rd), R(rt), std::to_string(sa));
        case 3: return op3("sra", R(rd), R(rt), std::to_string(sa));
        case 4: return op3("sllv", R(rd), R(rt), R(rs));
        case 6: return op3("srlv", R(rd), R(rt), R(rs));
        case 7: return op3("srav", R(rd), R(rt), R(rs));
        case 8: return "jr " + R(rs);
        case 9: return rd == 31 ? "jalr " + R(rs) : op2("jalr", R(rd), R(rs));
        case 10: return op3("movz", R(rd), R(rs), R(rt));
        case 11: return op3("movn", R(rd), R(rs), R(rt));
        case 12: return "syscall";
        case 13: return ((w >> 6) & 0xfffff) ? "break " + std::to_string((w >> 6) & 0xfffff) : "break";
        case 15: return "sync";
        case 16: return "mfhi " + R(rd);
        case 17: return "mthi " + R(rs);
        case 18: return "mflo " + R(rd);
        case 19: return "mtlo " + R(rs);
        case 24: return op2("mult", R(rs), R(rt));
        case 25: return op2("multu", R(rs), R(rt));
        case 26: return op2("div", R(rs), R(rt));
        case 27: return op2("divu", R(rs), R(rt));
        case 48: return op2("tge", R(rs), R(rt));
        case 49: return op2("tgeu", R(rs), R(rt));
        case 50: return op2("tlt", R(rs), R(rt));
        case 51: return op2("tltu", R(rs), R(rt));
        case 52: return op2("teq", R(rs), R(rt));
        case 54: return op2("tne", R(rs), R(rt));
      }
      const char* names[] = {"add", "addu", "sub", "subu", "and", "or", "xor", "nor"};
      if (fn >= 32 && fn <= 39) return op3(names[fn - 32], R(rd), R(rs), R(rt));
      if (fn == 42) return op3("slt", R(rd), R(rs), R(rt));
      if (fn == 43) return op3("sltu", R(rd), R(rs), R(rt));
      break;
    }
    case 1: {
      switch (rt) {
        case 0: return op2("bltz", R(rs), target);
        case 1: return rs == 0 ? "b " + target : op2("bgez", R(rs), target);
        case 16: return op2("bltzal", R(rs), target);
        case 17: return rs == 0 ? "bal " + target : op2("bgezal", R(rs), target);
        case 8: return op2("tgei", R(rs), s16);
        case 9: return op2("tgeiu", R(rs), s16);
        case 10: return op2("tlti", R(rs), s16);
        case 11: return op2("tltiu", R(rs), s16);
        case 12: return op2("teqi", R(rs), s16);
        case 14: return op2("tnei", R(rs), s16);
      }
      break;
    }
    case 2: return "j " + hex(((pc + 4) & 0xf0000000u) | ((w & 0x3ffffff) << 2));
    case 3: return "jal " + hex(((pc + 4) & 0xf0000000u) | ((w & 0x3ffffff) << 2));
    case 4: return op3("beq", R(rs), R(rt), target);
    case 5: return op3("bne", R(rs), R(rt), target);
    case 6: return op2("blez", R(rs), target);
    case 7: return op2("bgtz", R(rs), target);
    case 8: return op3("addi", R(rt), R(rs), s16);
    case 9: return op3("addiu", R(rt), R(rs), s16);
    case 10: return op3("slti", R(rt), R(rs), s16);
    case 11: return op3("sltiu", R(rt), R(rs), s16);
    case 12: return op3("andi", R(rt), R(rs), hex16(w));
    case 13: return op3("ori", R(rt), R(rs), hex16(w));
    case 14: return op3("xori", R(rt), R(rs), hex16(w));
    case 15: return op2("lui", R(rt), hex16(w));
    case 16:
      if (rs == 0) return op2("mfc0", R(rt), "$" + std::to_string(rd));
      if (rs == 4) return op2("mtc0", R(rt), "$" + std::to_string(rd));
      if (rs == 16 && fn == 24) return "eret";
      break;
    case 17: {
      uint32_t fmt = rs, ft = rt, fs = rd, fd = sa;
      if (fmt == 0) return op2("mfc1", R(rt), F(fs));
      if (fmt == 4) return op2("mtc1", R(rt), F(fs));
      if (fmt == 8) {
        std::string m = (rt & 1) ? "bc1t" : "bc1f";
        return (rt >> 2) ? m + " " + std::to_string(rt >> 2) + ", " + target : m + " " + target;
      }
      const char* sfx = fmt == 16 ? ".s" : fmt == 17 ? ".d" : fmt == 20 ? ".w" : nullptr;
      if (!sfx) break;
      std::string S(sfx);
      if (fmt == 20) {
        if (fn == 32) return op2("cvt.s.w", F(fd), F(fs));
        if (fn == 33) return op2("cvt.d.w", F(fd), F(fs));
        break;
      }
      switch (fn) {
        case 0: return op3(("add" + S).c_str(), F(fd), F(fs), F(ft));
        case 1: return op3(("sub" + S).c_str(), F(fd), F(fs), F(ft));
        case 2: return op3(("mul" + S).c_str(), F(fd), F(fs), F(ft));
        case 3: return op3(("div" + S).c_str(), F(fd), F(fs), F(ft));
        case 4: return op2(("sqrt" + S).c_str(), F(fd), F(fs));
        case 5: return op2(("abs" + S).c_str(), F(fd), F(fs));
        case 6: return op2(("mov" + S).c_str(), F(fd), F(fs));
        case 7: return op2(("neg" + S).c_str(), F(fd), F(fs));
        case 12: return op2(("round.w" + S).c_str(), F(fd), F(fs));
        case 13: return op2(("trunc.w" + S).c_str(), F(fd), F(fs));
        case 14: return op2(("ceil.w" + S).c_str(), F(fd), F(fs));
        case 15: return op2(("floor.w" + S).c_str(), F(fd), F(fs));
        case 17: return op3((((ft & 1) ? "movt" : "movf") + S).c_str(), F(fd), F(fs), std::to_string(ft >> 2));
        case 18: return op3(("movz" + S).c_str(), F(fd), F(fs), R(ft));
        case 19: return op3(("movn" + S).c_str(), F(fd), F(fs), R(ft));
        case 32: return op2(("cvt.s" + S).c_str(), F(fd), F(fs));
        case 33: return op2(("cvt.d" + S).c_str(), F(fd), F(fs));
        case 36: return op2(("cvt.w" + S).c_str(), F(fd), F(fs));
        case 50: case 60: case 62: {
          std::string m = (fn == 50 ? "c.eq" : fn == 60 ? "c.lt" : "c.le") + S;
          std::string cc = (fd >> 2) ? std::to_string(fd >> 2) + ", " : "";
          return m + " " + cc + F(fs) + ", " + F(ft);
        }
      }
      break;
    }
    case 28:
      switch (fn) {
        case 0: return op2("madd", R(rs), R(rt));
        case 1: return op2("maddu", R(rs), R(rt));
        case 2: return op3("mul", R(rd), R(rs), R(rt));
        case 4: return op2("msub", R(rs), R(rt));
        case 5: return op2("msubu", R(rs), R(rt));
        case 32: return op2("clz", R(rd), R(rs));
        case 33: return op2("clo", R(rd), R(rs));
      }
      break;
    case 32: return op2("lb", R(rt), mem);
    case 33: return op2("lh", R(rt), mem);
    case 34: return op2("lwl", R(rt), mem);
    case 35: return op2("lw", R(rt), mem);
    case 36: return op2("lbu", R(rt), mem);
    case 37: return op2("lhu", R(rt), mem);
    case 38: return op2("lwr", R(rt), mem);
    case 40: return op2("sb", R(rt), mem);
    case 41: return op2("sh", R(rt), mem);
    case 42: return op2("swl", R(rt), mem);
    case 43: return op2("sw", R(rt), mem);
    case 46: return op2("swr", R(rt), mem);
    case 48: return op2("ll", R(rt), mem);
    case 56: return op2("sc", R(rt), mem);
    case 49: return op2("lwc1", F(rt), mem);
    case 53: return op2("ldc1", F(rt), mem);
    case 57: return op2("swc1", F(rt), mem);
    case 61: return op2("sdc1", F(rt), mem);
  }
  return ".word " + hex(w);
}

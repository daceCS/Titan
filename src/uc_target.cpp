// SPDX-License-Identifier: GPL-2.0-or-later
#ifdef TITAN_UNICORN
#include "uc_target.h"

#include <capstone/capstone.h>
#include <keystone/keystone.h>
#include <unicorn/unicorn.h>

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "lineasm.h"
#include "rv32asm.h"

namespace {

enum class Asm { Keystone, Rv32 };

struct UcReg {
  std::string name;
  int id;
  int bits;
  std::string group;
};

// How a program asks the board for a service: the same numbers as MARS on every
// target (1 print int, 4 print string, 5 read int, 10 exit, 11 print char,
// 12 read char, 17 exit with code), with the registers each ISA's convention uses.
struct ServiceAbi {
  int num, arg, ret;
};

struct ArchDef {
  std::string id, name, isa, boardId, boardName, boardDesc;
  uint32_t clockHz;
  uc_arch ucArch;
  int ucMode;
  int cpuModel;  // -1: Unicorn's default
  Asm assembler;
  ks_arch ksArch;
  int ksMode;
  bool ksNasm;
  cs_arch csArch;
  int csMode;
  std::vector<std::string> comments;
  uint32_t instrAlign;
  std::vector<MemRegion> regions;
  uint32_t textBase, dataBase, stackTop;
  bool thumb;
  bool x86;
  std::vector<UcReg> regs;
  int pcReg;
  int spReg;
  ServiceAbi abi;
};

std::vector<UcReg> armRegs(bool mclass) {
  std::vector<UcReg> r;
  for (int i = 0; i <= 12; i++) r.push_back({"r" + std::to_string(i), UC_ARM_REG_R0 + i, 32, i < 8 ? "general" : "general"});
  r.push_back({"sp", UC_ARM_REG_SP, 32, "special"});
  r.push_back({"lr", UC_ARM_REG_LR, 32, "special"});
  r.push_back({"pc", UC_ARM_REG_PC, 32, "special"});
  r.push_back({mclass ? "xpsr" : "cpsr", mclass ? UC_ARM_REG_XPSR : UC_ARM_REG_CPSR, 32, "special"});
  return r;
}

std::vector<UcReg> arm64Regs() {
  std::vector<UcReg> r;
  for (int i = 0; i <= 28; i++) r.push_back({"x" + std::to_string(i), UC_ARM64_REG_X0 + i, 64, "general"});
  r.push_back({"x29", UC_ARM64_REG_X29, 64, "general"});
  r.push_back({"x30", UC_ARM64_REG_X30, 64, "general"});
  r.push_back({"sp", UC_ARM64_REG_SP, 64, "special"});
  r.push_back({"pc", UC_ARM64_REG_PC, 64, "special"});
  r.push_back({"nzcv", UC_ARM64_REG_NZCV, 32, "special"});
  return r;
}

std::vector<UcReg> rvRegs() {
  static const char* const abi[32] = {"zero", "ra", "sp", "gp", "tp",  "t0", "t1", "t2", "s0", "s1", "a0",
                                      "a1",   "a2", "a3", "a4", "a5",  "a6", "a7", "s2", "s3", "s4", "s5",
                                      "s6",   "s7", "s8", "s9", "s10", "s11", "t3", "t4", "t5", "t6"};
  std::vector<UcReg> r;
  for (int i = 0; i < 32; i++) r.push_back({abi[i], UC_RISCV_REG_X0 + i, 32, "general"});
  r.push_back({"pc", UC_RISCV_REG_PC, 32, "special"});
  return r;
}

std::vector<UcReg> x86Regs() {
  return {{"eax", UC_X86_REG_EAX, 32, "general"}, {"ebx", UC_X86_REG_EBX, 32, "general"},
          {"ecx", UC_X86_REG_ECX, 32, "general"}, {"edx", UC_X86_REG_EDX, 32, "general"},
          {"esi", UC_X86_REG_ESI, 32, "general"}, {"edi", UC_X86_REG_EDI, 32, "general"},
          {"ebp", UC_X86_REG_EBP, 32, "general"}, {"esp", UC_X86_REG_ESP, 32, "special"},
          {"eip", UC_X86_REG_EIP, 32, "special"}, {"eflags", UC_X86_REG_EFLAGS, 32, "special"}};
}

const std::vector<ArchDef>& archs() {
  static const std::vector<ArchDef> v = [] {
    std::vector<ArchDef> a;
    auto base = [](ArchDef& d) {
      d.comments = {"@", "//", ";"};
      d.instrAlign = 2;
    };
    {  // ARM Thumb on a generic Cortex-M3 microcontroller (STM32F1-like memory map)
      ArchDef d{};
      base(d);
      d.id = "thumb"; d.name = "ARM Thumb (Cortex-M3)"; d.isa = "ARMv7-M Thumb-2";
      d.boardId = "cortex-m3"; d.boardName = "Generic Cortex-M3 MCU";
      d.boardDesc = "256 KB flash at 0x08000000 (read-only), 64 KB SRAM at 0x20000000, 72 MHz (STM32F1-like).";
      d.clockHz = 72000000;
      d.ucArch = UC_ARCH_ARM; d.ucMode = UC_MODE_THUMB | UC_MODE_MCLASS; d.cpuModel = UC_CPU_ARM_CORTEX_M3;
      d.assembler = Asm::Keystone; d.ksArch = KS_ARCH_ARM; d.ksMode = KS_MODE_THUMB; d.ksNasm = false;
      d.csArch = CS_ARCH_ARM; d.csMode = CS_MODE_THUMB | CS_MODE_MCLASS;
      d.regions = {{"Flash", 0x08000000, 0x40000, true, false, true}, {"SRAM", 0x20000000, 0x10000, true, true, false}};
      d.textBase = 0x08000000; d.dataBase = 0x20000000; d.stackTop = 0x20010000;
      d.thumb = true; d.x86 = false;
      d.regs = armRegs(true); d.pcReg = UC_ARM_REG_PC; d.spReg = UC_ARM_REG_SP;
      d.abi = {UC_ARM_REG_R7, UC_ARM_REG_R0, UC_ARM_REG_R0};
      a.push_back(d);
      // Raspberry Pi Pico: same ISA family, Cortex-M0+ (Thumb-1 plus a few Thumb-2 instructions).
      d.id = "rp2040"; d.name = "Raspberry Pi Pico (RP2040, Cortex-M0+)"; d.isa = "ARMv6-M Thumb";
      d.boardId = "pico"; d.boardName = "Raspberry Pi Pico";
      d.boardDesc = "2 MB flash at 0x10000000 (read-only), 264 KB SRAM at 0x20000000, 125 MHz. Cortex-M0+: no movw/movt.";
      d.clockHz = 125000000;
      d.cpuModel = UC_CPU_ARM_CORTEX_M0;
      d.regions = {{"Flash (XIP)", 0x10000000, 0x200000, true, false, true}, {"SRAM", 0x20000000, 0x42000, true, true, false}};
      d.textBase = 0x10000000; d.dataBase = 0x20000000; d.stackTop = 0x20042000;
      a.push_back(d);
    }
    {  // ARM (A32), a Raspberry Pi Zero running bare metal
      ArchDef d{};
      base(d);
      d.id = "arm"; d.name = "ARM 32-bit (ARM1176, Raspberry Pi Zero)"; d.isa = "ARMv6 A32";
      d.boardId = "pi-zero"; d.boardName = "Raspberry Pi Zero (bare metal)";
      d.boardDesc = "16 MB RAM from 0x0; the kernel image loads at 0x8000 as on a real Pi; 1 GHz.";
      d.clockHz = 1000000000;
      d.ucArch = UC_ARCH_ARM; d.ucMode = UC_MODE_ARM; d.cpuModel = UC_CPU_ARM_1176;
      d.assembler = Asm::Keystone; d.ksArch = KS_ARCH_ARM; d.ksMode = KS_MODE_ARM; d.ksNasm = false;
      d.csArch = CS_ARCH_ARM; d.csMode = CS_MODE_ARM;
      d.instrAlign = 4;
      d.regions = {{"RAM", 0x0, 0x1000000, true, true, true}};
      d.textBase = 0x8000; d.dataBase = 0x100000; d.stackTop = 0xF00000;
      d.thumb = false; d.x86 = false;
      d.regs = armRegs(false); d.pcReg = UC_ARM_REG_PC; d.spReg = UC_ARM_REG_SP;
      d.abi = {UC_ARM_REG_R7, UC_ARM_REG_R0, UC_ARM_REG_R0};
      a.push_back(d);
    }
    {  // AArch64, a Raspberry Pi 4 running bare metal
      ArchDef d{};
      base(d);
      d.id = "aarch64"; d.name = "AArch64 (Cortex-A72, Raspberry Pi 4)"; d.isa = "ARMv8-A A64";
      d.boardId = "pi4"; d.boardName = "Raspberry Pi 4 (bare metal)";
      d.boardDesc = "64 MB RAM from 0x0; the kernel image loads at 0x80000 as on a real Pi; 1.5 GHz.";
      d.clockHz = 1500000000;
      d.ucArch = UC_ARCH_ARM64; d.ucMode = UC_MODE_ARM; d.cpuModel = UC_CPU_ARM64_A72;
      d.assembler = Asm::Keystone; d.ksArch = KS_ARCH_ARM64; d.ksMode = KS_MODE_LITTLE_ENDIAN; d.ksNasm = false;
      d.csArch = CS_ARCH_ARM64; d.csMode = CS_MODE_ARM;
      d.instrAlign = 4;
      d.regions = {{"RAM", 0x0, 0x4000000, true, true, true}};
      d.textBase = 0x80000; d.dataBase = 0x200000; d.stackTop = 0x3F00000;
      d.thumb = false; d.x86 = false;
      d.regs = arm64Regs(); d.pcReg = UC_ARM64_REG_PC; d.spReg = UC_ARM64_REG_SP;
      d.abi = {UC_ARM64_REG_X8, UC_ARM64_REG_X0, UC_ARM64_REG_X0};
      a.push_back(d);
    }
    {  // 32-bit x86, flat
      ArchDef d{};
      d.comments = {";", "//"};
      d.instrAlign = 1;
      d.id = "x86"; d.name = "x86 32-bit (flat)"; d.isa = "IA-32";
      d.boardId = "flat32"; d.boardName = "Flat 32-bit PC";
      d.boardDesc = "Code at 0x08048000 (read-only), 8 MB of data and stack above it; no segmentation or paging.";
      d.clockHz = 0;
      d.ucArch = UC_ARCH_X86; d.ucMode = UC_MODE_32; d.cpuModel = -1;
      d.assembler = Asm::Keystone; d.ksArch = KS_ARCH_X86; d.ksMode = KS_MODE_32; d.ksNasm = true;
      d.csArch = CS_ARCH_X86; d.csMode = CS_MODE_32;
      d.regions = {{"Code", 0x08048000, 0x100000, true, false, true}, {"Data + stack", 0x08148000, 0x800000, true, true, false}};
      d.textBase = 0x08048000; d.dataBase = 0x08148000; d.stackTop = 0x08948000;
      d.thumb = false; d.x86 = true;
      d.regs = x86Regs(); d.pcReg = UC_X86_REG_EIP; d.spReg = UC_X86_REG_ESP;
      d.abi = {UC_X86_REG_EAX, UC_X86_REG_EBX, UC_X86_REG_EAX};
      a.push_back(d);
    }
    {  // RISC-V RV32IM
      ArchDef d{};
      d.comments = {"#", "//", ";"};
      d.instrAlign = 4;
      d.id = "rv32"; d.name = "RISC-V RV32IM"; d.isa = "RV32IM";
      d.boardId = "virt"; d.boardName = "RISC-V virt-like";
      d.boardDesc = "16 MB RAM at 0x80000000, like QEMU's virt board.";
      d.clockHz = 0;
      d.ucArch = UC_ARCH_RISCV; d.ucMode = UC_MODE_RISCV32; d.cpuModel = -1;
      d.assembler = Asm::Rv32; d.ksArch = KS_ARCH_MAX; d.ksMode = 0; d.ksNasm = false;
      d.csArch = CS_ARCH_RISCV; d.csMode = CS_MODE_RISCV32 | CS_MODE_RISCVC;
      d.regions = {{"RAM", 0x80000000, 0x1000000, true, true, true}};
      d.textBase = 0x80000000; d.dataBase = 0x80100000; d.stackTop = 0x80F00000;
      d.thumb = false; d.x86 = false;
      d.regs = rvRegs(); d.pcReg = UC_RISCV_REG_PC; d.spReg = UC_RISCV_REG_SP;
      d.abi = {UC_RISCV_REG_A7, UC_RISCV_REG_A0, UC_RISCV_REG_A0};
      a.push_back(d);
      d.id = "esp32c3"; d.name = "ESP32-C3 (RISC-V RV32IM)";
      d.boardId = "esp32-c3"; d.boardName = "ESP32-C3";
      d.boardDesc = "Instruction bus at 0x42000000 (read-only, 8 MB), 384 KB data RAM at 0x3FC80000, 160 MHz.";
      d.clockHz = 160000000;
      d.regions = {{"IROM", 0x42000000, 0x800000, true, false, true}, {"DRAM", 0x3FC80000, 0x60000, true, true, false}};
      d.textBase = 0x42000000; d.dataBase = 0x3FC80000; d.stackTop = 0x3FCE0000;
      a.push_back(d);
    }
    return a;
  }();
  return v;
}

// Keystone reads a bare number such as `#10` as hexadecimal (0x10). Assembly written for
// every other assembler means decimal, so decimal literals are rewritten as 0x forms.
std::string hexifyDecimals(const std::string& in) {
  std::string out;
  auto identChar = [](char c) { return isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '.' || c == '$'; };
  size_t i = 0;
  while (i < in.size()) {
    char c = in[i];
    if (c == '"' || c == '\'') {  // leave quoted text alone
      size_t j = in.find(c, i + 1);
      j = j == std::string::npos ? in.size() : j + 1;
      out.append(in, i, j - i);
      i = j;
    } else if (isdigit(static_cast<unsigned char>(c)) && (i == 0 || !identChar(in[i - 1]))) {
      size_t j = i;
      while (j < in.size() && isdigit(static_cast<unsigned char>(in[j]))) j++;
      bool floatLit = j + 1 < in.size() && in[j] == '.' && isdigit(static_cast<unsigned char>(in[j + 1]));
      bool wordLike = j < in.size() && (identChar(in[j]) && in[j] != '.');  // 0x1f, 10h, 1b, 2f ...
      if (floatLit || wordLike) {
        size_t k = j;
        while (k < in.size() && (identChar(in[k]))) k++;
        out.append(in, i, k - i);
        i = k;
      } else {
        char buf[32];
        snprintf(buf, sizeof buf, "0x%llx", strtoull(in.substr(i, j - i).c_str(), nullptr, 10));
        out += buf;
        i = j;
      }
    } else {
      out += c;
      i++;
    }
  }
  return out;
}

// Keystone's own symbol lookup is off by one for x86 relative branches, so labels are
// replaced by their addresses before it sees the statement (the mnemonic is left alone).
std::string substituteSymbols(const std::string& in, const SymbolResolver& resolve) {
  auto identStart = [](char c) { return isalpha(static_cast<unsigned char>(c)) || c == '_' || c == '.' || c == '$'; };
  auto identChar = [](char c) { return isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '.' || c == '$'; };
  std::string out;
  size_t i = 0;
  while (i < in.size() && !isspace(static_cast<unsigned char>(in[i]))) out += in[i++];  // mnemonic
  while (i < in.size()) {
    char c = in[i];
    if (c == '"' || c == '\'') {
      size_t j = in.find(c, i + 1);
      j = j == std::string::npos ? in.size() : j + 1;
      out.append(in, i, j - i);
      i = j;
    } else if (identStart(c) || isdigit(static_cast<unsigned char>(c))) {
      size_t j = i;
      while (j < in.size() && identChar(in[j])) j++;
      std::string tok = in.substr(i, j - i);
      uint64_t v;
      bool prevOk = i == 0 || !(in[i - 1] == '#' && false);
      if (identStart(c) && prevOk && resolve(tok, v)) {
        char buf[24];
        snprintf(buf, sizeof buf, "0x%llx", static_cast<unsigned long long>(v));
        out += buf;
      } else out += tok;
      i = j;
    } else {
      out += c;
      i++;
    }
  }
  return out;
}

thread_local const SymbolResolver* g_resolver = nullptr;
bool ksSymbolResolver(const char* sym, uint64_t* value) { return g_resolver && (*g_resolver)(sym, *value); }

}  // namespace

class UnicornTarget : public Target {
 public:
  explicit UnicornTarget(const ArchDef& d) : d_(d) {
    info_.id = d.id;
    info_.name = d.name;
    info_.isa = d.isa;
    info_.littleEndian = true;
    info_.board.id = d.boardId;
    info_.board.name = d.boardName;
    info_.board.description = d.boardDesc;
    info_.board.clockHz = d.clockHz;
    info_.board.regions = d.regions;
    for (const auto& r : d.regs) regs_.push_back({r.name, r.bits, r.group});
    if (cs_open(d.csArch, static_cast<cs_mode>(d.csMode), &cs_) != CS_ERR_OK) cs_ = 0;
  }
  ~UnicornTarget() override {
    closeUc();
    if (cs_) cs_close(&cs_);
  }

  const TargetInfo& info() const override { return info_; }

  Program assemble(const std::vector<std::string>& files, const AssemblerOptions&,
                   const std::map<std::string, std::string>* sources) override {
    LineDialect ld;
    ld.textBase = d_.textBase;
    ld.dataBase = d_.dataBase;
    ld.comments = d_.comments;
    ld.instrAlign = d_.instrAlign;
    if (d_.ucArch == UC_ARCH_ARM) ld.literals = d_.thumb ? LiteralPool::Thumb : LiteralPool::Arm;
    if (d_.assembler == Asm::Rv32) {
      ld.encode = rv32Encode;
      return assembleLines(files, sources, ld);
    }
    ks_engine* ks = nullptr;
    if (ks_open(d_.ksArch, d_.ksMode, &ks) != KS_ERR_OK) {
      Program p;
      p.errors.push_back("cannot start the assembler for " + d_.id);
      return p;
    }
    ks_option(ks, KS_OPT_SYM_RESOLVER, reinterpret_cast<size_t>(&ksSymbolResolver));
    if (d_.ksNasm) ks_option(ks, KS_OPT_SYNTAX, KS_OPT_SYNTAX_NASM);
    const bool subst = d_.x86;  // see substituteSymbols
    ld.encode = [ks, subst](const std::string& stmt, uint32_t addr, const SymbolResolver& resolve, std::vector<uint8_t>& out,
                     std::string& err) {
      g_resolver = &resolve;
      unsigned char* enc = nullptr;
      size_t sz = 0, cnt = 0;
      std::string text = hexifyDecimals(subst ? substituteSymbols(stmt, resolve) : stmt);
      int rc = ks_asm(ks, text.c_str(), addr, &enc, &sz, &cnt);
      g_resolver = nullptr;
      if (rc != 0) {
        err = std::string("cannot assemble '") + stmt + "': " + ks_strerror(ks_errno(ks));
        return false;
      }
      out.assign(enc, enc + sz);
      ks_free(enc);
      return true;
    };
    Program p = assembleLines(files, sources, ld);
    ks_close(ks);
    return p;
  }

  std::string disassemble(const AssembledWord& w) const override {
    if (!cs_ || w.bytes.empty()) return w.source;
    cs_insn* insn = nullptr;
    size_t n = cs_disasm(cs_, w.bytes.data(), w.bytes.size(), w.addr, 1, &insn);
    if (n == 0) return w.source;
    std::string s = insn[0].mnemonic;
    if (insn[0].op_str[0]) s += std::string(" ") + insn[0].op_str;
    cs_free(insn, n);
    return s;
  }

  void load(const Program& prog, const LoadOptions& opts) override {
    closeUc();
    steps_ = 0;
    exitCode_ = 0;
    errMsg_.clear();
    errPc_ = 0;
    exited_ = false;
    reason_ = Reason::None;
    memErr_.clear();
    outbuf_.clear();
    textEnd_ = prog.textEnd;
    if (uc_open(d_.ucArch, static_cast<uc_mode>(d_.ucMode), &uc_) != UC_ERR_OK) {
      uc_ = nullptr;
      throw SimException{EXC_FATAL, 0, "cannot start the CPU emulator for " + d_.id};
    }
    if (d_.cpuModel >= 0) uc_ctl_set_cpu_model(uc_, d_.cpuModel);
    for (const auto& r : d_.regions) {
      uint32_t perms = (r.read ? UC_PROT_READ : 0) | (r.write ? UC_PROT_WRITE : 0) | (r.exec ? UC_PROT_EXEC : 0);
      uc_mem_map(uc_, r.base, r.size, perms);
    }
    for (const auto& w : prog.text) uc_mem_write(uc_, w.addr, w.bytes.data(), w.bytes.size());
    for (const auto& c : prog.data) uc_mem_write(uc_, c.addr, c.bytes.data(), c.bytes.size());
    // Instructions are counted a translated block at a time (blockCb): a hook on every
    // instruction makes Unicorn call back after each one, which costs most of its speed.
    // Per-instruction hooks exist only while finishing a run exactly (precise mode) and on
    // breakpoint addresses.
    blockCount_.clear();
    bpHooks_.clear();
    hookedBps_.clear();
    preciseHook_ = 0;
    precise_ = !cs_;  // no disassembler to count a block with: count every instruction
    uc_hook h;
    if (precise_)
      uc_hook_add(uc_, &h, UC_HOOK_CODE, reinterpret_cast<void*>(&codeCb), this, 1, 0);
    else
      uc_hook_add(uc_, &h, UC_HOOK_BLOCK, reinterpret_cast<void*>(&blockCb), this, 1, 0);
    uc_hook_add(uc_, &h, UC_HOOK_INTR, reinterpret_cast<void*>(&intrCb), this, 1, 0);
    uc_hook_add(uc_, &h, UC_HOOK_MEM_INVALID, reinterpret_cast<void*>(&memCb), this, 1, 0);
    uint64_t sp = d_.stackTop;
    uc_reg_write(uc_, d_.spReg, &sp);
    uint32_t entry = d_.textBase;
    if (opts.startMain) {
      uint32_t m;
      if (prog.lookup("main", m) || prog.lookup("_start", m) || prog.lookup("start", m) ||
          prog.lookup("Reset_Handler", m))
        entry = m;
    }
    uint64_t pc = entry;
    uc_reg_write(uc_, d_.pcReg, &pc);
    loaded_ = true;
  }

  StopReason run(int64_t maxSteps, bool skipBp) override {
    if (!loaded_ || !uc_) return StopReason::Error;
    limit_ = maxSteps;
    skipBp_ = skipBp;
    first_ = true;
    seenBlock_ = false;
    reason_ = Reason::None;
    startPc_ = readReg(d_.pcReg);
    if (!countEach()) syncBreakpointHooks();
    uc_err err = startEmu();
    if (overflow_ && err == UC_ERR_OK && reason_ == Reason::None && !exited_) {
      // The next block would pass the limit: run up to it one instruction at a time.
      setPrecise(true);
      err = startEmu();
      setPrecise(false);
    }
    uint32_t now = static_cast<uint32_t>(readReg(d_.pcReg));
    if (err != UC_ERR_OK && inBlock_) {
      // A fault: the block hook counted the whole block, but only the instructions up to
      // the faulting one (which counts, as it did when every instruction was counted) ran.
      uint32_t rest = countInsns(now, curBlockEnd_ - now);
      if (rest > 0) steps_ -= rest - 1;
    }
    if (exited_) return StopReason::Exit;
    switch (reason_) {
      case Reason::Breakpoint: return StopReason::Breakpoint;
      case Reason::MaxSteps: return StopReason::MaxSteps;
      case Reason::Error: errPc_ = now; return StopReason::Error;
      case Reason::None: break;
    }
    if (err != UC_ERR_OK) {
      errPc_ = now;
      errMsg_ = !memErr_.empty() ? memErr_ : std::string(uc_strerror(err));
      return StopReason::Error;
    }
    if (now >= textEnd_) return StopReason::DropOff;
    return StopReason::MaxSteps;
  }

  void setBreakpoints(const std::unordered_set<uint32_t>& bps) override { bps_ = bps; }
  void flushIo() override {
    if (!outbuf_.empty()) {
      fwrite(outbuf_.data(), 1, outbuf_.size(), stdout);
      outbuf_.clear();
    }
    fflush(stdout);
  }
  void setIoHooks(IoHooks* h) override { hooks_ = h; }

  uint32_t pc() const override { return loaded_ ? static_cast<uint32_t>(readReg(d_.pcReg)) : d_.textBase; }
  uint64_t steps() const override { return steps_; }
  int exitCode() const override { return exitCode_; }
  const std::string& errorMessage() const override { return errMsg_; }
  uint32_t errorPc() const override { return errPc_; }

  const std::vector<RegInfo>& registers() const override { return regs_; }
  uint64_t reg(int i) const override {
    if (!loaded_ || i < 0 || i >= static_cast<int>(d_.regs.size())) return 0;
    uint64_t v = readReg(d_.regs[i].id);
    return d_.regs[i].bits == 32 ? (v & 0xffffffffu) : v;
  }
  bool setReg(int i, uint64_t v) override {
    if (!loaded_ || i < 0 || i >= static_cast<int>(d_.regs.size())) return false;
    if (d_.regs[i].name == "zero") return false;
    return uc_reg_write(uc_, d_.regs[i].id, &v) == UC_ERR_OK;
  }
  int findReg(const std::string& name) const override {
    std::string n;
    for (char c : name) n += static_cast<char>(tolower(static_cast<unsigned char>(c)));
    if (!n.empty() && n[0] == '$') n = n.substr(1);
    if (d_.assembler == Asm::Rv32) {
      int r = rv32RegNumber(n);
      if (r >= 0) return r;
    }
    if (n == "fp") n = d_.ucArch == UC_ARCH_ARM64 ? "x29" : d_.ucArch == UC_ARCH_ARM ? "r11" : n;
    if (n == "lr" && d_.ucArch == UC_ARCH_ARM64) n = "x30";
    if (n == "r13") n = "sp";
    if (n == "r14") n = "lr";
    if (n == "r15") n = "pc";
    for (size_t i = 0; i < d_.regs.size(); i++)
      if (d_.regs[i].name == n) return static_cast<int>(i);
    return -1;
  }

  uint32_t read32(uint32_t addr) const override {
    uint32_t v = 0;
    if (loaded_) uc_mem_read(uc_, addr, &v, 4);
    return v;
  }
  void readBytes(uint32_t addr, void* dst, size_t n) const override {
    memset(dst, 0, n);
    if (loaded_) uc_mem_read(uc_, addr, dst, n);
  }

 private:
  enum class Reason { None, Breakpoint, MaxSteps, Error };

  uint64_t readReg(int id) const {
    uint64_t v = 0;
    if (uc_) uc_reg_read(uc_, id, &v);
    return v;
  }
  void closeUc() {
    if (uc_) uc_close(uc_);
    uc_ = nullptr;
    loaded_ = false;
  }

  // True when every instruction is counted by codeCb: no Capstone for this ISA (always), or
  // while a run finishes exactly up to its limit (precise mode).
  bool countEach() const { return precise_; }

  uc_err startEmu() {
    overflow_ = false;
    inBlock_ = false;
    uint64_t pc = readReg(d_.pcReg);
    uint64_t begin = d_.thumb ? (pc | 1) : pc;
    return uc_emu_start(uc_, begin, textEnd_, 0, 0);
  }

  // Translated code carries the hooks that existed when it was translated, so adding or
  // removing one has to drop it.
  void flushTranslations() {
#ifdef uc_ctl_flush_tb
    uc_ctl_flush_tb(uc_);
#endif
  }

  void setPrecise(bool on) {
    if (on == precise_ || !cs_) return;
    if (on) {
      uc_hook_add(uc_, &preciseHook_, UC_HOOK_CODE, reinterpret_cast<void*>(&codeCb), this, 1, 0);
    } else {
      uc_hook_del(uc_, preciseHook_);
      preciseHook_ = 0;
    }
    precise_ = on;
    flushTranslations();
  }

  // One code hook per breakpoint address, so only those instructions call back.
  void syncBreakpointHooks() {
    if (bps_ == hookedBps_) return;
    for (uc_hook h : bpHooks_) uc_hook_del(uc_, h);
    bpHooks_.clear();
    for (uint32_t a : bps_) {
      uc_hook h;
      if (uc_hook_add(uc_, &h, UC_HOOK_CODE, reinterpret_cast<void*>(&bpCb), this, a, a) == UC_ERR_OK)
        bpHooks_.push_back(h);
    }
    hookedBps_ = bps_;
    flushTranslations();
  }

  // How many instructions the `size` bytes at `addr` hold.
  uint32_t countInsns(uint64_t addr, uint64_t size) const {
    if (!cs_ || size == 0 || size > (1u << 20)) return 0;
    std::vector<uint8_t> buf(size);
    if (uc_mem_read(uc_, addr, buf.data(), size) != UC_ERR_OK) return 0;
    const uint8_t* code = buf.data();
    size_t left = buf.size();
    uint64_t at = addr;
    uint32_t n = 0;
    cs_insn* insn = cs_malloc(cs_);
    while (left > 0) {
      if (cs_disasm_iter(cs_, &code, &left, &at, insn)) {
        n++;
      } else {  // bytes Capstone cannot decode but the CPU ran: count them as one instruction
        n++;
        break;
      }
    }
    cs_free(insn, 1);
    return n;
  }

  uint32_t blockInsns(uint64_t addr, uint32_t size) {
    auto it = blockCount_.find(addr);
    if (it != blockCount_.end() && it->second.first == size) return it->second.second;
    uint32_t n = countInsns(addr, size);
    blockCount_[addr] = {size, n};
    return n;
  }

  static void blockCb(uc_engine* uc, uint64_t addr, uint32_t size, void* user) {
    auto* t = static_cast<UnicornTarget*>(user);
    if (t->precise_) return;  // codeCb counts every instruction
    if (t->seenBlock_) t->first_ = false;  // an instruction has run in this run
    t->seenBlock_ = true;
    uint32_t n = t->blockInsns(addr, size);
    if (t->limit_ >= 0 && t->steps_ + n > static_cast<uint64_t>(t->limit_)) {
      t->overflow_ = true;  // stop before the block; run() finishes it exactly
      t->inBlock_ = false;
      uc_emu_stop(uc);
      return;
    }
    t->steps_ += n;
    t->inBlock_ = true;
    t->curBlockEnd_ = addr + size;
  }

  static void bpCb(uc_engine* uc, uint64_t addr, uint32_t, void* user) {
    auto* t = static_cast<UnicornTarget*>(user);
    if (t->precise_) return;  // codeCb checks breakpoints itself
    if (t->first_ && t->skipBp_ && addr == t->startPc_) {
      t->first_ = false;  // continuing from this breakpoint
      return;
    }
    if (!t->bps_.count(static_cast<uint32_t>(addr))) return;
    // The block hook counted this whole block, but this instruction and the rest of it have not run.
    if (t->inBlock_ && addr < t->curBlockEnd_) t->steps_ -= t->countInsns(addr, t->curBlockEnd_ - addr);
    t->inBlock_ = false;
    t->reason_ = Reason::Breakpoint;
    uc_emu_stop(uc);
  }

  static void codeCb(uc_engine* uc, uint64_t addr, uint32_t, void* user) {
    auto* t = static_cast<UnicornTarget*>(user);
    bool skip = t->first_ && t->skipBp_;
    t->first_ = false;
    if (!skip && t->bps_.count(static_cast<uint32_t>(addr))) {
      t->reason_ = Reason::Breakpoint;
      uc_emu_stop(uc);
      return;
    }
    if (t->limit_ >= 0 && t->steps_ >= static_cast<uint64_t>(t->limit_)) {
      t->reason_ = Reason::MaxSteps;
      uc_emu_stop(uc);
      return;
    }
    t->steps_++;
  }

  static void intrCb(uc_engine* uc, uint32_t intno, void* user) {
    auto* t = static_cast<UnicornTarget*>(user);
    try {
      t->service(intno);
    } catch (const SimException& e) {
      t->fail(e.msg);
    }
    if (t->reason_ == Reason::Error || t->exited_) uc_emu_stop(uc);
  }

  static bool memCb(uc_engine*, uc_mem_type type, uint64_t addr, int size, int64_t, void* user) {
    auto* t = static_cast<UnicornTarget*>(user);
    char buf[96];
    const char* what = type == UC_MEM_READ_UNMAPPED    ? "read from unmapped memory"
                       : type == UC_MEM_WRITE_UNMAPPED ? "write to unmapped memory"
                       : type == UC_MEM_FETCH_UNMAPPED ? "instruction fetch from unmapped memory"
                       : type == UC_MEM_WRITE_PROT     ? "write to read-only memory"
                       : type == UC_MEM_READ_PROT      ? "read from protected memory"
                       : type == UC_MEM_FETCH_PROT     ? "instruction fetch from non-executable memory"
                                                       : "bad memory access";
    snprintf(buf, sizeof buf, "%s at 0x%08llx (%d bytes)", what, static_cast<unsigned long long>(addr), size);
    t->memErr_ = buf;
    return false;
  }

  void fail(const std::string& msg) {
    errMsg_ = msg;
    reason_ = Reason::Error;
  }

  void out(const std::string& s) {
    if (hooks_ && hooks_->out) hooks_->out(s);
    else {
      outbuf_ += s;
      if (outbuf_.size() > 4096) flushIo();
    }
  }
  int getChar() {
    if (hooks_ && hooks_->getChar) return hooks_->getChar();
    return getchar();
  }
  bool readLine(std::string& line) {
    line.clear();
    for (;;) {
      int c = getChar();
      if (c < 0) return !line.empty();
      if (c == '\n') return true;
      line += static_cast<char>(c);
    }
  }

  void service(uint32_t intno) {
    if (d_.x86 && intno != 0x80) {
      fail("unhandled interrupt " + std::to_string(intno) + " (use int 0x80 for services)");
      return;
    }
    uint32_t num = static_cast<uint32_t>(readReg(d_.abi.num));
    uint64_t arg = readReg(d_.abi.arg);
    uint32_t a32 = static_cast<uint32_t>(arg);
    switch (num) {
      case 1: out(std::to_string(static_cast<int32_t>(a32))); break;
      case 4: {
        std::string s;
        for (uint32_t a = a32; s.size() < (1u << 20); a++) {
          char c = 0;
          if (uc_mem_read(uc_, a, &c, 1) != UC_ERR_OK) { fail("print string: unmapped address"); return; }
          if (!c) break;
          s += c;
        }
        out(s);
        break;
      }
      case 5: {
        std::string line;
        if (!readLine(line)) { fail("read int: end of input"); return; }
        char* e = nullptr;
        long v = strtol(trimStr(line).c_str(), &e, 0);
        if (trimStr(line).empty() || *e) { fail("read int: invalid integer input"); return; }
        uint64_t r = static_cast<uint32_t>(v);
        uc_reg_write(uc_, d_.abi.ret, &r);
        break;
      }
      case 10: exitCode_ = 0; exited_ = true; break;
      case 11: out(std::string(1, static_cast<char>(a32))); break;
      case 12: {
        int c = getChar();
        uint64_t r = static_cast<uint32_t>(c);
        uc_reg_write(uc_, d_.abi.ret, &r);
        break;
      }
      case 17: exitCode_ = static_cast<int>(a32); exited_ = true; break;
      default: fail("unknown service " + std::to_string(num)); break;
    }
    if (d_.ucArch == UC_ARCH_RISCV && !exited_ && reason_ != Reason::Error) {
      uint64_t pc = readReg(d_.pcReg);  // ecall: resume after it
      (void)pc;
    }
  }

  ArchDef d_;
  TargetInfo info_;
  std::vector<RegInfo> regs_;
  uc_engine* uc_ = nullptr;
  csh cs_ = 0;
  bool loaded_ = false;
  uint32_t textEnd_ = 0;
  uint64_t steps_ = 0;
  int64_t limit_ = -1;
  bool skipBp_ = true, first_ = true, exited_ = false;
  // Block counting: see load().
  bool precise_ = false, overflow_ = false, seenBlock_ = false, inBlock_ = false;
  uint64_t startPc_ = 0, curBlockEnd_ = 0;
  uc_hook preciseHook_ = 0;
  std::vector<uc_hook> bpHooks_;
  std::unordered_set<uint32_t> hookedBps_;
  std::unordered_map<uint64_t, std::pair<uint32_t, uint32_t>> blockCount_;  // addr -> (size, insns)
  Reason reason_ = Reason::None;
  int exitCode_ = 0;
  std::string errMsg_, memErr_, outbuf_;
  uint32_t errPc_ = 0;
  std::unordered_set<uint32_t> bps_;
  IoHooks* hooks_ = nullptr;
};

std::vector<TargetInfo> unicornTargetInfos() {
  std::vector<TargetInfo> v;
  for (const auto& d : archs()) v.push_back(UnicornTarget(d).info());
  return v;
}

std::unique_ptr<Target> makeUnicornTarget(const std::string& id) {
  for (const auto& d : archs())
    if (d.id == id) return std::unique_ptr<Target>(new UnicornTarget(d));
  return nullptr;
}
#endif  // TITAN_UNICORN

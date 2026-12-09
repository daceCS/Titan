// SPDX-License-Identifier: GPL-2.0-or-later
#include "target_mips.h"

#include <cctype>
#include <cstdlib>

#include "disasm.h"
#include "syscalls.h"

MipsTarget::MipsTarget() : cpu_(new CPU()) {
  info_.id = "mips";
  info_.name = "MIPS32 (MARS-compatible)";
  info_.isa = "MIPS32";
  info_.littleEndian = true;
  Board& b = info_.board;
  b.id = "mars";
  b.name = "MARS memory map";
  b.description = "The MARS default configuration: text, data, heap, stack, kernel and MMIO segments.";
  b.clockHz = 0;
  using namespace layout;
  b.regions = {
      {"text", TEXT_BASE, EXTERN_BASE - TEXT_BASE, true, false, true},
      {"static data", EXTERN_BASE, HEAP_BASE - EXTERN_BASE, true, true, false},
      {"heap", HEAP_BASE, HEAP_LIMIT - HEAP_BASE, true, true, false},
      {"stack", HEAP_LIMIT, 0x80000000u - HEAP_LIMIT, true, true, false},
      {"kernel text", KTEXT_BASE, KDATA_BASE - KTEXT_BASE, true, false, true},
      {"kernel data", KDATA_BASE, MMIO_BASE - KDATA_BASE, true, true, false},
      {"MMIO", MMIO_BASE, 0x10000u, true, true, false},
  };
  for (int i = 0; i < 32; i++) regs_.push_back({kRegNames[i], 32, "general"});
  regs_.push_back({"hi", 32, "special"});
  regs_.push_back({"lo", 32, "special"});
  regs_.push_back({"pc", 32, "special"});
  for (int i = 0; i < 32; i++) regs_.push_back({"$f" + std::to_string(i), 32, "float"});
}

Program MipsTarget::assemble(const std::vector<std::string>& files, const AssemblerOptions& opts,
                             const std::map<std::string, std::string>* sources) {
  return ::assemble(files, opts, sources);
}

std::string MipsTarget::disassemble(const AssembledWord& w) const { return ::disassemble(w.word, w.addr); }

void MipsTarget::load(const Program& prog, const LoadOptions& o) {
  cpu_.reset(new CPU());
  CPU& c = *cpu_;
  c.delayedBranching = o.delayedBranching;
  c.selfModifyingCode = o.selfModifyingCode;
  c.fuse = o.fuse;
  for (const auto& w : prog.text) c.mem.w32(w.addr, w.word);
  for (const auto& ch : prog.data) c.mem.writeBytes(ch.addr, ch.bytes.data(), ch.bytes.size());
  c.textEnd = prog.textEnd;
  c.ktextEnd = prog.ktextEnd;
  c.pc = layout::TEXT_BASE;
  uint32_t m;
  if (o.startMain && prog.lookup("main", m)) c.pc = m;
  if (!o.args.empty()) c.setProgramArgs(o.args);
  c.sys().setHooks(hooks_);
}

void MipsTarget::setIoHooks(IoHooks* hooks) {
  hooks_ = hooks;
  cpu_->sys().setHooks(hooks);
}

StopReason MipsTarget::run(int64_t maxSteps, bool skipBp) { return cpu_->run(maxSteps, skipBp); }
void MipsTarget::setBreakpoints(const std::unordered_set<uint32_t>& bps) { cpu_->breakpoints = bps; }
void MipsTarget::flushIo() { cpu_->sys().flush(); }

uint64_t MipsTarget::reg(int i) const {
  if (i >= 0 && i < 32) return cpu_->r[i];
  if (i == kHi) return cpu_->hi;
  if (i == kLo) return cpu_->lo;
  if (i == kPc) return cpu_->pc;
  if (i >= kF0 && i < kF0 + 32) return cpu_->f[i - kF0];
  return 0;
}

bool MipsTarget::setReg(int i, uint64_t v) {
  uint32_t w = static_cast<uint32_t>(v);
  if (i > 0 && i < 32) cpu_->r[i] = w;  // $zero stays zero
  else if (i == kHi) cpu_->hi = w;
  else if (i == kLo) cpu_->lo = w;
  else if (i == kPc) cpu_->pc = w;
  else if (i >= kF0 && i < kF0 + 32) cpu_->f[i - kF0] = w;
  else return false;
  return true;
}

int MipsTarget::findReg(const std::string& name) const {
  std::string n = name;
  for (auto& ch : n) ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));
  if (n == "hi") return kHi;
  if (n == "lo") return kLo;
  if (n == "pc") return kPc;
  if (n.size() < 2 || n[0] != '$') return -1;
  std::string s = n.substr(1);
  if (s.size() >= 2 && s[0] == 'f' && isdigit(static_cast<unsigned char>(s[1]))) {
    int v = atoi(s.c_str() + 1);
    return v >= 0 && v < 32 ? kF0 + v : -1;
  }
  if (isdigit(static_cast<unsigned char>(s[0]))) {
    int v = atoi(s.c_str());
    return v >= 0 && v < 32 ? v : -1;
  }
  for (int i = 0; i < 32; i++)
    if (n == kRegNames[i]) return i;
  return -1;
}

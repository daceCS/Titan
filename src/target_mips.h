// SPDX-License-Identifier: GPL-2.0-or-later
// The MIPS32 target: the MARS-compatible assembler and CPU behind the Target interface.
#pragma once
#include <memory>

#include "target.h"

class MipsTarget : public Target {
 public:
  MipsTarget();
  const TargetInfo& info() const override { return info_; }

  Program assemble(const std::vector<std::string>& files, const AssemblerOptions& opts,
                   const std::map<std::string, std::string>* sources = nullptr) override;
  std::string disassemble(const AssembledWord& w) const override;
  void load(const Program& prog, const LoadOptions& opts) override;
  StopReason run(int64_t maxSteps, bool skipBreakpointAtStart = true) override;
  void setBreakpoints(const std::unordered_set<uint32_t>& bps) override;
  void flushIo() override;
  void setIoHooks(IoHooks* hooks) override;

  uint32_t pc() const override { return cpu_->pc; }
  uint64_t steps() const override { return cpu_->steps; }
  int exitCode() const override { return cpu_->exitCode; }
  const std::string& errorMessage() const override { return cpu_->errorMessage; }
  uint32_t errorPc() const override { return cpu_->errorPc; }

  const std::vector<RegInfo>& registers() const override { return regs_; }
  uint64_t reg(int i) const override;
  bool setReg(int i, uint64_t v) override;
  int findReg(const std::string& name) const override;

  uint32_t read32(uint32_t addr) const override { return cpu_->mem.r32(addr); }
  void readBytes(uint32_t addr, void* dst, size_t n) const override { cpu_->mem.readBytes(addr, dst, n); }

  // MIPS-only features (syscall hooks, backstep tracer, FP and CP0 panels).
  CPU& cpu() { return *cpu_; }
  const CPU& cpu() const { return *cpu_; }

  // Register positions.
  static constexpr int kHi = 32, kLo = 33, kPc = 34, kF0 = 35;

 private:
  TargetInfo info_;
  std::vector<RegInfo> regs_;
  std::unique_ptr<CPU> cpu_;
  IoHooks* hooks_ = nullptr;
};

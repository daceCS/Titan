// SPDX-License-Identifier: GPL-2.0-or-later
// Pipeline Simulator: the classic five-stage MIPS pipeline (IF, ID, EX, MEM, WB) of
// Patterson and Hennessy, as a timing model of the instructions the program really
// runs. It works out, for each instruction, the cycle it enters each stage: when it
// waits for a value (a data hazard), where a value is forwarded from, and which
// instructions are fetched down the wrong path after a taken branch and flushed.
//
// It is a teaching model: every stage takes one cycle (multiply, divide and floating
// point included), memory never misses, and branches are predicted not taken.
#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <vector>

struct PipeConfig {
  bool forwarding = true;  // EX/MEM and MEM/WB forwarding to EX (and to ID for branches)
  bool branchInId = true;  // branches and jr decided in ID (one bubble), else in EX (two)
};

class PipelineSim {
 public:
  void configure(const PipeConfig& c) { cfg = c; reset(); }
  void reset();
  // One instruction the program ran, in order. delaySlot: branches have a delay slot.
  // fetch reads the words fetched down the wrong path, to show them.
  void add(uint32_t pc, uint32_t word, bool delaySlot, const std::function<uint32_t(uint32_t)>& fetch = nullptr);
  // Forgets the most recent instruction (backstepping).
  void undo();
  // The totals and the most recent `rows` instructions (with flushed fetches).
  std::string json(int rows) const;
  PipeConfig cfg;

  // What a MIPS instruction reads and writes. Registers 0-31 are the GPRs, then HI,
  // LO, $f0-$f31 and the FP condition flags.
  enum { HI = 32, LO = 33, F0 = 34, FCC = 66 };
  struct Use {
    uint8_t src[6], nsrc = 0, dst[3], ndst = 0;
    bool load = false, store = false;
    bool branch = false;  // decided from registers (conditional branch, jr, jalr)
    bool jump = false;    // j, jal: always taken, target known in ID
    bool conditional = false;
  };
  static Use decode(uint32_t word);

  struct Fwd {
    uint8_t reg;
    uint8_t from;  // 1 EX/MEM, 2 MEM/WB
    uint8_t to;    // 0 EX, 1 ID (a branch's comparison)
  };
  struct Row {
    uint32_t pc, word;
    uint64_t f, d, e;      // cycles it enters IF, ID and EX (MEM is e + 1, WB e + 2)
    uint32_t stall = 0;    // cycles it waited in ID for a value
    uint32_t flushed = 0;  // wrong-path fetches flushed just before it
    bool loadUse = false;  // waited for a load
    bool taken = false;    // a branch or jump that changed the flow
    bool redirect = false; // fetched at the target of the branch before it
    bool delaySlot = false;
    uint32_t wrongPc = 0, wrong[2] = {0, 0};  // the flushed fetches
    Use use;
    std::vector<Fwd> fwd;
  };
  const std::deque<Row>& rows() const { return rows_; }
  uint64_t instructions() const { return n_; }
  uint64_t cycles() const;

 private:
  std::deque<Row> rows_;  // the most recent instructions, oldest first
  uint64_t n_ = 0, firstF_ = 0;
  uint64_t stalls_ = 0, loadUse_ = 0, flushed_ = 0, forwards_ = 0, branches_ = 0, taken_ = 0;
  static constexpr size_t kKeep = 2000;  // as many as backstepping can undo
};

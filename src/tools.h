// SPDX-License-Identifier: GPL-2.0-or-later
// Backstepping and the MARS analysis tools for the GUI.
//
// The Tracer runs a program one instruction at a time. Before each instruction
// it looks at the decoded instruction (CPU::peek) to see what it will change and
// what it will touch, records what is needed to undo it, and afterwards reports
// memory accesses and branch outcomes to the tools that are switched on. Without
// backstepping or a tracing tool the GUI runs the program untraced, at full speed.
#pragma once
#include <cstdint>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

#include "cpu.h"
#include "pipeline.h"

// Instruction Statistics and Instruction Counter.
struct InstrStats {
  enum Cat { ALU, JUMP, BRANCH, MEMORY, OTHER, NCAT };
  uint64_t total = 0;
  uint64_t cat[NCAT] = {};
  uint64_t rType = 0, iType = 0, jType = 0;
  void reset() { *this = InstrStats(); }
  void add(uint8_t op, uint32_t word);
  std::string json() const;
};

// Data Cache Simulator (MARS defaults: direct mapping, LRU, 8 blocks of 4 words).
struct CacheConfig {
  int placement = 0;  // 0 direct mapping, 1 fully associative, 2 N-way set associative
  int replace = 0;    // 0 LRU, 1 random
  int blocks = 8;     // number of blocks, a power of two from 1 to 256
  int blockWords = 4; // words per block, a power of two from 1 to 64
  int setSize = 2;    // blocks per set (N-way set associative only)
};
class CacheSim {
 public:
  CacheSim() { configure(CacheConfig()); }
  void configure(const CacheConfig& c);
  void reset();
  void access(uint32_t addr, bool write);
  std::string json() const;
  CacheConfig cfg;

 private:
  struct Block {
    bool valid = false;
    uint32_t tag = 0;
    uint64_t lastUse = 0;
  };
  int ways_ = 1, sets_ = 8;
  std::vector<Block> blocks_;
  uint64_t accesses_ = 0, hits_ = 0, misses_ = 0, writes_ = 0, clock_ = 0;
  int last_ = -1;
  bool lastHit_ = false;
  std::mt19937 rng_{12345};
};

// Branch History Table Simulator.
struct BhtConfig {
  int entries = 8;     // 8, 16 or 32 entries
  int bits = 1;        // 1-bit or 2-bit history
  bool initTaken = false;
};
class BhtSim {
 public:
  BhtSim() { configure(BhtConfig()); }
  void configure(const BhtConfig& c);
  void reset();
  void branch(uint32_t pc, bool taken);
  std::string json() const;
  BhtConfig cfg;

 private:
  struct Entry {
    int state = 0;  // saturating counter: taken predicted when state >= half
    uint64_t correct = 0, wrong = 0;
  };
  std::vector<Entry> table_;
  int last_ = -1;
  bool lastCorrect_ = false;
  uint64_t correct_ = 0, wrong_ = 0;
};

// Memory Reference Visualization: how often each word is read or written.
struct MemMap {
  std::unordered_map<uint32_t, uint32_t> counts;  // word address -> accesses
  void reset() { counts.clear(); }
  void access(uint32_t addr) { counts[addr & ~3u]++; }
  // Counts for `units` units of `unitWords` words each, starting at base.
  std::string json(uint32_t base, int units, int unitWords) const;
};

class Tracer {
 public:
  // What is switched on. Tracing happens when any of these is.
  bool backstep = true, stats = false, cache = false, memmap = false, bht = false, pipe = false;
  bool active() const { return backstep || stats || cache || memmap || bht || pipe; }
  // Only backstep history is wanted (no tool needs to see every instruction).
  bool onlyBackstep() const { return backstep && !stats && !cache && !memmap && !bht && !pipe; }

  // Like CPU::run, one instruction at a time, recording history and tool data.
  StopReason run(CPU& c, int64_t maxSteps, bool skipBreakpointAtStart);
  // Undoes the most recent instruction. False when there is no history.
  bool stepBack(CPU& c);
  size_t history() const { return count_; }
  void clearHistory() { count_ = 0; }
  void resetTools();

  InstrStats istats;
  CacheSim dcache;
  BhtSim bhtSim;
  MemMap mem;
  PipelineSim pipeline;

  static constexpr size_t kMaxHistory = 2000;  // as in MARS

 private:
  struct Undo {
    uint64_t steps;
    uint32_t pc, hi, lo, fcc, heapPtr, pendingPc, pendingNpc;
    int exitCode;
    uint32_t r[32], f[32], cp0[32];
    uint32_t memAddr = 0;  // a store's old bytes
    uint8_t memLen = 0;
    uint8_t mem[8];
    uint32_t bufAddr = 0;  // a syscall's buffer, old contents
    std::vector<uint8_t> buf;
  };
  Undo& push();
  void save(CPU& c, const DecodedInst& d, Undo& u);
  std::vector<Undo> ring_;
  size_t head_ = 0, count_ = 0;  // newest record is at head_ - 1
};

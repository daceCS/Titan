// SPDX-License-Identifier: GPL-2.0-or-later
#include "tools.h"

#include <algorithm>
#include <cstring>
#include <sstream>

#include "ops.h"

namespace {

bool isCondBranch(uint8_t op) {
  switch (op) {
    case OP_BEQ: case OP_BNE: case OP_BLEZ: case OP_BGTZ: case OP_BLTZ: case OP_BGEZ:
    case OP_BLTZAL: case OP_BGEZAL: case OP_BC1F: case OP_BC1T:
      return true;
    default:
      return false;
  }
}

// Words a load or store touches: up to two, and whether it writes them.
int memWords(uint8_t op, uint32_t ea, uint32_t out[2], bool& write) {
  write = false;
  switch (op) {
    case OP_LB: case OP_LBU: case OP_LH: case OP_LHU: case OP_LW: case OP_LL:
    case OP_LWL: case OP_LWR: case OP_LWC1:
      out[0] = ea & ~3u;
      return 1;
    case OP_LDC1:
      out[0] = ea & ~3u;
      out[1] = out[0] + 4;
      return 2;
    case OP_SB: case OP_SH: case OP_SW: case OP_SC: case OP_SWL: case OP_SWR: case OP_SWC1:
      write = true;
      out[0] = ea & ~3u;
      return 1;
    case OP_SDC1:
      write = true;
      out[0] = ea & ~3u;
      out[1] = out[0] + 4;
      return 2;
    default:
      return 0;
  }
}

// Bytes a store will overwrite: where and how many (0 when it is not a store).
int storeBytes(uint8_t op, uint32_t ea, uint32_t& at) {
  switch (op) {
    case OP_SB: at = ea; return 1;
    case OP_SH: at = ea; return 2;
    case OP_SW: case OP_SC: case OP_SWC1: at = ea; return 4;
    case OP_SWL: case OP_SWR: at = ea & ~3u; return 4;
    case OP_SDC1: at = ea; return 8;
    default: return 0;
  }
}

}  // namespace

// ---------------------------------------------------------------- statistics

void InstrStats::add(uint8_t op, uint32_t word) {
  total++;
  uint32_t opc = word >> 26;
  if (opc == 2 || opc == 3) jType++;
  else if (opc == 0 || opc == 0x1c || opc == 0x10 || opc == 0x11) rType++;
  else iType++;
  Cat c;
  switch (op) {
    case OP_J: case OP_JAL: case OP_JR: case OP_JALR:
      c = JUMP;
      break;
    case OP_SLL: case OP_SRL: case OP_SRA: case OP_SLLV: case OP_SRLV: case OP_SRAV:
    case OP_MFHI: case OP_MTHI: case OP_MFLO: case OP_MTLO:
    case OP_MULT: case OP_MULTU: case OP_DIV: case OP_DIVU:
    case OP_ADD: case OP_ADDU: case OP_SUB: case OP_SUBU: case OP_AND: case OP_OR: case OP_XOR:
    case OP_NOR: case OP_SLT: case OP_SLTU: case OP_ADDI: case OP_ADDIU: case OP_SLTI: case OP_SLTIU:
    case OP_ANDI: case OP_ORI: case OP_XORI: case OP_LUI: case OP_MOVZ: case OP_MOVN:
    case OP_MADD: case OP_MADDU: case OP_MUL: case OP_MSUB: case OP_MSUBU: case OP_CLZ: case OP_CLO:
      c = ALU;
      break;
    default: {
      uint32_t w[2];
      bool wr;
      if (isCondBranch(op)) c = BRANCH;
      else if (memWords(op, 0, w, wr)) c = MEMORY;
      else c = OTHER;
    }
  }
  cat[c]++;
}

std::string InstrStats::json() const {
  std::ostringstream js;
  js << "{\"total\":" << total << ",\"alu\":" << cat[ALU] << ",\"jump\":" << cat[JUMP]
     << ",\"branch\":" << cat[BRANCH] << ",\"memory\":" << cat[MEMORY] << ",\"other\":" << cat[OTHER]
     << ",\"r\":" << rType << ",\"i\":" << iType << ",\"j\":" << jType << "}";
  return js.str();
}

// ---------------------------------------------------------------- data cache

void CacheSim::configure(const CacheConfig& c) {
  auto pow2 = [](int v, int lo, int hi) {
    v = std::max(lo, std::min(hi, v));
    int p = 1;
    while (p * 2 <= v) p *= 2;
    return p;
  };
  cfg = c;
  cfg.blocks = pow2(c.blocks, 1, 256);
  cfg.blockWords = pow2(c.blockWords, 1, 64);
  cfg.setSize = pow2(c.setSize, 1, cfg.blocks);
  cfg.placement = std::max(0, std::min(2, c.placement));
  cfg.replace = c.replace == 1 ? 1 : 0;
  ways_ = cfg.placement == 0 ? 1 : cfg.placement == 1 ? cfg.blocks : cfg.setSize;
  sets_ = cfg.blocks / ways_;
  reset();
}

void CacheSim::reset() {
  blocks_.assign(static_cast<size_t>(cfg.blocks), Block());
  accesses_ = hits_ = misses_ = writes_ = clock_ = 0;
  last_ = -1;
  lastHit_ = false;
  rng_.seed(12345);
}

void CacheSim::access(uint32_t addr, bool write) {
  accesses_++;
  if (write) writes_++;
  clock_++;
  uint32_t blockAddr = addr / (4u * static_cast<uint32_t>(cfg.blockWords));
  uint32_t set = blockAddr % static_cast<uint32_t>(sets_);
  uint32_t tag = blockAddr / static_cast<uint32_t>(sets_);
  int first = static_cast<int>(set) * ways_;
  for (int i = first; i < first + ways_; i++) {
    Block& b = blocks_[static_cast<size_t>(i)];
    if (b.valid && b.tag == tag) {
      hits_++;
      b.lastUse = clock_;
      last_ = i;
      lastHit_ = true;
      return;
    }
  }
  misses_++;
  int victim = -1;
  for (int i = first; i < first + ways_ && victim < 0; i++)
    if (!blocks_[static_cast<size_t>(i)].valid) victim = i;
  if (victim < 0) {
    if (cfg.replace == 1) {
      victim = first + static_cast<int>(rng_() % static_cast<uint32_t>(ways_));
    } else {
      victim = first;
      for (int i = first + 1; i < first + ways_; i++)
        if (blocks_[static_cast<size_t>(i)].lastUse < blocks_[static_cast<size_t>(victim)].lastUse) victim = i;
    }
  }
  blocks_[static_cast<size_t>(victim)] = Block{true, tag, clock_};
  last_ = victim;
  lastHit_ = false;
}

std::string CacheSim::json() const {
  std::ostringstream js;
  js << "{\"placement\":" << cfg.placement << ",\"replace\":" << cfg.replace << ",\"blocks\":" << cfg.blocks
     << ",\"blockWords\":" << cfg.blockWords << ",\"setSize\":" << ways_ << ",\"sets\":" << sets_
     << ",\"accesses\":" << accesses_ << ",\"hits\":" << hits_ << ",\"misses\":" << misses_
     << ",\"writes\":" << writes_ << ",\"last\":" << last_ << ",\"lastHit\":" << (lastHit_ ? "true" : "false")
     << ",\"table\":[";
  for (size_t i = 0; i < blocks_.size(); i++)
    js << (i ? "," : "") << "[" << (blocks_[i].valid ? 1 : 0) << "," << blocks_[i].tag << "]";
  js << "]}";
  return js.str();
}

// ---------------------------------------------------------------- branch history table

void BhtSim::configure(const BhtConfig& c) {
  cfg = c;
  cfg.entries = c.entries >= 32 ? 32 : c.entries >= 16 ? 16 : 8;
  cfg.bits = c.bits == 2 ? 2 : 1;
  reset();
}

void BhtSim::reset() {
  Entry e;
  e.state = cfg.initTaken ? (cfg.bits == 2 ? 3 : 1) : 0;
  table_.assign(static_cast<size_t>(cfg.entries), e);
  last_ = -1;
  lastCorrect_ = false;
  correct_ = wrong_ = 0;
}

void BhtSim::branch(uint32_t pc, bool taken) {
  int i = static_cast<int>((pc >> 2) % static_cast<uint32_t>(cfg.entries));
  Entry& e = table_[static_cast<size_t>(i)];
  int max = cfg.bits == 2 ? 3 : 1;
  bool predictTaken = cfg.bits == 2 ? e.state >= 2 : e.state == 1;
  bool ok = predictTaken == taken;
  if (ok) { e.correct++; correct_++; } else { e.wrong++; wrong_++; }
  if (taken) e.state = std::min(max, e.state + 1);
  else e.state = std::max(0, e.state - 1);
  last_ = i;
  lastCorrect_ = ok;
}

std::string BhtSim::json() const {
  std::ostringstream js;
  js << "{\"entries\":" << cfg.entries << ",\"bits\":" << cfg.bits << ",\"initTaken\":" << (cfg.initTaken ? "true" : "false")
     << ",\"correct\":" << correct_ << ",\"wrong\":" << wrong_ << ",\"last\":" << last_
     << ",\"lastCorrect\":" << (lastCorrect_ ? "true" : "false") << ",\"table\":[";
  for (size_t i = 0; i < table_.size(); i++) {
    const Entry& e = table_[i];
    bool pt = cfg.bits == 2 ? e.state >= 2 : e.state == 1;
    js << (i ? "," : "") << "[" << e.state << "," << (pt ? 1 : 0) << "," << e.correct << "," << e.wrong << "]";
  }
  js << "]}";
  return js.str();
}

// ---------------------------------------------------------------- memory map

std::string MemMap::json(uint32_t base, int units, int unitWords) const {
  std::ostringstream js;
  js << "{\"base\":" << base << ",\"unitWords\":" << unitWords << ",\"counts\":[";
  base &= ~3u;
  for (int u = 0; u < units; u++) {
    uint64_t sum = 0;
    if (!counts.empty())
      for (int w = 0; w < unitWords; w++) {
        auto it = counts.find(base + 4u * static_cast<uint32_t>(u * unitWords + w));
        if (it != counts.end()) sum += it->second;
      }
    js << (u ? "," : "") << sum;
  }
  js << "]}";
  return js.str();
}

// ---------------------------------------------------------------- tracer

void Tracer::resetTools() {
  istats.reset();
  dcache.reset();
  bhtSim.reset();
  mem.reset();
  pipeline.reset();
}

Tracer::Undo& Tracer::push() {
  if (ring_.empty()) ring_.resize(kMaxHistory);
  Undo& u = ring_[head_];
  head_ = (head_ + 1) % kMaxHistory;
  if (count_ < kMaxHistory) count_++;
  return u;
}

void Tracer::save(CPU& c, const DecodedInst& d, Undo& u) {
  u.steps = c.steps;
  u.pc = c.pc;
  u.hi = c.hi;
  u.lo = c.lo;
  u.fcc = c.fcc;
  u.heapPtr = c.heapPtr;
  u.pendingPc = c.pendingPc;
  u.pendingNpc = c.pendingNpc;
  u.exitCode = c.exitCode;
  memcpy(u.r, c.r, sizeof u.r);
  memcpy(u.f, c.f, sizeof u.f);
  memcpy(u.cp0, c.cp0, sizeof u.cp0);
  u.memLen = 0;
  u.buf.clear();
  uint32_t at = 0;
  int n = storeBytes(d.op, c.r[d.s] + d.imm, at);
  if (n > 0 && static_cast<uint64_t>(at) + static_cast<uint64_t>(n) <= (uint64_t{1} << 32)) {
    u.memAddr = at;
    u.memLen = static_cast<uint8_t>(n);
    c.mem.readBytes(at, u.mem, static_cast<size_t>(n));
  }
  if (d.op == OP_SYSCALL) {
    // Syscalls that fill a buffer: 8 (read string: $a0, $a1 bytes) and 14
    // (read from file: $a1, $a2 bytes). Keep what they will overwrite.
    uint32_t buf = 0;
    int64_t len = 0;
    if (c.r[2] == 8) { buf = c.r[4]; len = static_cast<int32_t>(c.r[5]); }
    if (c.r[2] == 14) { buf = c.r[5]; len = static_cast<int32_t>(c.r[6]); }
    len = std::min<int64_t>(len, 16 << 20);
    if (len > 0 && static_cast<uint64_t>(buf) + static_cast<uint64_t>(len) <= layout::MMIO_BASE) {
      u.bufAddr = buf;
      u.buf.resize(static_cast<size_t>(len));
      c.mem.readBytes(buf, u.buf.data(), u.buf.size());
    }
  }
}

StopReason Tracer::run(CPU& c, int64_t maxSteps, bool skipBp) {
  const uint64_t limit = maxSteps < 0 ? UINT64_MAX : static_cast<uint64_t>(maxSteps);
  bool first = true;
  for (;;) {
    if (c.steps >= limit) return StopReason::MaxSteps;
    DecodedInst d;
    c.peek(c.pc, d);
    const uint32_t pc0 = c.pc;
    const uint64_t s0 = c.steps;
    const uint32_t ea = c.r[d.s] + d.imm;
    const uint32_t word = stats || pipe ? c.mem.r32(pc0) : 0;
    if (backstep) save(c, d, push());
    StopReason r = c.run(static_cast<int64_t>(s0 + 1), skipBp && first);
    first = false;
    if (c.steps == s0) {  // nothing ran (breakpoint, end of program)
      if (backstep && count_ > 0) {
        head_ = (head_ + kMaxHistory - 1) % kMaxHistory;
        count_--;
      }
      if (r == StopReason::MaxSteps) continue;
      return r;
    }
    if (stats) istats.add(d.op, word);
    if (pipe) pipeline.add(pc0, word, c.delayedBranching, [&c](uint32_t a) { return c.mem.r32(a); });
    if (r != StopReason::Error) {
      if (cache || memmap) {
        uint32_t w[2];
        bool write;
        int n = memWords(d.op, ea, w, write);
        for (int i = 0; i < n; i++) {
          if (w[i] >= layout::MMIO_BASE) continue;
          if (cache) dcache.access(w[i], write);
          if (memmap) mem.access(w[i]);
        }
      }
      if (bht && isCondBranch(d.op)) {
        bool taken = c.delayedBranching ? (c.pendingPc == c.pc && c.pendingNpc != pc0 + 8) : (c.pc != pc0 + 4);
        bhtSim.branch(pc0, taken);
      }
    }
    if (r != StopReason::MaxSteps) return r;
  }
}

bool Tracer::stepBack(CPU& c) {
  if (count_ == 0) return false;
  head_ = (head_ + kMaxHistory - 1) % kMaxHistory;
  count_--;
  Undo& u = ring_[head_];
  if (pipe) pipeline.undo();
  if (!u.buf.empty()) c.mem.writeBytes(u.bufAddr, u.buf.data(), u.buf.size());
  if (u.memLen) c.mem.writeBytes(u.memAddr, u.mem, u.memLen);
  memcpy(c.r, u.r, sizeof u.r);
  memcpy(c.f, u.f, sizeof u.f);
  memcpy(c.cp0, u.cp0, sizeof u.cp0);
  c.steps = u.steps;
  c.pc = u.pc;
  c.hi = u.hi;
  c.lo = u.lo;
  c.fcc = u.fcc;
  c.heapPtr = u.heapPtr;
  c.pendingPc = u.pendingPc;
  c.pendingNpc = u.pendingNpc;
  c.exitCode = u.exitCode;
  c.errorMessage.clear();
  return true;
}

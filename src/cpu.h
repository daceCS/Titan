// SPDX-License-Identifier: GPL-2.0-or-later
// MIPS32 CPU simulator (MARS-compatible behavior) with a pre-decoding interpreter.
#pragma once
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

#include "memory.h"

// Default MARS memory configuration.
namespace layout {
constexpr uint32_t TEXT_BASE = 0x00400000;
constexpr uint32_t EXTERN_BASE = 0x10000000;
constexpr uint32_t GP_INIT = 0x10008000;
constexpr uint32_t DATA_BASE = 0x10010000;
constexpr uint32_t HEAP_BASE = 0x10040000;
constexpr uint32_t STACK_INIT = 0x7fffeffc;
constexpr uint32_t KTEXT_BASE = 0x80000000;
constexpr uint32_t EXC_HANDLER = 0x80000180;
constexpr uint32_t KDATA_BASE = 0x90000000;
constexpr uint32_t MMIO_BASE = 0xffff0000;
// MARS caps the heap at 4 MiB of data segment. We allow ~1.75 GiB so that
// large programs and data sets fit; the stack keeps the top 16 MiB below 0x7fffffff.
constexpr uint32_t HEAP_LIMIT = 0x7f000000;
}  // namespace layout

enum ExcCode : int {
  EXC_FATAL = -1,  // not catchable by a kernel handler (e.g. bad syscall input)
  EXC_ADEL = 4,
  EXC_ADES = 5,
  EXC_SYSCALL = 8,
  EXC_BREAK = 9,
  EXC_RI = 10,
  EXC_OV = 12,
  EXC_TRAP = 13,
};

struct SimException {
  int code;
  uint32_t badaddr;
  std::string msg;
};

enum class StopReason { Exit, DropOff, MaxSteps, Error, Breakpoint };

class Syscalls;

// A matched int8 matrix-multiply group loop (see CPU::matchLoop): per iteration a
// run of R fused lw/lb/mult+madd steps, then K exact integer sums split out of
// HI:LO, converted to float, scaled and accumulated, then pointer updates and
// bnez. Register fields are register numbers bound when matching.
struct LoopKernel {
  uint8_t K;             // 2: two rows per word (split at bit 24); 3: three (bits 13, 26)
  uint32_t R, P;         // steps per run; instructions per iteration
  uint32_t head, exitPc;
  uint8_t A, X, S, C, W, B, T2, T3, T4, T5;  // integer registers
  uint8_t V[3], G, Pr[3], Q[3];              // FP: converted sums, act scale, products, accumulators
  uint32_t o1, o2, sa, c[3];                 // load offsets
  int32_t stride, xstep, sstep;              // pointer increments
};

// A matched float vector loop (see CPU::matchFloatLoop): y += a*x, x *= a, a dot
// product or a sum of squares over consecutive floats, one element per
// iteration, counted down in C. The native loop does the same float operations
// in the same order (operand order included) and leaves every register as the
// last iteration would.
struct FloatLoop {
  enum Kind : uint8_t { AXPY, SCAL, DOT, SUMSQ, AMAX, QUANT, FINDGT, VMUL, VMA, FCOPY, SCMUL } kind;
  bool swapMul, swapAdd;     // operand order of mul.s / add.s
  uint8_t P, Q, A, S;        // FP: product (or loaded x), loaded y, scalar, sum
  uint8_t X, Y, C;           // integer: pointers and counter
  uint8_t cc, T;             // AMAX, FINDGT: condition flag; QUANT: register of the stored byte
  uint8_t Z, R;              // VMUL, VMA, SCMUL: third pointer; VMA: loaded/stored accumulator
  uint32_t oz, out;          // its offset; FINDGT: branch target when found
  uint32_t ox, oy;           // load/store offsets
  uint32_t len;              // instructions per iteration
  uint32_t head, exitPc;
};

// A matrix-vector product around a loop kernel (see CPU::matchMatVec): per pass,
// zero the K accumulators, copy the activation pointer, scale pointer and group
// count, run the kernel, store the K sums at O, O += 4K, N -= 1, loop.
struct MatVecLoop {
  uint32_t kernel;               // index into loops_
  uint8_t O, N;                  // output pointer, passes left
  uint8_t X, Xs, S, Ss, C, Cs;   // the three moves: destination, source
  uint32_t head;
  uint32_t pro, epi;             // instructions before and after the kernel per pass
};

// A call (jal) of the exp routine of the LLM programs (see CPU::matchExpCall):
// clamp, Cody-Waite reduction, degree-6 polynomial, scale by 2^n. Register
// fields are bound when matching; the native version performs the same
// instructions in order.
struct ExpCall {
  uint8_t cc, X, HI, LO, R, T1, T2, T3, N, L2E, HALF, C1, C2, P7, P5, P4, P3, ONE;
};

class ThreadPool;

class CPU {
 public:
  CPU();
  ~CPU();

  // Architectural state. r[32] is a write sink for $zero, r[33] unused.
  uint32_t r[34];
  uint32_t hi = 0, lo = 0;
  uint32_t pc = layout::TEXT_BASE;
  uint32_t f[32];
  uint32_t fcc = 0;  // 8 FP condition flags
  uint32_t cp0[32];
  Memory mem;

  // Configuration.
  bool delayedBranching = false;
  bool selfModifyingCode = false;
  bool fuse = true;  // form fused lw/lb/madd steps when decoding (see CPU::decode)
  int threads = 0;   // host threads for whole matrix-vector products (0: one per core, 1: none)
  uint32_t textEnd = layout::TEXT_BASE;    // one past last assembled user instruction
  uint32_t ktextEnd = layout::KTEXT_BASE;  // one past last kernel instruction
  uint32_t heapPtr = layout::HEAP_BASE;

  // Results.
  int exitCode = 0;
  uint64_t steps = 0;
  std::string errorMessage;
  uint32_t errorPc = 0;

  // Optional: maps an address to "file line N" for error messages.
  std::function<std::string(uint32_t)> describeAddress;

  // Runs until exit/error or until `steps` reaches maxSteps (-1 = no limit).
  // With breakpoints set, stops before executing a breakpoint address; the
  // instruction at the starting pc is exempt when skipBreakpointAtStart.
  StopReason run(int64_t maxSteps, bool skipBreakpointAtStart = true);
  std::unordered_set<uint32_t> breakpoints;

  // Decodes the instruction at addr on its own (never fused) without running it.
  void peek(uint32_t addr, DecodedInst& d) { decodeOne(addr, d); }

  // Delayed branching: when a run stops between a branch and its delay slot,
  // the next run resumes with this target (pendingPc is the stopped pc).
  uint32_t pendingPc = 0xffffffffu, pendingNpc = 0;

  void setProgramArgs(const std::vector<std::string>& args);
  Syscalls& sys() { return *sys_; }

  // FP helpers.
  float getS(int i) const;
  void setS(int i, float v);
  double getD(int i) const;
  void setD(int i, double v);

 private:
  template <bool DB, bool BP>
  StopReason runImpl(int64_t maxSteps, bool skipBp);
  void decode(uint32_t addr, DecodedInst& d);
  uint32_t matchLoop(uint32_t head, const DecodedInst& d);
  bool execLoop(const LoopKernel& k, uint32_t& pc, uint64_t& n, uint64_t limit);
  std::vector<LoopKernel> loops_;
  uint32_t matchFloatLoop(uint32_t head);
  bool execFloatLoop(const FloatLoop& k, uint32_t& pc, uint64_t& n, uint64_t limit);
  std::vector<FloatLoop> floops_;
  uint32_t matchMatVec(uint32_t head);
  bool execMatVec(const MatVecLoop& m, uint32_t& pc, uint64_t& n, uint64_t limit);
  std::vector<MatVecLoop> mvloops_;
  uint32_t matchExpCall(uint32_t target);
  bool execExpCall(const ExpCall& e, uint32_t link, uint32_t& pc, uint64_t& n, uint64_t limit);
  std::vector<ExpCall> expcalls_;
  std::unique_ptr<ThreadPool> pool_;
  void decodeOne(uint32_t addr, DecodedInst& d);

  uint32_t slowLoad(uint32_t a, int size, bool isSigned);
  void slowStore(uint32_t a, uint32_t v, int size);

  __attribute__((always_inline)) inline uint32_t load32(uint32_t a);
  __attribute__((always_inline)) inline uint32_t load16(uint32_t a, bool sgn);
  __attribute__((always_inline)) inline uint32_t load8(uint32_t a, bool sgn);
  __attribute__((always_inline)) inline void store32(uint32_t a, uint32_t v);
  __attribute__((always_inline)) inline void store16(uint32_t a, uint32_t v);
  __attribute__((always_inline)) inline void store8(uint32_t a, uint32_t v);

  std::unique_ptr<Syscalls> sys_;
  friend class Syscalls;
};

std::string javaFloatToString(float v);
std::string javaDoubleToString(double v);

// SPDX-License-Identifier: GPL-2.0-or-later
#include "cpu.h"

#include <charconv>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <limits>
#include <map>
#include <string>
#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>

#if defined(__ARM_NEON) && defined(__aarch64__)
#include <arm_neon.h>
#endif

#include "ops.h"
#include "syscalls.h"

namespace {


inline uint8_t D(uint32_t r) { return r == 0 ? 32 : static_cast<uint8_t>(r); }

// MARS semantics for float->int conversions: NaN, infinities and out-of-range
// values produce Integer.MAX_VALUE.
template <class T>
inline uint32_t toWord(T v, int mode) {
  if (std::isnan(v) || std::isinf(v) || v < static_cast<T>(-2147483648.0) ||
      v > static_cast<T>(2147483647.0))
    return 0x7fffffffu;
  T r;
  switch (mode) {
    case 0: r = std::nearbyint(v); break;  // round: ties-to-even (default mode)
    case 1: r = std::trunc(v); break;
    case 2: r = std::ceil(v); break;
    default: r = std::floor(v); break;
  }
  if (r < static_cast<T>(-2147483648.0) || r > static_cast<T>(2147483647.0)) return 0x7fffffffu;
  return static_cast<uint32_t>(static_cast<int32_t>(r));
}

[[noreturn]] void raise(int code, uint32_t addr, const std::string& msg) {
  throw SimException{code, addr, msg};
}

std::string hex8(uint32_t v) {
  char b[16];
  snprintf(b, sizeof b, "0x%08x", v);
  return b;
}

}  // namespace

CPU::CPU() : sys_(new Syscalls(*this)) {
  memset(r, 0, sizeof r);
  memset(f, 0, sizeof f);
  memset(cp0, 0, sizeof cp0);
  r[28] = layout::GP_INIT;
  r[29] = layout::STACK_INIT;
  cp0[12] = 0x0000ff11;  // status, as MARS initializes it
}

// A few host threads that run the passes of a matrix-vector product in parallel
// (each pass writes only its own outputs, so the result does not depend on how
// passes are spread over threads).
class ThreadPool {
 public:
  explicit ThreadPool(int n) {
    for (int i = 0; i < n; i++) workers_.emplace_back([this] { work(); });
  }
  ~ThreadPool() {
    {
      std::lock_guard<std::mutex> l(m_);
      stop_ = true;
    }
    cv_.notify_all();
    for (auto& t : workers_) t.join();
  }
  int size() const { return static_cast<int>(workers_.size()) + 1; }
  // Runs job(i) for i in [0, count), on the workers and the calling thread.
  void run(uint32_t count, const std::function<void(uint32_t)>& job) {
    {
      std::lock_guard<std::mutex> l(m_);
      job_ = &job;
      count_ = count;
      next_.store(0);
      busy_ = static_cast<int>(workers_.size());
      gen_++;
    }
    cv_.notify_all();
    drain();
    std::unique_lock<std::mutex> l(m_);
    done_.wait(l, [this] { return busy_ == 0; });
    job_ = nullptr;
  }

 private:
  void drain() {
    for (;;) {
      uint32_t i = next_.fetch_add(1);
      if (i >= count_) return;
      (*job_)(i);
    }
  }
  void work() {
    uint64_t seen = 0;
    for (;;) {
      {
        std::unique_lock<std::mutex> l(m_);
        cv_.wait(l, [&] { return stop_ || gen_ != seen; });
        if (stop_) return;
        seen = gen_;
      }
      drain();
      std::lock_guard<std::mutex> l(m_);
      if (--busy_ == 0) done_.notify_one();
    }
  }
  std::vector<std::thread> workers_;
  std::mutex m_;
  std::condition_variable cv_, done_;
  const std::function<void(uint32_t)>* job_ = nullptr;
  uint32_t count_ = 0;
  std::atomic<uint32_t> next_{0};
  int busy_ = 0;
  uint64_t gen_ = 0;
  bool stop_ = false;
};

CPU::~CPU() = default;

float CPU::getS(int i) const {
  float v;
  memcpy(&v, &f[i], 4);
  return v;
}
void CPU::setS(int i, float v) { memcpy(&f[i], &v, 4); }
double CPU::getD(int i) const {
  uint64_t b = (static_cast<uint64_t>(f[(i + 1) & 31]) << 32) | f[i];
  double v;
  memcpy(&v, &b, 8);
  return v;
}
void CPU::setD(int i, double v) {
  uint64_t b;
  memcpy(&b, &v, 8);
  f[i] = static_cast<uint32_t>(b);
  f[(i + 1) & 31] = static_cast<uint32_t>(b >> 32);
}

void CPU::setProgramArgs(const std::vector<std::string>& args) {
  // Like MARS: strings are stored at the top of the stack region, followed by
  // the argv pointer array; $a0 = argc, $a1 = argv, $sp below the array.
  uint32_t top = layout::STACK_INIT;
  std::vector<uint32_t> ptrs;
  for (const auto& a : args) {
    top -= static_cast<uint32_t>(a.size() + 1);
    mem.writeBytes(top, a.c_str(), a.size() + 1);
    ptrs.push_back(top);
  }
  top &= ~3u;
  top -= 4;  // NULL terminator for argv
  mem.w32(top, 0);
  for (size_t i = ptrs.size(); i-- > 0;) {
    top -= 4;
    mem.w32(top, ptrs[i]);
  }
  r[4] = static_cast<uint32_t>(args.size());
  r[5] = top;
  r[29] = (top - 4) & ~7u;
}

// ---------------------------------------------------------------- memory ops

uint32_t CPU::slowLoad(uint32_t a, int size, bool isSigned) {
  if (a >= layout::MMIO_BASE) {
    uint32_t v = sys_->mmioRead(a);
    if (size == 4) return v;
    uint32_t shift = (a & 3) * 8;
    if (size == 2) {
      v = (v >> shift) & 0xffff;
      return isSigned ? static_cast<uint32_t>(static_cast<int16_t>(v)) : v;
    }
    v = (v >> shift) & 0xff;
    return isSigned ? static_cast<uint32_t>(static_cast<int8_t>(v)) : v;
  }
  raise(EXC_ADEL, a, "address out of range " + hex8(a));
}

void CPU::slowStore(uint32_t a, uint32_t v, int size) {
  if (a >= layout::TEXT_BASE && a < layout::EXTERN_BASE) {
    if (!selfModifyingCode)
      raise(EXC_ADES, a,
            "cannot write directly to text segment " + hex8(a) + " (enable the smc option)");
    if (size == 4)
      mem.w32(a, v);
    else if (size == 2)
      mem.w16(a, static_cast<uint16_t>(v));
    else
      mem.w8(a, static_cast<uint8_t>(v));
    return;
  }
  if (a >= layout::MMIO_BASE) {
    sys_->mmioWrite(a, v, size);
    return;
  }
  raise(EXC_ADES, a, "address out of range " + hex8(a));
}

__attribute__((always_inline)) inline uint32_t CPU::load32(uint32_t a) {
  if (a & 3) raise(EXC_ADEL, a, "fetch address not aligned on word boundary " + hex8(a));
  if (a - layout::TEXT_BASE >= layout::MMIO_BASE - layout::TEXT_BASE) return slowLoad(a, 4, false);
  return mem.r32(a);
}
__attribute__((always_inline)) inline uint32_t CPU::load16(uint32_t a, bool sgn) {
  if (a & 1) raise(EXC_ADEL, a, "fetch address not aligned on halfword boundary " + hex8(a));
  if (a - layout::TEXT_BASE >= layout::MMIO_BASE - layout::TEXT_BASE) return slowLoad(a, 2, sgn);
  uint16_t v = mem.r16(a);
  return sgn ? static_cast<uint32_t>(static_cast<int16_t>(v)) : v;
}
__attribute__((always_inline)) inline uint32_t CPU::load8(uint32_t a, bool sgn) {
  if (a - layout::TEXT_BASE >= layout::MMIO_BASE - layout::TEXT_BASE) return slowLoad(a, 1, sgn);
  uint8_t v = mem.r8(a);
  return sgn ? static_cast<uint32_t>(static_cast<int8_t>(v)) : v;
}
__attribute__((always_inline)) inline void CPU::store32(uint32_t a, uint32_t v) {
  if (a & 3) raise(EXC_ADES, a, "store address not aligned on word boundary " + hex8(a));
  if (a - layout::EXTERN_BASE >= layout::MMIO_BASE - layout::EXTERN_BASE) return slowStore(a, v, 4);
  mem.w32(a, v);
}
__attribute__((always_inline)) inline void CPU::store16(uint32_t a, uint32_t v) {
  if (a & 1) raise(EXC_ADES, a, "store address not aligned on halfword boundary " + hex8(a));
  if (a - layout::EXTERN_BASE >= layout::MMIO_BASE - layout::EXTERN_BASE) return slowStore(a, v, 2);
  mem.w16(a, static_cast<uint16_t>(v));
}
__attribute__((always_inline)) inline void CPU::store8(uint32_t a, uint32_t v) {
  if (a - layout::EXTERN_BASE >= layout::MMIO_BASE - layout::EXTERN_BASE) return slowStore(a, v, 1);
  mem.w8(a, static_cast<uint8_t>(v));
}

// Exact sum of L products of little-endian int32 words and int8 bytes (a run of
// fused lw/lb/madd steps); L <= 255.
static inline int64_t dotI32I8(const uint8_t* w, const int8_t* b, uint32_t L) {
  uint32_t k = 0;
  int64_t s = 0;
#if defined(__ARM_NEON) && defined(__aarch64__)
  // Split each word into w = hi * 2^16 + lo (hi signed, lo unsigned 16-bit). Every
  // product then fits in 24 bits and L of them in an int32, so both partial sums
  // are exact; s = 2^16 * sum(hi*b) + sum(lo*b).
  int32x4_t accH = vdupq_n_s32(0), accL = vdupq_n_s32(0);
  for (; k + 8 <= L; k += 8) {
    int16x8x2_t ww = vld2q_s16(reinterpret_cast<const int16_t*>(w + 4 * k));  // [0] low halves, [1] high
    int16x8_t bb = vmovl_s8(vld1_s8(b + k));
    accH = vmlal_s16(accH, vget_low_s16(ww.val[1]), vget_low_s16(bb));
    accH = vmlal_high_s16(accH, ww.val[1], bb);
    uint16x8_t lo = vreinterpretq_u16_s16(ww.val[0]);
    accL = vmlaq_s32(accL, vreinterpretq_s32_u32(vmovl_u16(vget_low_u16(lo))), vmovl_s16(vget_low_s16(bb)));
    accL = vmlaq_s32(accL, vreinterpretq_s32_u32(vmovl_high_u16(lo)), vmovl_high_s16(bb));
  }
  s = static_cast<int64_t>(vaddvq_s32(accH)) * 65536 + static_cast<int64_t>(vaddvq_s32(accL));
#endif
  for (; k < L; k++) {
    int32_t wk;
    memcpy(&wk, w + 4 * k, 4);
    s += static_cast<int64_t>(wk) * b[k];
  }
  return s;
}

// Native kernels read and write simulated memory in bulk, so they commit what
// they touch first (see Memory::prepare): count accesses of width bytes, step
// apart, from first.
static void prepareStrided(const Memory& mem, int64_t first, int64_t step, uint64_t count, uint32_t width) {
  if (count == 0) return;
  const int64_t end = first + step * static_cast<int64_t>(count - 1);
  const int64_t lo = std::max<int64_t>(std::min(first, end), 0);
  const int64_t hi = std::min<int64_t>(std::max(first, end) + width - 1, 0xffffffffLL);
  if (lo <= hi) mem.prepare(static_cast<uint32_t>(lo), static_cast<uint64_t>(hi - lo + 1));
}

// `base + address` for the kernels below: the host pointer of a simulated address, through
// Memory (a plain offset into one big mapping, or a lookup in the browser build's chunk table).
// A kernel prepares every range it touches first, so a pointer stays good along its range.
struct MemBase {
  const Memory& m;
  uint8_t* operator+(uint64_t a) const { return m.host(static_cast<uint32_t>(a)); }
};

// ---------------------------------------------------------------- decoder

// Decodes the instruction at addr, fusing it with the next two when they form
// lw / lb / madd (or mult) on the loaded values: the int8 dot-product step of the
// int8 matrix kernels. The fused form does exactly what the three instructions do, in
// order; the interpreter falls back to the plain lw whenever that could differ
// (delayed branching, a step limit or breakpoint inside the sequence).
// Self-modifying code disables fusion; otherwise text never changes after
// loading, and Memory clears a fused decode when either later word is written.
void CPU::decode(uint32_t addr, DecodedInst& d) {
  decodeOne(addr, d);
  if (d.op != OP_LW || !fuse || selfModifyingCode) return;
  DecodedInst b, c;
  decodeOne(addr + 4, b);
  if (b.op != OP_LB) return;
  decodeOne(addr + 8, c);
  if (c.op != OP_MADD && c.op != OP_MULT) return;
  if (d.d == 32 || b.d == 32 || d.d == b.d) return;  // both loads must land in real, distinct registers
  if (!((c.s == d.d && c.t == b.d) || (c.s == b.d && c.t == d.d))) return;
  d.op = OP_LW_LB_MADD;
  d.d2 = b.d;
  d.s2 = b.s;
  d.imm2 = b.imm;
  d.x2 = c.op == OP_MULT;
  d.run = 1;
  // How many fused steps from here form a run that can execute as one dot
  // product: the same registers, madd (not mult) after the first step, word
  // offsets rising by 4 and byte offsets by 1, base registers that the loads
  // never overwrite. (At most 255 steps: Memory clears a decode when any of the
  // 4 KiB after it is written.)
  if (d.s == d.d || d.s == d.d2 || d.s2 == d.d || d.s2 == d.d2) return;
  uint32_t a = addr + 12;
  uint32_t imm = d.imm, imm2 = d.imm2;
  while (d.run < 255) {
    DecodedInst x, y, z;
    decodeOne(a, x);
    if (x.op != OP_LW || x.d != d.d || x.s != d.s || x.imm != imm + 4) break;
    decodeOne(a + 4, y);
    if (y.op != OP_LB || y.d != d.d2 || y.s != d.s2 || y.imm != imm2 + 1) break;
    decodeOne(a + 8, z);
    if (z.op != OP_MADD || !((z.s == d.d && z.t == d.d2) || (z.s == d.d2 && z.t == d.d))) break;
    imm += 4;
    imm2 += 1;
    d.run++;
    a += 12;
  }
}

// ---------------------------------------------------------------- loop kernels
//
// The int8 matrix-multiply group loops (a common shape in int8 kernels): a run of R fused
// steps starting with mult (one group's dot product in HI:LO), then a fixed
// integer sequence that splits HI:LO into K exact sums, their conversion to
// float, a scale load per sum and one for the activations, float multiply-adds
// into K accumulators, four pointer/counter increments and bnez back to the run.
// The patterns below fix the instruction sequence; registers, offsets and
// increments are free symbols, bound when matching. The native loop then does
// exactly what those instructions do, in the same order (float operations
// included), and leaves every register as the last iteration would.

namespace {
// One pattern instruction. Fields are register symbols ("A", "V0"...), integer
// constants ("8", "-1"), "0" for $zero, or "" for a field that must be 0.
// Immediate symbols bind 32-bit values; "head" must equal the loop head.
struct Pat {
  uint8_t op;
  const char *d, *s, *t, *imm;
};
const Pat kPair[] = {
    {OP_MFLO, "T2", "", "", ""},       {OP_MFHI, "T3", "", "", ""},
    {OP_SLL, "T4", "T2", "", "8"},     {OP_SRA, "T4", "T4", "", "8"},
    {OP_SLL, "T3", "T3", "", "8"},     {OP_SRL, "T5", "T2", "", "24"},
    {OP_OR, "T3", "T3", "T5", ""},     {OP_SRL, "T5", "T4", "", "31"},
    {OP_ADDU, "T3", "T3", "T5", ""},   {OP_MTC1, "V0", "T4", "", ""},
    {OP_CVT_S_W, "V0", "V0", "", ""},  {OP_MTC1, "V1", "T3", "", ""},
    {OP_CVT_S_W, "V1", "V1", "", ""},  {OP_LWC1, "G", "S", "", "sa"},
    {OP_LWC1, "P0", "A", "", "c0"},    {OP_MUL_S, "P0", "P0", "G", ""},
    {OP_MUL_S, "P0", "P0", "V0", ""},  {OP_ADD_S, "Q0", "Q0", "P0", ""},
    {OP_LWC1, "P1", "A", "", "c1"},    {OP_MUL_S, "P1", "P1", "G", ""},
    {OP_MUL_S, "P1", "P1", "V1", ""},  {OP_ADD_S, "Q1", "Q1", "P1", ""},
    {OP_ADDIU, "A", "A", "", "stride"}, {OP_ADDIU, "X", "X", "", "xstep"},
    {OP_ADDIU, "S", "S", "", "sstep"}, {OP_ADDIU, "C", "C", "", "-1"},
    {OP_BNE, "", "C", "0", "head"},
};
const Pat kTriple[] = {
    {OP_MFLO, "T2", "", "", ""},       {OP_MFHI, "T3", "", "", ""},
    {OP_SLL, "T4", "T2", "", "19"},    {OP_SRA, "T4", "T4", "", "19"},
    {OP_SRL, "T5", "T2", "", "13"},    {OP_SLL, "T3", "T3", "", "19"},
    {OP_OR, "T3", "T3", "T5", ""},     {OP_SRL, "T5", "T4", "", "31"},
    {OP_ADDU, "T3", "T3", "T5", ""},   {OP_SLL, "T5", "T3", "", "19"},
    {OP_SRA, "T5", "T5", "", "19"},    {OP_SUBU, "T3", "T3", "T5", ""},
    {OP_SRA, "T3", "T3", "", "13"},    {OP_MTC1, "V0", "T4", "", ""},
    {OP_CVT_S_W, "V0", "V0", "", ""},  {OP_MTC1, "V1", "T5", "", ""},
    {OP_CVT_S_W, "V1", "V1", "", ""},  {OP_MTC1, "V2", "T3", "", ""},
    {OP_CVT_S_W, "V2", "V2", "", ""},  {OP_LWC1, "G", "S", "", "sa"},
    {OP_LWC1, "P0", "A", "", "c0"},    {OP_MUL_S, "P0", "P0", "G", ""},
    {OP_MUL_S, "P0", "P0", "V0", ""},  {OP_ADD_S, "Q0", "Q0", "P0", ""},
    {OP_LWC1, "P1", "A", "", "c1"},    {OP_MUL_S, "P1", "P1", "G", ""},
    {OP_MUL_S, "P1", "P1", "V1", ""},  {OP_ADD_S, "Q1", "Q1", "P1", ""},
    {OP_LWC1, "P2", "A", "", "c2"},    {OP_MUL_S, "P2", "P2", "G", ""},
    {OP_MUL_S, "P2", "P2", "V2", ""},  {OP_ADD_S, "Q2", "Q2", "P2", ""},
    {OP_ADDIU, "A", "A", "", "stride"}, {OP_ADDIU, "X", "X", "", "xstep"},
    {OP_ADDIU, "S", "S", "", "sstep"}, {OP_ADDIU, "C", "C", "", "-1"},
    {OP_BNE, "", "C", "0", "head"},
};

struct Binder {
  std::map<std::string, uint32_t> v;
  bool field(const char* pat, uint32_t val) {
    if (!*pat) return val == 0;
    if ((pat[0] >= '0' && pat[0] <= '9') || pat[0] == '-')
      return static_cast<uint32_t>(static_cast<int32_t>(strtol(pat, nullptr, 10))) == val;
    auto it = v.find(pat);
    if (it == v.end()) {
      v[pat] = val;
      return true;
    }
    return it->second == val;
  }
  uint32_t at(const std::string& k) const { return v.at(k); }
};
}  // namespace

// Checks whether the fused run at head starts a loop kernel; returns the value
// for DecodedInst::loop.
uint32_t CPU::matchLoop(uint32_t head, const DecodedInst& d) {
  if (d.op != OP_LW_LB_MADD || !d.x2 || d.run < 2) return 1;
  for (int K = 2; K <= 3; K++) {
    const Pat* pat = K == 2 ? kPair : kTriple;
    size_t E = K == 2 ? sizeof kPair / sizeof *kPair : sizeof kTriple / sizeof *kTriple;
    if (12u * d.run + 4u * E > MEM_PAGE_SIZE) continue;  // decodes may only depend on the next 4 KiB
    Binder b;
    b.v["A"] = d.s;
    b.v["X"] = d.s2;
    b.v["W"] = d.d;
    b.v["B"] = d.d2;
    b.v["head"] = head;
    uint32_t a = head + 12 * d.run;
    bool ok = true;
    for (size_t i = 0; i < E && ok; i++, a += 4) {
      DecodedInst x;
      decodeOne(a, x);
      const Pat& p = pat[i];
      ok = x.op == p.op && b.field(p.d, x.d) && b.field(p.s, x.s) && b.field(p.t, x.t) && b.field(p.imm, x.imm);
    }
    if (!ok) continue;
    // Integer registers: real (1..31) and all different. FP: accumulators, converted
    // sums and the scale all different, and the products different from those
    // (the products may share one register: each is used before the next is loaded).
    uint64_t seen = 0;
    for (const char* r : {"A", "X", "S", "C", "W", "B", "T2", "T3", "T4", "T5"}) {
      uint32_t v = b.at(r);
      if (v == 0 || v >= 32 || ((seen >> v) & 1)) ok = false;
      seen |= 1ull << (v & 63);
    }
    seen = 0;
    auto sym = [](const char* r, int m) { return std::string(r) + char('0' + m); };
    for (int m = 0; m < K; m++)
      for (const char* r : {"V", "Q"}) {
        uint32_t v = b.at(sym(r, m));
        if ((seen >> v) & 1) ok = false;
        seen |= 1ull << v;
      }
    if ((seen >> b.at("G")) & 1) ok = false;
    seen |= 1ull << b.at("G");
    for (int m = 0; m < K; m++)
      if ((seen >> b.at(sym("P", m))) & 1) ok = false;
    if (!ok) continue;
    LoopKernel k{};
    k.K = static_cast<uint8_t>(K);
    k.R = d.run;
    k.P = 3 * d.run + static_cast<uint32_t>(E);
    k.head = head;
    k.exitPc = a;
    k.A = d.s;
    k.X = d.s2;
    k.W = d.d;
    k.B = d.d2;
    k.S = static_cast<uint8_t>(b.at("S"));
    k.C = static_cast<uint8_t>(b.at("C"));
    k.T2 = static_cast<uint8_t>(b.at("T2"));
    k.T3 = static_cast<uint8_t>(b.at("T3"));
    k.T4 = static_cast<uint8_t>(b.at("T4"));
    k.T5 = static_cast<uint8_t>(b.at("T5"));
    for (int m = 0; m < K; m++) {
      k.V[m] = static_cast<uint8_t>(b.at(sym("V", m)));
      k.Pr[m] = static_cast<uint8_t>(b.at(sym("P", m)));
      k.Q[m] = static_cast<uint8_t>(b.at(sym("Q", m)));
      k.c[m] = b.at(sym("c", m));
    }
    k.G = static_cast<uint8_t>(b.at("G"));
    k.o1 = d.imm;
    k.o2 = d.imm2;
    k.sa = b.at("sa");
    k.stride = static_cast<int32_t>(b.at("stride"));
    k.xstep = static_cast<int32_t>(b.at("xstep"));
    k.sstep = static_cast<int32_t>(b.at("sstep"));
    if (k.stride <= 0 || k.xstep <= 0 || k.sstep <= 0) continue;
    loops_.push_back(k);
    return static_cast<uint32_t>(loops_.size() + 1);
  }
  return 1;
}

// Runs whole iterations of loop kernel k natively, starting at its head with n
// counting the head's first instruction. Returns false (nothing done) unless at
// least one iteration fits before the step limit and every address the
// iterations load from is ordinary memory, aligned as required; otherwise sets
// pc to the instruction after the last completed iteration (the head again, or
// the loop exit) and n to the instructions done.
bool CPU::execLoop(const LoopKernel& k, uint32_t& pc, uint64_t& n, uint64_t limit) {
  uint32_t I = r[k.C];
  if (I == 0) return false;  // bnez would loop 2^32 times
  uint64_t done = n - 1;
  if (limit < done + k.P) return false;
  uint64_t it = std::min<uint64_t>(I, (limit - done) / k.P);
  it = std::min<uint64_t>(it, 1u << 20);
  const uint32_t A0 = r[k.A], X0 = r[k.X], S0 = r[k.S];
  // [first, last] byte addresses of a strided access must lie in ordinary memory
  auto inRange = [&](uint32_t base, uint32_t off, int64_t step, uint32_t width, uint32_t align) {
    int64_t first = static_cast<int64_t>(base) + static_cast<int32_t>(off);
    int64_t last = first + step * static_cast<int64_t>(it - 1) + width - 1;
    bool ok = first >= layout::TEXT_BASE && last < static_cast<int64_t>(layout::MMIO_BASE) && first % align == 0 &&
              step % align == 0;
    if (ok) prepareStrided(mem, first, step, it, width);
    return ok;
  };
  if (!inRange(A0, k.o1, k.stride, 4 * k.R, 4) || !inRange(X0, k.o2, k.xstep, k.R, 1) ||
      !inRange(S0, k.sa, k.sstep, 4, 4))
    return false;
  for (int m = 0; m < k.K; m++)
    if (!inRange(A0, k.c[m], k.stride, 4, 4)) return false;

  float q[3];
  for (int m = 0; m < k.K; m++) q[m] = getS(k.Q[m]);
  float g = 0, p[3] = {0, 0, 0};
  int32_t vals[3] = {0, 0, 0};
  uint32_t t2 = 0, t3 = 0, t4 = 0, t5 = 0;
  uint64_t acc = 0;
  const MemBase base{mem};
  uint32_t A = A0, X = X0, S = S0;
  for (uint64_t i = 0; i < it; i++) {
    // the run: mult then madd, so HI:LO = the exact dot product
    acc = static_cast<uint64_t>(
        dotI32I8(base + static_cast<uint32_t>(A + k.o1), reinterpret_cast<const int8_t*>(base + static_cast<uint32_t>(X + k.o2)), k.R));
    uint32_t lo32 = static_cast<uint32_t>(acc), hi32 = static_cast<uint32_t>(acc >> 32);
    t2 = lo32;
    if (k.K == 2) {
      t4 = static_cast<uint32_t>(static_cast<int32_t>(lo32 << 8) >> 8);
      t5 = lo32 >> 24;
      t3 = (hi32 << 8) | t5;
      t5 = t4 >> 31;
      t3 += t5;
      vals[0] = static_cast<int32_t>(t4);
      vals[1] = static_cast<int32_t>(t3);
    } else {
      t4 = static_cast<uint32_t>(static_cast<int32_t>(lo32 << 19) >> 19);
      t5 = lo32 >> 13;
      t3 = (hi32 << 19) | t5;
      t5 = t4 >> 31;
      t3 += t5;
      t5 = static_cast<uint32_t>(static_cast<int32_t>(t3 << 19) >> 19);
      t3 -= t5;
      t3 = static_cast<uint32_t>(static_cast<int32_t>(t3) >> 13);
      vals[0] = static_cast<int32_t>(t4);
      vals[1] = static_cast<int32_t>(t5);
      vals[2] = static_cast<int32_t>(t3);
    }
    memcpy(&g, base + static_cast<uint32_t>(S + k.sa), 4);
    for (int m = 0; m < k.K; m++) {
      float pm;
      memcpy(&pm, base + static_cast<uint32_t>(A + k.c[m]), 4);
      pm = pm * g;
      pm = pm * static_cast<float>(vals[m]);
      q[m] = q[m] + pm;
      p[m] = pm;
    }
    if (i + 1 < it) {
      A += static_cast<uint32_t>(k.stride);
      X += static_cast<uint32_t>(k.xstep);
      S += static_cast<uint32_t>(k.sstep);
    }
  }
  // registers as the last iteration leaves them (A, X, S still at its start here)
  r[k.W] = mem.r32(A + k.o1 + 4 * (k.R - 1));
  r[k.B] = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(mem.r8(X + k.o2 + k.R - 1))));
  hi = static_cast<uint32_t>(acc >> 32);
  lo = static_cast<uint32_t>(acc);
  r[k.T2] = t2;
  r[k.T3] = t3;
  r[k.T4] = t4;
  r[k.T5] = t5;
  for (int m = 0; m < k.K; m++) setS(k.V[m], static_cast<float>(vals[m]));
  setS(k.G, g);
  for (int m = 0; m < k.K; m++) setS(k.Pr[m], p[m]);
  for (int m = 0; m < k.K; m++) setS(k.Q[m], q[m]);
  r[k.A] = A + static_cast<uint32_t>(k.stride);
  r[k.X] = X + static_cast<uint32_t>(k.xstep);
  r[k.S] = S + static_cast<uint32_t>(k.sstep);
  r[k.C] = I - static_cast<uint32_t>(it);
  n = done + it * k.P;
  pc = it == I ? k.exitPc : k.head;
  return true;
}

// ---------------------------------------------------------------- whole matrix-vector products
//
// The pass loop around a kernel (llm/*/engine.asm matmul_packed, matmul_head4):
//   head: mtc1 $zero,Q0 .. Q(K-1); move X,Xs; move S,Ss; move C,Cs   (moves in any order)
//         <loop kernel with accumulators Q0..Q(K-1)>
//         swc1 Q0,0(O) .. swc1 Q(K-1),4(K-1)(O); addiu O,O,4K; addiu N,N,-1; bnez N,head
// Every pass reads the same activations and the next stretch of weights and
// writes only its own K outputs, so all passes but the last can run natively
// and in parallel; the last one is left to the interpreter, which then leaves
// every register exactly as the sequential program would.

namespace {
// One pass of kernel k: the same operations as CPU::execLoop, from zeroed accumulators.
void kernelPass(const LoopKernel& k, const MemBase& base, uint32_t A, uint32_t X, uint32_t S, uint32_t groups,
                float* out) {
  float q[3] = {0, 0, 0};
  int32_t vals[3];
  for (uint32_t i = 0; i < groups; i++) {
    uint64_t acc = static_cast<uint64_t>(dotI32I8(base + static_cast<uint32_t>(A + k.o1),
                                                  reinterpret_cast<const int8_t*>(base + static_cast<uint32_t>(X + k.o2)), k.R));
    uint32_t lo32 = static_cast<uint32_t>(acc), hi32 = static_cast<uint32_t>(acc >> 32);
    if (k.K == 2) {
      uint32_t t4 = static_cast<uint32_t>(static_cast<int32_t>(lo32 << 8) >> 8);
      uint32_t t3 = ((hi32 << 8) | (lo32 >> 24)) + (t4 >> 31);
      vals[0] = static_cast<int32_t>(t4);
      vals[1] = static_cast<int32_t>(t3);
    } else {
      uint32_t t4 = static_cast<uint32_t>(static_cast<int32_t>(lo32 << 19) >> 19);
      uint32_t t3 = ((hi32 << 19) | (lo32 >> 13)) + (t4 >> 31);
      uint32_t t5 = static_cast<uint32_t>(static_cast<int32_t>(t3 << 19) >> 19);
      t3 -= t5;
      t3 = static_cast<uint32_t>(static_cast<int32_t>(t3) >> 13);
      vals[0] = static_cast<int32_t>(t4);
      vals[1] = static_cast<int32_t>(t5);
      vals[2] = static_cast<int32_t>(t3);
    }
    float g;
    memcpy(&g, base + static_cast<uint32_t>(S + k.sa), 4);
    for (int m = 0; m < k.K; m++) {
      float pm;
      memcpy(&pm, base + static_cast<uint32_t>(A + k.c[m]), 4);
      pm = pm * g;
      pm = pm * static_cast<float>(vals[m]);
      q[m] = q[m] + pm;
    }
    A += static_cast<uint32_t>(k.stride);
    X += static_cast<uint32_t>(k.xstep);
    S += static_cast<uint32_t>(k.sstep);
  }
  for (int m = 0; m < k.K; m++) out[m] = q[m];
}
}  // namespace

uint32_t CPU::matchMatVec(uint32_t head) {
  DecodedInst x;
  uint8_t Q[3];
  int K = 0;
  for (; K < 3; K++) {
    decodeOne(head + 4 * K, x);
    if (x.op != OP_MTC1 || x.s != 0) break;
    Q[K] = x.d;
  }
  if (K < 2) return 1;
  MatVecLoop m{};
  m.head = head;
  uint8_t dst[3], src[3];
  for (int i = 0; i < 3; i++) {
    decodeOne(head + 4 * (K + i), x);
    if ((x.op != OP_ADDU && x.op != OP_OR) || x.d >= 32 || (x.s != 0 && x.t != 0)) return 1;
    dst[i] = x.d;
    src[i] = x.s == 0 ? x.t : x.s;
  }
  uint32_t kh = head + 4 * (K + 3);
  DecodedInst kd;
  decode(kh, kd);
  if (kd.op != OP_LW_LB_MADD) return 1;
  uint32_t ki = matchLoop(kh, kd);
  if (ki < 2) return 1;
  const LoopKernel& k = loops_[ki - 2];
  if (k.K != K) return 1;
  for (int i = 0; i < K; i++)
    if (k.Q[i] != Q[i]) return 1;
  for (int i = 0; i < 3; i++) {
    if (dst[i] == k.X) { m.X = dst[i]; m.Xs = src[i]; }
    else if (dst[i] == k.S) { m.S = dst[i]; m.Ss = src[i]; }
    else if (dst[i] == k.C) { m.C = dst[i]; m.Cs = src[i]; }
    else return 1;
  }
  if (!m.X || !m.S || !m.C) return 1;
  uint32_t a = k.exitPc;
  decodeOne(a, x);
  if (x.op != OP_SWC1) return 1;
  m.O = x.s;
  for (int i = 0; i < K; i++, a += 4) {
    decodeOne(a, x);
    if (x.op != OP_SWC1 || x.s != m.O || x.t != Q[i] || x.imm != 4u * i) return 1;
  }
  decodeOne(a, x);
  if (x.op != OP_ADDIU || x.d != m.O || x.s != m.O || x.imm != 4u * K) return 1;
  decodeOne(a + 4, x);
  m.N = x.s;
  if (x.op != OP_ADDIU || x.d != m.N || x.imm != 0xffffffffu) return 1;
  decodeOne(a + 8, x);
  if (x.op != OP_BNE || x.s != m.N || x.t != 0 || x.imm != head) return 1;
  // integer registers: all real and different (sources may repeat each other)
  uint64_t seen = 0;
  for (uint8_t r : {k.A, k.X, k.S, k.C, k.W, k.B, k.T2, k.T3, k.T4, k.T5, m.O, m.N}) {
    if (r == 0 || r >= 32 || ((seen >> r) & 1)) return 1;
    seen |= 1ull << r;
  }
  for (uint8_t r : {m.Xs, m.Ss, m.Cs})
    if (r >= 32 || ((seen >> r) & 1)) return 1;
  m.kernel = ki - 2;
  m.pro = static_cast<uint32_t>(K + 3);
  m.epi = static_cast<uint32_t>(K + 3);
  mvloops_.push_back(m);
  return static_cast<uint32_t>(mvloops_.size() + 1);
}

bool CPU::execMatVec(const MatVecLoop& m, uint32_t& pc, uint64_t& n, uint64_t limit) {
  const LoopKernel& k = loops_[m.kernel];
  uint32_t N = r[m.N], groups = r[m.Cs];
  if (N < 2 || groups == 0 || groups > (1u << 20)) return false;
  // passes done natively: all but the last (left to the interpreter), as many as
  // fit before the step limit
  uint64_t perPass = m.pro + uint64_t{groups} * k.P + m.epi;
  uint64_t done = n - 1;
  if (limit < done) return false;
  uint32_t P = static_cast<uint32_t>(std::min<uint64_t>(N - 1, (limit - done) / perPass));
  if (P == 0) return false;
  const uint32_t A0 = r[k.A], X0 = r[m.Xs], S0 = r[m.Ss], O0 = r[m.O];
  // address ranges [first, last] of everything read and written
  auto span = [](uint32_t base, uint32_t off, int64_t step, uint64_t count, uint32_t width, int64_t& lo, int64_t& hi) {
    lo = int64_t{base} + static_cast<int32_t>(off);
    hi = lo + step * static_cast<int64_t>(count - 1) + width - 1;
  };
  uint64_t steps = uint64_t{P} * groups;  // kernel iterations over all native passes
  int64_t wlo, whi, xlo, xhi, slo, shi, t1, t2;
  span(A0, k.o1, k.stride, steps, 4 * k.R, wlo, whi);
  for (int i = 0; i < k.K; i++) {
    span(A0, k.c[i], k.stride, steps, 4, t1, t2);
    if ((k.c[i] & 3) || t1 < wlo) wlo = t1;
    whi = std::max(whi, t2);
    if (k.c[i] & 3) return false;
  }
  span(X0, k.o2, k.xstep, groups, k.R, xlo, xhi);
  span(S0, k.sa, k.sstep, groups, 4, slo, shi);
  int64_t olo = O0, ohi = int64_t{O0} + 4 * k.K * int64_t{P} - 1;
  auto inMem = [](int64_t lo, int64_t hi) { return lo >= layout::TEXT_BASE && hi < int64_t{layout::MMIO_BASE}; };
  auto apart = [](int64_t a0, int64_t a1, int64_t b0, int64_t b1) { return a1 < b0 || b1 < a0; };
  if (((A0 + k.o1) & 3) || ((S0 + k.sa) & 3) || (O0 & 3) || !inMem(wlo, whi) || !inMem(xlo, xhi) || !inMem(slo, shi) ||
      olo < layout::EXTERN_BASE || ohi >= int64_t{layout::KTEXT_BASE} || !apart(olo, ohi, wlo, whi) ||
      !apart(olo, ohi, xlo, xhi) || !apart(olo, ohi, slo, shi))
    return false;
  prepareStrided(mem, int64_t{A0} + static_cast<int32_t>(k.o1), k.stride, steps, 4 * k.R);
  for (int i = 0; i < k.K; i++) prepareStrided(mem, int64_t{A0} + static_cast<int32_t>(k.c[i]), k.stride, steps, 4);
  prepareStrided(mem, int64_t{X0} + static_cast<int32_t>(k.o2), k.xstep, groups, k.R);
  prepareStrided(mem, int64_t{S0} + static_cast<int32_t>(k.sa), k.sstep, groups, 4);
  prepareStrided(mem, olo, 1, static_cast<uint64_t>(ohi - olo + 1), 1);

  const MemBase base{mem};
  const uint32_t passBytes = groups * static_cast<uint32_t>(k.stride);
  auto pass = [&](uint32_t p) {
    float out[3];
    kernelPass(k, base, A0 + p * passBytes, X0, S0, groups, out);
    memcpy(base + O0 + 4 * k.K * p, out, 4 * k.K);
  };
  if (!pool_ && threads != 1) {
    int t = threads > 0 ? threads : static_cast<int>(std::min(8u, std::max(1u, std::thread::hardware_concurrency())));
    if (t > 1) pool_.reset(new ThreadPool(t - 1));
  }
  // passes 0 .. P-2: outputs only, in parallel
  const uint32_t Q = P - 1, chunk = 16;
  if (pool_ && Q >= 2 * chunk) {
    uint32_t chunks = (Q + chunk - 1) / chunk;
    std::function<void(uint32_t)> job = [&](uint32_t c) {
      uint32_t e = std::min(Q, (c + 1) * chunk);
      for (uint32_t p = c * chunk; p < e; p++) pass(p);
    };
    pool_->run(chunks, job);
  } else {
    for (uint32_t p = 0; p < Q; p++) pass(p);
  }
  // pass P-1 as its instructions would run it, so that every register is left as
  // the sequential program leaves it there (the interpreter may stop anywhere in
  // the last pass): mtc1 $zero, the moves, the kernel, the stores and increments
  r[k.A] = A0 + Q * passBytes;
  for (int i = 0; i < k.K; i++) f[k.Q[i]] = 0;
  r[m.X] = r[m.Xs];
  r[m.S] = r[m.Ss];
  r[m.C] = r[m.Cs];
  uint64_t kn = 1;
  uint32_t kpc = k.head;
  if (!execLoop(k, kpc, kn, UINT64_MAX) || kpc != k.exitPc || r[k.C] != 0)
    throw SimException{EXC_FATAL, 0, "internal error: matrix-vector pass"};
  for (int i = 0; i < k.K; i++) memcpy(base + O0 + 4 * k.K * Q + 4 * i, &f[k.Q[i]], 4);
  for (uint64_t pg = static_cast<uint64_t>(olo) >> PAGE_SHIFT; pg <= static_cast<uint64_t>(ohi) >> PAGE_SHIFT; pg++)
    mem.invalidate(static_cast<uint32_t>(pg << PAGE_SHIFT));
  r[m.O] = O0 + 4 * k.K * P;
  r[m.N] = N - P;
  n = done + P * perPass;
  pc = m.head;
  return true;
}

// ---------------------------------------------------------------- exp routine calls
//
// expf of llm/*/engine.asm, called with jal: clamp x to HI, return 0 below LO,
// else n = floor(x log2e + 1/2), r = x - n C1 - n C2, a degree-6 polynomial in r
// times 2^n. Matched at the call target; run natively as the same instructions.

namespace {
const Pat kExp[] = {
    {OP_C_LT_S, "cc", "HI", "X", ""},  {OP_MOVT_S, "X", "HI", "", "cc"}, {OP_C_LT_S, "cc", "X", "LO", ""},
    {OP_BC1F, "cc", "", "", "go"},     {OP_MTC1, "R", "0", "", ""},      {OP_JR, "", "31", "", ""},
    {OP_MUL_S, "T1", "X", "L2E", ""},  {OP_ADD_S, "T1", "T1", "HALF", ""}, {OP_FLOOR_W_S, "T1", "T1", "", ""},
    {OP_MFC1, "N", "T1", "", ""},      {OP_CVT_S_W, "T1", "T1", "", ""}, {OP_MUL_S, "T2", "T1", "C1", ""},
    {OP_SUB_S, "T2", "X", "T2", ""},   {OP_MUL_S, "T3", "T1", "C2", ""}, {OP_SUB_S, "T2", "T2", "T3", ""},
    {OP_MUL_S, "R", "P7", "T2", ""},   {OP_ADD_S, "R", "R", "P5", ""},   {OP_MUL_S, "R", "R", "T2", ""},
    {OP_ADD_S, "R", "R", "P4", ""},    {OP_MUL_S, "R", "R", "T2", ""},   {OP_ADD_S, "R", "R", "P3", ""},
    {OP_MUL_S, "R", "R", "T2", ""},    {OP_ADD_S, "R", "R", "HALF", ""}, {OP_MUL_S, "R", "R", "T2", ""},
    {OP_ADD_S, "R", "R", "ONE", ""},   {OP_MUL_S, "R", "R", "T2", ""},   {OP_ADD_S, "R", "R", "ONE", ""},
    {OP_ADDIU, "N", "N", "", "127"},   {OP_SLL, "N", "N", "", "23"},     {OP_MTC1, "T1", "N", "", ""},
    {OP_MUL_S, "R", "R", "T1", ""},    {OP_JR, "", "31", "", ""},
};
}  // namespace

uint32_t CPU::matchExpCall(uint32_t target) {
  if (selfModifyingCode) return 1;
  Binder b;
  b.v["go"] = target + 24;
  uint32_t a = target;
  for (const Pat& p : kExp) {
    DecodedInst x;
    decodeOne(a, x);
    a += 4;
    if (!(x.op == p.op && b.field(p.d, x.d) && b.field(p.s, x.s) && b.field(p.t, x.t) && b.field(p.imm, x.imm)))
      return 1;
  }
  uint32_t N = b.at("N");
  if (N == 0 || N >= 31) return 1;  // a real register that is not $ra
  ExpCall e;
  auto g = [&](const char* k) { return static_cast<uint8_t>(b.at(k)); };
  e.cc = g("cc"); e.X = g("X"); e.HI = g("HI"); e.LO = g("LO"); e.R = g("R"); e.T1 = g("T1");
  e.T2 = g("T2"); e.T3 = g("T3"); e.N = g("N"); e.L2E = g("L2E"); e.HALF = g("HALF"); e.C1 = g("C1");
  e.C2 = g("C2"); e.P7 = g("P7"); e.P5 = g("P5"); e.P4 = g("P4"); e.P3 = g("P3"); e.ONE = g("ONE");
  expcalls_.push_back(e);
  return static_cast<uint32_t>(expcalls_.size() + 1);
}

// The jal at pc (already counted in n) and the whole routine, then back at link.
bool CPU::execExpCall(const ExpCall& e, uint32_t link, uint32_t& pc, uint64_t& n, uint64_t limit) {
  if (limit < n || limit - n < 30) return false;
  auto cmp = [&](bool c) {
    if (c) fcc |= 1u << e.cc;
    else fcc &= ~(1u << e.cc);
  };
  r[31] = link;
  cmp(getS(e.HI) < getS(e.X));
  if ((fcc >> e.cc) & 1) f[e.X] = f[e.HI];
  cmp(getS(e.X) < getS(e.LO));
  if ((fcc >> e.cc) & 1) {
    f[e.R] = 0;
    n += 6;
  } else {
    setS(e.T1, getS(e.X) * getS(e.L2E));
    setS(e.T1, getS(e.T1) + getS(e.HALF));
    f[e.T1] = toWord(getS(e.T1), 3);
    r[e.N] = f[e.T1];
    setS(e.T1, static_cast<float>(static_cast<int32_t>(f[e.T1])));
    setS(e.T2, getS(e.T1) * getS(e.C1));
    setS(e.T2, getS(e.X) - getS(e.T2));
    setS(e.T3, getS(e.T1) * getS(e.C2));
    setS(e.T2, getS(e.T2) - getS(e.T3));
    setS(e.R, getS(e.P7) * getS(e.T2));
    setS(e.R, getS(e.R) + getS(e.P5));
    setS(e.R, getS(e.R) * getS(e.T2));
    setS(e.R, getS(e.R) + getS(e.P4));
    setS(e.R, getS(e.R) * getS(e.T2));
    setS(e.R, getS(e.R) + getS(e.P3));
    setS(e.R, getS(e.R) * getS(e.T2));
    setS(e.R, getS(e.R) + getS(e.HALF));
    setS(e.R, getS(e.R) * getS(e.T2));
    setS(e.R, getS(e.R) + getS(e.ONE));
    setS(e.R, getS(e.R) * getS(e.T2));
    setS(e.R, getS(e.R) + getS(e.ONE));
    r[e.N] = r[e.N] + 127;
    r[e.N] = r[e.N] << 23;
    f[e.T1] = r[e.N];
    setS(e.R, getS(e.R) * getS(e.T1));
    n += 30;
  }
  pc = link;
  return true;
}

// ---------------------------------------------------------------- float loop kernels
//
// The float vector loops of the LLM programs, one element per iteration:
//   axpy   lwc1 P,ox(X); mul.s P,A,P; lwc1 Q,oy(Y); add.s Q,Q,P; swc1 Q,oy(Y);
//          addiu X,X,4; addiu Y,Y,4; addiu C,C,-1; bnez C,head
//   scal   lwc1 P,ox(X); mul.s P,P,A; swc1 P,ox(X); addiu X,X,4; addiu C,C,-1; bnez
//   dot    lwc1 P,ox(X); lwc1 Q,oy(Y); mul.s P,P,Q; add.s S,S,P; addiu X; addiu Y;
//          addiu C,C,-1; bnez
//   sumsq  lwc1 P,ox(X); mul.s P,P,P; add.s S,S,P; addiu X,X,4; addiu C,C,-1; bnez
// (mul.s and add.s operands in either order, the two pointer increments in
// either order). Matched at the lwc1 that heads the loop.

uint32_t CPU::matchFloatLoop(uint32_t head) {
  DecodedInst i[11];
  for (int k = 0; k < 11; k++) decodeOne(head + 4 * k, i[k]);
  if (i[0].op != OP_LWC1) return 1;
  FloatLoop f{};
  f.head = head;
  f.P = i[0].d;
  f.X = i[0].s;
  f.ox = i[0].imm;
  auto isInc = [](const DecodedInst& x, uint8_t r, uint32_t v) {
    return x.op == OP_ADDIU && x.d == r && x.s == r && x.imm == v;
  };
  // the two pointer increments (either order), the counter, bnez back to head
  auto tail2 = [&](int at) {
    bool a = isInc(i[at], f.X, 4) && isInc(i[at + 1], f.Y, 4);
    bool b = isInc(i[at], f.Y, 4) && isInc(i[at + 1], f.X, 4);
    if (!a && !b) return false;
    f.C = i[at + 2].s;
    return isInc(i[at + 2], f.C, 0xffffffffu) && i[at + 3].op == OP_BNE && i[at + 3].s == f.C &&
           i[at + 3].t == 0 && i[at + 3].imm == head;
  };
  // three pointer increments by 4 (any order), the counter, bnez back to head
  auto tail3 = [&](int at) {
    uint8_t want[3] = {f.X, f.Y, f.Z};
    bool used[3] = {false, false, false};
    for (int q = 0; q < 3; q++) {
      const DecodedInst& x = i[at + q];
      bool hit = false;
      for (int w = 0; w < 3 && !hit; w++)
        if (!used[w] && isInc(x, want[w], 4)) used[w] = hit = true;
      if (!hit) return false;
    }
    f.C = i[at + 3].s;
    return isInc(i[at + 3], f.C, 0xffffffffu) && i[at + 4].op == OP_BNE && i[at + 4].s == f.C &&
           i[at + 4].t == 0 && i[at + 4].imm == head;
  };
  auto tail1 = [&](int at) {
    f.C = i[at + 1].s;
    return isInc(i[at], f.X, 4) && isInc(i[at + 1], f.C, 0xffffffffu) && i[at + 2].op == OP_BNE &&
           i[at + 2].s == f.C && i[at + 2].t == 0 && i[at + 2].imm == head;
  };
  // mul.s d, {u, v}: returns the other operand of u, or 255
  auto other = [](const DecodedInst& x, uint8_t u, bool& swapped) -> uint8_t {
    if (x.s == u) { swapped = false; return x.t; }
    if (x.t == u) { swapped = true; return x.s; }
    return 255;
  };
  bool ok = false;
  const DecodedInst& m1 = i[1];
  if (m1.op == OP_MUL_S && m1.d == f.P && m1.s == f.P && m1.t == f.P && i[2].op == OP_ADD_S) {
    // sumsq
    f.kind = FloatLoop::SUMSQ;
    f.S = i[2].d;
    f.swapAdd = i[2].s != f.S;
    ok = f.S != f.P && ((i[2].s == f.S && i[2].t == f.P) || (i[2].s == f.P && i[2].t == f.S)) && tail1(3);
    f.len = 6;
  } else if (m1.op == OP_MUL_S && m1.d == f.P && i[2].op == OP_LWC1 && i[3].op == OP_ADD_S) {
    // axpy: mul.s P, A, P (A first is the swapped order relative to P * A)
    f.kind = FloatLoop::AXPY;
    bool sw;
    f.A = other(m1, f.P, sw);
    f.swapMul = sw;  // true: mul.s P, A, P, computed as A * P
    f.Q = i[2].d;
    f.Y = i[2].s;
    f.oy = i[2].imm;
    const DecodedInst& a = i[3];
    f.swapAdd = a.s != f.Q;
    ok = f.A != 255 && f.A != f.P && f.Q != f.P && f.Q != f.A && a.op == OP_ADD_S && a.d == f.Q &&
         ((a.s == f.Q && a.t == f.P) || (a.s == f.P && a.t == f.Q)) && i[4].op == OP_SWC1 && i[4].s == f.Y &&
         i[4].t == f.Q && i[4].imm == f.oy && tail2(5);
    f.len = 9;
  } else if (m1.op == OP_MUL_S && m1.d == f.P && i[2].op == OP_SWC1) {
    f.kind = FloatLoop::SCAL;
    bool sw;
    f.A = other(m1, f.P, sw);
    f.swapMul = sw;  // false: mul.s P, P, A
    ok = f.A != 255 && f.A != f.P && i[2].s == f.X && i[2].t == f.P && i[2].imm == f.ox && tail1(3);
    f.len = 6;
  } else if (m1.op == OP_LWC1 && i[2].op == OP_MUL_S && i[3].op == OP_ADD_S) {
    f.kind = FloatLoop::DOT;
    f.Q = m1.d;
    f.Y = m1.s;
    f.oy = m1.imm;
    const DecodedInst& m = i[2];
    const DecodedInst& a = i[3];
    f.S = a.d;
    f.swapMul = m.s != f.P;
    f.swapAdd = a.s != f.S;
    ok = f.P != f.Q && f.S != f.P && f.S != f.Q && m.d == f.P &&
         ((m.s == f.P && m.t == f.Q) || (m.s == f.Q && m.t == f.P)) &&
         ((a.s == f.S && a.t == f.P) || (a.s == f.P && a.t == f.S)) && tail2(4);
    f.len = 8;
  } else if (m1.op == OP_C_LT_S && m1.t == f.P && m1.s != f.P && i[2].op == OP_BC1T && i[2].d == m1.d) {
    // findgt: c.lt.s cc,T,P; bc1t out; addiu X,X,4; addiu C,C,-1; bnez C
    f.kind = FloatLoop::FINDGT;
    f.A = m1.s;
    f.cc = m1.d;
    f.out = i[2].imm;
    ok = tail1(3);
    f.len = 6;
  } else if (m1.op == OP_SWC1 && m1.t == f.P) {
    // fcopy: swc1 P,oy(Y); addiu X,X,4; addiu Y,Y,4; addiu C,C,-1; bnez C
    f.kind = FloatLoop::FCOPY;
    f.Y = m1.s;
    f.oy = m1.imm;
    ok = tail2(2);
    f.len = 6;
  } else if (m1.op == OP_LWC1 && i[2].op == OP_MUL_S && (i[3].op == OP_SWC1 || i[3].op == OP_LWC1)) {
    // vmul: lwc1 Q,oy(Y); mul.s P,P,Q; swc1 P,oz(Z); 3 increments; addiu C; bnez
    // vma:  lwc1 Q,oy(Y); mul.s P,P,Q; lwc1 R,oz(Z); add.s R,R,P; swc1 R,oz(Z); ...
    f.Q = m1.d;
    f.Y = m1.s;
    f.oy = m1.imm;
    const DecodedInst& m = i[2];
    f.swapMul = m.s != f.P;
    bool mulOk = f.P != f.Q && m.d == f.P && ((m.s == f.P && m.t == f.Q) || (m.s == f.Q && m.t == f.P));
    int at;
    if (i[3].op == OP_SWC1) {
      f.kind = FloatLoop::VMUL;
      f.Z = i[3].s;
      f.oz = i[3].imm;
      ok = mulOk && i[3].t == f.P;
      at = 4;
    } else {
      f.kind = FloatLoop::VMA;
      f.R = i[3].d;
      f.Z = i[3].s;
      f.oz = i[3].imm;
      const DecodedInst& a = i[4];
      f.swapAdd = a.s != f.R;
      ok = mulOk && f.R != f.P && f.R != f.Q && a.op == OP_ADD_S && a.d == f.R &&
           ((a.s == f.R && a.t == f.P) || (a.s == f.P && a.t == f.R)) && i[5].op == OP_SWC1 && i[5].s == f.Z &&
           i[5].t == f.R && i[5].imm == f.oz;
      at = 6;
    }
    ok = ok && tail3(at);
    f.len = static_cast<uint32_t>(at + 5);
  } else if (m1.op == OP_MUL_S && m1.d == f.P && i[2].op == OP_LWC1 && i[3].op == OP_MUL_S && i[4].op == OP_SWC1) {
    // scmul: mul.s P,A,P; lwc1 Q,oy(Y); mul.s P,Q,P; swc1 P,oz(Z); 3 increments; addiu C; bnez
    f.kind = FloatLoop::SCMUL;
    bool sw;
    f.A = other(m1, f.P, sw);
    f.swapMul = sw;  // true: A * P
    f.Q = i[2].d;
    f.Y = i[2].s;
    f.oy = i[2].imm;
    const DecodedInst& m = i[3];
    f.swapAdd = m.s == f.Q;  // (second product) true: Q * P
    f.Z = i[4].s;
    f.oz = i[4].imm;
    ok = f.A != 255 && f.A != f.P && f.Q != f.P && f.Q != f.A && m.d == f.P &&
         ((m.s == f.P && m.t == f.Q) || (m.s == f.Q && m.t == f.P)) && i[4].t == f.P && tail3(5);
    f.len = 10;
  } else if (m1.op == OP_ABS_S && m1.d == f.P && m1.s == f.P) {
    // amax: abs.s P,P; c.lt.s cc,S,P; movt.s S,P,cc
    f.kind = FloatLoop::AMAX;
    f.S = i[2].s;
    f.cc = i[2].d;
    ok = i[2].op == OP_C_LT_S && i[2].t == f.P && f.S != f.P && i[3].op == OP_MOVT_S && i[3].d == f.S &&
         i[3].s == f.P && i[3].imm == f.cc && tail1(4);
    f.len = 7;
  } else if (m1.op == OP_MUL_S && m1.d == f.P && i[2].op == OP_ADD_S && i[3].op == OP_FLOOR_W_S) {
    // quantize: mul.s P,P,A; add.s P,P,H; floor.w.s P,P; mfc1 T,P; sb T,oy(Y);
    // addiu X,X,4; addiu Y,Y,1 (either order); addiu C,C,-1; bnez C
    f.kind = FloatLoop::QUANT;
    bool sw;
    f.A = other(m1, f.P, sw);
    f.swapMul = sw;
    f.Q = other(i[2], f.P, sw);  // the added constant
    f.swapAdd = sw;
    f.T = i[4].d;
    f.Y = i[5].s;
    f.oy = i[5].imm;
    bool inc = (isInc(i[6], f.X, 4) && isInc(i[7], f.Y, 1)) || (isInc(i[6], f.Y, 1) && isInc(i[7], f.X, 4));
    f.C = i[8].s;
    ok = f.A != 255 && f.A != f.P && f.Q != 255 && f.Q != f.P && i[2].d == f.P && i[3].d == f.P &&
         i[3].s == f.P && i[4].op == OP_MFC1 && i[4].s == f.P && f.T != 0 && f.T < 32 && i[5].op == OP_SB &&
         i[5].t == f.T && inc && isInc(i[8], f.C, 0xffffffffu) && i[9].op == OP_BNE && i[9].s == f.C &&
         i[9].t == 0 && i[9].imm == head && f.T != f.X && f.T != f.Y && f.T != f.C;
    f.len = 10;
  }
  if (!ok) return 1;
  bool three = f.kind == FloatLoop::VMUL || f.kind == FloatLoop::VMA || f.kind == FloatLoop::SCMUL;
  bool two = three || f.kind == FloatLoop::AXPY || f.kind == FloatLoop::DOT || f.kind == FloatLoop::QUANT ||
             f.kind == FloatLoop::FCOPY;
  if (f.X == 0 || f.C == 0 || f.C >= 32 || f.X == f.C || (two && (f.Y == 0 || f.Y == f.X || f.Y == f.C)) ||
      (three && (f.Z == 0 || f.Z == f.X || f.Z == f.Y || f.Z == f.C)))
    return 1;
  f.exitPc = head + 4 * f.len;
  floops_.push_back(f);
  return static_cast<uint32_t>(floops_.size() + 1);
}

namespace {
inline float ldf(const uint8_t* p) {
  float v;
  memcpy(&v, p, 4);
  return v;
}
inline void stf(uint8_t* p, float v) { memcpy(p, &v, 4); }
// y[j] = y[j] + a * x[j] in the instructions' operand order; x and y may not overlap
// here, so the compiler is free to vectorize (each element is still the same two
// separately rounded operations).
template <bool SM, bool SA>
void axpyNoAlias(const uint8_t* __restrict x, uint8_t* __restrict y, uint32_t n, float a) {
  for (uint32_t j = 0; j < n; j++) {
    float xv = ldf(x + 4 * j);
    float p = SM ? a * xv : xv * a;
    float yv = ldf(y + 4 * j);
    stf(y + 4 * j, SA ? p + yv : yv + p);
  }
}
template <bool SM>
void scalLoop(uint8_t* __restrict x, uint32_t n, float a) {
  for (uint32_t j = 0; j < n; j++) {
    float xv = ldf(x + 4 * j);
    stf(x + 4 * j, SM ? a * xv : xv * a);
  }
}
}  // namespace

bool CPU::execFloatLoop(const FloatLoop& k, uint32_t& pc, uint64_t& n, uint64_t limit) {
  uint32_t I = r[k.C];
  if (I == 0) return false;  // bnez would loop 2^32 times
  uint64_t done = n - 1;
  if (limit < done + k.len) return false;
  uint64_t it = std::min<uint64_t>(I, (limit - done) / k.len);
  it = std::min<uint64_t>(it, 1u << 24);
  const uint32_t X0 = r[k.X] + k.ox, Y0 = r[k.Y] + k.oy;
  const uint64_t bytes = 4 * it;
  // loads from ordinary memory; stores to the data segment, heap or stack only
  auto loadOk = [&](uint32_t a) {
    return !(a & 3) && a >= layout::TEXT_BASE && uint64_t{a} + bytes <= layout::MMIO_BASE;
  };
  auto storeOk = [&](uint32_t a) {
    return !(a & 3) && a >= layout::EXTERN_BASE && uint64_t{a} + bytes <= layout::KTEXT_BASE;
  };
  bool three = k.kind == FloatLoop::VMUL || k.kind == FloatLoop::VMA || k.kind == FloatLoop::SCMUL;
  bool two = three || k.kind == FloatLoop::AXPY || k.kind == FloatLoop::DOT || k.kind == FloatLoop::FCOPY;
  const uint32_t Z0 = r[k.Z] + k.oz;
  if (!loadOk(X0) || (two && k.kind != FloatLoop::FCOPY && !loadOk(Y0))) return false;
  if (three && !storeOk(Z0)) return false;
  if (k.kind == FloatLoop::FCOPY && !storeOk(Y0)) return false;
  // a written range must not overlap what other iterations read, unless it is the same range
  auto apart = [&](uint32_t a, uint32_t b) { return a == b || uint64_t{a} + bytes <= b || uint64_t{b} + bytes <= a; };
  if (three && (!apart(Z0, X0) || !apart(Z0, Y0))) return false;
  if (k.kind == FloatLoop::FCOPY && !apart(Y0, X0)) return false;
  if (k.kind == FloatLoop::QUANT && !(uint64_t{Y0} + it <= X0 || uint64_t{X0} + bytes <= Y0)) return false;
  if (k.kind == FloatLoop::AXPY && !storeOk(Y0)) return false;
  if (k.kind == FloatLoop::SCAL && !storeOk(X0)) return false;
  if (k.kind == FloatLoop::QUANT &&
      !(Y0 >= layout::EXTERN_BASE && uint64_t{Y0} + it <= layout::KTEXT_BASE))
    return false;

  mem.prepare(X0, bytes);
  if (two) mem.prepare(Y0, bytes);
  if (k.kind == FloatLoop::QUANT) mem.prepare(Y0, it);
  if (three) mem.prepare(Z0, bytes);

  const MemBase base{mem};
  const uint32_t last = static_cast<uint32_t>(it - 1);
  switch (k.kind) {
    case FloatLoop::AXPY: {
      const float a = getS(k.A);
      uint8_t* x = base + X0;
      uint8_t* y = base + Y0;
      float p = 0, q = 0;
      bool disjoint = uint64_t{X0} + bytes <= Y0 || uint64_t{Y0} + bytes <= X0;
      if (disjoint) {
        if (k.swapMul) {
          if (k.swapAdd) axpyNoAlias<true, true>(x, y, static_cast<uint32_t>(it), a);
          else axpyNoAlias<true, false>(x, y, static_cast<uint32_t>(it), a);
        } else {
          if (k.swapAdd) axpyNoAlias<false, true>(x, y, static_cast<uint32_t>(it), a);
          else axpyNoAlias<false, false>(x, y, static_cast<uint32_t>(it), a);
        }
        float xv = ldf(x + 4 * last);
        p = k.swapMul ? a * xv : xv * a;
        q = ldf(y + 4 * last);
      } else {
        for (uint32_t j = 0; j <= last; j++) {
          float xv = ldf(x + 4 * j);
          p = k.swapMul ? a * xv : xv * a;
          float yv = ldf(y + 4 * j);
          q = k.swapAdd ? p + yv : yv + p;
          stf(y + 4 * j, q);
        }
      }
      setS(k.P, p);
      setS(k.Q, q);
      for (uint64_t pg = Y0 >> PAGE_SHIFT; pg <= (Y0 + bytes - 1) >> PAGE_SHIFT; pg++)
        mem.invalidate(static_cast<uint32_t>(pg << PAGE_SHIFT));
      r[k.X] += static_cast<uint32_t>(bytes);
      r[k.Y] += static_cast<uint32_t>(bytes);
      break;
    }
    case FloatLoop::SCAL: {
      const float a = getS(k.A);
      uint8_t* x = base + X0;
      if (k.swapMul) scalLoop<true>(x, static_cast<uint32_t>(it), a);
      else scalLoop<false>(x, static_cast<uint32_t>(it), a);
      setS(k.P, ldf(x + 4 * last));
      for (uint64_t pg = X0 >> PAGE_SHIFT; pg <= (X0 + bytes - 1) >> PAGE_SHIFT; pg++)
        mem.invalidate(static_cast<uint32_t>(pg << PAGE_SHIFT));
      r[k.X] += static_cast<uint32_t>(bytes);
      break;
    }
    case FloatLoop::DOT: {
      const uint8_t* x = base + X0;
      const uint8_t* y = base + Y0;
      float s = getS(k.S), p = 0, yv = 0;
      for (uint32_t j = 0; j <= last; j++) {
        float xv = ldf(x + 4 * j);
        yv = ldf(y + 4 * j);
        p = k.swapMul ? yv * xv : xv * yv;
        s = k.swapAdd ? p + s : s + p;
      }
      setS(k.P, p);
      setS(k.Q, yv);
      setS(k.S, s);
      r[k.X] += static_cast<uint32_t>(bytes);
      r[k.Y] += static_cast<uint32_t>(bytes);
      break;
    }
    case FloatLoop::SUMSQ: {
      const uint8_t* x = base + X0;
      float s = getS(k.S), p = 0;
      for (uint32_t j = 0; j <= last; j++) {
        float xv = ldf(x + 4 * j);
        p = xv * xv;
        s = k.swapAdd ? p + s : s + p;
      }
      setS(k.P, p);
      setS(k.S, s);
      r[k.X] += static_cast<uint32_t>(bytes);
      break;
    }
    case FloatLoop::FINDGT: {
      const uint8_t* x = base + X0;
      const float t = getS(k.A);
      uint32_t j = 0;
      float p = 0;
      bool found = false;
      for (; j <= last; j++) {
        p = ldf(x + 4 * j);
        if (t < p) {
          found = true;
          break;
        }
      }
      setS(k.P, p);
      if (found) {
        fcc |= 1u << k.cc;
        r[k.X] += 4 * j;
        r[k.C] = I - j;
        n = done + uint64_t{j} * k.len + 3;
        pc = k.out;
        return true;
      }
      fcc &= ~(1u << k.cc);
      r[k.X] += static_cast<uint32_t>(bytes);
      break;
    }
    case FloatLoop::FCOPY: {
      memmove(base + Y0, base + X0, bytes);
      memcpy(&f[k.P], base + Y0 + 4 * last, 4);
      for (uint64_t pg = Y0 >> PAGE_SHIFT; pg <= (Y0 + bytes - 1) >> PAGE_SHIFT; pg++)
        mem.invalidate(static_cast<uint32_t>(pg << PAGE_SHIFT));
      r[k.X] += static_cast<uint32_t>(bytes);
      r[k.Y] += static_cast<uint32_t>(bytes);
      break;
    }
    case FloatLoop::VMUL:
    case FloatLoop::VMA:
    case FloatLoop::SCMUL: {
      const uint8_t* x = base + X0;
      const uint8_t* y = base + Y0;
      uint8_t* z = base + Z0;
      const float a = k.kind == FloatLoop::SCMUL ? getS(k.A) : 0.0f;
      float p = 0, q = 0, acc = 0;
      for (uint32_t j = 0; j <= last; j++) {
        float xv = ldf(x + 4 * j);
        if (k.kind == FloatLoop::SCMUL) {
          p = k.swapMul ? a * xv : xv * a;
          q = ldf(y + 4 * j);
          p = k.swapAdd ? q * p : p * q;
          stf(z + 4 * j, p);
        } else {
          q = ldf(y + 4 * j);
          p = k.swapMul ? q * xv : xv * q;
          if (k.kind == FloatLoop::VMUL) {
            stf(z + 4 * j, p);
          } else {
            float zv = ldf(z + 4 * j);
            acc = k.swapAdd ? p + zv : zv + p;
            stf(z + 4 * j, acc);
          }
        }
      }
      setS(k.P, p);
      setS(k.Q, q);
      if (k.kind == FloatLoop::VMA) setS(k.R, acc);
      for (uint64_t pg = Z0 >> PAGE_SHIFT; pg <= (Z0 + bytes - 1) >> PAGE_SHIFT; pg++)
        mem.invalidate(static_cast<uint32_t>(pg << PAGE_SHIFT));
      r[k.X] += static_cast<uint32_t>(bytes);
      r[k.Y] += static_cast<uint32_t>(bytes);
      r[k.Z] += static_cast<uint32_t>(bytes);
      break;
    }
    case FloatLoop::AMAX: {
      const uint8_t* x = base + X0;
      uint32_t m = f[k.S], p = 0;
      bool c = false;
      for (uint32_t j = 0; j <= last; j++) {
        uint32_t w;
        memcpy(&w, x + 4 * j, 4);
        p = w & 0x7fffffffu;
        float mf, pf;
        memcpy(&mf, &m, 4);
        memcpy(&pf, &p, 4);
        c = mf < pf;
        if (c) m = p;
      }
      f[k.P] = p;
      f[k.S] = m;
      if (c) fcc |= 1u << k.cc;
      else fcc &= ~(1u << k.cc);
      r[k.X] += static_cast<uint32_t>(bytes);
      break;
    }
    case FloatLoop::QUANT: {
      const uint8_t* x = base + X0;
      uint8_t* y = base + Y0;
      const float a = getS(k.A), h = getS(k.Q);
      uint32_t w = 0;
      for (uint32_t j = 0; j <= last; j++) {
        float v = ldf(x + 4 * j);
        v = k.swapMul ? a * v : v * a;
        v = k.swapAdd ? h + v : v + h;
        w = toWord(v, 3);
        y[j] = static_cast<uint8_t>(w);
      }
      f[k.P] = w;
      r[k.T] = w;
      for (uint64_t pg = Y0 >> PAGE_SHIFT; pg <= (Y0 + it - 1) >> PAGE_SHIFT; pg++)
        mem.invalidate(static_cast<uint32_t>(pg << PAGE_SHIFT));
      r[k.X] += static_cast<uint32_t>(bytes);
      r[k.Y] += static_cast<uint32_t>(it);
      break;
    }
  }
  r[k.C] = I - static_cast<uint32_t>(it);
  n = done + it * k.len;
  pc = it == I ? k.exitPc : k.head;
  return true;
}

void CPU::decodeOne(uint32_t addr, DecodedInst& d) {
  d = DecodedInst{OP_RESERVED, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
  bool inText = addr >= layout::TEXT_BASE && addr < layout::EXTERN_BASE;
  bool inKtext = addr >= layout::KTEXT_BASE && addr < layout::KDATA_BASE;
  if (!inText && !inKtext) {
    d.op = OP_BADFETCH;
    return;
  }
  uint32_t w = mem.r32(addr);
  if (w == 0 && ((inText && addr >= textEnd) || (inKtext && addr >= ktextEnd))) {
    d.op = OP_DROPOFF;
    return;
  }
  uint32_t op = w >> 26, rs = (w >> 21) & 31, rt = (w >> 16) & 31, rd = (w >> 11) & 31,
           sa = (w >> 6) & 31, funct = w & 63;
  uint32_t imm16 = w & 0xffff;
  uint32_t simm = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(imm16)));
  uint32_t btarget = addr + 4 + (simm << 2);
  auto set = [&](uint8_t o, uint8_t dd, uint8_t ss, uint8_t tt, uint32_t im) {
    d = DecodedInst{o, dd, ss, tt, im, 0, 0, 0, 0, 0, 0};
  };

  switch (op) {
    case 0:
      switch (funct) {
        case 0: if (w == 0) set(OP_NOP, 0, 0, 0, 0); else set(OP_SLL, D(rd), rt, 0, sa); break;
        case 1: set((rt & 1) ? OP_MOVT : OP_MOVF, D(rd), rs, 0, rt >> 2); break;
        case 2: set(OP_SRL, D(rd), rt, 0, sa); break;
        case 3: set(OP_SRA, D(rd), rt, 0, sa); break;
        case 4: set(OP_SLLV, D(rd), rt, rs, 0); break;
        case 6: set(OP_SRLV, D(rd), rt, rs, 0); break;
        case 7: set(OP_SRAV, D(rd), rt, rs, 0); break;
        case 8: set(OP_JR, 0, rs, 0, 0); break;
        case 9: set(OP_JALR, D(rd), rs, 0, 0); break;
        case 10: set(OP_MOVZ, D(rd), rs, rt, 0); break;
        case 11: set(OP_MOVN, D(rd), rs, rt, 0); break;
        case 12: set(OP_SYSCALL, 0, 0, 0, 0); break;
        case 13: set(OP_BREAK, 0, 0, 0, (w >> 6) & 0xfffff); break;
        case 15: set(OP_NOP, 0, 0, 0, 0); break;  // sync
        case 16: set(OP_MFHI, D(rd), 0, 0, 0); break;
        case 17: set(OP_MTHI, 0, rs, 0, 0); break;
        case 18: set(OP_MFLO, D(rd), 0, 0, 0); break;
        case 19: set(OP_MTLO, 0, rs, 0, 0); break;
        case 24: set(OP_MULT, 0, rs, rt, 0); break;
        case 25: set(OP_MULTU, 0, rs, rt, 0); break;
        case 26: set(OP_DIV, 0, rs, rt, 0); break;
        case 27: set(OP_DIVU, 0, rs, rt, 0); break;
        case 32: set(OP_ADD, D(rd), rs, rt, 0); break;
        case 33: set(OP_ADDU, D(rd), rs, rt, 0); break;
        case 34: set(OP_SUB, D(rd), rs, rt, 0); break;
        case 35: set(OP_SUBU, D(rd), rs, rt, 0); break;
        case 36: set(OP_AND, D(rd), rs, rt, 0); break;
        case 37: set(OP_OR, D(rd), rs, rt, 0); break;
        case 38: set(OP_XOR, D(rd), rs, rt, 0); break;
        case 39: set(OP_NOR, D(rd), rs, rt, 0); break;
        case 42: set(OP_SLT, D(rd), rs, rt, 0); break;
        case 43: set(OP_SLTU, D(rd), rs, rt, 0); break;
        case 48: set(OP_TGE, 0, rs, rt, 0); break;
        case 49: set(OP_TGEU, 0, rs, rt, 0); break;
        case 50: set(OP_TLT, 0, rs, rt, 0); break;
        case 51: set(OP_TLTU, 0, rs, rt, 0); break;
        case 52: set(OP_TEQ, 0, rs, rt, 0); break;
        case 54: set(OP_TNE, 0, rs, rt, 0); break;
      }
      break;
    case 1:
      switch (rt) {
        case 0: set(OP_BLTZ, 0, rs, 0, btarget); break;
        case 1: set(OP_BGEZ, 0, rs, 0, btarget); break;
        case 16: set(OP_BLTZAL, 31, rs, 0, btarget); break;
        case 17: set(OP_BGEZAL, 31, rs, 0, btarget); break;
        case 8: set(OP_TGEI, 0, rs, 0, simm); break;
        case 9: set(OP_TGEIU, 0, rs, 0, simm); break;
        case 10: set(OP_TLTI, 0, rs, 0, simm); break;
        case 11: set(OP_TLTIU, 0, rs, 0, simm); break;
        case 12: set(OP_TEQI, 0, rs, 0, simm); break;
        case 14: set(OP_TNEI, 0, rs, 0, simm); break;
      }
      break;
    case 2: set(OP_J, 0, 0, 0, ((addr + 4) & 0xf0000000u) | ((w & 0x3ffffff) << 2)); break;
    case 3: set(OP_JAL, 31, 0, 0, ((addr + 4) & 0xf0000000u) | ((w & 0x3ffffff) << 2)); break;
    case 4: set(OP_BEQ, 0, rs, rt, btarget); break;
    case 5: set(OP_BNE, 0, rs, rt, btarget); break;
    case 6: set(OP_BLEZ, 0, rs, 0, btarget); break;
    case 7: set(OP_BGTZ, 0, rs, 0, btarget); break;
    case 8: set(OP_ADDI, D(rt), rs, 0, simm); break;
    case 9: set(OP_ADDIU, D(rt), rs, 0, simm); break;
    case 10: set(OP_SLTI, D(rt), rs, 0, simm); break;
    case 11: set(OP_SLTIU, D(rt), rs, 0, simm); break;
    case 12: set(OP_ANDI, D(rt), rs, 0, imm16); break;
    case 13: set(OP_ORI, D(rt), rs, 0, imm16); break;
    case 14: set(OP_XORI, D(rt), rs, 0, imm16); break;
    case 15: set(OP_LUI, D(rt), 0, 0, imm16 << 16); break;
    case 16:  // COP0
      if (rs == 0)
        set(OP_MFC0, D(rt), rd, 0, 0);
      else if (rs == 4)
        set(OP_MTC0, rd, rt, 0, 0);
      else if (rs == 16 && funct == 24)
        set(OP_ERET, 0, 0, 0, 0);
      break;
    case 17: {  // COP1
      uint32_t fmt = rs, ft = rt, fs = rd, fd = sa;
      if (fmt == 0) {
        set(OP_MFC1, D(rt), fs, 0, 0);
      } else if (fmt == 4) {
        set(OP_MTC1, fs, rt, 0, 0);
      } else if (fmt == 8) {
        set((rt & 1) ? OP_BC1T : OP_BC1F, rt >> 2, 0, 0, btarget);
      } else if (fmt == 16 || fmt == 17) {
        bool dbl = fmt == 17;
        uint8_t base = dbl ? OP_ADD_D : OP_ADD_S;
        switch (funct) {
          case 0: case 1: case 2: case 3:
            set(base + funct, fd, fs, ft, 0); break;
          case 4: set(dbl ? OP_SQRT_D : OP_SQRT_S, fd, fs, 0, 0); break;
          case 5: set(dbl ? OP_ABS_D : OP_ABS_S, fd, fs, 0, 0); break;
          case 6: set(dbl ? OP_MOV_D : OP_MOV_S, fd, fs, 0, 0); break;
          case 7: set(dbl ? OP_NEG_D : OP_NEG_S, fd, fs, 0, 0); break;
          case 12: set(dbl ? OP_ROUND_W_D : OP_ROUND_W_S, fd, fs, 0, 0); break;
          case 13: set(dbl ? OP_TRUNC_W_D : OP_TRUNC_W_S, fd, fs, 0, 0); break;
          case 14: set(dbl ? OP_CEIL_W_D : OP_CEIL_W_S, fd, fs, 0, 0); break;
          case 15: set(dbl ? OP_FLOOR_W_D : OP_FLOOR_W_S, fd, fs, 0, 0); break;
          case 17:
            if (ft & 1)
              set(dbl ? OP_MOVT_D : OP_MOVT_S, fd, fs, 0, ft >> 2);
            else
              set(dbl ? OP_MOVF_D : OP_MOVF_S, fd, fs, 0, ft >> 2);
            break;
          case 18: set(dbl ? OP_MOVZ_D : OP_MOVZ_S, fd, fs, ft, 0); break;
          case 19: set(dbl ? OP_MOVN_D : OP_MOVN_S, fd, fs, ft, 0); break;
          case 32: if (dbl) set(OP_CVT_S_D, fd, fs, 0, 0); break;
          case 33: if (!dbl) set(OP_CVT_D_S, fd, fs, 0, 0); break;
          case 36: set(dbl ? OP_CVT_W_D : OP_CVT_W_S, fd, fs, 0, 0); break;
          case 50: set(dbl ? OP_C_EQ_D : OP_C_EQ_S, fd >> 2, fs, ft, 0); break;
          case 60: set(dbl ? OP_C_LT_D : OP_C_LT_S, fd >> 2, fs, ft, 0); break;
          case 62: set(dbl ? OP_C_LE_D : OP_C_LE_S, fd >> 2, fs, ft, 0); break;
        }
      } else if (fmt == 20) {
        if (funct == 32) set(OP_CVT_S_W, fd, fs, 0, 0);
        else if (funct == 33) set(OP_CVT_D_W, fd, fs, 0, 0);
      }
      break;
    }
    case 28:  // SPECIAL2
      switch (funct) {
        case 0: set(OP_MADD, 0, rs, rt, 0); break;
        case 1: set(OP_MADDU, 0, rs, rt, 0); break;
        case 2: set(OP_MUL, D(rd), rs, rt, 0); break;
        case 4: set(OP_MSUB, 0, rs, rt, 0); break;
        case 5: set(OP_MSUBU, 0, rs, rt, 0); break;
        case 32: set(OP_CLZ, D(rd), rs, 0, 0); break;
        case 33: set(OP_CLO, D(rd), rs, 0, 0); break;
      }
      break;
    case 32: set(OP_LB, D(rt), rs, 0, simm); break;
    case 33: set(OP_LH, D(rt), rs, 0, simm); break;
    case 34: set(OP_LWL, D(rt), rs, rt, simm); break;
    case 35: set(OP_LW, D(rt), rs, 0, simm); break;
    case 36: set(OP_LBU, D(rt), rs, 0, simm); break;
    case 37: set(OP_LHU, D(rt), rs, 0, simm); break;
    case 38: set(OP_LWR, D(rt), rs, rt, simm); break;
    case 40: set(OP_SB, 0, rs, rt, simm); break;
    case 41: set(OP_SH, 0, rs, rt, simm); break;
    case 42: set(OP_SWL, 0, rs, rt, simm); break;
    case 43: set(OP_SW, 0, rs, rt, simm); break;
    case 46: set(OP_SWR, 0, rs, rt, simm); break;
    case 48: set(OP_LL, D(rt), rs, 0, simm); break;
    case 56: set(OP_SC, D(rt), rs, rt, simm); break;
    case 49: set(OP_LWC1, rt, rs, 0, simm); break;
    case 53: set(OP_LDC1, rt, rs, 0, simm); break;
    case 57: set(OP_SWC1, 0, rs, rt, simm); break;
    case 61: set(OP_SDC1, 0, rs, rt, simm); break;
  }
}

// ---------------------------------------------------------------- execution

StopReason CPU::run(int64_t maxSteps, bool skipBp) {
  if (breakpoints.empty())
    return delayedBranching ? runImpl<true, false>(maxSteps, skipBp) : runImpl<false, false>(maxSteps, skipBp);
  return delayedBranching ? runImpl<true, true>(maxSteps, skipBp) : runImpl<false, true>(maxSteps, skipBp);
}

template <bool DB, bool BP>
StopReason CPU::runImpl(int64_t maxSteps, bool skipBp) {
  uint32_t pc = this->pc;
  // Delayed branching: resume a delay slot that a stop split from its branch.
  uint32_t npc = (DB && pendingPc == pc) ? pendingNpc : pc + 4;
  pendingPc = 0xffffffffu;
  uint64_t n = steps;
  const uint64_t limit = maxSteps < 0 ? UINT64_MAX : static_cast<uint64_t>(maxSteps);
  uint32_t curPage = 0xffffffffu;
  DecodedInst* dec = nullptr;
  uint32_t* const R = r;
  const uint64_t startN = n;

  for (;;) {
    try {
      for (;;) {
        if (n >= limit) {
          this->pc = pc;
          steps = n;
          if (DB) { pendingPc = pc; pendingNpc = npc; }
          return StopReason::MaxSteps;
        }
        if (BP && breakpoints.count(pc) && !(skipBp && n == startN)) {
          this->pc = pc;
          steps = n;
          if (DB) { pendingPc = pc; pendingNpc = npc; }
          return StopReason::Breakpoint;
        }
        if ((pc >> PAGE_SHIFT) != curPage) {
          dec = mem.decodeCache(pc);
          curPage = pc >> PAGE_SHIFT;
        }
        DecodedInst& d = dec[(pc & PAGE_MASK) >> 2];
        if (__builtin_expect(d.op == OP_UNDECODED, 0)) decode(pc, d);
        n++;

        uint32_t next = DB ? npc : pc + 4;  // next instruction in sequence
        uint32_t after = DB ? npc + 4 : 0;  // instruction after the delay slot
        const uint32_t link = DB ? pc + 8 : pc + 4;
#define BRANCH(cond)        \
  if (cond) {               \
    if (DB)                 \
      after = d.imm;        \
    else                    \
      next = d.imm;         \
  }
#define RS R[d.s]
#define RT R[d.t]

        switch (d.op) {
          case OP_NOP: break;
          case OP_SLL: R[d.d] = RS << d.imm; break;
          case OP_SRL: R[d.d] = RS >> d.imm; break;
          case OP_SRA: R[d.d] = static_cast<uint32_t>(static_cast<int32_t>(RS) >> d.imm); break;
          case OP_SLLV: R[d.d] = RS << (RT & 31); break;
          case OP_SRLV: R[d.d] = RS >> (RT & 31); break;
          case OP_SRAV: R[d.d] = static_cast<uint32_t>(static_cast<int32_t>(RS) >> (RT & 31)); break;
          case OP_MOVF: if (!((fcc >> d.imm) & 1)) R[d.d] = RS; break;
          case OP_MOVT: if ((fcc >> d.imm) & 1) R[d.d] = RS; break;
          case OP_JR: {
            uint32_t t = RS;
            if (t & 3) raise(EXC_ADEL, t, "jump target not aligned on word boundary " + hex8(t));
            if (DB) after = t; else next = t;
            break;
          }
          case OP_JALR: {
            uint32_t t = RS;
            if (t & 3) raise(EXC_ADEL, t, "jump target not aligned on word boundary " + hex8(t));
            R[d.d] = link;
            if (DB) after = t; else next = t;
            break;
          }
          case OP_MOVZ: if (RT == 0) R[d.d] = RS; break;
          case OP_MOVN: if (RT != 0) R[d.d] = RS; break;
          case OP_SYSCALL: {
            this->pc = pc;
            steps = n;
            if (sys_->dispatch()) {
              this->pc = pc;
              return StopReason::Exit;
            }
            break;
          }
          case OP_BREAK:
            raise(EXC_BREAK, 0, "break instruction executed; code = " + std::to_string(d.imm) + ".");
          case OP_MFHI: R[d.d] = hi; break;
          case OP_MTHI: hi = RS; break;
          case OP_MFLO: R[d.d] = lo; break;
          case OP_MTLO: lo = RS; break;
          case OP_MULT: {
            int64_t p = static_cast<int64_t>(static_cast<int32_t>(RS)) * static_cast<int32_t>(RT);
            hi = static_cast<uint32_t>(static_cast<uint64_t>(p) >> 32);
            lo = static_cast<uint32_t>(p);
            break;
          }
          case OP_MULTU: {
            uint64_t p = static_cast<uint64_t>(RS) * RT;
            hi = static_cast<uint32_t>(p >> 32);
            lo = static_cast<uint32_t>(p);
            break;
          }
          case OP_DIV: {
            int32_t a = static_cast<int32_t>(RS), b = static_cast<int32_t>(RT);
            if (b == 0) break;  // MARS: no exception, HI/LO unchanged
            if (a == INT32_MIN && b == -1) {
              lo = static_cast<uint32_t>(INT32_MIN);
              hi = 0;
            } else {
              lo = static_cast<uint32_t>(a / b);
              hi = static_cast<uint32_t>(a % b);
            }
            break;
          }
          case OP_DIVU: {
            uint32_t a = RS, b = RT;
            if (b == 0) break;
            lo = a / b;
            hi = a % b;
            break;
          }
          case OP_ADD: {
            int32_t res;
            if (__builtin_add_overflow(static_cast<int32_t>(RS), static_cast<int32_t>(RT), &res))
              raise(EXC_OV, 0, "arithmetic overflow");
            R[d.d] = static_cast<uint32_t>(res);
            break;
          }
          case OP_ADDU: R[d.d] = RS + RT; break;
          case OP_SUB: {
            int32_t res;
            if (__builtin_sub_overflow(static_cast<int32_t>(RS), static_cast<int32_t>(RT), &res))
              raise(EXC_OV, 0, "arithmetic overflow");
            R[d.d] = static_cast<uint32_t>(res);
            break;
          }
          case OP_SUBU: R[d.d] = RS - RT; break;
          case OP_AND: R[d.d] = RS & RT; break;
          case OP_OR: R[d.d] = RS | RT; break;
          case OP_XOR: R[d.d] = RS ^ RT; break;
          case OP_NOR: R[d.d] = ~(RS | RT); break;
          case OP_SLT: R[d.d] = static_cast<int32_t>(RS) < static_cast<int32_t>(RT); break;
          case OP_SLTU: R[d.d] = RS < RT; break;
          case OP_TGE: if (static_cast<int32_t>(RS) >= static_cast<int32_t>(RT)) raise(EXC_TRAP, 0, "trap"); break;
          case OP_TGEU: if (RS >= RT) raise(EXC_TRAP, 0, "trap"); break;
          case OP_TLT: if (static_cast<int32_t>(RS) < static_cast<int32_t>(RT)) raise(EXC_TRAP, 0, "trap"); break;
          case OP_TLTU: if (RS < RT) raise(EXC_TRAP, 0, "trap"); break;
          case OP_TEQ: if (RS == RT) raise(EXC_TRAP, 0, "trap"); break;
          case OP_TNE: if (RS != RT) raise(EXC_TRAP, 0, "trap"); break;

          case OP_BLTZ: BRANCH(static_cast<int32_t>(RS) < 0); break;
          case OP_BGEZ: BRANCH(static_cast<int32_t>(RS) >= 0); break;
          case OP_BLTZAL: {
            bool c = static_cast<int32_t>(RS) < 0;
            if (c) { R[31] = link; BRANCH(true); }
            break;
          }
          case OP_BGEZAL: {
            bool c = static_cast<int32_t>(RS) >= 0;
            if (c) { R[31] = link; BRANCH(true); }
            break;
          }
          case OP_TGEI: if (static_cast<int32_t>(RS) >= static_cast<int32_t>(d.imm)) raise(EXC_TRAP, 0, "trap"); break;
          case OP_TGEIU: if (RS >= d.imm) raise(EXC_TRAP, 0, "trap"); break;
          case OP_TLTI: if (static_cast<int32_t>(RS) < static_cast<int32_t>(d.imm)) raise(EXC_TRAP, 0, "trap"); break;
          case OP_TLTIU: if (RS < d.imm) raise(EXC_TRAP, 0, "trap"); break;
          case OP_TEQI: if (RS == d.imm) raise(EXC_TRAP, 0, "trap"); break;
          case OP_TNEI: if (RS != d.imm) raise(EXC_TRAP, 0, "trap"); break;

          case OP_J: BRANCH(true); break;
          case OP_JAL:
            // A call of the exp routine (see matchExpCall)?
            if (!DB && !BP && fuse && d.loop != 1) {
              if (d.loop == 0) d.loop = matchExpCall(d.imm);
              if (d.loop >= 2 && execExpCall(expcalls_[d.loop - 2], link, pc, n, limit)) {
                next = pc;
                break;
              }
            }
            R[31] = link;
            BRANCH(true);
            break;
          case OP_BEQ: BRANCH(RS == RT); break;
          case OP_BNE: BRANCH(RS != RT); break;
          case OP_BLEZ: BRANCH(static_cast<int32_t>(RS) <= 0); break;
          case OP_BGTZ: BRANCH(static_cast<int32_t>(RS) > 0); break;
          case OP_ADDI: {
            int32_t res;
            if (__builtin_add_overflow(static_cast<int32_t>(RS), static_cast<int32_t>(d.imm), &res))
              raise(EXC_OV, 0, "arithmetic overflow");
            R[d.d] = static_cast<uint32_t>(res);
            break;
          }
          case OP_ADDIU: R[d.d] = RS + d.imm; break;
          case OP_SLTI: R[d.d] = static_cast<int32_t>(RS) < static_cast<int32_t>(d.imm); break;
          case OP_SLTIU: R[d.d] = RS < d.imm; break;
          case OP_ANDI: R[d.d] = RS & d.imm; break;
          case OP_ORI: R[d.d] = RS | d.imm; break;
          case OP_XORI: R[d.d] = RS ^ d.imm; break;
          case OP_LUI: R[d.d] = d.imm; break;

          case OP_LB: R[d.d] = load8(RS + d.imm, true); break;
          case OP_LBU: R[d.d] = load8(RS + d.imm, false); break;
          case OP_LH: R[d.d] = load16(RS + d.imm, true); break;
          case OP_LHU: R[d.d] = load16(RS + d.imm, false); break;
          case OP_LW: R[d.d] = load32(RS + d.imm); break;
          case OP_LW_LB_MADD: {
            // Runs consecutive fused steps (a whole unrolled dot product) without
            // returning to the dispatch loop, with HI:LO held in a local 64-bit
            // accumulator. Each step is done only if both its loads are ordinary
            // aligned memory reads; anything else (a fault, MMIO, a step limit or
            // breakpoint inside the sequence) writes HI:LO back and runs that step
            // one instruction at a time, as the plain instructions would.
            // A whole matrix-multiply group loop starting here (see matchLoop)?
            if (!DB && !BP && d.x2 && d.run >= 2) {
              if (d.loop == 0) d.loop = matchLoop(pc, d);
              if (d.loop >= 2 && execLoop(loops_[d.loop - 2], pc, n, limit)) {
                next = pc;
                break;
              }
            }
            const DecodedInst* q = &d;
            uint64_t acc = (static_cast<uint64_t>(hi) << 32) | lo;
            for (;;) {
              uint32_t a1 = R[q->s] + q->imm;
              // A whole run of L steps as one native dot product, when every load
              // in it is an ordinary memory read and it ends before the step limit.
              if (!DB && !BP && q->run >= 2) {
                uint32_t L = q->run;
                uint32_t b1 = R[q->s2] + q->imm2;  // the base registers stay constant through a run
                uint32_t e1 = a1 + 4 * (L - 1), e2 = b1 + (L - 1);
                constexpr uint32_t SPAN = layout::MMIO_BASE - layout::TEXT_BASE;
                if (n + 3 * L - 1 <= limit && !(a1 & 3) && e1 >= a1 && e2 >= b1 &&
                    a1 - layout::TEXT_BASE < SPAN && e1 - layout::TEXT_BASE < SPAN &&
                    b1 - layout::TEXT_BASE < SPAN && e2 - layout::TEXT_BASE < SPAN) {
                  mem.prepare(a1, 4 * L);
                  mem.prepare(b1, L);
                  const uint8_t* wp = mem.host(a1);
                  const int8_t* bp = reinterpret_cast<const int8_t*>(mem.host(b1));
                  int64_t sum = dotI32I8(wp, bp, L);
                  if (q->x2) acc = 0;  // the run starts with mult
                  acc += static_cast<uint64_t>(sum);
                  R[q->d] = mem.r32(e1);
                  R[q->d2] = static_cast<uint32_t>(static_cast<int32_t>(bp[L - 1]));
                  pc += 12 * L - 4;  // now at the last madd
                  n += 3 * L - 1;
                  next = pc + 4;
                  uint32_t np = pc + 4;
                  const DecodedInst* e = &dec[(np & PAGE_MASK) >> 2];
                  if ((np >> PAGE_SHIFT) != curPage || n + 3 > limit || e->op != OP_LW_LB_MADD) {
                    hi = static_cast<uint32_t>(acc >> 32);
                    lo = static_cast<uint32_t>(acc);
                    break;
                  }
                  pc = np;
                  n++;
                  q = e;
                  continue;
                }
              }
              bool ok = !DB && !BP && n + 2 <= limit && !(a1 & 3) &&
                        a1 - layout::TEXT_BASE < layout::MMIO_BASE - layout::TEXT_BASE;
              uint32_t w = 0, a2 = 0;
              if (ok) {
                w = mem.r32(a1);
                a2 = (q->s2 == q->d ? w : R[q->s2]) + q->imm2;
                ok = a2 - layout::TEXT_BASE < layout::MMIO_BASE - layout::TEXT_BASE;
              }
              if (!ok) {  // slow path for this step, then back to the dispatch loop
                hi = static_cast<uint32_t>(acc >> 32);
                lo = static_cast<uint32_t>(acc);
                R[q->d] = load32(a1);
                if (DB || n + 2 > limit || (BP && (breakpoints.count(pc + 4) || breakpoints.count(pc + 8))))
                  break;  // run just the lw; the lb and madd follow as ordinary instructions
                pc += 4;  // so that a fault in the lb reports the lb
                n++;
                R[q->d2] = load8(R[q->s2] + q->imm2, true);
                pc += 4;
                n++;
                int64_t prod = static_cast<int64_t>(static_cast<int32_t>(R[q->d])) * static_cast<int32_t>(R[q->d2]);
                if (!q->x2) prod += static_cast<int64_t>((static_cast<uint64_t>(hi) << 32) | lo);
                hi = static_cast<uint32_t>(static_cast<uint64_t>(prod) >> 32);
                lo = static_cast<uint32_t>(prod);
                next = pc + 4;
                break;
              }
              R[q->d] = w;
              int32_t b8 = static_cast<int8_t>(mem.r8(a2));
              R[q->d2] = static_cast<uint32_t>(b8);
              int64_t prod = static_cast<int64_t>(static_cast<int32_t>(w)) * b8;
              acc = q->x2 ? static_cast<uint64_t>(prod) : acc + static_cast<uint64_t>(prod);
              pc += 8;
              n += 2;
              next = pc + 4;
              uint32_t np = pc + 4;
              const DecodedInst* e = &dec[(np & PAGE_MASK) >> 2];
              if ((np >> PAGE_SHIFT) != curPage || n + 3 > limit || e->op != OP_LW_LB_MADD) {
                hi = static_cast<uint32_t>(acc >> 32);
                lo = static_cast<uint32_t>(acc);
                break;
              }
              pc = np;
              n++;
              q = e;
            }
            break;
          }
          case OP_LL: R[d.d] = load32(RS + d.imm); break;
          case OP_LWL: {
            uint32_t a = RS + d.imm;
            uint32_t w = load32(a & ~3u);
            uint32_t shift = (3 - (a & 3)) * 8;
            R[d.d] = (RT & ~(0xffffffffu << shift)) | (w << shift);
            break;
          }
          case OP_LWR: {
            uint32_t a = RS + d.imm;
            uint32_t w = load32(a & ~3u);
            uint32_t shift = (a & 3) * 8;
            R[d.d] = (RT & ~(0xffffffffu >> shift)) | (w >> shift);
            break;
          }
          case OP_SB: store8(RS + d.imm, RT); break;
          case OP_SH: store16(RS + d.imm, RT); break;
          case OP_SW: store32(RS + d.imm, RT); break;
          case OP_SC: store32(RS + d.imm, RT); R[d.d] = 1; break;
          case OP_SWL: {
            uint32_t a = RS + d.imm;
            uint32_t w = load32(a & ~3u);
            uint32_t shift = (3 - (a & 3)) * 8;
            store32(a & ~3u, (w & ~(0xffffffffu >> shift)) | (RT >> shift));
            break;
          }
          case OP_SWR: {
            uint32_t a = RS + d.imm;
            uint32_t w = load32(a & ~3u);
            uint32_t shift = (a & 3) * 8;
            store32(a & ~3u, (w & ~(0xffffffffu << shift)) | (RT << shift));
            break;
          }
          case OP_LWC1:
            // A whole float vector loop starting here (see matchFloatLoop)?
            if (!DB && !BP && fuse && d.loop != 1) {
              if (d.loop == 0) d.loop = matchFloatLoop(pc);
              if (d.loop >= 2 && execFloatLoop(floops_[d.loop - 2], pc, n, limit)) {
                next = pc;
                break;
              }
            }
            f[d.d] = load32(RS + d.imm);
            break;
          case OP_SWC1: store32(RS + d.imm, f[d.t]); break;
          case OP_LDC1: {
            uint32_t a = RS + d.imm;
            uint32_t lo32 = load32(a), hi32 = load32(a + 4);
            f[d.d] = lo32;
            f[(d.d + 1) & 31] = hi32;
            break;
          }
          case OP_SDC1: {
            uint32_t a = RS + d.imm;
            store32(a, f[d.t]);
            store32(a + 4, f[(d.t + 1) & 31]);
            break;
          }

          case OP_MADD: {
            int64_t acc = static_cast<int64_t>((static_cast<uint64_t>(hi) << 32) | lo);
            acc += static_cast<int64_t>(static_cast<int32_t>(RS)) * static_cast<int32_t>(RT);
            hi = static_cast<uint32_t>(static_cast<uint64_t>(acc) >> 32);
            lo = static_cast<uint32_t>(acc);
            break;
          }
          case OP_MADDU: {
            uint64_t acc = (static_cast<uint64_t>(hi) << 32) | lo;
            acc += static_cast<uint64_t>(RS) * RT;
            hi = static_cast<uint32_t>(acc >> 32);
            lo = static_cast<uint32_t>(acc);
            break;
          }
          case OP_MSUB: {
            int64_t acc = static_cast<int64_t>((static_cast<uint64_t>(hi) << 32) | lo);
            acc -= static_cast<int64_t>(static_cast<int32_t>(RS)) * static_cast<int32_t>(RT);
            hi = static_cast<uint32_t>(static_cast<uint64_t>(acc) >> 32);
            lo = static_cast<uint32_t>(acc);
            break;
          }
          case OP_MSUBU: {
            uint64_t acc = (static_cast<uint64_t>(hi) << 32) | lo;
            acc -= static_cast<uint64_t>(RS) * RT;
            hi = static_cast<uint32_t>(acc >> 32);
            lo = static_cast<uint32_t>(acc);
            break;
          }
          case OP_MUL: {
            // MARS's mul also sets HI and LO.
            int64_t p = static_cast<int64_t>(static_cast<int32_t>(RS)) * static_cast<int32_t>(RT);
            hi = static_cast<uint32_t>(static_cast<uint64_t>(p) >> 32);
            lo = static_cast<uint32_t>(p);
            R[d.d] = lo;
            break;
          }
          case OP_CLZ: { uint32_t v = RS; R[d.d] = v ? __builtin_clz(v) : 32; break; }
          case OP_CLO: { uint32_t v = ~RS; R[d.d] = v ? __builtin_clz(v) : 32; break; }

          case OP_MFC0: R[d.d] = cp0[d.s]; break;
          case OP_MTC0: cp0[d.d] = RS; break;
          case OP_ERET: {
            cp0[12] &= ~2u;
            uint32_t t = cp0[14];
            if (DB) { next = t; after = t + 4; } else next = t;
            break;
          }

          case OP_MFC1: R[d.d] = f[d.s]; break;
          case OP_MTC1:
            // The start of a whole matrix-vector product (see matchMatVec)?
            if (!DB && !BP && fuse && d.s == 0 && d.loop != 1) {
              if (d.loop == 0) d.loop = matchMatVec(pc);
              if (d.loop >= 2 && execMatVec(mvloops_[d.loop - 2], pc, n, limit)) {
                next = pc;
                break;
              }
            }
            f[d.d] = RS;
            break;
          case OP_BC1F: BRANCH(!((fcc >> d.d) & 1)); break;
          case OP_BC1T: BRANCH((fcc >> d.d) & 1); break;

          case OP_ADD_S: setS(d.d, getS(d.s) + getS(d.t)); break;
          case OP_SUB_S: setS(d.d, getS(d.s) - getS(d.t)); break;
          case OP_MUL_S: setS(d.d, getS(d.s) * getS(d.t)); break;
          case OP_DIV_S: setS(d.d, getS(d.s) / getS(d.t)); break;
          case OP_SQRT_S: setS(d.d, std::sqrt(getS(d.s))); break;
          case OP_ABS_S: f[d.d] = f[d.s] & 0x7fffffffu; break;
          case OP_MOV_S: f[d.d] = f[d.s]; break;
          case OP_NEG_S: f[d.d] = f[d.s] ^ 0x80000000u; break;
          case OP_ROUND_W_S: f[d.d] = toWord(getS(d.s), 0); break;
          case OP_TRUNC_W_S: f[d.d] = toWord(getS(d.s), 1); break;
          case OP_CEIL_W_S: f[d.d] = toWord(getS(d.s), 2); break;
          case OP_FLOOR_W_S: f[d.d] = toWord(getS(d.s), 3); break;
          case OP_CVT_W_S: f[d.d] = toWord(getS(d.s), 1); break;
          case OP_MOVF_S: if (!((fcc >> d.imm) & 1)) f[d.d] = f[d.s]; break;
          case OP_MOVT_S: if ((fcc >> d.imm) & 1) f[d.d] = f[d.s]; break;
          case OP_MOVZ_S: if (RT == 0) f[d.d] = f[d.s]; break;
          case OP_MOVN_S: if (RT != 0) f[d.d] = f[d.s]; break;
          case OP_CVT_D_S: setD(d.d, static_cast<double>(getS(d.s))); break;
          case OP_C_EQ_S: if (getS(d.s) == getS(d.t)) fcc |= 1u << d.d; else fcc &= ~(1u << d.d); break;
          case OP_C_LT_S: if (getS(d.s) < getS(d.t)) fcc |= 1u << d.d; else fcc &= ~(1u << d.d); break;
          case OP_C_LE_S: if (getS(d.s) <= getS(d.t)) fcc |= 1u << d.d; else fcc &= ~(1u << d.d); break;

          case OP_ADD_D: setD(d.d, getD(d.s) + getD(d.t)); break;
          case OP_SUB_D: setD(d.d, getD(d.s) - getD(d.t)); break;
          case OP_MUL_D: setD(d.d, getD(d.s) * getD(d.t)); break;
          case OP_DIV_D: setD(d.d, getD(d.s) / getD(d.t)); break;
          case OP_SQRT_D: setD(d.d, std::sqrt(getD(d.s))); break;
          case OP_ABS_D: f[d.d] = f[d.s]; f[(d.d + 1) & 31] = f[(d.s + 1) & 31] & 0x7fffffffu; break;
          case OP_MOV_D: f[d.d] = f[d.s]; f[(d.d + 1) & 31] = f[(d.s + 1) & 31]; break;
          case OP_NEG_D: f[d.d] = f[d.s]; f[(d.d + 1) & 31] = f[(d.s + 1) & 31] ^ 0x80000000u; break;
          case OP_ROUND_W_D: f[d.d] = toWord(getD(d.s), 0); break;
          case OP_TRUNC_W_D: f[d.d] = toWord(getD(d.s), 1); break;
          case OP_CEIL_W_D: f[d.d] = toWord(getD(d.s), 2); break;
          case OP_FLOOR_W_D: f[d.d] = toWord(getD(d.s), 3); break;
          case OP_CVT_W_D: f[d.d] = toWord(getD(d.s), 1); break;
          case OP_MOVF_D: if (!((fcc >> d.imm) & 1)) { f[d.d] = f[d.s]; f[(d.d + 1) & 31] = f[(d.s + 1) & 31]; } break;
          case OP_MOVT_D: if ((fcc >> d.imm) & 1) { f[d.d] = f[d.s]; f[(d.d + 1) & 31] = f[(d.s + 1) & 31]; } break;
          case OP_MOVZ_D: if (RT == 0) { f[d.d] = f[d.s]; f[(d.d + 1) & 31] = f[(d.s + 1) & 31]; } break;
          case OP_MOVN_D: if (RT != 0) { f[d.d] = f[d.s]; f[(d.d + 1) & 31] = f[(d.s + 1) & 31]; } break;
          case OP_CVT_S_D: setS(d.d, static_cast<float>(getD(d.s))); break;
          case OP_C_EQ_D: if (getD(d.s) == getD(d.t)) fcc |= 1u << d.d; else fcc &= ~(1u << d.d); break;
          case OP_C_LT_D: if (getD(d.s) < getD(d.t)) fcc |= 1u << d.d; else fcc &= ~(1u << d.d); break;
          case OP_C_LE_D: if (getD(d.s) <= getD(d.t)) fcc |= 1u << d.d; else fcc &= ~(1u << d.d); break;
          case OP_CVT_S_W: setS(d.d, static_cast<float>(static_cast<int32_t>(f[d.s]))); break;
          case OP_CVT_D_W: setD(d.d, static_cast<double>(static_cast<int32_t>(f[d.s]))); break;

          case OP_DROPOFF:
            n--;
            this->pc = pc;
            steps = n;
            return StopReason::DropOff;
          case OP_BADFETCH:
            n--;
            raise(EXC_ADEL, pc, "invalid program counter value: " + hex8(pc));
          case OP_RESERVED:
          default:
            raise(EXC_RI, 0, "reserved instruction / unsupported encoding " + hex8(mem.r32(pc)));
        }
#undef BRANCH
#undef RS
#undef RT
        if (DB) {
          pc = next;
          npc = after;
        } else {
          pc = next;
        }
      }
    } catch (SimException& e) {
      steps = n;
      this->pc = pc;
      bool hasHandler = ktextEnd > layout::EXC_HANDLER;
      if (e.code == EXC_FATAL || !hasHandler || (cp0[12] & 2)) {
        errorPc = pc;
        errorMessage = e.msg;
        return StopReason::Error;
      }
      cp0[14] = pc;
      cp0[13] = (cp0[13] & ~0x7cu) | (static_cast<uint32_t>(e.code) << 2);
      if (e.code == EXC_ADEL || e.code == EXC_ADES) cp0[8] = e.badaddr;
      cp0[12] |= 2u;
      pc = layout::EXC_HANDLER;
      npc = pc + 4;
    }
  }
}

template StopReason CPU::runImpl<true, false>(int64_t, bool);
template StopReason CPU::runImpl<false, false>(int64_t, bool);
template StopReason CPU::runImpl<true, true>(int64_t, bool);
template StopReason CPU::runImpl<false, true>(int64_t, bool);

// ---------------------------------------------------------------- Java-style number formatting

namespace {
template <class T>
std::string javaToString(T v) {
  if (std::isnan(v)) return "NaN";
  if (std::isinf(v)) return v > 0 ? "Infinity" : "-Infinity";
  if (v == 0) return std::signbit(v) ? "-0.0" : "0.0";
  char buf[64];
  auto res = std::to_chars(buf, buf + sizeof buf, v, std::chars_format::scientific);
  std::string s(buf, res.ptr);
  bool neg = s[0] == '-';
  if (neg) s.erase(0, 1);
  size_t epos = s.find('e');
  std::string mant = s.substr(0, epos);
  int exp = std::stoi(s.substr(epos + 1));
  std::string digits;
  for (char c : mant)
    if (c != '.') digits += c;
  std::string out;
  if (exp >= -3 && exp < 7) {
    int point = exp + 1;
    if (point <= 0)
      out = "0." + std::string(-point, '0') + digits;
    else if (static_cast<int>(digits.size()) <= point)
      out = digits + std::string(point - digits.size(), '0') + ".0";
    else
      out = digits.substr(0, point) + "." + digits.substr(point);
  } else {
    out = digits.substr(0, 1) + "." + (digits.size() > 1 ? digits.substr(1) : "0") + "E" +
          std::to_string(exp);
  }
  return neg ? "-" + out : out;
}
}  // namespace

std::string javaFloatToString(float v) { return javaToString(v); }
std::string javaDoubleToString(double v) { return javaToString(v); }

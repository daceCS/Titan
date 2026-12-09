// SPDX-License-Identifier: GPL-2.0-or-later
// Checks the GUI's tracer (src/tools.cpp) against plain execution:
//  1. A traced run (one instruction at a time, recording backstep history)
//     ends in exactly the state and output of an untraced run.
//  2. Every backstep restores exactly the state an untraced run has after that
//     many instructions: all registers, HI/LO, pc, FPU, flags, heap pointer and
//     memory (data, heap and stack).
//  3. After backstepping, running forward again reaches the same final state.
//  4. The instruction counter counts every instruction.
// Usage: trace_test program.asm [db] [sm] [pa args...] [< input]
#include <algorithm>
#include <cstdio>
#include <memory>
#include <cstring>
#include <iostream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

#include "assembler.h"
#include "cpu.h"
#include "syscalls.h"
#include "tools.h"

namespace {

struct Setup {
  Program prog;
  bool db = false, sm = false;
  std::vector<std::string> args;
  std::string input;
};

struct Run {
  std::unique_ptr<CPU> cpu;
  IoHooks hooks;
  std::string out;
  std::string input;
  size_t inPos = 0;
};

std::unique_ptr<Run> load(const Setup& s) {
  auto r = std::make_unique<Run>();
  r->cpu.reset(new CPU());
  CPU& c = *r->cpu;
  c.delayedBranching = s.db;
  for (const auto& w : s.prog.text) c.mem.w32(w.addr, w.word);
  for (const auto& ch : s.prog.data) c.mem.writeBytes(ch.addr, ch.bytes.data(), ch.bytes.size());
  c.textEnd = s.prog.textEnd;
  c.ktextEnd = s.prog.ktextEnd;
  c.pc = layout::TEXT_BASE;
  uint32_t m;
  if (s.sm && s.prog.lookup("main", m)) c.pc = m;
  if (!s.args.empty()) c.setProgramArgs(s.args);
  r->input = s.input;
  Run* rp = r.get();
  r->hooks.out = [rp](const std::string& t) { rp->out += t; };
  r->hooks.getChar = [rp]() { return rp->inPos < rp->input.size() ? static_cast<unsigned char>(rp->input[rp->inPos++]) : -1; };
  r->hooks.inputReady = [rp]() { return rp->inPos < rp->input.size(); };
  c.sys().setHooks(&r->hooks);
  return r;
}

uint64_t fnv(const CPU& c, uint32_t lo, uint32_t hi, uint64_t h) {
  for (uint32_t a = lo; a < hi; a += 4) {
    h ^= c.mem.r32(a);
    h *= 1099511628211ull;
  }
  return h;
}

// Everything a program can change, as text, so a difference is easy to read.
std::string state(const CPU& c) {
  std::ostringstream s;
  s << "steps=" << c.steps << " pc=" << std::hex << c.pc << " hi=" << c.hi << " lo=" << c.lo << " fcc=" << c.fcc
    << " heap=" << c.heapPtr << " exit=" << std::dec << c.exitCode << "\n r:";
  for (int i = 0; i < 32; i++) s << " " << std::hex << c.r[i];
  s << "\n f:";
  for (int i = 0; i < 32; i++) s << " " << std::hex << c.f[i];
  s << "\n cp0: " << c.cp0[8] << " " << c.cp0[12] << " " << c.cp0[13] << " " << c.cp0[14];
  uint64_t h = 1469598103934665603ull;
  h = fnv(c, layout::DATA_BASE, layout::DATA_BASE + 0x10000, h);
  h = fnv(c, layout::HEAP_BASE, std::max(c.heapPtr, layout::HEAP_BASE) + 64, h);
  h = fnv(c, 0x7fff0000u, 0x7ffffffcu, h);
  h = fnv(c, layout::KDATA_BASE, layout::KDATA_BASE + 0x1000, h);
  s << "\n mem: " << std::hex << h;
  return s.str();
}

bool finished(StopReason r) { return r != StopReason::MaxSteps; }

// Why a run stopped, with the CPU's error message, for failure reports.
std::string stopInfo(StopReason r, const CPU& c) {
  static const char* const names[] = {"exit", "dropped off", "step limit", "error", "breakpoint"};
  std::string s = std::string("stopped: ") + names[static_cast<int>(r)];
  if (r == StopReason::Error) {
    char pc[16];
    snprintf(pc, sizeof pc, "%08x", c.errorPc);
    s += std::string(" at ") + pc + ": " + c.errorMessage;
  }
  return s;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: trace_test program.asm [db] [sm] [pa args...]\n");
    return 2;
  }
  Setup s;
  AssemblerOptions o;
  for (int i = 2; i < argc; i++) {
    std::string a = argv[i];
    if (a == "pa") {
      for (int j = i + 1; j < argc; j++) s.args.push_back(argv[j]);
      break;
    }
    if (a == "db") s.db = true;
    if (a == "sm") s.sm = true;
  }
  o.delayedBranching = s.db;
  s.prog = assemble({argv[1]}, o);
  if (!s.prog.errors.empty()) {
    printf("SKIP %s (does not assemble)\n", argv[1]);
    return 0;
  }
  s.input.assign(std::istreambuf_iterator<char>(std::cin), std::istreambuf_iterator<char>());

  const int64_t kCap = 200000;  // programs that do not end are cut here

  // Untraced reference run.
  auto ref = load(s);
  const StopReason refStop = ref->cpu->run(kCap);
  ref->cpu->sys().flush();
  const uint64_t total = ref->cpu->steps;
  const std::string refState = state(*ref->cpu), refOut = ref->out;

  // 1. Traced run with every tool on.
  auto tr = load(s);
  Tracer t;
  t.backstep = t.stats = t.cache = t.memmap = t.bht = true;
  const StopReason trStop = t.run(*tr->cpu, kCap, true);
  tr->cpu->sys().flush();
  int fails = 0;
  if (state(*tr->cpu) != refState || tr->out != refOut) {
    printf("FAIL %s: traced run differs\n--- untraced (%s)\n%s\n[output]\n%s\n[end]\n--- traced (%s)\n%s\n[output]\n%s\n[end]\n",
           argv[1], stopInfo(refStop, *ref->cpu).c_str(), refState.c_str(), refOut.c_str(),
           stopInfo(trStop, *tr->cpu).c_str(), state(*tr->cpu).c_str(), tr->out.c_str());
    return 1;
  }
  if (t.istats.total != total) {
    printf("FAIL %s: instruction counter %llu, expected %llu\n", argv[1],
           static_cast<unsigned long long>(t.istats.total), static_cast<unsigned long long>(total));
    fails++;
  }

  // 2. Backstep all the way (or the last 2000), checking each state.
  size_t backs = 0;
  while (t.history() > 0) {
    t.stepBack(*tr->cpu);
    backs++;
    uint64_t k = tr->cpu->steps;
    auto fresh = load(s);
    fresh->cpu->run(static_cast<int64_t>(k));
    if (state(*tr->cpu) != state(*fresh->cpu)) {
      printf("FAIL %s: after backstepping to instruction %llu\n--- expected\n%s\n--- got\n%s\n", argv[1],
             static_cast<unsigned long long>(k), state(*fresh->cpu).c_str(), state(*tr->cpu).c_str());
      return 1;
    }
  }
  if (backs != std::min<uint64_t>(total, Tracer::kMaxHistory) && total < static_cast<uint64_t>(kCap)) {
    printf("FAIL %s: %zu backsteps, expected %llu\n", argv[1], backs,
           static_cast<unsigned long long>(std::min<uint64_t>(total, Tracer::kMaxHistory)));
    fails++;
  }

  // 3. Forward again from there (skipped when the program reads input, which
  //    a backstep does not give back, as in MARS).
  if (s.input.empty()) {
    StopReason r = t.run(*tr->cpu, kCap, true);
    tr->cpu->sys().flush();
    (void)finished(r);
    if (state(*tr->cpu) != refState) {
      printf("FAIL %s: forward again after backstepping differs\n--- expected\n%s\n--- got\n%s\n", argv[1],
             refState.c_str(), state(*tr->cpu).c_str());
      fails++;
    }
  }
  if (fails) return 1;
  printf("ok   %s: %llu instructions, %zu backsteps checked\n", argv[1], static_cast<unsigned long long>(total), backs);
  return 0;
}

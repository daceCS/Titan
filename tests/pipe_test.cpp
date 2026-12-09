// SPDX-License-Identifier: GPL-2.0-or-later
// Tests for the Pipeline Simulator (src/pipeline.cpp): the stalls, forwarding and
// flushes of the textbook five-stage pipeline (Patterson and Hennessy, chapter 4),
// and the simulator fed by the GUI's tracer while a real program runs.
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

#include "assembler.h"
#include "cpu.h"
#include "pipeline.h"
#include "tools.h"

namespace {

int passed = 0, failed = 0;
#define CHECK(cond, ...)                                       \
  do {                                                         \
    if (cond) passed++;                                        \
    else {                                                     \
      failed++;                                                \
      printf("FAIL line %d: %s  ", __LINE__, #cond);           \
      printf(__VA_ARGS__);                                     \
      printf("\n");                                            \
    }                                                          \
  } while (0)

// Encodings, by hand, so these tests do not depend on the assembler.
enum { T0 = 8, T1 = 9, T2 = 10, T3 = 11, S0 = 16 };
uint32_t R(int fn, int rd, int rs, int rt) { return (rs << 21) | (rt << 16) | (rd << 11) | fn; }
uint32_t I(int op, int rt, int rs, int imm) { return (op << 26) | (rs << 21) | (rt << 16) | (imm & 0xffff); }
uint32_t add(int d, int s, int t) { return R(32, d, s, t); }
uint32_t lw(int t, int base) { return I(35, t, base, 0); }
uint32_t sw(int t, int base) { return I(43, t, base, 0); }
uint32_t beq(int s, int t, int off) { return I(4, t, s, off); }
uint32_t j(uint32_t target) { return (2u << 26) | ((target >> 2) & 0x3ffffff); }

// Runs words at consecutive addresses from 0x00400000, or at the addresses in pcs.
PipelineSim run(const std::vector<uint32_t>& words, PipeConfig cfg = {}, std::vector<uint32_t> pcs = {}, bool delay = false) {
  PipelineSim p;
  p.configure(cfg);
  for (size_t i = 0; i < words.size(); i++) p.add(pcs.empty() ? 0x00400000 + 4 * i : pcs[i], words[i], delay, nullptr);
  return p;
}
const PipelineSim::Row& row(const PipelineSim& p, size_t i) { return p.rows()[i]; }

void hazards() {
  PipeConfig noFwd;
  noFwd.forwarding = false;
  PipeConfig inEx;
  inEx.branchInId = false;

  // Five independent instructions: 5 + 4 cycles, one finishing every cycle.
  auto p = run({add(T0, S0, S0), add(T1, S0, S0), add(T2, S0, S0), add(T3, S0, S0), add(S0, S0, S0)});
  CHECK(p.cycles() == 9 && p.instructions() == 5, "cycles %llu", (unsigned long long)p.cycles());
  CHECK(row(p, 4).f == 5 && row(p, 4).e == 7, "the fifth enters IF in cycle 5");

  // add then a use of its result: forwarded from EX/MEM, no stall; without forwarding, two.
  p = run({add(T0, S0, S0), add(T1, T0, T0)});
  CHECK(row(p, 1).stall == 0 && row(p, 1).fwd.size() == 2 && row(p, 1).fwd[0].from == 1, "EX/MEM forwarding");
  p = run({add(T0, S0, S0), add(T1, T0, S0)}, noFwd);
  CHECK(row(p, 1).stall == 2 && row(p, 1).fwd.empty() && p.cycles() == 8, "no forwarding: two stalls, %u", row(p, 1).stall);
  // One instruction in between: from MEM/WB; without forwarding one stall.
  p = run({add(T0, S0, S0), add(T2, S0, S0), add(T1, T0, S0)});
  CHECK(row(p, 2).stall == 0 && row(p, 2).fwd.size() == 1 && row(p, 2).fwd[0].from == 2, "MEM/WB forwarding");
  p = run({add(T0, S0, S0), add(T2, S0, S0), add(T1, T0, S0)}, noFwd);
  CHECK(row(p, 2).stall == 1, "no forwarding, one apart: one stall, %u", row(p, 2).stall);
  // Two in between: the register file (written in the first half of WB, read in the second half of ID).
  p = run({add(T0, S0, S0), add(T2, S0, S0), add(T3, S0, S0), add(T1, T0, S0)}, noFwd);
  CHECK(row(p, 3).stall == 0 && row(p, 3).fwd.empty(), "two apart: no stall");

  // Load-use: one stall even with forwarding, then from MEM/WB.
  p = run({lw(T0, S0), add(T1, T0, S0)});
  CHECK(row(p, 1).stall == 1 && row(p, 1).loadUse && row(p, 1).fwd.size() == 1 && row(p, 1).fwd[0].from == 2, "load-use: %u",
        row(p, 1).stall);
  p = run({lw(T0, S0), add(T2, S0, S0), add(T1, T0, S0)});
  CHECK(row(p, 2).stall == 0 && !row(p, 2).loadUse, "a load one apart: no stall");
  p = run({lw(T0, S0), add(T1, T0, S0)}, noFwd);
  CHECK(row(p, 1).stall == 2, "load-use without forwarding: two stalls, %u", row(p, 1).stall);
  // Storing a value just loaded waits too (the store's data is an EX operand here).
  p = run({lw(T0, S0), sw(T0, S0)});
  CHECK(row(p, 1).stall == 1, "load then store: %u", row(p, 1).stall);
  // $zero is never a hazard.
  p = run({add(0, S0, S0), add(T1, 0, 0)});
  CHECK(row(p, 1).stall == 0 && row(p, 1).fwd.empty(), "$zero");

  // Branches decided in ID need their operands one stage earlier.
  p = run({add(T0, S0, S0), beq(T0, S0, 4), add(T1, S0, S0)});
  CHECK(row(p, 1).stall == 1 && row(p, 1).fwd.size() == 1 && row(p, 1).fwd[0].to == 1, "ALU then branch in ID: %u", row(p, 1).stall);
  p = run({lw(T0, S0), beq(T0, S0, 4), add(T1, S0, S0)});
  CHECK(row(p, 1).stall == 2, "load then branch in ID: %u", row(p, 1).stall);
  p = run({add(T0, S0, S0), beq(T0, S0, 4), add(T1, S0, S0)}, inEx);
  CHECK(row(p, 1).stall == 0, "ALU then branch in EX: %u", row(p, 1).stall);

  // Taken branch, predicted not taken: one flushed fetch when decided in ID, two in EX.
  const std::vector<uint32_t> taken = {0x00400000, 0x00400014};
  p = run({beq(S0, S0, 4), add(T1, S0, S0)}, {}, taken);
  CHECK(row(p, 1).flushed == 1 && row(p, 0).taken && row(p, 1).f == 3, "taken, ID: %u flushed", row(p, 1).flushed);
  p = run({beq(S0, S0, 4), add(T1, S0, S0)}, inEx, taken);
  CHECK(row(p, 1).flushed == 2, "taken, EX: %u", row(p, 1).flushed);
  p = run({beq(S0, T0, 4), add(T1, S0, S0)});
  CHECK(row(p, 1).flushed == 0 && !row(p, 0).taken && p.cycles() == 6, "not taken: no cost");
  // With a delay slot the slot instruction fills the bubble.
  p = run({beq(S0, S0, 4), add(T0, S0, S0), add(T1, S0, S0)}, {}, {0x00400000, 0x00400004, 0x00400014}, true);
  CHECK(row(p, 2).flushed == 0 && row(p, 0).taken && p.cycles() == 7, "delay slot, ID: %u", row(p, 2).flushed);
  p = run({beq(S0, S0, 4), add(T0, S0, S0), add(T1, S0, S0)}, inEx, {0x00400000, 0x00400004, 0x00400014}, true);
  CHECK(row(p, 2).flushed == 1, "delay slot, EX: %u", row(p, 2).flushed);
  // A jump is decided in ID.
  p = run({j(0x00400100), add(T1, S0, S0)}, inEx, {0x00400000, 0x00400100});
  CHECK(row(p, 1).flushed == 1, "jump: %u", row(p, 1).flushed);

  // Undo takes back exactly one instruction.
  p = run({lw(T0, S0), add(T1, T0, S0), beq(S0, S0, 4)});
  std::string before = p.json(10);
  p.add(0x00400020, add(T2, T1, S0), false, nullptr);
  p.undo();
  CHECK(p.json(10) == before, "undo");
  p.undo(); p.undo(); p.undo();
  CHECK(p.instructions() == 0 && p.cycles() == 0, "undo to empty");
}

// What instructions read and write.
void decoding() {
  using U = PipelineSim;
  auto u = U::decode(0x02324020);  // add $t0, $s1, $s2
  CHECK(u.ndst == 1 && u.dst[0] == 8 && u.nsrc == 2, "add");
  u = U::decode(0x8e080004);  // lw $t0, 4($s0)
  CHECK(u.load && u.ndst == 1 && u.dst[0] == 8 && u.nsrc == 1 && u.src[0] == 16, "lw");
  u = U::decode(0x02110018);  // mult $s0, $s1
  CHECK(u.ndst == 2 && u.dst[0] == U::HI && u.dst[1] == U::LO, "mult writes HI and LO");
  u = U::decode(0x00004012);  // mflo $t0
  CHECK(u.nsrc == 1 && u.src[0] == U::LO, "mflo reads LO");
  u = U::decode(0x0000000c);  // syscall
  CHECK(u.nsrc == 5 && u.ndst == 1 && u.dst[0] == 2, "syscall reads $v0, $a0-$a3");
  u = U::decode(0x46022000);  // add.s $f0, $f4, $f2
  CHECK(u.nsrc == 2 && u.src[0] == U::F0 + 4 && u.dst[0] == U::F0, "add.s");
  u = U::decode(0x46222000);  // add.d $f0, $f4, $f2
  CHECK(u.nsrc == 4 && u.ndst == 2, "add.d uses register pairs");
  u = U::decode(0x0c100000);  // jal
  CHECK(u.jump && u.ndst == 1 && u.dst[0] == 31, "jal");
  u = U::decode(0x03e00008);  // jr $ra
  CHECK(u.branch && !u.conditional && u.src[0] == 31, "jr");
}

// Fed by the tracer: every instruction a real program runs.
void traced() {
  const char* src =
      ".data\nv: .word 5\n.text\nmain:\n la $s0, v\n li $t1, 3\nloop:\n lw $t0, 0($s0)\n add $t0, $t0, $t1\n sw $t0, 0($s0)\n"
      " addi $t1, $t1, -1\n bnez $t1, loop\n li $v0, 10\n syscall\n";
  { std::ofstream("build/pipe_test.asm") << src; }
  AssemblerOptions o;
  Program prog = assemble({"build/pipe_test.asm"}, o);
  CHECK(prog.errors.empty(), "assembles");
  for (bool delay : {false, true}) {
    CPU c;
    c.delayedBranching = delay;
    for (const auto& w : prog.text) c.mem.w32(w.addr, w.word);
    for (const auto& ch : prog.data) c.mem.writeBytes(ch.addr, ch.bytes.data(), ch.bytes.size());
    c.textEnd = prog.textEnd;
    c.pc = layout::TEXT_BASE;
    Tracer t;
    t.backstep = true;
    t.pipe = true;
    t.run(c, -1, false);
    const PipelineSim& p = t.pipeline;
    CHECK(p.instructions() == c.steps, "%s: one row per instruction (%llu, %llu)", delay ? "delay" : "no delay",
          (unsigned long long)p.instructions(), (unsigned long long)c.steps);
    std::string js = p.json(50);
    // Three load-use stalls (lw then add) and two taken branches back to loop.
    CHECK(js.find("\"loadUse\":3") != std::string::npos, "load-use stalls: %s", js.substr(0, 200).c_str());
    CHECK(js.find("\"taken\":2,") != std::string::npos, "taken branches: %s", js.substr(0, 200).c_str());
    // Backstepping takes rows back off.
    t.stepBack(c);
    t.stepBack(c);
    CHECK(p.instructions() == c.steps, "after backstepping (%llu, %llu)", (unsigned long long)p.instructions(),
          (unsigned long long)c.steps);
  }
}

}  // namespace

int main() {
  hazards();
  decoding();
  traced();
  printf("pipeline tests: %d passed, %d failed\n", passed, failed);
  return failed ? 1 : 0;
}

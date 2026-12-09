// SPDX-License-Identifier: GPL-2.0-or-later
// Tests for the Target interface and the non-MIPS targets: RISC-V encodings against the
// spec, Capstone round trips, breakpoints and stepping, literal pools, error reporting.
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "rv32asm.h"
#include "target.h"

static int passed = 0, failed = 0;
#define CHECK(cond, ...)                                  \
  do {                                                    \
    if (cond) {                                           \
      passed++;                                           \
    } else {                                              \
      failed++;                                           \
      printf("FAIL line %d: %s  ", __LINE__, #cond);      \
      printf(__VA_ARGS__);                                \
      printf("\n");                                       \
    }                                                     \
  } while (0)

static Program build(Target& t, const std::string& src) {
  std::map<std::string, std::string> m{{"t.asm", src}};
  AssemblerOptions o;
  return t.assemble({"t.asm"}, o, &m);
}

static std::string errs(const Program& p) {
  std::string s;
  for (auto& e : p.errors) s += e + "; ";
  return s;
}

static void rvEncodings() {
  struct C { const char* stmt; uint32_t addr; std::vector<uint32_t> words; };
  // Words from the RISC-V unprivileged specification and the GNU assembler.
  const C cases[] = {
      {"addi x1, x0, 1", 0, {0x00100093}},
      {"add a0, a1, a2", 0, {0x00c58533}},
      {"sub a0, a1, a2", 0, {0x40c58533}},
      {"mul a0, a1, a2", 0, {0x02c58533}},
      {"lw a0, 4(sp)", 0, {0x00412503}},
      {"sw a0, 8(sp)", 0, {0x00a12423}},
      {"lui a0, 0x12345", 0, {0x12345537}},
      {"srai a0, a0, 3", 0, {0x40355513}},
      {"ecall", 0, {0x00000073}},
      {"ebreak", 0, {0x00100073}},
      {"ret", 0, {0x00008067}},
      {"nop", 0, {0x00000013}},
      {"mv a0, a1", 0, {0x00058513}},
      {"li a0, 0x12345678", 0, {0x12345537, 0x67850513}},
      {"li a0, -1", 0, {0xfff00513}},
      {"jal x0, 8", 0, {0x0080006f}},
      {"beq a0, a1, 16", 0, {0x00b50863}},
      {"bne a0, zero, 8", 0x10, {0xfe051ce3}},
  };
  for (const auto& c : cases) {
    std::vector<uint8_t> out;
    std::string err;
    SymbolResolver none = [](const std::string&, uint64_t&) { return false; };
    bool ok = rv32Encode(c.stmt, c.addr, none, out, err);
    std::vector<uint32_t> got;
    for (size_t i = 0; i + 3 < out.size(); i += 4)
      got.push_back(out[i] | (out[i + 1] << 8) | (out[i + 2] << 16) | (static_cast<uint32_t>(out[i + 3]) << 24));
    CHECK(ok && got == c.words, "%s -> %08x (want %08x) %s", c.stmt, got.empty() ? 0 : got[0], c.words[0], err.c_str());
  }
  // Out-of-range immediates and branches are errors, not silent truncation.
  std::vector<uint8_t> out;
  std::string err;
  SymbolResolver none = [](const std::string&, uint64_t&) { return false; };
  CHECK(!rv32Encode("addi a0, a0, 4096", 0, none, out, err), "12-bit overflow accepted");
  out.clear();
  CHECK(!rv32Encode("beq a0, a1, 8192", 0, none, out, err), "branch range accepted");
  out.clear();
  CHECK(!rv32Encode("add a0, a1", 0, none, out, err), "missing operand accepted");
  out.clear();
  CHECK(!rv32Encode("frobnicate a0", 0, none, out, err), "unknown mnemonic accepted");
}

// Assemble, then check that Capstone reads back the instructions we meant.
static void roundTrip(const char* id, const std::vector<std::pair<std::string, std::string>>& lines) {
  auto t = makeTarget(id);
  CHECK(t != nullptr, "target %s missing", id);
  if (!t) return;
  std::string src = "main:\n";
  for (auto& l : lines) src += "  " + l.first + "\n";
  Program p = build(*t, src);
  CHECK(p.errors.empty(), "%s: %s", id, errs(p).c_str());
  CHECK(p.text.size() == lines.size(), "%s: %zu instructions, want %zu", id, p.text.size(), lines.size());
  for (size_t i = 0; i < p.text.size() && i < lines.size(); i++) {
    std::string d = t->disassemble(p.text[i]);
    CHECK(d == lines[i].second, "%s: '%s' disassembles as '%s' (want '%s')", id, lines[i].first.c_str(), d.c_str(),
          lines[i].second.c_str());
  }
}

static void breakpointsAndSteps() {
  const char* src =
      "main:\n  movs r0, #1\n  movs r1, #2\n  adds r2, r0, r1\n  movs r3, #9\n  movs r7, #10\n  svc #0\n";
  auto t = makeTarget("thumb");
  Program p = build(*t, src);
  CHECK(p.errors.empty(), "%s", errs(p).c_str());
  LoadOptions lo;
  t->load(p, lo);
  int r2 = t->findReg("r2"), r3 = t->findReg("r3"), r0 = t->findReg("r0");
  CHECK(r2 >= 0 && r3 >= 0 && r0 >= 0, "register lookup");
  uint32_t bpAddr = p.text[2].addr;  // adds r2, r0, r1
  t->setBreakpoints({bpAddr});
  StopReason why = t->run(-1);
  CHECK(why == StopReason::Breakpoint, "stop reason %d", static_cast<int>(why));
  CHECK(t->pc() == bpAddr, "pc %x want %x", t->pc(), bpAddr);
  CHECK(t->steps() == 2, "steps %llu", static_cast<unsigned long long>(t->steps()));
  CHECK(t->reg(r2) == 0, "instruction at a breakpoint must not have run (r2=%llu)", static_cast<unsigned long long>(t->reg(r2)));
  CHECK(t->reg(r0) == 1, "earlier instructions ran");
  why = t->run(-1, true);  // resume: the breakpoint at the start pc is skipped
  CHECK(why == StopReason::Exit, "resume reached %d", static_cast<int>(why));
  CHECK(t->reg(r2) == 3 && t->reg(r3) == 9, "final state r2=%llu r3=%llu", static_cast<unsigned long long>(t->reg(r2)),
        static_cast<unsigned long long>(t->reg(r3)));
  uint64_t total = t->steps();

  // The same program one instruction at a time ends in the same state.
  t->load(p, lo);
  t->setBreakpoints({});
  int guard = 0;
  while (guard++ < 100) {
    StopReason s = t->run(static_cast<int64_t>(t->steps()) + 1);
    if (s != StopReason::MaxSteps) { CHECK(s == StopReason::Exit, "single-step ended with %d", static_cast<int>(s)); break; }
  }
  CHECK(t->steps() == total, "stepped %llu vs %llu", static_cast<unsigned long long>(t->steps()), static_cast<unsigned long long>(total));
  CHECK(t->reg(r2) == 3 && t->reg(r3) == 9, "stepped final state");

  // Falling off the end of the code is reported, not run into the weeds.
  auto d = makeTarget("rv32");
  Program q = build(*d, "main:\n  li a0, 1\n  li a1, 2\n");
  d->load(q, lo);
  CHECK(d->run(-1) == StopReason::DropOff, "drop off");
  CHECK(d->reg(d->findReg("a1")) == 2, "ran to the end");
}

static void errorsAndPools() {
  auto t = makeTarget("thumb");
  Program p = build(*t, "main:\n  b nowhere\n");
  CHECK(!p.errors.empty() && errs(p).find("t.asm line 2") != std::string::npos, "undefined label: %s", errs(p).c_str());
  p = build(*t, "main:\n  frob r0, r1\n");
  CHECK(!p.errors.empty(), "unknown mnemonic accepted");
  // A Thumb literal load reaches 1020 bytes: 600 bytes of code is fine, 2000 is not.
  std::string ok = "main:\n  ldr r0, =0x12345678\n", far = ok;
  for (int i = 0; i < 300; i++) ok += "  nop\n";
  for (int i = 0; i < 1000; i++) far += "  nop\n";
  CHECK(build(*t, ok).errors.empty(), "near pool: %s", errs(build(*t, ok)).c_str());
  Program f = build(*t, far);
  CHECK(!f.errors.empty() && errs(f).find("literal pool") != std::string::npos, "far pool: %s", errs(f).c_str());
  // ... unless .ltorg places one closer.
  std::string moved = "main:\n  ldr r0, =0x12345678\n  b skip\n.ltorg\nskip:\n";
  for (int i = 0; i < 1000; i++) moved += "  nop\n";
  CHECK(build(*t, moved).errors.empty(), "ltorg: %s", errs(build(*t, moved)).c_str());
  // The literal really is loaded.
  Program q = build(*t, "main:\n  ldr r5, =0xdeadbeef\n  movs r7, #10\n  svc #0\n");
  LoadOptions lo;
  t->load(q, lo);
  CHECK(t->run(-1) == StopReason::Exit && t->reg(t->findReg("r5")) == 0xdeadbeef, "literal value");

  // Stores to flash fail with a message, and the board refuses jumps into unmapped space.
  auto pico = makeTarget("rp2040");
  Program s = build(*pico, "main:\n  ldr r0, =0x10000000\n  movs r1, #1\n  str r1, [r0]\n");
  pico->load(s, lo);
  CHECK(pico->run(-1) == StopReason::Error, "flash write must fail");
  CHECK(pico->errorMessage().find("read-only") != std::string::npos, "message: %s", pico->errorMessage().c_str());
  Program u = build(*pico, "main:\n  ldr r0, =0x50000000\n  ldr r1, [r0]\n");
  pico->load(u, lo);
  CHECK(pico->run(-1) == StopReason::Error && pico->errorMessage().find("unmapped") != std::string::npos, "unmapped read: %s",
        pico->errorMessage().c_str());
}

static void registry() {
  CHECK(makeTarget("nonsense") == nullptr, "unknown target");
  CHECK(makeTarget("mips") != nullptr, "mips");
  CHECK(detectTarget("# a program\n# target: rv32\nmain:\n") == "rv32", "detect");
  CHECK(detectTarget("; Target: X86\n") == "x86", "detect case");
  CHECK(detectTarget("main:\n  li a0, 1\n") == "", "no marker");
  CHECK(detectTarget("# target: martian\n") == "", "unknown id");
  CHECK(detectTarget("li a0, 1  # target: rv32\n") == "rv32", "trailing comment");
  auto infos = listTargets();
  std::map<std::string, int> seen;
  for (auto& i : infos) {
    seen[i.id]++;
    CHECK(!i.board.regions.empty() || i.id == "mips", "%s has no memory regions", i.id.c_str());
  }
  for (auto& kv : seen) CHECK(kv.second == 1, "duplicate target id %s", kv.first.c_str());
  // Register names resolve both ways on every target.
  for (auto& i : infos) {
    auto t = makeTarget(i.id);
    for (size_t r = 0; r < t->registers().size(); r++)
      CHECK(t->findReg(t->registers()[r].name) == static_cast<int>(r), "%s: register %s", i.id.c_str(),
            t->registers()[r].name.c_str());
  }
}

// Boards enforce their chip's memory and instruction set; the instruction-set targets do not.
static void boardLimits() {
  auto has = [](const std::string& s, const char* part) { return s.find(part) != std::string::npos; };
  auto runErr = [](const char* id, const std::string& src, StopReason* why = nullptr) {
    auto t = makeTarget(id);
    Program p = build(*t, src);
    if (!p.errors.empty()) return std::string("assembly: ") + p.errors[0];
    LoadOptions lo;
    t->load(p, lo);
    StopReason r = t->run(1000000);
    if (why) *why = r;
    return r == StopReason::Error ? t->errorMessage() : std::string("ok");
  };
  // Kinds and order: MIPS, the boards, then the instruction sets.
  int last = 0;
  for (auto& i : listTargets()) {
    int k = static_cast<int>(i.kind);
    CHECK(k >= last, "%s listed out of order", i.id.c_str());
    last = k;
  }
  CHECK(makeTarget("rp2040")->info().kind == TargetKind::Board, "rp2040 is a board");
  CHECK(makeTarget("thumb")->info().kind == TargetKind::Isa, "thumb is an instruction set");

  // Instruction sets, at assembly time.
  std::string e = runErr("rp2040", "main:\n movs r0, #1\n movw r1, #5\n");
  CHECK(has(e, "line 3") && has(e, "movw") && has(e, "Cortex-M0+"), "rp2040 movw: %s", e.c_str());
  e = runErr("rp2040", "main:\n cbz r0, main\n");
  CHECK(has(e, "cbz"), "rp2040 cbz: %s", e.c_str());
  e = runErr("stm32f1", "main:\n qadd r0, r1, r2\n");
  CHECK(has(e, "qadd") && has(e, "Cortex-M3"), "stm32f1 DSP: %s", e.c_str());
  e = runErr("stm32f1", "main:\n vmov s0, r1\n");
  CHECK(has(e, "vmov"), "stm32f1 FPU: %s", e.c_str());
  e = runErr("pi-zero", "main:\n movw r0, #1\n");
  CHECK(has(e, "movw") && has(e, "ARM1176"), "pi-zero movw: %s", e.c_str());
  // ... and allowed without a board.
  CHECK(runErr("thumb", "main:\n movw r0, #1\n ubfx r0, r0, #0, #1\n movs r7, #10\n svc #0\n") == "ok", "thumb movw");
  CHECK(runErr("stm32f1", "main:\n movw r0, #1\n ubfx r0, r0, #0, #1\n movs r7, #10\n svc #0\n") == "ok", "stm32f1 movw");
  CHECK(runErr("arm", "main:\n movw r0, #1\n mov r7, #10\n svc #0\n") == "ok", "arm movw");

  // An instruction the chip lacks, hidden in data, is stopped when it runs.
  StopReason why = StopReason::Exit;
  e = runErr("rp2040", "main:\n b x\n.align 2\nx: .word 0x0001f240\n", &why);
  CHECK(why == StopReason::Error && has(e, "illegal instruction") && has(e, "movw"), "rp2040 hidden movw: %s", e.c_str());
  // CPU exceptions are errors, not service calls.
  e = runErr("pi4", "main:\n mov x8, #10\n .word 0\n");
  CHECK(has(e, "illegal instruction") && has(e, "Cortex-A72"), "pi4 udf: %s", e.c_str());
  e = runErr("aarch64", "main:\n mov x8, #10\n .word 0\n");
  CHECK(has(e, "illegal instruction"), "aarch64 udf: %s", e.c_str());
  e = runErr("rv32", "main:\n li a7, 10\n .word 0\n");
  CHECK(has(e, "illegal instruction"), "rv32 illegal: %s", e.c_str());
  e = runErr("x86", "main:\n mov eax, 10\n ud2\n");
  CHECK(has(e, "illegal instruction"), "x86 ud2: %s", e.c_str());

  // Memory: what does not fit is refused when assembled...
  e = runErr("rp2040", "main:\n movs r7, #10\n svc #0\n.space 2100000\n movs r0, #1\n");
  CHECK(has(e, "line 5") && has(e, "does not fit") && has(e, "2 MB"), "rp2040 code size: %s", e.c_str());
  e = runErr("stm32f1", ".data\nbuf: .space 70000\n.text\nmain:\n movs r7, #10\n svc #0\n");
  CHECK(has(e, "data does not fit") && has(e, "64 KB"), "stm32f1 data size: %s", e.c_str());
  CHECK(runErr("thumb", ".data\nbuf: .space 70000\n.text\nmain:\n movs r7, #10\n svc #0\n") == "ok", "thumb big data");
  // ... and the chip's memory map holds at run time.
  e = runErr("pi-zero", "main:\n ldr r0, =0x30000000\n str r0, [r0]\n");
  CHECK(has(e, "unmapped"), "pi-zero past RAM: %s", e.c_str());
  CHECK(runErr("arm", "main:\n ldr r0, =0x30000000\n str r0, [r0]\n mov r7, #10\n svc #0\n") == "ok", "arm 1 GiB");
  e = runErr("esp32c3", ".data\nd: .word 0x13\n.text\nmain:\n la t0, d\n jr t0\n");
  CHECK(has(e, "non-executable"), "esp32c3 DRAM fetch: %s", e.c_str());
  CHECK(runErr("rp2040", "main:\n ldr r0, =0xE000E010\n str r0, [r0]\n movs r7, #10\n svc #0\n") == "ok", "rp2040 PPB");
}

int main() {
  rvEncodings();
  roundTrip("rv32", {{"addi a0, a0, 1", "addi a0, a0, 1"}, {"lw a1, 8(sp)", "lw a1, 8(sp)"}, {"mul a2, a0, a1", "mul a2, a0, a1"},
                     {"ret", "ret"}});
  roundTrip("thumb", {{"movs r0, #200", "movs r0, #0xc8"}, {"adds r1, r0, r0", "adds r1, r0, r0"}, {"bx lr", "bx lr"}});
  roundTrip("arm", {{"add r0, r1, r2", "add r0, r1, r2"}, {"mov r0, #10", "mov r0, #0xa"}, {"bx lr", "bx lr"}});
  roundTrip("aarch64", {{"add x0, x1, x2", "add x0, x1, x2"}, {"mov x0, #10", "mov x0, #0xa"}, {"ret", "ret"}});
  roundTrip("x86", {{"mov eax, 10", "mov eax, 0xa"}, {"add eax, ebx", "add eax, ebx"}, {"ret", "ret"}});
  breakpointsAndSteps();
  errorsAndPools();
  registry();
  boardLimits();
  printf("target tests: %d passed, %d failed\n", passed, failed);
  return failed ? 1 : 0;
}

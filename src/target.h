// SPDX-License-Identifier: GPL-2.0-or-later
// A Target is one simulated machine: an instruction set (assembler, disassembler,
// CPU core) plus the board around it (memory map, clock, peripherals). The IDE,
// the command line and the MCP server talk to a Target and never to a particular
// CPU class, so a new architecture or board is a new Target and nothing else.
//
// Limits of this first version (to lift when the second ISA arrives):
//  - Addresses are 32-bit (a 64-bit target uses the low 4 GiB).
#pragma once
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

#include "assembler.h"
#include "cpu.h"  // StopReason, SimException
#include "syscalls.h"  // IoHooks

// One register as shown in the register panel and addressable by number.
struct RegInfo {
  std::string name;   // "$t0", "r0", "pc"
  int bits;           // 8, 16, 32 or 64
  std::string group;  // "general", "special", "float", ...
};

// A range of the address space. Only these ranges exist: any other access faults, as does
// a write to a read-only range or an instruction fetch from a non-executable one.
struct MemRegion {
  std::string name;  // "RAM", "Flash", "GPIO"
  uint32_t base, size;
  bool read, write, exec;
};

struct Board {
  std::string id, name, description;
  uint32_t clockHz = 0;  // 0: not modelled
  std::vector<MemRegion> regions;
};

// What a target models:
//  - Mips:  MARS's machine (its memory map and syscalls).
//  - Board: a real chip or board. Its memory (sizes, read-only flash, no-execute RAM) and its
//           CPU's instruction set are enforced: a program that does not fit, or uses an
//           instruction the chip lacks, is refused when assembled and stopped when run.
//  - Isa:   the instruction set alone, without a board's limits: 1 GiB of memory that can be
//           read, written and executed, and every instruction the emulator supports.
enum class TargetKind { Mips, Board, Isa };

struct TargetInfo {
  std::string id;    // "mips", "rp2040", "rv32"
  TargetKind kind = TargetKind::Mips;
  std::string source;  // the board file it came from; "" when built in
  std::string name;  // "MIPS32 (MARS-compatible)"
  std::string isa;
  bool littleEndian = true;
  Board board;
};

struct LoadOptions {
  bool delayedBranching = false;
  bool selfModifyingCode = false;
  bool fuse = true;      // optional speed-ups that keep results identical
  bool startMain = true;  // start at the `main` label when there is one
  std::vector<std::string> args;
};

class Target {
 public:
  virtual ~Target() = default;
  virtual const TargetInfo& info() const = 0;

  // Assembling needs no machine, so it is available before load().
  virtual Program assemble(const std::vector<std::string>& files, const AssemblerOptions& opts,
                           const std::map<std::string, std::string>* sources = nullptr) = 0;
  virtual std::string disassemble(const AssembledWord& w) const = 0;

  // Builds a fresh machine with the program loaded and pc at the entry point.
  virtual void load(const Program& prog, const LoadOptions& opts) = 0;

  // Runs until the program ends, an error, a breakpoint, or `steps()` reaches
  // maxSteps (-1: no limit).
  virtual StopReason run(int64_t maxSteps, bool skipBreakpointAtStart = true) = 0;
  virtual void setBreakpoints(const std::unordered_set<uint32_t>& bps) = 0;
  virtual void flushIo() = 0;
  // Console and keyboard redirection (the IDE). Without it a target uses stdin and stdout.
  // Survives load(); the pointer must outlive the target.
  virtual void setIoHooks(IoHooks* hooks) = 0;

  virtual uint32_t pc() const = 0;
  virtual uint64_t steps() const = 0;
  virtual int exitCode() const = 0;
  virtual const std::string& errorMessage() const = 0;
  virtual uint32_t errorPc() const = 0;

  // Registers are addressed by position in registers().
  virtual const std::vector<RegInfo>& registers() const = 0;
  virtual uint64_t reg(int i) const = 0;
  virtual bool setReg(int i, uint64_t v) = 0;
  // Index of a register by (lower-case) name or number, -1 if none.
  virtual int findReg(const std::string& name) const = 0;

  virtual uint32_t read32(uint32_t addr) const = 0;
  virtual void readBytes(uint32_t addr, void* dst, size_t n) const = 0;
};

// Registry. Targets register themselves in target.cpp.
std::vector<TargetInfo> listTargets();  // MIPS, then the boards, then the instruction sets
const char* targetKindName(TargetKind k);  // "mips", "board", "isa"

// Board files: boards described in JSON (README.md, "Board files"), built on one of the
// instruction-set targets. They are read from boardDirs(): ~/.titan/boards, then the
// current folder's boards/. Loaded boards appear in listTargets() and makeTarget().
std::vector<std::string> boardDirs();
// Reads every *.json in boardDirs(), replacing the boards read before. Returns the
// problems found, as "file: what is wrong"; a file with a problem is skipped.
std::vector<std::string> reloadBoardFiles();
// A target (built in or from a file) as a board file, to start a new one from; "" for none.
std::string boardFileJson(const std::string& id);
// What a board file can name, for the IDE's board form: each base with its CPUs and features.
std::string boardOptionsJson();
// Checks a board file and writes it as <id>.json into ~/.titan/boards (or the current
// folder's boards/ when inFolder), then reloads. replaceId: the board being edited, whose
// file is replaced. Returns "" or what is wrong.
std::string saveBoardFile(const std::string& text, bool inFolder, const std::string& replaceId, std::string* savedPath);
std::string deleteBoardFile(const std::string& id);  // a board from a file; "" or the error
// Checks a board file's text without loading it. Returns "" (and, in summary, the board as
// Titan reads it) or what is wrong.
std::string checkBoardFile(const std::string& text, std::string* summary);
std::unique_ptr<Target> makeTarget(const std::string& id);  // nullptr if unknown
constexpr const char* kDefaultTarget = "mips";
// A `target: <id>` comment in the first lines of a source file selects its machine.
// Returns "" when there is none (or the id is not an available target).
std::string detectTarget(const std::string& source);

// Titan command line: a MARS-compatible "java -jar Mars.jar ..." replacement.
#include <sys/stat.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include "assembler.h"
#include "cpu.h"
#include "gui.h"
#include "mcp.h"
#include "syscalls.h"
#ifdef _WIN32
#include "hello_asm.h"  // examples/hello.asm, embedded at build time
#endif

namespace {

void usage() {
  fprintf(stderr,
R"(Titan - a MARS-compatible MIPS assembler, simulator and IDE in C++

Usage: titan [options] program.asm [more.asm ...] [pa arg1 arg2 ...]
       titan gui [port] [file.asm] [--no-open]   (MARS-style IDE in the browser)
       titan mcp                                 (MCP server for Claude Code, Codex and
                                                 other agents; uses the open IDE if any)
       (on Windows, starting titan.exe with no arguments opens the IDE)

Options (MARS spelling; a leading '-' is also accepted):
  a          assemble only, do not simulate
  ae<n>      exit with code n if assembly fails (default 1)
  se<n>      exit with code n if the simulation ends with an error (default 1)
  db         enable delayed branching
  smc        allow self-modifying code (stores to the text segment)
  sm         start execution at the statement labeled "main"
  np         disallow pseudo-instructions
  we         treat assembler warnings as errors
  nc         do not print the banner
  ic         print the number of instructions executed
  stats      print instruction count, run time and MIPS rate to stderr
  nofuse     execute every instruction separately (no fused lw/lb/madd steps;
             same results, slower; for checking the interpreter)
  <n>        stop after at most n instructions
  $reg       print register(s) when the program ends, e.g. $t0 $v0 $f12 $hi $lo $pc
  hex | dec  register display format (default hex)
  dump <segment> <HexText|BinaryText|Binary> <file>
             write a memory range after assembly: .text, .data, .ktext,
             .kdata, or a range like 0x10010000-0x10010100
  me         send messages (errors, warnings) to stderr (always on here)
  pa         everything after this is passed to the program in $a0/$a1
  h          show this help

Memory: MARS layout (.text 0x00400000, .data 0x10010000, heap 0x10040000,
$sp 0x7fffeffc), except the heap may grow to ~1.7 GiB instead of 4 MiB.
)");
}

std::string lower(std::string s) {
  for (auto& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
  return s;
}

bool fileExists(const std::string& p) {
  struct stat st;
  return stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

int regNumber(const std::string& name, bool& isFloat) {
  static const char* names[] = {"zero", "at", "v0", "v1", "a0", "a1", "a2", "a3", "t0", "t1", "t2",
                                "t3",   "t4", "t5", "t6", "t7", "s0", "s1", "s2", "s3", "s4", "s5",
                                "s6",   "s7", "t8", "t9", "k0", "k1", "gp", "sp", "fp", "ra"};
  std::string n = name.substr(1);
  isFloat = false;
  if (n.size() >= 2 && n[0] == 'f' && n != "fp" && isdigit(static_cast<unsigned char>(n[1]))) {
    isFloat = true;
    int v = atoi(n.c_str() + 1);
    return v >= 0 && v < 32 ? v : -1;
  }
  if (!n.empty() && isdigit(static_cast<unsigned char>(n[0]))) {
    int v = atoi(n.c_str());
    return v >= 0 && v < 32 ? v : -1;
  }
  for (int i = 0; i < 32; i++)
    if (n == names[i]) return i;
  if (n == "hi") return 32;
  if (n == "lo") return 33;
  if (n == "pc") return 34;
  return -1;
}

struct DumpReq {
  std::string segment, format, file;
};

bool doDump(const DumpReq& d, CPU& cpu, const Program& prog) {
  uint32_t lo, hi;
  std::string seg = lower(d.segment);
  if (seg == ".text") { lo = layout::TEXT_BASE; hi = prog.textEnd; }
  else if (seg == ".ktext") { lo = layout::KTEXT_BASE; hi = prog.ktextEnd; }
  else if (seg == ".data") {
    lo = layout::DATA_BASE;
    hi = lo;
    for (const auto& ch : prog.data)
      if (ch.addr >= layout::DATA_BASE && ch.addr < layout::HEAP_BASE)
        hi = std::max<uint32_t>(hi, ch.addr + static_cast<uint32_t>(ch.bytes.size()));
    hi = (hi + 3) & ~3u;
  } else if (seg == ".kdata") {
    lo = layout::KDATA_BASE;
    hi = lo;
    for (const auto& ch : prog.data)
      if (ch.addr >= layout::KDATA_BASE && ch.addr < layout::MMIO_BASE)
        hi = std::max<uint32_t>(hi, ch.addr + static_cast<uint32_t>(ch.bytes.size()));
    hi = (hi + 3) & ~3u;
  } else {
    size_t dash = seg.find('-');
    if (dash == std::string::npos) return false;
    lo = static_cast<uint32_t>(strtoul(seg.substr(0, dash).c_str(), nullptr, 0));
    hi = static_cast<uint32_t>(strtoul(seg.substr(dash + 1).c_str(), nullptr, 0));
  }
  FILE* f = fopen(d.file.c_str(), "wb");
  if (!f) return false;
  std::string fmt = lower(d.format);
  for (uint32_t a = lo; a < hi; a += 4) {
    uint32_t w = cpu.mem.r32(a);
    if (fmt == "hextext") {
      fprintf(f, "%08x\n", w);
    } else if (fmt == "binarytext") {
      for (int i = 31; i >= 0; i--) fputc(((w >> i) & 1) ? '1' : '0', f);
      fputc('\n', f);
    } else {
      fwrite(&w, 4, 1, f);
    }
  }
  fclose(f);
  return true;
}

#ifdef _WIN32
// Started with no arguments (double-clicked in Explorer): open the IDE in the
// browser, with %USERPROFILE%\Documents\Titan as the workspace and an example
// program in it the first time.
int runWindowsApp() {
  const char* home = getenv("USERPROFILE");
  std::string dir = std::string(home ? home : ".") + "\\Documents";
  _mkdir(dir.c_str());
  {  // Documents\Titan; an existing Documents\MIPS from before the rename is kept in use
    struct stat st0;
    std::string old = dir + "\\MIPS";
    if (stat((dir + "\\Titan").c_str(), &st0) != 0 && stat(old.c_str(), &st0) == 0 && (st0.st_mode & S_IFDIR)) dir = old;
    else dir += "\\Titan";
  }
  _mkdir(dir.c_str());
  if (_chdir(dir.c_str()) != 0) {
    fprintf(stderr, "cannot open the workspace folder %s\n", dir.c_str());
    return 1;
  }
  struct stat st;
  if (stat("hello.asm", &st) != 0) {
    FILE* f = fopen("hello.asm", "wb");
    if (f) {
      fwrite(hello_asm, 1, hello_asm_len, f);
      fclose(f);
    }
  }
  SetConsoleTitleA("Titan");
  printf("Titan  (workspace: %s)\n", dir.c_str());
  return runGui(0, "hello.asm", true);
}
#endif

}  // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
  // Programs print "\n" line endings exactly as on macOS and Linux, and UTF-8 text.
  _setmode(_fileno(stdout), _O_BINARY);
  _setmode(_fileno(stderr), _O_BINARY);
  SetConsoleOutputCP(CP_UTF8);
  if (argc == 1) return runWindowsApp();
#endif
  std::vector<std::string> files, progArgs, regsToShow;
  std::vector<DumpReq> dumps;
  bool assembleOnly = false, banner = true, showIc = false, showStats = false, startMain = false;
  bool hexDisplay = true;
  int asmErrCode = 1, simErrCode = 1;
  int64_t maxSteps = -1;
  AssemblerOptions aopts;
  bool delayed = false, smc = false, nofuse = false;

  if (argc >= 2 && lower(argv[1]) == "mcp") return runMcp();

  if (argc >= 2 && lower(argv[1]) == "gui") {
    int port = 0;  // auto: first free port from 8765
    bool openBrowser = true;
    std::string file;
    for (int i = 2; i < argc; i++) {
      std::string a = argv[i];
      if (a == "--no-open" || a == "no-open") openBrowser = false;
      else if (!a.empty() && a.find_first_not_of("0123456789") == std::string::npos) port = atoi(a.c_str());
      else file = a;
    }
    return runGui(port, file, openBrowser);
  }

  for (int i = 1; i < argc; i++) {
    std::string raw = argv[i];
    std::string a = lower(raw);
    if (a.size() > 1 && a[0] == '-' && a[1] != '-') a = a.substr(1);
    else if (a.size() > 2 && a[0] == '-' && a[1] == '-') a = a.substr(2);
    if (a == "pa") {
      for (int j = i + 1; j < argc; j++) progArgs.push_back(argv[j]);
      break;
    }
    if (a == "h" || a == "help") { usage(); return 0; }
    if (a == "a") { assembleOnly = true; continue; }
    if (a == "nc") { banner = false; continue; }
    if (a == "ic") { showIc = true; continue; }
    if (a == "stats") { showStats = true; continue; }
    if (a == "sm") { startMain = true; continue; }
    if (a == "db") { delayed = true; continue; }
    if (a == "smc") { smc = true; continue; }
    if (a == "nofuse") { nofuse = true; continue; }
    if (a == "we") { aopts.warningsAreErrors = true; continue; }
    if (a == "np" || a == "ne") { aopts.allowPseudo = false; continue; }
    if (a == "me" || a == "b") continue;
    if (a == "hex") { hexDisplay = true; continue; }
    if (a == "dec") { hexDisplay = false; continue; }
    if (a == "dump") {
      if (i + 3 >= argc) { fprintf(stderr, "dump requires <segment> <format> <file>\n"); return 1; }
      dumps.push_back({argv[i + 1], argv[i + 2], argv[i + 3]});
      i += 3;
      continue;
    }
    if (a.rfind("ae", 0) == 0 && a.size() > 2 && isdigit(static_cast<unsigned char>(a[2]))) { asmErrCode = atoi(a.c_str() + 2); continue; }
    if (a.rfind("se", 0) == 0 && a.size() > 2 && isdigit(static_cast<unsigned char>(a[2]))) { simErrCode = atoi(a.c_str() + 2); continue; }
    if (!a.empty() && a.find_first_not_of("0123456789") == std::string::npos) {
      maxSteps = atoll(a.c_str());
      continue;
    }
    if (!raw.empty() && raw[0] == '$') {
      regsToShow.push_back(lower(raw));
      continue;
    }
    if (fileExists(raw)) {
      files.push_back(raw);
      continue;
    }
    fprintf(stderr, "Unrecognized option or missing file: %s\n", raw.c_str());
    usage();
    return 1;
  }

  if (banner) printf("Titan 1.0  MARS-compatible MIPS simulator (C++)\n\n");
  if (files.empty()) {
    usage();
    return 1;
  }

  aopts.delayedBranching = delayed;
  Program prog = assemble(files, aopts);
  for (const auto& w : prog.warnings) fprintf(stderr, "%s\n", w.c_str());
  if (!prog.errors.empty()) {
    for (const auto& e : prog.errors) fprintf(stderr, "%s\n", e.c_str());
    fprintf(stderr, "Processing terminated due to errors.\n");
    return asmErrCode;
  }

  CPU cpu;
  cpu.delayedBranching = delayed;
  cpu.selfModifyingCode = smc;
  cpu.fuse = !nofuse;
  for (const auto& w : prog.text) cpu.mem.w32(w.addr, w.word);
  for (const auto& ch : prog.data) cpu.mem.writeBytes(ch.addr, ch.bytes.data(), ch.bytes.size());
  cpu.textEnd = prog.textEnd;
  cpu.ktextEnd = prog.ktextEnd;
  cpu.pc = layout::TEXT_BASE;
  if (startMain) {
    uint32_t m;
    if (prog.lookup("main", m)) cpu.pc = m;
  }

  for (const auto& d : dumps) {
    if (!doDump(d, cpu, prog)) {
      fprintf(stderr, "dump failed: %s %s %s\n", d.segment.c_str(), d.format.c_str(), d.file.c_str());
      return 1;
    }
  }
  if (assembleOnly) return 0;

  if (!progArgs.empty()) cpu.setProgramArgs(progArgs);

  auto t0 = std::chrono::steady_clock::now();
  StopReason why = cpu.run(maxSteps);
  auto t1 = std::chrono::steady_clock::now();
  cpu.sys().flush();

  int rc = cpu.exitCode;
  switch (why) {
    case StopReason::Exit:
    case StopReason::Breakpoint:  // no breakpoints from the command line
      break;
    case StopReason::DropOff:
      printf("\nProgram terminated by dropping off the bottom.\n");
      break;
    case StopReason::MaxSteps:
      printf("\nProgram terminated when maximum step limit %lld reached.\n", static_cast<long long>(maxSteps));
      break;
    case StopReason::Error: {
      std::string where = prog.describe(cpu.errorPc);
      fprintf(stderr, "\nError in %s: Runtime exception at 0x%08x: %s\n",
              where.empty() ? "(unknown)" : where.c_str(), cpu.errorPc, cpu.errorMessage.c_str());
      fprintf(stderr, "Processing terminated due to errors.\n");
      rc = simErrCode;
      break;
    }
  }
  fflush(stdout);

  for (const auto& r : regsToShow) {
    bool isF;
    int n = regNumber(r, isF);
    if (n < 0) {
      fprintf(stderr, "unknown register %s\n", r.c_str());
      continue;
    }
    uint32_t v = isF ? cpu.f[n] : n == 32 ? cpu.hi : n == 33 ? cpu.lo : n == 34 ? cpu.pc : cpu.r[n];
    if (hexDisplay)
      printf("%s\t0x%08x\n", r.c_str(), v);
    else if (isF)
      printf("%s\t%s\n", r.c_str(), javaFloatToString(cpu.getS(n)).c_str());
    else
      printf("%s\t%d\n", r.c_str(), static_cast<int32_t>(v));
  }
  if (showIc) printf("%llu\n", static_cast<unsigned long long>(cpu.steps));
  if (showStats) {
    double secs = std::chrono::duration<double>(t1 - t0).count();
    fprintf(stderr, "[stats] %llu instructions in %.3f s = %.1f MIPS\n",
            static_cast<unsigned long long>(cpu.steps), secs, secs > 0 ? cpu.steps / secs / 1e6 : 0.0);
  }
  return rc;
}

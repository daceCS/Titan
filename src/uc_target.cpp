// SPDX-License-Identifier: GPL-2.0-or-later
#ifdef TITAN_UNICORN
#include "uc_target.h"

#include <capstone/capstone.h>
#include <keystone/keystone.h>
#include <unicorn/unicorn.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "json.h"
#include "lineasm.h"
#include "rv32asm.h"

namespace {

enum class Asm { Keystone, Rv32 };

struct UcReg {
  std::string name;
  int id;
  int bits;
  std::string group;
};

// How a program asks the board for a service: the same numbers as MARS on every
// target (1 print int, 4 print string, 5 read int, 10 exit, 11 print char,
// 12 read char, 17 exit with code), with the registers each ISA's convention uses.
struct ServiceAbi {
  int num, arg, ret;
};

struct ArchDef {
  TargetKind kind = TargetKind::Isa;
  std::string id, name, isa, boardId, boardName, boardDesc;
  std::string chip;         // the CPU, as named in errors: "Cortex-M0+ (ARMv6-M)"
  std::string base;         // the instruction-set target it builds on: "thumb"
  std::string cpuName;      // the CPU as a board file names it: "cortex-m0" (see cpusFor)
  std::vector<std::string> lacks;  // features the CPU lacks, by name (see featuresFor)
  std::vector<int> forbid;  // ... as Capstone instruction groups
  std::string source;       // the board file it came from; "" when built in
  uint32_t clockHz;
  uc_arch ucArch;
  int ucMode;
  int cpuModel;  // -1: Unicorn's default
  Asm assembler;
  ks_arch ksArch;
  int ksMode;
  bool ksNasm;
  cs_arch csArch;
  int csMode;
  std::vector<std::string> comments;
  uint32_t instrAlign;
  std::vector<MemRegion> regions;
  uint32_t textBase, dataBase, stackTop;
  bool thumb;
  bool x86;
  std::vector<UcReg> regs;
  int pcReg;
  int spReg;
  ServiceAbi abi;
};

std::vector<UcReg> armRegs(bool mclass) {
  std::vector<UcReg> r;
  for (int i = 0; i <= 12; i++) r.push_back({"r" + std::to_string(i), UC_ARM_REG_R0 + i, 32, i < 8 ? "general" : "general"});
  r.push_back({"sp", UC_ARM_REG_SP, 32, "special"});
  r.push_back({"lr", UC_ARM_REG_LR, 32, "special"});
  r.push_back({"pc", UC_ARM_REG_PC, 32, "special"});
  r.push_back({mclass ? "xpsr" : "cpsr", mclass ? UC_ARM_REG_XPSR : UC_ARM_REG_CPSR, 32, "special"});
  return r;
}

std::vector<UcReg> arm64Regs() {
  std::vector<UcReg> r;
  for (int i = 0; i <= 28; i++) r.push_back({"x" + std::to_string(i), UC_ARM64_REG_X0 + i, 64, "general"});
  r.push_back({"x29", UC_ARM64_REG_X29, 64, "general"});
  r.push_back({"x30", UC_ARM64_REG_X30, 64, "general"});
  r.push_back({"sp", UC_ARM64_REG_SP, 64, "special"});
  r.push_back({"pc", UC_ARM64_REG_PC, 64, "special"});
  r.push_back({"nzcv", UC_ARM64_REG_NZCV, 32, "special"});
  return r;
}

std::vector<UcReg> rvRegs() {
  static const char* const abi[32] = {"zero", "ra", "sp", "gp", "tp",  "t0", "t1", "t2", "s0", "s1", "a0",
                                      "a1",   "a2", "a3", "a4", "a5",  "a6", "a7", "s2", "s3", "s4", "s5",
                                      "s6",   "s7", "s8", "s9", "s10", "s11", "t3", "t4", "t5", "t6"};
  std::vector<UcReg> r;
  for (int i = 0; i < 32; i++) r.push_back({abi[i], UC_RISCV_REG_X0 + i, 32, "general"});
  r.push_back({"pc", UC_RISCV_REG_PC, 32, "special"});
  return r;
}

std::vector<UcReg> x86Regs() {
  return {{"eax", UC_X86_REG_EAX, 32, "general"}, {"ebx", UC_X86_REG_EBX, 32, "general"},
          {"ecx", UC_X86_REG_ECX, 32, "general"}, {"edx", UC_X86_REG_EDX, 32, "general"},
          {"esi", UC_X86_REG_ESI, 32, "general"}, {"edi", UC_X86_REG_EDI, 32, "general"},
          {"ebp", UC_X86_REG_EBP, 32, "general"}, {"esp", UC_X86_REG_ESP, 32, "special"},
          {"eip", UC_X86_REG_EIP, 32, "special"}, {"eflags", UC_X86_REG_EFLAGS, 32, "special"}};
}

// ---- Names a board file uses for CPUs and for the instruction groups a chip lacks.
// Each instruction-set target (its id is a board file's "base") has its own lists.

struct NamedCpu {
  const char* id;    // as written in a board file: "cortex-m4"
  const char* name;  // as shown: "Cortex-M4"
  int model;         // Unicorn's CPU model
};

const std::vector<NamedCpu>& cpusFor(const std::string& base) {
  static const std::vector<NamedCpu> thumb = {
      {"cortex-m0", "Cortex-M0/M0+", UC_CPU_ARM_CORTEX_M0}, {"cortex-m3", "Cortex-M3", UC_CPU_ARM_CORTEX_M3},
      {"cortex-m4", "Cortex-M4", UC_CPU_ARM_CORTEX_M4},     {"cortex-m7", "Cortex-M7", UC_CPU_ARM_CORTEX_M7},
      {"cortex-m33", "Cortex-M33", UC_CPU_ARM_CORTEX_M33}};
  static const std::vector<NamedCpu> arm = {
      {"arm926", "ARM926", UC_CPU_ARM_926},         {"arm946", "ARM946", UC_CPU_ARM_946},
      {"arm1026", "ARM1026", UC_CPU_ARM_1026},      {"arm1136", "ARM1136", UC_CPU_ARM_1136},
      {"arm1176", "ARM1176", UC_CPU_ARM_1176},      {"arm11mpcore", "ARM11 MPCore", UC_CPU_ARM_11MPCORE},
      {"cortex-r5", "Cortex-R5", UC_CPU_ARM_CORTEX_R5}, {"cortex-r5f", "Cortex-R5F", UC_CPU_ARM_CORTEX_R5F},
      {"cortex-a7", "Cortex-A7", UC_CPU_ARM_CORTEX_A7}, {"cortex-a8", "Cortex-A8", UC_CPU_ARM_CORTEX_A8},
      {"cortex-a9", "Cortex-A9", UC_CPU_ARM_CORTEX_A9}, {"cortex-a15", "Cortex-A15", UC_CPU_ARM_CORTEX_A15},
      {"sa1100", "StrongARM SA-1100", UC_CPU_ARM_SA1100}, {"pxa270", "XScale PXA270", UC_CPU_ARM_PXA270},
      {"max", "ARM (max)", UC_CPU_ARM_MAX}};
  static const std::vector<NamedCpu> a64 = {{"cortex-a53", "Cortex-A53", UC_CPU_ARM64_A53},
                                            {"cortex-a57", "Cortex-A57", UC_CPU_ARM64_A57},
                                            {"cortex-a72", "Cortex-A72", UC_CPU_ARM64_A72},
                                            {"max", "ARM64 (max)", UC_CPU_ARM64_MAX}};
  static const std::vector<NamedCpu> x86 = {
      {"486", "486", UC_CPU_X86_486},           {"pentium", "Pentium", UC_CPU_X86_PENTIUM},
      {"pentium2", "Pentium II", UC_CPU_X86_PENTIUM2}, {"pentium3", "Pentium III", UC_CPU_X86_PENTIUM3},
      {"athlon", "Athlon", UC_CPU_X86_ATHLON},  {"coreduo", "Core Duo", UC_CPU_X86_COREDUO},
      {"core2duo", "Core 2 Duo", UC_CPU_X86_CORE2DUO}, {"atom-n270", "Atom N270", UC_CPU_X86_N270},
      {"nehalem", "Nehalem", UC_CPU_X86_NEHALEM}, {"sandybridge", "Sandy Bridge", UC_CPU_X86_SANDYBRIDGE},
      {"haswell", "Haswell", UC_CPU_X86_HASWELL}, {"skylake", "Skylake", UC_CPU_X86_SKYLAKE_CLIENT},
      {"icelake", "Ice Lake", UC_CPU_X86_ICELAKE_CLIENT}, {"epyc", "EPYC", UC_CPU_X86_EPYC},
      {"epyc-rome", "EPYC Rome", UC_CPU_X86_EPYC_ROME}};
  static const std::vector<NamedCpu> rv = {{"any", "RV32 (any)", UC_CPU_RISCV32_ANY},
                                           {"base32", "RV32 base", UC_CPU_RISCV32_BASE32},
                                           {"sifive-e31", "SiFive E31", UC_CPU_RISCV32_SIFIVE_E31},
                                           {"sifive-u34", "SiFive U34", UC_CPU_RISCV32_SIFIVE_U34}};
  static const std::vector<NamedCpu> none;
  if (base == "thumb") return thumb;
  if (base == "arm") return arm;
  if (base == "aarch64") return a64;
  if (base == "x86") return x86;
  if (base == "rv32") return rv;
  return none;
}

struct NamedFeature {
  const char* id;    // as written in "lacks": "fpu"
  const char* what;  // shown in the IDE
  std::vector<int> groups;  // Capstone instruction groups it stands for
};

const std::vector<NamedFeature>& featuresFor(const std::string& base) {
  static const std::vector<NamedFeature> arm = {
      {"thumb2", "32-bit Thumb-2 instructions (movw, cbz, it, .w forms); ARMv6-M has only bl, mrs, msr and barriers", {ARM_GRP_THUMB2}},
      {"dsp", "DSP extension (saturating, SIMD and packing instructions)", {ARM_GRP_THUMB2DSP, ARM_GRP_T2EXTRACTPACK}},
      {"divide", "hardware divide (sdiv, udiv)", {ARM_GRP_DIVIDE}},
      {"fpu", "floating point (VFP)", {ARM_GRP_VFP2, ARM_GRP_VFP3, ARM_GRP_VFP4, ARM_GRP_DPVFP, ARM_GRP_FPARMV8}},
      {"fpu-double", "double-precision floating point", {ARM_GRP_DPVFP}},
      {"vfpv3", "VFPv3 and later (VFPv2 only)", {ARM_GRP_VFP3, ARM_GRP_VFP4, ARM_GRP_FPARMV8}},
      {"neon", "NEON (Advanced SIMD)", {ARM_GRP_NEON}},
      {"crypto", "crypto extension", {ARM_GRP_CRYPTO}},
      {"crc", "CRC32 instructions", {ARM_GRP_CRC}},
      {"armv6t2", "ARMv6T2 additions (movw, movt, bit fields, rbit, mls)", {ARM_GRP_V6T2}},
      {"armv7", "ARMv7 additions (barriers, multiprocessing)", {ARM_GRP_V7, ARM_GRP_DATABARRIER, ARM_GRP_MULTPRO}},
      {"armv8", "ARMv8 AArch32 additions", {ARM_GRP_V8, ARM_GRP_FPARMV8, ARM_GRP_CRYPTO, ARM_GRP_CRC}},
      {"trustzone", "TrustZone (smc)", {ARM_GRP_TRUSTZONE}},
      {"virtualization", "virtualization extension (hvc, eret)", {ARM_GRP_VIRTUALIZATION}}};
  static const std::vector<NamedFeature> a64 = {
      {"fpu", "floating point", {ARM64_GRP_FPARMV8}},
      {"neon", "NEON (Advanced SIMD)", {ARM64_GRP_NEON}},
      {"crc", "CRC32 instructions", {ARM64_GRP_CRC}},
      {"crypto", "crypto extension (AES, SHA, SM4)",
       {ARM64_GRP_CRYPTO, ARM64_GRP_AES, ARM64_GRP_SHA2, ARM64_GRP_SHA3, ARM64_GRP_SM4}},
      {"lse", "atomics (LSE)", {ARM64_GRP_LSE}},
      {"armv8.1", "ARMv8.1-A additions (LSE atomics, RDM)", {ARM64_GRP_V8_1A, ARM64_GRP_LSE, ARM64_GRP_RDM}},
      {"armv8.2", "ARMv8.2-A additions (half-precision, dot product)", {ARM64_GRP_FULLFP16, ARM64_GRP_DOTPROD}},
      {"armv8.3", "ARMv8.3-A additions (pointer authentication, RCpc)", {ARM64_GRP_V8_3A, ARM64_GRP_PAC, ARM64_GRP_RCPC}},
      {"armv8.4", "ARMv8.4-A additions", {ARM64_GRP_V8_4A}},
      {"sve", "SVE and SVE2",
       {ARM64_GRP_SVE, ARM64_GRP_SVE2, ARM64_GRP_SVE2AES, ARM64_GRP_SVE2BitPerm, ARM64_GRP_SVE2SHA3, ARM64_GRP_SVE2SM4}},
      {"sme", "SME", {ARM64_GRP_SME, ARM64_GRP_SMEF64, ARM64_GRP_SMEI64}},
      {"matmul", "matrix multiply", {ARM64_GRP_MatMulFP32, ARM64_GRP_MatMulFP64, ARM64_GRP_MatMulInt8}}};
  static const std::vector<NamedFeature> x86 = {
      {"fpu", "x87 floating point", {X86_GRP_FPU}},
      {"cmov", "cmov (Pentium Pro and later)", {X86_GRP_CMOV}},
      {"mmx", "MMX", {X86_GRP_MMX}},
      {"3dnow", "3DNow!", {X86_GRP_3DNOW}},
      {"sse", "SSE", {X86_GRP_SSE1}},
      {"sse2", "SSE2", {X86_GRP_SSE2}},
      {"sse3", "SSE3 and SSSE3", {X86_GRP_SSE3, X86_GRP_SSSE3}},
      {"sse4", "SSE4.1, SSE4.2 and SSE4a", {X86_GRP_SSE41, X86_GRP_SSE42, X86_GRP_SSE4A}},
      {"avx", "AVX", {X86_GRP_AVX}},
      {"avx2", "AVX2", {X86_GRP_AVX2}},
      {"avx512", "AVX-512",
       {X86_GRP_AVX512, X86_GRP_BWI, X86_GRP_CDI, X86_GRP_DQI, X86_GRP_ERI, X86_GRP_PFI, X86_GRP_VLX}},
      {"fma", "FMA3 and FMA4", {X86_GRP_FMA, X86_GRP_FMA4}},
      {"aes", "AES-NI and PCLMUL", {X86_GRP_AES, X86_GRP_PCLMUL}},
      {"sha", "SHA extensions", {X86_GRP_SHA}},
      {"bmi", "BMI1 and BMI2", {X86_GRP_BMI, X86_GRP_BMI2}},
      {"f16c", "F16C", {X86_GRP_F16C}},
      {"adx", "ADX", {X86_GRP_ADX}},
      {"tsx", "TSX (HLE, RTM)", {X86_GRP_HLE, X86_GRP_RTM}}};
  static const std::vector<NamedFeature> rv = {
      {"m", "M: multiply and divide", {RISCV_GRP_HASSTDEXTM}},
      {"a", "A: atomics", {RISCV_GRP_HASSTDEXTA}},
      {"f", "F: single-precision floating point", {RISCV_GRP_HASSTDEXTF}},
      {"d", "D: double-precision floating point", {RISCV_GRP_HASSTDEXTD}},
      {"c", "C: compressed instructions", {RISCV_GRP_HASSTDEXTC}}};
  static const std::vector<NamedFeature> none;
  if (base == "thumb" || base == "arm") return arm;
  if (base == "aarch64") return a64;
  if (base == "x86") return x86;
  if (base == "rv32") return rv;
  return none;
}

// The Capstone groups for a list of feature names (unknown names are skipped: board files
// are checked before this is used).
std::vector<int> featureGroups(const std::string& base, const std::vector<std::string>& lacks) {
  std::vector<int> g;
  for (const auto& name : lacks)
    for (const auto& f : featuresFor(base))
      if (name == f.id) g.insert(g.end(), f.groups.begin(), f.groups.end());
  return g;
}

// The machines. Boards model a real chip: only its memory exists, flash is read-only,
// SRAM cannot be executed from where the chip forbids it, and instructions the CPU lacks
// (`forbid`, Capstone instruction groups) are refused. Instruction sets (TargetKind::Isa)
// have no board: 1 GiB of memory that can be read, written and executed, and the most
// capable CPU model Unicorn has.
const std::vector<ArchDef>& archs() {
  static const std::vector<ArchDef> v = [] {
    std::vector<ArchDef> a;
    const uint32_t kIsaRam = 0x40000000;  // 1 GiB
    // Everything a board's chip may lack, by Capstone group.

    // ---- ARM Thumb (M-profile)
    ArchDef thumb{};
    thumb.comments = {"@", "//", ";"};
    thumb.instrAlign = 2;
    thumb.isa = "ARMv8-M Thumb-2 (with DSP and FPU)";
    thumb.base = "thumb";
    thumb.ucArch = UC_ARCH_ARM; thumb.ucMode = UC_MODE_THUMB | UC_MODE_MCLASS;
    thumb.assembler = Asm::Keystone; thumb.ksArch = KS_ARCH_ARM; thumb.ksMode = KS_MODE_THUMB; thumb.ksNasm = false;
    thumb.csArch = CS_ARCH_ARM; thumb.csMode = CS_MODE_THUMB | CS_MODE_MCLASS;
    thumb.thumb = true; thumb.x86 = false;
    thumb.regs = armRegs(true); thumb.pcReg = UC_ARM_REG_PC; thumb.spReg = UC_ARM_REG_SP;
    thumb.abi = {UC_ARM_REG_R7, UC_ARM_REG_R0, UC_ARM_REG_R0};
    // Every Cortex-M has the Private Peripheral Bus (NVIC, SysTick, the System Control Block
    // with CPACR) at 0xE0000000. Its registers are plain memory here: they hold what the
    // program writes, without acting on it.
    const MemRegion ppb = {"Private Peripheral Bus", 0xE0000000, 0x100000, true, true, false};
    {  // A generic Cortex-M3 microcontroller with an STM32F103's memory
      ArchDef d = thumb;
      d.kind = TargetKind::Board;
      d.id = "stm32f1"; d.name = "STM32F103 (Cortex-M3)"; d.isa = "ARMv7-M Thumb-2"; d.chip = "Cortex-M3 (ARMv7-M, no DSP or FPU)";
      d.boardId = "stm32f103"; d.boardName = "STM32F103 (Blue Pill class)";
      d.boardDesc = "256 KB flash at 0x08000000 (read-only), 64 KB SRAM at 0x20000000, 72 MHz. Cortex-M3: Thumb-2, no DSP or floating point.";
      d.clockHz = 72000000;
      d.cpuModel = UC_CPU_ARM_CORTEX_M3; d.cpuName = "cortex-m3";
      d.regions = {{"Flash", 0x08000000, 0x40000, true, false, true}, {"SRAM", 0x20000000, 0x10000, true, true, false}, ppb};
      d.textBase = 0x08000000; d.dataBase = 0x20000000; d.stackTop = 0x20010000;
      d.lacks = {"dsp", "fpu", "neon", "armv8"};
      a.push_back(d);
    }
    {  // Raspberry Pi Pico: Cortex-M0+, Thumb-1 plus bl, the barriers and mrs/msr
      ArchDef d = thumb;
      d.kind = TargetKind::Board;
      d.id = "rp2040"; d.name = "Raspberry Pi Pico (RP2040, Cortex-M0+)"; d.isa = "ARMv6-M Thumb"; d.chip = "Cortex-M0+ (ARMv6-M)";
      d.boardId = "pico"; d.boardName = "Raspberry Pi Pico";
      d.boardDesc = "2 MB flash at 0x10000000 (read-only), 264 KB SRAM at 0x20000000, 125 MHz. Cortex-M0+: 16-bit Thumb only (no movw/movt, cbz, it or .w forms).";
      d.clockHz = 125000000;
      d.cpuModel = UC_CPU_ARM_CORTEX_M0; d.cpuName = "cortex-m0";
      d.regions = {{"Flash (XIP)", 0x10000000, 0x200000, true, false, true}, {"SRAM", 0x20000000, 0x42000, true, true, false}, ppb};
      d.textBase = 0x10000000; d.dataBase = 0x20000000; d.stackTop = 0x20042000;
      d.lacks = {"thumb2", "dsp", "fpu", "neon", "armv8"};
      a.push_back(d);
    }
    {  // Thumb on its own
      ArchDef d = thumb;
      d.kind = TargetKind::Isa;
      d.id = "thumb"; d.name = "ARM Thumb-2 (M-profile, no limits)"; d.chip = "Cortex-M33";
      d.boardId = "none"; d.boardName = "No board";
      d.boardDesc = "1 GiB of memory from 0x0, readable, writable and executable; the most capable M-profile core (Cortex-M33: DSP, FPU).";
      d.clockHz = 0;
      d.cpuModel = UC_CPU_ARM_CORTEX_M33; d.cpuName = "cortex-m33";
      d.regions = {{"Memory", 0x0, kIsaRam, true, true, true}, ppb};
      d.textBase = 0x08000000; d.dataBase = 0x20000000; d.stackTop = kIsaRam;
      a.push_back(d);
    }

    // ---- ARM (A32)
    ArchDef arm{};
    arm.comments = {"@", "//", ";"};
    arm.instrAlign = 4;
    arm.base = "arm";
    arm.ucArch = UC_ARCH_ARM; arm.ucMode = UC_MODE_ARM;
    arm.assembler = Asm::Keystone; arm.ksArch = KS_ARCH_ARM; arm.ksMode = KS_MODE_ARM; arm.ksNasm = false;
    arm.csArch = CS_ARCH_ARM; arm.csMode = CS_MODE_ARM;
    arm.thumb = false; arm.x86 = false;
    arm.regs = armRegs(false); arm.pcReg = UC_ARM_REG_PC; arm.spReg = UC_ARM_REG_SP;
    arm.abi = {UC_ARM_REG_R7, UC_ARM_REG_R0, UC_ARM_REG_R0};
    {  // Raspberry Pi Zero, bare metal: ARM1176JZF-S (ARMv6 with VFPv2)
      ArchDef d = arm;
      d.kind = TargetKind::Board;
      d.id = "pi-zero"; d.name = "Raspberry Pi Zero (ARM1176, bare metal)"; d.isa = "ARMv6 A32 + VFPv2"; d.chip = "ARM1176 (ARMv6)";
      d.boardId = "pi-zero"; d.boardName = "Raspberry Pi Zero (bare metal)";
      d.boardDesc = "16 MB RAM from 0x0; the kernel image loads at 0x8000 as on a real Pi; 1 GHz. ARMv6: no movw/movt, bit-field, divide or NEON instructions.";
      d.clockHz = 1000000000;
      d.cpuModel = UC_CPU_ARM_1176; d.cpuName = "arm1176";
      d.regions = {{"RAM", 0x0, 0x1000000, true, true, true}};
      d.textBase = 0x8000; d.dataBase = 0x100000; d.stackTop = 0xF00000;
      d.lacks = {"armv6t2", "armv7", "armv8", "divide", "vfpv3", "neon", "virtualization"};
      a.push_back(d);
    }
    {  // A32 on its own
      ArchDef d = arm;
      d.kind = TargetKind::Isa;
      d.id = "arm"; d.name = "ARM 32-bit (A32, no limits)"; d.isa = "ARMv8-A AArch32"; d.chip = "ARM (max)";
      d.boardId = "none"; d.boardName = "No board";
      d.boardDesc = "1 GiB of memory from 0x0, readable, writable and executable; the most capable 32-bit ARM core (VFP and NEON).";
      d.clockHz = 0;
      d.cpuModel = UC_CPU_ARM_MAX; d.cpuName = "max";
      d.regions = {{"Memory", 0x0, kIsaRam, true, true, true}};
      d.textBase = 0x8000; d.dataBase = 0x100000; d.stackTop = kIsaRam;
      a.push_back(d);
    }

    // ---- AArch64
    ArchDef a64{};
    a64.comments = {"@", "//", ";"};
    a64.instrAlign = 4;
    a64.base = "aarch64";
    a64.ucArch = UC_ARCH_ARM64; a64.ucMode = UC_MODE_ARM;
    a64.assembler = Asm::Keystone; a64.ksArch = KS_ARCH_ARM64; a64.ksMode = KS_MODE_LITTLE_ENDIAN; a64.ksNasm = false;
    a64.csArch = CS_ARCH_ARM64; a64.csMode = CS_MODE_ARM;
    a64.thumb = false; a64.x86 = false;
    a64.regs = arm64Regs(); a64.pcReg = UC_ARM64_REG_PC; a64.spReg = UC_ARM64_REG_SP;
    a64.abi = {UC_ARM64_REG_X8, UC_ARM64_REG_X0, UC_ARM64_REG_X0};
    {  // Raspberry Pi 4, bare metal: Cortex-A72 (ARMv8.0-A with CRC; the BCM2711 has no crypto extension)
      ArchDef d = a64;
      d.kind = TargetKind::Board;
      d.id = "pi4"; d.name = "Raspberry Pi 4 (Cortex-A72, bare metal)"; d.isa = "ARMv8.0-A A64"; d.chip = "Cortex-A72 (ARMv8.0-A)";
      d.boardId = "pi4"; d.boardName = "Raspberry Pi 4 (bare metal)";
      d.boardDesc = "64 MB RAM from 0x0; the kernel image loads at 0x80000 as on a real Pi; 1.5 GHz. ARMv8.0-A: no atomics (LSE), crypto or later extensions.";
      d.clockHz = 1500000000;
      d.cpuModel = UC_CPU_ARM64_A72; d.cpuName = "cortex-a72";
      d.regions = {{"RAM", 0x0, 0x4000000, true, true, true}};
      d.textBase = 0x80000; d.dataBase = 0x200000; d.stackTop = 0x3F00000;
      d.lacks = {"crypto", "armv8.1", "armv8.2", "armv8.3", "armv8.4", "sve", "sme", "matmul"};
      a.push_back(d);
    }
    {  // A64 on its own
      ArchDef d = a64;
      d.kind = TargetKind::Isa;
      d.id = "aarch64"; d.name = "AArch64 (A64, no limits)"; d.isa = "ARMv8-A A64 and later"; d.chip = "ARM64 (max)";
      d.boardId = "none"; d.boardName = "No board";
      d.boardDesc = "1 GiB of memory from 0x0 (addresses are 32-bit), readable, writable and executable; the most capable ARM64 core.";
      d.clockHz = 0;
      d.cpuModel = UC_CPU_ARM64_MAX; d.cpuName = "max";
      d.regions = {{"Memory", 0x0, kIsaRam, true, true, true}};
      d.textBase = 0x80000; d.dataBase = 0x200000; d.stackTop = kIsaRam;
      a.push_back(d);
    }

    // ---- x86
    {  // 32-bit x86 on its own: flat memory, no segmentation or paging
      ArchDef d{};
      d.kind = TargetKind::Isa;
      d.comments = {";", "//"};
      d.instrAlign = 1;
      d.id = "x86"; d.name = "x86 32-bit (IA-32, no limits)"; d.isa = "IA-32"; d.chip = "x86 (EPYC Rome model)";
      d.boardId = "none"; d.boardName = "No board";
      d.boardDesc = "1 GiB of flat memory from 0x0, readable, writable and executable; code at 0x08048000; no segmentation or paging.";
      d.clockHz = 0;
      d.ucArch = UC_ARCH_X86; d.ucMode = UC_MODE_32; d.cpuModel = UC_CPU_X86_EPYC_ROME; d.cpuName = "epyc-rome";
      d.base = "x86";
      d.assembler = Asm::Keystone; d.ksArch = KS_ARCH_X86; d.ksMode = KS_MODE_32; d.ksNasm = true;
      d.csArch = CS_ARCH_X86; d.csMode = CS_MODE_32;
      d.regions = {{"Memory", 0x0, kIsaRam, true, true, true}};
      d.textBase = 0x08048000; d.dataBase = 0x08148000; d.stackTop = kIsaRam;
      d.thumb = false; d.x86 = true;
      d.regs = x86Regs(); d.pcReg = UC_X86_REG_EIP; d.spReg = UC_X86_REG_ESP;
      d.abi = {UC_X86_REG_EAX, UC_X86_REG_EBX, UC_X86_REG_EAX};
      a.push_back(d);
    }

    // ---- RISC-V
    ArchDef rv{};
    rv.comments = {"#", "//", ";"};
    rv.instrAlign = 4;
    rv.isa = "RV32IM";
    rv.base = "rv32";
    rv.ucArch = UC_ARCH_RISCV; rv.ucMode = UC_MODE_RISCV32;
    rv.assembler = Asm::Rv32; rv.ksArch = KS_ARCH_MAX; rv.ksMode = 0; rv.ksNasm = false;
    rv.csArch = CS_ARCH_RISCV; rv.csMode = CS_MODE_RISCV32 | CS_MODE_RISCVC;
    rv.thumb = false; rv.x86 = false;
    rv.regs = rvRegs(); rv.pcReg = UC_RISCV_REG_PC; rv.spReg = UC_RISCV_REG_SP;
    rv.abi = {UC_RISCV_REG_A7, UC_RISCV_REG_A0, UC_RISCV_REG_A0};
    {  // ESP32-C3: RV32IMC, code runs from the instruction bus, data from DRAM
      ArchDef d = rv;
      d.kind = TargetKind::Board;
      d.id = "esp32c3"; d.name = "ESP32-C3 (RISC-V RV32IMC)"; d.isa = "RV32IMC"; d.chip = "ESP32-C3 (RV32IMC)";
      d.boardId = "esp32-c3"; d.boardName = "ESP32-C3";
      d.boardDesc = "Instruction bus at 0x42000000 (read-only, 8 MB), 384 KB data RAM at 0x3FC80000 (not executable), 160 MHz.";
      d.clockHz = 160000000;
      d.cpuModel = UC_CPU_RISCV32_SIFIVE_E31; d.cpuName = "sifive-e31";  // RV32IMAC, the closest Unicorn has
      d.lacks = {"a", "f", "d"};
      d.regions = {{"IROM", 0x42000000, 0x800000, true, false, true}, {"DRAM", 0x3FC80000, 0x60000, true, true, false}};
      d.textBase = 0x42000000; d.dataBase = 0x3FC80000; d.stackTop = 0x3FCE0000;
      a.push_back(d);
    }
    {  // RV32 on its own
      ArchDef d = rv;
      d.kind = TargetKind::Isa;
      d.id = "rv32"; d.name = "RISC-V RV32IM (no limits)"; d.chip = "RV32 (any)";
      d.boardId = "none"; d.boardName = "No board";
      d.boardDesc = "1 GiB of memory at 0x80000000, readable, writable and executable.";
      d.clockHz = 0;
      d.cpuModel = UC_CPU_RISCV32_ANY; d.cpuName = "any";
      d.regions = {{"Memory", 0x80000000, kIsaRam, true, true, true}};
      d.textBase = 0x80000000; d.dataBase = 0x80100000; d.stackTop = 0x80000000u + kIsaRam;
      a.push_back(d);
    }
    for (auto& d : a) d.forbid = featureGroups(d.base, d.lacks);
    return a;
  }();
  return v;
}

// Keystone reads a bare number such as `#10` as hexadecimal (0x10). Assembly written for
// every other assembler means decimal, so decimal literals are rewritten as 0x forms.
std::string hexifyDecimals(const std::string& in) {
  std::string out;
  auto identChar = [](char c) { return isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '.' || c == '$'; };
  size_t i = 0;
  while (i < in.size()) {
    char c = in[i];
    if (c == '"' || c == '\'') {  // leave quoted text alone
      size_t j = in.find(c, i + 1);
      j = j == std::string::npos ? in.size() : j + 1;
      out.append(in, i, j - i);
      i = j;
    } else if (isdigit(static_cast<unsigned char>(c)) && (i == 0 || !identChar(in[i - 1]))) {
      size_t j = i;
      while (j < in.size() && isdigit(static_cast<unsigned char>(in[j]))) j++;
      bool floatLit = j + 1 < in.size() && in[j] == '.' && isdigit(static_cast<unsigned char>(in[j + 1]));
      bool wordLike = j < in.size() && (identChar(in[j]) && in[j] != '.');  // 0x1f, 10h, 1b, 2f ...
      if (floatLit || wordLike) {
        size_t k = j;
        while (k < in.size() && (identChar(in[k]))) k++;
        out.append(in, i, k - i);
        i = k;
      } else {
        char buf[32];
        snprintf(buf, sizeof buf, "0x%llx", strtoull(in.substr(i, j - i).c_str(), nullptr, 10));
        out += buf;
        i = j;
      }
    } else {
      out += c;
      i++;
    }
  }
  return out;
}

// Keystone's own symbol lookup is off by one for x86 relative branches, so labels are
// replaced by their addresses before it sees the statement (the mnemonic is left alone).
std::string substituteSymbols(const std::string& in, const SymbolResolver& resolve) {
  auto identStart = [](char c) { return isalpha(static_cast<unsigned char>(c)) || c == '_' || c == '.' || c == '$'; };
  auto identChar = [](char c) { return isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '.' || c == '$'; };
  std::string out;
  size_t i = 0;
  while (i < in.size() && !isspace(static_cast<unsigned char>(in[i]))) out += in[i++];  // mnemonic
  while (i < in.size()) {
    char c = in[i];
    if (c == '"' || c == '\'') {
      size_t j = in.find(c, i + 1);
      j = j == std::string::npos ? in.size() : j + 1;
      out.append(in, i, j - i);
      i = j;
    } else if (identStart(c) || isdigit(static_cast<unsigned char>(c))) {
      size_t j = i;
      while (j < in.size() && identChar(in[j])) j++;
      std::string tok = in.substr(i, j - i);
      uint64_t v;
      bool prevOk = i == 0 || !(in[i - 1] == '#' && false);
      if (identStart(c) && prevOk && resolve(tok, v)) {
        char buf[24];
        snprintf(buf, sizeof buf, "0x%llx", static_cast<unsigned long long>(v));
        out += buf;
      } else out += tok;
      i = j;
    } else {
      out += c;
      i++;
    }
  }
  return out;
}

thread_local const SymbolResolver* g_resolver = nullptr;
bool ksSymbolResolver(const char* sym, uint64_t* value) { return g_resolver && (*g_resolver)(sym, *value); }

}  // namespace

class UnicornTarget : public Target {
 public:
  explicit UnicornTarget(const ArchDef& d) : d_(d) {
    info_.id = d.id;
    info_.kind = d.kind;
    info_.source = d.source;
    info_.name = d.name;
    info_.isa = d.isa;
    info_.littleEndian = true;
    info_.board.id = d.boardId;
    info_.board.name = d.boardName;
    info_.board.description = d.boardDesc;
    info_.board.clockHz = d.clockHz;
    info_.board.regions = d.regions;
    for (const auto& r : d.regs) regs_.push_back({r.name, r.bits, r.group});
    if (cs_open(d.csArch, static_cast<cs_mode>(d.csMode), &cs_) != CS_ERR_OK) cs_ = 0;
    // A second handle, with instruction details (groups), checks a board's instruction set.
    if (!d.forbid.empty()) {
      if (cs_open(d.csArch, static_cast<cs_mode>(d.csMode), &isa_) == CS_ERR_OK)
        cs_option(isa_, CS_OPT_DETAIL, CS_OPT_ON);
      else
        isa_ = 0;
    }
  }
  ~UnicornTarget() override {
    closeUc();
    if (cs_) cs_close(&cs_);
    if (isa_) cs_close(&isa_);
  }

  const TargetInfo& info() const override { return info_; }

  Program assemble(const std::vector<std::string>& files, const AssemblerOptions&,
                   const std::map<std::string, std::string>* sources) override {
    LineDialect ld;
    ld.textBase = d_.textBase;
    ld.dataBase = d_.dataBase;
    ld.comments = d_.comments;
    ld.instrAlign = d_.instrAlign;
    if (d_.ucArch == UC_ARCH_ARM) ld.literals = d_.thumb ? LiteralPool::Thumb : LiteralPool::Arm;
    if (d_.assembler == Asm::Rv32) {
      ld.encode = rv32Encode;
      Program p = assembleLines(files, sources, ld);
      enforceBoard(p);
      return p;
    }
    ks_engine* ks = nullptr;
    if (ks_open(d_.ksArch, d_.ksMode, &ks) != KS_ERR_OK) {
      Program p;
      p.errors.push_back("cannot start the assembler for " + d_.id);
      return p;
    }
    ks_option(ks, KS_OPT_SYM_RESOLVER, reinterpret_cast<size_t>(&ksSymbolResolver));
    if (d_.ksNasm) ks_option(ks, KS_OPT_SYNTAX, KS_OPT_SYNTAX_NASM);
    const bool subst = d_.x86;  // see substituteSymbols
    ld.encode = [ks, subst](const std::string& stmt, uint32_t addr, const SymbolResolver& resolve, std::vector<uint8_t>& out,
                     std::string& err) {
      g_resolver = &resolve;
      unsigned char* enc = nullptr;
      size_t sz = 0, cnt = 0;
      std::string text = hexifyDecimals(subst ? substituteSymbols(stmt, resolve) : stmt);
      int rc = ks_asm(ks, text.c_str(), addr, &enc, &sz, &cnt);
      g_resolver = nullptr;
      if (rc != 0) {
        err = std::string("cannot assemble '") + stmt + "': " + ks_strerror(ks_errno(ks));
        return false;
      }
      out.assign(enc, enc + sz);
      ks_free(enc);
      return true;
    };
    Program p = assembleLines(files, sources, ld);
    ks_close(ks);
    enforceBoard(p);
    return p;
  }

  // The machine's limits, checked on an assembled program: its code and data must lie in
  // memory that exists (code in executable memory), and on a board every instruction must be
  // one the chip has. Each problem becomes an assembly error.
  void enforceBoard(Program& p) const {
    if (!p.errors.empty()) return;
    auto where = [&](const SourceLoc& l) {
      return (l.file >= 0 && static_cast<size_t>(l.file) < p.files.size() ? p.files[l.file] : std::string("?")) +
             " line " + std::to_string(l.line) + ": ";
    };
    auto regionAt = [&](uint64_t a, uint64_t n) -> const MemRegion* {
      for (const auto& r : d_.regions)
        if (a >= r.base && a + n <= static_cast<uint64_t>(r.base) + r.size) return &r;
      return nullptr;
    };
    auto describe = [&](bool exec) {
      std::string s;
      for (const auto& r : d_.regions) {
        if (exec && !r.exec) continue;
        if (!s.empty()) s += ", ";
        s += r.name + " (" + sizeText(r.size) + " at " + hex32(r.base) + ")";
      }
      return s;
    };
    const std::string machine = d_.kind == TargetKind::Board ? "the " + d_.boardName : d_.name;
    for (const auto& w : p.text) {
      const MemRegion* r = regionAt(w.addr, w.size);
      if (!r || !r->exec) {
        uint64_t need = static_cast<uint64_t>(p.textEnd) - d_.textBase;
        p.errors.push_back(where(w.loc) + "the code does not fit: it needs " + std::to_string(need) +
                           " bytes from " + hex32(d_.textBase) + ", and code can only run from " + describe(true) +
                           " on " + machine);
        return;
      }
    }
    for (const auto& c : p.data) {
      if (c.bytes.empty() || regionAt(c.addr, c.bytes.size())) continue;
      p.errors.push_back("the data does not fit: " + std::to_string(c.bytes.size()) + " bytes at " + hex32(c.addr) +
                         " fall outside the memory of " + machine + ": " + describe(false));
      return;
    }
    if (!isa_) return;
    int bad = 0;
    for (const auto& w : p.text) {
      std::string what;
      if (!w.bytes.empty() && forbiddenInsn(w.bytes.data(), w.bytes.size(), w.addr, what)) {
        p.errors.push_back(where(w.loc) + "'" + what + "' is not an instruction of the " + d_.chip + " on " +
                           machine);
        if (++bad == 20) break;
      }
    }
  }

  // True when the first instruction in `code` belongs to an instruction group the board's
  // CPU lacks; `what` gets its text.
  bool forbiddenInsn(const uint8_t* code, size_t n, uint64_t addr, std::string& what) const {
    if (!isa_) return false;
    cs_insn* insn = nullptr;
    size_t c = cs_disasm(isa_, code, n, addr, 1, &insn);
    if (c == 0) return false;
    bool bad = false;
    const cs_detail* det = insn[0].detail;
    for (uint8_t g = 0; det && g < det->groups_count && !bad; g++)
      for (int f : d_.forbid)
        if (det->groups[g] == f) { bad = true; break; }
    if (bad) {
      what = insn[0].mnemonic;
      if (insn[0].op_str[0]) what += std::string(" ") + insn[0].op_str;
    }
    cs_free(insn, c);
    return bad;
  }

  static std::string hex32(uint64_t v) {
    char b[16];
    snprintf(b, sizeof b, "0x%08llx", static_cast<unsigned long long>(v));
    return b;
  }
  static std::string sizeText(uint64_t n) {
    if (n >= (1u << 30) && n % (1u << 30) == 0) return std::to_string(n >> 30) + " GiB";
    if (n >= (1u << 20) && n % (1u << 20) == 0) return std::to_string(n >> 20) + " MB";
    if (n % 1024 == 0) return std::to_string(n >> 10) + " KB";
    return std::to_string(n) + " bytes";
  }

  std::string disassemble(const AssembledWord& w) const override {
    if (!cs_ || w.bytes.empty()) return w.source;
    cs_insn* insn = nullptr;
    size_t n = cs_disasm(cs_, w.bytes.data(), w.bytes.size(), w.addr, 1, &insn);
    if (n == 0) return w.source;
    std::string s = insn[0].mnemonic;
    if (insn[0].op_str[0]) s += std::string(" ") + insn[0].op_str;
    cs_free(insn, n);
    return s;
  }

  void load(const Program& prog, const LoadOptions& opts) override {
    closeUc();
    steps_ = 0;
    exitCode_ = 0;
    errMsg_.clear();
    errPc_ = 0;
    exited_ = false;
    reason_ = Reason::None;
    memErr_.clear();
    outbuf_.clear();
    textEnd_ = prog.textEnd;
    if (uc_open(d_.ucArch, static_cast<uc_mode>(d_.ucMode), &uc_) != UC_ERR_OK) {
      uc_ = nullptr;
      throw SimException{EXC_FATAL, 0, "cannot start the CPU emulator for " + d_.id};
    }
    if (d_.cpuModel >= 0) uc_ctl_set_cpu_model(uc_, d_.cpuModel);
    for (const auto& r : d_.regions) {
      uint32_t perms = (r.read ? UC_PROT_READ : 0) | (r.write ? UC_PROT_WRITE : 0) | (r.exec ? UC_PROT_EXEC : 0);
      uc_mem_map(uc_, r.base, r.size, perms);
    }
    for (const auto& w : prog.text) uc_mem_write(uc_, w.addr, w.bytes.data(), w.bytes.size());
    for (const auto& c : prog.data) uc_mem_write(uc_, c.addr, c.bytes.data(), c.bytes.size());
    // Instructions are counted a translated block at a time (blockCb): a hook on every
    // instruction makes Unicorn call back after each one, which costs most of its speed.
    // Per-instruction hooks exist only while finishing a run exactly (precise mode) and on
    // breakpoint addresses.
    blockCount_.clear();
    isaChecked_.clear();
    bpHooks_.clear();
    hookedBps_.clear();
    preciseHook_ = 0;
    precise_ = !cs_;  // no disassembler to count a block with: count every instruction
    uc_hook h;
    if (precise_)
      uc_hook_add(uc_, &h, UC_HOOK_CODE, reinterpret_cast<void*>(&codeCb), this, 1, 0);
    else
      uc_hook_add(uc_, &h, UC_HOOK_BLOCK, reinterpret_cast<void*>(&blockCb), this, 1, 0);
    uc_hook_add(uc_, &h, UC_HOOK_INTR, reinterpret_cast<void*>(&intrCb), this, 1, 0);
    uc_hook_add(uc_, &h, UC_HOOK_MEM_INVALID, reinterpret_cast<void*>(&memCb), this, 1, 0);
    uint64_t sp = d_.stackTop;
    uc_reg_write(uc_, d_.spReg, &sp);
    uint32_t entry = d_.textBase;
    if (opts.startMain) {
      uint32_t m;
      if (prog.lookup("main", m) || prog.lookup("_start", m) || prog.lookup("start", m) ||
          prog.lookup("Reset_Handler", m))
        entry = m;
    }
    uint64_t pc = entry;
    uc_reg_write(uc_, d_.pcReg, &pc);
    loaded_ = true;
  }

  StopReason run(int64_t maxSteps, bool skipBp) override {
    if (!loaded_ || !uc_) return StopReason::Error;
    limit_ = maxSteps;
    skipBp_ = skipBp;
    first_ = true;
    seenBlock_ = false;
    reason_ = Reason::None;
    startPc_ = readReg(d_.pcReg);
    failPc_ = -1;
    if (!countEach()) syncBreakpointHooks();
    uc_err err = startEmu();
    if (overflow_ && err == UC_ERR_OK && reason_ == Reason::None && !exited_) {
      // The next block would pass the limit: run up to it one instruction at a time.
      setPrecise(true);
      err = startEmu();
      setPrecise(false);
    }
    uint32_t now = static_cast<uint32_t>(readReg(d_.pcReg));
    if (err != UC_ERR_OK && inBlock_) {
      // A fault: the block hook counted the whole block, but only the instructions up to
      // the faulting one (which counts, as it did when every instruction was counted) ran.
      uint32_t rest = countInsns(now, curBlockEnd_ - now);
      if (rest > 0) steps_ -= rest - 1;
    }
    if (exited_) return StopReason::Exit;
    switch (reason_) {
      case Reason::Breakpoint: return StopReason::Breakpoint;
      case Reason::MaxSteps: return StopReason::MaxSteps;
      case Reason::Error: errPc_ = failPc_ >= 0 ? static_cast<uint32_t>(failPc_) : now; return StopReason::Error;
      case Reason::None: break;
    }
    if (err != UC_ERR_OK) {
      errPc_ = now;
      if (!memErr_.empty()) errMsg_ = memErr_;
      else if (err == UC_ERR_INSN_INVALID) errMsg_ = illegalAt(now);
      else errMsg_ = uc_strerror(err);
      return StopReason::Error;
    }
    if (now >= textEnd_) return StopReason::DropOff;
    return StopReason::MaxSteps;
  }

  void setBreakpoints(const std::unordered_set<uint32_t>& bps) override { bps_ = bps; }
  void flushIo() override {
    if (!outbuf_.empty()) {
      fwrite(outbuf_.data(), 1, outbuf_.size(), stdout);
      outbuf_.clear();
    }
    fflush(stdout);
  }
  void setIoHooks(IoHooks* h) override { hooks_ = h; }

  uint32_t pc() const override { return loaded_ ? static_cast<uint32_t>(readReg(d_.pcReg)) : d_.textBase; }
  uint64_t steps() const override { return steps_; }
  int exitCode() const override { return exitCode_; }
  const std::string& errorMessage() const override { return errMsg_; }
  uint32_t errorPc() const override { return errPc_; }

  const std::vector<RegInfo>& registers() const override { return regs_; }
  uint64_t reg(int i) const override {
    if (!loaded_ || i < 0 || i >= static_cast<int>(d_.regs.size())) return 0;
    uint64_t v = readReg(d_.regs[i].id);
    return d_.regs[i].bits == 32 ? (v & 0xffffffffu) : v;
  }
  bool setReg(int i, uint64_t v) override {
    if (!loaded_ || i < 0 || i >= static_cast<int>(d_.regs.size())) return false;
    if (d_.regs[i].name == "zero") return false;
    return uc_reg_write(uc_, d_.regs[i].id, &v) == UC_ERR_OK;
  }
  int findReg(const std::string& name) const override {
    std::string n;
    for (char c : name) n += static_cast<char>(tolower(static_cast<unsigned char>(c)));
    if (!n.empty() && n[0] == '$') n = n.substr(1);
    if (d_.assembler == Asm::Rv32) {
      int r = rv32RegNumber(n);
      if (r >= 0) return r;
    }
    if (n == "fp") n = d_.ucArch == UC_ARCH_ARM64 ? "x29" : d_.ucArch == UC_ARCH_ARM ? "r11" : n;
    if (n == "lr" && d_.ucArch == UC_ARCH_ARM64) n = "x30";
    if (n == "r13") n = "sp";
    if (n == "r14") n = "lr";
    if (n == "r15") n = "pc";
    for (size_t i = 0; i < d_.regs.size(); i++)
      if (d_.regs[i].name == n) return static_cast<int>(i);
    return -1;
  }

  uint32_t read32(uint32_t addr) const override {
    uint32_t v = 0;
    if (loaded_) uc_mem_read(uc_, addr, &v, 4);
    return v;
  }
  void readBytes(uint32_t addr, void* dst, size_t n) const override {
    memset(dst, 0, n);
    if (loaded_) uc_mem_read(uc_, addr, dst, n);
  }

 private:
  enum class Reason { None, Breakpoint, MaxSteps, Error };

  uint64_t readReg(int id) const {
    uint64_t v = 0;
    if (uc_) uc_reg_read(uc_, id, &v);
    return v;
  }
  void closeUc() {
    if (uc_) uc_close(uc_);
    uc_ = nullptr;
    loaded_ = false;
  }

  // True when every instruction is counted by codeCb: no Capstone for this ISA (always), or
  // while a run finishes exactly up to its limit (precise mode).
  bool countEach() const { return precise_; }

  uc_err startEmu() {
    overflow_ = false;
    inBlock_ = false;
    uint64_t pc = readReg(d_.pcReg);
    uint64_t begin = d_.thumb ? (pc | 1) : pc;
    return uc_emu_start(uc_, begin, textEnd_, 0, 0);
  }

  // Translated code carries the hooks that existed when it was translated, so adding or
  // removing one has to drop it.
  void flushTranslations() {
#ifdef uc_ctl_flush_tb
    uc_ctl_flush_tb(uc_);
#endif
  }

  void setPrecise(bool on) {
    if (on == precise_ || !cs_) return;
    if (on) {
      uc_hook_add(uc_, &preciseHook_, UC_HOOK_CODE, reinterpret_cast<void*>(&codeCb), this, 1, 0);
    } else {
      uc_hook_del(uc_, preciseHook_);
      preciseHook_ = 0;
    }
    precise_ = on;
    flushTranslations();
  }

  // One code hook per breakpoint address, so only those instructions call back.
  void syncBreakpointHooks() {
    if (bps_ == hookedBps_) return;
    for (uc_hook h : bpHooks_) uc_hook_del(uc_, h);
    bpHooks_.clear();
    for (uint32_t a : bps_) {
      uc_hook h;
      if (uc_hook_add(uc_, &h, UC_HOOK_CODE, reinterpret_cast<void*>(&bpCb), this, a, a) == UC_ERR_OK)
        bpHooks_.push_back(h);
    }
    hookedBps_ = bps_;
    flushTranslations();
  }

  // How many instructions the `size` bytes at `addr` hold.
  uint32_t countInsns(uint64_t addr, uint64_t size) const {
    if (!cs_ || size == 0 || size > (1u << 20)) return 0;
    std::vector<uint8_t> buf(size);
    if (uc_mem_read(uc_, addr, buf.data(), size) != UC_ERR_OK) return 0;
    const uint8_t* code = buf.data();
    size_t left = buf.size();
    uint64_t at = addr;
    uint32_t n = 0;
    cs_insn* insn = cs_malloc(cs_);
    while (left > 0) {
      if (cs_disasm_iter(cs_, &code, &left, &at, insn)) {
        n++;
      } else {  // bytes Capstone cannot decode but the CPU ran: count them as one instruction
        n++;
        break;
      }
    }
    cs_free(insn, 1);
    return n;
  }

  uint32_t blockInsns(uint64_t addr, uint32_t size) {
    auto it = blockCount_.find(addr);
    if (it != blockCount_.end() && it->second.first == size) return it->second.second;
    uint32_t n = countInsns(addr, size);
    blockCount_[addr] = {size, n};
    return n;
  }

  static void blockCb(uc_engine* uc, uint64_t addr, uint32_t size, void* user) {
    auto* t = static_cast<UnicornTarget*>(user);
    if (t->isa_ && t->blockBreaksIsa(addr, size)) {  // stop before the block runs
      t->inBlock_ = false;
      uc_emu_stop(uc);
      return;
    }
    if (t->precise_) return;  // codeCb counts every instruction
    if (t->seenBlock_) t->first_ = false;  // an instruction has run in this run
    t->seenBlock_ = true;
    uint32_t n = t->blockInsns(addr, size);
    if (t->limit_ >= 0 && t->steps_ + n > static_cast<uint64_t>(t->limit_)) {
      t->overflow_ = true;  // stop before the block; run() finishes it exactly
      t->inBlock_ = false;
      uc_emu_stop(uc);
      return;
    }
    t->steps_ += n;
    t->inBlock_ = true;
    t->curBlockEnd_ = addr + size;
  }

  static void bpCb(uc_engine* uc, uint64_t addr, uint32_t, void* user) {
    auto* t = static_cast<UnicornTarget*>(user);
    if (t->precise_) return;  // codeCb checks breakpoints itself
    if (t->first_ && t->skipBp_ && addr == t->startPc_) {
      t->first_ = false;  // continuing from this breakpoint
      return;
    }
    if (!t->bps_.count(static_cast<uint32_t>(addr))) return;
    // The block hook counted this whole block, but this instruction and the rest of it have not run.
    if (t->inBlock_ && addr < t->curBlockEnd_) t->steps_ -= t->countInsns(addr, t->curBlockEnd_ - addr);
    t->inBlock_ = false;
    t->reason_ = Reason::Breakpoint;
    uc_emu_stop(uc);
  }

  static void codeCb(uc_engine* uc, uint64_t addr, uint32_t, void* user) {
    auto* t = static_cast<UnicornTarget*>(user);
    bool skip = t->first_ && t->skipBp_;
    t->first_ = false;
    if (!skip && t->bps_.count(static_cast<uint32_t>(addr))) {
      t->reason_ = Reason::Breakpoint;
      uc_emu_stop(uc);
      return;
    }
    if (t->limit_ >= 0 && t->steps_ >= static_cast<uint64_t>(t->limit_)) {
      t->reason_ = Reason::MaxSteps;
      uc_emu_stop(uc);
      return;
    }
    t->steps_++;
  }

  static void intrCb(uc_engine* uc, uint32_t intno, void* user) {
    auto* t = static_cast<UnicornTarget*>(user);
    std::string exc = t->cpuException(intno);
    if (!exc.empty()) {
      t->fail(exc);
      uc_emu_stop(uc);
      return;
    }
    try {
      t->service(intno);
    } catch (const SimException& e) {
      t->fail(e.msg);
    }
    if (t->reason_ == Reason::Error || t->exited_) uc_emu_stop(uc);
  }

  static bool memCb(uc_engine*, uc_mem_type type, uint64_t addr, int size, int64_t, void* user) {
    auto* t = static_cast<UnicornTarget*>(user);
    char buf[96];
    const char* what = type == UC_MEM_READ_UNMAPPED    ? "read from unmapped memory"
                       : type == UC_MEM_WRITE_UNMAPPED ? "write to unmapped memory"
                       : type == UC_MEM_FETCH_UNMAPPED ? "instruction fetch from unmapped memory"
                       : type == UC_MEM_WRITE_PROT     ? "write to read-only memory"
                       : type == UC_MEM_READ_PROT      ? "read from protected memory"
                       : type == UC_MEM_FETCH_PROT     ? "instruction fetch from non-executable memory"
                                                       : "bad memory access";
    snprintf(buf, sizeof buf, "%s at 0x%08llx (%d bytes)", what, static_cast<unsigned long long>(addr), size);
    t->memErr_ = buf;
    return false;
  }

  // A CPU exception other than the service call (svc, ecall, int 0x80), as an error
  // message; "" for the service call. Unicorn reports QEMU's exception numbers.
  std::string cpuException(uint32_t intno) const {
    const uint32_t pc = 0;  // the error report adds the stopped pc
    switch (d_.ucArch) {
      case UC_ARCH_ARM:
      case UC_ARCH_ARM64:
        if (intno == 2) return "";  // EXCP_SWI: svc
        if (intno == 1) return illegalAt(pc);  // EXCP_UDEF
        return "CPU exception " + std::to_string(intno);
      case UC_ARCH_RISCV:
        if (intno == 8 || intno == 9 || intno == 11) return "";  // ecall from U, S or M mode
        if (intno == 2) return illegalAt(pc);
        if (intno == 3) return "ebreak";
        return "CPU exception " + std::to_string(intno);
      default:
        return "";  // x86: service() checks for int 0x80
    }
  }

  std::string illegalAt(uint32_t) const {
    return "illegal instruction: not an instruction of the " + (d_.chip.empty() ? d_.name : d_.chip);
  }

  // Unicorn's CPU models run some instructions their chip lacks (its Cortex-M0 runs Thumb-2),
  // so on a board each block is checked against the chip's instruction set the first time it
  // runs. True (and the run fails) when it holds one the chip does not have.
  bool blockBreaksIsa(uint64_t addr, uint32_t size) {
    auto it = isaChecked_.find(addr);
    if (it != isaChecked_.end() && it->second == size) return false;
    std::vector<uint8_t> buf(size);
    if (size == 0 || size > (1u << 20) || uc_mem_read(uc_, addr, buf.data(), size) != UC_ERR_OK) return false;
    const uint8_t* code = buf.data();
    size_t left = buf.size();
    uint64_t at = addr;
    cs_insn* insn = cs_malloc(isa_);
    bool bad = false;
    while (left > 0 && !bad) {
      uint64_t here = at;
      const uint8_t* start = code;
      if (!cs_disasm_iter(isa_, &code, &left, &at, insn)) break;
      std::string what;
      if (forbiddenInsn(start, static_cast<size_t>(code - start), here, what)) {
        fail("illegal instruction '" + what + "': not an instruction of the " + d_.chip);
        failPc_ = static_cast<int64_t>(here);
        bad = true;
      }
    }
    cs_free(insn, 1);
    if (!bad) isaChecked_[addr] = size;
    return bad;
  }

  void fail(const std::string& msg) {
    errMsg_ = msg;
    reason_ = Reason::Error;
  }

  void out(const std::string& s) {
    if (hooks_ && hooks_->out) hooks_->out(s);
    else {
      outbuf_ += s;
      if (outbuf_.size() > 4096) flushIo();
    }
  }
  int getChar() {
    if (hooks_ && hooks_->getChar) return hooks_->getChar();
    return getchar();
  }
  bool readLine(std::string& line) {
    line.clear();
    for (;;) {
      int c = getChar();
      if (c < 0) return !line.empty();
      if (c == '\n') return true;
      line += static_cast<char>(c);
    }
  }

  void service(uint32_t intno) {
    if (d_.x86 && intno != 0x80) {
      fail("unhandled interrupt " + std::to_string(intno) + " (use int 0x80 for services)");
      return;
    }
    uint32_t num = static_cast<uint32_t>(readReg(d_.abi.num));
    uint64_t arg = readReg(d_.abi.arg);
    uint32_t a32 = static_cast<uint32_t>(arg);
    switch (num) {
      case 1: out(std::to_string(static_cast<int32_t>(a32))); break;
      case 4: {
        std::string s;
        for (uint32_t a = a32; s.size() < (1u << 20); a++) {
          char c = 0;
          if (uc_mem_read(uc_, a, &c, 1) != UC_ERR_OK) { fail("print string: unmapped address"); return; }
          if (!c) break;
          s += c;
        }
        out(s);
        break;
      }
      case 5: {
        std::string line;
        if (!readLine(line)) { fail("read int: end of input"); return; }
        char* e = nullptr;
        long v = strtol(trimStr(line).c_str(), &e, 0);
        if (trimStr(line).empty() || *e) { fail("read int: invalid integer input"); return; }
        uint64_t r = static_cast<uint32_t>(v);
        uc_reg_write(uc_, d_.abi.ret, &r);
        break;
      }
      case 10: exitCode_ = 0; exited_ = true; break;
      case 11: out(std::string(1, static_cast<char>(a32))); break;
      case 12: {
        int c = getChar();
        uint64_t r = static_cast<uint32_t>(c);
        uc_reg_write(uc_, d_.abi.ret, &r);
        break;
      }
      case 17: exitCode_ = static_cast<int>(a32); exited_ = true; break;
      default: fail("unknown service " + std::to_string(num)); break;
    }
    if (d_.ucArch == UC_ARCH_RISCV && !exited_ && reason_ != Reason::Error) {
      uint64_t pc = readReg(d_.pcReg);  // ecall: resume after it
      (void)pc;
    }
  }

  ArchDef d_;
  TargetInfo info_;
  std::vector<RegInfo> regs_;
  uc_engine* uc_ = nullptr;
  csh cs_ = 0;
  csh isa_ = 0;  // with details: checks a board's instruction set (see forbiddenInsn)
  std::unordered_map<uint64_t, uint32_t> isaChecked_;  // block addr -> size, checked
  int64_t failPc_ = -1;  // where a run failed, when not the stopped pc
  bool loaded_ = false;
  uint32_t textEnd_ = 0;
  uint64_t steps_ = 0;
  int64_t limit_ = -1;
  bool skipBp_ = true, first_ = true, exited_ = false;
  // Block counting: see load().
  bool precise_ = false, overflow_ = false, seenBlock_ = false, inBlock_ = false;
  uint64_t startPc_ = 0, curBlockEnd_ = 0;
  uc_hook preciseHook_ = 0;
  std::vector<uc_hook> bpHooks_;
  std::unordered_set<uint32_t> hookedBps_;
  std::unordered_map<uint64_t, std::pair<uint32_t, uint32_t>> blockCount_;  // addr -> (size, insns)
  Reason reason_ = Reason::None;
  int exitCode_ = 0;
  std::string errMsg_, memErr_, outbuf_;
  uint32_t errPc_ = 0;
  std::unordered_set<uint32_t> bps_;
  IoHooks* hooks_ = nullptr;
};

// ---------------------------------------------------------------- board files
// A board file (JSON) describes a board built on one of the instruction-set targets: its
// CPU, the features that CPU lacks, its memory map, where code, data and the stack go, and
// its clock. See README.md, "Board files". Loaded boards behave exactly like built-in ones.

namespace {

std::mutex g_boardsMu;
std::vector<ArchDef> g_userBoards;

const ArchDef* builtIn(const std::string& id) {
  for (const auto& d : archs())
    if (d.id == id) return &d;
  return nullptr;
}

const ArchDef* baseArch(const std::string& base) {
  const ArchDef* d = builtIn(base);
  return d && d->kind == TargetKind::Isa ? d : nullptr;
}

// A short instruction-set label for a board on `base`.
std::string isaLabel(const std::string& base) {
  if (base == "thumb") return "ARM Thumb";
  if (base == "arm") return "ARM A32";
  if (base == "aarch64") return "ARM A64";
  if (base == "x86") return "IA-32";
  return "RV32IM";
}

std::string hexText(uint64_t v) {
  char b[24];
  snprintf(b, sizeof b, "0x%08llX", static_cast<unsigned long long>(v));
  return b;
}

// Sizes are written the way people write them: "64K", "2M", "1G"; else in hex.
std::string sizeText(uint64_t n) {
  if (n && n % (1ull << 30) == 0) return std::to_string(n >> 30) + "G";
  if (n && n % (1ull << 20) == 0) return std::to_string(n >> 20) + "M";
  if (n && n % 1024 == 0) return std::to_string(n >> 10) + "K";
  return hexText(n);
}

// An address: a number, or a string in hex ("0x20000000") or decimal.
bool parseAddr(const json::J& v, uint64_t& out) {
  if (v.t == json::J::Num) {
    if (v.n < 0 || v.n != static_cast<double>(static_cast<uint64_t>(v.n))) return false;
    out = static_cast<uint64_t>(v.n);
    return true;
  }
  if (v.t != json::J::Str || v.s.empty()) return false;
  std::string s;
  for (char c : v.s)
    if (c != '_') s += c;  // 0x2000_0000
  char* end = nullptr;
  errno = 0;
  unsigned long long n = strtoull(s.c_str(), &end, 0);
  if (errno || end == s.c_str() || *end) return false;
  out = n;
  return true;
}

// A size: like an address, or with a K, M or G suffix ("264K").
bool parseSize(const json::J& v, uint64_t& out) {
  if (v.t == json::J::Str && !v.s.empty()) {
    char last = static_cast<char>(toupper(static_cast<unsigned char>(v.s.back())));
    int shift = last == 'K' ? 10 : last == 'M' ? 20 : last == 'G' ? 30 : 0;
    if (shift) {
      json::J num = json::J::str(v.s.substr(0, v.s.size() - 1));
      uint64_t n = 0;
      if (!parseAddr(num, n) || n > (1ull << 34)) return false;
      out = n << shift;
      return true;
    }
  }
  return parseAddr(v, out);
}

bool validId(const std::string& id) {
  if (id.empty() || id.size() > 32 || !(islower(static_cast<unsigned char>(id[0])) || isdigit(static_cast<unsigned char>(id[0]))))
    return false;
  for (char c : id)
    if (!(islower(static_cast<unsigned char>(c)) || isdigit(static_cast<unsigned char>(c)) || c == '-' || c == '_')) return false;
  return true;
}

// Builds a board from a board file. Returns "" or what is wrong with it.
std::string boardFromJson(const json::J& j, ArchDef& d) {
  using json::J;
  if (j.t != J::Obj) return "a board file is a JSON object ({ ... })";
  static const char* const kKeys[] = {"id", "name", "description", "base", "cpu", "clockMHz",
                                      "memory", "code", "data", "stack", "lacks"};
  for (const auto& kv : j.o) {
    bool known = false;
    for (const char* k : kKeys) known = known || kv.first == k;
    if (!known) return "unknown field \"" + kv.first + "\" (fields: id, name, description, base, cpu, clockMHz, memory, code, data, stack, lacks)";
  }
  const std::string id = j["id"].strOr("");
  if (!validId(id)) return "\"id\" must be 1 to 32 lower-case letters, digits, '-' or '_', starting with a letter or digit";
  if (id == "mips" || builtIn(id)) return "\"id\": '" + id + "' is a built-in target; choose another id";
  const std::string name = j["name"].strOr("");
  if (name.empty()) return "\"name\" is missing (the name shown in the Target menu)";
  const std::string base = j["base"].strOr("");
  const ArchDef* b = baseArch(base);
  if (!b) return "\"base\" must be one of thumb, arm, aarch64, x86, rv32 (the instruction set the board is built on)";

  d = *b;
  d.kind = TargetKind::Board;
  d.id = id;
  d.boardId = id;
  d.name = name;
  d.boardName = name;

  // CPU
  const auto& cpus = cpusFor(base);
  std::string cpu = j["cpu"].strOr(b->cpuName);
  const NamedCpu* nc = nullptr;
  for (const auto& c : cpus)
    if (cpu == c.id) nc = &c;
  if (!nc) {
    std::string list;
    for (const auto& c : cpus) list += (list.empty() ? "" : ", ") + std::string(c.id);
    return "\"cpu\": '" + cpu + "' is not a " + base + " CPU (one of: " + list + ")";
  }
  d.cpuName = nc->id;
  d.cpuModel = nc->model;
  d.chip = nc->name;

  // Features the CPU lacks
  d.lacks.clear();
  const J& lacks = j["lacks"];
  if (lacks.t != J::Null && lacks.t != J::Arr) return "\"lacks\" must be a list, like [\"fpu\", \"dsp\"]";
  for (const auto& v : lacks.a) {
    bool ok = false;
    for (const auto& f : featuresFor(base)) ok = ok || v.strOr("") == f.id;
    if (!ok) {
      std::string list;
      for (const auto& f : featuresFor(base)) list += (list.empty() ? "" : ", ") + std::string(f.id);
      return "\"lacks\": '" + v.strOr("?") + "' is not a " + base + " feature (one of: " + list + ")";
    }
    d.lacks.push_back(v.s);
  }
  d.forbid = featureGroups(base, d.lacks);
  d.isa = isaLabel(base);
  if (!d.lacks.empty()) {
    d.isa += " without";
    for (size_t i = 0; i < d.lacks.size(); i++) d.isa += (i ? ", " : " ") + d.lacks[i];
  }

  // Clock
  const J& clk = j["clockMHz"];
  d.clockHz = 0;
  if (clk.t != J::Null) {
    if (clk.t != J::Num || !(clk.n > 0) || clk.n > 100000) return "\"clockMHz\" must be a number of MHz, like 125";
    d.clockHz = static_cast<uint32_t>(clk.n * 1e6 + 0.5);
  }

  // Memory
  const J& mem = j["memory"];
  if (mem.t != J::Arr || mem.a.empty()) return "\"memory\" must list the board's memory regions";
  if (mem.a.size() > 16) return "\"memory\": at most 16 regions";
  d.regions.clear();
  uint64_t total = 0;
  for (size_t i = 0; i < mem.a.size(); i++) {
    const J& r = mem.a[i];
    std::string at = "\"memory\" region " + std::to_string(i + 1);
    if (r.t != J::Obj) return at + " must be an object with name, base, size and access";
    for (const auto& kv : r.o)
      if (kv.first != "name" && kv.first != "base" && kv.first != "size" && kv.first != "access")
        return at + ": unknown field \"" + kv.first + "\" (fields: name, base, size, access)";
    MemRegion m;
    m.name = r["name"].strOr("");
    if (m.name.empty()) return at + ": \"name\" is missing";
    at = "\"memory\" region '" + m.name + "'";
    uint64_t rb = 0, rs = 0;
    if (!parseAddr(r["base"], rb)) return at + ": \"base\" must be an address, like \"0x20000000\"";
    if (!parseSize(r["size"], rs) || rs == 0) return at + ": \"size\" must be a size, like \"264K\", \"2M\" or \"0x42000\"";
    if (rb % 4096 || rs % 4096) return at + ": base and size must be multiples of 4 KB (0x1000)";
    if (rb + rs > (1ull << 32)) return at + ": it ends past 4 GiB (addresses are 32-bit)";
    std::string acc = r["access"].strOr("");
    if (acc.empty() || acc.find_first_not_of("rwx") != std::string::npos)
      return at + ": \"access\" must be letters from rwx, like \"rx\" for flash or \"rw\" for RAM";
    m.base = static_cast<uint32_t>(rb);
    m.size = static_cast<uint32_t>(rs);
    m.read = acc.find('r') != std::string::npos;
    m.write = acc.find('w') != std::string::npos;
    m.exec = acc.find('x') != std::string::npos;
    total += rs;
    d.regions.push_back(m);
  }
  if (total > (2ull << 30)) return "\"memory\": at most 2 GiB in all";
  if (base == "thumb") {  // every Cortex-M has it; see archs()
    for (const auto& r : b->regions)
      if (r.name == "Private Peripheral Bus") d.regions.push_back(r);
  }
  for (size_t i = 0; i < d.regions.size(); i++)
    for (size_t k = i + 1; k < d.regions.size(); k++) {
      const MemRegion &p = d.regions[i], &q = d.regions[k];
      if (static_cast<uint64_t>(p.base) < static_cast<uint64_t>(q.base) + q.size &&
          static_cast<uint64_t>(q.base) < static_cast<uint64_t>(p.base) + p.size)
        return "\"memory\": '" + p.name + "' and '" + q.name + "' overlap" +
               (q.name == "Private Peripheral Bus" ? " (Cortex-M boards always have the Private Peripheral Bus at 0xE0000000)" : "");
    }
  auto within = [&](uint64_t a, uint64_t n, bool needExec, bool needWrite) -> const MemRegion* {
    for (const auto& r : d.regions)
      if (a >= r.base && a + n <= static_cast<uint64_t>(r.base) + r.size && (!needExec || r.exec) && (!needWrite || r.write))
        return &r;
    return nullptr;
  };

  // Where code, data and the stack go: by default the first executable region, the first
  // writable region that is not executable (else any writable one), and the top of that.
  const MemRegion* codeR = nullptr;
  const MemRegion* dataR = nullptr;
  for (const auto& r : d.regions)
    if (r.exec && !codeR) codeR = &r;
  for (const auto& r : d.regions)
    if (r.write && !r.exec && !dataR && r.name != "Private Peripheral Bus") dataR = &r;
  for (const auto& r : d.regions)
    if (r.write && !dataR && r.name != "Private Peripheral Bus") dataR = &r;
  uint64_t code = codeR ? codeR->base : 0, data = dataR ? dataR->base : 0, stack = 0;
  if (j.get("code") && !parseAddr(j["code"], code)) return "\"code\" must be an address";
  if (j.get("data") && !parseAddr(j["data"], data)) return "\"data\" must be an address";
  if (!within(code, b->instrAlign, true, false))
    return codeR || j.get("code") ? "\"code\" (" + hexText(code) + ") must be inside a region with x access"
                                  : "\"memory\" needs a region with x access for the code";
  if (code % b->instrAlign) return "\"code\" must be a multiple of " + std::to_string(b->instrAlign);
  if (!within(data, 1, false, false)) return "\"data\" (" + hexText(data) + ") must be inside a memory region";
  const MemRegion* dr = within(data, 1, false, true);
  if (dr) stack = static_cast<uint64_t>(dr->base) + dr->size;
  else if (dataR) stack = static_cast<uint64_t>(dataR->base) + dataR->size;
  if (j.get("stack") && !parseAddr(j["stack"], stack)) return "\"stack\" must be an address";
  if (stack < 16 || !within(stack - 16, 16, false, true))
    return "\"stack\" (" + hexText(stack) + ", the initial stack pointer) must be the top of, or inside, a region with w access";
  if (stack % 16) return "\"stack\" must be a multiple of 16";
  d.textBase = static_cast<uint32_t>(code);
  d.dataBase = static_cast<uint32_t>(data);
  d.stackTop = static_cast<uint32_t>(stack);

  // Description: as given, or made from the memory map and clock.
  d.boardDesc = j["description"].strOr("");
  if (d.boardDesc.empty()) {
    for (const auto& r : d.regions) {
      if (r.name == "Private Peripheral Bus") continue;
      if (!d.boardDesc.empty()) d.boardDesc += ", ";
      d.boardDesc += r.name + " " + sizeText(r.size) + " at " + hexText(r.base) +
                     (!r.write ? " (read-only)" : !r.exec ? " (no execute)" : "");
    }
    d.boardDesc += std::string(d.clockHz ? ", " + std::to_string(d.clockHz / 1000000) + " MHz" : "") + ". " + d.chip + ".";
  }
  return "";
}

json::J boardToJson(const ArchDef& d) {
  using json::J;
  J j = J::obj();
  j.set("id", J::str(d.id));
  j.set("name", J::str(d.name));
  j.set("description", J::str(d.boardDesc));
  j.set("base", J::str(d.base));
  j.set("cpu", J::str(d.cpuName));
  if (d.clockHz) j.set("clockMHz", J::num(d.clockHz / 1e6));
  J mem = J::arr();
  for (const auto& r : d.regions) {
    if (d.base == "thumb" && r.name == "Private Peripheral Bus") continue;  // added to every Cortex-M board
    J m = J::obj();
    m.set("name", J::str(r.name));
    m.set("base", J::str(hexText(r.base)));
    m.set("size", J::str(sizeText(r.size)));
    m.set("access", J::str(std::string(r.read ? "r" : "") + (r.write ? "w" : "") + (r.exec ? "x" : "")));
    mem.push(m);
  }
  j.set("memory", mem);
  j.set("code", J::str(hexText(d.textBase)));
  j.set("data", J::str(hexText(d.dataBase)));
  j.set("stack", J::str(hexText(d.stackTop)));
  J lacks = J::arr();
  for (const auto& l : d.lacks) lacks.push(J::str(l));
  j.set("lacks", lacks);
  return j;
}

bool readFile(const std::filesystem::path& p, std::string& out) {
  std::ifstream in(p, std::ios::binary);
  if (!in) return false;
  std::ostringstream ss;
  ss << in.rdbuf();
  out = ss.str();
  return true;
}

std::vector<ArchDef> userBoards() {
  std::lock_guard<std::mutex> lk(g_boardsMu);
  return g_userBoards;
}

}  // namespace

std::vector<std::string> reloadBoardFiles() {
  namespace fs = std::filesystem;
  std::vector<std::string> problems;
  std::vector<ArchDef> boards;
  for (const auto& dir : boardDirs()) {
    std::error_code ec;
    fs::path dp = fs::u8path(dir);
    if (!fs::is_directory(dp, ec)) continue;
    std::vector<fs::path> files;
    for (const auto& e : fs::directory_iterator(dp, ec))
      if (e.path().extension() == ".json") files.push_back(e.path());
    std::sort(files.begin(), files.end());
    for (const auto& f : files) {
      const std::string where = f.u8string();
      std::string text;
      json::J j;
      if (!readFile(f, text)) { problems.push_back(where + ": cannot read the file"); continue; }
      if (!json::parseJson(text, j)) { problems.push_back(where + ": not valid JSON"); continue; }
      ArchDef d;
      std::string err = boardFromJson(j, d);
      if (err.empty()) {
        for (const auto& o : boards)
          if (o.id == d.id) err = "\"id\": '" + d.id + "' is also defined in " + o.source;
      }
      if (!err.empty()) { problems.push_back(where + ": " + err); continue; }
      d.source = where;
      boards.push_back(d);
    }
  }
  std::lock_guard<std::mutex> lk(g_boardsMu);
  g_userBoards = boards;
  return problems;
}

std::string boardFileJson(const std::string& id) {
  if (const ArchDef* d = builtIn(id)) return json::toText(boardToJson(*d), 2);
  for (const auto& d : userBoards())
    if (d.id == id) return json::toText(boardToJson(d), 2);
  return "";
}

std::string boardOptionsJson() {
  using json::J;
  J bases = J::arr();
  for (const char* base : {"thumb", "arm", "aarch64", "x86", "rv32"}) {
    const ArchDef* b = baseArch(base);
    if (!b) continue;
    J o = J::obj();
    o.set("id", J::str(base));
    o.set("name", J::str(b->name));
    o.set("cpu", J::str(b->cpuName));
    J cpus = J::arr();
    for (const auto& c : cpusFor(base)) {
      J cj = J::obj();
      cj.set("id", J::str(c.id));
      cj.set("name", J::str(c.name));
      cpus.push(cj);
    }
    o.set("cpus", cpus);
    J feats = J::arr();
    for (const auto& f : featuresFor(base)) {
      J fj = J::obj();
      fj.set("id", J::str(f.id));
      fj.set("what", J::str(f.what));
      feats.push(fj);
    }
    o.set("features", feats);
    o.set("instrAlign", J::num(b->instrAlign));
    bases.push(o);
  }
  J dirs = J::arr();
  for (const auto& d : boardDirs()) dirs.push(J::str(d));
  J out = J::obj();
  out.set("bases", bases);
  out.set("dirs", dirs);
  return json::toText(out);
}

std::string saveBoardFile(const std::string& text, bool inFolder, const std::string& replaceId, std::string* savedPath) {
  namespace fs = std::filesystem;
  json::J j;
  if (!json::parseJson(text, j)) return "not valid JSON";
  ArchDef d;
  std::string err = boardFromJson(j, d);
  if (!err.empty()) return err;
  const ArchDef* old = nullptr;
  std::vector<ArchDef> current = userBoards();
  for (const auto& o : current) {
    if (o.id == replaceId) old = &o;
    if (o.id == d.id && o.id != replaceId) return "a board with the id '" + d.id + "' already exists (" + o.source + ")";
  }
  auto dirs = boardDirs();
  if (dirs.size() < 2) return "no folder for board files";
  fs::path dir = fs::u8path(dirs[inFolder ? 1 : 0]);
  std::error_code ec;
  fs::create_directories(dir, ec);
  fs::path file = dir / fs::u8path(d.id + ".json");
  {
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    if (!out) return "cannot write " + file.u8string();
    out << json::toText(j, 2) << "\n";
    if (!out) return "cannot write " + file.u8string();
  }
  if (old && fs::u8path(old->source) != file) fs::remove(fs::u8path(old->source), ec);  // renamed or moved
  if (savedPath) *savedPath = file.u8string();
  reloadBoardFiles();
  return "";
}

std::string deleteBoardFile(const std::string& id) {
  for (const auto& d : userBoards())
    if (d.id == id) {
      std::error_code ec;
      if (!std::filesystem::remove(std::filesystem::u8path(d.source), ec)) return "cannot delete " + d.source;
      reloadBoardFiles();
      return "";
    }
  return builtIn(id) ? "'" + id + "' is built in; only boards from board files can be deleted" : "no board '" + id + "'";
}

std::string checkBoardFile(const std::string& text, std::string* summary) {
  json::J j;
  if (!json::parseJson(text, j)) return "not valid JSON";
  ArchDef d;
  std::string err = boardFromJson(j, d);
  if (!err.empty()) return err;
  if (summary) {
    std::string s = d.id + ": " + d.name + "\n  CPU: " + d.chip + " (" + d.base + " instruction set)";
    if (!d.lacks.empty()) {
      s += ", without";
      for (size_t i = 0; i < d.lacks.size(); i++) s += (i ? ", " : " ") + d.lacks[i];
    }
    if (d.clockHz) s += "\n  Clock: " + std::to_string(d.clockHz / 1e6).substr(0, std::to_string(d.clockHz / 1e6).find('.')) + " MHz";
    for (const auto& r : d.regions)
      s += "\n  " + r.name + ": " + sizeText(r.size) + " at " + hexText(r.base) + " (" + (r.read ? "r" : "") + (r.write ? "w" : "") +
           (r.exec ? "x" : "") + ")";
    s += "\n  Code at " + hexText(d.textBase) + ", data at " + hexText(d.dataBase) + ", stack pointer " + hexText(d.stackTop);
    *summary = s;
  }
  return "";
}

std::vector<TargetInfo> unicornTargetInfos() {
  std::vector<TargetInfo> v;
  for (const auto& d : archs()) v.push_back(UnicornTarget(d).info());
  for (const auto& d : userBoards()) v.push_back(UnicornTarget(d).info());
  return v;
}

std::unique_ptr<Target> makeUnicornTarget(const std::string& id) {
  for (const auto& d : archs())
    if (d.id == id) return std::unique_ptr<Target>(new UnicornTarget(d));
  for (const auto& d : userBoards())
    if (d.id == id) return std::unique_ptr<Target>(new UnicornTarget(d));
  return nullptr;
}
#endif  // TITAN_UNICORN

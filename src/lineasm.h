// SPDX-License-Identifier: GPL-2.0-or-later
// A small assembler front end shared by the non-MIPS targets: sections, labels,
// data directives, and a layout loop that settles instruction sizes (x86 and
// Thumb pick shorter encodings for near labels). The instruction encoder is
// plugged in (Keystone for ARM, AArch64 and x86; our own for RISC-V).
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "assembler.h"

using SymbolResolver = std::function<bool(const std::string& name, uint64_t& value)>;

enum class LiteralPool { None, Arm, Thumb };

struct LineDialect {
  uint32_t textBase = 0, dataBase = 0;
  std::vector<std::string> comments;  // line comment markers, e.g. "@", "//", ";"
  uint32_t instrAlign = 1;            // text alignment in bytes
  // `ldr rd, =value` (ARM and Thumb): the value goes in a pool after the code or at .ltorg,
  // and the load becomes a PC-relative ldr.
  LiteralPool literals = LiteralPool::None;
  // Encodes one instruction at addr. `resolve` maps labels to addresses.
  std::function<bool(const std::string& stmt, uint32_t addr, const SymbolResolver& resolve,
                     std::vector<uint8_t>& out, std::string& err)>
      encode;
};

Program assembleLines(const std::vector<std::string>& files, const std::map<std::string, std::string>* sources,
                      const LineDialect& d);

// Integer or `label[+-N]` expression for directives and encoders; false if unresolved.
bool evalExpr(const std::string& s, const SymbolResolver& resolve, int64_t& out);
std::string trimStr(const std::string& s);

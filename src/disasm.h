// SPDX-License-Identifier: GPL-2.0-or-later
// Disassembler for MIPS32 words (used for the GUI's "Basic" column).
#pragma once
#include <cstdint>
#include <string>

std::string disassemble(uint32_t word, uint32_t pc);
extern const char* const kRegNames[32];

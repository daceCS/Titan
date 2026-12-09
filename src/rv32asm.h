// SPDX-License-Identifier: GPL-2.0-or-later
// RV32IM instruction encoder (Keystone has no RISC-V): base integer set, multiply/divide,
// and the usual pseudo-instructions (li, la, mv, j, ret, call, beqz ...).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "lineasm.h"

bool rv32Encode(const std::string& stmt, uint32_t addr, const SymbolResolver& resolve, std::vector<uint8_t>& out,
                std::string& err);
// Register by name (x5, t0, a0, s0/fp ...), -1 if not one.
int rv32RegNumber(const std::string& name);

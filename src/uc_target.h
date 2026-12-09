// SPDX-License-Identifier: GPL-2.0-or-later
// Targets built on Unicorn (CPU emulation), Keystone (assembling) and Capstone
// (disassembling): ARM Thumb, ARM, AArch64, x86 and RISC-V boards. Compiled only
// when those libraries are available (TITAN_UNICORN).
#pragma once
#include <memory>
#include <string>
#include <vector>

#include "target.h"

std::vector<TargetInfo> unicornTargetInfos();
std::unique_ptr<Target> makeUnicornTarget(const std::string& id);  // nullptr if unknown

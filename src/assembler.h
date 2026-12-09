// SPDX-License-Identifier: GPL-2.0-or-later
// MARS-compatible two-pass MIPS assembler: directives, pseudo-instructions,
// .eqv, .macro, .include, multiple files with .globl.
#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

struct SourceLoc {
  int file = 0;
  int line = 0;
};

struct AssembledWord {
  uint32_t addr;
  uint32_t word;
  SourceLoc loc;
  std::string source;  // the source statement that produced it
  std::string basic;   // basic instruction text (for listings)
  // Other instruction sets: the encoding is `bytes` (size of them); `word` holds the
  // first four, little-endian. MIPS leaves `bytes` empty and size at 4.
  uint8_t size = 4;
  std::vector<uint8_t> bytes;
};

struct DataChunk {
  uint32_t addr;
  std::vector<uint8_t> bytes;
};

struct Program {
  std::vector<std::string> files;
  std::vector<AssembledWord> text;   // user and kernel instructions
  std::vector<DataChunk> data;       // data, kdata, extern initial values
  std::map<std::string, uint32_t> globals;
  std::vector<std::map<std::string, uint32_t>> locals;  // per file
  uint32_t textEnd = 0;   // one past last user-text word
  uint32_t ktextEnd = 0;  // one past last kernel-text word
  uint32_t dataEnd = 0;
  std::vector<std::string> errors;
  std::vector<std::string> warnings;

  bool lookup(const std::string& name, uint32_t& addr) const;
  std::string describe(uint32_t addr) const;
};

struct AssemblerOptions {
  bool warningsAreErrors = false;
  bool allowPseudo = true;
  bool delayedBranching = false;
};

// sources (optional) supplies file contents by path instead of reading disk,
// e.g. an unsaved editor buffer.
Program assemble(const std::vector<std::string>& files, const AssemblerOptions& opts,
                 const std::map<std::string, std::string>* sources = nullptr);

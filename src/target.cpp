// SPDX-License-Identifier: GPL-2.0-or-later
#include "target.h"

#include <cstdlib>
#include <filesystem>

#include <cctype>

#include "target_mips.h"
#ifdef TITAN_UNICORN
#include "uc_target.h"
#endif

std::vector<TargetInfo> listTargets() {
  std::vector<TargetInfo> v;
  v.push_back(MipsTarget().info());
#ifdef TITAN_UNICORN
  for (TargetKind k : {TargetKind::Board, TargetKind::Isa})
    for (auto& t : unicornTargetInfos())
      if (t.kind == k) v.push_back(t);
#endif
  return v;
}

std::vector<std::string> boardDirs() {
  std::vector<std::string> v;
  const char* home = getenv("HOME");
  if (!home || !*home) home = getenv("USERPROFILE");
  v.push_back(std::string(home && *home ? home : ".") + "/.titan/boards");
  std::error_code ec;
  auto cwd = std::filesystem::current_path(ec);
  v.push_back((ec ? std::string(".") : cwd.u8string()) + "/boards");
  return v;
}

#ifndef TITAN_UNICORN
// Board files need the instruction-set targets, which need Unicorn.
std::vector<std::string> reloadBoardFiles() { return {}; }
std::string boardFileJson(const std::string&) { return ""; }
std::string boardOptionsJson() { return "{\"bases\":[],\"dirs\":[]}"; }
std::string saveBoardFile(const std::string&, bool, const std::string&, std::string*) {
  return "board files need the ARM, x86 and RISC-V targets (built with Unicorn, Keystone and Capstone)";
}
std::string deleteBoardFile(const std::string&) { return "no board files in this build"; }
std::string checkBoardFile(const std::string& t, std::string* s) { return saveBoardFile(t, false, "", s); }
#endif

const char* targetKindName(TargetKind k) {
  switch (k) {
    case TargetKind::Board: return "board";
    case TargetKind::Isa: return "isa";
    default: return "mips";
  }
}

std::unique_ptr<Target> makeTarget(const std::string& id) {
  if (id == "mips") return std::unique_ptr<Target>(new MipsTarget());
#ifdef TITAN_UNICORN
  return makeUnicornTarget(id);
#else
  return nullptr;
#endif
}

std::string detectTarget(const std::string& source) {
  size_t pos = 0;
  for (int line = 0; line < 12 && pos < source.size(); line++) {
    size_t end = source.find('\n', pos);
    if (end == std::string::npos) end = source.size();
    std::string l = source.substr(pos, end - pos);
    for (auto& ch : l) ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));
    pos = end + 1;
    size_t c = l.find_first_of("#;@/");
    size_t t = l.find("target:");
    if (c == std::string::npos || t == std::string::npos || t < c) continue;
    size_t a = l.find_first_not_of(" \t", t + 7);
    if (a == std::string::npos) continue;
    size_t b = a;
    while (b < l.size() && (isalnum(static_cast<unsigned char>(l[b])) || l[b] == '-' || l[b] == '_')) b++;
    std::string id = l.substr(a, b - a);
    for (auto& ch : id) ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));
    for (const auto& ti : listTargets())
      if (ti.id == id) return id;
  }
  return "";
}

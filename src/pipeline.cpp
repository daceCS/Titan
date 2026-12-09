// SPDX-License-Identifier: GPL-2.0-or-later
#include "pipeline.h"

#include <algorithm>
#include <sstream>

#include "disasm.h"

namespace {

const char* const kGpr[32] = {"$zero", "$at", "$v0", "$v1", "$a0", "$a1", "$a2", "$a3", "$t0", "$t1", "$t2",
                              "$t3",   "$t4", "$t5", "$t6", "$t7", "$s0", "$s1", "$s2", "$s3", "$s4", "$s5",
                              "$s6",   "$s7", "$t8", "$t9", "$k0", "$k1", "$gp", "$sp", "$fp", "$ra"};

std::string regName(int r) {
  if (r < 32) return kGpr[r];
  if (r == PipelineSim::HI) return "HI";
  if (r == PipelineSim::LO) return "LO";
  if (r == PipelineSim::FCC) return "FP flags";
  return "$f" + std::to_string(r - PipelineSim::F0);
}

std::string jsonText(const std::string& s) {
  std::string o = "\"";
  for (char c : s) {
    if (c == '"' || c == '\\') o += '\\';
    if (static_cast<unsigned char>(c) < 0x20) { o += ' '; continue; }
    o += c;
  }
  return o + "\"";
}

}  // namespace

PipelineSim::Use PipelineSim::decode(uint32_t w) {
  Use u;
  const int op = w >> 26, rs = (w >> 21) & 31, rt = (w >> 16) & 31, rd = (w >> 11) & 31, fn = w & 63;
  auto src = [&](int r) { if (r != 0 && u.nsrc < 6) u.src[u.nsrc++] = static_cast<uint8_t>(r); };
  auto dst = [&](int r) { if (r != 0 && u.ndst < 3) u.dst[u.ndst++] = static_cast<uint8_t>(r); };
  auto fsrc = [&](int f, bool pair) { src(F0 + f); if (pair && f < 31) src(F0 + f + 1); };
  auto fdst = [&](int f, bool pair) { dst(F0 + f); if (pair && f < 31) dst(F0 + f + 1); };
  switch (op) {
    case 0:  // SPECIAL
      switch (fn) {
        case 0: case 2: case 3: src(rt); dst(rd); break;                      // sll srl sra
        case 1: src(rs); src(FCC); src(rd); dst(rd); break;                   // movf movt
        case 4: case 6: case 7: src(rs); src(rt); dst(rd); break;             // sllv srlv srav
        case 8: src(rs); u.branch = true; break;                              // jr
        case 9: src(rs); dst(rd); u.branch = true; break;                     // jalr
        case 10: case 11: src(rs); src(rt); src(rd); dst(rd); break;          // movz movn
        case 12: src(2); src(4); src(5); src(6); src(7); dst(2); break;       // syscall
        case 16: src(HI); dst(rd); break;                                     // mfhi
        case 17: src(rs); dst(HI); break;                                     // mthi
        case 18: src(LO); dst(rd); break;                                     // mflo
        case 19: src(rs); dst(LO); break;                                     // mtlo
        case 24: case 25: case 26: case 27: src(rs); src(rt); dst(HI); dst(LO); break;
        default:
          if (fn >= 32 && fn <= 43) { src(rs); src(rt); dst(rd); }           // add ... sltu
          else if (fn >= 48 && fn <= 54) { src(rs); src(rt); }               // traps
      }
      break;
    case 1:  // REGIMM
      src(rs);
      if (rt == 0 || rt == 1 || rt == 16 || rt == 17) {
        u.branch = u.conditional = true;
        if (rt >= 16) dst(31);
      }
      break;
    case 2: u.jump = true; break;
    case 3: u.jump = true; dst(31); break;
    case 4: case 5: src(rs); src(rt); u.branch = u.conditional = true; break;
    case 6: case 7: src(rs); u.branch = u.conditional = true; break;
    case 15: dst(rt); break;  // lui
    case 17:                  // COP1
      if (rs == 0 || rs == 2) { fsrc(rd, false); dst(rt); }       // mfc1 (cfc1)
      else if (rs == 4 || rs == 6) { src(rt); fdst(rd, false); }  // mtc1 (ctc1)
      else if (rs == 8) { src(FCC); u.branch = u.conditional = true; }  // bc1f bc1t
      else if (rs == 16 || rs == 17 || rs == 20) {
        const bool d = rs == 17;
        const int s = rd, t = rt, fd = (w >> 6) & 31;
        if (fn >= 48) { fsrc(s, d); fsrc(t, d); dst(FCC); }             // c.cond
        else if (fn <= 3) { fsrc(s, d); fsrc(t, d); fdst(fd, d); }      // add sub mul div
        else if (fn == 17) { fsrc(s, d); src(FCC); fsrc(fd, d); fdst(fd, d); }  // movf movt
        else if (fn == 18 || fn == 19) { fsrc(s, d); src(rt); fsrc(fd, d); fdst(fd, d); }  // movz movn
        else {                                                          // one operand
          const bool outD = fn == 33 || (d && fn != 32 && fn != 36 && !(fn >= 12 && fn <= 15));
          fsrc(s, d); fdst(fd, outD);
        }
      }
      break;
    case 49: src(rs); fdst(rt, false); u.load = true; break;   // lwc1
    case 53: src(rs); fdst(rt, true); u.load = true; break;    // ldc1
    case 57: src(rs); fsrc(rt, false); u.store = true; break;  // swc1
    case 61: src(rs); fsrc(rt, true); u.store = true; break;   // sdc1
    default:
      if (op >= 8 && op <= 14) { src(rs); dst(rt); }                                  // addi ... xori
      else if (op >= 32 && op <= 38) { src(rs); if (op == 34 || op == 38) src(rt); dst(rt); u.load = true; }
      else if (op == 48) { src(rs); dst(rt); u.load = true; }                         // ll
      else if (op >= 40 && op <= 46) { src(rs); src(rt); u.store = true; }            // stores
      else if (op == 56) { src(rs); src(rt); dst(rt); u.store = true; }               // sc
  }
  return u;
}

void PipelineSim::reset() {
  rows_.clear();
  n_ = 0;
  firstF_ = 0;
  stalls_ = loadUse_ = flushed_ = forwards_ = branches_ = taken_ = 0;
}

uint64_t PipelineSim::cycles() const { return rows_.empty() ? 0 : rows_.back().e + 2 - firstF_ + 1; }

void PipelineSim::add(uint32_t pc, uint32_t word, bool delaySlot, const std::function<uint32_t(uint32_t)>& fetch) {
  Row k;
  k.pc = pc;
  k.word = word;
  k.use = decode(word);
  k.delaySlot = delaySlot;
  if (rows_.empty()) {
    k.f = firstF_ = 1;
    k.d = k.f + 1;
    k.e = k.d + 1;
  } else {
    const Row& prev = rows_.back();
    uint64_t f = prev.d;  // fetched when the one before moves on to ID
    // A taken branch or jump: the target is fetched only once it is decided, and what was
    // fetched after it in the meantime (after the delay slot, with delayed branching) is flushed.
    const size_t back = delaySlot ? 2 : 1;
    if (rows_.size() >= back) {
      Row& c = rows_[rows_.size() - back];
      if (c.use.branch || c.use.jump) {
        const uint32_t fallthrough = c.pc + (delaySlot ? 8 : 4);
        if (c.use.jump || !c.use.conditional || pc != fallthrough) {
          const uint64_t decided = c.use.jump || cfg.branchInId ? c.e - 1 : c.e;
          const uint64_t dNormal = std::max(f + 1, prev.e);
          if (decided + 2 > dNormal) {
            k.flushed = static_cast<uint32_t>(decided + 2 - dNormal);
            for (uint32_t j = 0; j < std::min<uint32_t>(k.flushed, 2); j++) k.wrong[j] = fetch ? fetch(fallthrough + 4 * j) : 0;
            k.wrongPc = fallthrough;
          }
          f = std::max(f, decided + 1);
          c.taken = true;
          k.redirect = true;
        }
      }
    }
    k.f = f;
    k.d = std::max(f + 1, prev.e);  // enters ID when the one before moves on to EX
    // Data hazards: the latest earlier instruction that writes each register this one reads.
    const bool inId = k.use.branch && cfg.branchInId;
    uint64_t e = k.d + 1;
    bool fromLoad = false;
    struct Dep { uint8_t reg; const Row* p; };
    std::vector<Dep> deps;
    for (int i = 0; i < k.use.nsrc; i++) {
      const uint8_t r = k.use.src[i];
      for (size_t j = rows_.size(); j-- > 0 && rows_.size() - j <= 3;) {
        const Row& p = rows_[j];
        if (std::find(p.use.dst, p.use.dst + p.use.ndst, r) == p.use.dst + p.use.ndst) continue;
        deps.push_back({r, &p});
        uint64_t need;
        if (!cfg.forwarding) need = p.e + 3;  // read from the register file in ID, after WB writes it
        else {
          const uint64_t ready = p.use.load ? p.e + 1 : p.e;  // the end of MEM or of EX
          need = inId ? ready + 2 : ready + 1;
        }
        if (need > e) { e = need; fromLoad = p.use.load; }
        break;
      }
    }
    k.e = e;
    k.stall = static_cast<uint32_t>(e - (k.d + 1));
    k.loadUse = k.stall > 0 && fromLoad;
    for (const Dep& dp : deps) {
      const uint64_t read = inId ? k.e - 1 : k.e;  // the cycle the value is used
      if (dp.p->e + 2 <= k.e - 1) continue;      // already in the register file
      Fwd fw;
      fw.reg = dp.reg;
      fw.to = inId ? 1 : 0;
      fw.from = dp.p->e + 1 == read ? 1 : 2;
      k.fwd.push_back(fw);
    }
  }
  n_++;
  stalls_ += k.stall;
  loadUse_ += k.loadUse;
  flushed_ += k.flushed;
  forwards_ += k.fwd.size();
  branches_ += k.use.branch || k.use.jump;
  taken_ += k.redirect;
  rows_.push_back(std::move(k));
  if (rows_.size() > kKeep) rows_.pop_front();
}

void PipelineSim::undo() {
  if (rows_.empty()) return;
  const Row& k = rows_.back();
  n_--;
  stalls_ -= k.stall;
  loadUse_ -= k.loadUse;
  flushed_ -= k.flushed;
  forwards_ -= k.fwd.size();
  branches_ -= k.use.branch || k.use.jump;
  taken_ -= k.redirect;
  if (k.redirect) {
    const size_t back = k.delaySlot ? 2 : 1;
    if (rows_.size() > back) rows_[rows_.size() - 1 - back].taken = false;
  }
  rows_.pop_back();
  if (rows_.empty()) reset();
}

std::string PipelineSim::json(int want) const {
  std::ostringstream js;
  js << "{\"forwarding\":" << (cfg.forwarding ? 1 : 0) << ",\"branchInId\":" << (cfg.branchInId ? 1 : 0)
     << ",\"instructions\":" << n_ << ",\"cycles\":" << cycles() << ",\"stalls\":" << stalls_ << ",\"loadUse\":" << loadUse_
     << ",\"flushed\":" << flushed_ << ",\"forwards\":" << forwards_ << ",\"branches\":" << branches_ << ",\"taken\":" << taken_
     << ",\"rows\":[";
  const size_t from = rows_.size() - std::min<size_t>(rows_.size(), std::max(0, want));
  bool first = true;
  for (size_t i = from; i < rows_.size(); i++) {
    const Row& k = rows_[i];
    // The flushed wrong-path fetches come just before the instruction fetched instead.
    for (uint32_t j = 0; j < std::min<uint32_t>(k.flushed, 2); j++) {
      const uint32_t pc = k.wrongPc + 4 * j;
      js << (first ? "" : ",") << "{\"wrong\":1,\"pc\":" << pc << ",\"text\":" << jsonText(disassemble(k.wrong[j], pc))
         << ",\"f\":" << (k.f - k.flushed + j) << ",\"until\":" << (k.f - 1) << "}";
      first = false;
    }
    js << (first ? "" : ",") << "{\"pc\":" << k.pc << ",\"text\":" << jsonText(disassemble(k.word, k.pc)) << ",\"f\":" << k.f
       << ",\"d\":" << k.d << ",\"e\":" << k.e << ",\"stall\":" << k.stall << ",\"lu\":" << (k.loadUse ? 1 : 0)
       << ",\"taken\":" << (k.taken ? 1 : 0) << ",\"fwd\":[";
    for (size_t j = 0; j < k.fwd.size(); j++)
      js << (j ? "," : "") << "[" << jsonText(regName(k.fwd[j].reg)) << "," << int(k.fwd[j].from) << "," << int(k.fwd[j].to) << "]";
    js << "]}";
    first = false;
  }
  js << "]}";
  return js.str();
}

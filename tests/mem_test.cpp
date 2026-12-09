// SPDX-License-Identifier: GPL-2.0-or-later
// Stress test for Memory (src/memory.h): many instances, alive together and
// created one after another, written into chunks nothing has touched yet, in
// bulk (writeBytes) and word by word, then read back (r8, r32 and readBytes).
// Untouched memory must read as zero.
//
// On Windows a chunk is committed on first touch. A bulk copy that faulted on
// the first touch and was resumed by the exception handler could store zeros for
// half its data (the resumed AVX registers had lost their upper halves); see
// Memory::prepare. Every write here lands in a chunk the instance never touched.
#include <cstdint>
#include <cstdio>
#include <memory>
#include <set>
#include <vector>

#include "memory.h"

namespace {

uint64_t rng = 0x9e3779b97f4a7c15ull;
uint32_t next() {
  rng ^= rng << 13;
  rng ^= rng >> 7;
  rng ^= rng << 17;
  return static_cast<uint32_t>(rng >> 16);
}

struct Instance {
  std::unique_ptr<Memory> mem{new Memory()};
  std::set<uint32_t> used;  // 64 KiB chunks touched so far
};

// Where programs put things (data, heap, stack, kernel data), plus anywhere else.
uint32_t pickChunk(Instance& in) {
  static const uint32_t regions[] = {0x1001, 0x1004, 0x7fff, 0x9000, 0x0040};
  for (;;) {
    uint32_t c = next() % 4 ? regions[next() % 5] + next() % 48 : next() % 0xffff;
    if (!in.used.count(c) && !in.used.count(c + 1)) {
      in.used.insert(c);
      in.used.insert(c + 1);
      return c;
    }
  }
}

}  // namespace

int main(int argc, char** argv) {
  const int rounds = argc > 1 ? atoi(argv[1]) : 300;
  std::vector<std::unique_ptr<Instance>> live;
  int created = 0, writes = 0, bad = 0;
  std::vector<uint8_t> want, got;
  for (int r = 0; r < rounds; r++) {
    // keep one to three instances alive, replacing some each round
    while (live.size() < 1 + next() % 3) {
      live.emplace_back(new Instance());
      created++;
    }
    if (live.size() > 1 && next() % 2) live.erase(live.begin() + next() % live.size());
    for (int op = 0; op < 24; op++) {
      Instance& in = *live[next() % live.size()];
      Memory& m = *in.mem;
      const uint32_t chunk = pickChunk(in);
      // start at the chunk's beginning, anywhere in it, or just before its end
      // (so the access runs into the next chunk)
      uint32_t off = next() % 3 == 0 ? 0 : next() % 3 == 0 ? 0x10000 - 1 - next() % 64 : next() % 0x10000;
      const uint32_t a = (chunk << 16) + off;
      const uint32_t sizes[] = {1 + next() % 16, 17 + next() % 48, 65 + next() % 640, 1 + next() % 8192};
      const size_t n = sizes[next() % 4];
      want.resize(n);
      for (auto& b : want) b = static_cast<uint8_t>(next() | 1);
      const int kind = next() % 4;
      if (kind == 0) {  // untouched memory reads as zero
        got.assign(n, 0xee);
        m.readBytes(a, got.data(), n);
        for (size_t i = 0; i < n; i++)
          if (got[i] != 0) {
            printf("FAIL instance %p: untouched %08x + %zu reads %02x\n", static_cast<void*>(&m), a, i, got[i]);
            bad++;
            break;
          }
        continue;
      }
      if (kind == 1) {  // word stores, as the simulated CPU does them
        for (size_t i = 0; i + 4 <= n; i += 4) {
          uint32_t w;
          memcpy(&w, &want[i], 4);
          m.w32((a & ~3u) + static_cast<uint32_t>(i), w);
        }
        for (size_t i = 0; i + 4 <= n; i += 4) {
          uint32_t w;
          memcpy(&w, &want[i], 4);
          if (m.r32((a & ~3u) + static_cast<uint32_t>(i)) != w) {
            printf("FAIL instance %p: word at %08x\n", static_cast<void*>(&m), (a & ~3u) + static_cast<uint32_t>(i));
            bad++;
            break;
          }
        }
        writes++;
        continue;
      }
      m.writeBytes(a, want.data(), n);
      writes++;
      got.assign(n, 0);
      if (kind == 2) {
        m.readBytes(a, got.data(), n);
      } else {
        for (size_t i = 0; i < n; i++) got[i] = m.r8(a + static_cast<uint32_t>(i));
      }
      size_t wrong = 0, first = n;
      for (size_t i = 0; i < n; i++)
        if (got[i] != want[i]) {
          wrong++;
          if (first == n) first = i;
        }
      if (wrong) {
        printf("FAIL instance %p (#%d alive): %zu of %zu bytes written at %08x read back wrong, first at +%zu\n",
               static_cast<void*>(&m), static_cast<int>(live.size()), wrong, n, a, first);
        bad++;
      }
    }
  }
  printf("%s memory: %d instances, %d writes into untouched chunks, %d failures\n", bad ? "FAIL" : "ok  ", created, writes,
         bad);
  return bad ? 1 : 0;
}

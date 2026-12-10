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

// The browser build keeps memory in 1 MiB chunks that need not be next to each other; prepare()
// makes a range one piece without losing what was written, and an access may straddle a
// chunk boundary. Checks both on whatever layout this build uses (always passes the flat one).
int chunkTests() {
  int bad = 0;
  Memory m;
  const uint32_t mib = 1u << 20;
  // words stored just before a boundary, in chunks that are not neighbours in the host
  m.w32(5 * mib - 8, 0x11223344);
  m.w32(9 * mib, 0x55667788);
  m.w8(7 * mib + 1, 0x42);
  // an unaligned word across a boundary (what ulw/usw do), read and written both ways
  m.w32(5 * mib - 2, 0xa1b2c3d4);
  if (m.r32(5 * mib - 2) != 0xa1b2c3d4 || m.r16(5 * mib - 1) != 0xb2c3 || m.r8(5 * mib) != 0xb2) {
    printf("FAIL word across a chunk boundary\n");
    bad++;
  }
  m.w16(6 * mib - 1, 0xbeef);
  if (m.r16(6 * mib - 1) != 0xbeef) {
    printf("FAIL halfword across a chunk boundary\n");
    bad++;
  }
  // make 5..9 one piece: everything keeps its value, the rest reads as zero and can be written
  m.prepare(5 * mib - 8, 5 * mib + 16);
  const uint8_t* p = m.host(5 * mib - 8);
  uint32_t w;
  memcpy(&w, p, 4);
  if (w != 0x11223344 || m.r32(9 * mib) != 0x55667788 || m.r8(7 * mib + 1) != 0x42) {
    printf("FAIL data lost when a range was made contiguous\n");
    bad++;
  }
  // through host() the range is one piece, from the first to the last byte
  memcpy(m.host(5 * mib - 8) + 3 * mib, "span", 4);
  if (m.r8(8 * mib - 8) != 's' || m.r8(8 * mib - 5) != 'n') {
    printf("FAIL host() range is not one piece\n");
    bad++;
  }
  // a second range overlapping the first must not break it
  m.prepare(9 * mib - 4, 3 * mib);
  memcpy(m.host(5 * mib - 8) + 3 * mib, "SPAN", 4);
  if (m.r8(8 * mib - 8) != 'S' || m.r8(8 * mib - 5) != 'N' || m.r32(9 * mib) != 0x55667788) {
    printf("FAIL overlapping prepare broke an earlier range\n");
    bad++;
  }
  // bulk copies across boundaries
  std::vector<uint8_t> big(3 * mib + 123), back(big.size());
  for (auto& b : big) b = static_cast<uint8_t>(next());
  m.writeBytes(0x10010000 - 77, big.data(), big.size());
  m.readBytes(0x10010000 - 77, back.data(), back.size());
  if (big != back) {
    printf("FAIL bulk copy across chunks\n");
    bad++;
  }
  // a big sbrk block is reserved in one piece: contiguous without copying, zero, writable end to end
  Memory blk;
  blk.reserve(0x10040000, 100u * mib);
  blk.w32(0x10040000 + 7 * mib + 4, 0xfeedbeef);
  const uint8_t* b0 = blk.host(0x10041000);
  blk.prepare(0x10041000, 90u * mib);  // must not move anything
  if (blk.host(0x10041000) != b0 || blk.host(0x10041000 + 80u * mib) != b0 + 80u * mib) {
    printf("FAIL reserved block is not one piece\n");
    bad++;
  }
  if (blk.r32(0x10040000 + 7 * mib + 4) != 0xfeedbeef || blk.r32(0x10040000 + 60 * mib) != 0) {
    printf("FAIL reserved block contents\n");
    bad++;
  }
  // untouched memory is still zero, and reading it does not make it writable-shared
  Memory z;
  z.w32(0x2000, 7);
  if (m.r32(0x2000) != 0 || z.r32(0x2000) != 7) {
    printf("FAIL instances share memory\n");
    bad++;
  }
  return bad;
}

}  // namespace

int main(int argc, char** argv) {
  if (int b = chunkTests()) return b;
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

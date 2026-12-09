// SPDX-License-Identifier: GPL-2.0-or-later
// Simulated 32-bit address space and the pre-decoded instruction cache.
// Any store into a word invalidates that word's cached decode (self-modifying code safe).
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

#include <cstdio>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/mman.h>
#endif

struct DecodedInst {
  uint8_t op;  // 0 = not decoded yet
  uint8_t d;   // destination register (32 = discard sink for $zero)
  uint8_t s;   // source 1
  uint8_t t;   // source 2
  uint32_t imm;
  // Second instruction of a fused sequence (see CPU::decode).
  uint8_t d2, s2, x2;
  uint8_t run;  // fused steps from here that can run as one native dot product (see CPU::decode)
  uint32_t imm2;
  uint32_t loop;  // 0 = not checked, 1 = no loop kernel, k >= 2 = CPU loop kernel k - 2
};

constexpr uint32_t PAGE_SHIFT = 12;
constexpr uint32_t PAGE_SIZE = 1u << PAGE_SHIFT;
constexpr uint32_t PAGE_MASK = PAGE_SIZE - 1;
constexpr uint32_t NUM_PAGES = 1u << (32 - PAGE_SHIFT);

// The whole 4 GiB address space is one lazily committed anonymous mapping, so an
// access is a single host load or store at base + address (untouched pages read
// as zero, as before). On Windows the span is only reserved; a vectored exception
// handler commits 64 KiB chunks the first time a scalar load or store touches them
// (see lazyCommit), and every other host access commits its range first (see
// prepare). Decode caches are kept per 4 KiB page, only for pages that
// have been executed; a store into such a page clears the decode of that word.
class Memory {
 public:
  Memory() {
#ifdef _WIN32
    void* p = VirtualAlloc(nullptr, kSpan, MEM_RESERVE, PAGE_NOACCESS);
    if (!p) {
      fprintf(stderr, "cannot reserve the 4 GiB simulated address space (error %lu)\n", GetLastError());
      abort();
    }
    base_ = static_cast<uint8_t*>(p);
    ready_ = static_cast<uint8_t*>(calloc(kChunks, 1));
    registerSpan(base_);
#else
    void* p = mmap(nullptr, kSpan, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED) {
      perror("mmap of the 4 GiB simulated address space");
      abort();
    }
    base_ = static_cast<uint8_t*>(p);
#endif
    dec_ = static_cast<DecodedInst**>(calloc(NUM_PAGES, sizeof(DecodedInst*)));
  }
  ~Memory() {
    for (uint32_t i = 0; i < NUM_PAGES; i++) free(dec_[i]);
    free(dec_);
#ifdef _WIN32
    unregisterSpan(base_);
    VirtualFree(base_, 0, MEM_RELEASE);
    free(ready_);
#else
    munmap(base_, kSpan);
#endif
  }
  Memory(const Memory&) = delete;
  Memory& operator=(const Memory&) = delete;

  // Host pointer for a simulated address (valid for reads and writes of up to 8 bytes).
  // Host code that reads or writes more than that through it (a library copy, a
  // native kernel) must call prepare on the range first.
  inline uint8_t* host(uint32_t a) const { return base_ + a; }

  // Makes [a, a + n) safe for any host code. Only needed on Windows: there a first
  // touch of a chunk faults and lazyCommit resumes the faulting instruction with
  // the thread context the exception dispatcher saved. That context has the integer
  // and SSE registers but not the upper halves of AVX registers, which come back
  // zeroed on some CPUs, so an AVX copy (the C library's memcpy uses one) stores
  // zeros for half its data. Single loads and stores compiled into Titan use only
  // integer and SSE registers and may still rely on lazyCommit.
  inline void prepare(uint32_t a, uint64_t n) const {
#ifdef _WIN32
    if (n == 0) return;
    const uint64_t last = std::min<uint64_t>(uint64_t{a} + n, kSpan) - 1;
    for (uint64_t c = a >> kChunkShift; c <= last >> kChunkShift; c++)
      if (!ready_[c]) commitChunk(static_cast<uint32_t>(c));
#else
    (void)a;
    (void)n;
#endif
  }

  inline uint32_t r32(uint32_t a) const {
    uint32_t v;
    memcpy(&v, base_ + a, 4);
    return v;
  }
  inline uint16_t r16(uint32_t a) const {
    uint16_t v;
    memcpy(&v, base_ + a, 2);
    return v;
  }
  inline uint8_t r8(uint32_t a) const { return base_[a]; }

  // A decode can depend on up to 4 KiB of the words after it (fused steps, runs
  // of them, loop kernels), so a store clears all decodes of its page and of the
  // page before. Programs normally never store into executed pages (stores to the
  // text segment need the smc option).
  inline void invalidate(uint32_t a) {
    uint32_t pg = a >> PAGE_SHIFT;
    if (__builtin_expect(dec_[pg] != nullptr, 0)) clearPage(pg);
    if (__builtin_expect(pg > 0 && dec_[pg - 1] != nullptr, 0)) clearPage(pg - 1);
  }
  void clearPage(uint32_t pg) {
    if (dec_[pg]) memset(dec_[pg], 0, (PAGE_SIZE / 4) * sizeof(DecodedInst));
  }
  inline void w32(uint32_t a, uint32_t v) {
    memcpy(base_ + a, &v, 4);
    invalidate(a);
  }
  inline void w16(uint32_t a, uint16_t v) {
    memcpy(base_ + a, &v, 2);
    invalidate(a);
  }
  inline void w8(uint32_t a, uint8_t v) {
    base_[a] = v;
    invalidate(a);
  }

  void writeBytes(uint32_t a, const void* src, size_t n) {
    if (n == 0) return;
    prepare(a, n);
    memcpy(base_ + a, src, n);
    uint64_t end = static_cast<uint64_t>(a) + n;  // clear decodes page by page, and the page before
    if ((a >> PAGE_SHIFT) > 0) clearPage((a >> PAGE_SHIFT) - 1);
    for (uint64_t pg = a >> PAGE_SHIFT; (pg << PAGE_SHIFT) < end && pg < NUM_PAGES; pg++)
      clearPage(static_cast<uint32_t>(pg));
  }

  void readBytes(uint32_t a, void* dst, size_t n) const {
    prepare(a, n);
    memcpy(dst, base_ + a, n);
  }

  std::string readCString(uint32_t a, size_t maxLen = 1u << 24) const {
    std::string s;
    for (size_t i = 0; i < maxLen; i++) {
      uint8_t c = r8(a + static_cast<uint32_t>(i));
      if (c == 0) break;
      s.push_back(static_cast<char>(c));
    }
    return s;
  }

  // Returns the decode cache for the page containing a (allocating it).
  DecodedInst* decodeCache(uint32_t a) {
    DecodedInst*& d = dec_[a >> PAGE_SHIFT];
    if (!d) d = static_cast<DecodedInst*>(calloc(PAGE_SIZE / 4, sizeof(DecodedInst)));
    return d;
  }

 private:
#ifdef _WIN32
  // Spans of all live Memory objects (the GUI keeps one per session), checked by
  // the exception handler. A fault inside a span commits the 64 KiB chunk around
  // it, zero-filled, and retries the instruction; anything else is passed on.
  static constexpr int kMaxSpans = 16;
  static inline uint8_t* volatile spans_[kMaxSpans] = {};
  static inline SRWLOCK lock_ = SRWLOCK_INIT;
  static inline PVOID handler_ = nullptr;

  static LONG CALLBACK lazyCommit(PEXCEPTION_POINTERS ep) {
    const EXCEPTION_RECORD* er = ep->ExceptionRecord;
    if (er->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || er->NumberParameters < 2)
      return EXCEPTION_CONTINUE_SEARCH;
    uint8_t* addr = reinterpret_cast<uint8_t*>(er->ExceptionInformation[1]);
    for (int i = 0; i < kMaxSpans; i++) {
      uint8_t* b = spans_[i];
      if (b && addr >= b && addr < b + kSpan) {
        size_t off = static_cast<size_t>(addr - b) & ~size_t{0xffff};
        size_t len = std::min<size_t>(0x10000, kSpan - off);
        if (VirtualAlloc(b + off, len, MEM_COMMIT, PAGE_READWRITE)) return EXCEPTION_CONTINUE_EXECUTION;
        return EXCEPTION_CONTINUE_SEARCH;  // out of memory: let it crash
      }
    }
    return EXCEPTION_CONTINUE_SEARCH;
  }
  static void registerSpan(uint8_t* b) {
    AcquireSRWLockExclusive(&lock_);
    if (!handler_) handler_ = AddVectoredExceptionHandler(1, lazyCommit);
    bool placed = false;
    for (int i = 0; i < kMaxSpans && !placed; i++)
      if (!spans_[i]) { spans_[i] = b; placed = true; }
    ReleaseSRWLockExclusive(&lock_);
    if (!placed) {
      fprintf(stderr, "too many simulated address spaces\n");
      abort();
    }
  }
  static void unregisterSpan(uint8_t* b) {
    AcquireSRWLockExclusive(&lock_);
    for (int i = 0; i < kMaxSpans; i++)
      if (spans_[i] == b) spans_[i] = nullptr;
    ReleaseSRWLockExclusive(&lock_);
  }
  // Commits chunk c (zero-filled; committing a committed chunk changes nothing).
  void commitChunk(uint32_t c) const {
    const size_t off = size_t{c} << kChunkShift;
    if (!VirtualAlloc(base_ + off, std::min<size_t>(size_t{1} << kChunkShift, kSpan - off), MEM_COMMIT, PAGE_READWRITE)) {
      fprintf(stderr, "out of memory committing simulated memory (error %lu)\n", GetLastError());
      abort();
    }
    ready_[c] = 1;
  }
  static constexpr uint32_t kChunkShift = 16;  // 64 KiB, as lazyCommit commits
  uint8_t* ready_ = nullptr;  // per chunk: committed by commitChunk
#endif
  // 4 GiB plus slack, so an access that starts near the top of the space stays mapped.
  static constexpr size_t kSpan = (size_t{1} << 32) + 65536;
  static constexpr size_t kChunks = kSpan >> 16;
  uint8_t* base_;
  DecodedInst** dec_;
};

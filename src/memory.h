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
#include <vector>

// The browser build (WebAssembly) cannot reserve 4 GiB of address space, so there the
// simulated memory is a table of 1 MiB chunks that are allocated the first time they are
// written. Define TITAN_CHUNKED_MEM=1 to test this layout natively.
#ifndef TITAN_CHUNKED_MEM
#ifdef __EMSCRIPTEN__
#define TITAN_CHUNKED_MEM 1
#else
#define TITAN_CHUNKED_MEM 0
#endif
#endif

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
constexpr uint32_t MEM_PAGE_SIZE = 1u << PAGE_SHIFT;
constexpr uint32_t PAGE_MASK = MEM_PAGE_SIZE - 1;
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
#if TITAN_CHUNKED_MEM
    zero_ = static_cast<uint8_t*>(calloc(1, kChunk));
    if (!zero_) abort();
    for (uint32_t i = 0; i < kChunks; i++) chunk_[i] = zero_;
#elif defined(_WIN32)
    void* p = VirtualAlloc(nullptr, kSpan, MEM_RESERVE, PAGE_NOACCESS);
    if (!p) {
      fprintf(stderr, "cannot reserve the 4 GiB simulated address space (error %lu)\n", GetLastError());
      abort();
    }
    base_ = static_cast<uint8_t*>(p);
    ready_ = static_cast<uint8_t*>(calloc(kWinChunks, 1));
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
#if TITAN_CHUNKED_MEM
    for (uint8_t* b : blocks_) free(b);
    free(zero_);
#elif defined(_WIN32)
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
  // (In the chunked layout the pointer is valid up to the end of the chunk; a native
  // kernel that reads or writes a longer range calls prepare on it first.)
  inline uint8_t* host(uint32_t a) const { return rp(a); }

  // Makes [a, a + n) safe for any host code. Only needed on Windows: there a first
  // touch of a chunk faults and lazyCommit resumes the faulting instruction with
  // the thread context the exception dispatcher saved. That context has the integer
  // and SSE registers but not the upper halves of AVX registers, which come back
  // zeroed on some CPUs, so an AVX copy (the C library's memcpy uses one) stores
  // zeros for half its data. Single loads and stores compiled into Titan use only
  // integer and SSE registers and may still rely on lazyCommit.
  // Called by sbrk with the new block: see reserveChunks. Nothing to do with one big mapping.
  inline void reserve(uint32_t a, uint64_t n) {
#if TITAN_CHUNKED_MEM
    reserveChunks(a, n);
#else
    (void)a;
    (void)n;
#endif
  }

  inline void prepare(uint32_t a, uint64_t n) const {
#if TITAN_CHUNKED_MEM
    if (n == 0) return;
    const_cast<Memory*>(this)->makeContiguous(a, std::min<uint64_t>(n, (uint64_t{1} << 32) - a));
#elif defined(_WIN32)
    if (n == 0) return;
    const uint64_t last = std::min<uint64_t>(uint64_t{a} + n, kSpan) - 1;
    for (uint64_t c = a >> kWinShift; c <= last >> kWinShift; c++)
      if (!ready_[c]) commitChunk(static_cast<uint32_t>(c));
#else
    (void)a;
    (void)n;
#endif
  }

  inline uint32_t r32(uint32_t a) const {
    uint32_t v;
#if TITAN_CHUNKED_MEM
    if (__builtin_expect((a & kChunkMask) > kChunkMask - 3, 0)) {  // straddles two chunks
      return r8(a) | r8(a + 1) << 8 | r8(a + 2) << 16 | uint32_t{r8(a + 3)} << 24;
    }
#endif
    memcpy(&v, rp(a), 4);
    return v;
  }
  inline uint16_t r16(uint32_t a) const {
    uint16_t v;
#if TITAN_CHUNKED_MEM
    if (__builtin_expect((a & kChunkMask) == kChunkMask, 0)) return static_cast<uint16_t>(r8(a) | r8(a + 1) << 8);
#endif
    memcpy(&v, rp(a), 2);
    return v;
  }
  inline uint8_t r8(uint32_t a) const { return *rp(a); }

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
    if (dec_[pg]) memset(dec_[pg], 0, (MEM_PAGE_SIZE / 4) * sizeof(DecodedInst));
  }
  inline void w32(uint32_t a, uint32_t v) {
#if TITAN_CHUNKED_MEM
    if (__builtin_expect((a & kChunkMask) > kChunkMask - 3, 0)) {
      for (int i = 0; i < 4; i++) w8(a + i, static_cast<uint8_t>(v >> (8 * i)));
      return;
    }
#endif
    memcpy(wp(a), &v, 4);
    invalidate(a);
  }
  inline void w16(uint32_t a, uint16_t v) {
#if TITAN_CHUNKED_MEM
    if (__builtin_expect((a & kChunkMask) == kChunkMask, 0)) {
      w8(a, static_cast<uint8_t>(v));
      w8(a + 1, static_cast<uint8_t>(v >> 8));
      return;
    }
#endif
    memcpy(wp(a), &v, 2);
    invalidate(a);
  }
  inline void w8(uint32_t a, uint8_t v) {
    *wp(a) = v;
    invalidate(a);
  }

  void writeBytes(uint32_t a, const void* src, size_t n) {
    if (n == 0) return;
#if TITAN_CHUNKED_MEM
    for (size_t off = 0; off < n;) {  // chunk by chunk: they need not be next to each other
      uint32_t at = a + static_cast<uint32_t>(off);
      size_t part = std::min<size_t>(n - off, kChunk - (at & kChunkMask));
      memcpy(wp(at), static_cast<const uint8_t*>(src) + off, part);
      off += part;
    }
#else
    prepare(a, n);
    memcpy(base_ + a, src, n);
#endif
    uint64_t end = static_cast<uint64_t>(a) + n;  // clear decodes page by page, and the page before
    if ((a >> PAGE_SHIFT) > 0) clearPage((a >> PAGE_SHIFT) - 1);
    for (uint64_t pg = a >> PAGE_SHIFT; (pg << PAGE_SHIFT) < end && pg < NUM_PAGES; pg++)
      clearPage(static_cast<uint32_t>(pg));
  }

  void readBytes(uint32_t a, void* dst, size_t n) const {
#if TITAN_CHUNKED_MEM
    for (size_t off = 0; off < n;) {
      uint32_t at = a + static_cast<uint32_t>(off);
      size_t part = std::min<size_t>(n - off, kChunk - (at & kChunkMask));
      memcpy(static_cast<uint8_t*>(dst) + off, rp(at), part);
      off += part;
    }
#else
    prepare(a, n);
    memcpy(dst, base_ + a, n);
#endif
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
    if (!d) d = static_cast<DecodedInst*>(calloc(MEM_PAGE_SIZE / 4, sizeof(DecodedInst)));
    return d;
  }

 private:
#if TITAN_CHUNKED_MEM
  static constexpr uint32_t kChunkShift = 20;  // 1 MiB
  static constexpr uint32_t kChunk = 1u << kChunkShift;
  static constexpr uint32_t kChunkMask = kChunk - 1;
  static constexpr uint32_t kChunks = 1u << (32 - kChunkShift);
  static constexpr size_t kSlab = 16;  // chunks taken from the allocator at a time

  inline uint8_t* rp(uint32_t a) const { return chunk_[a >> kChunkShift] + (a & kChunkMask); }
  inline uint8_t* wp(uint32_t a) {
    uint8_t*& c = chunk_[a >> kChunkShift];
    if (__builtin_expect(c == zero_, 0)) c = newChunks(1);
    return c + (a & kChunkMask);
  }
  // n zeroed chunks in one piece. Chunks made one after the other sit side by side (they come
  // from one slab), so memory that grows upward, such as the heap, stays contiguous.
  uint8_t* newChunks(size_t n) {
    if (n <= kSlab) {
      if (slabLeft_ < n) {
        slab_ = static_cast<uint8_t*>(calloc(kSlab, kChunk));
        if (!slab_) {
          fprintf(stderr, "out of memory for the simulated address space\n");
          abort();
        }
        blocks_.push_back(slab_);
        slabLeft_ = kSlab;
      }
      uint8_t* p = slab_;
      slab_ += n * size_t{kChunk};
      slabLeft_ -= n;
      return p;
    }
    uint8_t* p = static_cast<uint8_t*>(calloc(n, kChunk));
    if (!p) {
      fprintf(stderr, "out of memory for the simulated address space\n");
      abort();
    }
    blocks_.push_back(p);
    return p;
  }
  // A big sbrk block is taken as one piece up front, so the native kernels never have to copy it into one
  // later (a model's weights are most of the address space, and a copy would not fit in a browser tab).
  // The chunks it touches, including the partly used ones at its ends, become one block (what they
  // already hold is copied in). If the browser has no room for it, chunks are made as they are written.
  void reserveChunks(uint32_t a, uint64_t n) {
    constexpr uint64_t kMin = 32;  // chunks: smaller blocks are not worth it
    const uint64_t c0 = a >> kChunkShift, c1 = (uint64_t{a} + n + kChunkMask) >> kChunkShift;  // chunks [c0, c1)
    if (c1 - c0 < kMin || c1 > kChunks) return;
    uint8_t* p = static_cast<uint8_t*>(calloc(c1 - c0, kChunk));
    if (!p) return;
    blocks_.push_back(p);
    for (uint64_t c = c0; c < c1; c++) {
      uint8_t* to = p + (c - c0) * kChunk;
      if (chunk_[c] != zero_) memcpy(to, chunk_[c], kChunk);
      chunk_[c] = to;
    }
  }

  // Afterwards [a, a + n) can be read and written through host(a). If its chunks are not already
  // one piece, they are copied into a new one (the old copies stay behind, unused).
  void makeContiguous(uint32_t a, uint64_t n) {
    const uint32_t c0 = a >> kChunkShift, c1 = static_cast<uint32_t>((uint64_t{a} + n - 1) >> kChunkShift);
    bool one = chunk_[c0] != zero_;
    for (uint32_t c = c0 + 1; c <= c1 && one; c++) one = chunk_[c] == chunk_[c - 1] + kChunk;
    if (one) return;
    uint32_t lo = c0, hi = c1;
    // Take in whole runs of neighbouring chunks, so that a range prepared earlier stays in one piece.
    while (lo > 0 && chunk_[lo - 1] != zero_ && chunk_[lo - 1] + kChunk == chunk_[lo]) lo--;
    while (hi + 1 < kChunks && chunk_[hi + 1] != zero_ && chunk_[hi] + kChunk == chunk_[hi + 1]) hi++;
    uint8_t* p = newChunks(hi - lo + 1);
    for (uint32_t c = lo; c <= hi; c++) {
      if (chunk_[c] != zero_) memcpy(p + size_t{c - lo} * kChunk, chunk_[c], kChunk);
      chunk_[c] = p + size_t{c - lo} * kChunk;
    }
  }
  uint8_t* chunk_[kChunks];
  uint8_t* zero_ = nullptr;  // the shared all-zero chunk that unwritten memory reads from
  uint8_t* slab_ = nullptr;
  size_t slabLeft_ = 0;
  std::vector<uint8_t*> blocks_;
#else
  inline uint8_t* rp(uint32_t a) const { return base_ + a; }
  inline uint8_t* wp(uint32_t a) { return base_ + a; }
#endif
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
    const size_t off = size_t{c} << kWinShift;
    if (!VirtualAlloc(base_ + off, std::min<size_t>(size_t{1} << kWinShift, kSpan - off), MEM_COMMIT, PAGE_READWRITE)) {
      fprintf(stderr, "out of memory committing simulated memory (error %lu)\n", GetLastError());
      abort();
    }
    ready_[c] = 1;
  }
  static constexpr uint32_t kWinShift = 16;  // 64 KiB, as lazyCommit commits
  uint8_t* ready_ = nullptr;  // per chunk: committed by commitChunk
#endif
#if !TITAN_CHUNKED_MEM
  // 4 GiB plus slack, so an access that starts near the top of the space stays mapped.
  static constexpr size_t kSpan = (size_t{1} << 32) + 65536;
  static constexpr size_t kWinChunks = kSpan >> 16;
#endif
#if !TITAN_CHUNKED_MEM
  uint8_t* base_;
#endif
  DecodedInst** dec_;
};

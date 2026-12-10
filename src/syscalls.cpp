// SPDX-License-Identifier: GPL-2.0-or-later
#include "syscalls.h"

#include <fcntl.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <conio.h>
#include <io.h>
#include <windows.h>
#else
#include <poll.h>
#include <unistd.h>
#endif

#include <chrono>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

#include "cpu.h"

namespace {
enum { V0 = 2, A0 = 4, A1 = 5, A2 = 6 };

std::string trim(const std::string& s) {
  size_t b = s.find_first_not_of(" \t\r\n");
  if (b == std::string::npos) return "";
  size_t e = s.find_last_not_of(" \t\r\n");
  return s.substr(b, e - b + 1);
}

#ifndef O_BINARY
#define O_BINARY 0  // only Windows distinguishes text and binary files
#endif

// True when a character can be read from the console without blocking.
bool stdinReady() {
#ifdef _WIN32
  HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
  switch (GetFileType(h)) {
    case FILE_TYPE_CHAR: return _kbhit() != 0;
    case FILE_TYPE_PIPE: {
      DWORD avail = 0;
      if (!PeekNamedPipe(h, nullptr, 0, nullptr, &avail, nullptr)) return true;  // closed: a read sees EOF
      return avail > 0;
    }
    default: return true;  // a file or NUL is always readable
  }
#else
  struct pollfd p = {0, POLLIN, 0};
  return poll(&p, 1, 0) > 0;
#endif
}

int64_t nowMillis() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}
}  // namespace

int32_t JavaRandom::nextInt(int32_t bound) {
  if ((bound & -bound) == bound)
    return static_cast<int32_t>((static_cast<int64_t>(bound) * next(31)) >> 31);
  int32_t bits, val;
  do {
    bits = next(31);
    val = bits % bound;
  } while (static_cast<int32_t>(static_cast<uint32_t>(bits) - static_cast<uint32_t>(val) +
                                static_cast<uint32_t>(bound - 1)) < 0);
  return val;
}

Syscalls::Syscalls(CPU& cpu) : c_(cpu) {}

Syscalls::~Syscalls() {
  flush();
  for (auto& kv : files_) close(kv.second);
}

void Syscalls::flush() {
  if (hooks_) {
    if (!outbuf_.empty()) hooks_->out(outbuf_);
    outbuf_.clear();
    return;
  }
  if (!outbuf_.empty()) {
    fwrite(outbuf_.data(), 1, outbuf_.size(), stdout);
    outbuf_.clear();
  }
  fflush(stdout);
}

// On a terminal, show output as soon as the program prints it (e.g. progress output);
// into a pipe or file, keep batching it for speed.
static bool stdoutIsTty() {
#ifdef _WIN32
  static const bool tty = _isatty(_fileno(stdout)) != 0;
#else
  static const bool tty = isatty(STDOUT_FILENO);
#endif
  return tty;
}

void Syscalls::out(const std::string& s) {
  outbuf_ += s;
  if (hooks_ || outbuf_.size() > 4096 || stdoutIsTty()) flush();
}

void Syscalls::outChar(char ch) {
  outbuf_.push_back(ch);
  if (hooks_ || outbuf_.size() > 4096 || ch == '\n' || stdoutIsTty()) flush();
}

bool Syscalls::readLine(std::string& line) {
  flush();
  line.clear();
  int ch;
  bool any = false;
  while ((ch = getChar()) != EOF) {
    any = true;
    if (ch == '\n') break;
    line.push_back(static_cast<char>(ch));
  }
  if (!line.empty() && line.back() == '\r') line.pop_back();
  return any;
}

JavaRandom& Syscalls::rng(int id) {
  auto it = rngs_.find(id);
  if (it == rngs_.end()) {
    int64_t seed = nowMillis() ^ (static_cast<int64_t>(id) * 0x9E3779B97F4A7C15LL);
    it = rngs_.emplace(id, JavaRandom(seed)).first;
  }
  return it->second;
}

int Syscalls::getChar() {
  flush();
  if (hooks_) return hooks_->getChar();
  return fgetc(stdin);
}

void Syscalls::fail(const std::string& msg) { throw SimException{EXC_FATAL, 0, msg}; }

bool Syscalls::dispatch() {
  uint32_t* r = c_.r;
  Memory& mem = c_.mem;
  uint32_t code = r[V0];
  switch (code) {
    case 1:  // print int
      out(std::to_string(static_cast<int32_t>(r[A0])));
      break;
    case 2:  // print float
      out(javaFloatToString(c_.getS(12)));
      break;
    case 3:  // print double
      out(javaDoubleToString(c_.getD(12)));
      break;
    case 4:  // print string
      out(mem.readCString(r[A0]));
      break;
    case 5: {  // read int
      std::string line;
      if (!readLine(line)) fail("invalid integer input (syscall 5)");
      std::string t = trim(line);
      char* end = nullptr;
      errno = 0;
      long long v = strtoll(t.c_str(), &end, 10);
      if (t.empty() || *end != '\0' || errno || v < INT32_MIN || v > INT32_MAX)
        fail("invalid integer input (syscall 5)");
      r[V0] = static_cast<uint32_t>(static_cast<int32_t>(v));
      break;
    }
    case 6:
    case 7: {  // read float / double
      std::string line;
      if (!readLine(line)) fail(code == 6 ? "invalid float input (syscall 6)" : "invalid double input (syscall 7)");
      std::string t = trim(line);
      char* end = nullptr;
      double v = strtod(t.c_str(), &end);
      if (t.empty() || *end != '\0')
        fail(code == 6 ? "invalid float input (syscall 6)" : "invalid double input (syscall 7)");
      if (code == 6)
        c_.setS(0, static_cast<float>(v));
      else
        c_.setD(0, v);
      break;
    }
    case 8: {  // read string
      uint32_t buf = r[A0];
      int32_t maxLen = static_cast<int32_t>(r[A1]);
      std::string line;
      readLine(line);
      if (maxLen <= 0) break;
      int32_t len = std::min<int32_t>(maxLen - 1, static_cast<int32_t>(line.size()));
      mem.writeBytes(buf, line.data(), len);
      uint32_t p = buf + len;
      if (len < maxLen - 1) mem.w8(p++, '\n');
      mem.w8(p, 0);
      break;
    }
    case 9: {  // sbrk
      int32_t n = static_cast<int32_t>(r[A0]);
      if (n < 0) fail("request (" + std::to_string(n) + ") is negative heap amount (syscall 9)");
      uint64_t newPtr = static_cast<uint64_t>(c_.heapPtr) + ((static_cast<uint32_t>(n) + 3u) & ~3u);
      if (newPtr > layout::HEAP_LIMIT)
        fail("request (" + std::to_string(n) + ") exceeds available heap storage (syscall 9)");
      r[V0] = c_.heapPtr;
      mem.reserve(c_.heapPtr, newPtr - c_.heapPtr);  // a big block (a model's weights) in one piece, in the browser build
      c_.heapPtr = static_cast<uint32_t>(newPtr);
      break;
    }
    case 10:  // exit
      c_.exitCode = 0;
      flush();
      return true;
    case 11:  // print char
      outChar(static_cast<char>(r[A0] & 0xff));
      break;
    case 12: {  // read char
      int ch = getChar();
      if (ch == EOF) fail("invalid char input (syscall 12)");
      r[V0] = static_cast<uint32_t>(ch);
      break;
    }
    case 13: {  // open file
      std::string path = mem.readCString(r[A0]);
      int flags = static_cast<int32_t>(r[A1]);
      int oflags;
      if (flags == 0)
        oflags = O_RDONLY | O_BINARY;
      else if (flags == 1)
        oflags = O_WRONLY | O_CREAT | O_TRUNC | O_BINARY;
      else if (flags == 9)
        oflags = O_WRONLY | O_CREAT | O_APPEND | O_BINARY;
      else {
        r[V0] = static_cast<uint32_t>(-1);
        break;
      }
      int hfd = open(path.c_str(), oflags, 0644);
      if (hfd < 0) {
        r[V0] = static_cast<uint32_t>(-1);
        break;
      }
      int fd = nextFd_++;
      files_[fd] = hfd;
      r[V0] = static_cast<uint32_t>(fd);
      break;
    }
    case 14: {  // read from file
      int fd = static_cast<int32_t>(r[A0]);
      uint32_t buf = r[A1];
      int32_t n = static_cast<int32_t>(r[A2]);
      if (n < 0) {
        r[V0] = static_cast<uint32_t>(-1);
        break;
      }
      std::vector<char> tmp(std::min<int32_t>(n, 1 << 20));
      int64_t total = 0;
      if (fd == 0 && hooks_) {
        while (total < n) {
          int ch = getChar();
          if (ch == EOF) break;
          mem.w8(buf + static_cast<uint32_t>(total++), static_cast<uint8_t>(ch));
          if (ch == '\n') break;
        }
      } else if (fd == 0) {
        flush();
        while (total < n) {
          size_t want = std::min<int64_t>(tmp.size(), n - total);
          size_t got = fread(tmp.data(), 1, want, stdin);
          if (got == 0) break;
          mem.writeBytes(buf + static_cast<uint32_t>(total), tmp.data(), got);
          total += static_cast<int64_t>(got);
          if (got < want) break;
        }
      } else {
        auto it = files_.find(fd);
        if (it == files_.end()) {
          r[V0] = static_cast<uint32_t>(-1);
          break;
        }
        while (total < n) {
          size_t want = std::min<int64_t>(tmp.size(), n - total);
          ssize_t got = read(it->second, tmp.data(), want);
          if (got < 0) {
            total = -1;
            break;
          }
          if (got == 0) break;
          mem.writeBytes(buf + static_cast<uint32_t>(total), tmp.data(), static_cast<size_t>(got));
          total += got;
        }
      }
      r[V0] = static_cast<uint32_t>(static_cast<int32_t>(total));
      break;
    }
    case 15: {  // write to file
      int fd = static_cast<int32_t>(r[A0]);
      uint32_t buf = r[A1];
      int32_t n = static_cast<int32_t>(r[A2]);
      if (n < 0) {
        r[V0] = static_cast<uint32_t>(-1);
        break;
      }
      std::vector<char> tmp(n);
      mem.readBytes(buf, tmp.data(), n);
      if (fd == 1) {
        out(std::string(tmp.data(), n));
        r[V0] = static_cast<uint32_t>(n);
      } else if (fd == 2 && hooks_) {
        out(std::string(tmp.data(), n));
        r[V0] = static_cast<uint32_t>(n);
      } else if (fd == 2) {
        flush();
        fwrite(tmp.data(), 1, n, stderr);
        r[V0] = static_cast<uint32_t>(n);
      } else {
        auto it = files_.find(fd);
        if (it == files_.end()) {
          r[V0] = static_cast<uint32_t>(-1);
          break;
        }
        ssize_t w = write(it->second, tmp.data(), n);
        r[V0] = static_cast<uint32_t>(static_cast<int32_t>(w));
      }
      break;
    }
    case 16: {  // close
      auto it = files_.find(static_cast<int32_t>(r[A0]));
      if (it != files_.end()) {
        close(it->second);
        files_.erase(it);
      }
      break;
    }
    case 17:  // exit2
      c_.exitCode = static_cast<int32_t>(r[A0]);
      flush();
      return true;
    case 30: {  // system time
      uint64_t t = static_cast<uint64_t>(nowMillis());
      r[A0] = static_cast<uint32_t>(t);
      r[A1] = static_cast<uint32_t>(t >> 32);
      break;
    }
    case 31:  // MIDI out (no audio device in the CLI)
      break;
    case 32:  // sleep
    case 33: {  // MIDI out synchronous: wait for the note's duration
      flush();
      int32_t ms = static_cast<int32_t>(code == 32 ? r[A0] : r[A1]);
      if (ms > 0) std::this_thread::sleep_for(std::chrono::milliseconds(ms));
      break;
    }
    case 34: {  // print int hex
      char b[16];
      snprintf(b, sizeof b, "0x%08x", r[A0]);
      out(b);
      break;
    }
    case 35: {  // print int binary
      std::string s;
      for (int i = 31; i >= 0; i--) s.push_back(((r[A0] >> i) & 1) ? '1' : '0');
      out(s);
      break;
    }
    case 36:  // print unsigned
      out(std::to_string(r[A0]));
      break;
    case 40:  // set seed
      rng(static_cast<int32_t>(r[A0])).setSeed(static_cast<int32_t>(r[A1]));
      break;
    case 41:
      r[A0] = static_cast<uint32_t>(rng(static_cast<int32_t>(r[A0])).nextInt());
      break;
    case 42: {
      int32_t bound = static_cast<int32_t>(r[A1]);
      if (bound <= 0) fail("Upper bound of range cannot be negative (syscall 42)");
      r[A0] = static_cast<uint32_t>(rng(static_cast<int32_t>(r[A0])).nextInt(bound));
      break;
    }
    case 43:
      c_.setS(0, rng(static_cast<int32_t>(r[A0])).nextFloat());
      break;
    case 44:
      c_.setD(0, rng(static_cast<int32_t>(r[A0])).nextDouble());
      break;

    // Dialog services: no GUI here, so they fall back to the console.
    case 50: {  // ConfirmDialog
      out(mem.readCString(r[A0]) + " [y/n/c] ");
      std::string line;
      readLine(line);
      std::string t = trim(line);
      char ch = t.empty() ? 'c' : static_cast<char>(tolower(t[0]));
      r[A0] = ch == 'y' ? 0 : ch == 'n' ? 1 : 2;
      break;
    }
    case 51:
    case 52:
    case 53: {  // InputDialogInt / Float / Double
      out(mem.readCString(r[A0]));
      std::string line;
      bool ok = readLine(line);
      std::string t = trim(line);
      if (!ok) {
        r[A1] = static_cast<uint32_t>(-2);
        break;
      }
      if (t.empty()) {
        r[A1] = static_cast<uint32_t>(-3);
        break;
      }
      char* end = nullptr;
      if (code == 51) {
        long long v = strtoll(t.c_str(), &end, 10);
        if (*end) { r[A1] = static_cast<uint32_t>(-1); break; }
        r[A0] = static_cast<uint32_t>(static_cast<int32_t>(v));
      } else {
        double v = strtod(t.c_str(), &end);
        if (*end) { r[A1] = static_cast<uint32_t>(-1); break; }
        if (code == 52) c_.setS(0, static_cast<float>(v)); else c_.setD(0, v);
      }
      r[A1] = 0;
      break;
    }
    case 54: {  // InputDialogString
      out(mem.readCString(r[A0]));
      std::string line;
      bool ok = readLine(line);
      int32_t maxLen = static_cast<int32_t>(r[A2]);
      if (!ok) { r[A1] = static_cast<uint32_t>(-2); break; }
      if (line.empty()) { r[A1] = static_cast<uint32_t>(-3); break; }
      int32_t len = std::min<int32_t>(std::max(maxLen - 1, 0), static_cast<int32_t>(line.size()));
      mem.writeBytes(r[A1], line.data(), len);
      if (maxLen > 0) mem.w8(r[A1] + len, 0);
      r[A1] = static_cast<int32_t>(line.size()) > maxLen - 1 ? static_cast<uint32_t>(-4) : 0;
      break;
    }
    case 55:  // MessageDialog
      out(mem.readCString(r[A0]) + "\n");
      break;
    case 56:
      out(mem.readCString(r[A0]) + std::to_string(static_cast<int32_t>(r[A1])) + "\n");
      break;
    case 57:
      out(mem.readCString(r[A0]) + javaFloatToString(c_.getS(12)) + "\n");
      break;
    case 58:
      out(mem.readCString(r[A0]) + javaDoubleToString(c_.getD(12)) + "\n");
      break;
    case 59:
      out(mem.readCString(r[A0]) + mem.readCString(r[A1]) + "\n");
      break;
    default:
      fail("invalid or unimplemented syscall service: " + std::to_string(static_cast<int32_t>(code)));
  }
  return false;
}

// Keyboard and Display MMIO Simulator registers.
uint32_t Syscalls::mmioRead(uint32_t addr) {
  uint32_t word = addr & ~3u;
  const bool tool = hooks_ && hooks_->mmioActive && hooks_->mmioActive();
  if (word == 0xffff0000) {  // receiver control: ready bit
    flush();
    if (tool) return hooks_->mmioKeyReady() ? 1 : 0;
    if (hooks_) return hooks_->inputReady() ? 1 : 0;
    return stdinReady() ? 1 : 0;
  }
  if (word == 0xffff0004) {  // receiver data
    if (tool) {  // the last key typed into the tool, as in MARS (never waits)
      int ch = hooks_->mmioKey();
      if (ch >= 0) lastMmioKey_ = static_cast<uint32_t>(ch);
      return lastMmioKey_;
    }
    int ch = getChar();
    return ch == EOF ? 0 : static_cast<uint32_t>(ch);
  }
  if (word == 0xffff0014 && hooks_ && hooks_->labKey) {
    // Digital Lab Sim keypad: the program writes a row mask (1, 2, 4, 8) to
    // 0xffff0012 and reads 0xffff0014: 0 when no key of those rows is down,
    // else (1 << (4 + column)) | (1 << row), e.g. key 0 = 0x11, key f = 0x88.
    int key = hooks_->labKey();
    uint32_t code = 0;
    if (key >= 0) {
      int row = key / 4, col = key % 4;
      if (c_.mem.r8(0xffff0012) & (1u << row)) code = (1u << (4 + col)) | (1u << row);
    }
    return (c_.mem.r32(word) & ~0xffu) | code;
  }
  if (word == 0xffff0008) return 1;  // transmitter always ready
  // Bitmap Display click MMIO registers:
  //   0xffff0020: ready (bit 0 = 1 when a click is queued); write 0 to consume
  //   0xffff0024: unit X of the queued click
  //   0xffff0028: unit Y of the queued click
  //   0xffff002c: button (1 = left, 2 = right, 3 = middle)
  if (word == 0xffff0020) {
    return hooks_ && hooks_->bitmapClickReady && hooks_->bitmapClickReady() ? 1 : 0;
  }
  if (word == 0xffff0024 || word == 0xffff0028 || word == 0xffff002c) {
    BitmapClick ev = lastBitmapClick_;
    if (hooks_ && hooks_->bitmapClickPeek) hooks_->bitmapClickPeek(ev);
    if (word == 0xffff0024) return ev.x;
    if (word == 0xffff0028) return ev.y;
    return ev.button;
  }
  // Camera tool MMIO registers:
  //   0xffff0030: control. Reading it delivers a new frame, if the camera has one,
  //               into memory at the frame address and returns bit 0 = 1 (new frame);
  //               bit 1 = 1 while the camera is streaming.
  //   0xffff0034: frame width in pixels, 0xffff0038: frame height
  //   0xffff003c: frame address (read/write, default 0x10010000, the Bitmap Display base)
  if (word == 0xffff0030) {
    if (!hooks_ || !hooks_->cameraInfo) return 0;
    uint32_t w = 0, h = 0;
    bool live = false;
    hooks_->cameraInfo(w, h, live);
    uint32_t v = live ? 2u : 0u;
    uint64_t seq = 0;
    if (hooks_->cameraTake && hooks_->cameraTake(camSeq_, camBuf_, w, h, seq)) {
      camSeq_ = seq;
      for (size_t i = 0; i < camBuf_.size(); i++) c_.mem.w32(camAddr_ + 4 * static_cast<uint32_t>(i), camBuf_[i]);
      v |= 1u;
    }
    return v;
  }
  if (word == 0xffff0034 || word == 0xffff0038) {
    uint32_t w = 0, h = 0;
    bool live = false;
    if (hooks_ && hooks_->cameraInfo) hooks_->cameraInfo(w, h, live);
    return word == 0xffff0034 ? w : h;
  }
  if (word == 0xffff003c) return camAddr_;
  return c_.mem.r32(word);
}

void Syscalls::mmioWrite(uint32_t addr, uint32_t v, int size) {
  if ((addr & ~3u) == 0xffff000c) {
    if (hooks_ && hooks_->mmioActive && hooks_->mmioActive()) hooks_->mmioDisplay(static_cast<char>(v & 0xff));
    else outChar(static_cast<char>(v & 0xff));
    return;
  }
  if ((addr & ~3u) == 0xffff003c) {
    camAddr_ = v & ~3u;
    return;
  }
  if ((addr & ~3u) == 0xffff0030) return;  // control is read-only
  if ((addr & ~3u) == 0xffff0020) {
    if ((v & 1u) == 0 && hooks_ && hooks_->bitmapClickPop) {
      BitmapClick ev;
      if (hooks_->bitmapClickPop(ev)) lastBitmapClick_ = ev;
    }
    return;
  }
  if (size == 4)
    c_.mem.w32(addr, v);
  else if (size == 2)
    c_.mem.w16(addr, static_cast<uint16_t>(v));
  else
    c_.mem.w8(addr, static_cast<uint8_t>(v));
}

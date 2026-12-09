// SPDX-License-Identifier: GPL-2.0-or-later
// MARS syscall services (1-17, 30-36, 40-44, 50-59) and the keyboard/display MMIO.
#pragma once
#include <cstdint>
#include <map>
#include <vector>
#include <string>

#include <functional>

class CPU;

// Bitmap Display mouse click event (unit coordinates + button: 1=left, 2=right, 3=middle).
struct BitmapClick {
  uint32_t x = 0;
  uint32_t y = 0;
  uint32_t button = 0;
};

// Redirects console I/O (used by the GUI). getChar returns EOF (-1) at end of
// input and may throw SimException to abort the program.
struct IoHooks {
  std::function<void(const std::string&)> out;
  std::function<int()> getChar;
  std::function<bool()> inputReady;
  // Keyboard and Display MMIO Simulator tool: while mmioActive() is true, the
  // MMIO keyboard reads keys typed into the tool (mmioKey returns -1 when there
  // is none, without waiting) and the MMIO display prints into the tool.
  std::function<bool()> mmioActive;
  std::function<int()> mmioKey;
  std::function<bool()> mmioKeyReady;
  std::function<void(char)> mmioDisplay;
  // Digital Lab Sim: the hex keypad key held down (0-15), or -1.
  std::function<int()> labKey;
  // Bitmap Display: queued mouse click events (0xffff0020-0xffff002c).
  //   0xffff0020: ready (bit 0 = 1 when queued); writing 0 consumes the front click
  //   0xffff0024: unit X, 0xffff0028: unit Y, 0xffff002c: button (1=left, 2=right, 3=middle)
  std::function<bool()> bitmapClickReady;
  std::function<bool(BitmapClick&)> bitmapClickPeek;
  std::function<bool(BitmapClick&)> bitmapClickPop;
  // Camera tool: frames from the webcam (or an image), 0x00RRGGBB words row by row.
  //   cameraInfo: size of the latest frame, whether the camera is streaming, and its number.
  //   cameraTake: the latest frame if its number is above `after` (copied out).
  std::function<uint64_t(uint32_t& w, uint32_t& h, bool& live)> cameraInfo;
  std::function<bool(uint64_t after, std::vector<uint32_t>& px, uint32_t& w, uint32_t& h, uint64_t& seq)> cameraTake;
};

// java.util.Random, so seeded MARS programs produce the same numbers.
struct JavaRandom {
  uint64_t seed = 0;
  explicit JavaRandom(int64_t s) { setSeed(s); }
  void setSeed(int64_t s) { seed = (static_cast<uint64_t>(s) ^ 0x5DEECE66DULL) & ((1ULL << 48) - 1); }
  int32_t next(int bits) {
    seed = (seed * 0x5DEECE66DULL + 0xBULL) & ((1ULL << 48) - 1);
    return static_cast<int32_t>(static_cast<uint32_t>(seed >> (48 - bits)));
  }
  int32_t nextInt() { return next(32); }
  int32_t nextInt(int32_t bound);
  float nextFloat() { return next(24) / static_cast<float>(1 << 24); }
  double nextDouble() {
    return static_cast<double>((static_cast<int64_t>(next(26)) << 27) + next(27)) * 0x1.0p-53;
  }
};

class Syscalls {
 public:
  explicit Syscalls(CPU& cpu);
  ~Syscalls();
  // Executes the syscall selected by $v0. Returns true if the program exits.
  bool dispatch();
  uint32_t mmioRead(uint32_t addr);
  void mmioWrite(uint32_t addr, uint32_t v, int size);
  void flush();
  void setHooks(IoHooks* h) { hooks_ = h; }

 private:
  void out(const std::string& s);
  void outChar(char c);
  bool readLine(std::string& line);
  int getChar();
  JavaRandom& rng(int id);
  [[noreturn]] void fail(const std::string& msg);

  CPU& c_;
  std::string outbuf_;
  std::map<int, int> files_;  // MARS fd -> host fd
  int nextFd_ = 3;
  std::map<int, JavaRandom> rngs_;
  IoHooks* hooks_ = nullptr;
  uint32_t lastMmioKey_ = 0;
  BitmapClick lastBitmapClick_{};
  uint32_t camAddr_ = 0x10010000;  // where frames are delivered (0xffff003c)
  uint64_t camSeq_ = 0;            // number of the last frame delivered
  std::vector<uint32_t> camBuf_;
};

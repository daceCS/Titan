// SPDX-License-Identifier: GPL-2.0-or-later
// Local web IDE: a tiny HTTP server on 127.0.0.1 plus a simulator session that
// runs on a background thread. The page itself is embedded (src/gui/index.html).
#include "gui.h"

#include <dirent.h>
#include <sys/stat.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <shellapi.h>
#include <windows.h>
using sock_t = SOCKET;
static void closeSock(sock_t s) { closesocket(s); }
static bool sockValid(sock_t s) { return s != INVALID_SOCKET; }
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>
using sock_t = int;
static void closeSock(sock_t s) { close(s); }
static bool sockValid(sock_t s) { return s >= 0; }
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cerrno>
#include <cstring>
#include <deque>
#include <fstream>
#include <filesystem>
#include <map>
#include <mutex>
#include <sstream>
#include <thread>
#include <unordered_map>

#include "agent.h"
#include "assembler.h"
#include "cpu.h"
#include "target.h"
#include "target_mips.h"
#include "disasm.h"
#include "gui_html.h"
#include "syscalls.h"
#include "tools.h"

namespace {

// Bumped whenever a board file is saved or deleted, so an open IDE page notices boards an agent made.
std::atomic<unsigned> g_boardsRev{0};

// ---------------------------------------------------------------- helpers

std::string jsonStr(const std::string& s) {
  std::string o = "\"";
  for (unsigned char c : s) {
    switch (c) {
      case '"': o += "\\\""; break;
      case '\\': o += "\\\\"; break;
      case '\n': o += "\\n"; break;
      case '\r': o += "\\r"; break;
      case '\t': o += "\\t"; break;
      default:
        if (c < 0x20 || c == 0x7f) {
          char b[8];
          snprintf(b, sizeof b, "\\u%04x", c);
          o += b;
        } else {
          o.push_back(static_cast<char>(c));
        }
    }
  }
  return o + "\"";
}

std::string hex8(uint32_t v) {
  char b[16];
  snprintf(b, sizeof b, "0x%08x", v);
  return b;
}

std::string urlDecode(const std::string& s) {
  std::string o;
  for (size_t i = 0; i < s.size(); i++) {
    if (s[i] == '+') {
      o.push_back(' ');
    } else if (s[i] == '%' && i + 2 < s.size()) {
      o.push_back(static_cast<char>(strtol(s.substr(i + 1, 2).c_str(), nullptr, 16)));
      i += 2;
    } else {
      o.push_back(s[i]);
    }
  }
  return o;
}

// Shell-like split: whitespace separated, '...' and "..." group, \ escapes.
std::vector<std::string> splitArgs(const std::string& s) {
  std::vector<std::string> out;
  std::string cur;
  bool have = false;
  char quote = 0;
  for (size_t i = 0; i < s.size(); i++) {
    char c = s[i];
    if (quote) {
      if (c == quote) quote = 0;
      else if (c == '\\' && quote == '"' && i + 1 < s.size()) cur.push_back(s[++i]);
      else cur.push_back(c);
    } else if (c == '\'' || c == '"') {
      quote = c;
      have = true;
    } else if (c == '\\' && i + 1 < s.size()) {
      cur.push_back(s[++i]);
      have = true;
    } else if (isspace(static_cast<unsigned char>(c))) {
      if (have) out.push_back(cur);
      cur.clear();
      have = false;
    } else {
      cur.push_back(c);
      have = true;
    }
  }
  if (have) out.push_back(cur);
  return out;
}

// Only relative paths inside the working directory, no "..", no drive letters.
bool safePath(const std::string& p) {
  if (p.empty() || p[0] == '/' || p[0] == '\\' || p.find("..") != std::string::npos) return false;
  if (p.find(':') != std::string::npos) return false;
  return true;
}
bool isAsm(const std::string& p) {
  auto ends = [&](const char* e) {
    size_t n = strlen(e);
    return p.size() > n && p.compare(p.size() - n, n, e) == 0;
  };
  return ends(".asm") || ends(".s");
}

void listAsm(const std::string& dir, int depth, std::vector<std::string>& out) {
  if (depth > 4) return;
  DIR* d = opendir(dir.empty() ? "." : dir.c_str());
  if (!d) return;
  std::vector<std::string> names;
  while (dirent* e = readdir(d)) names.push_back(e->d_name);
  closedir(d);
  std::sort(names.begin(), names.end());
  for (const auto& n : names) {
    if (n[0] == '.' || n == "build" || n == "node_modules") continue;
    std::string p = dir.empty() ? n : dir + "/" + n;
    struct stat st;
    if (stat(p.c_str(), &st) != 0) continue;
    if (S_ISDIR(st.st_mode)) listAsm(p, depth + 1, out);
    else if (S_ISREG(st.st_mode) && isAsm(p)) out.push_back(p);
  }
}

// Every folder below dir (as listAsm walks them), so that empty ones show in the Explorer too.
void listDirs(const std::string& dir, int depth, std::vector<std::string>& out) {
  if (depth > 4) return;
  DIR* d = opendir(dir.empty() ? "." : dir.c_str());
  if (!d) return;
  std::vector<std::string> names;
  while (dirent* e = readdir(d)) names.push_back(e->d_name);
  closedir(d);
  std::sort(names.begin(), names.end());
  for (const auto& n : names) {
    if (n[0] == '.' || n == "build" || n == "node_modules") continue;
    std::string p = dir.empty() ? n : dir + "/" + n;
    struct stat st;
    if (stat(p.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) continue;
    out.push_back(p);
    listDirs(p, depth + 1, out);
  }
}

// A folder name the Explorer would show: no hidden names, and not the ones it skips.
bool visibleDirPath(const std::string& p) {
  size_t i = 0;
  while (i <= p.size()) {
    size_t j = p.find('/', i);
    if (j == std::string::npos) j = p.size();
    std::string part = p.substr(i, j - i);
    if (part.empty() || part[0] == '.' || part == "build" || part == "node_modules") return false;
    i = j + 1;
  }
  return true;
}

// ---------------------------------------------------------------- session

enum Status { ST_EMPTY, ST_READY, ST_RUNNING, ST_PAUSED, ST_INPUT, ST_DONE, ST_ERROR };
const char* kStatusNames[] = {"empty", "ready", "running", "paused", "input", "done", "error"};

constexpr int64_t kSlice = 4'000'000;          // instructions per run slice
constexpr int64_t kTracedSlice = 300'000;      // the same, while tracing (~5 ms)
constexpr size_t kConsoleMax = 4u << 20;       // keep the last 4 MiB of output
// A full-speed Run records backstep history for this many instructions (about a
// second); past that, the program runs untraced at full speed (fused steps,
// native loop kernels) and the history is dropped, so long programs such as the
// LLMs are not held to the tracer's speed. Stepping, slowed runs and open tools
// that count every instruction are always traced.
constexpr uint64_t kBackstepBudget = 100'000'000;

class Session {
 public:
  Session() {
    hooks_.out = [this](const std::string& s) { appendConsole(s); };
    hooks_.getChar = [this]() { return getChar(); };
    hooks_.inputReady = [this]() {
      std::lock_guard<std::mutex> io(ioMu_);
      return !input_.empty();
    };
    hooks_.mmioActive = [this]() { return mmioTool_.load(); };
    hooks_.mmioKeyReady = [this]() {
      std::lock_guard<std::mutex> io(ioMu_);
      return !mmioKeys_.empty();
    };
    hooks_.mmioKey = [this]() {
      std::lock_guard<std::mutex> io(ioMu_);
      if (mmioKeys_.empty()) return -1;
      int k = static_cast<unsigned char>(mmioKeys_.front());
      mmioKeys_.pop_front();
      return k;
    };
    hooks_.mmioDisplay = [this](char ch) {
      std::lock_guard<std::mutex> io(ioMu_);
      mmioOut_ += ch;
      if (mmioOut_.size() > (1u << 20)) {
        mmioBase_ += mmioOut_.size() / 2;
        mmioOut_.erase(0, mmioOut_.size() / 2);
      }
    };
    hooks_.labKey = [this]() { return labKey_.load(); };
    hooks_.bitmapClickReady = [this]() {
      return bitmapClickCount_.load(std::memory_order_acquire) > 0;
    };
    hooks_.bitmapClickPeek = [this](BitmapClick& out) {
      std::lock_guard<std::mutex> io(ioMu_);
      if (bitmapClicks_.empty()) return false;
      out = bitmapClicks_.front();
      return true;
    };
    hooks_.bitmapClickPop = [this](BitmapClick& out) {
      std::lock_guard<std::mutex> io(ioMu_);
      if (bitmapClicks_.empty()) return false;
      out = bitmapClicks_.front();
      bitmapClicks_.pop_front();
      bitmapClickCount_.store(bitmapClicks_.size(), std::memory_order_release);
      return true;
    };
    hooks_.cameraInfo = [this](uint32_t& w, uint32_t& h, bool& live) {
      std::lock_guard<std::mutex> cl(camMu_);
      w = camW_;
      h = camH_;
      live = camSeq_ > 0 && std::chrono::steady_clock::now() - camTime_ < std::chrono::seconds(2);
      return camSeq_;
    };
    hooks_.cameraTake = [this](uint64_t after, std::vector<uint32_t>& px, uint32_t& w, uint32_t& h, uint64_t& seq) {
      std::lock_guard<std::mutex> cl(camMu_);
      if (camSeq_ <= after || camFrame_.empty()) return false;
      px = camFrame_;
      w = camW_;
      h = camH_;
      seq = camSeq_;
      return true;
    };
  }
  ~Session() { stopRunner(); }

  std::string assembleReq(const std::string& path, const std::string& source, const std::string& args,
                          bool startMain, bool delayed, const std::string& targetId = "") {
    stopRunner();
    auto lk = lockCpu();
    std::string want = !targetId.empty() ? targetId : detectTarget(source);
    if (want.empty()) want = kDefaultTarget;
    if (want != tgt_->info().id) {
      std::unique_ptr<Target> t = makeTarget(want);
      if (!t) return "{\"ok\":false,\"errors\":[" + jsonStr("unknown target '" + want + "'") + "],\"warnings\":[]}";
      tgt_ = std::move(t);
      loaded_ = false;
    }
    path_ = path;
    source_ = source;
    args_ = args;
    startMain_ = startMain;
    delayed_ = delayed;
    AssemblerOptions o;
    o.delayedBranching = delayed;
    std::map<std::string, std::string> src{{path, source}};
    prog_ = tgt_->assemble({path}, o, &src);
    std::ostringstream js;
    js << "{\"ok\":" << (prog_.errors.empty() ? "true" : "false") << ",\"errors\":[";
    for (size_t i = 0; i < prog_.errors.size(); i++) js << (i ? "," : "") << jsonStr(prog_.errors[i]);
    js << "],\"warnings\":[";
    for (size_t i = 0; i < prog_.warnings.size(); i++) js << (i ? "," : "") << jsonStr(prog_.warnings[i]);
    js << "]}";
    if (!prog_.errors.empty()) {
      loaded_ = false;
      status_ = ST_EMPTY;
      message_ = "Assembly failed";
      return js.str();
    }
    pcIndex_.clear();
    for (size_t i = 0; i < prog_.text.size(); i++) pcIndex_[prog_.text[i].addr] = i;
    breakpoints_.clear();
    loadCpu();
    return js.str();
  }

  std::string targetId() {
    auto lk = lockCpu();
    return tgt_->info().id;
  }

  void reset() {
    stopRunner();
    auto lk = lockCpu();
    if (prog_.errors.empty() && !prog_.text.empty()) loadCpu();
  }

  void run(bool step, int speed) {
    {
      auto lk = lockCpu();
      if (!loaded_ || (status_ != ST_READY && status_ != ST_PAUSED)) return;
    }
    if (runner_.joinable()) runner_.join();  // previous run has already stopped
    {
      auto lk = lockCpu();
      status_ = ST_RUNNING;
      message_.clear();
    }
    speed_ = speed;
    pauseReq_ = false;
    abortReq_ = false;
    runner_ = std::thread([this, step] { runLoop(step); });
  }

  void pause() { pauseReq_ = true; }

  void sendInput(const std::string& text) {
    {
      std::lock_guard<std::mutex> io(ioMu_);
      for (char c : text) input_.push_back(c);
    }
    appendConsole(text);  // echo, like MARS's Run I/O pane
    ioCv_.notify_all();
  }

  void setBreakpoint(uint32_t addr, bool on) {
    auto lk = lockCpu();
    if (on) breakpoints_.insert(addr); else breakpoints_.erase(addr);
    if (loaded_ && status_ != ST_RUNNING && status_ != ST_INPUT) tgt_->setBreakpoints(breakpoints_);
    else pendingBp_ = true;
  }

  // Undoes the last instruction (MARS's Backstep).
  std::string backstep() {
    auto lk = lockCpu();
    if (!loaded_ || !mips() || (status_ != ST_PAUSED && status_ != ST_DONE && status_ != ST_ERROR && status_ != ST_READY))
      return "{\"ok\":false}";
    if (!tracer_.stepBack(mips()->cpu())) return "{\"ok\":false}";
    status_ = ST_PAUSED;
    message_.clear();
    return "{\"ok\":true}";
  }

  void setTools(const std::map<std::string, std::string>& q) {
    auto lk = lockCpu();
    auto flag = [&](const char* k, bool& v) {
      auto it = q.find(k);
      if (it != q.end()) v = it->second == "1";
    };
    flag("backstep", tracer_.backstep);
    flag("stats", tracer_.stats);
    flag("cache", tracer_.cache);
    flag("memmap", tracer_.memmap);
    flag("bht", tracer_.bht);
    const bool hadPipe = tracer_.pipe;
    flag("pipe", tracer_.pipe);
    if (tracer_.pipe && !hadPipe) tracer_.pipeline.reset();  // it starts from what runs next
    auto it = q.find("mmio");
    if (it != q.end()) mmioTool_ = it->second == "1";
    if (!tracer_.backstep) tracer_.clearHistory();
  }

  void configTool(const std::map<std::string, std::string>& q) {
    auto lk = lockCpu();
    auto num = [&](const char* k, int def) {
      auto it = q.find(k);
      return it == q.end() ? def : atoi(it->second.c_str());
    };
    auto it = q.find("tool");
    std::string tool = it == q.end() ? "" : it->second;
    if (tool == "cache") {
      CacheConfig c = tracer_.dcache.cfg;
      c.placement = num("placement", c.placement);
      c.replace = num("replace", c.replace);
      c.blocks = num("blocks", c.blocks);
      c.blockWords = num("blockWords", c.blockWords);
      c.setSize = num("setSize", c.setSize);
      tracer_.dcache.configure(c);
    } else if (tool == "bht") {
      BhtConfig c = tracer_.bhtSim.cfg;
      c.entries = num("entries", c.entries);
      c.bits = num("bits", c.bits);
      c.initTaken = num("init", c.initTaken ? 1 : 0) == 1;
      tracer_.bhtSim.configure(c);
    } else if (tool == "stats") {
      tracer_.istats.reset();
    } else if (tool == "memmap") {
      tracer_.mem.reset();
    } else if (tool == "pipe") {
      PipeConfig c = tracer_.pipeline.cfg;
      c.forwarding = num("forwarding", c.forwarding ? 1 : 0) == 1;
      c.branchInId = num("branchInId", c.branchInId ? 1 : 0) == 1;
      tracer_.pipeline.configure(c);
    } else if (tool == "mmio") {
      std::lock_guard<std::mutex> io(ioMu_);
      mmioBase_ += mmioOut_.size();
      mmioOut_.clear();
      mmioKeys_.clear();
    } else if (tool == "bitmap") {
      std::lock_guard<std::mutex> io(ioMu_);
      bitmapClicks_.clear();
      bitmapClickCount_.store(0, std::memory_order_release);
    }
  }

  std::string toolData(uint32_t memBase, int memUnits, int memWords, size_t mmioFrom, int pipeRows) {
    auto lk = lockCpu();
    std::ostringstream js;
    js << "{\"history\":" << tracer_.history() << ",\"stats\":" << tracer_.istats.json()
       << ",\"cache\":" << tracer_.dcache.json() << ",\"bht\":" << tracer_.bhtSim.json()
       << ",\"memmap\":" << tracer_.mem.json(memBase, std::max(0, std::min(memUnits, 16384)), std::max(1, std::min(memWords, 64)))
       << ",\"pipe\":" << tracer_.pipeline.json(std::max(0, std::min(pipeRows, 200)));
    uint32_t lab = loaded_ ? tgt_->read32(0xffff0010) : 0;
    js << ",\"lab\":[" << (lab & 0xff) << "," << ((lab >> 8) & 0xff) << "]";
    {
      std::lock_guard<std::mutex> io(ioMu_);
      size_t end = mmioBase_ + mmioOut_.size();
      size_t from = std::max(mmioFrom, mmioBase_);
      if (from > end) from = mmioBase_;
      js << ",\"mmioEnd\":" << end << ",\"mmioFrom\":" << from << ",\"mmio\":" << jsonStr(mmioOut_.substr(from - mmioBase_))
         << ",\"mmioQueued\":" << mmioKeys_.size() << ",\"bitmapQueued\":" << bitmapClicks_.size();
    }
    js << "}";
    return js.str();
  }

  void mmioType(const std::string& text) {
    std::lock_guard<std::mutex> io(ioMu_);
    for (char ch : text) mmioKeys_.push_back(ch);
  }
  void setLabKey(int k) { labKey_ = k < 0 || k > 15 ? -1 : k; }
  void bitmapClick(uint32_t x, uint32_t y, uint32_t button) {
    if (button < 1 || button > 3) return;
    std::lock_guard<std::mutex> io(ioMu_);
    if (bitmapClicks_.size() >= 256) bitmapClicks_.pop_front();
    bitmapClicks_.push_back(BitmapClick{x, y, button});
    bitmapClickCount_.store(bitmapClicks_.size(), std::memory_order_release);
  }

  // Camera tool: the page posts each frame as little-endian 0x00RRGGBB words.
  bool cameraFrame(uint32_t w, uint32_t h, const std::string& body) {
    if (w == 0 || h == 0 || w > 1024 || h > 1024 || body.size() != static_cast<size_t>(w) * h * 4) return false;
    std::lock_guard<std::mutex> cl(camMu_);
    camFrame_.resize(static_cast<size_t>(w) * h);
    memcpy(camFrame_.data(), body.data(), body.size());
    camW_ = w;
    camH_ = h;
    camSeq_++;
    camTime_ = std::chrono::steady_clock::now();
    return true;
  }
  void cameraStop() {
    std::lock_guard<std::mutex> cl(camMu_);
    camTime_ = std::chrono::steady_clock::time_point();
  }
  std::string cameraJson() {
    std::lock_guard<std::mutex> cl(camMu_);
    std::ostringstream js;
    js << "{\"frames\":" << camSeq_ << ",\"w\":" << camW_ << ",\"h\":" << camH_ << "}";
    return js.str();
  }

  // Raw memory words for the Bitmap Display, little-endian.
  std::string memoryBytes(uint32_t addr, uint32_t words) {
    auto lk = lockCpu();
    std::string out(static_cast<size_t>(words) * 4, '\0');
    if (loaded_)
      for (uint32_t i = 0; i < words; i++) {
        uint32_t w = tgt_->read32((addr & ~3u) + 4 * i);
        memcpy(&out[4 * i], &w, 4);
      }
    return out;
  }

  // Floating Point Representation tool: writes $f<i> while the program is stopped.
  bool setFloatReg(int i, uint32_t bits) {
    auto lk = lockCpu();
    if (!loaded_ || i < 0 || i > 31 || status_ == ST_RUNNING || status_ == ST_INPUT) return false;
    return tgt_->setReg(MipsTarget::kF0 + i, bits);
  }

  std::string state(size_t conFrom) {
    auto lk = lockCpu();
    std::ostringstream js;
    js << "{\"boardsRev\":" << g_boardsRev.load() << ",\"status\":\"" << kStatusNames[status_] << "\",\"message\":" << jsonStr(message_)
       << ",\"path\":" << jsonStr(path_);
    js << ",\"target\":" << jsonStr(tgt_->info().id);
    if (loaded_) {
      Target& t = *tgt_;
      js << ",\"pc\":" << t.pc() << ",\"steps\":" << t.steps() << ",\"mips\":" << mips_;
      auto it = pcIndex_.find(t.pc());
      js << ",\"pcLine\":" << (it != pcIndex_.end() ? prog_.text[it->second].loc.line : 0);
      // Every target: its registers by name, in register-panel order.
      js << ",\"regs\":[";
      const auto& regs = t.registers();
      for (size_t i = 0; i < regs.size(); i++)
      {
        uint64_t v = t.reg(static_cast<int>(i));
        js << (i ? "," : "") << "[" << jsonStr(regs[i].name) << "," << regs[i].bits << ",";
        if (regs[i].bits > 32) js << "\"" << v << "\"";  // beyond what a JSON number holds exactly in JavaScript
        else js << v;
        js << "]";
      }
      js << "]";
      // MIPS-only fields the IDE's register, FP and CP0 panels read.
      if (MipsTarget* m = mips()) {
        CPU& c = m->cpu();
        js << ",\"hi\":" << c.hi << ",\"lo\":" << c.lo << ",\"fcc\":" << c.fcc << ",\"heap\":" << c.heapPtr;
        js << ",\"r\":[";
        for (int i = 0; i < 32; i++) js << (i ? "," : "") << c.r[i];
        js << "],\"f\":[";
        for (int i = 0; i < 32; i++) js << (i ? "," : "") << c.f[i];
        js << "],\"cp0\":[" << c.cp0[8] << "," << c.cp0[12] << "," << c.cp0[13] << "," << c.cp0[14] << "]";
      }
      js << ",\"history\":" << tracer_.history();
      std::vector<uint32_t> bps(breakpoints_.begin(), breakpoints_.end());
      std::sort(bps.begin(), bps.end());
      js << ",\"bps\":[";
      for (size_t i = 0; i < bps.size(); i++) js << (i ? "," : "") << bps[i];
      js << "]";
    }
    {
      std::lock_guard<std::mutex> io(ioMu_);
      size_t end = conBase_ + console_.size();
      size_t from = std::max(conFrom, conBase_);
      if (from > end) from = conBase_;  // client is ahead (after a reset): resend all
      js << ",\"conEnd\":" << end << ",\"conFrom\":" << from << ",\"con\":" << jsonStr(console_.substr(from - conBase_));
    }
    js << "}";
    return js.str();
  }

  std::string listing() {
    auto lk = lockCpu();
    std::ostringstream js;
    js << "{\"rows\":[";
    int lastLine = -1;
    for (size_t i = 0; i < prog_.text.size(); i++) {
      const AssembledWord& w = prog_.text[i];
      bool first = w.loc.line != lastLine || (i > 0 && w.addr != prog_.text[i - 1].addr + prog_.text[i - 1].size);
      lastLine = w.loc.line;
      std::string src = first ? w.source : "";
      size_t b = src.find_first_not_of(" \t");
      src = b == std::string::npos ? "" : src.substr(b);
      js << (i ? "," : "") << "[" << w.addr << "," << w.word << "," << jsonStr(tgt_->disassemble(w)) << ","
         << w.loc.line << "," << jsonStr(src) << "," << (w.loc.file == 0 ? 1 : 0) << "," << static_cast<int>(w.size) << "]";
    }
    js << "],\"symbols\":[";
    std::vector<std::pair<uint32_t, std::string>> syms;
    for (const auto& kv : prog_.globals) syms.push_back({kv.second, kv.first});
    if (!prog_.locals.empty())
      for (const auto& kv : prog_.locals[0])
        if (!prog_.globals.count(kv.first)) syms.push_back({kv.second, kv.first});
    std::sort(syms.begin(), syms.end());
    for (size_t i = 0; i < syms.size(); i++)
      js << (i ? "," : "") << "[" << jsonStr(syms[i].second) << "," << syms[i].first << "]";
    js << "]}";
    return js.str();
  }

  std::string memory(uint32_t addr, int rows) {
    auto lk = lockCpu();
    addr &= ~31u;
    std::ostringstream js;
    js << "{\"addr\":" << addr << ",\"words\":[";
    for (int i = 0; i < rows * 8; i++) {
      uint32_t a = addr + 4 * static_cast<uint32_t>(i);
      uint32_t v = loaded_ ? tgt_->read32(a) : 0;
      js << (i ? "," : "") << v;
    }
    js << "]}";
    return js.str();
  }

 private:
  std::unique_lock<std::mutex> lockCpu() {
    waiters_++;
    std::unique_lock<std::mutex> lk(cpuMu_);
    waiters_--;
    return lk;
  }

  // Caller holds cpuMu_.
  void loadCpu() {
    tgt_->setIoHooks(&hooks_);
    LoadOptions lo;
    lo.delayedBranching = delayed_;
    lo.startMain = startMain_;
    lo.args = splitArgs(args_);
    tgt_->load(prog_, lo);
    loaded_ = true;
    tgt_->setBreakpoints(breakpoints_);
    {
      std::lock_guard<std::mutex> io(ioMu_);
      conBase_ += console_.size();
      console_.clear();
      input_.clear();
    }
    tracer_.clearHistory();
    tracer_.resetTools();
    {
      std::lock_guard<std::mutex> io(ioMu_);
      mmioBase_ += mmioOut_.size();
      mmioOut_.clear();
      mmioKeys_.clear();
      bitmapClicks_.clear();
      bitmapClickCount_.store(0, std::memory_order_release);
    }
    status_ = ST_READY;
    message_.clear();
    mips_ = 0;
  }

  void stopRunner() {
    abortReq_ = true;
    pauseReq_ = true;
    ioCv_.notify_all();
    if (runner_.joinable()) runner_.join();
    abortReq_ = false;
  }

  void appendConsole(const std::string& s) {
    std::lock_guard<std::mutex> io(ioMu_);
    console_ += s;
    if (console_.size() > kConsoleMax) {
      size_t drop = console_.size() - kConsoleMax / 2;
      console_.erase(0, drop);
      conBase_ += drop;
    }
  }

  // Runs on the runner thread while it holds cpuMu_ (via runLock_).
  int getChar() {
    std::unique_lock<std::mutex> io(ioMu_);
    if (input_.empty()) {
      status_ = ST_INPUT;
      std::unique_lock<std::mutex>* rl = runLock_;
      io.unlock();
      if (rl) rl->unlock();  // let the UI read state while we wait
      io.lock();
      ioCv_.wait(io, [&] { return !input_.empty() || abortReq_.load(); });
      io.unlock();
      if (rl) rl->lock();
      io.lock();
      if (abortReq_) throw SimException{EXC_FATAL, 0, "terminated by user"};
      status_ = ST_RUNNING;
    }
    char c = input_.front();
    input_.pop_front();
    return static_cast<unsigned char>(c);
  }

  void runLoop(bool step) {
    bool first = true;
    bool fast = false;  // past kBackstepBudget: running untraced
    auto t0 = std::chrono::steady_clock::now();
    uint64_t s0 = 0;
    for (;;) {
      auto lk = lockCpu();
      Target& c = *tgt_;
      MipsTarget* mt = mips();  // the backstep tracer and tools exist for MIPS only
      if (first) s0 = c.steps();
      if (pendingBp_) {
        c.setBreakpoints(breakpoints_);
        pendingBp_ = false;
      }
      runLock_ = &lk;
      if (!fast && !step && speed_ == 0 && tracer_.onlyBackstep() && c.steps() - s0 >= kBackstepBudget) {
        fast = true;
        tracer_.clearHistory();
      }
      const bool traced = mt && tracer_.active() && !(fast && tracer_.onlyBackstep());
      int64_t limit = static_cast<int64_t>(c.steps()) + ((step || speed_ > 0) ? 1 : traced ? kTracedSlice : kSlice);
      StopReason r = traced ? tracer_.run(mt->cpu(), limit, first) : c.run(limit, first);
      if (!traced) tracer_.clearHistory();  // untraced steps cannot be undone
      runLock_ = nullptr;
      first = false;
      c.flushIo();
      double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
      if (secs > 0.05) mips_ = (c.steps() - s0) / secs / 1e6;
      if (r == StopReason::MaxSteps) {
        if (step || pauseReq_ || abortReq_) {
          status_ = ST_PAUSED;
          break;
        }
        status_ = ST_RUNNING;
        int speed = speed_;
        lk.unlock();
        if (speed > 0)
          std::this_thread::sleep_for(std::chrono::microseconds(1000000 / speed));
        else if (waiters_ > 0)
          std::this_thread::sleep_for(std::chrono::microseconds(200));
        continue;
      }
      switch (r) {
        case StopReason::Breakpoint:
          status_ = ST_PAUSED;
          message_ = "Stopped at breakpoint " + hex8(c.pc());
          break;
        case StopReason::Exit:
          status_ = ST_DONE;
          message_ = "Program finished (exit code " + std::to_string(c.exitCode()) + ")";
          appendConsole("\n-- program is finished running --\n");
          break;
        case StopReason::DropOff:
          status_ = ST_DONE;
          message_ = "Program finished (dropped off bottom)";
          appendConsole("\n-- program is finished running (dropped off bottom) --\n");
          break;
        case StopReason::Error: {
          status_ = ST_ERROR;
          std::string where = prog_.describe(c.errorPc());
          message_ = "Runtime exception at " + hex8(c.errorPc()) + (where.empty() ? "" : " (" + where + ")") +
                     ": " + c.errorMessage();
          appendConsole("\nError: " + message_ + "\n");
          break;
        }
        default:
          break;
      }
      break;
    }
  }

  std::mutex cpuMu_;
  std::atomic<int> waiters_{0};
  std::unique_ptr<Target> tgt_ = makeTarget(kDefaultTarget);
  bool loaded_ = false;  // tgt_ holds a machine with a program in it
  MipsTarget* mips() { return dynamic_cast<MipsTarget*>(tgt_.get()); }
  Program prog_;
  std::unordered_map<uint32_t, size_t> pcIndex_;
  std::unordered_set<uint32_t> breakpoints_;
  bool pendingBp_ = false;
  std::string path_, source_, args_;
  bool startMain_ = true, delayed_ = false;
  std::atomic<int> status_{ST_EMPTY};
  std::string message_;
  double mips_ = 0;
  std::atomic<int> speed_{0};

  Tracer tracer_;
  std::atomic<bool> mmioTool_{false};
  std::atomic<int> labKey_{-1};

  std::mutex ioMu_;
  std::condition_variable ioCv_;
  std::string mmioOut_;        // Keyboard and Display MMIO tool: display text
  size_t mmioBase_ = 0;        // offset of mmioOut_[0] in all display text
  std::deque<char> mmioKeys_;  // keys typed into the tool, not yet read
  std::deque<BitmapClick> bitmapClicks_;  // clicks on the Bitmap Display, not yet read
  std::atomic<size_t> bitmapClickCount_{0};
  std::mutex camMu_;                       // Camera tool: the latest frame
  std::vector<uint32_t> camFrame_;
  uint32_t camW_ = 0, camH_ = 0;
  uint64_t camSeq_ = 0;
  std::chrono::steady_clock::time_point camTime_;
  std::string console_;
  size_t conBase_ = 0;
  std::deque<char> input_;

  std::atomic<bool> pauseReq_{false}, abortReq_{false};
  std::thread runner_;
  std::unique_lock<std::mutex>* runLock_ = nullptr;
  IoHooks hooks_;
};

// ---------------------------------------------------------------- HTTP

struct Request {
  std::string method, path, body, host, origin, client;
  std::map<std::string, std::string> query;
  std::string q(const std::string& k, const std::string& def = "") const {
    auto it = query.find(k);
    return it == query.end() ? def : it->second;
  }
};

struct Response {
  int code = 200;
  std::string type = "application/json";
  std::string body;
};

void parseTarget(const std::string& target, Request& req) {
  size_t qm = target.find('?');
  req.path = target.substr(0, qm);
  if (qm != std::string::npos) {
    std::istringstream qs(target.substr(qm + 1));
    std::string kv;
    while (std::getline(qs, kv, '&')) {
      size_t eq = kv.find('=');
      if (eq == std::string::npos) req.query[urlDecode(kv)] = "";
      else req.query[urlDecode(kv.substr(0, eq))] = urlDecode(kv.substr(eq + 1));
    }
  }
}

bool readRequest(sock_t fd, Request& req) {
  std::string data;
  char buf[65536];
  size_t headerEnd = std::string::npos;
  while (headerEnd == std::string::npos) {
    auto n = recv(fd, buf, static_cast<int>(sizeof buf), 0);
    if (n <= 0) return false;
    data.append(buf, n);
    headerEnd = data.find("\r\n\r\n");
    if (data.size() > (1u << 20) && headerEnd == std::string::npos) return false;
  }
  std::istringstream hs(data.substr(0, headerEnd));
  std::string line, target, version;
  std::getline(hs, line);
  std::istringstream rl(line);
  rl >> req.method >> target >> version;
  size_t contentLength = 0;
  while (std::getline(hs, line)) {
    std::string lower = line;
    for (auto& ch : lower) ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));
    if (lower.rfind("content-length:", 0) == 0) contentLength = strtoul(line.c_str() + 15, nullptr, 10);
    auto value = [&](size_t n) {
      std::string v = line.substr(n);
      while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) v.erase(0, 1);
      while (!v.empty() && (v.back() == '\r' || v.back() == ' ')) v.pop_back();
      return v;
    };
    if (lower.rfind("host:", 0) == 0) req.host = value(5);
    if (lower.rfind("origin:", 0) == 0) req.origin = value(7);
    if (lower.rfind("x-mips-client:", 0) == 0) req.client = value(14);
  }
  if (contentLength > (64u << 20)) return false;
  req.body = data.substr(headerEnd + 4);
  while (req.body.size() < contentLength) {
    auto n = recv(fd, buf, static_cast<int>(sizeof buf), 0);
    if (n <= 0) return false;
    req.body.append(buf, n);
  }
  parseTarget(target, req);
  return true;
}

void sendResponse(sock_t fd, const Response& r) {
  std::ostringstream h;
  h << "HTTP/1.1 " << r.code << (r.code == 200 ? " OK" : " Error") << "\r\n"
    << "Content-Type: " << r.type << "\r\n"
    << "Content-Length: " << r.body.size() << "\r\n"
    << "Cache-Control: no-store\r\nConnection: close\r\n\r\n";
  std::string out = h.str() + r.body;
  size_t off = 0;
  while (off < out.size()) {
    auto n = send(fd, out.data() + off, static_cast<int>(std::min<size_t>(out.size() - off, 1u << 30)), 0);
    if (n <= 0) break;
    off += static_cast<size_t>(n);
  }
}

Response err(int code, const std::string& msg) {
  return Response{code, "application/json", "{\"error\":" + jsonStr(msg) + "}"};
}

// The API answers only the IDE's own page: the Host must be a loopback name
// (this stops DNS rebinding) and a cross-site Origin is refused, so other web
// pages cannot browse folders or write files through it.
bool trustedRequest(const Request& req) {
  std::string h = req.host;
  size_t colon = h.rfind(':');
  if (colon != std::string::npos && h.find(']') == std::string::npos) h = h.substr(0, colon);
  else if (h.size() > 1 && h[0] == '[') h = h.substr(0, h.find(']') + 1);
  if (h != "127.0.0.1" && h != "localhost" && h != "[::1]") return false;
  return req.origin.empty() || req.origin == "http://" + req.host;
}

std::string pathUtf8(const std::filesystem::path& p) {
  auto u = p.u8string();
  return std::string(u.begin(), u.end());
}
std::filesystem::path pathFromUtf8(const std::string& s) {
#if defined(__cpp_char8_t)
  return std::filesystem::path(std::u8string(s.begin(), s.end()));
#else
  return std::filesystem::u8path(s);
#endif
}

// This program's own path, for the "Connect Claude Code or Codex" commands.
std::string exePath() {
  std::error_code ec;
#if defined(_WIN32)
  wchar_t buf[32768];
  DWORD n = GetModuleFileNameW(nullptr, buf, 32768);
  if (n == 0 || n >= 32768) return "";
  return pathUtf8(std::filesystem::path(std::wstring(buf, n)));
#elif defined(__APPLE__)
  char buf[4096];
  uint32_t size = sizeof buf;
  if (_NSGetExecutablePath(buf, &size) != 0) return "";
  return pathUtf8(std::filesystem::weakly_canonical(buf, ec));
#else
  auto p = std::filesystem::read_symlink("/proc/self/exe", ec);
  return ec ? "" : pathUtf8(p);
#endif
}

// Lists one folder for the Open dialog: sub-folders and .asm/.s files.
Response browse(const std::string& dirArg) {
  namespace fs = std::filesystem;
  std::error_code ec;
  fs::path dir = dirArg.empty() ? fs::current_path(ec) : pathFromUtf8(dirArg);
  dir = fs::absolute(dir, ec);
  if (ec || !fs::is_directory(dir, ec)) return err(404, "not a folder: " + dirArg);
  dir = fs::weakly_canonical(dir, ec);
  struct Entry { std::string name; bool isDir; };
  std::vector<Entry> entries;
  fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
  if (ec) return err(403, "cannot read " + pathUtf8(dir) + ": " + ec.message());
  for (; it != end; it.increment(ec)) {
    if (ec) break;
    std::string name = pathUtf8(it->path().filename());
    if (name.empty() || name[0] == '.') continue;
    std::error_code e2;
    if (it->is_directory(e2)) entries.push_back({name, true});
    else if (it->is_regular_file(e2) && isAsm(name)) entries.push_back({name, false});
  }
  std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
    if (a.isDir != b.isDir) return a.isDir;
    std::string x = a.name, y = b.name;
    for (auto& c : x) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    for (auto& c : y) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return x < y;
  });
  const char* homeEnv = getenv("HOME");
#ifdef _WIN32
  if (!homeEnv) homeEnv = getenv("USERPROFILE");
#endif
  fs::path parent = dir.parent_path();
  std::ostringstream js;
  js << "{\"path\":" << jsonStr(pathUtf8(dir))
     << ",\"parent\":" << jsonStr(parent == dir ? "" : pathUtf8(parent))
     << ",\"home\":" << jsonStr(homeEnv ? homeEnv : "")
     << ",\"sep\":" << jsonStr(std::string(1, static_cast<char>(fs::path::preferred_separator)))
     << ",\"entries\":[";
  for (size_t i = 0; i < entries.size(); i++)
    js << (i ? "," : "") << "{\"name\":" << jsonStr(entries[i].name) << ",\"dir\":" << (entries[i].isDir ? "true" : "false") << "}";
  js << "]}";
  return Response{200, "application/json", js.str()};
}

// What the last MCP client (Claude Code, Codex, ...) did, so the open page can
// follow along: it opens the file the agent saved or assembled, and so on.
struct AgentActivity {
  uint64_t rev = 0;
  std::string event, file;
} agent;

void noteAgent(const Request& req) {
  static const char* kEvents[] = {"/api/save", "/api/assemble", "/api/openfolder", "/api/run", "/api/step",
                                  "/api/reset", "/api/backstep", "/api/breakpoint", "/api/input", "/api/pause"};
  if (req.client != "mcp" || req.method != "POST") return;
  for (const char* e : kEvents)
    if (req.path == e) {
      agent.rev++;
      agent.event = req.path.substr(5);
      agent.file = req.q("path");
      return;
    }
}

Response handleApi(Session& s, const Request& req, const std::string& initialFile);

Response handle(Session& s, const Request& req, const std::string& initialFile) {
  if (req.path.rfind("/api/", 0) == 0 && !trustedRequest(req)) return err(403, "forbidden");
  Response r = handleApi(s, req, initialFile);
  if (r.code == 200) noteAgent(req);
  return r;
}

Response handleApi(Session& s, const Request& req, const std::string& initialFile) {
  const std::string& p = req.path;
  if (p == "/" || p == "/index.html")
    return Response{200, "text/html; charset=utf-8",
                    std::string(reinterpret_cast<const char*>(index_html), index_html_len)};
  if (p == "/api/config") {
    std::ostringstream js;
    std::error_code ec;
    auto cwd = std::filesystem::current_path(ec);
    // The starting file is offered only while it exists in the current folder
    // (after Open Folder it usually does not).
    std::error_code fe;
    std::string initial = !initialFile.empty() && std::filesystem::is_regular_file(initialFile, fe) ? initialFile : "";
    js << "{\"initial\":" << jsonStr(initial) << ",\"folder\":" << jsonStr(ec ? "" : pathUtf8(cwd.filename()))
       << ",\"cwd\":" << jsonStr(ec ? "" : pathUtf8(cwd)) << ",\"exe\":" << jsonStr(exePath()) << "}";
    return Response{200, "application/json", js.str()};
  }
  if (p == "/api/browse") return browse(req.q("dir"));
  if (p == "/api/openfolder" && req.method == "POST") {
    std::error_code ec;
    auto dir = std::filesystem::absolute(pathFromUtf8(req.q("path")), ec);
    if (ec || req.q("path").empty() || !std::filesystem::is_directory(dir, ec)) return err(404, "not a folder: " + req.q("path"));
    std::filesystem::current_path(dir, ec);
    if (ec) return err(403, "cannot open " + req.q("path") + ": " + ec.message());
    reloadBoardFiles();  // this folder's boards/
    auto cwd = std::filesystem::current_path(ec);
    return Response{200, "application/json",
                    "{\"folder\":" + jsonStr(pathUtf8(cwd.filename())) + ",\"cwd\":" + jsonStr(pathUtf8(cwd)) + "}"};
  }
  if (p == "/api/files") {
    std::vector<std::string> files;
    listAsm("", 0, files);
    std::string js = "[";
    for (size_t i = 0; i < files.size(); i++) js += (i ? "," : "") + jsonStr(files[i]);
    return Response{200, "application/json", js + "]"};
  }
  if (p == "/api/file") {
    std::string path = req.q("path");
    if (!safePath(path) || !isAsm(path)) return err(400, "invalid path");
    std::ifstream in(path, std::ios::binary);
    if (!in) return err(404, "cannot open " + path);
    std::ostringstream ss;
    ss << in.rdbuf();
    return Response{200, "text/plain; charset=utf-8", ss.str()};
  }
  if (p == "/api/folders") {
    std::vector<std::string> dirs;
    listDirs("", 0, dirs);
    std::string js = "[";
    for (size_t i = 0; i < dirs.size(); i++) js += (i ? "," : "") + jsonStr(dirs[i]);
    return Response{200, "application/json", js + "]"};
  }
  if (p == "/api/mkdir" && req.method == "POST") {
    std::string path = req.q("path");
    while (path.size() > 1 && path.back() == '/') path.pop_back();
    if (!safePath(path) || !visibleDirPath(path)) return err(400, "invalid folder name");
    std::error_code ec;
    auto dir = pathFromUtf8(path);
    if (std::filesystem::is_regular_file(dir, ec)) return err(409, "a file named " + path + " already exists");
    if (std::filesystem::is_directory(dir, ec)) return err(409, "the folder " + path + " already exists");
    std::filesystem::create_directories(dir, ec);
    if (ec) return err(500, "cannot create " + path + ": " + ec.message());
    return Response{200, "application/json", "{\"ok\":true}"};
  }
  if (p == "/api/save" && req.method == "POST") {
    std::string path = req.q("path");
    if (!safePath(path) || !isAsm(path)) return err(400, "only .asm/.s files inside this folder can be saved");
    {
      std::error_code ec;
      auto parent = pathFromUtf8(path).parent_path();
      if (!parent.empty()) std::filesystem::create_directories(parent, ec);
    }
    std::ofstream out(path, std::ios::binary);
    if (!out) return err(500, "cannot write " + path);
    out << req.body;
    return Response{200, "application/json", "{\"ok\":true}"};
  }
  if (p == "/api/assemble" && req.method == "POST") {
    std::string path = req.q("path", "untitled.asm");
    if (!safePath(path)) return err(400, "invalid path");
    return Response{200, "application/json",
                    s.assembleReq(path, req.body, req.q("args"), req.q("sm", "1") == "1", req.q("db") == "1",
                                  req.q("target"))};
  }
  if (p == "/api/targets") {
    // Board files may have changed since the last look: read them again.
    const std::vector<std::string> problems = reloadBoardFiles();
    std::ostringstream js;
    js << "{\"default\":" << jsonStr(kDefaultTarget) << ",\"current\":" << jsonStr(s.targetId()) << ",\"boardProblems\":[";
    for (size_t i = 0; i < problems.size(); i++) js << (i ? "," : "") << jsonStr(problems[i]);
    js << "],\"targets\":[";
    bool first = true;
    for (const auto& t : listTargets()) {
      js << (first ? "" : ",") << "{\"id\":" << jsonStr(t.id) << ",\"kind\":" << jsonStr(targetKindName(t.kind))
         << ",\"source\":" << jsonStr(t.source)
         << ",\"name\":" << jsonStr(t.name)
         << ",\"isa\":" << jsonStr(t.isa) << ",\"board\":" << jsonStr(t.board.name)
         << ",\"description\":" << jsonStr(t.board.description) << ",\"clockHz\":" << t.board.clockHz << ",\"regions\":[";
      for (size_t i = 0; i < t.board.regions.size(); i++) {
        const MemRegion& r = t.board.regions[i];
        js << (i ? "," : "") << "{\"name\":" << jsonStr(r.name) << ",\"base\":" << r.base << ",\"size\":" << r.size
           << ",\"r\":" << r.read << ",\"w\":" << r.write << ",\"x\":" << r.exec << "}";
      }
      js << "]}";
      first = false;
    }
    js << "]}";
    return Response{200, "application/json", js.str()};
  }
  // Board files (see target.h): the form's choices, a target as a board file, save, delete.
  if (p == "/api/boards/options") return Response{200, "application/json", boardOptionsJson()};
  if (p == "/api/boards/get") {
    std::string j = boardFileJson(req.q("id"));
    if (j.empty()) return err(404, "no target '" + req.q("id") + "'");
    return Response{200, "application/json", j};
  }
  if (p == "/api/boards/save" && req.method == "POST") {
    std::string path, e = saveBoardFile(req.body, req.q("folder") == "1", req.q("replace"), &path);
    if (!e.empty()) return err(400, e);
    g_boardsRev++;
    return Response{200, "application/json", "{\"ok\":true,\"path\":" + jsonStr(path) + "}"};
  }
  if (p == "/api/boards/delete" && req.method == "POST") {
    std::string e = deleteBoardFile(req.q("id"));
    if (!e.empty()) return err(400, e);
    g_boardsRev++;
    return Response{200, "application/json", "{\"ok\":true}"};
  }
  if (p == "/api/run" && req.method == "POST") {
    s.run(false, atoi(req.q("speed", "0").c_str()));
    return Response{200, "application/json", "{\"ok\":true}"};
  }
  if (p == "/api/step" && req.method == "POST") {
    s.run(true, 0);
    return Response{200, "application/json", "{\"ok\":true}"};
  }
  if (p == "/api/pause" && req.method == "POST") {
    s.pause();
    return Response{200, "application/json", "{\"ok\":true}"};
  }
  if (p == "/api/reset" && req.method == "POST") {
    s.reset();
    return Response{200, "application/json", "{\"ok\":true}"};
  }
  if (p == "/api/input" && req.method == "POST") {
    s.sendInput(req.body);
    return Response{200, "application/json", "{\"ok\":true}"};
  }
  if (p == "/api/breakpoint" && req.method == "POST") {
    s.setBreakpoint(static_cast<uint32_t>(strtoul(req.q("addr").c_str(), nullptr, 0)), req.q("on") == "1");
    return Response{200, "application/json", "{\"ok\":true}"};
  }
  if (p == "/api/backstep" && req.method == "POST") return Response{200, "application/json", s.backstep()};
  if (p == "/api/tools" && req.method == "POST") {
    s.setTools(req.query);
    return Response{200, "application/json", "{\"ok\":true}"};
  }
  if (p == "/api/toolcfg" && req.method == "POST") {
    s.configTool(req.query);
    return Response{200, "application/json", "{\"ok\":true}"};
  }
  if (p == "/api/tooldata")
    return Response{200, "application/json",
                    s.toolData(static_cast<uint32_t>(strtoul(req.q("mbase", "0x10010000").c_str(), nullptr, 0)),
                               atoi(req.q("munits", "0").c_str()), atoi(req.q("mwords", "1").c_str()),
                               strtoull(req.q("mmio", "0").c_str(), nullptr, 10), atoi(req.q("prows", "0").c_str()))};
  if (p == "/api/mmio/key" && req.method == "POST") {
    s.mmioType(req.body);
    return Response{200, "application/json", "{\"ok\":true}"};
  }
  if (p == "/api/lab/key" && req.method == "POST") {
    s.setLabKey(atoi(req.q("k", "-1").c_str()));
    return Response{200, "application/json", "{\"ok\":true}"};
  }
  if (p == "/api/setfreg" && req.method == "POST") {
    bool ok = s.setFloatReg(atoi(req.q("i", "-1").c_str()),
                            static_cast<uint32_t>(strtoul(req.q("bits", "0").c_str(), nullptr, 0)));
    return ok ? Response{200, "application/json", "{\"ok\":true}"} : err(409, "stop the program first");
  }
  if (p == "/api/bitmap") {
    uint32_t words = static_cast<uint32_t>(std::min<unsigned long>(strtoul(req.q("words", "0").c_str(), nullptr, 0), 1u << 24));
    return Response{200, "application/octet-stream",
                    s.memoryBytes(static_cast<uint32_t>(strtoul(req.q("addr", "0x10010000").c_str(), nullptr, 0)), words)};
  }
  if (p == "/api/bitmap/click" && req.method == "POST") {
    uint32_t x = static_cast<uint32_t>(strtoul(req.q("x", "0").c_str(), nullptr, 0));
    uint32_t y = static_cast<uint32_t>(strtoul(req.q("y", "0").c_str(), nullptr, 0));
    uint32_t button = static_cast<uint32_t>(strtoul(req.q("button", "1").c_str(), nullptr, 0));
    if (button < 1 || button > 3) return err(400, "invalid button (1=left, 2=right, 3=middle)");
    s.bitmapClick(x, y, button);
    return Response{200, "application/json", "{\"ok\":true}"};
  }
  if (p == "/api/camera/frame" && req.method == "POST") {
    uint32_t w = static_cast<uint32_t>(strtoul(req.q("w", "0").c_str(), nullptr, 10));
    uint32_t h = static_cast<uint32_t>(strtoul(req.q("h", "0").c_str(), nullptr, 10));
    if (!s.cameraFrame(w, h, req.body)) return err(400, "frame must be w*h*4 bytes, at most 1024 x 1024");
    return Response{200, "application/json", "{\"ok\":true}"};
  }
  if (p == "/api/camera/stop" && req.method == "POST") {
    s.cameraStop();
    return Response{200, "application/json", "{\"ok\":true}"};
  }
  if (p == "/api/camera") return Response{200, "application/json", s.cameraJson()};
  if (p == "/api/state") {
    std::string js = s.state(strtoull(req.q("con", "0").c_str(), nullptr, 10));
    std::error_code ec;
    auto cwd = std::filesystem::current_path(ec);
    js.pop_back();  // the closing brace
    js += ",\"agent\":{\"rev\":" + std::to_string(agent.rev) + ",\"event\":" + jsonStr(agent.event) +
          ",\"file\":" + jsonStr(agent.file) + ",\"folder\":" + jsonStr(ec ? "" : pathUtf8(cwd.filename())) +
          ",\"cwd\":" + jsonStr(ec ? "" : pathUtf8(cwd)) + "}}";
    return Response{200, "application/json", js};
  }
  if (p == "/api/agent")
    return Response{200, "application/json",
                    agent::poll(req.q("agent"), strtoull(req.q("epoch", "0").c_str(), nullptr, 10),
                                strtoull(req.q("since", "0").c_str(), nullptr, 10), req.q("recheck") == "1")};
  if (p == "/api/agent/send" && req.method == "POST") {
    if (req.client == "mcp") return err(403, "forbidden");
    std::string e = agent::send(req.q("agent"), req.body, req.q("file"), exePath());
    return e.empty() ? Response{200, "application/json", "{\"ok\":true}"} : err(409, e);
  }
  if (p == "/api/agent/stop" && req.method == "POST") {
    agent::stop();
    return Response{200, "application/json", "{\"ok\":true}"};
  }
  if (p == "/api/agent/reset" && req.method == "POST") {
    agent::reset(req.q("agent"));
    return Response{200, "application/json", "{\"ok\":true}"};
  }
  if (p == "/api/listing") return Response{200, "application/json", s.listing()};
  if (p == "/api/memory") {
    uint32_t addr = static_cast<uint32_t>(strtoul(req.q("addr", "0x10010000").c_str(), nullptr, 0));
    int rows = std::max(1, std::min(256, atoi(req.q("rows", "16").c_str())));
    return Response{200, "application/json", s.memory(addr, rows)};
  }
  return err(404, "not found");
}

// Where a running IDE says which port it is on, for `titan mcp` to find it.
std::filesystem::path discoveryFile() {
  const char* home = getenv("HOME");
#ifdef _WIN32
  if (!home) home = getenv("USERPROFILE");
#endif
  if (!home) return {};
  return pathFromUtf8(home) / ".titan" / "gui.json";
}

void writeDiscovery(int port) {
  auto f = discoveryFile();
  if (f.empty()) return;
  std::error_code ec;
  std::filesystem::create_directories(f.parent_path(), ec);
  std::ofstream out(f, std::ios::binary | std::ios::trunc);
  if (out) out << "{\"port\":" << port << "}\n";
}

void startSockets() {
  static bool started = false;
  if (started) return;
  started = true;
#ifdef _WIN32
  WSADATA wsa;
  WSAStartup(MAKEWORD(2, 2), &wsa);
#else
  signal(SIGPIPE, SIG_IGN);
#endif
}

}  // namespace

int guiDiscoveredPort() {
  std::ifstream in(discoveryFile(), std::ios::binary);
  std::string s((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  size_t k = s.find("\"port\":");
  return k == std::string::npos ? 0 : atoi(s.c_str() + k + 7);
}

int guiApiLocal(const std::string& method, const std::string& target, const std::string& body, std::string& out) {
  static Session session;
  Request req;
  req.method = method;
  req.body = body;
  req.host = "127.0.0.1";
  req.client = "mcp";
  parseTarget(target, req);
  Response r = handle(session, req, "");
  out = r.body;
  return r.code;
}

int guiApiBrowser(const std::string& method, const std::string& target, const std::string& body, std::string& out,
                  std::string& type) {
  static Session session;
  Request req;
  req.method = method;
  req.body = body;
  req.host = "127.0.0.1";  // the page is the only caller
  req.client = "web";
  parseTarget(target, req);
  Response r = handle(session, req, "");
  out = std::move(r.body);
  type = r.type;
  return r.code;
}

int guiApiRemote(int port, const std::string& method, const std::string& target, const std::string& body,
                 std::string& out) {
  startSockets();
  sock_t fd = socket(AF_INET, SOCK_STREAM, 0);
  if (!sockValid(fd)) return 0;
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = htons(static_cast<uint16_t>(port));
  if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0) { closeSock(fd); return 0; }
  std::string host = "127.0.0.1:" + std::to_string(port);
  std::string reqText = method + " " + target + " HTTP/1.1\r\nHost: " + host + "\r\nX-MIPS-Client: mcp\r\n" +
                        "Content-Length: " + std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
  size_t off = 0;
  while (off < reqText.size()) {
    auto n = send(fd, reqText.data() + off, static_cast<int>(reqText.size() - off), 0);
    if (n <= 0) { closeSock(fd); return 0; }
    off += static_cast<size_t>(n);
  }
  std::string resp;
  char buf[65536];
  for (;;) {
    auto n = recv(fd, buf, static_cast<int>(sizeof buf), 0);
    if (n <= 0) break;
    resp.append(buf, static_cast<size_t>(n));
  }
  closeSock(fd);
  size_t he = resp.find("\r\n\r\n");
  if (resp.rfind("HTTP/1.1 ", 0) != 0 || he == std::string::npos) return 0;
  out = resp.substr(he + 4);
  return atoi(resp.c_str() + 9);
}

int runGui(int port, const std::string& initialFile, bool openBrowser) {
  reloadBoardFiles();
#ifdef _WIN32
  WSADATA wsa;
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
    fprintf(stderr, "cannot start Windows sockets\n");
    return 1;
  }
#else
  signal(SIGPIPE, SIG_IGN);
#endif
  sock_t srv = socket(AF_INET, SOCK_STREAM, 0);
  if (!sockValid(srv)) {
    perror("socket");
    return 1;
  }
  int one = 1;
#ifdef _WIN32
  // Windows' SO_REUSEADDR would let two servers share a port; ask for the opposite.
  setsockopt(srv, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&one), sizeof one);
#else
  setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
#endif
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);  // local only
  // port <= 0: no port was asked for, so take the first free one from 8765 up.
  bool autoPort = port <= 0;
  int first = autoPort ? 8765 : port, last = autoPort ? 8765 + 20 : port;
  for (port = first;; port++) {
    addr.sin_port = htons(static_cast<uint16_t>(port));
    if (bind(srv, reinterpret_cast<sockaddr*>(&addr), sizeof addr) == 0) break;
#ifdef _WIN32
    int e = WSAGetLastError();
    bool inUse = e == WSAEADDRINUSE || e == WSAEACCES;
#else
    int e = errno;
    bool inUse = e == EADDRINUSE;
#endif
    if (!inUse || port >= last) {
      fprintf(stderr, "cannot listen on 127.0.0.1:%d (error %d)\n", port, e);
      return 1;
    }
  }
  listen(srv, 32);
  writeDiscovery(port);
  agent::setPort(port);
  agent::installCleanup();
  std::string url = "http://127.0.0.1:" + std::to_string(port) + "/";
#ifdef _WIN32
  printf("Titan is running at %s\nKeep this window open while you use it; close it to quit.\n", url.c_str());
#else
  printf("Titan IDE running at %s  (Ctrl+C to quit)\n", url.c_str());
#endif
  fflush(stdout);
  if (openBrowser) {
#ifdef _WIN32
    if (reinterpret_cast<INT_PTR>(ShellExecuteA(nullptr, "open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32)
      fprintf(stderr, "could not open a browser; visit %s\n", url.c_str());
#else
#ifdef __APPLE__
    std::string cmd = "open '" + url + "' >/dev/null 2>&1 &";
#else
    std::string cmd = "xdg-open '" + url + "' >/dev/null 2>&1 &";
#endif
    if (system(cmd.c_str()) != 0) fprintf(stderr, "could not open a browser; visit %s\n", url.c_str());
#endif
  }
  Session session;
  for (;;) {
    sock_t fd = accept(srv, nullptr, nullptr);
    if (!sockValid(fd)) continue;
    Request req;
    if (readRequest(fd, req)) sendResponse(fd, handle(session, req, initialFile));
    closeSock(fd);
  }
}

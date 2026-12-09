// The IDE's chat panel: Claude Code, run in the background (see agent.h).
#include "agent.h"

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace agent {
namespace {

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
        if (c < 0x20) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); o += b; }
        else o += static_cast<char>(c);
    }
  }
  return o + "\"";
}

std::mutex m;
std::vector<std::string> lines;  // JSON strings, one per output line
uint64_t epoch = 1;              // bumped when the conversation is cleared
std::string sessionId;           // Claude Code's session, for --resume
bool running = false;
int port = 0;

#ifndef _WIN32

volatile pid_t gChild = 0;  // the running Claude Code process group, for the signal handler
bool stopping = false;      // Stop was pressed during this reply

// Claude Code's own installer puts it in ~/.local/bin, which an app opened from
// the Finder does not have on its PATH, so look in the usual places too. The
// copy inside the Claude desktop app is the last resort.
std::string findClaude() {
  namespace fs = std::filesystem;
  std::vector<std::string> c;
  if (const char* e = getenv("TITAN_CLAUDE")) c.push_back(e);
  if (const char* path = getenv("PATH")) {
    std::string p = path;
    size_t a = 0;
    while (a <= p.size()) {
      size_t b = p.find(':', a);
      if (b == std::string::npos) b = p.size();
      if (b > a) c.push_back(p.substr(a, b - a) + "/claude");
      a = b + 1;
    }
  }
  std::string home = getenv("HOME") ? getenv("HOME") : "";
  if (!home.empty()) {
    c.push_back(home + "/.local/bin/claude");
    c.push_back(home + "/.claude/local/claude");
    c.push_back(home + "/.npm-global/bin/claude");
  }
  c.push_back("/opt/homebrew/bin/claude");
  c.push_back("/usr/local/bin/claude");
  for (const auto& p : c) {
    struct stat st;
    if (stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode) && access(p.c_str(), X_OK) == 0) return p;
  }
  // ~/Library/Application Support/Claude/claude-code/<version>/<build>/claude.app/Contents/MacOS/claude
  std::error_code ec;
  fs::path root = fs::path(home) / "Library/Application Support/Claude/claude-code";
  std::string best;
  fs::file_time_type bestTime{};
  if (!home.empty() && fs::is_directory(root, ec))
    for (const auto& v : fs::directory_iterator(root, ec))
      for (const auto& b : fs::directory_iterator(v.path(), ec)) {
        fs::path exe = b.path() / "claude.app/Contents/MacOS/claude";
        if (access(exe.c_str(), X_OK) != 0) continue;
        auto t = fs::last_write_time(exe, ec);
        if (best.empty() || t > bestTime) { best = exe.string(); bestTime = t; }
      }
  return best;
}

std::string claudePath;
std::chrono::steady_clock::time_point lastLook;

// Looks for Claude Code again at most every 2 seconds while it is missing.
const std::string& claude() {
  auto now = std::chrono::steady_clock::now();
  if ((claudePath.empty() || access(claudePath.c_str(), X_OK) != 0) &&
      (lastLook.time_since_epoch().count() == 0 || now - lastLook > std::chrono::seconds(2))) {
    lastLook = now;
    claudePath = findClaude();
  }
  return claudePath;
}

void onSignal(int sig) {
  pid_t p = gChild;
  if (p > 0) kill(-p, SIGTERM);
  signal(sig, SIG_DFL);
  raise(sig);
}

// Reads one reply's output until Claude Code exits.
void reader(pid_t pid, int inFd, int outFd, std::string text, uint64_t myEpoch) {
  for (size_t off = 0; off < text.size();) {  // the message goes in on stdin
    ssize_t n = write(inFd, text.data() + off, text.size() - off);
    if (n <= 0) break;
    off += static_cast<size_t>(n);
  }
  close(inFd);
  std::string buf;
  char chunk[65536];
  auto take = [&](const std::string& line) {
    if (line.empty()) return;
    std::lock_guard<std::mutex> lk(m);
    if (epoch != myEpoch) return;
    lines.push_back(jsonStr(line));
    if (sessionId.empty()) {
      size_t k = line.find("\"session_id\":\"");
      if (k != std::string::npos) {
        k += 14;
        size_t e = line.find('"', k);
        if (e != std::string::npos) sessionId = line.substr(k, e - k);
      }
    }
  };
  for (;;) {
    ssize_t n = read(outFd, chunk, sizeof chunk);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) break;
    buf.append(chunk, static_cast<size_t>(n));
    size_t a = 0, nl;
    while ((nl = buf.find('\n', a)) != std::string::npos) {
      take(buf.substr(a, nl - a));
      a = nl + 1;
    }
    buf.erase(0, a);
  }
  take(buf);
  close(outFd);
  int status = 0;
  while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
  std::lock_guard<std::mutex> lk(m);
  gChild = 0;
  running = false;
  if (epoch == myEpoch) {
    int code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    int sig = WIFSIGNALED(status) ? WTERMSIG(status) : 0;
    lines.push_back(jsonStr("{\"type\":\"mips_exit\",\"code\":" + std::to_string(code) + ",\"signal\":" +
                            std::to_string(sig) + ",\"stopped\":" + (stopping ? "true" : "false") + "}"));
  }
}

#endif  // !_WIN32

}  // namespace

void setPort(int p) { port = p; }

std::string poll(uint64_t ep, uint64_t since) {
  std::lock_guard<std::mutex> lk(m);
#ifdef _WIN32
  std::string path;
  const char* reason = "The chat panel is available in the macOS app and on macOS/Linux for now. On Windows, "
                       "connect Claude Code from a terminal (File > Connect Claude Code or Codex).";
#else
  const std::string& path = claude();
  const char* reason = "";
#endif
  if (ep != epoch) since = 0;
  if (since > lines.size()) since = lines.size();
  std::string js = "{\"available\":" + std::string(path.empty() ? "false" : "true") + ",\"claude\":" + jsonStr(path) +
                   ",\"reason\":" + jsonStr(reason) + ",\"running\":" + (running ? "true" : "false") +
                   ",\"epoch\":" + std::to_string(epoch) + ",\"from\":" + std::to_string(since) +
                   ",\"next\":" + std::to_string(lines.size()) + ",\"lines\":[";
  for (size_t i = since; i < lines.size(); i++) js += (i > since ? "," : "") + lines[i];
  return js + "]}";
}

std::string send(const std::string& text, const std::string& file, const std::string& exe) {
#ifdef _WIN32
  return "The chat panel is not available on Windows yet.";
#else
  std::lock_guard<std::mutex> lk(m);
  if (running) return "Claude is still answering; stop it first.";
  const std::string& bin = claude();
  if (bin.empty()) return "Claude Code was not found. Install it, then try again.";

  std::string mcp = "{\"mcpServers\":{\"titan\":{\"command\":" + jsonStr(exe) + ",\"args\":[\"mcp\"],\"env\":{\"TITAN_GUI_PORT\":" +
                    jsonStr(std::to_string(port)) + "}}}}";
  std::string sys =
      "You are running inside the chat panel of Titan, a MARS-compatible MIPS assembler, simulator and IDE. "
      "The user sees the IDE beside this chat: the editor, the Execute view (text segment and data memory), the "
      "registers and the Run I/O console. Your tools are the titan tools, and they act on this IDE window: files "
      "you write open in its editor, and when you assemble, run, step or set breakpoints the user watches it "
      "happen. Use them to write, run and debug MIPS assembly in the open folder. Keep replies short and plain; "
      "the user can see the code and the simulator, so don't paste whole programs into the chat unless asked.";
  if (!file.empty()) sys += " The file open in the editor is " + file + ".";

  std::vector<std::string> args = {bin, "-p", "--output-format", "stream-json", "--verbose",
                                   "--include-partial-messages", "--tools", "", "--strict-mcp-config",
                                   "--mcp-config", mcp, "--allowedTools", "mcp__titan", "--append-system-prompt", sys};
  if (!sessionId.empty()) { args.push_back("--resume"); args.push_back(sessionId); }
  std::vector<char*> argv;
  for (auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
  argv.push_back(nullptr);

  // Its environment, with Claude Code's folder and Homebrew's on the PATH (an
  // npm-installed `claude` needs `node`).
  std::vector<std::string> envs;
  std::string path = std::filesystem::path(bin).parent_path().string() + ":/opt/homebrew/bin:/usr/local/bin";
  for (char** e = environ; *e; e++) {
    if (strncmp(*e, "PATH=", 5) == 0) path += std::string(":") + (*e + 5);
    else if (strncmp(*e, "CLAUDECODE=", 11) != 0) envs.push_back(*e);
  }
  envs.push_back("PATH=" + path);
  std::vector<char*> envp;
  for (auto& e : envs) envp.push_back(const_cast<char*>(e.c_str()));
  envp.push_back(nullptr);

  int in[2], out[2];
  if (pipe(in) != 0) return "cannot start Claude Code (pipe)";
  if (pipe(out) != 0) { close(in[0]); close(in[1]); return "cannot start Claude Code (pipe)"; }
  posix_spawn_file_actions_t fa;
  posix_spawn_file_actions_init(&fa);
  posix_spawn_file_actions_adddup2(&fa, in[0], 0);
  posix_spawn_file_actions_adddup2(&fa, out[1], 1);
  posix_spawn_file_actions_adddup2(&fa, out[1], 2);
  posix_spawn_file_actions_addclose(&fa, in[1]);
  posix_spawn_file_actions_addclose(&fa, out[0]);
  posix_spawnattr_t at;
  posix_spawnattr_init(&at);
  posix_spawnattr_setflags(&at, POSIX_SPAWN_SETPGROUP);  // its own group, so Stop ends its children too
  posix_spawnattr_setpgroup(&at, 0);
  pid_t pid = 0;
  int rc = posix_spawn(&pid, bin.c_str(), &fa, &at, argv.data(), envp.data());
  posix_spawn_file_actions_destroy(&fa);
  posix_spawnattr_destroy(&at);
  close(in[0]);
  close(out[1]);
  if (rc != 0) {
    close(in[1]);
    close(out[0]);
    return "cannot start " + bin + ": " + strerror(rc);
  }
  running = true;
  stopping = false;
  gChild = pid;
  lines.push_back(jsonStr("{\"type\":\"mips_user\",\"text\":" + jsonStr(text) + "}"));
  std::thread(reader, pid, in[1], out[0], text, epoch).detach();
  return "";
#endif
}

void stop() {
#ifndef _WIN32
  std::lock_guard<std::mutex> lk(m);
  if (running && gChild > 0) {
    stopping = true;
    kill(-gChild, SIGTERM);
  }
#endif
}

void reset() {
  stop();
  std::lock_guard<std::mutex> lk(m);
  epoch++;
  lines.clear();
  sessionId.clear();
}

void installCleanup() {
#ifndef _WIN32
  signal(SIGINT, onSignal);
  signal(SIGTERM, onSignal);
  signal(SIGHUP, onSignal);
#endif
}

}  // namespace agent

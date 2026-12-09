// SPDX-License-Identifier: GPL-2.0-or-later
// The IDE's AI chat panel: runs local coding agents in the background (see agent.h).
#include "agent.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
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

struct AgentInfo {
  const char* id;
  const char* name;
  const char* envVar;
  const char* bin;
};

constexpr AgentInfo kAgents[] = {
    {"claude", "Claude Code", "TITAN_CLAUDE", "claude"},
    {"codex", "Codex", "TITAN_CODEX", "codex"},
    {"antigravity", "Antigravity (Google)", "TITAN_ANTIGRAVITY", "agy"},
    {"gemini", "Gemini CLI", "TITAN_GEMINI", "gemini"},
    {"copilot", "GitHub Copilot", "TITAN_COPILOT", "copilot"},
    {"cursor", "Cursor", "TITAN_CURSOR", "cursor-agent"},
    {"opencode", "OpenCode", "TITAN_OPENCODE", "opencode"},
};

const AgentInfo* findAgentInfo(const std::string& id) {
  for (const auto& a : kAgents)
    if (id == a.id) return &a;
  return nullptr;
}

struct ChatSession {
  std::vector<std::string> lines;  // JSON strings, one per output line
  uint64_t epoch = 1;              // bumped when the conversation is cleared
  std::string sessionId;           // CLI session/thread id for resume
};

std::mutex m;
std::map<std::string, ChatSession> sessions;
std::string activeAgent;
std::string runningAgent;
bool running = false;
int port = 0;

ChatSession& sessionFor(const std::string& id) {
  return sessions[id];
}

#ifndef _WIN32

volatile pid_t gChild = 0;  // the running agent process group, for the signal handler
bool stopping = false;      // Stop was pressed during this reply

bool isExecutable(const std::string& p) {
  struct stat st;
  return !p.empty() && stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode) && access(p.c_str(), X_OK) == 0;
}

std::string homeDir() {
  const char* h = getenv("HOME");
  return h ? std::string(h) : std::string();
}

// Collects candidate directories where user-installed CLIs live (Finder-launched
// macOS apps do not inherit shell PATHs such as ~/.local/bin, Homebrew, or nvm).
std::vector<std::string> searchDirs() {
  namespace fs = std::filesystem;
  std::vector<std::string> dirs;
  auto add = [&](const std::string& d) {
    if (d.empty()) return;
    if (std::find(dirs.begin(), dirs.end(), d) == dirs.end()) dirs.push_back(d);
  };
  if (const char* path = getenv("PATH")) {
    std::string p = path;
    size_t a = 0;
    while (a <= p.size()) {
      size_t b = p.find(':', a);
      if (b == std::string::npos) b = p.size();
      if (b > a) add(p.substr(a, b - a));
      a = b + 1;
    }
  }
  std::string home = homeDir();
  if (!home.empty()) {
    add(home + "/.local/bin");
    add(home + "/.npm-global/bin");
    add(home + "/.bun/bin");
    add(home + "/.volta/bin");
    add(home + "/.asdf/shims");
    add(home + "/.mise/shims");
    add(home + "/.opencode/bin");
    // nvm-installed global npm CLIs (newest version directory first)
    std::error_code ec;
    fs::path nvm = fs::path(home) / ".nvm/versions/node";
    if (fs::is_directory(nvm, ec)) {
      std::vector<std::string> vers;
      for (const auto& entry : fs::directory_iterator(nvm, ec)) {
        if (entry.is_directory(ec)) vers.push_back(entry.path().string());
      }
      std::sort(vers.begin(), vers.end(), std::greater<std::string>());
      for (const auto& v : vers) add(v + "/bin");
    }
  }
  add("/opt/homebrew/bin");
  add("/usr/local/bin");
  return dirs;
}

std::string findAgentBinary(const AgentInfo& info) {
  namespace fs = std::filesystem;
  std::string home = homeDir();
  if (const char* e = getenv(info.envVar)) {
    if (isExecutable(e)) return e;
  }

  auto dirs = searchDirs();
  for (const auto& d : dirs) {
    std::string p = d + "/" + info.bin;
    if (isExecutable(p)) return p;
  }

  std::string id = info.id;
  if (id == "antigravity") {
    std::vector<std::string> extra;
    if (!home.empty()) {
      extra.push_back(home + "/.antigravity/bin/agy");
      extra.push_back(home + "/.gemini/antigravity/bin/agy");
    }
    extra.push_back("/Applications/Antigravity.app/Contents/Resources/app/bin/agy");
    for (const auto& p : extra) {
      if (isExecutable(p)) return p;
    }
  } else if (id == "claude" && !home.empty()) {
    std::string local = home + "/.claude/local/claude";
    if (isExecutable(local)) return local;
    // ~/Library/Application Support/Claude/claude-code/<version>/<build>/claude.app/Contents/MacOS/claude
    std::error_code ec;
    fs::path root = fs::path(home) / "Library/Application Support/Claude/claude-code";
    std::string best;
    fs::file_time_type bestTime{};
    if (fs::is_directory(root, ec)) {
      for (const auto& v : fs::directory_iterator(root, ec)) {
        for (const auto& b : fs::directory_iterator(v.path(), ec)) {
          fs::path exe = b.path() / "claude.app/Contents/MacOS/claude";
          if (!isExecutable(exe.string())) continue;
          auto t = fs::last_write_time(exe, ec);
          if (best.empty() || t > bestTime) {
            best = exe.string();
            bestTime = t;
          }
        }
      }
    }
    if (!best.empty()) return best;
  } else if (id == "codex") {
    std::string appBin = "/Applications/Codex.app/Contents/Resources/codex";
    if (isExecutable(appBin)) return appBin;
  } else if (id == "cursor" && !home.empty()) {
    // Cursor's CLI installer installs either `cursor-agent` or `agent` under ~/.local/bin or ~/.cursor/bin.
    for (const std::string& p : {home + "/.cursor/bin/cursor-agent", home + "/.cursor/bin/agent",
                                 home + "/.local/bin/agent"}) {
      if (isExecutable(p)) return p;
    }
  }
  return "";
}

std::map<std::string, std::string> binPaths;
std::chrono::steady_clock::time_point lastScan;

void refreshBins(bool force) {
  auto now = std::chrono::steady_clock::now();
  bool need = force || lastScan.time_since_epoch().count() == 0 ||
              now - lastScan > std::chrono::seconds(2);
  if (!need) {
    for (const auto& a : kAgents) {
      auto it = binPaths.find(a.id);
      if (it != binPaths.end() && !it->second.empty() && !isExecutable(it->second)) {
        need = true;
        break;
      }
    }
  }
  if (!need) return;
  lastScan = now;
  for (const auto& a : kAgents) {
    auto& slot = binPaths[a.id];
    if (force || slot.empty() || !isExecutable(slot)) slot = findAgentBinary(a);
  }
}

std::string defaultAgentId() {
  if (!activeAgent.empty() && findAgentInfo(activeAgent)) return activeAgent;
  for (const auto& a : kAgents) {
    if (!binPaths[a.id].empty()) return a.id;
  }
  return "claude";
}

// ---------------------------------------------------------------- minimal JSON DOM for config files
// Used to safely add/update only `mcpServers.titan` in ~/.gemini/settings.json
// or ~/.cursor/mcp.json without disturbing any other user settings.

struct JVal {
  enum Type { Null, Bool, Num, Str, Arr, Obj } t = Null;
  bool b = false;
  std::string raw;  // raw number token, or decoded string
  std::vector<JVal> a;
  std::vector<std::pair<std::string, JVal>> o;

  static JVal str(const std::string& s) { JVal v; v.t = Str; v.raw = s; return v; }
  static JVal boolean(bool b) { JVal v; v.t = Bool; v.b = b; return v; }
  static JVal arr() { JVal v; v.t = Arr; return v; }
  static JVal obj() { JVal v; v.t = Obj; return v; }

  JVal* get(const std::string& k) {
    for (auto& kv : o) if (kv.first == k) return &kv.second;
    return nullptr;
  }
  JVal& set(const std::string& k, JVal v) {
    for (auto& kv : o) if (kv.first == k) { kv.second = std::move(v); return kv.second; }
    o.emplace_back(k, std::move(v));
    return o.back().second;
  }
};

struct JParser {
  const std::string& s;
  size_t i = 0;
  bool ok = true;
  explicit JParser(const std::string& text) : s(text) {}
  void ws() { while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) i++; }
  bool lit(const char* w) {
    size_t n = strlen(w);
    if (s.compare(i, n, w) != 0) return ok = false;
    i += n;
    return true;
  }
  static void utf8(std::string& out, uint32_t c) {
    if (c < 0x80) out += static_cast<char>(c);
    else if (c < 0x800) { out += static_cast<char>(0xC0 | (c >> 6)); out += static_cast<char>(0x80 | (c & 63)); }
    else if (c < 0x10000) {
      out += static_cast<char>(0xE0 | (c >> 12)); out += static_cast<char>(0x80 | ((c >> 6) & 63));
      out += static_cast<char>(0x80 | (c & 63));
    } else {
      out += static_cast<char>(0xF0 | (c >> 18)); out += static_cast<char>(0x80 | ((c >> 12) & 63));
      out += static_cast<char>(0x80 | ((c >> 6) & 63)); out += static_cast<char>(0x80 | (c & 63));
    }
  }
  uint32_t hex4() {
    if (i + 4 > s.size()) { ok = false; return 0; }
    for (size_t k = 0; k < 4; k++) {
      char c = s[i + k];
      bool h = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
      if (!h) { ok = false; return 0; }
    }
    uint32_t v = static_cast<uint32_t>(strtoul(s.substr(i, 4).c_str(), nullptr, 16));
    i += 4;
    return v;
  }
  std::string str() {
    std::string out;
    if (i >= s.size() || s[i] != '"') { ok = false; return out; }
    i++;
    while (i < s.size() && s[i] != '"') {
      char c = s[i++];
      if (c != '\\') { out += c; continue; }
      if (i >= s.size()) { ok = false; return out; }
      char e = s[i++];
      switch (e) {
        case '"': out += '"'; break;
        case '\\': out += '\\'; break;
        case '/': out += '/'; break;
        case 'b': out += '\b'; break;
        case 'f': out += '\f'; break;
        case 'n': out += '\n'; break;
        case 'r': out += '\r'; break;
        case 't': out += '\t'; break;
        case 'u': {
          uint32_t c1 = hex4();
          if (c1 >= 0xD800 && c1 < 0xDC00 && i + 2 <= s.size() && s.compare(i, 2, "\\u") == 0) {
            i += 2;
            uint32_t c2 = hex4();
            c1 = 0x10000 + ((c1 - 0xD800) << 10) + (c2 - 0xDC00);
          }
          utf8(out, c1);
          break;
        }
        default: ok = false; return out;
      }
    }
    if (i >= s.size() || s[i] != '"') { ok = false; return out; }
    i++;
    return out;
  }
  JVal val() {
    ws();
    if (!ok || i >= s.size()) { ok = false; return {}; }
    char c = s[i];
    if (c == '"') return JVal::str(str());
    if (c == 't') { lit("true"); return JVal::boolean(true); }
    if (c == 'f') { lit("false"); return JVal::boolean(false); }
    if (c == 'n') { lit("null"); return {}; }
    if (c == '[') {
      i++;
      JVal a = JVal::arr();
      ws();
      if (i < s.size() && s[i] == ']') { i++; return a; }
      while (ok) {
        a.a.push_back(val());
        ws();
        if (i < s.size() && s[i] == ',') { i++; continue; }
        if (i < s.size() && s[i] == ']') { i++; break; }
        ok = false;
      }
      return a;
    }
    if (c == '{') {
      i++;
      JVal o = JVal::obj();
      ws();
      if (i < s.size() && s[i] == '}') { i++; return o; }
      while (ok) {
        ws();
        std::string k = str();
        ws();
        if (!ok || i >= s.size() || s[i] != ':') { ok = false; break; }
        i++;
        o.set(k, val());
        ws();
        if (i < s.size() && s[i] == ',') { i++; continue; }
        if (i < s.size() && s[i] == '}') { i++; break; }
        ok = false;
      }
      return o;
    }
    if (c == '-' || (c >= '0' && c <= '9')) {
      size_t start = i;
      if (s[i] == '-') i++;
      while (i < s.size() && ((s[i] >= '0' && s[i] <= '9') || s[i] == '.' || s[i] == 'e' || s[i] == 'E' ||
                              s[i] == '+' || s[i] == '-')) i++;
      JVal v;
      v.t = JVal::Num;
      v.raw = s.substr(start, i - start);
      return v;
    }
    ok = false;
    return {};
  }
};

void writeJsonPretty(std::ostringstream& os, const JVal& v, int indent) {
  auto pad = [&](int n) { for (int k = 0; k < n; k++) os << ' '; };
  switch (v.t) {
    case JVal::Null: os << "null"; break;
    case JVal::Bool: os << (v.b ? "true" : "false"); break;
    case JVal::Num: os << v.raw; break;
    case JVal::Str: os << jsonStr(v.raw); break;
    case JVal::Arr:
      if (v.a.empty()) { os << "[]"; break; }
      os << "[\n";
      for (size_t i = 0; i < v.a.size(); i++) {
        pad(indent + 2);
        writeJsonPretty(os, v.a[i], indent + 2);
        if (i + 1 < v.a.size()) os << ',';
        os << '\n';
      }
      pad(indent);
      os << ']';
      break;
    case JVal::Obj:
      if (v.o.empty()) { os << "{}"; break; }
      os << "{\n";
      for (size_t i = 0; i < v.o.size(); i++) {
        pad(indent + 2);
        os << jsonStr(v.o[i].first) << ": ";
        writeJsonPretty(os, v.o[i].second, indent + 2);
        if (i + 1 < v.o.size()) os << ',';
        os << '\n';
      }
      pad(indent);
      os << '}';
      break;
  }
}

void ensureJsonMcpServer(const std::string& cfgPath, const std::string& exe, bool withTrust,
                         const std::string& envPortVal) {
  namespace fs = std::filesystem;
  std::error_code ec;
  fs::path p(cfgPath);
  JVal root = JVal::obj();
  if (fs::exists(p, ec)) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return;
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    bool allWs = true;
    for (char c : text) if (c != ' ' && c != '\t' && c != '\n' && c != '\r') { allWs = false; break; }
    if (!allWs) {
      JParser jp(text);
      JVal parsed = jp.val();
      jp.ws();
      if (!jp.ok || jp.i != text.size() || parsed.t != JVal::Obj) return;  // leave non-standard file untouched
      root = std::move(parsed);
    }
  } else {
    fs::create_directories(p.parent_path(), ec);
  }

  JVal* servers = root.get("mcpServers");
  if (!servers || servers->t != JVal::Obj) servers = &root.set("mcpServers", JVal::obj());

  JVal desired = JVal::obj();
  desired.set("command", JVal::str(exe));
  JVal args = JVal::arr();
  args.a.push_back(JVal::str("mcp"));
  desired.set("args", std::move(args));
  if (!envPortVal.empty()) {
    JVal env = JVal::obj();
    env.set("TITAN_GUI_PORT", JVal::str(envPortVal));
    desired.set("env", std::move(env));
  }
  if (withTrust) desired.set("trust", JVal::boolean(true));

  // Skip writing if the existing entry already matches.
  if (JVal* cur = servers->get("titan"); cur && cur->t == JVal::Obj) {
    std::ostringstream a, b;
    writeJsonPretty(a, *cur, 0);
    writeJsonPretty(b, desired, 0);
    if (a.str() == b.str()) return;
  }
  servers->set("titan", std::move(desired));

  std::ostringstream out;
  writeJsonPretty(out, root, 0);
  out << '\n';
  fs::path tmp = p;
  tmp += ".titan.tmp";
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f) return;
    f << out.str();
  }
  fs::rename(tmp, p, ec);
  if (ec) fs::remove(tmp, ec);
}

std::string extractJsonStringField(const std::string& line, const std::string& key) {
  std::string needle = "\"" + key + "\"";
  size_t pos = 0;
  while ((pos = line.find(needle, pos)) != std::string::npos) {
    size_t k = pos + needle.size();
    while (k < line.size() && (line[k] == ' ' || line[k] == '\t')) k++;
    if (k >= line.size() || line[k] != ':') { pos += needle.size(); continue; }
    k++;
    while (k < line.size() && (line[k] == ' ' || line[k] == '\t')) k++;
    if (k >= line.size() || line[k] != '"') { pos += needle.size(); continue; }
    k++;
    std::string val;
    while (k < line.size() && line[k] != '"') {
      if (line[k] == '\\' && k + 1 < line.size()) { val += line[k + 1]; k += 2; }
      else val += line[k++];
    }
    if (k < line.size() && line[k] == '"' && !val.empty()) return val;
    pos += needle.size();
  }
  return "";
}

std::string extractSessionId(const std::string& agentId, const std::string& line) {
  if (agentId == "codex") return extractJsonStringField(line, "thread_id");
  if (agentId == "antigravity") {
    std::string s = extractJsonStringField(line, "conversation_id");
    return s.empty() ? extractJsonStringField(line, "session_id") : s;
  }
  if (agentId == "opencode") {
    std::string s = extractJsonStringField(line, "sessionID");
    return s.empty() ? extractJsonStringField(line, "session_id") : s;
  }
  if (agentId == "copilot") {
    std::string s = extractJsonStringField(line, "sessionId");
    return s.empty() ? extractJsonStringField(line, "session_id") : s;
  }
  return extractJsonStringField(line, "session_id");
}

void onSignal(int sig) {
  pid_t p = gChild;
  if (p > 0) kill(-p, SIGTERM);
  signal(sig, SIG_DFL);
  raise(sig);
}

// Reads one reply's output until the agent exits.
void reader(std::string agentId, pid_t pid, int inFd, int outFd, std::string stdinText, uint64_t myEpoch) {
  for (size_t off = 0; off < stdinText.size();) {
    ssize_t n = write(inFd, stdinText.data() + off, stdinText.size() - off);
    if (n <= 0) break;
    off += static_cast<size_t>(n);
  }
  close(inFd);
  std::string buf;
  char chunk[65536];
  auto take = [&](const std::string& line) {
    if (line.empty()) return;
    std::lock_guard<std::mutex> lk(m);
    auto& s = sessionFor(agentId);
    if (s.epoch != myEpoch) return;
    s.lines.push_back(jsonStr(line));
    if (s.sessionId.empty()) {
      std::string sid = extractSessionId(agentId, line);
      if (!sid.empty()) s.sessionId = sid;
    }
  };
  for (;;) {
    ssize_t n = read(outFd, chunk, sizeof chunk);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) break;
    buf.append(chunk, static_cast<size_t>(n));
    size_t a = 0, nl;
    while ((nl = buf.find('\n', a)) != std::string::npos) {
      std::string line = buf.substr(a, nl - a);
      if (!line.empty() && line.back() == '\r') line.pop_back();
      take(line);
      a = nl + 1;
    }
    buf.erase(0, a);
  }
  if (!buf.empty() && buf.back() == '\r') buf.pop_back();
  take(buf);
  close(outFd);
  int status = 0;
  while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
  std::lock_guard<std::mutex> lk(m);
  gChild = 0;
  running = false;
  runningAgent.clear();
  auto& s = sessionFor(agentId);
  if (s.epoch == myEpoch) {
    int code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    int sig = WIFSIGNALED(status) ? WTERMSIG(status) : 0;
    s.lines.push_back(jsonStr("{\"type\":\"mips_exit\",\"code\":" + std::to_string(code) + ",\"signal\":" +
                              std::to_string(sig) + ",\"stopped\":" + (stopping ? "true" : "false") + "}"));
  }
}

std::string buildSystemPrompt(const std::string& file) {
  std::string sys =
      "You are running inside the chat panel of Titan, a MARS-compatible MIPS assembler, simulator and IDE. "
      "The user sees the IDE beside this chat: the editor, the Execute view (text segment and data memory), the "
      "registers and the Run I/O console. Your tools are the titan MCP tools, and they act on this IDE window: files "
      "you write open in its editor, and when you assemble, run, step or set breakpoints the user watches it "
      "happen. Always use the titan tools (write_file, read_file, assemble, run, step, backstep, set_breakpoints, "
      "get_state, read_memory, send_input, reset, pause, get_workspace) rather than shell commands or direct file "
      "edits so the IDE stays in sync. Keep replies short and plain; the user can see the code and the simulator, "
      "so don't paste whole programs into the chat unless asked.";
  if (!file.empty()) sys += " The file open in the editor is " + file + ".";
  return sys;
}

std::string promptWithContext(const std::string& text, const std::string& file, const std::string& sys,
                              bool firstTurn) {
  if (firstTurn) return "[Titan IDE context: " + sys + "]\n\n" + text;
  if (!file.empty()) return "[Open file in Titan editor: " + file + "]\n\n" + text;
  return text;
}

#endif  // !_WIN32

}  // namespace

void setPort(int p) { port = p; }

std::string poll(const std::string& requestedId, uint64_t ep, uint64_t since, bool recheck) {
  std::lock_guard<std::mutex> lk(m);
#ifdef _WIN32
  std::string aid = findAgentInfo(requestedId) ? requestedId : "claude";
  std::string path;
  const char* reason = "The chat panel is available in the macOS app and on macOS/Linux for now. On Windows, "
                       "connect your coding agent from a terminal (File > Connect Coding Agents).";
  auto& s = sessionFor(aid);
  if (ep != s.epoch) since = 0;
  if (since > s.lines.size()) since = s.lines.size();
  std::string js = "{\"agent\":" + jsonStr(aid) + ",\"agents\":[";
  for (size_t i = 0; i < sizeof(kAgents) / sizeof(kAgents[0]); i++) {
    js += (i ? "," : "") + std::string("{\"id\":") + jsonStr(kAgents[i].id) + ",\"name\":" +
          jsonStr(kAgents[i].name) + ",\"available\":false,\"path\":\"\"}";
  }
  js += "],\"available\":false,\"path\":\"\",\"claude\":\"\",\"reason\":" + jsonStr(reason) +
        ",\"running\":false,\"runningAgent\":\"\",\"epoch\":" + std::to_string(s.epoch) +
        ",\"from\":" + std::to_string(since) + ",\"next\":" + std::to_string(s.lines.size()) + ",\"lines\":[";
  for (size_t i = since; i < s.lines.size(); i++) js += (i > since ? "," : "") + s.lines[i];
  return js + "]}";
#else
  refreshBins(recheck);
  std::string aid = findAgentInfo(requestedId) ? requestedId : defaultAgentId();
  if (!requestedId.empty() && findAgentInfo(requestedId)) activeAgent = aid;
  else if (activeAgent.empty()) activeAgent = aid;

  const std::string& path = binPaths[aid];
  auto& s = sessionFor(aid);
  if (ep != s.epoch) since = 0;
  if (since > s.lines.size()) since = s.lines.size();

  std::string js = "{\"agent\":" + jsonStr(aid) + ",\"agents\":[";
  for (size_t i = 0; i < sizeof(kAgents) / sizeof(kAgents[0]); i++) {
    const std::string& p = binPaths[kAgents[i].id];
    js += (i ? "," : "") + std::string("{\"id\":") + jsonStr(kAgents[i].id) + ",\"name\":" +
          jsonStr(kAgents[i].name) + ",\"available\":" + (p.empty() ? "false" : "true") +
          ",\"path\":" + jsonStr(p) + "}";
  }
  js += "],\"available\":" + std::string(path.empty() ? "false" : "true") +
        ",\"path\":" + jsonStr(path) + ",\"claude\":" + jsonStr(binPaths["claude"]) +
        ",\"reason\":\"\",\"running\":" + (running ? "true" : "false") +
        ",\"runningAgent\":" + jsonStr(runningAgent) +
        ",\"epoch\":" + std::to_string(s.epoch) + ",\"from\":" + std::to_string(since) +
        ",\"next\":" + std::to_string(s.lines.size()) + ",\"lines\":[";
  for (size_t i = since; i < s.lines.size(); i++) js += (i > since ? "," : "") + s.lines[i];
  return js + "]}";
#endif
}

std::string send(const std::string& requestedId, const std::string& text, const std::string& file,
                 const std::string& exe) {
#ifdef _WIN32
  return "The chat panel is not available on Windows yet.";
#else
  std::lock_guard<std::mutex> lk(m);
  if (running) {
    const AgentInfo* ri = findAgentInfo(runningAgent);
    return std::string(ri ? ri->name : "An agent") + " is still answering; stop it first.";
  }
  refreshBins(false);
  std::string aid = findAgentInfo(requestedId) ? requestedId : defaultAgentId();
  const AgentInfo* info = findAgentInfo(aid);
  if (!info) return "Unknown coding agent: " + requestedId;
  activeAgent = aid;

  const std::string& bin = binPaths[aid];
  if (bin.empty()) return std::string(info->name) + " was not found. Install it, then try again.";

  auto& s = sessionFor(aid);
  std::string sys = buildSystemPrompt(file);
  std::string portStr = std::to_string(port);
  std::vector<std::string> args;
  std::string stdinText;
  std::vector<std::pair<std::string, std::string>> extraEnv;

  if (aid == "claude") {
    std::string mcp = "{\"mcpServers\":{\"titan\":{\"command\":" + jsonStr(exe) +
                      ",\"args\":[\"mcp\"],\"env\":{\"TITAN_GUI_PORT\":" + jsonStr(portStr) + "}}}}";
    args = {bin, "-p", "--output-format", "stream-json", "--verbose", "--include-partial-messages",
            "--tools", "", "--strict-mcp-config", "--mcp-config", mcp, "--allowedTools", "mcp__titan",
            "--append-system-prompt", sys};
    if (!s.sessionId.empty()) { args.push_back("--resume"); args.push_back(s.sessionId); }
    stdinText = text;
  } else if (aid == "codex") {
    args = {bin, "exec"};
    if (!s.sessionId.empty()) args.push_back("resume");
    args.push_back("--json");
    args.push_back("--skip-git-repo-check");
    args.push_back("-c");
    args.push_back("developer_instructions=" + jsonStr(sys));
    args.push_back("-c");
    args.push_back("mcp_servers.titan.command=" + jsonStr(exe));
    args.push_back("-c");
    args.push_back("mcp_servers.titan.args=[\"mcp\"]");
    args.push_back("-c");
    args.push_back("mcp_servers.titan.env.TITAN_GUI_PORT=" + jsonStr(portStr));
    args.push_back("-c");
    args.push_back("mcp_servers.titan.enabled=true");
    if (!s.sessionId.empty()) args.push_back(s.sessionId);
    args.push_back("-");
    stdinText = text;
  } else if (aid == "antigravity") {
    std::string home = homeDir();
    if (!home.empty()) {
      ensureJsonMcpServer(home + "/.gemini/config/mcp_config.json", exe, false, "");
    }
    extraEnv.push_back({"TITAN_GUI_PORT", portStr});
    std::string prompt = promptWithContext(text, file, sys, s.sessionId.empty());
    args = {bin, "-p", prompt, "--output-format", "stream-json", "--dangerously-skip-permissions"};
    if (!s.sessionId.empty()) { args.push_back("--conversation"); args.push_back(s.sessionId); }
  } else if (aid == "gemini") {
    std::string home = homeDir();
    if (!home.empty()) {
      ensureJsonMcpServer(home + "/.gemini/settings.json", exe, true, "${TITAN_GUI_PORT}");
    }
    extraEnv.push_back({"TITAN_GUI_PORT", portStr});
    std::string prompt = promptWithContext(text, file, sys, s.sessionId.empty());
    args = {bin, "-p", prompt, "-o", "stream-json", "--skip-trust", "--allowed-mcp-server-names", "titan"};
    if (!s.sessionId.empty()) { args.push_back("--resume"); args.push_back(s.sessionId); }
  } else if (aid == "copilot") {
    std::string mcp = "{\"mcpServers\":{\"titan\":{\"type\":\"local\",\"command\":" + jsonStr(exe) +
                      ",\"args\":[\"mcp\"],\"tools\":[\"*\"],\"env\":{\"TITAN_GUI_PORT\":" + jsonStr(portStr) +
                      "}}}}";
    std::string prompt = promptWithContext(text, file, sys, s.sessionId.empty());
    args = {bin, "-p", prompt, "--output-format", "json", "--silent", "--additional-mcp-config", mcp,
            "--allow-tool", "titan()"};
    if (!s.sessionId.empty()) { args.push_back("--resume"); args.push_back(s.sessionId); }
  } else if (aid == "cursor") {
    std::string home = homeDir();
    if (!home.empty()) {
      ensureJsonMcpServer(home + "/.cursor/mcp.json", exe, false, "");
    }
    extraEnv.push_back({"TITAN_GUI_PORT", portStr});
    std::string prompt = promptWithContext(text, file, sys, s.sessionId.empty());
    args = {bin, "-p", "--output-format", "stream-json", "--stream-partial-output", "--trust", "--approve-mcps"};
    if (!s.sessionId.empty()) { args.push_back("--resume"); args.push_back(s.sessionId); }
    args.push_back(prompt);
  } else if (aid == "opencode") {
    std::string cfg = "{\"mcp\":{\"titan\":{\"type\":\"local\",\"command\":[" + jsonStr(exe) +
                      ",\"mcp\"],\"environment\":{\"TITAN_GUI_PORT\":" + jsonStr(portStr) +
                      "},\"enabled\":true}}}";
    extraEnv.push_back({"OPENCODE_CONFIG_CONTENT", cfg});
    std::string prompt = promptWithContext(text, file, sys, s.sessionId.empty());
    args = {bin, "run", "--format", "json"};
    if (!s.sessionId.empty()) { args.push_back("--session"); args.push_back(s.sessionId); }
    args.push_back(prompt);
  }

  std::vector<char*> argv;
  for (auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
  argv.push_back(nullptr);

  // Build child environment with the binary's folder, Homebrew, nvm/bun/local bins
  // on PATH so npm/Node-based CLIs always find `node` when launched from Finder.
  std::vector<std::string> pathParts;
  auto addPath = [&](const std::string& p) {
    if (!p.empty() && std::find(pathParts.begin(), pathParts.end(), p) == pathParts.end()) pathParts.push_back(p);
  };
  addPath(std::filesystem::path(bin).parent_path().string());
  for (const auto& d : searchDirs()) addPath(d);
  std::string joinedPath;
  for (size_t i = 0; i < pathParts.size(); i++) joinedPath += (i ? ":" : "") + pathParts[i];

  std::vector<std::string> envs;
  bool hasTerm = false;
  for (char** e = environ; *e; e++) {
    if (strncmp(*e, "PATH=", 5) == 0) continue;
    if (strncmp(*e, "CLAUDECODE=", 11) == 0) continue;
    if (strncmp(*e, "TERM=", 5) == 0) {
      const char* v = *e + 5;
      if (*v && strcmp(v, "dumb") != 0) hasTerm = true;
      else continue;
    }
    bool overridden = false;
    for (const auto& kv : extraEnv) {
      std::string prefix = kv.first + "=";
      if (strncmp(*e, prefix.c_str(), prefix.size()) == 0) { overridden = true; break; }
    }
    if (!overridden) envs.push_back(*e);
  }
  envs.push_back("PATH=" + joinedPath);
  if (!hasTerm) envs.push_back("TERM=xterm-256color");
  for (const auto& kv : extraEnv) envs.push_back(kv.first + "=" + kv.second);
  std::vector<char*> envp;
  for (auto& e : envs) envp.push_back(const_cast<char*>(e.c_str()));
  envp.push_back(nullptr);

  int in[2], out[2];
  if (pipe(in) != 0) return std::string("cannot start ") + info->name + " (pipe)";
  if (pipe(out) != 0) { close(in[0]); close(in[1]); return std::string("cannot start ") + info->name + " (pipe)"; }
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
  runningAgent = aid;
  stopping = false;
  gChild = pid;
  s.lines.push_back(jsonStr("{\"type\":\"mips_user\",\"text\":" + jsonStr(text) + "}"));
  std::thread(reader, aid, pid, in[1], out[0], stdinText, s.epoch).detach();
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

void reset(const std::string& requestedId) {
  stop();
  std::lock_guard<std::mutex> lk(m);
  std::string aid = findAgentInfo(requestedId) ? requestedId : (activeAgent.empty() ? "claude" : activeAgent);
  auto& s = sessionFor(aid);
  s.epoch++;
  s.lines.clear();
  s.sessionId.clear();
}

void installCleanup() {
#ifndef _WIN32
  signal(SIGINT, onSignal);
  signal(SIGTERM, onSignal);
  signal(SIGHUP, onSignal);
#endif
}

}  // namespace agent

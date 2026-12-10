// SPDX-License-Identifier: GPL-2.0-or-later
// Titan in the browser: the IDE's HTTP API as a function call. The page's fetch("/api/...")
// requests are forwarded to titan_api by web/engine.js, which runs this program (compiled to
// WebAssembly) in a Web Worker. Single caller: the worker's own thread.
#include <emscripten.h>

#include <filesystem>
#include <string>
#include <system_error>

#include "gui.h"

namespace {
std::string g_out, g_type;
}

extern "C" {

// Makes the workspace folder, the simulator's working folder (the page lists and opens files there).
EMSCRIPTEN_KEEPALIVE void titan_init() {
  std::error_code ec;
  std::filesystem::create_directories("/Titan", ec);
  std::filesystem::current_path("/Titan", ec);
}

// Calls the API. Returns the HTTP status; the body and content type are read with titan_out/titan_type.
EMSCRIPTEN_KEEPALIVE int titan_api(const char* method, const char* target, const char* body, int bodyLen) {
  return guiApiBrowser(method, target, std::string(body, static_cast<size_t>(bodyLen)), g_out, g_type);
}
EMSCRIPTEN_KEEPALIVE const char* titan_out() { return g_out.data(); }
EMSCRIPTEN_KEEPALIVE int titan_out_len() { return static_cast<int>(g_out.size()); }
EMSCRIPTEN_KEEPALIVE const char* titan_type() { return g_type.c_str(); }

}  // extern "C"

// SPDX-License-Identifier: GPL-2.0-or-later
// The browser build has no local coding agents to start (a web page cannot run programs),
// so the IDE's AI chat is empty there; the page hides it. See agent.h.
#include "agent.h"

namespace agent {

void setPort(int) {}

std::string poll(const std::string&, uint64_t, uint64_t, bool) {
  return "{\"agents\":[],\"agent\":\"\",\"available\":false,\"running\":false,\"runningAgent\":\"\","
         "\"epoch\":0,\"from\":0,\"next\":0,\"lines\":[]}";
}

std::string send(const std::string&, const std::string&, const std::string&, const std::string&) {
  return "AI chat is not available in the browser version of Titan.";
}

void stop() {}
void reset(const std::string&) {}
void installCleanup() {}

}  // namespace agent

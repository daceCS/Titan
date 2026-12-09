// SPDX-License-Identifier: GPL-2.0-or-later
// The IDE's AI chat panel: runs local coding agents (Claude Code, Codex,
// Gemini CLI, GitHub Copilot, Cursor, OpenCode) in the background, one process
// per message, with `titan mcp` connected to this IDE window. The page polls
// the streamed output.
#pragma once
#include <cstdint>
#include <string>

namespace agent {

// The IDE's port, for the `titan mcp` server that the coding agent starts.
void setPort(int port);

// JSON for the page: available coding agents, whether the selected agent was
// found, whether a reply is being written, and the output lines after `since`
// (each a JSON string holding one line of the agent's JSONL stream, or a line
// the IDE added). `agentId` may be empty to use the default/active agent.
// `epoch` changes when that agent's conversation is cleared; the page then
// reads from 0. Set `recheck` to force re-scanning for installed CLIs.
std::string poll(const std::string& agentId, uint64_t epoch, uint64_t since, bool recheck = false);

// Sends a message to `agentId` (empty = active/default): `file` is the file
// open in the editor (may be empty), `exe` this program's path (for `titan mcp`).
// Returns "" or an error message.
std::string send(const std::string& agentId, const std::string& text, const std::string& file,
                 const std::string& exe);

void stop();                              // stops the reply being written
void reset(const std::string& agentId);   // stops if running and starts a new conversation for `agentId`

// Stops a running reply when the IDE is closed (Ctrl+C or the app quitting).
void installCleanup();

}  // namespace agent

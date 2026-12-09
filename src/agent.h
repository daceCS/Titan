// The IDE's chat panel: runs Claude Code in the background, one process per
// message (`claude -p … --resume <session>`), with `titan mcp` as its only tools,
// pointed at this IDE window. The page polls the streamed output.
#pragma once
#include <cstdint>
#include <string>

namespace agent {

// The IDE's port, for the `titan mcp` server that Claude Code starts.
void setPort(int port);

// JSON for the page: whether Claude Code was found, whether a reply is being
// written, and the output lines after `since` (each a JSON string holding one
// line of Claude Code's stream-json output, or a line the IDE added). `epoch`
// changes when the conversation is cleared; the page then reads from 0.
std::string poll(uint64_t epoch, uint64_t since);

// Sends a message: `file` is the file open in the editor (may be empty), `exe`
// this program's path (for the MCP server). Returns "" or an error message.
std::string send(const std::string& text, const std::string& file, const std::string& exe);

void stop();   // stops the reply being written
void reset();  // stops it and starts a new conversation

// Stops a running reply when the IDE is closed (Ctrl+C or the app quitting).
void installCleanup();

}  // namespace agent

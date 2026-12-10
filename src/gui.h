// SPDX-License-Identifier: GPL-2.0-or-later
// `titan gui`: a MARS-style IDE served to the browser from 127.0.0.1.
#pragma once
#include <string>

int runGui(int port, const std::string& initialFile, bool openBrowser);

// For `titan mcp`: the port of a running IDE (0 if none was recorded), and the
// IDE's HTTP API called either in this process (own simulator) or over HTTP on
// a running IDE. Both return the HTTP status (0: could not connect).
int guiDiscoveredPort();
int guiApiLocal(const std::string& method, const std::string& target, const std::string& body, std::string& out);
int guiApiRemote(int port, const std::string& method, const std::string& target, const std::string& body,
                 std::string& out);

// The browser build: the IDE's HTTP API called in this process, returning the status, the body
// and its content type (see src/web.cpp).
int guiApiBrowser(const std::string& method, const std::string& target, const std::string& body, std::string& out,
                  std::string& type);

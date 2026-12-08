// `mips gui`: a MARS-style IDE served to the browser from 127.0.0.1.
#pragma once
#include <string>

int runGui(int port, const std::string& initialFile, bool openBrowser);

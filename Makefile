CXX ?= clang++
# -ffp-contract=off keeps every MIPS FP instruction a separately rounded IEEE op.
CXXFLAGS ?= -std=c++17 -O3 -Wall -Wextra -Wno-unused-parameter -ffp-contract=off

LDFLAGS ?=
# Windows (MSYS2 / MinGW-w64): one self-contained mips.exe.
ifeq ($(OS),Windows_NT)
  LDFLAGS += -static -lws2_32
endif

SRCS := src/main.cpp src/cpu.cpp src/syscalls.cpp src/assembler.cpp src/disasm.cpp src/gui.cpp src/tools.cpp src/mcp.cpp src/agent.cpp
OBJS := $(SRCS:src/%.cpp=build/%.o)
APP  := build/MIPS.app

all: build/mips

build/mips: $(OBJS)
	$(CXX) $(CXXFLAGS) -o $@ $(OBJS) $(LDFLAGS)

build/%.o: src/%.cpp src/*.h build/gui_html.h build/hello_asm.h | build
	$(CXX) $(CXXFLAGS) -Ibuild -c -o $@ $<

# The GUI page is embedded in the binary, and so is the example program
# (the Windows build writes it into a new workspace).
build/gui_html.h: src/gui/index.html | build
	cd src/gui && xxd -i index.html > ../../build/gui_html.h
build/hello_asm.h: examples/hello.asm | build
	cd examples && xxd -i hello.asm > ../build/hello_asm.h

# Native macOS app: a window around the GUI, with the simulator inside.
app: $(APP)

$(APP): build/mips app/MIPSApp.swift app/Info.plist app/make_icon.swift examples/*.asm
	rm -rf $(APP)
	mkdir -p $(APP)/Contents/MacOS $(APP)/Contents/Resources/examples
	swiftc -O -o $(APP)/Contents/MacOS/MIPS app/MIPSApp.swift -framework Cocoa -framework WebKit
	cp build/mips $(APP)/Contents/MacOS/mips-engine
	cp app/Info.plist $(APP)/Contents/Info.plist
	cp examples/*.asm $(APP)/Contents/Resources/examples/
	swift app/make_icon.swift build/AppIcon.iconset
	iconutil -c icns -o $(APP)/Contents/Resources/AppIcon.icns build/AppIcon.iconset
	codesign --force --deep --sign - $(APP)

# Release build for download: a universal (Apple Silicon + Intel) app, zipped.
DIST := build/dist
dist:
	rm -rf $(DIST) && mkdir -p $(DIST)/arm64 $(DIST)/x86_64
	cd src/gui && xxd -i index.html > ../../$(DIST)/gui_html.h
	cd examples && xxd -i hello.asm > ../$(DIST)/hello_asm.h
	for a in arm64 x86_64; do \
	  $(CXX) $(CXXFLAGS) -arch $$a -mmacosx-version-min=13.3 -I$(DIST) -o $(DIST)/$$a/mips-cli $(SRCS) && \
	  swiftc -O -target $$a-apple-macos13.3 -o $(DIST)/$$a/app-shell app/MIPSApp.swift -framework Cocoa -framework WebKit || exit 1; \
	done
	mkdir -p $(DIST)/MIPS.app/Contents/MacOS $(DIST)/MIPS.app/Contents/Resources/examples
	lipo -create -output $(DIST)/MIPS.app/Contents/MacOS/MIPS $(DIST)/arm64/app-shell $(DIST)/x86_64/app-shell
	lipo -create -output $(DIST)/MIPS.app/Contents/MacOS/mips-engine $(DIST)/arm64/mips-cli $(DIST)/x86_64/mips-cli
	cp app/Info.plist $(DIST)/MIPS.app/Contents/Info.plist
	cp examples/*.asm $(DIST)/MIPS.app/Contents/Resources/examples/
	swift app/make_icon.swift $(DIST)/AppIcon.iconset
	iconutil -c icns -o $(DIST)/MIPS.app/Contents/Resources/AppIcon.icns $(DIST)/AppIcon.iconset
	codesign --force --deep --sign - $(DIST)/MIPS.app
	cd $(DIST) && ditto -c -k --keepParent MIPS.app MIPS-macOS.zip
	lipo -create -output $(DIST)/mips $(DIST)/arm64/mips-cli $(DIST)/x86_64/mips-cli
	@echo "Release files: $(DIST)/MIPS-macOS.zip and $(DIST)/mips (universal command-line tool)"

install: $(APP)
	rm -rf /Applications/MIPS.app
	cp -R $(APP) /Applications/

gui: build/mips
	./build/mips gui

build:
	mkdir -p build

# Backstepping and tool tracer vs. plain execution.
build/trace_test: tests/trace_test.cpp $(filter-out build/main.o build/gui.o build/mcp.o,$(OBJS))
	$(CXX) $(CXXFLAGS) -Isrc -o $@ tests/trace_test.cpp $(filter-out build/main.o build/gui.o build/mcp.o,$(OBJS)) $(LDFLAGS)

test: build/mips build/trace_test
	./tests/run_tests.sh
	./tests/fuse/check.sh
	./tests/trace_check.sh

clean:
	rm -rf build

.PHONY: all app dist install test clean gui

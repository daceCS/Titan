CXX ?= clang++
# -ffp-contract=off keeps every MIPS FP instruction a separately rounded IEEE op.
CXXFLAGS ?= -std=c++17 -O3 -Wall -Wextra -Wno-unused-parameter -ffp-contract=off

LDFLAGS ?=
# Windows (MSYS2 / MinGW-w64): one self-contained titan.exe.
ifeq ($(OS),Windows_NT)
  LDFLAGS += -static -lws2_32
endif

SRCS := src/main.cpp src/cpu.cpp src/syscalls.cpp src/assembler.cpp src/disasm.cpp src/gui.cpp src/tools.cpp src/pipeline.cpp src/mcp.cpp src/agent.cpp src/target.cpp src/target_mips.cpp src/lineasm.cpp src/rv32asm.cpp src/uc_target.cpp

# ARM, x86 and RISC-V targets need Unicorn, Keystone and Capstone (brew install unicorn keystone capstone).
# Found automatically; without them Titan builds with the MIPS target only. Make with NO_UNICORN=1 to skip them.
UC_PREFIXES := $(shell brew --prefix 2>/dev/null) /usr/local /usr /mingw64 /opt/homebrew
UC_PREFIX := $(firstword $(foreach p,$(UC_PREFIXES),$(if $(and $(wildcard $(p)/include/unicorn/unicorn.h),$(wildcard $(p)/include/keystone/keystone.h),$(wildcard $(p)/include/capstone/capstone.h)),$(p))))
ifneq ($(NO_UNICORN),1)
ifneq ($(UC_PREFIX),)
  UCFLAGS := -DTITAN_UNICORN -I$(UC_PREFIX)/include
  # Static archives when present, so the binary (and Titan.app) runs without these libraries installed.
  ifneq ($(and $(wildcard $(UC_PREFIX)/lib/libunicorn.a),$(wildcard $(UC_PREFIX)/lib/libkeystone.a),$(wildcard $(UC_PREFIX)/lib/libcapstone.a)),)
    UCLIBS := $(UC_PREFIX)/lib/libunicorn.a $(UC_PREFIX)/lib/libkeystone.a $(UC_PREFIX)/lib/libcapstone.a -lpthread
  else
    UCLIBS := -L$(UC_PREFIX)/lib -lunicorn -lkeystone -lcapstone
  endif
endif
endif
OBJS := $(SRCS:src/%.cpp=build/%.o)
APP  := build/Titan.app

all: build/titan

build/titan: $(OBJS)
	$(CXX) $(CXXFLAGS) -o $@ $(OBJS) $(LDFLAGS) $(UCLIBS)

build/%.o: src/%.cpp src/*.h build/gui_html.h build/hello_asm.h | build
	$(CXX) $(CXXFLAGS) $(UCFLAGS) -Ibuild -c -o $@ $<

# The GUI page is embedded in the binary, and so is the example program
# (the Windows build writes it into a new workspace).
build/gui_html.h: src/gui/index.html | build
	cd src/gui && xxd -i index.html > ../../build/gui_html.h
build/hello_asm.h: examples/hello.asm | build
	cd examples && xxd -i hello.asm > ../build/hello_asm.h

# Native macOS app: a window around the GUI, with the simulator inside.
app: $(APP)

$(APP): build/titan app/TitanApp.swift app/Info.plist app/make_titan.swift examples/*.asm
	rm -rf $(APP)
	mkdir -p $(APP)/Contents/MacOS $(APP)/Contents/Resources/examples
	swiftc -O -o $(APP)/Contents/MacOS/Titan app/TitanApp.swift -framework Cocoa -framework WebKit
	cp build/titan $(APP)/Contents/MacOS/titan-engine
	cp app/Info.plist $(APP)/Contents/Info.plist
	cp examples/*.asm $(APP)/Contents/Resources/examples/
	swift app/make_titan.swift build/AppIcon.iconset
	iconutil -c icns -o $(APP)/Contents/Resources/AppIcon.icns build/AppIcon.iconset
	codesign --force --deep --sign - $(APP)

# Release build for download: a universal (Apple Silicon + Intel) app, zipped.
DIST := build/dist
dist:
	rm -rf $(DIST) && mkdir -p $(DIST)/arm64 $(DIST)/x86_64
	cd src/gui && xxd -i index.html > ../../$(DIST)/gui_html.h
	cd examples && xxd -i hello.asm > ../$(DIST)/hello_asm.h
	for a in arm64 x86_64; do \
	  $(CXX) $(CXXFLAGS) -arch $$a -mmacosx-version-min=13.3 -I$(DIST) -o $(DIST)/$$a/titan-cli $(SRCS) && \
	  swiftc -O -target $$a-apple-macos13.3 -o $(DIST)/$$a/app-shell app/TitanApp.swift -framework Cocoa -framework WebKit || exit 1; \
	done
	mkdir -p $(DIST)/Titan.app/Contents/MacOS $(DIST)/Titan.app/Contents/Resources/examples
	lipo -create -output $(DIST)/Titan.app/Contents/MacOS/Titan $(DIST)/arm64/app-shell $(DIST)/x86_64/app-shell
	lipo -create -output $(DIST)/Titan.app/Contents/MacOS/titan-engine $(DIST)/arm64/titan-cli $(DIST)/x86_64/titan-cli
	cp app/Info.plist $(DIST)/Titan.app/Contents/Info.plist
	cp examples/*.asm $(DIST)/Titan.app/Contents/Resources/examples/
	swift app/make_titan.swift $(DIST)/AppIcon.iconset
	iconutil -c icns -o $(DIST)/Titan.app/Contents/Resources/AppIcon.icns $(DIST)/AppIcon.iconset
	codesign --force --deep --sign - $(DIST)/Titan.app
	cd $(DIST) && ditto -c -k --keepParent Titan.app Titan-macOS.zip
	lipo -create -output $(DIST)/titan $(DIST)/arm64/titan-cli $(DIST)/x86_64/titan-cli
	@echo "Release files: $(DIST)/Titan-macOS.zip and $(DIST)/titan (universal command-line tool)"

install: $(APP)
	rm -rf /Applications/Titan.app
	cp -R $(APP) /Applications/

gui: build/titan
	./build/titan gui

build:
	mkdir -p build

# Backstepping and tool tracer vs. plain execution.
build/trace_test: tests/trace_test.cpp $(filter-out build/main.o build/gui.o build/mcp.o,$(OBJS))
	$(CXX) $(CXXFLAGS) $(UCFLAGS) -Isrc -o $@ tests/trace_test.cpp $(filter-out build/main.o build/gui.o build/mcp.o,$(OBJS)) $(LDFLAGS) $(UCLIBS)

# Simulated memory: many instances, first touches of every kind (see src/memory.h).
build/mem_test: tests/mem_test.cpp src/memory.h | build
	$(CXX) $(CXXFLAGS) -Isrc -o $@ tests/mem_test.cpp $(LDFLAGS)

# The Target interface and the non-MIPS targets.
build/pipe_test: tests/pipe_test.cpp $(filter-out build/main.o build/gui.o build/mcp.o,$(OBJS))
	$(CXX) $(CXXFLAGS) $(UCFLAGS) -Isrc -o $@ tests/pipe_test.cpp $(filter-out build/main.o build/gui.o build/mcp.o,$(OBJS)) $(LDFLAGS) $(UCLIBS)

build/target_test: tests/target_test.cpp $(filter-out build/main.o build/gui.o build/mcp.o,$(OBJS))
	$(CXX) $(CXXFLAGS) $(UCFLAGS) -Isrc -o $@ tests/target_test.cpp $(filter-out build/main.o build/gui.o build/mcp.o,$(OBJS)) $(LDFLAGS) $(UCLIBS)

test: build/titan build/trace_test build/pipe_test build/mem_test $(if $(UCFLAGS),build/target_test)
	./build/mem_test
	./tests/run_tests.sh
	./tests/fuse/check.sh
	./tests/trace_check.sh
	./build/pipe_test
	$(if $(UCFLAGS),./build/target_test)

clean:
	rm -rf build

.PHONY: all app dist install test clean gui


# ---- Browser build (WebAssembly): needs Emscripten (brew install emscripten). `make web` fills
# build/web; `make web-serve` opens it on http://localhost:8080 (see web/serve.py). Only the MIPS
# target is built in: Unicorn and Keystone are not part of this build, and a web page cannot run
# the coding agents.
WEB      := build/web
WEBCXX   ?= em++
WEBFLAGS := -std=c++17 -O3 -ffp-contract=off -pthread -fwasm-exceptions -Wall -Wextra -Wno-unused-parameter
WEBSRCS  := cpu syscalls assembler disasm gui tools pipeline target target_mips lineasm rv32asm uc_target agent_web web
WEBOBJS  := $(WEBSRCS:%=$(WEB)/obj/%.o)
# Threads: one for the running program and up to seven for the native kernels (see CPU::execMatVec).
WEBLINK  := -sMODULARIZE=1 -sEXPORT_NAME=TitanModule -sENVIRONMENT=web,worker,node -sALLOW_MEMORY_GROWTH=1 \
  -sMAXIMUM_MEMORY=4GB -sINITIAL_MEMORY=64MB -sSTACK_SIZE=2MB -sDEFAULT_PTHREAD_STACK_SIZE=2MB -sPTHREAD_POOL_SIZE=8 \
  -sFORCE_FILESYSTEM=1 -sEXPORTED_FUNCTIONS=_titan_init,_titan_api,_titan_out,_titan_out_len,_titan_type,_malloc,_free \
  -sEXPORTED_RUNTIME_METHODS=FS,HEAPU8,UTF8ToString,stringToNewUTF8

web: $(WEB)/titan.js $(WEB)/index.html $(WEB)/engine.js $(WEB)/shim.js $(WEB)/sw.js $(WEB)/examples/index.json $(WEB)/icon.png

$(WEB)/obj/%.o: src/%.cpp src/*.h build/gui_html.h build/hello_asm.h
	@mkdir -p $(WEB)/obj
	$(WEBCXX) $(WEBFLAGS) -Ibuild -c -o $@ $<

$(WEB)/titan.js: $(WEBOBJS)
	$(WEBCXX) $(WEBFLAGS) -o $@ $(WEBOBJS) $(WEBLINK)

# The IDE page is the same file the app embeds, with the browser shims loaded first.
$(WEB)/index.html: src/gui/index.html Makefile
	@mkdir -p $(WEB)
	sed 's|<title>Titan</title>|<title>Titan Lite</title>\n<link rel="icon" href="icon.png">\n<script src="sw.js"></script>\n<script src="shim.js"></script>|' $< > $@

$(WEB)/icon.png: docs/icon.png
	@mkdir -p $(WEB)
	cp $< $@

# The service worker carries a hash of the other files, so that a new build replaces the cached one.
$(WEB)/sw.js: web/sw.js $(WEB)/titan.js $(WEB)/index.html $(WEB)/engine.js $(WEB)/shim.js $(WEB)/examples/index.json $(WEB)/icon.png
	sed "s/__BUILD__/$$(cat $(WEB)/titan.js $(WEB)/titan.wasm $(WEB)/index.html $(WEB)/engine.js $(WEB)/shim.js $(WEB)/examples/*.asm | cksum | cut -d' ' -f1)/" $< > $@

$(WEB)/engine.js $(WEB)/shim.js: $(WEB)/%.js: web/%.js
	@mkdir -p $(WEB)
	cp $< $@

$(WEB)/examples/index.json: examples/*.asm
	@mkdir -p $(WEB)/examples
	cp examples/*.asm $(WEB)/examples/
	cd examples && ls *.asm | awk 'BEGIN{printf "["} {printf "%s\"%s\"", (NR>1?",":""), $$0} END{print "]"}' > ../$@

web-serve: web
	python3 web/serve.py

# Drives the WebAssembly build under Node the way the page does (needs `make web` and Node 18+).
web-test: web
	node tests/web_test.js

# The website serves docs/ from the repository, so the browser build is committed at docs/app (the site
# links to it as /app/). Run this after changing anything the web build uses, then commit docs/app.
pages-app: web
	rm -rf docs/app && mkdir -p docs/app
	cp -R $(WEB)/. docs/app/ && rm -rf docs/app/obj

.PHONY: web web-serve web-test pages-app

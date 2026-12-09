# Titan

<p align="center"><img src="docs/titan.png" alt="Titan, the moon of Saturn" width="320"></p>

Titan is the fastest MARS-compatible MIPS assembler and runtime simulator, written in C++, with a
MARS-style IDE. It is a standalone macOS app, a Windows program, and a
command-line tool. It is named after Titan, the largest moon of Saturn.

**Website:** https://dacecs.github.io/Titan/ ·
**Download:** [Titan-macOS.zip](https://github.com/daceCS/Titan/releases/latest/download/Titan-macOS.zip)
(macOS 13.3+, Apple Silicon and Intel) ·
[titan-windows.zip](https://github.com/daceCS/Titan/releases/latest/download/titan-windows.zip)
(Windows 10 and 11, 64-bit)

![The Titan IDE with the Claude Code chat open beside the editor, registers and program output](docs/screenshot.png)

## The app

```bash
make app        # builds build/Titan.app
make install    # copies it to /Applications
```

Open **Titan.app**. It opens one window with the IDE: an editor, the Execute view,
registers, memory, and Run I/O. Your programs live in `~/Documents/Titan`. The folder
is created the first time the app opens, with `hello.asm` as an example (if you already have a
`~/Documents/MIPS` folder from before the app was renamed, Titan keeps using that one), and
**File → Show Workspace in Finder** opens it. The IDE can open and save any `.asm`/`.s`
file in that folder, including files in subfolders.

The app has nothing to install and needs no network. The simulator runs inside the
bundle and serves the IDE only to the app's own window on 127.0.0.1. It stops when you
quit the app.

## Windows

Unzip `titan-windows.zip` and double-click `titan.exe`. The IDE opens in your web
browser, with `Documents\Titan` as the workspace (it starts with `hello.asm`). Keep
the console window open while you work; close it to quit. Windows warns once
that the program is unsigned: click **More info**, then **Run anyway**.
`titan.exe` is also the command-line tool (`titan nc program.asm`, `titan h`).

To build it yourself, use an [MSYS2](https://www.msys2.org/) UCRT64 shell:

```bash
pacman -S make vim mingw-w64-ucrt-x86_64-gcc
make && make test        # build/titan.exe
```

GitHub Actions builds and tests it on every push
([.github/workflows/build.yml](.github/workflows/build.yml)) and attaches
`titan-windows.zip` to each release.

## Build the command-line tool

Requires a C++17 compiler and `make`. Building the app also needs Swift (Xcode
Command Line Tools).

```bash
make            # builds build/titan
make test       # regression tests + fused/unfused equivalence check
```

## Using it like MARS

The command line follows `java -jar Mars.jar`. Options use the MARS spelling, and a
leading `-` is also accepted.

```bash
./build/titan nc sm program.asm                 # run, start at "main"
./build/titan nc program.asm pa arg1 arg2       # program args in $a0/$a1
./build/titan nc ic stats program.asm           # instruction count + MIPS rate
./build/titan nc a dump .text HexText out.txt program.asm
./build/titan nc program.asm '$t0' '$v0' dec    # print registers at exit ($hi $lo $pc too)
./build/titan h                                 # all options
```

Supported:

* **Instructions**: the MARS MIPS32 set, including the integer ALU, mult/div, the
  `madd`/`msub` family, `clz`/`clo`, all branches and jumps, traps,
  `lwl`/`lwr`/`swl`/`swr`, `ll`/`sc`, CP0 (`mfc0`, `mtc0`, `eret`), and the CP1 FPU in
  single and double precision (arithmetic, conversions, rounding, `c.eq/lt/le`, `bc1t`/`bc1f`,
  `movf/movt/movn/movz`, `mfc1/mtc1`).
* **Pseudo-instructions**: `li`, `la`, `move`, `neg`, `not`, `abs`, `mul`/`div`/`rem`
  (3-operand and immediate forms), `mulo`, `rol`/`ror`, `seq`/`sne`/`sge`/`sgt`/`sle` (and
  unsigned forms), `b`, `beqz`, `bnez`, `blt`/`ble`/`bgt`/`bge` (and unsigned forms, with
  register or immediate operands), immediate forms of every ALU op, 32-bit immediates,
  `l.s`/`s.s`/`l.d`/`s.d`, `ulw`/`usw`, `mfc1.d`/`mtc1.d`, and every MARS addressing mode
  (`label`, `label+4`, `label($t0)`, `100000($t0)`, …). Expansions follow MARS's
  sequences and use `$at`.
* **Directives**: `.text .data .ktext .kdata` (with optional addresses), `.word .half
  .byte .float .double` (including `value : count`), `.ascii .asciiz .space .align`,
  `.globl .extern .eqv .include`, and `.macro`/`.end_macro` with `%params` and
  macro-local labels. Multiple source files with per-file label scope are supported.
* **Runtime**: MARS memory layout and register initialisation, little-endian memory,
  exceptions (overflow, address errors, traps, `break`) dispatched to a `.ktext` handler at
  `0x80000180` when one exists, otherwise a MARS-style error message. Also optional delayed
  branching (`db`) and self-modifying code (`smc`).
* **Syscalls**: 1–17 (console, `sbrk`, files, exit), 30–36 (time, sleep, MIDI accepted
  silently, hex/binary/unsigned printing), 40–44 (`java.util.Random`-exact random numbers)
  and 50–59 (dialogs, which fall back to the console). Floats and doubles print exactly as
  Java does (`1.0E-4`, `0.30000000000000004`, …).
* **MMIO**: keyboard/display registers at `0xffff0000`–`0xffff000c` work on the console.

The command line has no GUI; `titan gui` (below) provides the IDE, backstepping and tools.

## GUI

```bash
./build/titan gui                       # opens http://127.0.0.1:8765 (or the next free port)
./build/titan gui 9000 prog.asm --no-open
```

`titan gui` starts a small web server on 127.0.0.1 only and serves a MARS-style IDE:

- **Edit** tab: syntax-highlighted editor for any `.asm`/`.s` file in this folder, with
  New/Save (Ctrl/Cmd+S). Assembly errors are listed under Messages and marked in the gutter.
- **Execute** tab: the text segment (address, machine code, basic instruction, source line).
  Click the Bkpt column to set a breakpoint; double-click a row to jump to its source line.
  Below it is a data-segment viewer (hex, decimal, ASCII or float) with shortcuts for
  `.data`, the heap, `$gp`, `$sp`, `.kdata` and `.text`, or type any address, register or label.
- **Registers**, **Coproc 1** (float and double views) and **Coproc 0**; values that changed
  in the last step are highlighted.
- **Run I/O**: program output, plus an input line for read syscalls.
- **AI Chat** in the side bar: see [Coding agents](#coding-agents-ai-chat-and-mcp).
- Toolbar: Assemble (F3), Run (F5), Step (F7), Backstep (F8), Pause (F9), Reset (F12), run
  speed (max or 2 to 1000 instructions per second), program arguments, and the `sm`/`db` options.
- **Backstep** undoes the last 2,000 instructions one at a time: registers, FPU, HI/LO, memory
  stores and the buffers filled by read syscalls. Recording runs the program at roughly 80
  million instructions/s, so a Run records only its first 100 million instructions and then
  continues at full speed without history; untick *backstep* for full speed from the start.
- **Tools** menu, as in MARS: Bitmap Display (up to 4096 x 4096 pixels, where MARS stops at 1024; the
  window grows to fit, and `examples/hires.asm` draws a 2048 x 1024 picture), Keyboard and Display MMIO Simulator,
  Instruction Counter, Instruction Statistics, Data Cache Simulator, Memory Reference
  Visualization, BHT Simulator, Floating Point Representation and Digital Lab Sim. Each opens
  as a movable window and follows the program while it runs. `examples/` has a demo for
  several of them (`bitmap.asm`, `echo.asm`, `cache.asm`, `keypad.asm`).

The page is embedded in the binary, so there is nothing else to install. **File ▸ Open
Folder…** (or Open File…) switches to another folder; files are read and saved only inside
the open folder. The server answers only its own page: requests from other websites are refused.

## Coding agents (Claude Code, Codex, MCP)

### Claude Code chat in the IDE

Click the speech-bubble icon in the activity bar (in the app also **View ▸ Claude Code Chat**, ⌃⌘I) to
open a Claude Code chat in the side bar. Ask it to write, run or debug programs: it works in this
window, so the files it writes open in the editor, and you watch it assemble, run and step the program
in the Execute view, the registers and Run I/O. Each step it took is listed in the chat; click one to
see what the simulator returned. **Stop** ends the current reply, and **+** starts a new chat.

The chat needs [Claude Code](https://claude.com/claude-code) installed and signed in on this computer
(`curl -fsSL https://claude.ai/install.sh | bash`, then run `claude` once). The IDE runs it in the
background, one `claude -p` process per message (resumed for the next one), in the open folder, with only
the `titan` tools below: it cannot run shell commands or touch files outside the simulator's workspace.
Unsaved edits to the open file are saved before each message so Claude sees them. It looks for `claude`
on the PATH, in `~/.local/bin` and the other usual places (set `TITAN_CLAUDE` to point elsewhere). The chat
is not available in the Windows build yet.

### Other agents and apps (MCP)

`titan mcp` is a [Model Context Protocol](https://modelcontextprotocol.io) server on stdin/stdout,
so coding agents can write, assemble, run and debug MIPS programs with the simulator. Register it
once (in the app: **File ▸ Connect Coding Agents…** or **Help** in the Mac menu bar shows
these commands and config snippets with the right path and Copy buttons):

```bash
# Claude Code
claude mcp add --scope user titan -- /Applications/Titan.app/Contents/MacOS/titan-engine mcp
# Codex
codex mcp add titan -- /Applications/Titan.app/Contents/MacOS/titan-engine mcp
# Antigravity CLI (Google)
agy mcp add titan /Applications/Titan.app/Contents/MacOS/titan-engine mcp
# Gemini CLI
gemini mcp add -s user --trust titan /Applications/Titan.app/Contents/MacOS/titan-engine mcp
```

or in `~/.codex/config.toml`:

```toml
[mcp_servers.titan]
command = "/Applications/Titan.app/Contents/MacOS/titan-engine"
args = ["mcp"]
```

With the command-line build use the path of `build/titan` (on Windows, `titan.exe`) instead.

**If the IDE is open** (the app or `titan gui`), the agent works in that window: you see the files
it writes, its breakpoints, the line it stopped on and the registers it changed, and the status bar
says what it did last. The IDE records its port in `~/.titan/gui.json` for this. **Otherwise** the
server runs a simulator of its own in the agent's working folder.

Tools: `get_workspace`, `read_file`, `write_file`, `open_folder`, `assemble`, `run` (with input and
a time limit, so an endless loop is paused instead of hanging the agent), `step` (reports the
registers that changed), `send_input`, `pause`, `reset`, `backstep`, `get_state` (registers and
console output), `read_memory` (at an address, label or register) and `set_breakpoints` (by source
line).

## Layout

```
src/memory.h        flat 4 GiB address space (lazily committed) + per-page decode cache
src/cpu.{h,cpp}     decoder and interpreter (pre-decoded, invalidated on stores,
                    fused lw/lb/madd steps, and native versions of common loops: integer
                    and float vector loops, whole matrix-vector products on several
                    threads, an exp routine; `nofuse` turns them all off)
src/syscalls.*      MARS syscall services, java.util.Random, MMIO console
src/assembler.*     two-pass assembler: lexer, directives, macros, pseudo-ops
src/main.cpp        MARS-style command line
src/disasm.*        disassembler for the Execute view
src/gui.*           `titan gui`: local HTTP server and simulator session
src/tools.*         backstep history and the tool engines (cache, BHT, statistics, memory map)
src/mcp.*           `titan mcp`: the MCP server for coding agents
src/agent.*         the IDE's AI chat: runs local coding agents and streams their output to the page
src/gui/index.html  the IDE page (embedded at build time)
app/                macOS app: window wrapper (Swift), Info.plist, icon generator
examples/           sample programs copied into ~/Documents/Titan
tests/              regression programs with expected output (make test)
```

MARS was written by Pete Sanderson and Kenneth Vollmar (MIT license). This is a clean
reimplementation of its behaviour and does not contain MARS code.

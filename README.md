# Titan

<p align="center"><img src="docs/titan.png" alt="Titan, the moon of Saturn" width="320"></p>

Titan is the fastest MARS-compatible MIPS assembler and runtime simulator, written in C++, with a
MARS-style IDE. It is a standalone macOS app, a Windows program, and a
command-line tool. It is named after Titan, the largest moon of Saturn.

**Website:** https://dacecs.github.io/Titan/ · **User guide:** https://dacecs.github.io/Titan/guide.html ·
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

## In the browser (Titan Lite)

The MIPS simulator and the same IDE also run in a web page, with nothing to install: the simulator is
compiled to WebAssembly and runs in a Web Worker, and the page's `/api/...` calls go to it instead of to a
local server. It needs [Emscripten](https://emscripten.org) (`brew install emscripten`) to build:

```bash
make web          # build/web: index.html, titan.js, titan.wasm (about 1 MB)
make web-serve    # http://localhost:8080
make web-test     # drives the WebAssembly build under Node
```

Copy `build/web` (without `obj/`) to any static host. The website at `docs/` serves it at `/app/`: `make pages-app`
rebuilds it into `docs/app`, which is committed. The simulator runs on several threads, which browsers
allow only on pages with the `Cross-Origin-Opener-Policy` and `Cross-Origin-Embedder-Policy` headers;
`web/sw.js` adds them where the host cannot (GitHub Pages), and the page reloads once on the first
visit. It also caches the page's files, so after one visit Titan opens offline. `web/serve.py` sends them itself.

What is different from the app:

- **MIPS only.** Unicorn and Keystone are not part of this build, so there are no ARM, x86 or RISC-V
  targets.
- **Marked Lite, with what cannot work left out.** The page shows a Lite badge by the name and drops the AI chat and
  MCP setup (a web page cannot start the coding agents), the Target menu and Boards, and Open File / Open Folder.
  `window.TITAN_LITE`, set by `web/shim.js`, switches this on in `src/gui/index.html`.
- **The workspace is in the browser.** Programs live in a `/Titan` folder in the simulator's memory, copied
  to IndexedDB after every save, so they stay until the site's data is cleared. The sample programs are added
  once. Use Save and your own backups for anything that matters; there is no folder on disk.
- **Folders and uploads.** The Explorer can make folders (empty ones too) and take `.asm`/`.s` files or whole folders by
  upload or drag and drop (`/api/folders`, `/api/mkdir`, and the Upload and New Folder buttons that `LITE` turns on).
- **Speed.** About 1.5 to 2 times slower than the native build (the `bench/` programs run at 470 to 700
  million instructions per second under Node, against 750 to 1180 natively).
- **Memory.** The 4 GiB address space is a table of 1 MiB chunks, made when first written, instead of one
  reserved mapping (`TITAN_CHUNKED_MEM`, in `src/memory.h`; `-DTITAN_CHUNKED_MEM=1` tests it natively).
  A program can use as much memory as the browser gives the page.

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
- **Pipeline Simulator** (Tools menu, a Titan addition): the textbook five-stage pipeline
  (IF, ID, EX, MEM, WB) as a cycle-by-cycle diagram of the instructions the program really
  runs. It shows stalls (and which are load-use stalls), the operands forwarded from EX/MEM or
  MEM/WB, and the instructions fetched after a taken branch and flushed, with totals for
  cycles, CPI, stalls and flushes. Forwarding can be switched off, branches can be decided in
  ID (one bubble) or EX (two), and Settings ▸ Delayed branching gives branches a delay slot.
  Click a cycle to see what is in each stage. It is a teaching model: every stage takes one
  cycle and branches are predicted not taken. Backstepping takes instructions back off the
  diagram. `examples/pipeline.asm` has a load-use stall and a taken branch in every loop.
- **Camera** (Tools menu, a Titan addition): streams webcam frames (or a still image) into
  memory so programs can do image recognition. Frames are square (16 x 16 up to 512 x 512),
  one 0x00RRGGBB word per pixel, row by row. Reading `0xffff0030` copies the newest frame to
  the frame address and returns bit 0 = 1 (bit 1 = 1 while the camera streams); the width is
  at `0xffff0034`, the height at `0xffff0038`, and the frame address at `0xffff003c` (default
  `0x10010000`, the Bitmap Display base, so the Bitmap Display shows the live picture).
  `examples/camera.asm` is a teachable recognizer: name up to four things, teach each by
  typing its number in Run I/O, and it names what the camera sees (nearest neighbour on an
  8 x 8 colour grid). The macOS app asks for camera permission the first time. Frame copies
  are not recorded for Backstep.

The page is embedded in the binary, so there is nothing else to install. **File ▸ Open
Folder…** (or Open File…) switches to another folder; files are read and saved only inside
the open folder. The server answers only its own page: requests from other websites are refused.

## Coding agents (AI Chat and MCP)

### AI Chat in the IDE

Click the speech-bubble icon in the activity bar (in the app also **View ▸ AI Chat**, ⌃⌘I) to
open the AI Chat panel in the side bar and choose a local coding agent:

- **Claude Code** (`claude` — Claude account; override path with `TITAN_CLAUDE`)
- **Codex** (`codex` — ChatGPT / OpenAI account; override path with `TITAN_CODEX`)
- **Antigravity (Google)** (`agy` — Google account; override path with `TITAN_ANTIGRAVITY`)
- **Gemini CLI** (`gemini` — Gemini API key or Enterprise account; override path with `TITAN_GEMINI`)
- **GitHub Copilot** (`copilot` — GitHub Copilot account; override path with `TITAN_COPILOT`)
- **Cursor** (`cursor-agent` / `agent` — Cursor account; override path with `TITAN_CURSOR`)
- **OpenCode** (`opencode` — ChatGPT, Claude, Copilot, Gemini, and more; override path with `TITAN_OPENCODE`)

Ask the selected agent to write, run or debug programs: it works in this window via `titan mcp`, so the
files it writes open in the editor, and you watch it assemble, run and step the program in the Execute view,
the registers and Run I/O. Each step it took is listed in the chat; click one to see what the simulator
returned. **Stop** ends the current reply, and **+** starts a new chat.

Each agent uses your own local CLI installation and account sign-in (if an agent isn't installed yet, the
chat panel shows the install and sign-in command with Copy buttons). Unsaved edits to the open file are
saved before each message so the agent sees them. Titan automatically searches `PATH`, `~/.local/bin`,
Homebrew, nvm, bun, and app bundles. The built-in chat is not available in the Windows build yet.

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
line). For other machines: `list_targets`, `board_options`, `create_target` and `delete_target` (see
[Board files](#board-files-your-own-boards)): an agent can define a board, then assemble and run a program on it.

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
src/target.*        the Target interface (ISA + board) and the target registry
src/target_mips.*   the MIPS32 target: MARS assembler and CPU behind that interface
src/uc_target.*     the ARM, x86 and RISC-V boards (Unicorn, Keystone, Capstone)
src/lineasm.*       assembler front end shared by those targets: labels, sections, data, literal pools
src/rv32asm.*       RISC-V RV32IM encoder
src/gui.*           `titan gui`: local HTTP server and simulator session
src/tools.*         backstep history and the tool engines (cache, BHT, statistics, memory map)
src/mcp.*           `titan mcp`: the MCP server for coding agents
src/agent_web.cpp   the browser build's stand-in for it: no agents to start
src/web.cpp         the browser build's entry point: the IDE's API as one function call
web/                the browser build's page side: Web Worker (engine.js), fetch shim, service worker, test server
src/agent.*         the IDE's AI chat: runs local coding agents and streams their output to the page
src/gui/index.html  the IDE page (embedded at build time)
app/                macOS app: window wrapper (Swift), Info.plist, icon generator
examples/           sample programs copied into ~/Documents/Titan
tests/              regression programs with expected output (make test); tests/targets/ are for the other machines
```

MARS was written by Pete Sanderson and Kenneth Vollmar (MIT license). This is a clean
reimplementation of its behaviour and does not contain MARS code.

## Other machines: ARM, RISC-V, x86

Besides MIPS, Titan can simulate other instruction sets, alone or as real boards. They are built on
[Unicorn](https://www.unicorn-engine.org) (CPU emulation), [Keystone](https://www.keystone-engine.org)
(assembling) and [Capstone](https://www.capstone-engine.org) (disassembling); RISC-V has its own
assembler because Keystone has none. Install the libraries first, then `make`:

```
brew install unicorn keystone capstone     # macOS; Linux: your package manager or build from source
make
```

Without them Titan still builds, with the MIPS target only (`make NO_UNICORN=1` forces that).

There are two kinds of target besides MIPS.

**Boards** model a real chip, and Titan enforces its limits:

- **Memory:** only the chip's memory exists. A program whose code or data does not fit is refused
  when it is assembled. At run time, a store to flash, a jump into memory that cannot execute
  code, or a stray pointer stops the program with a message.
- **Instruction set:** an instruction the chip's CPU does not have is refused when assembled, with
  its line number; for example `movw` on the Pico's Cortex-M0+, or floating point on the Cortex-M3.
  Code that reaches one any other way (in `.word` data, say) is stopped when it runs.
- **Clock:** `stats` also gives how long the run would take on the board at one instruction per cycle.

| target id | board | CPU | memory |
|---|---|---|---|
| `stm32f1` | STM32F103 (Blue Pill class), 72 MHz | Cortex-M3: Thumb-2, no DSP or FPU | 256 KB flash (read-only), 64 KB SRAM |
| `rp2040` | Raspberry Pi Pico, 125 MHz | Cortex-M0+: ARMv6-M Thumb | 2 MB flash (read-only), 264 KB SRAM |
| `pi-zero` | Raspberry Pi Zero, bare metal, 1 GHz | ARM1176: ARMv6 + VFPv2 | 16 MB RAM, kernel at 0x8000 |
| `pi4` | Raspberry Pi 4, bare metal, 1.5 GHz | Cortex-A72: ARMv8.0-A, no crypto | 64 MB RAM, kernel at 0x80000 |
| `esp32c3` | ESP32-C3, 160 MHz | RV32IMC | 8 MB instruction bus (read-only), 384 KB data RAM (no execute) |

On the Cortex-M boards, the Private Peripheral Bus (NVIC, SysTick, the System Control Block) at
0xE0000000 is plain memory: it keeps what is written there without acting on it.

### Board files: your own boards

A board is a small JSON file, so you can add your own without rebuilding Titan. In the IDE,
click **Boards…** next to the Target menu. It opens on the selected target: it copies a
built-in board, or edits a board from a file. Or write the file yourself:

```json
{
  "id": "stm32f411",
  "name": "STM32F411 Black Pill (Cortex-M4F)",
  "base": "thumb",
  "cpu": "cortex-m4",
  "clockMHz": 100,
  "memory": [
    { "name": "Flash", "base": "0x08000000", "size": "512K", "access": "rx" },
    { "name": "SRAM",  "base": "0x20000000", "size": "128K", "access": "rw" }
  ],
  "lacks": ["fpu-double", "neon"]
}
```

Titan reads every `*.json` in `~/.titan/boards/` (all folders) and in `boards/` inside the
open folder (or, for `titan`, the current folder). A board from a file works like a built-in
one: pick it in the Target menu, write `target: stm32f411`, or run `titan target stm32f411 prog.s`.
Its memory and instruction set are enforced in the same way.

| field | meaning |
|---|---|
| `id` | the name for `target:` comments: lower-case letters, digits, `-`, `_` (not a built-in id) |
| `name` | shown in the Target menu |
| `base` | the instruction set it builds on: `thumb`, `arm`, `aarch64`, `x86` or `rv32` |
| `cpu` | optional; the CPU model (default: the instruction set's own). `thumb`: `cortex-m0`, `cortex-m3`, `cortex-m4`, `cortex-m7`, `cortex-m33`. `arm`: `arm926` … `arm1176`, `cortex-r5`, `cortex-a7` … `cortex-a15`, `max`. `aarch64`: `cortex-a53`, `cortex-a57`, `cortex-a72`, `max`. `x86`: `486`, `pentium` … `epyc-rome`. `rv32`: `any`, `base32`, `sifive-e31`, `sifive-u34` |
| `lacks` | optional; features the CPU does not have, refused when assembled and when run. ARM: `thumb2`, `dsp`, `divide`, `fpu`, `fpu-double`, `vfpv3`, `neon`, `crypto`, `crc`, `armv6t2`, `armv7`, `armv8`, `trustzone`, `virtualization`. AArch64: `fpu`, `neon`, `crc`, `crypto`, `lse`, `armv8.1` … `armv8.4`, `sve`, `sme`, `matmul`. x86: `fpu`, `cmov`, `mmx`, `3dnow`, `sse` … `sse4`, `avx`, `avx2`, `avx512`, `fma`, `aes`, `sha`, `bmi`, `f16c`, `adx`, `tsx`. RISC-V: `m`, `a`, `f`, `d`, `c` |
| `memory` | the regions: `name`, `base`, `size` (`"264K"`, `"2M"`, `"0x42000"`; multiples of 4 KB) and `access` (`r`, `w`, `x`: `"rx"` for flash, `"rw"` for RAM) |
| `code`, `data`, `stack` | optional; where code and data are placed and the initial stack pointer. By default: the first executable region, the first writable one that is not executable, and the top of that one |
| `clockMHz` | optional; used by `stats` to estimate the time on the board |
| `description` | optional; shown in the Target menu's tooltip |

A coding agent can make the same files with the MCP tool `create_target` (its arguments are the
fields above, plus `replace` and `in_workspace`; `board_options` lists the valid `cpu` and `lacks`
values, and `list_targets` and `delete_target` do the rest). The Target menu of an open IDE
updates when an agent adds or deletes a board.

Cortex-M boards (`base: thumb`) always get the Private Peripheral Bus at 0xE0000000.
`titan check-board file.json` checks a file and prints the board as Titan reads it; a file
with a mistake is skipped, and `titan list-targets` and the IDE say which and why.

**Instruction sets** have no board and no hardware limits: 1 GiB of memory that can be read,
written and executed, and the most capable CPU model the emulator has.

| target id | instruction set | memory starts at |
|---|---|---|
| `thumb` | ARM Thumb-2, M-profile (Cortex-M33: DSP, FPU) | 0x0 (code at 0x08000000) |
| `arm` | ARM 32-bit A32 (VFP, NEON) | 0x0 (code at 0x8000) |
| `aarch64` | AArch64 A64 (32-bit addresses) | 0x0 (code at 0x80000) |
| `x86` | x86 32-bit, flat | 0x0 (code at 0x08048000) |
| `rv32` | RISC-V RV32IM | 0x80000000 |

`mips` (the default) is MARS's machine.

Choose the machine with a `target: id` comment in the first lines of the file (the IDE and
`titan` both read it), with the Target menu in the IDE (grouped into boards and instruction sets),
or with `titan target rp2040 file.asm`. `titan list-targets` prints the list. Examples are in
`examples/targets/`.

Every target provides the same services through
its system-call instruction (`svc #0`, `ecall` or `int 0x80`), with the number in `r7`, `x8`,
`a7` or `eax` and the argument in `r0`, `x0`, `a0` or `ebx`: 1 print int, 4 print string,
5 read int, 10 exit, 11 print char, 12 read char, 17 exit with code.

Things to know:

- The instruction sets are as wide as Keystone, the assembler, allows: it has no `sdiv`/`udiv`
  for 32-bit ARM and no atomics (LSE) or crypto for AArch64, even on the no-limits targets.
- Decimal numbers mean decimal (Keystone alone would read `#10` as hex; Titan rewrites them).
- `ldr rd, =value` works on ARM and Thumb: values go into a pool after the code, or at `.ltorg`.
- Not there yet: peripherals (GPIO, UART, timers), cycle-accurate timing (the board's clock gives an
  estimate, not a cycle count), backstepping and the Tools menu (MIPS only), AVR, and syntax highlighting for
  non-MIPS assembly.

## License

Titan is free software, released under the GNU General Public License, version 2 or (at
your option) any later version (`GPL-2.0-or-later`). See [LICENSE](LICENSE). Third-party
credits and licenses are listed in [THIRD_PARTY.md](THIRD_PARTY.md).

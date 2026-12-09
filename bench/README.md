# Benchmarks

The same algorithms written for each instruction set Titan and Specy's simulators share:

| program | what it exercises | MIPS | RISC-V | x86 |
|---|---|---|---|---|
| `loop` | tight integer ALU loop | 100,000,009 | 100,000,009 | 140,000,006 |
| `sieve` | byte loads and stores (sieve over 2 MB, 5 times) | 221,234,486 | 199,488,536 | 177,756,715 |
| `fib` | recursive calls and stack traffic, fib(30) | 26,925,371 | 25,579,101 | 20,194,031 |
| `float` | double-precision FPU (numeric integration of pi) | 70,000,019 | | |

The numbers are instructions executed, as Titan counts them. The files:

- MIPS: `loop.asm`, `sieve.asm`, `fib.asm`, `float.asm`
- RISC-V: `riscv/*.s`. The same file runs on Titan (`target: rv32`) and on RARS.
- x86: `x86/*.asm` for Titan (32-bit, `target: x86`) and `x86/*.nasm` for `@specy/x86`
  (x86-64, NASM). The instructions are the same; only the wrapper and two 64-bit
  `push`/`pop` registers in `fib` differ.

Titan:

```bash
for f in bench/*.asm bench/riscv/*.s bench/x86/*.asm; do ./build/titan nc sm stats $f; done
```

Specy's simulators ([MIPS](https://github.com/specy/mars), [RISC-V](https://github.com/specy/rars),
[x86](https://github.com/specy/x86-js)):

```bash
npm install @specy/mips@4.3.0 @specy/risc-v@4.3.0 @specy/x86@7.0.0 && node bench/specy.mjs
```

The results on the website were measured on an Apple M5. Titan figures are the median of three
(MIPS) or five (RISC-V, x86) runs. Specy's packages ran in Chromium's V8, the engine Node uses,
once per program; MIPS and RISC-V with their undo history off. `@specy/x86` stops a program after
about 1.7 s of CPU time, so its loop and sieve rates are measured up to that point.

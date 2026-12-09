# Benchmarks

Four programs that stress different parts of a MIPS simulator:

| file | what it exercises | instructions |
|---|---|---|
| `loop.asm` | tight integer ALU loop | 100,000,009 |
| `sieve.asm` | byte loads and stores (sieve over 2 MB, 5 times) | 221,234,486 |
| `fib.asm` | recursive calls and stack traffic, fib(30) | 26,925,371 |
| `float.asm` | double-precision FPU (numeric integration of pi) | 70,000,019 |

Titan:

```bash
for p in loop sieve fib float; do ./build/titan nc sm stats bench/$p.asm; done
```

[`@specy/mips`](https://github.com/specy/mars) (MARS compiled to JavaScript):

```bash
npm install @specy/mips@4.3.0 && node bench/specy.mjs
```

The results on the website were measured on an Apple M5. Titan figures are the median of three
runs; `@specy/mips` 4.3.0 ran once per program in Chromium's V8 (the engine Node uses), with its
undo history off.

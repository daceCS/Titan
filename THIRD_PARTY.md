# Third-party notices

Titan itself is licensed under GPL-2.0-or-later (see LICENSE).

## Inspiration

- **MARS** (MIPS Assembler and Runtime Simulator), by Pete Sanderson and Kenneth Vollmar,
  MIT license. Titan reimplements MARS's behaviour and contains no MARS code.

## Data

- **`examples/person_detect.bin`** is derived from the person-detection model in
  [TensorFlow Lite Micro](https://github.com/tensorflow/tflite-micro) (Apache 2.0), exported
  by `tools/export_person_detect.py`. Apache 2.0 is not compatible with GPLv2-only; it is
  model data rather than linked code, but confirm this is acceptable before distributing,
  or retrain or re-source the model.

## Libraries (optional; linked statically when present at build time)

| Project | License | Use |
|---|---|---|
| [Unicorn Engine](https://www.unicorn-engine.org) | GPL-2.0 | CPU emulation for the ARM, x86 and RISC-V targets |
| [Keystone Engine](https://www.keystone-engine.org) | GPL-2.0 | Assembling ARM, AArch64 and x86 |
| [Capstone](https://www.capstone-engine.org) | BSD-3-Clause | Disassembly for the listing |

A Titan binary that includes Unicorn and Keystone is distributed under GPL-2.0, which Titan's
GPL-2.0-or-later license allows. A build without them (`make NO_UNICORN=1`) contains none of this code.

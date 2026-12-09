// Runs the benchmark programs on Specy's JavaScript simulators:
//   @specy/mips    (MARS compiled to JavaScript with TeaVM)
//   @specy/risc-v  (RARS compiled to JavaScript with TeaVM)
//   @specy/x86     (the blink x86-64 emulator compiled to WebAssembly)
//
//   npm install @specy/mips@4.3.0 @specy/risc-v@4.3.0 @specy/x86@7.0.0
//   node bench/specy.mjs
//
// MIPS and RISC-V run with their undo history off, their fastest mode. @specy/x86 stops a
// program after about 1.7 s of CPU time (SIGXCPU), so the x86 loop and sieve do not finish:
// the line shows how far they got.
import { readFileSync } from 'node:fs';
import { makeMipsFromFiles } from '@specy/mips';
import { makeRiscVFromFiles } from '@specy/risc-v';
import { createX86Emulator } from '@specy/x86';

const read = (path) => readFileSync(new URL(path, import.meta.url), 'utf8');
const programs = ['loop', 'sieve', 'fib'];

async function runMarsLike(make, path) {
  const sim = make({ 'main.s': read(path) }, 'main.s');
  let out = '';
  sim.registerHandler('printString', (t) => { out += t; });
  try { sim.registerHandler('midiOut', () => {}); } catch {}
  sim.assemble();
  sim.setUndoEnabled(false);
  sim.initialize(true);
  const t0 = performance.now();
  await sim.simulate();
  return { out, sec: (performance.now() - t0) / 1000 };
}

for (const name of [...programs, 'float']) {
  const r = await runMarsLike(makeMipsFromFiles, `./${name}.asm`);
  console.log(`mips/${name}: printed ${r.out}, ${r.sec.toFixed(3)} s`);
}
for (const name of programs) {
  const r = await runMarsLike(makeRiscVFromFiles, `./riscv/${name}.s`);
  console.log(`riscv/${name}: printed ${r.out}, ${r.sec.toFixed(3)} s`);
}
for (const name of programs) {
  const em = await createX86Emulator({ callbacks: { stdout: () => {}, stderr: () => {} } });
  const built = await em.compile(read(`./x86/${name}.nasm`));
  if (!built.ok) { console.log(`x86/${name}: did not assemble`, built.errors); continue; }
  const t0 = performance.now();
  await em.runUntilBlocked();
  const sec = (performance.now() - t0) / 1000;
  const stop = em.stopReason;
  const how = stop?.kind === 'exit' ? 'finished' : `stopped (${stop?.signal?.name ?? stop?.kind})`;
  console.log(`x86/${name}: ebx=${em.getRegisterValue('rbx')} ecx=${em.getRegisterValue('rcx')}, ${how}, ${sec.toFixed(3)} s`);
}

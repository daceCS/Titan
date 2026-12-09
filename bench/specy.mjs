// Runs the benchmark programs on @specy/mips (MARS compiled to JavaScript with TeaVM).
//   npm install @specy/mips@4.3.0 && node bench/specy.mjs
// Undo (backstep) history is off, which is @specy/mips's fastest mode.
import { readFileSync } from 'node:fs';
import { makeMipsFromFiles } from '@specy/mips';

for (const name of ['loop', 'sieve', 'fib', 'float']) {
  const src = readFileSync(new URL(`./${name}.asm`, import.meta.url), 'utf8');
  const sim = makeMipsFromFiles({ 'main.asm': src }, 'main.asm');
  let out = '';
  sim.registerHandler('printString', (t) => { out += t; });
  try { sim.registerHandler('midiOut', () => {}); } catch {}
  sim.assemble();
  sim.setUndoEnabled(false);
  sim.initialize(true);
  const t0 = performance.now();
  await sim.simulate();
  const sec = (performance.now() - t0) / 1000;
  console.log(`${name}: printed ${out}, ${sec.toFixed(3)} s`);
}

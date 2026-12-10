// Runs the browser build (build/web/titan.js) under Node and drives the IDE's API the way the page does:
// save a program, assemble it, run it, read the console, step, backstep, read memory, answer an input
// request. Usage: node tests/web_test.js   (after `make web`)
const path = require("path");
const assert = require("assert");
const TitanModule = require(path.join(__dirname, "..", "build", "web", "titan.js"));

function api(M, method, target, body = "") {
  const bytes = Buffer.from(body);
  const m = M.stringToNewUTF8(method), t = M.stringToNewUTF8(target);
  const b = M._malloc(bytes.length + 1);
  M.HEAPU8.set(bytes, b);
  M.HEAPU8[b + bytes.length] = 0;
  const status = M._titan_api(m, t, b, bytes.length);
  M._free(m); M._free(t); M._free(b);
  const out = Buffer.from(M.HEAPU8.slice(M._titan_out(), M._titan_out() + M._titan_out_len()));
  const type = M.UTF8ToString(M._titan_type());
  return { status, type, text: out.toString("latin1"), json: () => JSON.parse(out.toString()) };
}
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
async function until(M, pred, what) {
  for (let i = 0; i < 400; i++) {
    const st = api(M, "GET", "/api/state?con=0").json();
    if (pred(st)) return st;
    await sleep(25);
  }
  throw new Error("timed out waiting for " + what);
}

(async () => {
  const M = await TitanModule();
  M._titan_init();
  let pass = 0;
  const ok = (name, f) => { f(); pass++; console.log("PASS", name); };

  const hello = `.data\nmsg: .asciiz "Hello, web\\n"\n.text\nmain: la $a0, msg\n li $v0, 4\n syscall\n li $v0, 10\n syscall\n`;
  ok("save", () => assert.equal(api(M, "POST", "/api/save?path=hello.asm", hello).status, 200));
  ok("files", () => assert.deepEqual(api(M, "GET", "/api/files").json(), ["hello.asm"]));
  ok("assemble", () => assert.equal(api(M, "POST", "/api/assemble?path=hello.asm", hello).json().ok, true));
  api(M, "POST", "/api/run?speed=0");
  let st = await until(M, (s) => s.status === "done", "hello to finish");
  ok("run output", () => assert.ok(st.con.startsWith("Hello, web\n"), JSON.stringify(st.con)));

  // arithmetic, memory in the data, heap and stack segments, and a loop long enough to need several slices
  const sum = `.data\narr: .space 40000\n.text\nmain: la $t0, arr\n li $t1, 0\n li $t2, 10000\nfill: sw $t1, 0($t0)\n addi $t0, $t0, 4\n addi $t1, $t1, 1\n bne $t1, $t2, fill\n la $t0, arr\n li $t1, 0\n li $t3, 0\nsumm: lw $t4, 0($t0)\n addu $t3, $t3, $t4\n addi $t0, $t0, 4\n addi $t1, $t1, 1\n bne $t1, $t2, summ\n li $v0, 1\n move $a0, $t3\n syscall\n li $v0, 10\n syscall\n`;
  api(M, "POST", "/api/assemble?path=sum.asm", sum);
  api(M, "POST", "/api/run?speed=0");
  st = await until(M, (s) => s.status === "done", "sum to finish");
  ok("sum of 0..9999", () => assert.ok(st.con.startsWith("49995000"), st.con));
  ok("memory across chunks", () => {
    const mem = api(M, "GET", "/api/memory?addr=0x10010000&rows=2").json();
    assert.deepEqual(mem.words.slice(0, 4), [0, 1, 2, 3]);
  });

  // stack and kernel-data addresses live in other chunks
  const far = `.text\nmain: li $t0, 0x7fffeff0\n li $t1, 77\n sw $t1, 0($t0)\n lw $t2, 0($t0)\n li $t3, 0x90000000\n sw $t2, 4($t3)\n lw $a0, 4($t3)\n li $v0, 1\n syscall\n li $v0, 10\n syscall\n`;
  api(M, "POST", "/api/assemble?path=far.asm", far);
  api(M, "POST", "/api/run?speed=0");
  st = await until(M, (s) => s.status === "done", "far to finish");
  ok("stack and kdata", () => assert.ok(st.con.startsWith("77"), st.con));

  // reading input stops the run until the page sends a line
  const inp = `.text\nmain: li $v0, 5\n syscall\n move $a0, $v0\n addi $a0, $a0, 1\n li $v0, 1\n syscall\n li $v0, 10\n syscall\n`;
  api(M, "POST", "/api/assemble?path=inp.asm", inp);
  api(M, "POST", "/api/run?speed=0");
  await until(M, (s) => s.status === "input", "the read to wait for input");
  api(M, "POST", "/api/input", "41\n");
  st = await until(M, (s) => s.status === "done", "inp to finish");
  ok("input", () => assert.ok(st.con.includes("42"), st.con));

  // folders: made empty, listed, refused when they clash or are not valid, and saved into
  ok("mkdir", () => assert.equal(api(M, "POST", "/api/mkdir?path=" + encodeURIComponent("labs/week1")).status, 200));
  ok("folders", () => assert.deepEqual(api(M, "GET", "/api/folders").json(), ["labs", "labs/week1"]));
  ok("mkdir twice", () => assert.equal(api(M, "POST", "/api/mkdir?path=labs").status, 409));
  ok("mkdir over a file", () => assert.equal(api(M, "POST", "/api/mkdir?path=hello.asm").status, 409));
  ok("mkdir invalid", () => { for (const bad of ["../x", "/abs", ".hidden", "a/.git", "build", "c:x"]) assert.equal(api(M, "POST", "/api/mkdir?path=" + encodeURIComponent(bad)).status, 400, bad); });
  ok("save into a new folder", () => {
    assert.equal(api(M, "POST", "/api/save?path=" + encodeURIComponent("labs/week1/a.asm"), hello).status, 200);
    assert.ok(api(M, "GET", "/api/files").json().includes("labs/week1/a.asm"));
  });

  // file syscalls: the simulator's own thread works with files while the worker thread waits on it
  const files = `.data\nname: .asciiz "t.txt"\ntxt: .asciiz "hi"\nbuf: .space 8\n.text\nmain: li $v0, 13\n la $a0, name\n li $a1, 1\n syscall\n move $s0, $v0\n li $v0, 15\n move $a0, $s0\n la $a1, txt\n li $a2, 2\n syscall\n li $v0, 16\n move $a0, $s0\n syscall\n li $v0, 13\n la $a0, name\n li $a1, 0\n syscall\n move $s0, $v0\n li $v0, 14\n move $a0, $s0\n la $a1, buf\n li $a2, 2\n syscall\n li $v0, 4\n la $a0, buf\n syscall\n li $v0, 10\n syscall\n`;
  api(M, "POST", "/api/assemble?path=files.asm", files);
  api(M, "POST", "/api/run?speed=0");
  st = await until(M, (s) => s.status === "done" || s.status === "error", "files");
  ok("file syscalls", () => assert.ok(st.con.startsWith("hi"), st.con + st.message));

  // step and backstep
  api(M, "POST", "/api/assemble?path=hello.asm", hello);
  api(M, "POST", "/api/step");
  st = await until(M, (s) => s.status === "paused", "a step");
  ok("step", () => assert.equal(st.steps, 1));
  ok("backstep", () => { api(M, "POST", "/api/backstep"); assert.equal(api(M, "GET", "/api/state?con=0").json().steps, 0); });

  // an exception stops the run with a message
  const bad = `.text\nmain: li $t0, 1\n lw $t1, 0($t0)\n`;
  api(M, "POST", "/api/assemble?path=bad.asm", bad);
  api(M, "POST", "/api/run?speed=0");
  st = await until(M, (s) => s.status === "error", "the exception");
  ok("exception", () => assert.ok(/address/i.test(st.message), st.message));

  // a matrix-vector product (the native kernel), with an operand array that crosses a 1 MiB chunk boundary
  const mv = require("fs").readFileSync(path.join(__dirname, "fuse", "fuse_loops.asm"), "utf8");
  api(M, "POST", "/api/save?path=fuse_loops.asm", mv);
  const asmr = api(M, "POST", "/api/assemble?path=fuse_loops.asm", mv).json();
  ok("assemble a larger program", () => assert.equal(asmr.ok, true, JSON.stringify(asmr)));
  api(M, "POST", "/api/run?speed=0");
  st = await until(M, (s) => s.status === "done" || s.status === "error", "fuse_loops");
  ok("fuse_loops finishes", () => assert.equal(st.status, "done", st.message));
  console.log(`${pass} passed`);
  process.exit(0);
})().catch((e) => { console.error("FAIL", e); process.exit(1); });

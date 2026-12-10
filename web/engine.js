// Titan in the browser: the simulator (titan.wasm) runs in this Web Worker. shim.js sends it
// the page's /api/... requests; each is answered by one call into the simulator.
// The workspace is a folder in the simulator's memory, copied to IndexedDB after every change
// so it is still there the next time the page opens.
/* global TitanModule, importScripts */
importScripts("titan.js");

// The simulator's own threads are workers that load this same file (it is the script the module was
// started from); titan.js sets them up, so there is nothing more for them to do here.
const IS_THREAD = typeof self.name === "string" && self.name.startsWith("em-pthread");

const WORKSPACE = "/Titan";
const BOARDS = "/home/web_user/.titan/boards";
const DB_NAME = "titan-workspace";
const enc = new TextEncoder();

let M = null;
let FS = null;

// ---------------------------------------------------------------- IndexedDB

function idb() {
  return new Promise((resolve, reject) => {
    const open = indexedDB.open(DB_NAME, 1);
    open.onupgradeneeded = () => {
      open.result.createObjectStore("files");  // path -> Uint8Array
      open.result.createObjectStore("meta");
    };
    open.onsuccess = () => resolve(open.result);
    open.onerror = () => reject(open.error);
  });
}
const done = (tx) => new Promise((res, rej) => { tx.oncomplete = res; tx.onerror = tx.onabort = () => rej(tx.error); });
const asPromise = (req) => new Promise((res, rej) => { req.onsuccess = () => res(req.result); req.onerror = () => rej(req.error); });

function mkdirs(dir) {
  let p = "";
  for (const part of dir.split("/").filter(Boolean)) {
    p += "/" + part;
    try { FS.mkdir(p); } catch (e) { /* exists */ }
  }
}
function writeFile(path, data) {
  mkdirs(path.slice(0, path.lastIndexOf("/")));
  FS.writeFile(path, data);
}

function walk(dir, out, dirs) {
  let names;
  try { names = FS.readdir(dir); } catch (e) { return; }
  for (const n of names) {
    if (n === "." || n === "..") continue;
    const p = dir + "/" + n;
    const st = FS.stat(p);
    if (FS.isDir(st.mode)) { if (dirs) dirs.push(p); walk(p, out, dirs); }
    else if (FS.isFile(st.mode)) out.push(p);
  }
}

// A file's bytes as a string, to tell whether it changed.
const latin = (d) => { let s = ""; for (let i = 0; i < d.length; i += 8192) s += String.fromCharCode.apply(null, d.subarray(i, i + 8192)); return s; };

// What is stored, so that only changed files are written.
const stored = new Map();  // path -> string form of its contents
let storedDirs = "";       // the workspace's folders (including empty ones), as one string

async function restore() {
  let db;
  try { db = await idb(); } catch (e) { return; }  // no storage (private mode): the workspace lives for this visit
  const tx = db.transaction(["files", "meta"], "readonly");
  const keys = await asPromise(tx.objectStore("files").getAllKeys());
  const vals = await asPromise(tx.objectStore("files").getAll());
  const seeded = (await asPromise(tx.objectStore("meta").get("seeded"))) || [];
  const dirs = (await asPromise(tx.objectStore("meta").get("dirs"))) || [];
  for (const d of dirs) mkdirs(d);
  storedDirs = JSON.stringify(dirs);
  keys.forEach((k, i) => { writeFile(k, vals[i]); stored.set(k, latin(vals[i])); });
  await seedExamples(seeded);
  db.close();
}

// The sample programs are copied in once each, so that a program the user edited is never replaced.
async function seedExamples(seeded) {
  let list = [];
  try { list = await (await fetch("examples/index.json")).json(); } catch (e) { return; }
  const added = [];
  for (const name of list) {
    if (seeded.includes(name)) continue;
    try {
      const r = await fetch("examples/" + name);
      if (!r.ok) continue;
      const path = WORKSPACE + "/" + name;
      let exists = true;
      try { FS.stat(path); } catch (e) { exists = false; }
      if (!exists) writeFile(path, new Uint8Array(await r.arrayBuffer()));
      added.push(name);
    } catch (e) { /* offline: try again next time */ }
  }
  if (added.length) {
    try {
      const db = await idb();
      const tx = db.transaction("meta", "readwrite");
      tx.objectStore("meta").put(seeded.concat(added), "seeded");
      await done(tx);
      db.close();
    } catch (e) { /* ignore */ }
  }
  schedulePersist();
}

let persistTimer = null;
function schedulePersist() {
  if (persistTimer) return;
  persistTimer = setTimeout(() => { persistTimer = null; persist().catch(() => {}); }, 300);
}

async function persist() {
  const files = [], dirs = [];
  walk(WORKSPACE, files, dirs);
  walk(BOARDS, files);
  dirs.sort();
  const dirsNow = JSON.stringify(dirs);
  const now = new Map();
  for (const p of files) {
    const data = FS.readFile(p);
    now.set(p, data);
  }
  const changed = [], gone = [];
  for (const [p, d] of now) { const s = latin(d); if (stored.get(p) !== s) changed.push([p, d, s]); }
  for (const p of stored.keys()) if (!now.has(p)) gone.push(p);
  if (!changed.length && !gone.length && dirsNow === storedDirs) return;
  const db = await idb();
  const tx = db.transaction(["files", "meta"], "readwrite");
  const st = tx.objectStore("files");
  if (dirsNow !== storedDirs) tx.objectStore("meta").put(dirs, "dirs");
  for (const [p, d] of changed) st.put(new Uint8Array(d), p);
  for (const p of gone) st.delete(p);
  await done(tx);
  db.close();
  for (const [p, , s] of changed) stored.set(p, s);
  for (const p of gone) stored.delete(p);
  storedDirs = dirsNow;
}

// ---------------------------------------------------------------- the API

function call(method, target, body) {
  const m = M.stringToNewUTF8(method), t = M.stringToNewUTF8(target);
  const n = body.length;
  const b = M._malloc(n + 1);
  M.HEAPU8.set(body, b);
  M.HEAPU8[b + n] = 0;
  const status = M._titan_api(m, t, b, n);
  M._free(m); M._free(t); M._free(b);
  const ptr = M._titan_out(), len = M._titan_out_len();
  const out = M.HEAPU8.slice(ptr, ptr + len);  // a copy: the heap is shared memory
  return { status, type: M.UTF8ToString(M._titan_type()), body: out };
}

const MUTATES = /^\/api\/(save|mkdir|boards\/save|boards\/delete|openfolder)\b/;

async function handle(msg) {
  const { id, method, target, body } = msg;
  const bytes = typeof body === "string" ? enc.encode(body) : new Uint8Array(body || 0);
  const r = call(method, target, bytes);
  if (r.status === 200 && method === "POST" && MUTATES.test(target)) schedulePersist();
  postMessage({ id, status: r.status, type: r.type, body: r.body.buffer }, [r.body.buffer]);
}

if (!IS_THREAD) {
  let ready = null;
  const backlog = [];
  onmessage = (e) => { ready ? ready.then(() => handle(e.data)) : backlog.push(e.data); };

  ready = (async () => {
    M = await TitanModule();
    FS = M.FS;
    M._titan_init();
    mkdirs(BOARDS);
    await restore();
  })().then(() => {
    postMessage({ ready: true });
  }).catch((err) => {
    postMessage({ fatal: String(err && err.stack || err) });
    throw err;
  });
  ready.then(() => { while (backlog.length) handle(backlog.shift()); });
}

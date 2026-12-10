// Titan's service worker, in two parts.
//
// 1. Headers. The simulator runs on several threads, which browsers allow only on "cross-origin
//    isolated" pages (COOP and COEP headers). A static host such as GitHub Pages cannot send them,
//    so this worker adds them to every response, and the page reloads once to use it.
// 2. Offline. The files of the page are kept in a cache, so after one visit Titan opens without a
//    network. Online, the network answers first (so a new version is picked up at once) and the
//    cache is the fallback.
//
// The same file is the page's script (it registers itself) and the worker.
if (typeof window === "undefined") {
  // (inside this branch: on the page, this file is a plain script and must not add globals)
  const BUILD = "1330760996";  // replaced by `make web` with a hash of the files, so a new build installs
  const CACHE = "titan-" + BUILD;
  const FILES = ["./", "index.html", "titan.js", "titan.wasm", "engine.js", "shim.js", "sw.js", "icon.png"];
  const isolate = (resp) => {
    if (resp.status === 0) return resp;
    const h = new Headers(resp.headers);
    h.set("Cross-Origin-Embedder-Policy", "require-corp");
    h.set("Cross-Origin-Opener-Policy", "same-origin");
    h.set("Cross-Origin-Resource-Policy", "same-origin");
    return new Response(resp.body, { status: resp.status, statusText: resp.statusText, headers: h });
  };

  self.addEventListener("install", (e) => {
    e.waitUntil((async () => {
      const cache = await caches.open(CACHE);
      await cache.addAll(FILES.map((f) => new Request(f, { cache: "reload" })));
      try {  // the sample programs; without them the cache is still good
        const list = await (await fetch("examples/index.json", { cache: "reload" })).json();
        await cache.add(new Request("examples/index.json", { cache: "reload" }));
        await Promise.all(list.map((n) => cache.add(new Request("examples/" + n, { cache: "reload" }))));
      } catch (err) { /* ignore */ }
      await self.skipWaiting();
    })());
  });

  self.addEventListener("activate", (e) => {
    e.waitUntil((async () => {
      for (const k of await caches.keys()) if (k.startsWith("titan-") && k !== CACHE) await caches.delete(k);
      await self.clients.claim();
    })());
  });

  self.addEventListener("fetch", (e) => {
    const r = e.request;
    if (r.method !== "GET" || (r.cache === "only-if-cached" && r.mode !== "same-origin")) return;
    if (new URL(r.url).origin !== self.location.origin) return;
    e.respondWith((async () => {
      const cache = await caches.open(CACHE);
      const cached = () => cache.match(r, { ignoreSearch: true });
      try {
        // A slow network falls back to the cache, if the cache has the file.
        const net = await Promise.race([
          fetch(r),
          new Promise((_, rej) => setTimeout(() => rej(new Error("slow")), 6000)).catch(async (err) => {
            if (await cached()) throw err;
            return new Promise(() => {});  // nothing cached: keep waiting for the network
          }),
        ]);
        if (net.ok && net.type === "basic") cache.put(r, net.clone()).catch(() => {});
        return isolate(net);
      } catch (err) {
        const hit = await cached();
        if (hit) return isolate(hit);
        return Response.error();
      }
    })());
  });
} else if ("serviceWorker" in navigator && window.isSecureContext) {
  const me = document.currentScript && document.currentScript.src;
  if (!window.crossOriginIsolated) {
    // The first visit: once the worker controls the page, reload so that its headers apply.
    navigator.serviceWorker.addEventListener("controllerchange", () => location.reload(), { once: true });
  }
  navigator.serviceWorker.register(me).then((reg) => {
    if (reg.active && !navigator.serviceWorker.controller && !window.crossOriginIsolated) location.reload();
  }, (err) => console.error("service worker:", err));
}

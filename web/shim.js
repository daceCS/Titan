// Runs before the IDE page. The page talks to its simulator with fetch("/api/..."); in the
// browser build there is no server, so those calls go to the simulator running in engine.js.
(() => {
  const banner = (html) => {
    const d = document.createElement("div");
    d.style.cssText = "position:fixed;inset:0;z-index:99999;background:#1e1e1e;color:#ddd;font:15px system-ui,sans-serif;display:flex;align-items:center;justify-content:center;text-align:center;padding:2em";
    d.innerHTML = html;
    (document.body || document.documentElement).appendChild(d);
    return d;
  };

  if (!window.crossOriginIsolated) {
    // The coi service worker (sw.js) is reloading the page with the headers the simulator's
    // threads need. If that cannot happen, say why.
    if (!("serviceWorker" in navigator) || !window.isSecureContext) {
      addEventListener("DOMContentLoaded", () => banner(
        "<div><h2>Titan needs a newer browser setting</h2><p>The simulator uses threads, which the browser allows only for secure (https) pages with a service worker. " +
        "Private windows in some browsers turn service workers off: try a normal window.</p></div>"));
    }
    return;  // sw.js reloads this page once the worker is in place
  }

  const worker = new Worker("engine.js");
  const pending = new Map();
  let nextId = 1;
  let loading = null;
  const ready = new Promise((resolve, reject) => {
    worker.onmessage = (e) => {
      const m = e.data;
      if (m.ready) { if (loading) loading.remove(); resolve(); return; }
      if (m.fatal) { reject(new Error(m.fatal)); banner("<div><h2>Titan could not start</h2><pre style='text-align:left;white-space:pre-wrap'>" + m.fatal.replace(/</g, "&lt;") + "</pre></div>"); return; }
      const p = pending.get(m.id);
      if (!p) return;
      pending.delete(m.id);
      p(m);
    };
    worker.onerror = (e) => reject(new Error(e.message));
  });
  addEventListener("DOMContentLoaded", () => {
    if (!loading) loading = banner("<div>Loading Titan…</div>");
    ready.then(() => loading && loading.remove(), () => {});
  });

  const realFetch = window.fetch.bind(window);
  window.fetch = async (input, init = {}) => {
    const url = typeof input === "string" ? input : input.url;
    if (!url.startsWith("/api/")) return realFetch(input, init);
    await ready;
    const method = (init.method || "GET").toUpperCase();
    let body = init.body == null ? "" : init.body;
    if (ArrayBuffer.isView(body)) body = body.buffer.slice(body.byteOffset, body.byteOffset + body.byteLength);
    const id = nextId++;
    const reply = new Promise((res) => pending.set(id, res));
    worker.postMessage({ id, method, target: url, body }, body instanceof ArrayBuffer ? [body] : []);
    const m = await reply;
    return new Response(m.body, { status: m.status, headers: { "content-type": m.type } });
  };

  // What the browser build does not have: coding agents run local programs, which a page cannot start.
  const hide = document.createElement("style");
  hide.textContent = "#actChat, #chat { display: none !important; }";
  document.head.appendChild(hide);
})();

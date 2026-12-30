// ABOUTME: Keeps the streamed disc's chunks (data/) in the browser's Cache API across visits, per file version (its ETag), each chunk
// ABOUTME: checked against its SHA-256 before use; and prefetches the chunks the boot needs. Loaded by the page and, in workers, by data_retry.js.
'use strict';

// disc_chunks.js: a script tag loads it in the page; a worker (the game's, or the helper below, which has this file as its script) imports it
if (typeof module === 'undefined' && !globalThis.wotmDiscChunks && typeof importScripts === 'function') importScripts(new URL('disc_chunks.js', globalThis.location.href).href);

// function and var declarations: loading the file twice in one global scope is harmless (the guard at the end keeps one wrapper)
var discChunks = typeof module !== 'undefined' && module.exports ? require('./disc_chunks.js') : globalThis.wotmDiscChunks;
var CACHE_PREFIX = 'wotlane-disc:';
function cacheName(file, etag) { return `${CACHE_PREFIX}${file}:${etag}`; }
function chunkKey(file, i) { return `https://wotlane.invalid/disc/${encodeURIComponent(file)}/${i}`; }
function discFile(url) { return discChunks.discPath(url)?.file ?? null; }
function sha256Hex(subtle, bytes) { return discChunks.sha256Hex(subtle, bytes); }

// Wraps `baseFetch`: a HEAD of a disc file records its version and size; a GET of a chunk-aligned range of a known version is served
// from the cache when every chunk in it is there and matches its hash, else from the network, whose chunks are then stored. Anything
// the cache can't do (no Cache API, storage nearly full, a failing call) leaves the network's answer as it is. `onRead()` hears each
// range GET of a disc file as it starts and again as it ends, except a background prefetch's: the game is waiting on it
// (game_prefetch.js yields to it, and a slow read is no quiet disc). `onStored(bytes)` hears each chunk kept; `onRefused(bytes, free)` hears
// network bytes left out of the cache, with `free` the bytes left under the `fullAt` share of the quota when that was the reason.
function cachingFetch(baseFetch, { caches, subtle, estimate, chunkBytes = 1 << 20, onBytes = null, onRead = null, onStored = null, onRefused = null, fullAt = 0.9 } = {}) {
  const versions = new Map();   // file -> { etag, size }

  async function fromCache(cache, file, first, last) {
    const parts = [];
    for (let i = first; i <= last; i++) {
      const r = await cache.match(chunkKey(file, i));
      if (!r) return null;
      const bytes = new Uint8Array(await r.arrayBuffer());
      if (r.headers.get('x-wotm-sha256') !== (await sha256Hex(subtle, bytes))) return null;
      parts.push(bytes);
    }
    return parts;
  }

  async function store(cache, file, first, bytes, start, size) {
    if (estimate) {
      const { usage = 0, quota = 0 } = await estimate();
      if (!quota || usage + bytes.length > quota * fullAt) {
        onRefused?.(bytes.length, Math.max(0, quota * fullAt - usage));
        return;
      }
    }
    for (let at = 0, i = first; at < bytes.length; at += chunkBytes, i++) {
      const chunk = bytes.slice(at, at + chunkBytes);
      if (chunk.length < chunkBytes && start + at + chunk.length !== size) break;   // a short chunk only at the file's end
      const headers = { 'x-wotm-sha256': await sha256Hex(subtle, chunk), 'content-length': String(chunk.length) };
      try {
        await cache.put(chunkKey(file, i), new Response(chunk, { status: 200, headers }));
      } catch (e) {
        onRefused?.(bytes.length - at);
        return;
      }
      onStored?.(chunk.length);
    }
  }

  async function read(url, init) {
    const file = discFile(url);
    if (!file) return baseFetch(url, init);
    if (init.method === 'HEAD') {
      const r = await baseFetch(url, init);
      const etag = r.headers?.get('etag');
      const size = Number(r.headers?.get('content-length'));
      if (r.ok && etag && size > 0) versions.set(file, { etag, size });
      return r;
    }
    const m = /^bytes=(\d+)-(\d+)$/.exec(init.headers?.Range ?? init.headers?.range ?? '');
    const v = versions.get(file);
    if (!m || !v || !caches || !subtle) return baseFetch(url, init);
    const start = Number(m[1]), end = Math.min(Number(m[2]), v.size - 1);
    if (start % chunkBytes !== 0 || start > end) return baseFetch(url, init);
    const first = start / chunkBytes, last = Math.floor(end / chunkBytes);

    let cache = null;
    try {
      cache = await caches.open(cacheName(file, v.etag));
      const parts = await fromCache(cache, file, first, last);
      if (parts) {
        const all = new Uint8Array(end - start + 1);
        let at = 0;
        for (const p of parts) {
          const n = Math.min(p.length, all.length - at);
          all.set(p.subarray(0, n), at);
          at += n;
        }
        onBytes?.(all.length);
        return new Response(all, { status: 206, headers: { 'content-length': String(all.length), 'content-range': `bytes ${start}-${end}/${v.size}` } });
      }
    } catch (e) {
      cache = null;
    }

    const r = await baseFetch(url, init);
    if (r.status !== 206 || !cache) return r;
    const bytes = new Uint8Array(await r.arrayBuffer());
    try {
      await store(cache, file, first, bytes, start, v.size);
    } catch (e) {
      // storage full or unavailable: the game still gets its bytes
    }
    return new Response(bytes, { status: 206, headers: r.headers });
  }

  return async function (url, init = {}) {
    const game = !init.background && init.method !== 'HEAD' && discFile(url) && /^bytes=\d+-\d+$/.test(init.headers?.Range ?? init.headers?.range ?? '');
    if (!game) return read(url, init);
    onRead?.();
    try {
      return await read(url, init);
    } finally {
      onRead?.();
    }
  };
}

// Deletes the caches of the other versions of the files in `current` (file -> ETag); other caches stay
async function evictOld(caches, current) {
  for (const name of await caches.keys()) {
    if (!name.startsWith(CACHE_PREFIX)) continue;
    const rest = name.slice(CACHE_PREFIX.length);
    const file = rest.slice(0, rest.indexOf(':'));
    if (file in current && name !== cacheName(file, current[file])) await caches.delete(name);
  }
}

// The chunk numbers kept for version `etag` of disc file `file` (a Set), read from the cache's keys without opening any chunk
async function cachedChunks(caches, file, etag) {
  const cache = await caches.open(cacheName(file, etag));
  const prefix = chunkKey(file, '');
  return new Set((await cache.keys()).map((r) => r.url).filter((u) => u.startsWith(prefix)).map((u) => Number(u.slice(prefix.length))));
}

// Fetches the listed chunks of `url` (runs of neighbours as one range, at most `maxRun` chunks each, `concurrency` at a time) and
// reads them to the end, so that a caching fetch stores them; a failure just leaves that run to the game's own reads. `stop()` true: no
// further run is asked for (the runs in flight finish). `background`: nothing waits for these chunks, so their downloads are reported
// apart from the game's (see onBytes below). Returns how many runs were asked for
async function prefetch(fetchFn, url, chunks, { chunkBytes = 1 << 20, maxRun = 8, concurrency = 4, stop = () => false, background = false } = {}) {
  const sorted = [...new Set(chunks)].sort((a, b) => a - b);
  const runs = [];
  for (const i of sorted) {
    const run = runs[runs.length - 1];
    if (run && i === run[1] + 1 && run[1] - run[0] + 1 < maxRun) run[1] = i;
    else runs.push([i, i]);
  }
  let next = 0;
  async function worker() {
    while (next < runs.length && !stop()) {
      const [a, b] = runs[next++];
      try {
        const r = await fetchFn(url, { headers: { Range: `bytes=${a * chunkBytes}-${(b + 1) * chunkBytes - 1}` }, ...(background ? { background } : {}) });
        await r.arrayBuffer();
      } catch (e) {
        // the game reads it itself later
      }
    }
  }
  await Promise.all(Array.from({ length: Math.min(concurrency, runs.length) }, worker));
  return next;
}

// The game's worker threads read the disc with synchronous XHR (native/wotm_webdisc.cpp), which the Cache API can't serve. A helper
// worker (the page starts it, `HELPER_NAME`) owns the cache for them: a worker asks it over its own MessagePort to the helper (givePorts,
// takePort; Chromium delivers a message holding a SharedArrayBuffer over a BroadcastChannel as null), blocks on a shared buffer until it
// answers, and after a read that went to the network hands it the bytes to keep. Messages:
//   { op: 'ping', sab }                  answered (sab[0] = 1) as soon as the helper is listening
//   { op: 'get', url, start, end, sab }  sab[0] = 1 and the bytes from byte 8 on when all of [start, end) is cached, else sab[0] = 2
//   { op: 'put', url, start, bytes, etag }  keeps the chunks of a range the worker fetched itself (dropped when its ETag isn't the helper's)
var HELPER_NAME = 'wotlane-disc-cache';
var GAME_WORKER_NAME = 'em-pthread';   // the name Emscripten gives each of the game's thread workers (wotm.js allocateUnusedWorker)

// The page's side: `RealWorker` (the page's Worker) wrapped so that each game worker gets, before any other message, the one end of a
// MessageChannel ({ wotmDiscPort }) whose other end goes to `helper` ({ port, id }); terminate() tells the helper to drop it ({ drop: id }).
// Every other worker, the arguments, the prototype and the errors are the real constructor's
function givePorts(RealWorker, helper, Channel = MessageChannel) {
  let next = 0;
  const wrapped = new Proxy(RealWorker, {
    construct(target, args, newTarget) {
      const worker = Reflect.construct(target, args, newTarget === wrapped ? target : newTarget);
      if (args[1]?.name !== GAME_WORKER_NAME) return worker;
      const id = ++next, channel = new Channel();
      helper.postMessage({ port: channel.port1, id }, [channel.port1]);
      worker.postMessage({ wotmDiscPort: channel.port2 }, [channel.port2]);
      const terminate = worker.terminate;
      worker.terminate = function () {
        helper.postMessage({ drop: id });
        return terminate.call(this);
      };
      return worker;
    },
  });
  return wrapped;
}

// The helper's side: the handler for the messages the page posts it. Each port it is given has its messages served by `serve`; a dropped
// one is closed and forgotten. `.ports`: the ports it keeps (id -> port)
function helperPorts(serve) {
  const ports = new Map();
  const onmessage = (e) => {
    const m = e.data;
    if (m?.port) {
      m.port.onmessage = (p) => serve(p.data).catch(() => null);
      ports.set(m.id, m.port);
    } else if (ports.has(m?.drop)) {
      const port = ports.get(m.drop);
      port.onmessage = null;
      port.close();
      ports.delete(m.drop);
    }
  };
  onmessage.ports = ports;
  return onmessage;
}

// A game worker's side: listens on `scope` (the worker's global) for the page's { wotmDiscPort } ahead of Emscripten's own handler,
// which this file loads before (data_retry.js is the game's --pre-js), keeps it from that handler and returns a getter for the port
// (null until it came: a page of another build gives none, and the client then misses at once)
function takePort(scope) {
  let port = null;
  scope.addEventListener('message', (e) => {
    if (!e.data?.wotmDiscPort) return;
    port = e.data.wotmDiscPort;
    e.stopImmediatePropagation();
  });
  return () => port;
}
var HELPER_HEADER = 8;   // bytes before the data in a reply buffer: Int32 status, Int32 length

// the helper's side: `realFetch` only answers the HEAD that gives a file's version; ranges come from the cache or, for a put, from the bytes
function syncReadHelper(realFetch, opts, { probeWaitMs = 1000 } = {}) {
  const base = async (url, init = {}) => {
    if (init.method === 'HEAD') return realFetch(url, init);
    if (init.fromBytes) return new Response(init.fromBytes, { status: 206, headers: { 'content-length': String(init.fromBytes.length) } });
    return new Response(null, { status: 504 });
  };
  const cached = cachingFetch(base, opts);
  const heads = new Map();   // file -> { done, etag, settled }: the version probe, kept once it has an ETag, retried after a failure
  const known = (url) => {
    const file = discFile(url);
    if (!file) return null;
    if (!heads.has(file)) {
      const head = { done: false, etag: null };
      head.settled = cached(url, { method: 'HEAD' })
        .then((r) => { head.etag = r.headers?.get('etag') ?? null; })
        .catch(() => null)
        .then(() => {
          head.done = true;
          if (!head.etag) heads.delete(file);
        });
      heads.set(file, head);
    }
    return heads.get(file);
  };
  return async function (msg) {
    if (msg.op === 'ping') {
      Atomics.store(new Int32Array(msg.sab), 0, 1);
      Atomics.notify(new Int32Array(msg.sab), 0);
      return;
    }
    const head = known(msg.url);
    if (!head) return;
    if (msg.op === 'put') {
      await head.settled;
      // bytes of another version than the one this helper keeps would be stored under the wrong cache
      if (msg.etag && head.etag && msg.etag !== head.etag) {
        opts.onRefused?.(msg.bytes.length);
        return;
      }
      await cached(msg.url, { headers: { Range: `bytes=${msg.start}-${msg.start + msg.bytes.length - 1}` }, fromBytes: msg.bytes }).catch(() => null);
      return;
    }
    const ctl = new Int32Array(msg.sab, 0, 2);
    let status = 2;
    try {
      // a get waits only a moment for the probe: the worker is blocked, and a miss only costs it the network read it would make anyway
      if (!head.done) await Promise.race([head.settled, new Promise((r) => setTimeout(r, probeWaitMs))]);
      const r = head.done && head.etag ? await cached(msg.url, { headers: { Range: `bytes=${msg.start}-${msg.end - 1}` } }) : null;
      const bytes = r && r.status === 206 ? new Uint8Array(await r.arrayBuffer()) : null;
      if (bytes && bytes.length === msg.end - msg.start && msg.sab.byteLength >= HELPER_HEADER + bytes.length) {
        new Uint8Array(msg.sab, HELPER_HEADER).set(bytes);
        ctl[1] = bytes.length;
        status = 1;
      }
    } catch (e) {
      // a miss: the worker reads it from the network
    }
    Atomics.store(ctl, 0, status);
    Atomics.notify(ctl, 0);
  };
}

// the game worker's side: `ask(url, start, end)` is the cached bytes of a range or null (it blocks until the helper answers), and
// `remember(url, start, bytes, etag)` hands the helper the bytes of a range that came from the network. Never throws; a helper that doesn't
// answer within `waitMs` is left alone for `pauseMs` (it may still be starting). `ready()` false (no port to the helper): every ask is a
// miss at once and nothing is posted.
function syncReadClient(post, { waitMs = 5000, pingMs = 300, pauseMs = 2000, now = Date.now, ready = () => true } = {}) {
  let sab = null, pausedUntil = 0, alive = false;
  function wait(ctl, ms) {
    return Atomics.wait(ctl, 0, 0, ms) !== 'timed-out';
  }
  function ask(url, start, end) {
    if (!ready() || now() < pausedUntil) return null;
    if (!alive) {
      const ping = new SharedArrayBuffer(4);
      post({ op: 'ping', sab: ping });
      if (!wait(new Int32Array(ping), pingMs)) {
        pausedUntil = now() + pauseMs;
        return null;
      }
      alive = true;
    }
    const need = HELPER_HEADER + (end - start);
    if (!sab || sab.byteLength < need) sab = new SharedArrayBuffer(Math.max(need, HELPER_HEADER + (1 << 20)));
    const ctl = new Int32Array(sab, 0, 2);
    Atomics.store(ctl, 0, 0);
    post({ op: 'get', url, start, end, sab });
    if (!wait(ctl, waitMs)) {
      // the late answer may still write into this buffer: it is abandoned
      sab = null;
      alive = false;
      pausedUntil = now() + pauseMs;
      return null;
    }
    if (ctl[0] !== 1 || ctl[1] !== end - start) return null;
    return new Uint8Array(sab, HELPER_HEADER, end - start).slice();
  }
  const remember = (url, start, bytes, etag = null) => {
    if (ready()) post({ op: 'put', url, start, bytes: new Uint8Array(bytes.slice(0)), etag });
  };
  return { ask, remember };
}

// A XMLHttpRequest whose synchronous disc range GETs are answered by `client` when it has the bytes; what it lacks is read from the
// server's chunk files by `chunks` (disc_chunks.js syncChunkReader) when the server has them, else with `Base` from the whole file;
// everything else is `Base`'s. Cache hits report via `onHit` and both cache hits and chunk-reader reads set `wotmReported = true` so
// native/wotm_webdisc.cpp does not post them again as network downloads. `onRead()` hears each such read as it starts and as it ends
function syncDiscXHR(Base, client, chunks = null, { onHit = null, onRead = null } = {}) {
  return class extends Base {
    open(method, url, async, ...rest) {
      this.wotm = { method, url: String(url), sync: async === false, range: null };
      return super.open(method, url, async, ...rest);
    }

    setRequestHeader(name, value) {
      if (this.wotm && /^range$/i.test(name)) this.wotm.range = value;
      return super.setRequestHeader(name, value);
    }

    send(body) {
      const w = this.wotm;
      const m = w && w.sync && w.method === 'GET' && discFile(w.url) && /^bytes=(\d+)-(\d+)$/.exec(w.range ?? '');
      if (!m) return super.send(body);
      const url = new URL(w.url, globalThis.location?.href).href;
      const start = Number(m[1]), end = Number(m[2]) + 1;
      onRead?.();
      try {
        return this.wotmSend(body, url, start, end);
      } finally {
        onRead?.();
      }
    }

    wotmSend(body, url, start, end) {
      const hit = client.ask(url, start, end);
      if (hit) {
        Object.defineProperty(this, 'status', { value: 206 });
        Object.defineProperty(this, 'response', { value: hit.buffer });
        Object.defineProperty(this, 'wotmReported', { value: true });
        onHit?.(hit.byteLength);
        return undefined;
      }
      const read = chunks?.read(url, start, end);
      if (read) {
        Object.defineProperty(this, 'status', { value: 206 });
        Object.defineProperty(this, 'response', { value: read.bytes.buffer });
        Object.defineProperty(this, 'wotmReported', { value: true });
        client.remember(url, start, read.bytes, read.etag);
        return undefined;
      }
      super.send(body);
      if (this.status === 206 && this.response?.byteLength === end - start) client.remember(url, start, new Uint8Array(this.response), this.getResponseHeader('etag'));
      return undefined;
    }
  };
}

// what the cache kept and left out, as {stored} and {refused, free} on the 'wotlane-disc' channel (web/diag.js DiscWatch)
function storeReports(channel) {
  return {
    onStored: (n) => channel?.postMessage({ stored: n }),
    onRefused: (n, free) => channel?.postMessage({ refused: n, free }),
  };
}

if (typeof module !== 'undefined' && module.exports) module.exports = { cachingFetch, evictOld, prefetch, cachedChunks, syncReadHelper, syncReadClient, syncDiscXHR, givePorts, helperPorts, takePort };
else if (typeof document === 'undefined' && globalThis.name === HELPER_NAME) {
  // this is the helper worker (every page starts it below, and hands it a port per game worker)
  const subtle = globalThis.crypto?.subtle;
  const stores = storeReports(typeof BroadcastChannel === 'function' ? new BroadcastChannel('wotlane-disc') : null);
  const serve = syncReadHelper(discChunks.chunkedFetch(globalThis.fetch.bind(globalThis), { subtle }), { caches: globalThis.caches, subtle, estimate: globalThis.navigator?.storage?.estimate ? () => navigator.storage.estimate() : null, ...stores });
  globalThis.onmessage = helperPorts(serve);   // the page hands it one port per game worker (givePorts)
} else if (typeof globalThis.fetch === 'function' && !globalThis.wotmDiscCaching) {
  globalThis.wotmDiscCaching = true;
  const progress = typeof BroadcastChannel === 'function' ? new BroadcastChannel('wotlane-disc') : null;
  const storage = globalThis.navigator?.storage;
  // the cache sits over the chunk files: what it lacks is read from data/<digest>/<n>.bin when the server has them (disc_chunks.js)
  // a background prefetch's chunk is {prefetch: bytes}: nobody waits for it, so the loading text and the diag leave it out
  const onBytes = (n, how) => progress?.postMessage(how?.background ? { prefetch: n } : n);
  const onHit = (n) => progress?.postMessage({ hit: n });   // a read the cache served: the loading counter and the diag (web/diag.js DiscWatch)
  // a game read as it starts, before any byte arrives: the whole-game prefetch (game_prefetch.js) makes way for it
  const onRead = () => progress?.postMessage({ want: true });
  globalThis.fetch = cachingFetch(discChunks.chunkedFetch(globalThis.fetch, { subtle: globalThis.crypto?.subtle, onBytes }), {
    caches: globalThis.caches,
    subtle: globalThis.crypto?.subtle,
    estimate: storage?.estimate ? () => storage.estimate() : null,
    onBytes: onHit,
    onRead,
    ...storeReports(progress),
  });
  globalThis.wotmDiscCache = { evictOld, prefetch, cachedChunks };
  const canBlock = typeof SharedArrayBuffer === 'function' && typeof MessageChannel === 'function';
  if (typeof document !== 'undefined' && document.currentScript?.src && canBlock && typeof Worker === 'function') {
    globalThis.wotmDiscSyncHelper = new Worker(document.currentScript.src, { name: HELPER_NAME });
    globalThis.Worker = givePorts(globalThis.Worker, globalThis.wotmDiscSyncHelper);   // before boot.js loads wotm.js and its workers
  } else if (typeof document === 'undefined' && canBlock && typeof XMLHttpRequest === 'function') {
    const port = takePort(globalThis);
    // the chunks this worker fetches itself go on the page's disc channel, like the fetch path's (the loading note and the diag count them)
    const reader = discChunks.syncChunkReader(XMLHttpRequest, { onBytes });
    globalThis.XMLHttpRequest = syncDiscXHR(XMLHttpRequest, syncReadClient((m) => port().postMessage(m), { ready: () => !!port() }), reader, { onHit, onRead });
  }
}

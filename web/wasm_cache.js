// ABOUTME: Keeps the game's wasm in the browser's Cache API under its content hash (version.json "wasm"), so a deploy that left the
// ABOUTME: wasm alone costs no download: a build's files have their own addresses, which the HTTP cache cannot tell apart. Page script.
'use strict';

const WASM_CACHE = 'wotlane-wasm';
const wasmKey = (sha) => `https://wotlane.invalid/wasm/${sha}`;

async function sha256Hex(subtle, bytes) {
  return [...new Uint8Array(await subtle.digest('SHA-256', bytes))].map((b) => b.toString(16).padStart(2, '0')).join('');
}

// Drops every cached copy but those of the hashes in `keep` (none: all of them).
async function dropOthers(cache, keep = []) {
  const kept = new Set(keep.filter(Boolean).map(wasmKey));
  for (const request of await cache.keys()) if (!kept.has(request.url)) await cache.delete(request.url);
}

// Removes the copy of a hash, for a copy the browser would not run. Never throws.
async function dropWasm({ caches, sha }) {
  try { await (await caches.open(WASM_CACHE)).delete(wasmKey(sha)); } catch (e) { /* nothing to drop */ }
}

// The cached copy as a response for the compiler when its bytes are the wasm the hash names, else null: it is another build's, or damaged.
async function verifiedCopy(response, sha, subtle) {
  if (response.headers.get('content-type') !== 'application/wasm') return null;
  const bytes = new Uint8Array(await response.arrayBuffer());
  if (!bytes.length || await sha256Hex(subtle, bytes) !== sha) return null;
  return new Response(bytes, { status: 200, headers: { 'content-type': 'application/wasm', 'content-length': String(bytes.length) } });
}

// Stores the response's bytes under the hash when they are the wasm that hash names. The other hashes' copies go first (but those in
// `keep`: the page's other build, version.json "big"), so an old build cannot keep this one out. Resolves true when the copy is kept;
// every failure (no room, a full or unavailable cache, other bytes) resolves false, as nothing here may fail a load. A download that
// does not finish (aborted: a big-map match stops the 64 MB prefetch) changes nothing in the cache; a failure of the cache itself
// drops every copy but those in `keep`.
async function keepWasm({ cache, response, sha, subtle, estimate, keep = [] }) {
  let bytes;
  try {
    bytes = new Uint8Array(await response.arrayBuffer());
  } catch (e) {
    return false;
  }
  try {
    if (await sha256Hex(subtle, bytes) !== sha) return false;
    await dropOthers(cache, [sha, ...keep]);
    if (estimate) {
      const { usage = 0, quota = 0 } = await estimate();
      if (!quota || usage + bytes.length > quota * 0.9) return false;
    }
    await cache.put(wasmKey(sha), new Response(bytes, { status: 200, headers: { 'content-type': 'application/wasm', 'content-length': String(bytes.length) } }));
    return true;
  } catch (e) {
    try { await dropOthers(cache, keep); } catch (e2) { /* the cache is unusable anyway */ }
    return false;
  }
}

// The wasm's response: from the cache when a copy of this hash is there, else from `fetchWasm()` (a network fetch of the build's own
// wotm.wasm), whose bytes are then kept in the background. Resolves { response, source: 'cache' | 'network', stored } where `stored`
// is a promise of whether the network's copy was kept. `keep`: hashes whose copies stay when this one is stored (the page's other
// build). Throws what `fetchWasm` throws.
async function loadWasm({ caches, fetchWasm, sha, subtle, estimate = null, keep = [] }) {
  let cache = null;
  if (caches && sha && subtle) {
    try {
      cache = await caches.open(WASM_CACHE);
      const hit = await cache.match(wasmKey(sha));
      const copy = hit && await verifiedCopy(hit, sha, subtle);
      if (copy) return { response: copy, source: 'cache', stored: Promise.resolve(false) };
      if (hit) await cache.delete(wasmKey(sha));
    } catch (e) {
      cache = null;
    }
  }
  const response = await fetchWasm();
  const stored = cache && response.ok ? keepWasm({ cache, response: response.clone(), sha, subtle, estimate, keep }) : Promise.resolve(false);
  return { response, source: 'network', stored };
}

// The page's prefetch of a build's wasm (`dir` + wotm.wasm, hash `sha`), compiled as it comes, while the page downloads the rest: resolves
// { response, module, sha, stored } where `module` is the compiled wasm (null when it would not compile: the game then compiles it
// itself), `response` the cached copy (null when it came from the network: its copy is in the HTTP cache, where wotm.js's own request
// finds it), both null when `signal` was aborted meanwhile: a prefetch the page stopped hands over nothing, even a copy the cache already
// had. `stored`: whether the network's copy was kept (loadWasm). Throws what the fetch throws.
async function warmCopy({ caches, fetch, dir, sha, subtle, estimate = null, keep = [], signal, wasm = WebAssembly }) {
  const got = await loadWasm({ caches, fetchWasm: () => fetch(dir + 'wotm.wasm', { signal }), sha, subtle, estimate, keep });
  const cached = got.source === 'cache';
  let module = null;
  try {
    module = await wasm.compileStreaming(cached ? got.response.clone() : got.response);
  } catch (e) {
    if (!cached) await got.response.arrayBuffer().catch(() => {});   // the bytes still go into the HTTP cache
  }
  if (signal?.aborted) return { response: null, module: null, sha, stored: got.stored };
  return { response: cached ? got.response : null, module, sha, stored: got.stored };
}

// Compiles and instantiates the cached copy. One the browser will not run is evicted, so it cannot fail every later visit, and the
// build's own wasm is used instead (fetched once: streamed, and from its clone as an array buffer when streaming fails). Resolves
// { instance, module, source: 'cache' | 'network' }; rejects when nothing compiles.
async function instantiateCached({ response, imports, fetchWasm, evict, wasm = WebAssembly, log }) {
  if (response) {   // no copy (the module came from the network): nothing in the cache to doubt
    try {
      return { ...await wasm.instantiateStreaming(response, imports), source: 'cache' };
    } catch (e) {
      log(`the cached wasm did not load (${e.message}), downloading it`);
      await evict();
    }
  }
  const fresh = await fetchWasm();
  if (!fresh.ok) throw new Error(`wotm.wasm: HTTP ${fresh.status}`);
  const copy = fresh.clone();
  try {
    return { ...await wasm.instantiateStreaming(fresh, imports), source: 'network' };
  } catch (e) {
    if (!(e instanceof TypeError)) throw e;   // a module that does not link or run is no better for another way of compiling it
    return { ...await wasm.instantiate(await copy.arrayBuffer(), imports), source: 'network' };
  }
}

// The `instantiateWasm` hook Emscripten calls with its imports and a callback: instantiates the module the prefetch compiled (warmCopy),
// else compiles the cached copy (instantiateCached), and hands the result to the callback; a module that will not instantiate falls back
// to the copy. Only a failure to instantiate reaches `onAbort`; what the callback throws (Emscripten unwinds the start with exceptions)
// is the runtime's own and goes on as it would from any callback.
function wasmHook({ response, module = null, fetchWasm, evict, log, onAbort, wasm = WebAssembly }) {
  const ahead = (imports) => wasm.instantiate(module, imports).then((instance) => ({ instance, module, source: 'ahead' }));
  return (imports, done) => {
    (module ? ahead(imports).catch((e) => {
      log(`the wasm compiled ahead did not instantiate (${e?.message ?? e})`);
      return instantiateCached({ response, imports, fetchWasm, evict, wasm, log });
    }) : instantiateCached({ response, imports, fetchWasm, evict, wasm, log })).then(
      (r) => { log(r.source === 'ahead' ? 'wasm compiled while the page downloaded' : `wasm compiled from the ${r.source}`); done(r.instance, r.module); },
      (e) => onAbort(String(e?.message ?? e)),
    );
    return {};
  };
}

// One build's wasm warmed at most once: `start(signal)` begins it on the first warm() (every call gets that promise), and cancel()
// aborts its signal, before it began too (then the warm hands over nothing)
function onceWarm(start) {
  const ctl = new AbortController();
  let warming = null;
  return {
    warm: () => (warming ??= start(ctl.signal)),
    cancel: () => { ctl.abort(); warming?.then(releaseCopy, () => {}); },   // a warm that already finished lets go of what it holds too
  };
}

// A warm the match does not use (the other build's) lets go of its compiled module and its copy: tens of MB of machine code that would
// otherwise stay beside the running game for the page's life
function releaseCopy(warm) {
  if (warm && typeof warm === 'object') warm.module = warm.response = null;
}

// Which build a match loads (version.json): the 128 MB one from big/ (tools/build_web.sh --big) for a big-map stage, the 64 MB one
// otherwise; `dir` prefixes wotm.js and wotm.wasm, `sha` is that wasm's content hash (its cache key). null for a big-map stage the page
// has no 128 MB build for (or could not read its version.json): the 64 MB game must not start it
function gameFiles(version, bigMap) {
  if (bigMap) return version?.big?.wasm ? { dir: 'big/', sha: version.big.wasm } : null;
  return { dir: '', sha: version?.wasm ?? '' };
}

if (typeof module !== 'undefined' && module.exports) module.exports = { loadWasm, warmCopy, dropWasm, instantiateCached, wasmHook, gameFiles, onceWarm, releaseCopy };
else globalThis.wotmWasmCache = { loadWasm, warmCopy, dropWasm, instantiateCached, wasmHook, gameFiles, onceWarm, releaseCopy };

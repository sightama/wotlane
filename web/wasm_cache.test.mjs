// ABOUTME: Tests for web/wasm_cache.js with an in-memory Cache API: the game's wasm kept under its content hash so a deploy that did not
// ABOUTME: change it costs no download, wrong or unstorable copies left alone, and older copies dropped. Run: node --test web/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';

const { loadWasm, dropWasm, instantiateCached, wasmHook, onceWarm } = createRequire(import.meta.url)('./wasm_cache.js');

const BYTES = Uint8Array.from({ length: 64 }, (_, i) => (i * 7) % 251);
const hex = async (bytes) => [...new Uint8Array(await crypto.subtle.digest('SHA-256', bytes))].map((b) => b.toString(16).padStart(2, '0')).join('');
const SHA = await hex(BYTES);

const wasmResponse = (bytes = BYTES) => new Response(bytes, { status: 200, headers: { 'content-type': 'application/wasm' } });

// the Cache API in memory: named caches of key -> Response
function fakeCaches({ putFails = false } = {}) {
  const store = new Map();
  return {
    store,
    async open(name) {
      if (!store.has(name)) store.set(name, new Map());
      const m = store.get(name);
      return {
        async match(key) { const r = m.get(String(key)); return r ? r.clone() : undefined; },
        async put(key, r) { if (putFails) throw new DOMException('full', 'QuotaExceededError'); m.set(String(key), r.clone()); },
        async keys() { return [...m.keys()].map((url) => ({ url })); },
        async delete(key) { return m.delete(String(key)); },
      };
    },
  };
}

function fakeNetwork(bytes = BYTES) {
  const fn = async () => { fn.calls++; return wasmResponse(bytes); };
  fn.calls = 0;
  return fn;
}

const bytesOf = async (r) => [...new Uint8Array(await r.arrayBuffer())];
const roomy = async () => ({ usage: 0, quota: 1e9 });
const load = (net, caches, extra = {}) => loadWasm({ caches, fetchWasm: net, sha: SHA, subtle: crypto.subtle, estimate: roomy, ...extra });

test('the first load comes from the network and is kept; the next comes from the cache with the same bytes', async () => {
  const net = fakeNetwork();
  const caches = fakeCaches();
  const first = await load(net, caches);
  assert.equal(first.source, 'network');
  assert.deepEqual(await bytesOf(first.response), [...BYTES]);
  assert.equal(await first.stored, true);
  const second = await load(net, caches);
  assert.equal(second.source, 'cache');
  assert.deepEqual(await bytesOf(second.response), [...BYTES]);
  assert.equal(net.calls, 1);
});

test('a cached copy is found by content hash alone, whatever address the wasm came from before', async () => {
  const caches = fakeCaches();
  await (await load(fakeNetwork(), caches)).stored;
  const net = fakeNetwork();
  const again = await load(net, caches);   // a later deploy: the same hash, a network that would have to fetch from another address
  assert.equal(again.source, 'cache');
  assert.equal(net.calls, 0);
});

test('bytes that do not match the hash are used for this load but not kept', async () => {
  const net = fakeNetwork(Uint8Array.from([1, 2, 3]));
  const caches = fakeCaches();
  const r = await load(net, caches);
  assert.deepEqual(await bytesOf(r.response), [1, 2, 3]);
  assert.equal(await r.stored, false);
  assert.equal((await load(net, caches)).source, 'network');
});

test('storing a new version drops the cached ones of other hashes', async () => {
  const caches = fakeCaches();
  const other = Uint8Array.from([9, 9, 9]);
  const otherSha = await hex(other);
  await (await loadWasm({ caches, fetchWasm: fakeNetwork(other), sha: otherSha, subtle: crypto.subtle, estimate: roomy })).stored;
  await (await load(fakeNetwork(), caches)).stored;
  const keys = [...[...caches.store.values()][0].keys()];
  assert.equal(keys.length, 1);
  assert.ok(keys[0].endsWith(SHA));
});

test('no Cache API or no hash: the network answers and nothing is kept', async () => {
  const net = fakeNetwork();
  const noApi = await load(net, null);
  assert.equal(noApi.source, 'network');
  assert.equal(await noApi.stored, false);
  const noHash = await loadWasm({ caches: fakeCaches(), fetchWasm: net, sha: '', subtle: crypto.subtle, estimate: roomy });
  assert.equal(noHash.source, 'network');
  assert.equal(await noHash.stored, false);
});

test('a full or failing cache leaves the load working', async () => {
  const failing = await load(fakeNetwork(), fakeCaches({ putFails: true }));
  assert.deepEqual(await bytesOf(failing.response), [...BYTES]);
  assert.equal(await failing.stored, false);
  const nearlyFull = await load(fakeNetwork(), fakeCaches(), { estimate: async () => ({ usage: 95, quota: 100 }) });
  assert.equal(await nearlyFull.stored, false);
});

test('a network failure or an error status reaches the caller', async () => {
  await assert.rejects(load(async () => { throw new TypeError('offline'); }, fakeCaches()), /offline/);
  const notFound = await load(async () => new Response('no', { status: 404 }), fakeCaches());
  assert.equal(notFound.response.status, 404);
  assert.equal(await notFound.stored, false);
});

test('a cache that refuses to open or to match leaves the network load working', async () => {
  const net = fakeNetwork();
  const noOpen = { open: async () => { throw new DOMException('denied', 'SecurityError'); } };
  const a = await load(net, noOpen);
  assert.equal(a.source, 'network');
  assert.equal(await a.stored, false);
  const noMatch = { open: async () => ({ match: async () => { throw new Error('closed'); }, put: async () => {}, keys: async () => [], delete: async () => true }) };
  assert.equal((await load(net, noMatch)).source, 'network');
});

test('without SubtleCrypto the network answers and nothing is kept', async () => {
  const r = await loadWasm({ caches: fakeCaches(), fetchWasm: fakeNetwork(), sha: SHA, subtle: undefined, estimate: roomy });
  assert.equal(r.source, 'network');
  assert.equal(await r.stored, false);
});

test('older hashes are dropped before the room check, so they cannot block the current build', async () => {
  const caches = fakeCaches();
  const other = Uint8Array.from({ length: 60 }, () => 5);
  await (await loadWasm({ caches, fetchWasm: fakeNetwork(other), sha: await hex(other), subtle: crypto.subtle, estimate: roomy })).stored;
  // quota 100, 60 used by the old copy: the current 64 bytes fit only once the old copy is gone
  const tight = async () => ({ usage: [...caches.store.values()][0].size ? 60 : 0, quota: 100 });
  const r = await load(fakeNetwork(), caches, { estimate: tight });
  assert.equal(await r.stored, true);
  assert.equal([...caches.store.values()][0].size, 1);
});

test('a put that hits the quota drops every copy and reports not kept', async () => {
  const caches = fakeCaches({ putFails: true });
  const r = await load(fakeNetwork(), caches);
  assert.equal(await r.stored, false);
  assert.equal([...caches.store.values()][0].size, 0);
});

test('a cached copy with the wrong type or no length is dropped and the network is used', async () => {
  const caches = fakeCaches();
  const cache = await caches.open('wotlane-wasm');
  await cache.put(`https://wotlane.invalid/wasm/${SHA}`, new Response(BYTES, { status: 200, headers: { 'content-type': 'text/html' } }));
  const net = fakeNetwork();
  const r = await load(net, caches);
  assert.equal(r.source, 'network');
  assert.equal(net.calls, 1);
  assert.equal(await r.stored, true);
  const good = await load(net, caches);
  assert.equal(good.source, 'cache');
  assert.equal(good.response.headers.get('content-type'), 'application/wasm');
});

test('dropWasm removes the copy of a hash', async () => {
  const caches = fakeCaches();
  await (await load(fakeNetwork(), caches)).stored;
  await dropWasm({ caches, sha: SHA });
  assert.equal([...caches.store.values()][0].size, 0);
  await dropWasm({ caches: null, sha: SHA });   // nothing to drop, nothing thrown
});

// a stand-in for the WebAssembly namespace: `badStreams` streaming compiles fail, then they work; instantiate fails `badBuffers` times
function fakeWasm({ badStreams = 0, badBuffers = 0, streamError = () => new TypeError('wrong content type') } = {}) {
  const w = { streamed: 0, buffered: 0 };
  w.instantiateStreaming = async (r) => { await r; if (w.streamed++ < badStreams) throw streamError(); return { instance: 'i', module: 'm' }; };
  w.instantiate = async () => { if (w.buffered++ < badBuffers) throw new Error('CompileError'); return { instance: 'i2', module: 'm2' }; };
  return w;
}

test('a cached copy that compiles is used as it is', async () => {
  const w = fakeWasm();
  let evicted = 0;
  const r = await instantiateCached({ response: wasmResponse(), imports: {}, fetchWasm: fakeNetwork(), evict: async () => { evicted++; }, wasm: w, log: () => {} });
  assert.deepEqual(r, { instance: 'i', module: 'm', source: 'cache' });
  assert.equal(evicted, 0);
});

test('a cached copy that will not compile is evicted and the build\'s own wasm is used', async () => {
  const w = fakeWasm({ badStreams: 1 });
  const net = fakeNetwork();
  let evicted = 0;
  const logs = [];
  const r = await instantiateCached({ response: wasmResponse(), imports: {}, fetchWasm: net, evict: async () => { evicted++; }, wasm: w, log: (m) => logs.push(m) });
  assert.deepEqual(r, { instance: 'i', module: 'm', source: 'network' });
  assert.equal(evicted, 1);
  assert.equal(net.calls, 1);
  assert.equal(logs.length, 1);
});

test('when streaming fails twice the bytes are compiled from an array buffer', async () => {
  const w = fakeWasm({ badStreams: 2 });
  const r = await instantiateCached({ response: wasmResponse(), imports: {}, fetchWasm: fakeNetwork(), evict: async () => {}, wasm: w, log: () => {} });
  assert.deepEqual(r, { instance: 'i2', module: 'm2', source: 'network' });
});

test('when nothing compiles the error reaches the caller', async () => {
  const w = fakeWasm({ badStreams: 2, badBuffers: 1 });
  await assert.rejects(instantiateCached({ response: wasmResponse(), imports: {}, fetchWasm: fakeNetwork(), evict: async () => {}, wasm: w, log: () => {} }), /CompileError/);
});

test('a cached copy whose bytes are another build\'s wasm is dropped and the network is used', async () => {
  const caches = fakeCaches();
  const cache = await caches.open('wotlane-wasm');
  const other = Uint8Array.from({ length: 64 }, () => 9);
  await cache.put(`https://wotlane.invalid/wasm/${SHA}`, new Response(other, { status: 200, headers: { 'content-type': 'application/wasm', 'content-length': '64' } }));
  const net = fakeNetwork();
  const r = await load(net, caches);
  assert.equal(r.source, 'network');
  assert.equal(net.calls, 1);
  assert.deepEqual(await bytesOf(r.response), [...BYTES]);
  assert.equal(await r.stored, true);
});

test('a verified cached copy still streams to the compiler with the same bytes', async () => {
  const caches = fakeCaches();
  await (await load(fakeNetwork(), caches)).stored;
  const hit = await load(fakeNetwork(), caches);
  assert.equal(hit.source, 'cache');
  assert.equal(hit.response.headers.get('content-type'), 'application/wasm');
  assert.deepEqual(await bytesOf(hit.response), [...BYTES]);
});

test('the fallback fetches the wasm once and compiles its copy when streaming fails', async () => {
  const w = fakeWasm({ badStreams: 2 });
  const net = fakeNetwork();
  const r = await instantiateCached({ response: wasmResponse(), imports: {}, fetchWasm: net, evict: async () => {}, wasm: w, log: () => {} });
  assert.deepEqual(r, { instance: 'i2', module: 'm2', source: 'network' });
  assert.equal(net.calls, 1);
});

test('the fallback refuses a wasm answer that is not ok', async () => {
  const w = fakeWasm({ badStreams: 1 });
  await assert.rejects(instantiateCached({ response: wasmResponse(), imports: {}, fetchWasm: async () => new Response('no', { status: 404 }), evict: async () => {}, wasm: w, log: () => {} }), /HTTP 404/);
});

test('the source of the compiled copy is reported', async () => {
  const w = fakeWasm();
  const r = await instantiateCached({ response: wasmResponse(), imports: {}, fetchWasm: fakeNetwork(), evict: async () => {}, wasm: w, log: () => {} });
  assert.equal(r.source, 'cache');
});

test('an incompatible module (LinkError, RuntimeError) is not compiled a second time from an array buffer', async () => {
  for (const make of [() => new WebAssembly.LinkError('import'), () => new WebAssembly.RuntimeError('trap')]) {
    const w = fakeWasm({ badStreams: 2, streamError: make });
    const net = fakeNetwork();
    await assert.rejects(instantiateCached({ response: wasmResponse(), imports: {}, fetchWasm: net, evict: async () => {}, wasm: w, log: () => {} }));
    assert.equal(w.buffered, 0);
    assert.equal(net.calls, 1);
  }
});

function hook(w, onAbort, done) {
  return wasmHook({ response: wasmResponse(), fetchWasm: fakeNetwork(), evict: async () => {}, log: () => {}, wasm: w, onAbort })({}, done);
}
const settle = () => new Promise((r) => setTimeout(r, 10));

test('the hook hands the instance to the runtime and does not abort', async () => {
  const got = [];
  const aborts = [];
  assert.deepEqual(hook(fakeWasm(), (m) => aborts.push(m), (i, m) => got.push([i, m])), {});
  await settle();
  assert.deepEqual(got, [['i', 'm']]);
  assert.deepEqual(aborts, []);
});

test('a failure to compile aborts with a message, whatever was thrown', async () => {
  const aborts = [];
  hook(fakeWasm({ badStreams: 2, badBuffers: 1, streamError: () => new TypeError('x') }), (m) => aborts.push(m), () => {});
  hook(fakeWasm({ badStreams: 2, badBuffers: 1, streamError: () => new TypeError('x') }), (m) => aborts.push(m), () => {});
  await settle();
  assert.equal(aborts.length, 2);
  assert.ok(aborts.every((m) => typeof m === 'string' && m.length > 0));
});

test('what the runtime throws inside its own callback (an unwind) is not an abort', async () => {
  const aborts = [];
  const surfaced = [];
  // the runner treats an unhandled rejection as a failure: take its listeners away for the duration, to see the throw arrive
  const saved = process.listeners('unhandledRejection');
  process.removeAllListeners('unhandledRejection');
  process.on('unhandledRejection', (reason) => surfaced.push(reason));
  try {
    hook(fakeWasm(), (m) => aborts.push(m), () => { throw 'unwind'; });
    await settle();
  } finally {
    process.removeAllListeners('unhandledRejection');
    for (const l of saved) process.on('unhandledRejection', l);
  }
  assert.deepEqual(aborts, []);
  assert.deepEqual(surfaced, ['unwind']);
});

test('a big-map match loads the 128 MB build from big/ when the page has one, and the 64 MB one otherwise', () => {
  const { gameFiles } = createRequire(import.meta.url)('./wasm_cache.js');
  const version = { wasm: 'aa', big: { wasm: 'bb', ram: 128 } };
  assert.deepEqual(gameFiles(version, true), { dir: 'big/', sha: 'bb' });
  assert.deepEqual(gameFiles(version, false), { dir: '', sha: 'aa' });
  // a big-map match on a page without the 128 MB build (or whose version.json could not be read): nothing to load; the 64 MB
  // game must not start with WOTM_BIGMAP=1
  assert.equal(gameFiles({ wasm: 'aa' }, true), null);
  assert.equal(gameFiles(null, true), null);
  assert.deepEqual(gameFiles(null, false), { dir: '', sha: '' });
});

test('storing the 128 MB build keeps the 64 MB one named in keep, and the other way round: a page with both never evicts either', async () => {
  const caches = fakeCaches();
  const OTHER = Uint8Array.from({ length: 64 }, (_, i) => (i * 11) % 251);
  const otherSha = await hex(OTHER);
  await (await load(fakeNetwork(), caches, { keep: [otherSha] })).stored;
  await (await loadWasm({ caches, fetchWasm: fakeNetwork(OTHER), sha: otherSha, subtle: crypto.subtle, estimate: roomy, keep: [SHA] })).stored;
  const net = fakeNetwork();
  assert.equal((await load(net, caches, { keep: [otherSha] })).source, 'cache');
  assert.equal(net.calls, 0);
  const other = fakeNetwork(OTHER);
  assert.equal((await loadWasm({ caches, fetchWasm: other, sha: otherSha, subtle: crypto.subtle, estimate: roomy, keep: [SHA] })).source, 'cache');
  assert.equal(other.calls, 0);
});

// a network answer whose body read fails as an aborted fetch's does (AbortController.abort mid-download)
function abortedNetwork() {
  const fn = async () => {
    fn.calls++;
    const body = new ReadableStream({ pull(c) { c.error(new DOMException('The operation was aborted.', 'AbortError')); } });
    return new Response(body, { status: 200, headers: { 'content-type': 'application/wasm' } });
  };
  fn.calls = 0;
  return fn;
}

test('an aborted download stores nothing and drops no cached copy, the other build\'s included', async () => {
  const caches = fakeCaches();
  const OTHER = Uint8Array.from({ length: 64 }, (_, i) => (i * 11) % 251);
  const otherSha = await hex(OTHER);
  await (await loadWasm({ caches, fetchWasm: fakeNetwork(OTHER), sha: otherSha, subtle: crypto.subtle, estimate: roomy, keep: [SHA] })).stored;
  const r = await load(abortedNetwork(), caches, { keep: [otherSha] });
  assert.equal(await r.stored, false);
  const other = fakeNetwork(OTHER);
  assert.equal((await loadWasm({ caches, fetchWasm: other, sha: otherSha, subtle: crypto.subtle, estimate: roomy })).source, 'cache');
  assert.equal(other.calls, 0);
});

test('a failure to store keeps the copies named in keep', async () => {
  const OTHER = Uint8Array.from({ length: 64 }, (_, i) => (i * 11) % 251);
  const otherSha = await hex(OTHER);
  const caches = fakeCaches();
  await (await loadWasm({ caches, fetchWasm: fakeNetwork(OTHER), sha: otherSha, subtle: crypto.subtle, estimate: roomy })).stored;
  // the same cache, now full
  const full = { async open(name) { return { ...await caches.open(name), async put() { throw new DOMException('full', 'QuotaExceededError'); } }; } };
  const r = await load(fakeNetwork(), full, { keep: [otherSha] });
  assert.equal(await r.stored, false);
  assert.deepEqual([...[...caches.store.values()][0].keys()].map((u) => u.endsWith(otherSha)), [true]);
});

test('a prefetch aborted while its copy came from the cache hands over no copy', async () => {
  const { warmCopy } = createRequire(import.meta.url)('./wasm_cache.js');
  const caches = fakeCaches();
  await (await load(fakeNetwork(), caches)).stored;
  const abort = new AbortController();
  const warm = warmCopy({ caches, fetch: fakeNetwork(), dir: '', sha: SHA, subtle: crypto.subtle, estimate: roomy, signal: abort.signal });
  abort.abort();   // a big-map match starts while the 64 MB copy is being read and verified
  const got = await warm;
  assert.equal(got.response, null);
  assert.equal(got.sha, SHA);
});

test('a warm prefetch hands over its cached copy with its hash, or null once the network\'s copy is down', async () => {
  const { warmCopy } = createRequire(import.meta.url)('./wasm_cache.js');
  const caches = fakeCaches();
  const urls = [];
  const net = async (url) => { urls.push(url); return wasmResponse(); };
  const first = await warmCopy({ caches, fetch: net, dir: 'big/', sha: SHA, subtle: crypto.subtle, estimate: roomy });
  assert.equal(first.response, null);
  assert.equal(await first.stored, true);
  assert.deepEqual(urls, ['big/wotm.wasm']);
  const second = await warmCopy({ caches, fetch: net, dir: 'big/', sha: SHA, subtle: crypto.subtle, estimate: roomy });
  assert.equal(second.sha, SHA);
  assert.deepEqual(await bytesOf(second.response), [...BYTES]);
  assert.equal(urls.length, 1);
});

test('onceWarm starts its warm once, and cancel() aborts it, before it starts too', async () => {
  const signals = [];
  const w = onceWarm(async (signal) => { signals.push(signal); return 'copy'; });
  const a = w.warm(), b = w.warm();
  assert.equal(a, b);
  assert.equal(await a, 'copy');
  assert.equal(signals.length, 1);
  assert.equal(signals[0].aborted, false);
  w.cancel();
  assert.equal(signals[0].aborted, true);
  const late = onceWarm(async (signal) => signal.aborted);
  late.cancel();   // a match that is no big map came before the list's warm began
  assert.equal(await late.warm(), true);
});

// a WebAssembly that compiles any response into a module named by its call, and instantiates a module into an instance
function compilingWasm({ badCompile = false, badInstance = false } = {}) {
  const w = { compiled: 0, instantiated: [] };
  w.compileStreaming = async (r) => { await (await r).arrayBuffer(); if (badCompile) throw new TypeError('wrong content type'); return `module${++w.compiled}`; };
  w.instantiate = async (m, imports) => { w.instantiated.push([m, imports]); if (badInstance) throw new WebAssembly.LinkError('import'); return m instanceof Object ? { instance: 'i2', module: 'm2' } : `instance of ${m}`; };
  w.instantiateStreaming = async () => ({ instance: 'i', module: 'm' });
  return w;
}

test('a warm prefetch compiles the wasm it got while the page downloads the rest, from the network and from the cache', async () => {
  const { warmCopy } = createRequire(import.meta.url)('./wasm_cache.js');
  const caches = fakeCaches();
  const w = compilingWasm();
  const net = fakeNetwork();
  const first = await warmCopy({ caches, fetch: net, dir: '', sha: SHA, subtle: crypto.subtle, estimate: roomy, wasm: w });
  assert.equal(first.module, 'module1');
  assert.equal(await first.stored, true);   // the network's copy is kept all the same
  const second = await warmCopy({ caches, fetch: net, dir: '', sha: SHA, subtle: crypto.subtle, estimate: roomy, wasm: w });
  assert.equal(second.module, 'module2');
  assert.deepEqual(await bytesOf(second.response), [...BYTES]);   // the cached copy stays for a fallback
  assert.equal(net.calls, 1);
  const failing = await warmCopy({ caches: fakeCaches(), fetch: fakeNetwork(), dir: '', sha: SHA, subtle: crypto.subtle, estimate: roomy, wasm: compilingWasm({ badCompile: true }) });
  assert.equal(failing.module, null);   // the game compiles it itself, as before
});

test('the hook instantiates a module compiled ahead without fetching or compiling, and falls back to the copy when that fails', async () => {
  const w = compilingWasm();
  const net = fakeNetwork();
  const got = [];
  const logs = [];
  wasmHook({ response: null, module: 'module1', fetchWasm: net, evict: async () => {}, log: (m) => logs.push(m), wasm: w, onAbort: () => got.push('abort') })({ env: 1 }, (i, m) => got.push([i, m]));
  await settle();
  assert.deepEqual(got, [['instance of module1', 'module1']]);
  assert.deepEqual(w.instantiated, [['module1', { env: 1 }]]);
  assert.equal(net.calls, 0);
  assert.ok(logs.some((l) => /compiled while the page downloaded/.test(l)));
  const bad = compilingWasm({ badInstance: true });
  const got2 = [];
  wasmHook({ response: wasmResponse(), module: 'module1', fetchWasm: fakeNetwork(), evict: async () => {}, log: () => {}, wasm: bad, onAbort: () => got2.push('abort') })({}, (i, m) => got2.push([i, m]));
  await settle();
  assert.deepEqual(got2, [['i', 'm']]);   // the cached copy, compiled the old way
});

test('a warm the match does not use lets go of its compiled module and copy, finished or not', async () => {
  const { releaseCopy } = createRequire(import.meta.url)('./wasm_cache.js');
  const w = onceWarm(async () => ({ response: 'copy', module: 'module1', sha: SHA }));
  const done = await w.warm();
  assert.equal(done.module, 'module1');
  w.cancel();   // the match plays the other build
  assert.equal((await w.warm()).module, null);
  assert.equal((await w.warm()).response, null);
  const plain = { response: 'copy', module: 'module2', sha: SHA };
  releaseCopy(plain);   // the 64 MB build's warm, for a big-map match
  assert.deepEqual(plain, { response: null, module: null, sha: SHA });
});

test('a module compiled from the network that will not instantiate fetches again without evicting the cache\'s good copy', async () => {
  const w = compilingWasm({ badInstance: true });
  const net = fakeNetwork();
  let evicted = 0;
  const got = [];
  wasmHook({ response: null, module: 'module1', fetchWasm: net, evict: async () => { evicted++; }, log: () => {}, wasm: w, onAbort: () => got.push('abort') })({}, (i, m) => got.push([i, m]));
  await settle();
  assert.deepEqual(got, [['i', 'm']]);
  assert.equal(evicted, 0);
  assert.equal(net.calls, 1);
});

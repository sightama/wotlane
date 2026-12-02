// ABOUTME: Tests for web/wasm_cache.js with an in-memory Cache API: the game's wasm kept under its content hash so a deploy that did not
// ABOUTME: change it costs no download, wrong or unstorable copies left alone, and older copies dropped. Run: node --test web/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';

const { loadWasm } = createRequire(import.meta.url)('./wasm_cache.js');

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

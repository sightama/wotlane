// ABOUTME: Keeps the game's wasm in the browser's Cache API under its content hash (version.json "wasm"), so a deploy that left the
// ABOUTME: wasm alone costs no download: a build's files have their own addresses, which the HTTP cache cannot tell apart. Page script.
'use strict';

const WASM_CACHE = 'wotlane-wasm';
const wasmKey = (sha) => `https://wotlane.invalid/wasm/${sha}`;

async function sha256Hex(subtle, bytes) {
  return [...new Uint8Array(await subtle.digest('SHA-256', bytes))].map((b) => b.toString(16).padStart(2, '0')).join('');
}

// Stores the response's bytes under the hash when they are the wasm that hash names, and drops the other hashes' copies. Resolves true
// when the copy is kept; every failure (no room, a full or unavailable cache, other bytes) resolves false, as nothing here may fail a load.
async function keepWasm({ cache, response, sha, subtle, estimate }) {
  try {
    const bytes = new Uint8Array(await response.arrayBuffer());
    if (await sha256Hex(subtle, bytes) !== sha) return false;
    if (estimate) {
      const { usage = 0, quota = 0 } = await estimate();
      if (!quota || usage + bytes.length > quota * 0.9) return false;
    }
    await cache.put(wasmKey(sha), new Response(bytes, { status: 200, headers: { 'content-type': 'application/wasm', 'content-length': String(bytes.length) } }));
    for (const request of await cache.keys()) if (request.url !== wasmKey(sha)) await cache.delete(request.url);
    return true;
  } catch (e) {
    return false;
  }
}

// The wasm's response: from the cache when a copy of this hash is there, else from `fetchWasm()` (a network fetch of the build's own
// wotm.wasm), whose bytes are then kept in the background. Resolves { response, source: 'cache' | 'network', stored } where `stored`
// is a promise of whether the network's copy was kept. Throws what `fetchWasm` throws.
async function loadWasm({ caches, fetchWasm, sha, subtle, estimate = null }) {
  let cache = null;
  if (caches && sha && subtle) {
    try {
      cache = await caches.open(WASM_CACHE);
      const hit = await cache.match(wasmKey(sha));
      if (hit) return { response: hit, source: 'cache', stored: Promise.resolve(false) };
    } catch (e) {
      cache = null;
    }
  }
  const response = await fetchWasm();
  const stored = cache && response.ok ? keepWasm({ cache, response: response.clone(), sha, subtle, estimate }) : Promise.resolve(false);
  return { response, source: 'network', stored };
}

if (typeof module !== 'undefined' && module.exports) module.exports = { loadWasm };
else globalThis.wotmWasmCache = { loadWasm };

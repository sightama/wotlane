// ABOUTME: Tests for lib/disc_reads.mjs: the page-side count of the disc cache hits the game workers report, of lost and unreadable
// ABOUTME: disc messages, and the sums of the chunk-file requests by kind, line or HTTP cache, first read or re-read.
import test from 'node:test';
import assert from 'node:assert/strict';
import { traceDiscHits, isChunkFile, chunkRequest, watchChunkRequests, discReadsSummary, discReadsLines } from '../lib/disc_reads.mjs';

const fromText = (fn) => new Function(`return (${fn.toString()})`)();   // in the global scope: a use of a module name throws

// a page global with BroadcastChannel objects that deliver to every other object of the same name, as browsers do
function fakePage() {
  const all = [];
  class BroadcastChannel {
    constructor(name) { this.name = name; this.onmessage = null; this.onmessageerror = null; all.push(this); }
    postMessage(data) { for (const c of all) if (c !== this && c.name === this.name) c.onmessage?.({ data }); }
  }
  // what another realm (a game worker) posts arrives without going through this page's prototype
  const fromWorker = (name, data) => { for (const c of all) if (c.name === name) c.onmessage?.({ data }); };
  const unreadable = (name) => { for (const c of all) if (c.name === name) c.onmessageerror?.({}); };
  return { g: { BroadcastChannel }, fromWorker, unreadable };
}

test('traceDiscHits tells the workers\' hits from the page\'s own', () => {
  const { g, fromWorker } = fakePage();
  fromText(traceDiscHits)(g);
  const page = new g.BroadcastChannel('wotlane-disc');
  page.postMessage({ hit: 100 });
  page.postMessage(5);   // bytes from the network: not a hit
  fromWorker('wotlane-disc', { hit: 2048 });
  fromWorker('wotlane-disc', { hit: 4096 });
  assert.deepEqual(g.__discHits.posted, { n: 1, bytes: 100 });
  assert.deepEqual(g.__discHits.heard, { n: 3, bytes: 6244 });
});

test('traceDiscHits counts messages that come as null and ones the page cannot read, per channel', () => {
  const { g, fromWorker, unreadable } = fakePage();
  fromText(traceDiscHits)(g);
  fromWorker('wotlane-disc-sync', null);   // Chromium's BroadcastChannel with a SharedArrayBuffer
  fromWorker('wotlane-disc-sync', null);
  fromWorker('wotlane-disc-sync', { op: 'put' });
  unreadable('wotlane-disc');
  assert.deepEqual(g.__discHits.nulls, { 'wotlane-disc': 0, 'wotlane-disc-sync': 2 });
  assert.deepEqual(g.__discHits.messageerror, { 'wotlane-disc': 1, 'wotlane-disc-sync': 0 });
});

test('traceDiscHits leaves a page without BroadcastChannel alone', () => {
  const g = {};
  fromText(traceDiscHits)(g);
  assert.deepEqual(g.__discHits.heard, { n: 0, bytes: 0 });
});

test('isChunkFile takes the chunk files only', () => {
  assert.ok(isChunkFile('https://localhost:5/data/ab12cd/778.bin'));
  assert.ok(isChunkFile('https://localhost:5/data/ab12cd/778.bin?retry=3'));
  assert.ok(!isChunkFile('https://localhost:5/data/index.json'));
  assert.ok(!isChunkFile('https://localhost:5/data/ab12cd/manifest.json'));
  assert.ok(!isChunkFile('https://localhost:5/b/wl-1/wotm.wasm'));
});

test('chunkRequest records kind, time and the bytes that crossed the wire', () => {
  const req = (type, sizes) => ({ url: () => 'https://h/data/d/7.bin?retry=1', resourceType: () => type, sizes: async () => sizes });
  return Promise.all([
    chunkRequest(req('xhr', { responseHeadersSize: 308, responseBodySize: 1048591 }), 12).then((r) =>
      assert.deepEqual(r, { file: 'd/7.bin', type: 'xhr', t: 12, transferred: 1048899 })),
    chunkRequest(req('xhr', { responseHeadersSize: 233, responseBodySize: -233 }), 13).then((r) => assert.equal(r.transferred, 0)),
    chunkRequest({ ...req('fetch'), sizes: async () => { throw new Error('gone'); } }, 14).then((r) => assert.equal(r.transferred, null)),
  ]);
});

test('discReadsSummary splits the requests by kind, line or HTTP cache, and first read or re-read', () => {
  const requests = [
    { file: 'd/1.bin', type: 'fetch', t: 1, transferred: 1000 },   // the page's prefetch
    { file: 'd/1.bin', type: 'xhr', t: 5, transferred: 0 },        // a worker re-reads it from the HTTP cache
    { file: 'd/2.bin', type: 'xhr', t: 3, transferred: 900 },      // a worker's first read
    { file: 'd/2.bin', type: 'xhr', t: 9, transferred: 950 },      // a re-read that crossed the line again
    { file: 'd/3.bin', type: 'xhr', t: 10, transferred: null },    // sizes unknown
  ];
  const hits = { posted: { n: 2, bytes: 300 }, heard: { n: 7, bytes: 1300 }, nulls: { 'wotlane-disc-sync': 4 }, messageerror: { 'wotlane-disc': 0 } };
  assert.deepEqual(discReadsSummary(requests, hits), {
    workerHits: { n: 5, bytes: 1000 },
    pageHits: { n: 2, bytes: 300 },
    nulls: { 'wotlane-disc-sync': 4 },
    messageerror: { 'wotlane-disc': 0 },
    xhr: { first: { line: 1, cache: 0, unknown: 1, lineBytes: 900 }, again: { line: 1, cache: 1, unknown: 0, lineBytes: 950 } },
    fetch: { first: { line: 1, cache: 0, unknown: 0, lineBytes: 1000 }, again: { line: 0, cache: 0, unknown: 0, lineBytes: 0 } },
  });
});

test('discReadsSummary without the page\'s counts gives null hits', () => {
  const s = discReadsSummary([], null);
  assert.equal(s.workerHits, null);
  assert.equal(s.nulls, null);
});

test('watchChunkRequests keeps the chunk files a context finishes, and settled() waits for their sizes', async () => {
  const handlers = {};
  const context = { on: (ev, f) => { handlers[ev] = f; } };
  const watch = watchChunkRequests(context, () => 42);
  const req = (url) => ({ url: () => url, resourceType: () => 'xhr', sizes: () => new Promise((r) => setTimeout(() => r({ responseHeadersSize: 1, responseBodySize: 2 }), 5)) });
  handlers.requestfinished(req('https://h/data/d/1.bin'));
  handlers.requestfinished(req('https://h/b/wl-1/wotm.js'));
  assert.equal(watch.requests.length, 0);
  await watch.settled();
  assert.deepEqual(watch.requests, [{ file: 'd/1.bin', type: 'xhr', t: 42, transferred: 3 }]);
});

test('discReadsLines writes the summary as report lines', () => {
  const g = (line, cache, unknown, lineBytes) => ({ line, cache, unknown, lineBytes });
  const s = {
    workerHits: { n: 5, bytes: 3 << 20 }, pageHits: { n: 2, bytes: 1 << 20 },
    nulls: { 'wotlane-disc': 0, 'wotlane-disc-sync': 4 }, messageerror: { 'wotlane-disc': 1, 'wotlane-disc-sync': 0 },
    xhr: { first: g(3, 0, 0, 3 << 20), again: g(1, 2, 0, 1 << 20) },
    fetch: { first: g(10, 0, 1, 10 << 20), again: g(0, 0, 0, 0) },
  };
  assert.deepEqual(discReadsLines(s), [
    'cache hits: game workers 5 (3.0 MiB), page 2 (1.0 MiB); disc messages that came as null: wotlane-disc 0, wotlane-disc-sync 4; unreadable: wotlane-disc 1, wotlane-disc-sync 0',
    'chunk files, game worker reads (xhr): first 3 line (3.0 MiB), 0 HTTP cache; re-reads 1 line (1.0 MiB), 2 HTTP cache',
    'chunk files, page and helper reads (fetch): first 10 line (10.0 MiB), 0 HTTP cache, 1 unknown; re-reads 0 line (0.0 MiB), 0 HTTP cache',
  ]);
  assert.deepEqual(discReadsLines({ ...s, workerHits: null, nulls: null, messageerror: null, xhr: { first: g(0, 0, 0, 0), again: g(0, 0, 0, 0) } })[0],
    'cache hits: not read (the page was gone)');
});

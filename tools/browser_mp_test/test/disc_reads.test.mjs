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
  const channels = (name) => all.filter((c) => c.name === name).length;   // how many listen on `name`
  return { g: { BroadcastChannel }, fromWorker, unreadable, channels };
}


test('traceDiscHits tells the workers\' hits from the page\'s own', () => {
  const { g, fromWorker } = fakePage();
  fromText(traceDiscHits)({ g });
  const page = new g.BroadcastChannel('wotlane-disc');
  page.postMessage({ hit: 100 });
  page.postMessage(5);   // bytes from the network: not a hit
  fromWorker('wotlane-disc', { hit: 2048 });
  fromWorker('wotlane-disc', { hit: 4096 });
  assert.deepEqual(g.__discHits.posted, { n: 1, bytes: 100 });
  assert.deepEqual(g.__discHits.heard, { n: 3, bytes: 6244 });
});

test('traceDiscHits counts a page post only once it went out', () => {
  const { g } = fakePage();
  g.BroadcastChannel.prototype.postMessage = function () { throw new Error('closed'); };
  fromText(traceDiscHits)({ g });
  assert.throws(() => new g.BroadcastChannel('wotlane-disc').postMessage({ hit: 100 }));
  assert.deepEqual(g.__discHits.posted, { n: 0, bytes: 0 });
});

test('traceDiscHits listens on the helper\'s sync channel only when asked', () => {
  const { g, fromWorker, channels } = fakePage();
  fromText(traceDiscHits)({ g });
  fromWorker('wotlane-disc-sync', null);
  assert.deepEqual(g.__discHits.nulls, { 'wotlane-disc': 0 });
  assert.equal(channels('wotlane-disc-sync'), 0);
});

test('traceDiscHits with sync counts messages that come as null and ones the page cannot read, per channel', () => {
  const { g, fromWorker, unreadable } = fakePage();
  fromText(traceDiscHits)({ g, sync: true });
  fromWorker('wotlane-disc-sync', null);   // Chromium's BroadcastChannel with a SharedArrayBuffer
  fromWorker('wotlane-disc-sync', null);
  fromWorker('wotlane-disc-sync', { op: 'put' });
  unreadable('wotlane-disc');
  assert.deepEqual(g.__discHits.nulls, { 'wotlane-disc': 0, 'wotlane-disc-sync': 2 });
  assert.deepEqual(g.__discHits.messageerror, { 'wotlane-disc': 1, 'wotlane-disc-sync': 0 });
});

test('traceDiscHits leaves a page without BroadcastChannel alone', () => {
  const g = {};
  fromText(traceDiscHits)({ g });
  assert.deepEqual(g.__discHits.heard, { n: 0, bytes: 0 });
});

test('isChunkFile takes the chunk files only', () => {
  assert.ok(isChunkFile('https://localhost:5/data/ab12cd/778.bin'));
  assert.ok(isChunkFile('https://localhost:5/data/ab12cd/778.bin?retry=3'));
  assert.ok(!isChunkFile('https://localhost:5/data/index.json'));
  assert.ok(!isChunkFile('https://localhost:5/data/ab12cd/manifest.json'));
  assert.ok(!isChunkFile('https://localhost:5/b/wl-1/wotm.wasm'));
});

// a Playwright Request stand-in
const fakeRequest = (url, { type = 'xhr', status = 200, sizes = { responseHeadersSize: 1, responseBodySize: 2 }, wait = 0 } = {}) => ({
  url: () => url, resourceType: () => type,
  response: async () => (status === null ? null : { status: () => status }),
  sizes: () => new Promise((ok, no) => setTimeout(() => (sizes ? ok(sizes) : no(new Error('gone'))), wait)),
});

test('chunkRequest records order, kind, times, answer and the bytes that crossed the wire', async () => {
  const at = { seq: 3, start: 10, end: 12 };
  assert.deepEqual(await chunkRequest(fakeRequest('https://h/data/d/7.bin?retry=1', { sizes: { responseHeadersSize: 308, responseBodySize: 1048591 } }), at),
    { seq: 3, file: 'd/7.bin', type: 'xhr', start: 10, end: 12, status: 200, transferred: 1048899 });
  assert.equal((await chunkRequest(fakeRequest('https://h/data/d/7.bin', { sizes: { responseHeadersSize: 233, responseBodySize: -233 } }), at)).transferred, 0);
  assert.equal((await chunkRequest(fakeRequest('https://h/data/d/7.bin', { sizes: null }), at)).transferred, null);
});

test('chunkRequest takes a sum of sizes below 0 as unknown', async () => {
  const r = await chunkRequest(fakeRequest('https://h/data/d/7.bin', { sizes: { responseHeadersSize: 0, responseBodySize: -1 } }), { seq: 1, start: 0, end: 1 });
  assert.equal(r.transferred, null);
});

test('chunkRequest of a failed request has no answer and no size', async () => {
  const r = await chunkRequest(fakeRequest('https://h/data/d/7.bin'), { seq: 1, start: 0, end: 1, failed: true });
  assert.equal(r.status, null);
  assert.equal(r.transferred, null);
});

const R = (seq, file, type, start, end, transferred, status = 200) => ({ seq, file, type, start, end, status, transferred });

test('discReadsSummary splits the requests by kind, line or HTTP cache, and first read or re-read', () => {
  const requests = [
    R(1, 'd/1.bin', 'fetch', 0, 1, 1000),   // the page's prefetch
    R(3, 'd/1.bin', 'xhr', 4, 5, 0),        // a worker re-reads it from the HTTP cache
    R(2, 'd/2.bin', 'xhr', 2, 3, 900),      // a worker's first read
    R(4, 'd/2.bin', 'xhr', 8, 9, 950),      // a re-read that crossed the line again
    R(5, 'd/3.bin', 'xhr', 9, 10, null),    // sizes unknown
  ];
  const hits = { posted: { n: 2, bytes: 300 }, heard: { n: 7, bytes: 1300 }, nulls: { 'wotlane-disc': 0 }, messageerror: { 'wotlane-disc': 0 } };
  const z = { line: 0, cache: 0, unknown: 0, lineBytes: 0 };
  assert.deepEqual(discReadsSummary(requests, hits), {
    workerHits: { n: 5, bytes: 1000 },
    pageHits: { n: 2, bytes: 300 },
    nulls: { 'wotlane-disc': 0 },
    messageerror: { 'wotlane-disc': 0 },
    xhr: { first: { line: 1, cache: 0, unknown: 1, lineBytes: 900 }, overlap: z, again: { line: 1, cache: 1, unknown: 0, lineBytes: 950 }, failed: 0 },
    fetch: { first: { line: 1, cache: 0, unknown: 0, lineBytes: 1000 }, overlap: z, again: z, failed: 0 },
  });
});

test('discReadsSummary orders by start: a read that started first is the first read even when it finished last', () => {
  const s = discReadsSummary([
    R(2, 'd/1.bin', 'xhr', 5, 6, 100),      // started while the prefetch was still coming: an overlap
    R(1, 'd/1.bin', 'fetch', 0, 50, 1000),  // the prefetch, finished last
    R(3, 'd/1.bin', 'xhr', 60, 61, 0),      // after the prefetch finished: a re-read
  ], null);
  assert.equal(s.fetch.first.line, 1);
  assert.equal(s.xhr.first.line, 0);
  assert.equal(s.xhr.overlap.line, 1);
  assert.equal(s.xhr.again.cache, 1);
});

test('discReadsSummary counts failed answers apart, and they do not make a file seen', () => {
  const s = discReadsSummary([
    R(1, 'd/1.bin', 'fetch', 0, 1, 300, 503),
    R(2, 'd/1.bin', 'fetch', 2, 3, null, null),   // the request failed
    R(3, 'd/1.bin', 'xhr', 4, 5, 1000),
  ], null);
  assert.equal(s.fetch.failed, 2);
  assert.equal(s.fetch.first.line + s.fetch.again.line + s.fetch.overlap.line, 0);
  assert.equal(s.xhr.first.line, 1);
});

test('discReadsSummary without the page\'s counts gives null hits', () => {
  const s = discReadsSummary([], null);
  assert.equal(s.workerHits, null);
  assert.equal(s.nulls, null);
});

test('watchChunkRequests numbers the chunk files as they start, and settled() waits for their sizes', async () => {
  const handlers = {};
  const context = { on: (ev, f) => { handlers[ev] = f; } };
  let clock = 0;
  const watch = watchChunkRequests(context, () => ++clock);
  const a = fakeRequest('https://h/data/d/1.bin', { wait: 5 }), b = fakeRequest('https://h/data/d/2.bin', { wait: 1 });
  const other = fakeRequest('https://h/b/wl-1/wotm.js');
  handlers.request(a); handlers.request(other); handlers.request(b);
  handlers.requestfinished(b); handlers.requestfinished(other); handlers.requestfinished(a);
  assert.equal(watch.requests.length, 0);
  await watch.settled();
  const bySeq = [...watch.requests].sort((x, y) => x.seq - y.seq);
  assert.deepEqual(bySeq.map((r) => [r.seq, r.file, r.start, r.end]), [[1, 'd/1.bin', 1, 4], [2, 'd/2.bin', 2, 3]]);
});

test('watchChunkRequests records a failed request, and nothing after settled()', async () => {
  const handlers = {};
  const watch = watchChunkRequests({ on: (ev, f) => { handlers[ev] = f; } }, () => 7);
  const a = fakeRequest('https://h/data/d/1.bin'), b = fakeRequest('https://h/data/d/2.bin');
  handlers.request(a); handlers.request(b);
  handlers.requestfailed(a);
  const done = watch.settled();
  handlers.requestfinished(b);
  handlers.request(fakeRequest('https://h/data/d/3.bin'));
  await done;
  assert.deepEqual(watch.requests.map((r) => [r.file, r.status]), [['d/1.bin', null]]);
});

test('discReadsLines writes the summary as report lines', () => {
  const g = (line, cache, unknown, lineBytes) => ({ line, cache, unknown, lineBytes });
  const z = g(0, 0, 0, 0);
  const s = {
    workerHits: { n: 5, bytes: 3 << 20 }, pageHits: { n: 2, bytes: 1 << 20 },
    nulls: { 'wotlane-disc': 0, 'wotlane-disc-sync': 4 }, messageerror: { 'wotlane-disc': 1, 'wotlane-disc-sync': 0 },
    xhr: { first: g(3, 0, 0, 3 << 20), overlap: g(1, 0, 0, 1 << 20), again: g(1, 2, 0, 1 << 20), failed: 0 },
    fetch: { first: g(10, 0, 1, 10 << 20), overlap: z, again: z, failed: 2 },
  };
  assert.deepEqual(discReadsLines(s, { browser: 'chromium' }), [
    'cache hits: game workers 5 (3.0 MiB), page 2 (1.0 MiB); disc messages that came as null: wotlane-disc 0, wotlane-disc-sync 4; unreadable: wotlane-disc 1, wotlane-disc-sync 0',
    'chunk files, game worker reads (xhr): first 3 line (3.0 MiB), 0 HTTP cache; while an earlier one was still coming 1 line (1.0 MiB), 0 HTTP cache; re-reads 1 line (1.0 MiB), 2 HTTP cache; failed 0',
    'chunk files, page and helper reads (fetch): first 10 line (10.0 MiB), 0 HTTP cache, 1 unknown; while an earlier one was still coming 0 line (0.0 MiB), 0 HTTP cache; re-reads 0 line (0.0 MiB), 0 HTTP cache; failed 2',
  ]);
  assert.deepEqual(discReadsLines({ ...s, workerHits: null, nulls: null, messageerror: null }, { browser: 'chromium' })[0],
    'cache hits: not read (the page was gone)');
  assert.equal(discReadsLines(s, { browser: 'firefox' }).at(-1), 'the line or HTTP cache split is checked in Chromium only: unproven in firefox');
});

// ABOUTME: Tests for lib/disc_trace.mjs: how a page's disc cache trace (stores, cache lookups, the sync helper's gets, pings and puts)
// ABOUTME: sums up per chunk and over the visit. Run with `node --test tools/browser_mp_test/test/`.
import test from 'node:test';
import assert from 'node:assert/strict';
import { discTraceSummary, traceDisc, lobbyAsksAfterBoot, traceWarmer } from '../lib/disc_trace.mjs';

const MiB = 1 << 20;
const key = (file, i) => `https://wotlane.invalid/disc/${encodeURIComponent(file)}/${i}`;
const url = (file) => `https://localhost:9/b/wl-1/data/${file}`;
const fromText = (fn) => new Function(`return (${fn.toString()})`)();   // in the global scope: a use of a module name throws

test('discTraceSummary gives each asked chunk its first store, its cache lookups, the helper gets that cover it and the worker puts', () => {
  const trace = [
    { k: 'match', key: key('game.iso', 780), t: 100, ms: 2, hit: false },   // the boot prefetch looks first and misses
    { k: 'put', key: key('game.iso', 780), t: 900, ms: 5 },
    { k: 'put', key: key('game.iso', 780), t: 950, ms: 5 },   // a second store of the same chunk: the first one counts
    { k: 'put', key: key('SCUS_971.97', 780), t: 300, ms: 1 },   // another file's chunk of the same number is not this one
    { k: 'get', url: url('game.iso'), start: 779 * MiB, end: 781 * MiB, t: 1200, ms: 640, status: 1 },
    { k: 'get', url: url('game.iso'), start: 781 * MiB, end: 782 * MiB, t: 1300, ms: 3, status: 2 },
    { k: 'wput', url: url('game.iso'), start: 781 * MiB, len: MiB, t: 1500 },
    { k: 'match', key: key('game.iso', 780), t: 2000, ms: 1, hit: true },
  ];
  const s = discTraceSummary(trace, { file: 'game.iso', chunks: [780, 781, 782] });
  assert.deepEqual(s.chunks[780], {
    stored: 900,
    lookups: [{ t: 100, ms: 2, hit: false }, { t: 2000, ms: 1, hit: true }],
    gets: [{ t: 1200, ms: 640, status: 'hit' }],
    workerPuts: [],
  });
  assert.deepEqual(s.chunks[781], { stored: null, lookups: [], gets: [{ t: 1300, ms: 3, status: 'miss' }], workerPuts: [1500] });
  assert.deepEqual(s.chunks[782], { stored: null, lookups: [], gets: [], workerPuts: [] });
});

test('discTraceSummary counts the helper gets by answer, the slowest hit and the pings left unanswered', () => {
  const trace = [
    { k: 'get', url: url('game.iso'), start: 0, end: MiB, t: 10, ms: 420, status: 1 },
    { k: 'get', url: url('game.iso'), start: MiB, end: 2 * MiB, t: 20, ms: 30, status: 1 },
    { k: 'get', url: url('game.iso'), start: 2 * MiB, end: 3 * MiB, t: 30, ms: 2, status: 2 },
    { k: 'get', url: url('game.iso'), start: 3 * MiB, end: 4 * MiB, t: 40, ms: null, status: 0 },   // never answered while the page watched
    { k: 'get', url: url('game.iso'), start: 4 * MiB, end: 5 * MiB, t: 45, ms: 900, status: -1 },   // answered, but which answer is not known
    { k: 'ping', t: 5, ms: 1, ok: true },
    { k: 'ping', t: 50, ms: null, ok: false },
  ];
  assert.deepEqual(discTraceSummary(trace, { file: 'game.iso', chunks: [] }).helper, {
    hits: 2, misses: 1, unanswered: 1, unknown: 1, hitMs: 450, slowestHitMs: 420, pings: 2, pingsUnanswered: [50],
  });
});

test('traceDisc records the page cache stores and lookups and the sync channel gets with their answer and time', async () => {
  const listeners = [];
  class FakeChannel {
    constructor(name) { this.name = name; listeners.push(this); }
  }
  let clock = 0;
  const store = new Map();
  class FakeCache {
    async match(k) { clock += 4; return store.get(String(k)) ?? undefined; }
    async put(k, v) { clock += 7; store.set(String(k), v); }
  }
  const g = { BroadcastChannel: FakeChannel, Cache: FakeCache, performance: { now: () => clock }, Atomics, setTimeout };
  fromText(traceDisc)(g);   // as addInitScript runs it: its own text only, nothing of this module
  const c = new FakeCache();
  await c.match(key('game.iso', 5));
  await c.put(key('game.iso', 5), 'bytes');
  await c.match(key('game.iso', 5));
  await c.match('https://localhost:9/other');   // not a disc chunk: left out
  const sync = listeners.find((l) => l.name === 'wotlane-disc-sync');
  const sab = new SharedArrayBuffer(16);
  clock = 100;
  sync.onmessage({ data: { op: 'get', url: url('game.iso'), start: 0, end: MiB, sab } });
  clock = 160;
  const ctl = new Int32Array(sab, 0, 2);
  Atomics.store(ctl, 0, 1);
  Atomics.notify(ctl, 0);
  sync.onmessage({ data: { op: 'put', url: url('game.iso'), start: MiB, bytes: new Uint8Array(8) } });
  await new Promise((r) => setTimeout(r, 30));
  assert.deepEqual(g.__discTrace, [
    { k: 'match', key: key('game.iso', 5), t: 0, ms: 4, hit: false },
    { k: 'put', key: key('game.iso', 5), t: 4, ms: 7 },
    { k: 'match', key: key('game.iso', 5), t: 11, ms: 4, hit: true },
    { k: 'wput', url: url('game.iso'), start: MiB, len: 8, t: 160 },
    { k: 'get', url: url('game.iso'), start: 0, end: MiB, t: 100, ms: 60, status: 1 },
  ]);
});

test('lobbyAsksAfterBoot counts the lobby asks after the boot\'s that would start over the fetch (a new key), until stop or cancel', () => {
  const m1 = [{ monster: 1, skin: '' }], m2 = [{ monster: 1, skin: '' }, { monster: 2, skin: '' }];
  const calls = [
    { op: 'want', t: 10, stage: '1', members: m1, waitMs: null, opts: {} },   // the lobby before the boot: not counted
    { op: 'want', t: 20, stage: '1', members: m2, waitMs: 0, opts: { music: false } },   // the boot's ask
    { op: 'want', t: 30, stage: '1', members: m1, waitMs: null, opts: { bots: 0 } },   // WORLD while loading: a new key
    { op: 'want', t: 31, stage: '1', members: m1, waitMs: null, opts: { bots: 0 } },   // the same again: one start, not two
    { op: 'want', t: 40, stage: '1', members: m2, waitMs: null, opts: {} },   // MEMBERS: a new key again
    { op: 'stop', t: 50 },
    { op: 'want', t: 60, stage: '2', members: m1, waitMs: null, opts: {} },   // after the stop: not counted
  ];
  assert.deepEqual(lobbyAsksAfterBoot(calls), { bootAt: 20, count: 2, at: [30, 40], endAt: 50 });
  assert.deepEqual(lobbyAsksAfterBoot(calls.slice(0, 1)), { bootAt: null, count: 0, at: [], endAt: null });
});

test('traceWarmer records the page warmer\'s asks, stops and cancels once the page sets it, and they still reach it', () => {
  const g = { performance: { now: () => 7 } };
  fromText(traceWarmer)(g);
  const seen = [];
  g.wotmMatchPrefetch = { warmer: { want: (...a) => seen.push(['want', ...a]), stop: () => seen.push(['stop']), cancel: () => seen.push(['cancel']) }, other: 1 };
  g.wotmMatchPrefetch.warmer.want('3', [{ monster: 2, skin: 'x', name: 'A' }], 0, { music: false });
  g.wotmMatchPrefetch.warmer.want('3', []);
  g.wotmMatchPrefetch.warmer.stop();
  assert.equal(g.wotmMatchPrefetch.other, 1);
  assert.equal(seen.length, 3);
  assert.deepEqual(g.__warmerTrace, [
    { op: 'want', t: 7, stage: '3', members: [{ monster: 2, skin: 'x' }], waitMs: 0, opts: { music: false } },
    { op: 'want', t: 7, stage: '3', members: [], waitMs: null, opts: {} },
    { op: 'stop', t: 7 },
  ]);
});

test('traceDisc marks a get unknown when its answer is read after a newer get came (the worker reuses its buffer), with the time as a bound', async () => {
  const channels = [];
  let clock = 0;
  const g = { BroadcastChannel: class { constructor(name) { this.name = name; channels.push(this); } }, performance: { now: () => clock }, setTimeout };
  fromText(traceDisc)(g);
  const sync = channels.find((c) => c.name === 'wotlane-disc-sync');
  const sab = new SharedArrayBuffer(16), ctl = new Int32Array(sab, 0, 2);
  clock = 100;
  sync.onmessage({ data: { op: 'get', url: url('game.iso'), start: 0, end: MiB, sab } });
  clock = 150;
  Atomics.store(ctl, 0, 1);   // the helper answers a hit
  Atomics.notify(ctl, 0);
  Atomics.store(ctl, 0, 0);   // the worker takes it and asks again on the same buffer before the page looks
  clock = 151;
  sync.onmessage({ data: { op: 'get', url: url('game.iso'), start: MiB, end: 2 * MiB, sab } });
  clock = 160;
  await new Promise((r) => setTimeout(r, 10));
  clock = 170;
  Atomics.store(ctl, 0, 2);
  Atomics.notify(ctl, 0);
  await new Promise((r) => setTimeout(r, 10));
  assert.deepEqual(g.__discTrace.map(({ start, t, ms, status }) => ({ start, t, ms, status })), [
    { start: 0, t: 100, ms: 60, status: -1 },
    { start: MiB, t: 151, ms: 19, status: 2 },
  ]);
});

test('traceDisc takes Atomics.waitAsync answering at once (the time ran out or the value moved) without throwing', async () => {
  const channels = [];
  const g = { BroadcastChannel: class { constructor(name) { this.name = name; channels.push(this); } }, performance: { now: () => 5 }, setTimeout };
  fromText(traceDisc)(g, { answerWaitMs: 0 });
  channels.find((c) => c.name === 'wotlane-disc-sync').onmessage({ data: { op: 'get', url: url('game.iso'), start: 0, end: MiB, sab: new SharedArrayBuffer(16) } });
  await new Promise((r) => setTimeout(r, 10));
  assert.deepEqual(g.__discTrace.map(({ ms, status }) => ({ ms, status })), [{ ms: null, status: 0 }]);
});

test('traceDisc marks a get unknown when its buffer already holds the newer get\'s answer by the time the page reads it', async () => {
  const channels = [];
  let clock = 0;
  const g = { BroadcastChannel: class { constructor(name) { this.name = name; channels.push(this); } }, performance: { now: () => clock }, setTimeout };
  fromText(traceDisc)(g);
  const sync = channels.find((c) => c.name === 'wotlane-disc-sync');
  const sab = new SharedArrayBuffer(16), ctl = new Int32Array(sab, 0, 2);
  clock = 100;
  sync.onmessage({ data: { op: 'get', url: url('game.iso'), start: 0, end: MiB, sab } });
  clock = 150;
  Atomics.store(ctl, 0, 1);   // a hit for the first get
  Atomics.notify(ctl, 0);
  Atomics.store(ctl, 0, 0);   // the worker takes it and asks again
  clock = 151;
  sync.onmessage({ data: { op: 'get', url: url('game.iso'), start: MiB, end: 2 * MiB, sab } });
  clock = 155;
  Atomics.store(ctl, 0, 2);   // the helper answers the second (a miss) before the page reads the first one's answer
  Atomics.notify(ctl, 0);
  clock = 160;
  await new Promise((r) => setTimeout(r, 10));
  assert.deepEqual(g.__discTrace.map(({ start, status }) => ({ start, status })), [{ start: 0, status: -1 }, { start: MiB, status: 2 }]);
});

test('traceDisc marks a get unknown when both gets on one buffer were asked and answered before the page heard the first', async () => {
  const channels = [];
  let clock = 0;
  const g = { BroadcastChannel: class { constructor(name) { this.name = name; channels.push(this); } }, performance: { now: () => clock }, setTimeout };
  fromText(traceDisc)(g);
  const sync = channels.find((c) => c.name === 'wotlane-disc-sync');
  const sab = new SharedArrayBuffer(16), ctl = new Int32Array(sab, 0, 2);
  Atomics.store(ctl, 0, 2);   // the second get's answer is in already; both messages wait in the page's queue
  clock = 300;
  sync.onmessage({ data: { op: 'get', url: url('game.iso'), start: 0, end: MiB, sab } });
  sync.onmessage({ data: { op: 'get', url: url('game.iso'), start: MiB, end: 2 * MiB, sab } });   // the queued one, before any timer
  await new Promise((r) => setTimeout(r, 10));
  assert.deepEqual(g.__discTrace.map(({ start, status }) => ({ start, status })), [{ start: 0, status: -1 }, { start: MiB, status: 2 }]);
});

// ABOUTME: Tests for web/auto_sync.js: the quiet moment after a reason to sync, one sync at a time, the growing wait after failures, the
// ABOUTME: immediate sync when the page is hidden or closed, and the "Saves synced ... ago" status line. Run: node --test web/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { autoSync, syncedText, QUIET_MS, FIRST_RETRY_MS, MAX_RETRY_MS } from './auto_sync.js';

// a clock the test moves by hand: timers fire in time order as it passes them
class Clock {
  constructor() { this.t = 0; this.next = 1; this.due = new Map(); }
  now() { return this.t; }
  setTimeout(fn, ms) { const id = this.next++; this.due.set(id, { at: this.t + ms, fn }); return id; }
  clearTimeout(id) { this.due.delete(id); }
  async advance(ms) {
    const end = this.t + ms;
    for (;;) {
      await settle();
      const [id, first] = [...this.due].sort((a, b) => a[1].at - b[1].at)[0] ?? [];
      if (!first || first.at > end) break;
      this.due.delete(id);
      this.t = first.at;
      first.fn();
      await settle();
    }
    this.t = end;
    await settle();
  }
}
const settle = () => new Promise((r) => setImmediate(r));

// a sync the test finishes by hand: `results` answers each run in turn (true: it worked), or `hold` keeps it running until `release()`
function syncs(clock, { results = [], hold = false } = {}) {
  const s = { starts: [], release: null };
  s.run = () => {
    s.starts.push(clock.now());
    if (hold) return new Promise((r) => { s.release = () => r(true); });
    const ok = results.length ? results.shift() : true;
    return ok instanceof Error ? Promise.reject(ok) : Promise.resolve(ok);
  };
  return s;
}
const make = (clock, s) => autoSync({ run: s.run, timers: clock });

test('a reason to sync waits for a quiet moment, and more reasons meanwhile make one sync', async () => {
  const clock = new Clock();
  const s = syncs(clock);
  const auto = make(clock, s);
  auto.request();
  await clock.advance(QUIET_MS - 1);
  auto.request();
  auto.request();
  await clock.advance(QUIET_MS - 1);
  assert.deepEqual(s.starts, []);
  await clock.advance(1);
  assert.deepEqual(s.starts, [2 * QUIET_MS - 1]);
  await clock.advance(10 * QUIET_MS);
  assert.equal(s.starts.length, 1);
});

test('a reason during a sync makes one more sync after it, never two at once', async () => {
  const clock = new Clock();
  const s = syncs(clock, { hold: true });
  const auto = make(clock, s);
  auto.flush();
  await settle();
  assert.equal(s.starts.length, 1);
  auto.request();
  auto.flush();
  await clock.advance(10 * QUIET_MS);
  assert.equal(s.starts.length, 1, 'a second sync started while the first ran');
  s.release();
  await settle();
  await clock.advance(QUIET_MS);
  assert.equal(s.starts.length, 2);
  s.release();
  await clock.advance(10 * QUIET_MS);
  assert.equal(s.starts.length, 2);
});

test('flush syncs at once, without the quiet moment', async () => {
  const clock = new Clock();
  const s = syncs(clock);
  const auto = make(clock, s);
  auto.request();
  auto.flush();
  await settle();
  assert.deepEqual(s.starts, [0]);
  await clock.advance(10 * QUIET_MS);
  assert.equal(s.starts.length, 1, 'the request flush answered ran again');
});

test('a failed sync tries again later, each wait twice the last up to the cap, and a success starts over', async () => {
  const clock = new Clock();
  const fails = 12;
  const s = syncs(clock, { results: [...Array(fails).fill(false), true, false] });
  const auto = make(clock, s);
  auto.flush();
  await clock.advance(fails * MAX_RETRY_MS);
  const waits = s.starts.slice(1).map((t, i) => t - s.starts[i]);
  const expected = Array.from({ length: fails }, (_, i) => Math.min(FIRST_RETRY_MS * 2 ** i, MAX_RETRY_MS));
  assert.deepEqual(waits.slice(0, fails), expected);
  assert.equal(s.starts.length, fails + 1, 'it kept trying after a success');
  auto.flush();
  await settle();
  await clock.advance(FIRST_RETRY_MS);
  const last = s.starts.slice(-2);
  assert.equal(last[1] - last[0], FIRST_RETRY_MS, 'the wait did not start over after a success');
});

test('a sync that throws counts as failed', async () => {
  const clock = new Clock();
  const s = syncs(clock, { results: [new Error('offline')] });
  const auto = make(clock, s);
  auto.flush();
  await clock.advance(FIRST_RETRY_MS);
  assert.deepEqual(s.starts, [0, FIRST_RETRY_MS]);
});

test('while waiting after a failure, a reason or a flush does not sync any sooner', async () => {
  const clock = new Clock();
  const s = syncs(clock, { results: [false] });
  const auto = make(clock, s);
  auto.flush();
  await clock.advance(QUIET_MS);
  auto.request();
  auto.flush();
  await clock.advance(FIRST_RETRY_MS - QUIET_MS - 1);
  assert.equal(s.starts.length, 1);
  await clock.advance(1);
  assert.equal(s.starts.length, 2);
});

test('the status line says how long ago the saves were synced', () => {
  const at = Date.UTC(2026, 11, 7, 12, 0, 0);
  assert.equal(syncedText(null, at), '');
  assert.equal(syncedText(at, at), 'Saves synced just now.');
  assert.equal(syncedText(at, at + 59_000), 'Saves synced just now.');
  assert.equal(syncedText(at, at + 60_000), 'Saves synced 1 min ago.');
  assert.equal(syncedText(at, at + 2 * 60_000 + 30_000), 'Saves synced 2 min ago.');
  assert.equal(syncedText(at, at + 60 * 60_000), 'Saves synced 1 hour ago.');
  assert.equal(syncedText(at, at + 5 * 60 * 60_000), 'Saves synced 5 hours ago.');
  assert.equal(syncedText(at, at + 24 * 60 * 60_000), `Saves synced ${new Date(at).toLocaleString()}.`);
});

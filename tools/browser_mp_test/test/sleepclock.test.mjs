// ABOUTME: Tests for lib/sleepclock.mjs: telling the time a machine slept from the gaps between a timer's ticks, and the note a
// ABOUTME: harness adds to a timeout. Run: node --test tools/browser_mp_test/test/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { SleepGaps, sleepWatch, sleptNote } from '../lib/sleepclock.mjs';

test('ticks a second apart: nothing slept', () => {
  const g = new SleepGaps(0);
  for (let t = 1000; t <= 60000; t += 1000) g.tick(t);
  assert.equal(g.slept(60000), 0);
});

test('a gap of 16 minutes between two ticks is 16 minutes slept', () => {
  const g = new SleepGaps(0);
  g.tick(1000);
  g.tick(1000 + 16 * 60000);
  assert.equal(g.slept(1000 + 16 * 60000), 16 * 60000);
});

test('a gap still open (the harness woke before the next tick) counts too', () => {
  const g = new SleepGaps(0);
  g.tick(1000);
  assert.equal(g.slept(1000 + 600000), 600000);
});

test('a few seconds late under load is not sleep', () => {
  const g = new SleepGaps(0);
  g.tick(1000);
  g.tick(5000);
  g.tick(6000);
  assert.equal(g.slept(6500), 0);
});

test('the gaps of several dark wakes add up', () => {
  const g = new SleepGaps(0);
  g.tick(300000);    // asleep 300 s
  g.tick(302000);    // awake 2 s
  g.tick(1302000);   // asleep 1000 s
  assert.equal(g.slept(1302500), 1300000);
});

test('a stopped watch keeps the time slept up to its stop', async () => {
  const realNow = Date.now;
  let now = realNow();
  Date.now = () => now;
  try {
    const w = sleepWatch();
    w.stop();
    now += 60000;   // awake, but the stopped timer no longer ticks
    assert.equal(w.slept(), 0);
  } finally {
    Date.now = realNow;
  }
});

test('the note names the time slept, and is empty when awake', () => {
  assert.equal(sleptNote({ slept: () => 990000 }), ' (the machine slept 990 s meanwhile: not the page\'s stall)');
  assert.equal(sleptNote({ slept: () => 0 }), '');
});

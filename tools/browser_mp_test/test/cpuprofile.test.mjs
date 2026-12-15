// ABOUTME: Tests for lib/cpuprofile.mjs: a Chrome CPU profile summarized by self time and by total time (the function anywhere on the
// ABOUTME: sampled stack, counted once per sample). Run: node --test tools/browser_mp_test/test/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { selfTop, totalTop } from '../lib/cpuprofile.mjs';

// root > draw > upload, root > draw > draw (recursion), root > (idle); 1 ms per sample
const node = (id, functionName, children = []) => ({ id, callFrame: { functionName, url: 'http://x/wotm.wasm', lineNumber: 0 }, children });
const profile = {
  nodes: [node(1, '(root)', [2, 5]), node(2, 'draw', [3, 4]), node(3, 'upload'), node(4, 'draw'), node(5, '(idle)')],
  samples: [3, 3, 4, 5, 2],
  timeDeltas: [1000, 1000, 1000, 1000, 1000],
};

test('self time: the sampled leaf', () => {
  assert.deepEqual(selfTop(profile).map((r) => [r.fn, r.ms]), [['upload', 2], ['draw', 2], ['(idle)', 1]]);
});

test('total time: every function on the stack once per sample, recursion counted once, the root left out', () => {
  const rows = totalTop(profile);
  assert.deepEqual(rows.map((r) => [r.fn, r.ms]), [['draw', 4], ['upload', 2], ['(idle)', 1]]);
  assert.equal(rows[0].share, 4 / 5);
});

test('an empty profile (CDP leaves samples and timeDeltas out) gives no rows', () => {
  const empty = { nodes: [node(1, '(root)')] };
  assert.deepEqual(selfTop(empty), []);
  assert.deepEqual(totalTop(empty), []);
});

test('samples with no time give a share of 0, not NaN', () => {
  const still = { ...profile, timeDeltas: [0, 0, 0, 0, 0] };
  for (const rows of [selfTop(still), totalTop(still)]) for (const r of rows) assert.equal(r.share, 0);
});

test('a sample whose node is not in the profile is skipped', () => {
  const stray = { ...profile, samples: [3, 99] };
  assert.deepEqual(selfTop(stray).map((r) => [r.fn, r.ms]), [['upload', 1]]);
  assert.deepEqual(totalTop(stray).map((r) => [r.fn, r.ms]).sort(), [['draw', 1], ['upload', 1]]);
});

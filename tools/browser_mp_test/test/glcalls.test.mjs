// ABOUTME: Tests for lib/glcalls.mjs: the synchronous WebGL calls between two snapshots, per redraw, and what a window without a
// ABOUTME: known redraw count reports. Run: node --test tools/browser_mp_test/test/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { glCallsDiff } from '../lib/glcalls.mjs';

const a = { calls: { getParameter: { n: 100, ms: 10 } }, pnames: { VIEWPORT: 20 }, callers: { f: 1 } };
const b = { calls: { getParameter: { n: 700, ms: 40 }, getError: { n: 5, ms: 1 } }, pnames: { VIEWPORT: 80 }, callers: { f: 4, g: 2 } };

test('calls, time and parameter names per redraw, most frequent first', () => {
  const d = glCallsDiff(a, b, 300);
  assert.deepEqual(d.calls.map((c) => [c.method, c.perRedraw, c.msPerRedraw]), [['getParameter', 2, 0.1], ['getError', 5 / 300, 1 / 300]]);
  assert.deepEqual(d.pnames, [['VIEWPORT', 0.2]]);
  assert.deepEqual(d.callers, [['f', 3], ['g', 2]]);
});

test('without a redraw count (NaN, 0) the window reports totals, not NaN', () => {
  for (const redraws of [NaN, 0]) {
    const d = glCallsDiff(a, b, redraws);
    assert.deepEqual(d.calls.map((c) => [c.method, c.perRedraw]), [['getParameter', 600], ['getError', 5]]);
    assert.deepEqual(d.pnames, [['VIEWPORT', 60]]);
  }
});

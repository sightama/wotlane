// ABOUTME: Tests for lib/glcalls.mjs: the synchronous WebGL calls between two snapshots, per redraw, and what a window without a
// ABOUTME: known redraw count reports. Run: node --test tools/browser_mp_test/test/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { glCallsDiff, glCallsInit } from '../lib/glcalls.mjs';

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

// A stand-in WebGL2 context class in a stand-in window: glCallsInit wraps its prototype as it does the browser's
function fakeGl() {
  class WebGL2RenderingContext {
    getParameter() { return 0; }
    useProgram() {}
    drawArrays() {}
  }
  WebGL2RenderingContext.VIEWPORT = 0x0BA2;
  globalThis.window = { WebGL2RenderingContext };
  return new WebGL2RenderingContext();
}

test('glCallsInit still takes the caller sampling rate as a number, and has defaults', () => {
  let gl = fakeGl();
  glCallsInit(2);
  for (let i = 0; i < 4; i++) gl.getParameter(0x0BA2);
  assert.equal(window.wotmGlCalls.calls.getParameter.n, 4);
  assert.deepEqual(window.wotmGlCalls.pnames, { VIEWPORT: 4 });
  assert.equal(Object.values(window.wotmGlCalls.callers).reduce((s, n) => s + n, 0), 2);
  gl = fakeGl();
  glCallsInit();
  gl.getParameter(0x0BA2);
  gl.useProgram();
  assert.equal(window.wotmGlCalls.calls.getParameter.n, 1);
  assert.equal(window.wotmGlCalls.calls.useProgram, undefined);
});

test('with all, every method is counted; a sampling rate of 0 records no callers', () => {
  const gl = fakeGl();
  glCallsInit({ all: true, sampleEvery: 0 });
  for (let i = 0; i < 3; i++) { gl.useProgram(); gl.drawArrays(); }
  assert.equal(window.wotmGlCalls.calls.useProgram.n, 3);
  assert.equal(window.wotmGlCalls.calls.drawArrays.n, 3);
  assert.deepEqual(window.wotmGlCalls.callers, {});
});

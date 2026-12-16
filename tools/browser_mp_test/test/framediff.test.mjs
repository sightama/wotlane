// ABOUTME: Tests for lib/framediff.mjs: two raw RGBA frames compared (pixels that differ, over 2 and over 8 levels, the worst channel,
// ABOUTME: the box around them, alpha apart) and a frame written as a PNG. Run: node --test tools/browser_mp_test/test/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { inflateSync } from 'node:zlib';
import { diffRgba, encodePng, parseFrameName } from '../lib/framediff.mjs';

const frame = (w, h, fill = 10) => new Uint8Array(w * h * 4).fill(fill);

test('identical frames: nothing differs', () => {
  const d = diffRgba(frame(4, 3), frame(4, 3), 4, 3);
  assert.deepEqual(d, { pixels: 12, differ: 0, over2: 0, over8: 0, worst: 0, box: null, alphaDiffer: 0 });
});

test('color differences: counts by size, the worst channel and the box; alpha counted apart', () => {
  const a = frame(4, 3), b = frame(4, 3);
  b[(1 * 4 + 2) * 4 + 1] += 5;    // (2, 1) green +5
  b[(2 * 4 + 0) * 4 + 0] -= 9;    // (0, 2) red -9
  b[(0 * 4 + 3) * 4 + 3] += 40;   // (3, 0) alpha only
  const d = diffRgba(a, b, 4, 3);
  assert.deepEqual(d, { pixels: 12, differ: 2, over2: 2, over8: 1, worst: 9, box: { x0: 0, y0: 1, x1: 2, y1: 2 }, alphaDiffer: 1 });
});

test('frames of different sizes are refused', () => {
  assert.throws(() => diffRgba(frame(4, 3), frame(3, 3), 4, 3), /sizes/);
});

test('a PNG: signature, IHDR with the size and 8-bit RGBA, rows unfiltered in IDAT', () => {
  const rgba = Uint8Array.from({ length: 2 * 2 * 4 }, (_, i) => i);
  const png = encodePng(rgba, 2, 2);
  assert.deepEqual([...png.subarray(0, 8)], [137, 80, 78, 71, 13, 10, 26, 10]);
  assert.equal(png.toString('latin1', 12, 16), 'IHDR');
  assert.equal(png.readUInt32BE(16), 2);
  assert.equal(png.readUInt32BE(20), 2);
  assert.deepEqual([...png.subarray(24, 29)], [8, 6, 0, 0, 0]);
  const idat = png.indexOf('IDAT', 0, 'latin1');
  const raw = inflateSync(png.subarray(idat + 4, idat + 4 + png.readUInt32BE(idat - 4)));
  assert.deepEqual([...raw], [0, ...rgba.subarray(0, 8), 0, ...rgba.subarray(8)]);
  assert.equal(png.toString('latin1', png.length - 8, png.length - 4), 'IEND');
});

test('a frame file name: the frame asked, the frame drawn and the size', () => {
  assert.deepEqual(parseFrameName('base_1_600_604_1280x720.rgba'), { prefix: 'base_1', want: 600, frame: 604, w: 1280, h: 720 });
  assert.deepEqual(parseFrameName('frameshot_300_300_844x390.rgba'), { prefix: 'frameshot', want: 300, frame: 300, w: 844, h: 390 });
  assert.equal(parseFrameName('notes.txt'), null);
});

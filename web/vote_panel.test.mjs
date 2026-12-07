// ABOUTME: Tests for web/vote_panel.js freeSpot: where the world vote goes among the touch controls (any size, left handed, buttons moved
// ABOUTME: by hand), against the real layout of web/touch.js. Run: node --test web/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';
import { freeSpot } from './vote_panel.js';
import { micSpot, spotRect, talkSpot } from './voice_keys.js';

const { layoutFor, fitOnScreen, rectOf, unitFor } = createRequire(import.meta.url)('./touch.js');

// the touch controls' rectangles on a vw x vh screen, as touch.js draws them, and the TALK and MIC spots beside them
function controls(vw, vh, { scale = 1, mirror = false, place = {} } = {}) {
  const u = unitFor(vh, scale);
  const voice = [talkSpot(mirror), micSpot(mirror)].map((spot) => spotRect(spot, vw, u)).map((r) => ({ left: r.left, top: r.top, right: r.left + r.width, bottom: r.top + r.height }));
  return [...layoutFor({ mirror, place }).map((item) => rectOf(fitOnScreen(item, vw, vh, u), vw, vh, u)), ...voice];
}
const box = (spot, w, h) => ({ left: spot.left, top: spot.top, right: spot.left + w, bottom: spot.top + h });
const overlaps = (a, b) => a.left < b.right && b.left < a.right && a.top < b.bottom && b.top < a.bottom;
const sides = (vw, w, mirror) => (mirror ? [8, vw - 8 - w] : [vw - 8 - w, 8]);

for (const [name, vw, vh, opts] of [
  ['default 740x360', 740, 360, {}], ['default 932x430', 932, 430, {}], ['left handed 844x390', 844, 390, { mirror: true }],
  ['size 1.2 on 740x360', 740, 360, { scale: 1.2 }], ['size 1.2 left handed on 740x360', 740, 360, { scale: 1.2, mirror: true }],
  ['triangle moved up under R2 on 844x390', 844, 390, { place: { triangle: { x: 2.5, y: 6.7 } } }],
]) {
  test(`the vote finds a spot clear of every touch control and the middle third (${name})`, () => {
    const taken = controls(vw, vh, opts);
    const w = vw / 3 - 16, h = 96;
    const spot = freeSpot(vw, vh, taken, w, h, sides(vw, w, opts.mirror));
    assert.ok(spot, 'no spot found');
    const b = box(spot, w, h);
    assert.ok(b.left >= 0 && b.top >= 0 && b.right <= vw && b.bottom <= vh, JSON.stringify(b));
    assert.ok(b.right <= vw / 3 || b.left >= vw * 2 / 3, `in the middle third: ${JSON.stringify(b)}`);
    for (const c of taken) assert.ok(!overlaps(b, c), `covers ${JSON.stringify(c)}`);
  });
}

test('the face buttons\' side comes first: under R2 on a default phone, under L2 for a left handed one', () => {
  const w = 844 / 3 - 16;
  assert.ok(freeSpot(844, 390, controls(844, 390), w, 96, sides(844, w, false)).left > 844 / 2);
  assert.ok(freeSpot(844, 390, controls(844, 390, { mirror: true }), w, 96, sides(844, w, true)).left < 844 / 2);
});

test('no spot when the panel fits nowhere', () => {
  assert.equal(freeSpot(400, 200, [{ left: 0, top: 0, right: 400, bottom: 100 }], 120, 120, [8, 272]), null);
  assert.equal(freeSpot(400, 200, [], 120, 300, [8]), null);   // taller than the screen
});

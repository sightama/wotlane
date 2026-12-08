// ABOUTME: Tests for web/vote_panel.js freeSpot and votePlace: where the world vote goes among the touch controls (any size, left handed,
// ABOUTME: buttons moved by hand), never on the stick's side, against the real layout of web/touch.js. Run: node --test web/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';
import { freeSpot, votePlace } from './vote_panel.js';
import { voiceButtonRects, voteRooms } from './voice_keys.js';

const { layoutFor, fitOnScreen, rectOf, unitFor, zonesFor } = createRequire(import.meta.url)('./touch.js');

const edges = (r) => ({ left: r.left, top: r.top, right: r.left + r.width, bottom: r.top + r.height });
const stickZone = (vw, vh, mirror) => edges(zonesFor(mirror, vw, vh).stick);
// the touch controls' rectangles on a vw x vh screen, as touch.js draws them, and the places of the TALK, MIC and VOICE buttons among them
// (web/touch_room.js reservedRects does the same from the page)
function controls(vw, vh, { scale = 1, mirror = false, place = {} } = {}) {
  const u = unitFor(vh, scale);
  const drawn = layoutFor({ mirror, place }).map((item) => rectOf(fitOnScreen(item, vw, vh, u), vw, vh, u));
  const taken = [...drawn, stickZone(vw, vh, mirror)];
  const voice = voiceButtonRects({ vw, vh, u, taken, mirror, keep: voteRooms(vw, vh, taken, mirror) });
  return [...drawn, ...Object.values(voice).filter(Boolean)];
}
// what the page measures for each shape of the panel (index.html): a three column grid a third wide, the same with 32px buttons, one slim row
const sizes = (vw) => ({ grid: { w: vw / 3 - 16, h: 96 }, compact: { w: vw / 3 - 16, h: 72 }, strip: { w: 560, h: 26 } });
const overlaps = (a, b) => a.left < b.right && b.left < a.right && a.top < b.bottom && b.top < a.bottom;

const MOVED_TRIANGLE = { triangle: { x: 2.5, y: 6.7 } };
const BOTH_SIDES = { triangle: { x: 2.5, y: 6.7 }, square: { x: 14, y: 3 }, circle: { x: 17, y: 5.5 } };
const cases = [];
for (const [vw, vh] of [[568, 320], [640, 360], [740, 360]]) {
  for (const scale of [1, 1.2]) for (const mirror of [false, true]) cases.push([`${vw}x${vh} size ${scale}${mirror ? ' left handed' : ''}`, vw, vh, { scale, mirror }]);
}
cases.push(['844x390 triangle moved under R2', 844, 390, { place: MOVED_TRIANGLE }], ['844x390 face buttons moved into both sides', 844, 390, { place: BOTH_SIDES }],
  ['844x390 left handed, triangle moved', 844, 390, { mirror: true, place: MOVED_TRIANGLE }]);

for (const [name, vw, vh, opts] of cases) {
  test(`the vote covers no touch control and stays off the stick's side (${name})`, () => {
    const taken = controls(vw, vh, opts), stick = stickZone(vw, vh, !!opts.mirror);
    const p = votePlace(vw, vh, taken, stick, !!opts.mirror, sizes(vw));
    const b = { left: p.left, top: p.top, right: p.left + p.width, bottom: p.top + p.height };
    assert.ok(b.left >= 0 && b.top >= 0 && b.right <= vw && b.bottom <= vh, `off the screen: ${JSON.stringify(b)}`);
    for (const c of taken) assert.ok(!overlaps(b, c), `${p.layout} at ${JSON.stringify(b)} covers ${JSON.stringify(c)}`);
    assert.ok(!overlaps(b, stick), `${p.layout} at ${JSON.stringify(b)} is in the stick zone ${JSON.stringify(stick)}`);
    if (p.layout === 'strip') assert.ok(b.top <= vh / 4, `the strip is not at the top edge: ${JSON.stringify(b)}`);
    else assert.ok(opts.mirror ? b.right <= vw / 3 : b.left >= vw * 2 / 3, `${p.layout} is not in the face buttons' third: ${JSON.stringify(b)}`);
  });
}

test('the grid comes first, then 32px buttons, then the strip at the top edge', () => {
  assert.equal(votePlace(740, 360, controls(740, 360), stickZone(740, 360, false), false, sizes(740)).layout, 'grid');
  const big = { scale: 1.2 };
  assert.equal(votePlace(640, 360, controls(640, 360, big), stickZone(640, 360, false), false, sizes(640)).layout, 'strip');
  // a grid that fits nowhere but its 32px form does
  const tall = { ...sizes(844), grid: { w: 844 / 3 - 16, h: 140 } };
  assert.equal(votePlace(844, 390, controls(844, 390), stickZone(844, 390, false), false, tall).layout, 'compact');
});

test('no spot when the panel fits nowhere', () => {
  assert.equal(freeSpot(400, 200, [{ left: 0, top: 0, right: 400, bottom: 100 }], 120, 120, [8, 272]), null);
  assert.equal(freeSpot(400, 200, [], 120, 300, [8]), null);   // taller than the screen
  assert.equal(freeSpot(400, 200, [{ left: 0, top: 0, right: 400, bottom: 100 }], 120, 40, [8], 50), null);   // only free below maxTop
});

test('the slim row tries its narrowest, 200 pixels, whatever its own width: a 200 pixel gap at the top edge takes it', () => {
  const vw = 932, vh = 430, h = 28;
  // everything blocked but a gap at y 40 to 68, from 8 pixels in from the face side's edge, 200 pixels wide (and its 4 pixel gaps)
  const taken = [{ left: 0, top: 0, right: vw, bottom: 36 }, { left: 0, top: 36, right: vw - 8 - 200 - 4, bottom: vh }, { left: 0, top: 72, right: vw, bottom: vh }];
  const p = votePlace(vw, vh, taken, { left: 0, top: vh, right: 1, bottom: vh + 1 }, false, { grid: { w: 300, h: 96 }, compact: { w: 300, h: 72 }, strip: { w: 549, h } });
  assert.deepEqual([p.layout, p.left, p.top, p.width], ['strip', vw - 8 - 200, 40, 200]);
});

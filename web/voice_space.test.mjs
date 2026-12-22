// ABOUTME: Tests for web/voice_space.js: the proximity gain law, the hearing gate's hysteresis, left and right from the camera, the
// ABOUTME: consistent read of the game's position cells, and the per-player mix. Run: node --test web/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { CELLS, DEFAULT_SPACE, HearGate, distance, panFor, proximityGain, readPositions, voiceMix } from './voice_space.js';

const near = 100, far = 1000, hysteresis = 100;
const space = { near, far, hysteresis, proximity: true };

test('distance is the straight line between two positions', () => {
  assert.equal(distance([0, 0, 0], [3, 4, 0]), 5);
  assert.equal(distance([1, 1, 1], [1, 1, 1]), 0);
});

test('proximityGain is full up to near, falls as near/d, and is cut at far', () => {
  assert.equal(proximityGain(0, space), 1);
  assert.equal(proximityGain(near, space), 1);
  assert.equal(proximityGain(200, space), 0.5);
  assert.equal(proximityGain(500, space), 0.2);
  assert.equal(proximityGain(far, space), 0);
  assert.equal(proximityGain(5000, space), 0);
  assert.equal(proximityGain(5000, { ...space, proximity: false }), 1);   // a party line: flat volume
});

test('the default radii are 2, 15 and 1 monster heights (a monster is 96 units tall, measured in a world fight)', () => {
  assert.deepEqual({ ...DEFAULT_SPACE }, { near: 192, far: 1440, hysteresis: 96, proximity: true });
  assert.ok(DEFAULT_SPACE.near > 0 && DEFAULT_SPACE.near < DEFAULT_SPACE.far);
  assert.ok(DEFAULT_SPACE.hysteresis > 0 && DEFAULT_SPACE.hysteresis < DEFAULT_SPACE.far - DEFAULT_SPACE.near);
  assert.equal(DEFAULT_SPACE.proximity, true);
});

test('HearGate stops hearing past far and starts again only inside far minus the hysteresis', () => {
  const g = new HearGate();
  assert.equal(g.update(500, space), true);
  assert.equal(g.update(999, space), true);
  assert.equal(g.update(1001, space), false);
  assert.equal(g.update(950, space), false);   // dancing at the edge does not flap the stream
  assert.equal(g.update(899, space), true);
  assert.equal(g.update(5000, { ...space, proximity: false }), true);   // proximity off: always heard
});

test('panFor puts a voice right of the camera on the right, left on the left, ahead in the middle', () => {
  const cam = { ok: true, pos: [0, 0, 0], fwd: [0, 1, 0], up: [0, 0, 1], right: [-1, 0, 0] };
  assert.equal(panFor([-10, 0, 0], cam), 1);
  assert.equal(panFor([10, 0, 0], cam), -1);
  assert.equal(panFor([0, 10, 0], cam), 0);
  assert.ok(Math.abs(panFor([-10, 10, 0], cam) - Math.SQRT1_2) < 1e-9);
  assert.equal(panFor([-10, 0, 0], { ...cam, right: [0, 0, 0] }), 0);   // no right known: centered
  assert.equal(panFor([0, 0, 0], cam), 0);   // on the camera itself
});

// cells as the game publishes them (native/wotm_voicepos.hpp)
function cellsFor({ seq = 2, count = 2, slots = [[0, 0, 0], [300, 400, 0]], cam = { ok: 1, pos: [0, -50, 20], fwd: [0, 1, 0], up: [0, 0, 1], right: [1, 0, 0] } } = {}) {
  const c = new Array(CELLS.total).fill(0);
  c[CELLS.seq] = seq;
  c[CELLS.slots] = count;
  slots.forEach((p, i) => {
    if (!p) return;
    c[CELLS.has + i] = 1;
    p.forEach((v, k) => { c[CELLS.pos + 3 * i + k] = v; });
  });
  c[CELLS.camOk] = cam.ok;
  for (let k = 0; k < 3; ++k) {
    c[CELLS.camPos + k] = cam.pos[k];
    c[CELLS.camFwd + k] = cam.fwd[k];
    c[CELLS.camUp + k] = cam.up[k];
    c[CELLS.camRight + k] = cam.right[k];
  }
  return c;
}

test('the cell layout is the native one', () => {
  assert.deepEqual({ ...CELLS }, { seq: 0, slots: 1, has: 2, pos: 32, camOk: 122, camPos: 123, camFwd: 126, camUp: 129, camRight: 132, height: 135, total: 165 });
});

test('readPositions keeps a read whose sequence number is even and the same before and after', () => {
  const c = cellsFor({ slots: [[1, 2, 3], null, [7, 8, 9]], count: 3 });
  c[CELLS.height + 2] = 110;
  const p = readPositions((i) => c[i]);
  assert.deepEqual(p.slots, [[1, 2, 3], null, [7, 8, 9]]);
  assert.deepEqual(p.heights, [0, 0, 110]);
  assert.deepEqual(p.cam, { ok: true, pos: [0, -50, 20], fwd: [0, 1, 0], up: [0, 0, 1], right: [1, 0, 0] });
  const odd = cellsFor({ seq: 3 });
  assert.equal(readPositions((i) => odd[i]), null);   // being written the whole time: no read
  let calls = 0;
  const moving = cellsFor();
  const torn = (i) => { if (i === CELLS.seq) moving[CELLS.seq] += calls++ === 0 ? 0 : 2; return moving[i]; };
  assert.equal(readPositions(torn, 1), null);   // the game wrote a frame during the read
  assert.equal(readPositions(() => undefined), null);   // no game yet
  const empty = cellsFor({ count: 0, slots: [] });
  assert.equal(readPositions((i) => empty[i]), null);   // menus
});

test('readPositions: a world of 16 seats, the 16th seat\'s position included', () => {
  const slots = Array.from({ length: 16 }, (_, i) => [i, 0, 0]);
  const c = cellsFor({ slots, count: 16 });
  const p = readPositions((i) => c[i]);
  assert.equal(p.slots.length, 16);
  assert.deepEqual(p.slots[15], [15, 0, 0]);
  c[CELLS.slots] = 34;   // a count past the 30 published slots reads 30
  assert.equal(readPositions((i) => c[i]).slots.length, 30);
});

test('readPositions: a big-map world of 30 seats, every seat\'s position and height and the camera read from their own cells', () => {
  const slots = Array.from({ length: 30 }, (_, i) => [100 * i + 1, 100 * i + 2, 100 * i + 3]);
  const cam = { ok: 1, pos: [11, 12, 13], fwd: [21, 22, 23], up: [31, 32, 33], right: [41, 42, 43] };
  const c = cellsFor({ slots, count: 30, cam });
  for (let i = 0; i < 30; ++i) c[CELLS.height + i] = 1000 + i;
  const p = readPositions((i) => c[i]);
  assert.deepEqual(p.slots, slots);
  assert.deepEqual(p.heights, Array.from({ length: 30 }, (_, i) => 1000 + i));
  assert.deepEqual(p.cam, { ok: true, pos: cam.pos, fwd: cam.fwd, up: cam.up, right: cam.right });
});

test('voiceMix: flat with no positions, by distance and side in the fight, and the hearing gate', () => {
  const names = ['Ana', 'Bia', 'Caio'];
  const gates = new Map();
  assert.deepEqual(voiceMix({ positions: null, names, you: 0, space, gates }).get('Bia'), { gain: 1, pan: 0, hear: true });
  const c = cellsFor({ count: 3, slots: [[0, 0, 0], [0, 200, 0], [5000, 0, 0]], cam: { ok: 1, pos: [0, -100, 0], fwd: [0, 1, 0], up: [0, 0, 1], right: [1, 0, 0] } });
  const mix = voiceMix({ positions: readPositions((i) => c[i]), names, you: 0, space, gates });
  assert.deepEqual(mix.get('Bia'), { gain: 0.5, pan: 0, hear: true });
  assert.deepEqual(mix.get('Caio'), { gain: 0, pan: mix.get('Caio').pan, hear: false });
  assert.ok(mix.get('Caio').pan > 0.99);
  assert.equal(mix.has('Ana'), false);   // never yourself
  // a member not in the fight (no seat, or a seat with no monster yet) is heard flat, as in the lobby
  const later = voiceMix({ positions: readPositions((i) => c[i]), names: [...names, 'Duda'], you: 0, space, gates });
  assert.deepEqual(later.get('Duda'), { gain: 1, pan: 0, hear: true });
  const noMonster = cellsFor({ count: 2, slots: [null, [0, 200, 0]] });
  assert.deepEqual(voiceMix({ positions: readPositions((i) => noMonster[i]), names, you: 0, space, gates: new Map() }).get('Bia'), { gain: 1, pan: 0, hear: true });
});

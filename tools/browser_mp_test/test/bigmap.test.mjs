// ABOUTME: Tests for lib/bigmap.mjs: telling, from a wotm_server log, that a world left its big-map city because no fighter there could
// ABOUTME: play it, apart from the ordinary end-of-fight rotation that reaches the same next city; and the copy's CPU per thread. Run: node --test test/
import test from 'node:test';
import assert from 'node:assert/strict';
import { movedOffBigMap, threadMsPerFrame } from '../lib/bigmap.mjs';

const ordinary = '[server] lobby WRLD: the fight on stage 1 is over; the world moves to stage 4\n';
const leftAlone = '[server] lobby WRLD: no fighter left can play the big map on stage 1: the world rotates now\n' + ordinary;
const atAdmission = '[server] lobby WRLD: stage 1 is a big map nobody here can play; the world moves to stage 4\n';

test('the ordinary end-of-fight rotation is not a move off the big map', () => {
  assert.equal(movedOffBigMap(ordinary, '1', '4'), false);
});

test("a fight left with no 128 MB fighter rotates off the big map", () => {
  assert.equal(movedOffBigMap(leftAlone, '1', '4'), true);
});

test('a waiting world moves off the big map for a client that cannot play it', () => {
  assert.equal(movedOffBigMap(atAdmission, '1', '4'), true);
});

test('the big-map line must name the stages asked about', () => {
  assert.equal(movedOffBigMap(leftAlone, '1', '9'), false);
  assert.equal(movedOffBigMap(atAdmission.replace('stage 1 is', 'stage 2 is'), '1', '4'), false);
});

test('bigMapRefusal finds the page\'s big-map refusal sentence (web/messages.js), either wording, and nothing else', async () => {
  const { bigMapRefusal } = await import('../lib/bigmap.mjs');
  const ram = 'The world is on a big map that this game can\'t load yet (it needs the 128 MB version). The world moves to another city when nobody can play it: try again in a few minutes.';
  const gl = 'The world is on a big map, and this browser draws without the graphics card, which can\'t keep up with it. Turn on hardware acceleration.';
  assert.equal(bigMapRefusal(`Global world\n${ram}\nName`), ram);
  assert.equal(bigMapRefusal(`x\n${gl}`), gl);
  assert.equal(bigMapRefusal('Joining the world\nA fight is on in the world.'), null);
});

test('judgeJoin: a view that must be refused passes only on the refusal; one that must join needs a first frame, a thin rate, no error', async () => {
  const { judgeJoin } = await import('../lib/bigmap.mjs');
  const joined = { firstFrameS: 6.2, seatFps: { thin: 59.8, thinMin: 57 }, consoleErrors: { count: 0, first: [] } };
  const refused = { refused: 'The world is on a big map that this game can\'t load yet (it needs the 128 MB version).', consoleErrors: { count: 0, first: [] } };
  assert.deepEqual(judgeJoin('refused', refused), { ok: true, why: 'refused: The world is on a big map that this game can\'t load yet (it needs the 128 MB version).' });
  assert.deepEqual(judgeJoin('refused', joined), { ok: false, why: 'joined (first frame 6.2 s) where it must be refused' });
  assert.deepEqual(judgeJoin('joined', joined), { ok: true, why: 'first frame 6.2 s, thin 59.8 fps (min 57)' });
  assert.deepEqual(judgeJoin('joined', refused), { ok: false, why: `refused: ${refused.refused}` });
  assert.deepEqual(judgeJoin('joined', { ...joined, seatFps: { thin: 0, thinMin: null } }), { ok: false, why: 'first frame 6.2 s, but no thin frame rate (it never drew the stream)' });
  assert.deepEqual(judgeJoin('joined', { error: 'P1 drew no frame in 300 s', consoleErrors: { count: 0, first: [] } }), { ok: false, why: 'P1 drew no frame in 300 s' });
  assert.deepEqual(judgeJoin('joined', { ...joined, consoleErrors: { count: 2, first: ['TypeError: x (http://h/a.js)'] } }),
    { ok: false, why: 'first frame 6.2 s, thin 59.8 fps (min 57); 2 console error(s), first: TypeError: x (http://h/a.js)' });
});

test('judgeJoin: a joined phone fails once it ran its own game (promoted, or a game frame rate), desynced or was taken out', async () => {
  const { judgeJoin } = await import('../lib/bigmap.mjs');
  const joined = { firstFrameS: 6.2, seatFps: { thin: 30, thinMin: 28.5, game: null }, consoleErrors: { count: 0, first: [] },
    events: { promoted: 0, demoted: 0, desync: 0, repaired: 0, takenOut: 0 } };
  assert.equal(judgeJoin('joined', joined).ok, true);
  assert.deepEqual(judgeJoin('joined', { ...joined, events: { ...joined.events, promoted: 1 } }),
    { ok: false, why: 'first frame 6.2 s, thin 30 fps (min 28.5), but it left the stream for its own game (promoted 1, game 0 fps)' });
  assert.deepEqual(judgeJoin('joined', { ...joined, seatFps: { ...joined.seatFps, game: 29.7 } }),
    { ok: false, why: 'first frame 6.2 s, thin 30 fps (min 28.5), but it left the stream for its own game (promoted 0, game 29.7 fps)' });
  assert.deepEqual(judgeJoin('joined', { ...joined, events: { ...joined.events, desync: 2 } }),
    { ok: false, why: 'first frame 6.2 s, thin 30 fps (min 28.5), but the server saw 2 desync(s)' });
  assert.deepEqual(judgeJoin('joined', { ...joined, events: { ...joined.events, takenOut: 1 } }),
    { ok: false, why: 'first frame 6.2 s, thin 30 fps (min 28.5), but the server took it out' });
});

test("each thread's CPU per frame, busiest first, every thread kept", () => {
  // 6 threads (the game, the recording thread, 4 chase pool threads), 30 frames: seconds before and after
  const before = [10, 2, 1, 1, 1, 1], after = [10.6, 2.3, 1.06, 1.03, 1.09, 1];
  assert.deepEqual(threadMsPerFrame(before, after, 30), [20, 10, 3, 2, 1, 0]);
});

test('threads that started or ended in the window give no per-thread numbers', () => {
  // ps -M lists threads without ids, by position: a thread more or less shifts every one after it
  assert.equal(threadMsPerFrame([10, 2, 1], [10.6, 2.3], 30), null);
  assert.equal(threadMsPerFrame([10, 2], [10.6, 2.3, 0.1], 30), null);
  // as many threads, but one ended and another started: a time that went down
  assert.equal(threadMsPerFrame([10, 2, 1], [10.6, 0.1, 1.2], 30), null);
  assert.equal(threadMsPerFrame([], [], 30), null);
});

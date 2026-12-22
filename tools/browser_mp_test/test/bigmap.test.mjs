// ABOUTME: Tests for lib/bigmap.mjs: telling, from a wotm_server log, that a world left its big-map city because no fighter there could
// ABOUTME: play it, apart from the ordinary end-of-fight rotation that reaches the same next city; and the copy's CPU per thread. Run: node --test test/
import test from 'node:test';
import assert from 'node:assert/strict';
import { movedOffBigMap, past16FightMonsters, threadMsPerFrame } from '../lib/bigmap.mjs';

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

test('a past-16 fight holds the setting, at most 26 AIs past the game\'s players, never fewer than its seats', () => {
  // wotm_net_server.hpp Server::bigMapFightMonsters
  assert.equal(past16FightMonsters(8, 30), 30);
  assert.equal(past16FightMonsters(2, 30), 28);
  assert.equal(past16FightMonsters(3, 30), 29);
  assert.equal(past16FightMonsters(16, 20), 20);
  assert.equal(past16FightMonsters(2, 17), 17);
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

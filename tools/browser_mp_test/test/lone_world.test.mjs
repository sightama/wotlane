// ABOUTME: Tests for lone_world.mjs's readers: the server log's take-outs, fights and city changes for the lone page, and the page's
// ABOUTME: game frames a second from its periodic diag reports, the reasons it was taken out and the verdict of an arm. Run: node --test tools/browser_mp_test/test/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { armPassed, droppedReasons, inFightAtEnd, pageGfps, serverEvents } from '../lone_world.mjs';

test('serverEvents counts the page\'s take-outs, its fights, the city changes and its arrivals', () => {
  const log = [
    '[server] lobby WRLD: match with 8 player(s) (Lone,CPU2,CPU3,CPU4,CPU5,CPU6,CPU7,CPU8), stage 11, 0 win(s), seed 1, 30 Hz',
    '[server] lobby 0: Lone reached the match (player 1)',
    "[server] lobby WRLD: Lone's game did not run its first fight frame within 20000 ms: taken out",
    '[server] lobby WRLD: Lone is 18.4 s behind the server clock: taken out',
    '[server] lobby WRLD: the fight on stage 11 is over; the world moves to stage 12',
    '[server] lobby WRLD: match with 8 player(s) (Lone,CPU2,CPU3,CPU4,CPU5,CPU6,CPU7,CPU8), stage 12, 0 win(s), seed 2, 30 Hz',
    '[server] lobby 0: Lone reached the match (player 1)',
  ].join('\n');
  const ev = serverEvents(log);
  assert.equal(ev.takenOut.length, 2);
  assert.equal(ev.fights, 2);
  assert.equal(ev.rotations, 1);
  assert.equal(ev.reached, 2);
  assert.deepEqual(serverEvents('[server] lobby WRLD: Other is 6.0 s behind the server clock: taken out'), { takenOut: [], fights: 0, rotations: 0, reached: 0, leftUnconnected: false });
});

test('pageGfps reads the periodic reports of the fight only (frame above 0)', () => {
  const text = [
    '2026-12-26T15:12:16Z src=client lobby=WRLD player=Lone v=1 why=periodic seq=3 fps=53.6 gfps=0.0 frame=0 delay=0',
    '2026-12-26T15:12:22Z src=client lobby=WRLD player=Lone v=1 why=periodic seq=4 fps=25.3 gfps=3.0 frame=16 delay=4',
    '2026-12-26T15:12:27Z src=client lobby=WRLD player=Lone v=1 why=periodic seq=5 fps=14.6 gfps=13.6 frame=86 delay=9',
    '2026-12-26T15:12:27Z src=server lobby=WRLD player=Lone slot=0 gfps=99 frame=5',
  ].join('\n');
  assert.deepEqual(pageGfps(text), [3.0, 13.6]);
});

test('droppedReasons lists why the server took the page out, in order, and nobody else', () => {
  const text = [
    '2026-12-26T15:10:02Z src=server lobby=WRLD event=dropped player=Lone reason=no_first_frame',
    '2026-12-26T15:10:02Z src=server lobby=WRLD event=dropped player=Other reason=behind_clock behind_s=6.0',
    '2026-12-26T15:12:40Z src=server lobby=WRLD event=dropped player=Lone reason=behind_clock behind_s=18.4',
    '2026-12-26T15:12:41Z src=server lobby=WRLD event=left player=Lone frame=0',
  ].join('\n');
  assert.deepEqual(droppedReasons(text), ['no_first_frame', 'behind_clock']);
});

test('armPassed: the old arm must show both take-outs; the new arm none, a city change and a fight at the end', () => {
  const both = ['no_first_frame', 'behind_clock'];
  assert.equal(armPassed({ expect: 'out', reasons: both, rotations: 0, inFight: false }), true);
  assert.equal(armPassed({ expect: 'out', reasons: ['behind_clock'], rotations: 1, inFight: false }), false);
  assert.equal(armPassed({ expect: 'out', reasons: [], rotations: 1, inFight: true }), false);
  assert.equal(armPassed({ expect: 'stay', reasons: [], rotations: 1, inFight: true }), true);
  assert.equal(armPassed({ expect: 'stay', reasons: [], rotations: 0, inFight: true }), false);
  assert.equal(armPassed({ expect: 'stay', reasons: ['lone_gone'], rotations: 1, inFight: true }), false);
});

test('armPassed for a first time visitor: join-out when the seat went before the game connected, join-in when it connected', () => {
  assert.equal(armPassed({ expect: 'join-out', reasons: [], rotations: 0, inFight: false, reached: 0, leftUnconnected: true }), true);
  assert.equal(armPassed({ expect: 'join-out', reasons: [], rotations: 0, inFight: true, reached: 1, leftUnconnected: false }), false);
  assert.equal(armPassed({ expect: 'join-in', reasons: [], rotations: 0, inFight: true, reached: 1, leftUnconnected: false }), true);
  assert.equal(armPassed({ expect: 'join-in', reasons: [], rotations: 0, inFight: false, reached: 0, leftUnconnected: true }), false);
});

test('serverEvents notes a seat that went before its game connected', () => {
  assert.equal(serverEvents('[server] lobby WRLD: Lone left the match (neutral from frame 0)').leftUnconnected, true);
  assert.equal(serverEvents('[server] lobby 0: Lone reached the match (player 1)\n[server] lobby WRLD: Lone left the match (neutral from frame 0)').leftUnconnected, false);
});

test('armPassed self-rejoin: the seat went before the game connected, the page said why, and it reached a fight by itself', () => {
  const said = ['06:58:10 The game took too long to load, so the server let your seat go. It is loaded now: joining the world again.'];
  assert.equal(armPassed({ expect: 'self-rejoin', reasons: [], rotations: 0, inFight: true, reached: 1, leftUnconnected: true, notes: said }), true);
  assert.equal(armPassed({ expect: 'self-rejoin', reasons: [], rotations: 0, inFight: false, reached: 0, leftUnconnected: true, notes: said }), false);
  assert.equal(armPassed({ expect: 'self-rejoin', reasons: [], rotations: 0, inFight: true, reached: 1, leftUnconnected: true, notes: [] }), false);
  assert.equal(armPassed({ expect: 'self-rejoin', reasons: [], rotations: 0, inFight: true, reached: 1, leftUnconnected: false, notes: said }), false);
});

test('inFightAtEnd: the page reached a fight after the last city change and has not left it since', () => {
  const moved = '[server] lobby WRLD: the fight on stage 11 is over; the world moves to stage 4';
  const reached = '[server] lobby 0: Lone reached the match (player 1)';
  const left = '[server] lobby WRLD: Lone left the match (neutral from frame 812)';
  assert.equal(inFightAtEnd([reached, moved, reached].join('\n')), true);
  assert.equal(inFightAtEnd([reached, moved].join('\n')), false);
  assert.equal(inFightAtEnd([moved, reached, left].join('\n')), false);
  assert.equal(inFightAtEnd([moved, reached, left, reached].join('\n')), true);
});

test('armPassed behind: the old server took the page out for falling behind its clock (the second old-server setup)', () => {
  assert.equal(armPassed({ expect: 'behind', reasons: ['behind_clock'], rotations: 0, inFight: false }), true);
  assert.equal(armPassed({ expect: 'behind', reasons: ['no_first_frame'], rotations: 0, inFight: false }), false);
  assert.equal(armPassed({ expect: 'behind', reasons: [], rotations: 1, inFight: true }), false);
});

// ABOUTME: Tests for lib/logs.mjs: the readers of the game's page log (what wotmLog holds) and of wotm_server's log that the
// ABOUTME: browser multiplayer checks judge by. Run: node --test tools/browser_mp_test/test/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import {
  netStart, netStopped, hashes, compareHashes, gameFps, lastWaits, desyncs, padButtons, hasLine, serverLobbyLines, roundsEnded, seatKept, membersStayed,
} from '../lib/logs.mjs';

const log = [
  '3.48s [net] start: player 2 of 4, delay 2 frames, ping 0 ms',
  '9.87s [net] hash of frame 31: 94253ea71aea054b',
  '19.12s [net] hash of frame 543: fc56ea395d6a927a',
  '27.67s [net] hash of frame 1055: 50bff411167fbf40',
  '28.00s [net] frame 1100: 12 waits for the network, 340 ms in total',
  '30.00s [net] frame 1200: 15 waits for the network, 410 ms in total',
].join('\n');

test('netStart reads the local player, the player count and the delay', () => {
  assert.deepEqual(netStart(log), { player: 2, of: 4, delay: 2 });
  assert.equal(netStart('nothing here'), null);
});

test('netStopped returns the reason, null while the match runs', () => {
  assert.equal(netStopped(log), null);
  assert.equal(netStopped(log + '\n40.0s [net] stopped: connection lost'), 'connection lost');
});

test('hashes maps frame to hash', () => {
  const h = hashes(log);
  assert.equal(h.size, 3);
  assert.equal(h.get(543), 'fc56ea395d6a927a');
});

test('compareHashes counts the frames every log has and lists the ones that differ', () => {
  const a = hashes(log);
  const b = hashes(log.replace('50bff411167fbf40', '0000000000000000'));
  const r = compareHashes([a, b]);
  assert.equal(r.common, 3);
  assert.deepEqual(r.mismatches, [{ frame: 1055, hashes: ['50bff411167fbf40', '0000000000000000'] }]);
  assert.equal(compareHashes([a, a]).mismatches.length, 0);
});

test('compareHashes ignores frames a log lacks (a player that left earlier)', () => {
  const a = hashes(log);
  const short = hashes('9.87s [net] hash of frame 31: 94253ea71aea054b');
  const r = compareHashes([a, short]);
  assert.equal(r.common, 1);
  assert.equal(r.mismatches.length, 0);
});

test('gameFps is the slope of frame against time between the first and last hash lines', () => {
  // frames 31..1055 in 27.67 - 9.87 = 17.8 s
  assert.ok(Math.abs(gameFps(log) - 1024 / 17.8) < 0.01);
  assert.equal(gameFps('9.87s [net] hash of frame 31: 94253ea71aea054b'), null);
});

test('lastWaits reads the last stall counters', () => {
  assert.deepEqual(lastWaits(log), { frame: 1200, waits: 15, ms: 410 });
  assert.equal(lastWaits('x'), null);
});

test('desyncs lists the server DESYNC lines', () => {
  const server = '[server] lobby ABCD: DESYNC state differs on frame 64: J1 vs J2; blocks 3 (0x0030000)\n[server] lobby ABCD: P1 left';
  assert.equal(desyncs(server).length, 1);
  assert.match(desyncs(server)[0], /frame 64/);
  assert.equal(desyncs('[server] lobby ABCD: start').length, 0);
});

test('padButtons maps each player (port + 2 * slot) to the buttons its scePadRead showed held', () => {
  const lines = [
    '5.0s [padlog] frame 10 scePadRead(port 0, slot 0, 00000000, 00000000) -> 1 data ffff7300 80808080',
    '5.0s [padlog] frame 10 scePadRead(port 1, slot 0, 00000000, 00000000) -> 1 data efff7300 80808080',
    '5.0s [padlog] frame 11 scePadRead(port 0, slot 2, 00000000, 00000000) -> 1 data fffb7300 80808080',
    '5.0s [padlog] frame 12 scePadRead(port 0, slot 2, 00000000, 00000000) -> 1 data bffb7300 80808080',
    '5.0s [padlog] frame 11 scePadGetState(port 0, slot 3, 00000000, 00000000) -> 6',
  ].join('\n');
  const held = padButtons(lines);
  assert.deepEqual([...held.keys()].sort(), [1, 4]);
  assert.equal(held.get(1), 0x1000);
  assert.equal(held.get(4), 0x0004 | 0x4000);
});

test('hasLine and roundsEnded read single events', () => {
  assert.equal(hasLine(log, /\[net\] hash of frame 31/), true);
  assert.equal(hasLine(log, /DESYNC/), false);
  assert.equal(roundsEnded('1.0s [match] round 1 ended (rtMain returned 0): x\n9.0s [match] round 2 ended (rtMain returned 0): y'), 2);
  assert.equal(roundsEnded(''), 0);
});

test('serverLobbyLines keeps the lines that name one lobby code', () => {
  const server = ['[server] lobby ABCD: start', '[server] lobby WXYZ: start', '[server] lobby 0: P1 reached the match (player 1)'].join('\n');
  assert.deepEqual(serverLobbyLines(server, 'ABCD'), ['[server] lobby ABCD: start']);
});

test('sinceReload: the page log after its last reload, or all of it before one', async () => {
  const { RELOADED, sinceReload } = await import('../lib/logs.mjs');
  assert.equal(sinceReload('a\nb\n'), 'a\nb\n');
  const twice = `1s [net] start: player 1 of 2, delay 2 frames\n${RELOADED}\nx\n${RELOADED}\n2s [net] start: player 2 of 2, delay 3 frames\n`;
  assert.deepEqual(netStart(sinceReload(twice)), { player: 2, of: 2, delay: 3 });
});

test('dropInSeat reads a joiner taking its seat over, the classic way or after the stream (stream-first)', async () => {
  const { dropInSeat } = await import('../lib/logs.mjs');
  const restored = '12.30s [dropin] restored the state of frame 812: 4512000 bytes, waited 2100 ms, decode 30.1 ms, restore 4.2 ms\n';
  // a classic joiner: restored, caught up hidden, then the server seats it
  const classic = `${restored}20.10s [dropin] seat 5 is this player's from frame 1203 (7.8 s after the restore)\n`;
  assert.deepEqual(dropInSeat(classic), {
    restored: '[dropin] restored the state of frame 812: 4512000 bytes, waited 2100 ms, decode 30.1 ms, restore 4.2 ms',
    seat: "[dropin] seat 5 is this player's from frame 1203 (7.8 s after the restore)", how: 'classic',
  });
  // a stream-first joiner (the page's default): it draws the copy's stream, restores and catches up hidden, then promotes to its own game
  const stream = `5.00s [thin] stream-first: first frame 640 drawn (120 ms after first fight frame, seat 5)\n${restored}` +
    '25.40s [dropin] stream-first: promoted at frame 1450 (20400 ms after first frame, 13100 ms after restore, 600 stream frame(s) drawn)\n';
  const s = dropInSeat(stream);
  assert.equal(s.how, 'stream-first');
  assert.match(s.seat, /^\[dropin\] stream-first: promoted at frame 1450 /);
  assert.ok(s.restored);
  // a demoted member promoted back says the same words later: only a joiner that restored a donor's state counts
  assert.deepEqual(dropInSeat('30.00s [dropin] demotion: promoted back at frame 2000 (900 ms after demotion, 20 stream frame(s) drawn)\n'),
    { restored: null, seat: null, how: null });
  // restored but not seated yet
  assert.deepEqual(dropInSeat(restored), { restored: restored.slice(7, -1), seat: null, how: null });
  assert.deepEqual(dropInSeat(''), { restored: null, seat: null, how: null });
});

test('dropInLost names what took a seated joiner out of its seat afterwards, or null while it plays on', async () => {
  const { dropInLost } = await import('../lib/logs.mjs');
  const seated = "20.10s [dropin] seat 5 is this player's from frame 1203 (7.8 s after the restore)\n";
  assert.equal(dropInLost(`${seated}40.00s [net] pace: frame 1800, delay 2, ping 30 ms\n`), null);
  assert.equal(dropInLost(`${seated}50.00s [net] stopped: you were taken out of the match: your device could not keep up\n`),
    '[net] stopped: you were taken out of the match: your device could not keep up');
  assert.equal(dropInLost('30.00s [dropin] stream-first: the server kept this seat on the stream after promote retries; staying on the stream\n'),
    '[dropin] stream-first: the server kept this seat on the stream after promote retries; staying on the stream');
  assert.equal(dropInLost('45.00s [dropin] demotion: server demoted seat at frame 2100 (local frame 2080, 20 behind); drawing stream while catching up hidden\n'),
    '[dropin] demotion: server demoted seat at frame 2100 (local frame 2080, 20 behind); drawing stream while catching up hidden');
  assert.equal(dropInLost(''), null);
});

test('joinerChecked finds the server confirming a joiner\'s state after its takeover, for that name only', async () => {
  const { joinerChecked } = await import('../lib/logs.mjs');
  const server = '[server] lobby WRLD: J4198 takes seat 5 over from frame 249 (3314 ms after joining)\n' +
    "[server] lobby WRLD: J9249's state matches the fight's: a member like the others\n";
  assert.equal(joinerChecked(server, 'J9249'), true);
  assert.equal(joinerChecked(server, 'J4198'), false);
  assert.equal(joinerChecked(server, 'J92'), false);   // a name is matched whole
  assert.equal(joinerChecked('', 'J9249'), false);
});

test('worldJoinLine returns the server line that lets `name` into the world as a fighter (not a watcher), for that name only', async () => {
  const { worldJoinLine } = await import('../lib/logs.mjs');
  const server = '[server] lobby WRLD: W17 joined (monster 3 Agamo), 1 player(s)\n' +
    '[server] lobby WRLD: V2 joined (watching), 2 player(s)\n' +
    '[server] lobby ABCD: L5 joined (monster 1 Congar), 1 player(s)\n';
  assert.equal(worldJoinLine(server, 'W17'), '[server] lobby WRLD: W17 joined (monster 3 Agamo), 1 player(s)');
  assert.equal(worldJoinLine(server, 'V2'), null);    // a watcher has no seat
  assert.equal(worldJoinLine(server, 'L5'), null);    // another lobby
  assert.equal(worldJoinLine(server, 'W1'), null);    // a name is matched whole
  assert.equal(worldJoinLine('', 'W17'), null);
});

test('unexpectedConsoleErrors keeps every console error but the signed-out answer from /api/me', async () => {
  const { unexpectedConsoleErrors } = await import('../lib/logs.mjs');
  const signedOut = { text: 'Failed to load resource: the server responded with a status of 401 ()', url: 'https://playwotm.com/api/me' };
  const other401 = { text: 'Failed to load resource: the server responded with a status of 401 ()', url: 'https://playwotm.com/api/saves' };
  const meDown = { text: 'Failed to load resource: the server responded with a status of 500 ()', url: 'https://playwotm.com/api/me' };
  const thrown = { text: 'TypeError: undefined is not an object', url: 'http://127.0.0.1:8000/front.js' };
  assert.deepEqual(unexpectedConsoleErrors([signedOut, other401, meDown, thrown]), [other401, meDown, thrown]);
  assert.deepEqual(unexpectedConsoleErrors([signedOut, { ...signedOut, url: 'http://127.0.0.1:8000/api/me' }]), []);
  assert.deepEqual(unexpectedConsoleErrors([]), []);
});

test('unexpectedConsoleErrors with localSite also lets through what only tools/serve_web.py misses: deploy files, accounts, its own lobby', async () => {
  const { unexpectedConsoleErrors } = await import('../lib/logs.mjs');
  const notFound = (path) => ({ text: 'Failed to load resource: the server responded with a status of 404 (File not found)', url: `http://127.0.0.1:8771${path}` });
  const lobby = { text: "WebSocket connection to 'ws://127.0.0.1:8771/lobby' failed: There was a bad response from the server.", url: '' };
  const otherLobby = { text: "WebSocket connection to 'ws://127.0.0.1:9999/lobby' failed: There was a bad response from the server.", url: '' };
  const missingScript = notFound('/front.js');
  const elsewhere = { ...notFound('/manifest.webmanifest'), url: 'https://playwotm.com/manifest.webmanifest' };   // not the local site's
  const local = [notFound('/manifest.webmanifest'), notFound('/api/config'), lobby, lobby, otherLobby, missingScript, elsewhere];
  assert.deepEqual(unexpectedConsoleErrors(local, { localSite: 'http://127.0.0.1:8771/' }), [otherLobby, missingScript, elsewhere]);
  assert.equal(unexpectedConsoleErrors(local).length, local.length);   // on the live site every one of them is a problem
});

// dropin_live's verdict on whether the joiner kept its seat. Its page log starts over on a reload, so a joiner taken out and reloaded
// before its takeover was even seen (2026-12-23: taken out 15 s after it took seat 5, reloaded, joined the next fight) must fail on
// the reload counted from its join, not from the moment its takeover was seen
test('seatKept: a joiner whose page loaded again at any time after its join did not keep its seat', () => {
  assert.deepEqual(seatKept({ lost: null, loadsAtJoin: 1, loadsNow: 1 }), { kept: true, why: 'kept its seat' });
  assert.deepEqual(seatKept({ lost: null, loadsAtJoin: 1, loadsNow: 2 }), { kept: false, why: 'its page loaded again after its join' });
  assert.deepEqual(seatKept({ lost: '[net] stopped: taken out', loadsAtJoin: 1, loadsNow: 1 }), { kept: false, why: 'lost its seat: [net] stopped: taken out' });
  assert.equal(seatKept({ lost: null, loadsAtJoin: 1, loadsNow: -1 }).kept, false);   // the count could not be read
});

// dropin_live's verdict on the members: the server can take a member out while the joiner passes (2026-12-23: "M2-017d's game did
// not run its first fight frame within 20000 ms: taken out", and the run said PASSED with M2 still named a member)
test('membersStayed: a member that never started, was taken out, went back to the stream or whose page loaded again fails the run and says so', () => {
  const start = (n) => `24.07s [net] start: player ${n} of 8, delay 2 frames, ping 57 ms`;
  const out = '38.08s [net] stopped: rejected by the server: you were taken out of the match: your game did not start the fight in time (the others play on)';
  assert.deepEqual(membersStayed([{ name: 'M1', log: start(1), loadsAtJoin: 1, loadsNow: 1 }, { name: 'M2', log: `${start(2)}\n${out}`, loadsAtJoin: 1, loadsNow: 1 }]), {
    ok: false,
    lines: ['M1 stayed in the fight', 'M2 left the fight: [net] stopped: rejected by the server: you were taken out of the match: your game did not start the fight in time (the others play on)'],
  });
  // an empty stop reason still left the fight; so did a seat the server sent back to the copy's stream
  assert.deepEqual(membersStayed([{ name: 'M1', log: `${start(1)}\n40.00s [net] stopped: `, loadsAtJoin: 1, loadsNow: 1 }]), { ok: false, lines: ['M1 left the fight: [net] stopped: '] });
  assert.deepEqual(membersStayed([{ name: 'M1', log: `${start(1)}\n41.00s [dropin] demotion: server demoted seat 1`, loadsAtJoin: 1, loadsNow: 1 }]),
    { ok: false, lines: ['M1 left the fight: [dropin] demotion: server demoted seat 1'] });
  // no "[net] start" (the wait for it gives up after 120 s without failing; an unreadable log is '')
  assert.deepEqual(membersStayed([{ name: 'M2', log: '', loadsAtJoin: 1, loadsNow: 1 }]), { ok: false, lines: ['M2 never started the fight'] });
  assert.deepEqual(membersStayed([{ name: 'M1', log: start(1), loadsAtJoin: 1, loadsNow: 2 }]), { ok: false, lines: ['M1\'s page loaded again after its join'] });
  assert.deepEqual(membersStayed([{ name: 'M1', log: start(1), loadsAtJoin: 1, loadsNow: -1 }]), { ok: false, lines: ['M1\'s page loads could not be read'] });
  assert.deepEqual(membersStayed([{ name: 'M1', log: start(1), loadsAtJoin: 1, loadsNow: 1 }, { name: 'M2', log: start(2), loadsAtJoin: 1, loadsNow: 1 }]),
    { ok: true, lines: ['M1 stayed in the fight', 'M2 stayed in the fight'] });
  assert.deepEqual(membersStayed([{ name: 'M1', log: start(1), loadsAtJoin: -1, loadsNow: 2 }]), { ok: false, lines: ['M1\'s page loads could not be read'] });
});

// the live site's entry page moves to b/<page id>/ with location.replace (tools/build_web.sh), so a member's tab has loaded twice by
// its join: only a load after the join is one during the fight (2026-12-26: both members of a passing drop-in counted 2 loads)
test('membersStayed: the loads before a member\'s join (the entry page moving to b/<page id>/) are not a reload', () => {
  const start = (n) => `24.07s [net] start: player ${n} of 8, delay 2 frames, ping 57 ms`;
  assert.deepEqual(membersStayed([{ name: 'M1', log: start(1), loadsAtJoin: 2, loadsNow: 2 }]), { ok: true, lines: ['M1 stayed in the fight'] });
  assert.deepEqual(membersStayed([{ name: 'M1', log: start(1), loadsAtJoin: 2, loadsNow: 3 }]), { ok: false, lines: ['M1\'s page loaded again after its join'] });
});

// wotm_server's lines for a fight that began with no copy host: the copy wakes, takes a member's state, then serves a joiner
const copyJoin = [
  "[server] lobby WRLD: the server's copy of the fight did not start (no-host): the fight goes on without it",
  '[server] a copy host connected: the world\'s fights get their copy there',
  "[server] lobby WRLD: the server's copy of the fight starts on the copy host in the fight in progress, from a member's state",
  "[server] lobby WRLD: M1-1e0c sends the fight's state at frame 639 for 1 joiner(s)",
  "[server] lobby WRLD: the server's copy holds the fight's state: it referees from frame 703",
  '[server] lobby WRLD: J1e0c joined (monster 1), 2 player(s)',
  "[server] lobby WRLD: J1e0c joins the fight in seat 2 (a bot's, monster 1)",
  "[server] lobby WRLD: (server) sends the fight's state at frame 818 for 1 joiner(s)",
  '[server] lobby WRLD: J1e0c takes seat 2 over from frame 877 (2790 ms after joining)',
].join('\n');

test('copyReferees finds the copy refereeing the world\'s fight, mid-fight or from its start, and not before', async () => {
  const { copyReferees } = await import('../lib/logs.mjs');
  assert.equal(copyReferees(copyJoin), "[server] lobby WRLD: the server's copy holds the fight's state: it referees from frame 703");
  assert.equal(copyReferees(copyJoin.split('\n').slice(0, 4).join('\n')), null);   // started on the host, no state yet
  assert.equal(copyReferees("[server] lobby WRLD: the server's copy of the fight starts on the copy host\n"),
    "[server] lobby WRLD: the server's copy of the fight starts on the copy host");   // a fight that began with its copy
  assert.equal(copyReferees("[server] lobby ABCD: the server's copy holds the fight's state: it referees from frame 9\n"), null);   // not the world
  assert.equal(copyReferees(''), null);
});

test('copyServedJoin passes only when the state sent after the join came from the copy alone', async () => {
  const { copyServedJoin } = await import('../lib/logs.mjs');
  assert.deepEqual(copyServedJoin(copyJoin, 'J1e0c'),
    { ok: true, why: "the copy sent J1e0c its state: [server] lobby WRLD: (server) sends the fight's state at frame 818 for 1 joiner(s)" });
  const members = copyJoin.replace("(server) sends the fight's state at frame 818", "M2-1e0c,M1-1e0c send the fight's state at frame 818");
  assert.equal(copyServedJoin(members, 'J1e0c').ok, false);
  assert.match(copyServedJoin(members, 'J1e0c').why, /from M2-1e0c,M1-1e0c, not the copy/);
  const mixed = copyJoin.replace('(server) sends', '(server),M1-1e0c send');
  assert.equal(copyServedJoin(mixed, 'J1e0c').ok, false);
  assert.equal(copyServedJoin(copyJoin.split('\n').slice(0, 7).join('\n'), 'J1e0c').ok, false);   // no state sent yet
  assert.match(copyServedJoin(copyJoin.split('\n').slice(0, 7).join('\n'), 'J1e0c').why, /no state was sent/);
  assert.equal(copyServedJoin(copyJoin, 'J1e0').ok, false);   // a name is matched whole
  assert.match(copyServedJoin(copyJoin, 'J1e0').why, /never joined the fight/);
  // the member's state sent to the copy before the join is not the joiner's
  assert.equal(copyServedJoin(copyJoin.split('\n').filter((l) => !l.includes('(server) sends')).join('\n'), 'J1e0c').ok, false);
});

test('copyServedJoin fails when the copy failed and the server asked the members again before the joiner took its seat', async () => {
  const { copyServedJoin } = await import('../lib/logs.mjs');
  const retried = copyJoin.replace("[server] lobby WRLD: J1e0c takes seat", [
    "[server] lobby WRLD: the server's copy did not send the fight's state; asking again without it",
    "[server] lobby WRLD: M2-1e0c,M1-1e0c send the fight's state at frame 860 for 1 joiner(s)",
    '[server] lobby WRLD: J1e0c takes seat'].join('\n'));
  assert.equal(copyServedJoin(retried, 'J1e0c').ok, false);
  assert.match(copyServedJoin(retried, 'J1e0c').why, /from M2-1e0c,M1-1e0c, not the copy/);
  // a state sent after the joiner took its seat (to the next joiner) is not the joiner's
  const later = copyJoin + "\n[server] lobby WRLD: M1-1e0c sends the fight's state at frame 990 for 1 joiner(s)";
  assert.equal(copyServedJoin(later, 'J1e0c').ok, true);
  // a stream-first joiner ends its join when it runs the game itself
  const streamFirst = copyJoin.replace('J1e0c takes seat 2 over from frame 877 (2790 ms after joining)',
    'J1e0c in seat 2 runs the game from frame 877 (2790 ms after joining on the stream)') +
    "\n[server] lobby WRLD: M1-1e0c sends the fight's state at frame 990 for 1 joiner(s)";
  assert.equal(copyServedJoin(streamFirst, 'J1e0c').ok, true);
});

test('copyServedJoin needs the joiner\'s takeover and fails when the copy did not send the state', async () => {
  const { copyServedJoin } = await import('../lib/logs.mjs');
  const noTakeover = copyJoin.split('\n').filter((l) => !l.includes('J1e0c takes seat')).join('\n');
  assert.equal(copyServedJoin(noTakeover, 'J1e0c').ok, false);
  assert.match(copyServedJoin(noTakeover, 'J1e0c').why, /never took its seat over/);
  const copyFailed = copyJoin.replace("[server] lobby WRLD: J1e0c takes seat",
    "[server] lobby WRLD: the server's copy did not send the fight's state; asking again without it\n[server] lobby WRLD: J1e0c takes seat");
  assert.equal(copyServedJoin(copyFailed, 'J1e0c').ok, false);
  assert.match(copyServedJoin(copyFailed, 'J1e0c').why, /did not send the fight's state/);
});

test('fromRunStart keeps the server log from this run\'s own first member joining the world', async () => {
  const { fromRunStart } = await import('../lib/logs.mjs');
  const log = [
    "[server] lobby WRLD: the server's copy holds the fight's state: it referees from frame 40",   // an earlier fight's copy
    '[server] lobby WRLD: M1-aaaa joined (monster 3), 1 player(s)',
    '[server] lobby WRLD: M1-1e0c joined (monster 3), 2 player(s)',
    "[server] lobby WRLD: the server's copy holds the fight's state: it referees from frame 703",
  ].join('\n');
  assert.equal(fromRunStart(log, 'M1-1e0c'), log.split('\n').slice(2).join('\n'));
  assert.equal(fromRunStart(log.split('\n').slice(0, 2).join('\n'), 'M1-1e0c'), '');   // not joined yet: nothing of this run
  assert.equal(fromRunStart(log, 'M1-1e0'), '');   // a name is matched whole
});

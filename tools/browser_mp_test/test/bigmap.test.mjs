// ABOUTME: Tests for lib/bigmap.mjs: telling, from a wotm_server log, that a world left its big-map city because no fighter there could
// ABOUTME: play it, apart from the ordinary end-of-fight rotation; the page's big-map refusals; a phone view's and a waiting page's verdicts; the copy's CPU per thread. Run: node --test test/
import test from 'node:test';
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';
import { WAIT_PAGE_ENV, fillPlan, judgeWait, movedOffBigMap, past16FightMonsters, threadMsPerFrame, waitTimeline } from '../lib/bigmap.mjs';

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

test('bigMapRefusal finds every big-map refusal the page shows for a world (web/messages.js itself: each reason), and nothing else', async () => {
  const { bigMapRefusal } = await import('../lib/bigmap.mjs');
  const { friendlyError } = createRequire(import.meta.url)('../../../web/messages.js');
  // the server's two refusals of a world (native/net/wotm_world_stages.hpp bigMapRefusal): no 128 MB game, and a 30 Hz device the stream
  // can't carry; worded by the page's reason (web/lobby.js bigMapWording)
  const server = ['bigmap-ram this world\'s city, stage 1, is a big map, which only a game with 128 MB of RAM can load (this one has 64); ' +
    'the world moves to another city when nobody can play it: try again later',
  'bigmap-ram this world\'s city, stage 1, is a big map, which a 30 Hz device plays only on the server\'s stream, which can\'t carry this ' +
    'one there now; the world moves to another city when nobody can play it: try again later'];
  const shown = [];
  for (const block of ['', 'none', 'memory', 'gl', 'phone']) {
    globalThis.wotmBigMapBlock = block;
    try { shown.push(...server.map(friendlyError)); } finally { delete globalThis.wotmBigMapBlock; }
  }
  assert.ok(shown.some((t) => /phone/.test(t)) && shown.some((t) => /graphics card/.test(t)) && shown.some((t) => /this device/.test(t)));
  for (const sentence of shown) assert.equal(bigMapRefusal(`Global world\n${sentence}\nName`), sentence);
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

test('judgeJoin: a view refused for a reason passes only when the page gave that reason (a phone, not software drawing)', async () => {
  const { judgeJoin } = await import('../lib/bigmap.mjs');
  const text = 'The world is on a big map that this game can\'t load yet (it needs the 128 MB version).';
  const by = (refusedBy) => ({ refused: text, refusedBy, consoleErrors: { count: 0, first: [] } });
  assert.deepEqual(judgeJoin('refused', by('phone'), 'phone'), { ok: true, why: `refused (phone): ${text}` });
  assert.deepEqual(judgeJoin('refused', by('gl'), 'phone'), { ok: false, why: `refused for gl, not phone: ${text}` });
  assert.deepEqual(judgeJoin('refused', by(null), 'phone'), { ok: false, why: `refused for an unknown reason, not phone: ${text}` });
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

test('--fill: the load bots leave places for N1, C1 and F1, start the fight in the world places and drop into the rest', () => {
  const plan = (fill, o = {}) => fillPlan({ fill, seats: 8, seatsGiven: false, bigSeats: 0, native: true, ...o });
  assert.deepEqual(plan(0), { seats: 8, first: 0, dropIns: 0, past16: false });
  assert.deepEqual(plan(5), { seats: 8, first: 5, dropIns: 0, past16: false });   // 8 places: 5 bots, N1, C1, F1
  assert.match(plan(6).error, /at most 5/);
  assert.deepEqual(plan(6, { native: false }), { seats: 8, first: 6, dropIns: 0, past16: false });   // C1 and F1 only
  // past 16: the world's 16 places, then the fight's seats past them
  assert.deepEqual(plan(28, { bigSeats: 30, native: false }), { seats: 16, first: 16, dropIns: 12, past16: true });
  assert.deepEqual(plan(27, { bigSeats: 30 }), { seats: 16, first: 16, dropIns: 11, past16: true });
  assert.match(plan(28, { bigSeats: 30 }).error, /at most 27/);   // N1, C1 and F1 need three
  assert.match(plan(28, { bigSeats: 30, seatsGiven: true }).error, /--seats 16/);
  assert.match(plan(20).error, /--big-seats/);
  // 16 bots over 8 places: 8 start the fight and 8 drop in, so the pages hold seats past 16 too
  assert.deepEqual(plan(16, { bigSeats: 30, native: false }), { seats: 8, first: 8, dropIns: 8, past16: true });
  for (const bad of [-5, 2.5, Number.NaN])
    assert.match(plan(bad, { bigSeats: 20 }).error, /whole number/);
});

// a bigmap_wait.mjs run that went right: P1 waited out the big fight on the card, then played the next fight on `stage`
const waited = (stage) => ({
  wait: { logged: true, card: "The fight on now plays the big map of Midtown Park, which this game can't load. You'll join the next fight.",
    worldWait: true, refusal: null, ended: true, seatedInBigFight: false, matchedInBigFight: false, bootsBeforeMatch: 0 },
  next: { match: `MATCH lobby=WRLD players=4 stage=${stage}`, stage, bigmap: false, copyStock: stage === '1', frames: 2, firstFrameS: 21.5 },
  takenOut: 0, consoleErrors: { count: 0, first: [] },
});

test('judgeWait passes a page that waits on the card and then plays the next fight by itself', () => {
  assert.equal(judgeWait(waited('4'), { stage: '4' }).ok, true);
  assert.equal(judgeWait(waited('1'), { stage: '1' }).ok, true);
});

test('judgeWait fails each way the wait goes wrong', () => {
  const bad = (change, stage = '1') => {
    const r = waited(stage);
    change(r);
    return judgeWait(r, { stage });
  };
  const cases = [
    [(r) => { r.error = 'N1 got no big-map fight'; }, /N1 got no big-map fight/],
    [(r) => { r.wait.logged = false; }, /never put P1 on the waiting list/],
    [(r) => { r.wait.worldWait = false; }, /no WORLD line said wait=bigmap/],
    [(r) => { r.wait.ended = false; }, /the big-map fight never ended/],
    [(r) => { r.wait.seatedInBigFight = true; }, /took a seat in the big-map fight/],
    [(r) => { r.wait.matchedInBigFight = true; }, /got a MATCH before the big-map fight ended/],
    [(r) => { r.wait.card = null; }, /no waiting card/],
    [(r) => { r.wait.refusal = "This world's city is a big map"; }, /refused/],
    [(r) => { r.wait.bootsBeforeMatch = 1; }, /booted its game during the wait/],
    [(r) => { r.next.stage = null; }, /played no next fight/],
    [(r) => { r.next.stage = '4'; }, /first MATCH after the wait is on stage 4, not stage 1/],
    [(r) => { r.next.bigmap = true; }, /bigmap=1/],
    [(r) => { r.next.copyStock = false; }, /the copy did not log CENTRAL's stock stage/],
    [(r) => { r.next.firstFrameS = null; }, /drew no frame of its game/],
    [(r) => { r.consoleErrors = { count: 1, first: ['boom (x.js)'] }; }, /1 console error\(s\), first: boom/],
  ];
  for (const [change, why] of cases) {
    const v = bad(change);
    assert.equal(v.ok, false, `${why}`);
    assert.match(v.why, why);
  }
  // on stage 4 the copy loads no CENTRAL patch, so its stock-stage line is not asked for
  assert.equal(bad((r) => { r.next.copyStock = false; }, '4').ok, true);
});

test('judgeWait passes a page the server took out as slow after its first frames, and says so', () => {
  // a software-drawn browser can't keep a fight's pace: what the check proves is that it reached the fight and drew
  const r = waited('4');
  r.takenOut = 1;
  const v = judgeWait(r, { stage: '4' });
  assert.equal(v.ok, true);
  assert.match(v.why, /taken out 1 time\(s\) after its first frames/);
});

test('judgeJoin: a chromium-gpu view that draws in software (or names no renderer) fails, whatever happened next', async () => {
  const { judgeJoin } = await import('../lib/bigmap.mjs');
  const text = 'The world is on a big map that this game can\'t load yet (it needs the 128 MB version).';
  const swift = 'ANGLE (Google, Vulkan 1.3.0 (SwiftShader Device (LLVM 10.0.0) (0x0000C0DE)), SwiftShader driver)';
  const phone = { browser: 'chromium-gpu', refused: text, refusedBy: 'phone', consoleErrors: { count: 0, first: [] } };
  assert.deepEqual(judgeJoin('refused', { ...phone, renderer: 'ANGLE (Apple, ANGLE Metal Renderer: Apple M1 Max)' }, 'phone'), { ok: true, why: `refused (phone): ${text}` });
  assert.deepEqual(judgeJoin('refused', { ...phone, renderer: swift }, 'phone'), { ok: false, why: `chromium-gpu drew in software (${swift})` });
  assert.deepEqual(judgeJoin('refused', { ...phone, renderer: '' }, 'phone'), { ok: false, why: 'chromium-gpu drew in software (no renderer named)' });
  assert.equal(judgeJoin('refused', { ...phone, browser: 'webkit', renderer: '' }, 'phone').ok, true);
  // a run that failed before the page's renderer was read (server start, N1, the browser's launch) says why, not "software"
  const early = { browser: 'chromium-gpu', error: 'N1 got no big-map fight', consoleErrors: { count: 0, first: [] } };
  assert.deepEqual(judgeJoin('joined', early), { ok: false, why: 'N1 got no big-map fight' });
});

test('the phone views: Android runs in Playwright\'s Chromium on the graphics card (never the installed Chrome), and "android" must be refused for being a phone', async () => {
  const { PHONE_VIEWS } = await import('../lib/bigmap.mjs');
  const browserOf = (v) => v.args[v.args.indexOf('--browser') + 1];
  const android = PHONE_VIEWS.filter((v) => v.name.startsWith('android'));
  assert.deepEqual(android.map((v) => v.name), ['android', 'android-size', 'android-flag']);
  for (const v of android) assert.equal(browserOf(v), 'chromium-gpu', v.name);
  assert.ok(PHONE_VIEWS.every((v) => browserOf(v) !== 'chrome'));
  const a = PHONE_VIEWS.find((v) => v.name === 'android');
  assert.equal(a.expect, 'refused');
  assert.equal(a.reason, 'phone');
});

// bigmap_join.mjs --site can serve another build than this checkout: the refusal it waits for must be worded by that site's own
// messages.js (2026-12-24: a site whose wording differed made a refused phone view wait 300 s and fail as "drew no frame")
test('worldRefusals reads the sentences from the messages.js it is given, so bigMapRefusal follows the site under test', async (t) => {
  const { bigMapRefusal, worldRefusals } = await import('../lib/bigmap.mjs');
  const { mkdtempSync, readFileSync, rmSync, writeFileSync } = await import('node:fs');
  const { tmpdir } = await import('node:os');
  const { join } = await import('node:path');
  const dir = mkdtempSync(join(tmpdir(), 'bigmap-msgs-'));
  t.after(() => rmSync(dir, { recursive: true, force: true }));
  const ours = readFileSync(new URL('../../../web/messages.js', import.meta.url), 'utf8');
  const theirs = ours.replaceAll('Big maps', 'Large maps').replaceAll('big map', 'large map');
  assert.notEqual(theirs, ours);
  writeFileSync(join(dir, 'messages.js'), theirs);
  const other = worldRefusals(join(dir, 'messages.js'));
  assert.ok(other.length > 0 && other.every((s) => !worldRefusals().includes(s)), 'the other wording gives other sentences');
  const shown = `Global world\n${other[0]}\nName`;
  assert.equal(bigMapRefusal(shown), null);
  assert.equal(bigMapRefusal(shown, other), other[0]);
});

// bigmap_wait.mjs's timeline of a run: the server's log lines, the lobby lines the page got and the page's log lines, each with the time the
// harness saw it (ms). The big fight is the last stage 1 match with N1 before P1's wait line; it ends at the first "match over" or "the
// fight on stage 1 is over" of that lobby after it. Server lines given as text are seen 10 s apart; the page always got the WORLD line
// with wait=bigmap at 2 s
const BIG = 'lobby WRLD: match with 4 player(s) (N1,CPU2,CPU3,CPU4), stage 1, 0 win(s), seed 5, 30 Hz';
const WAIT = "lobby WRLD: P1 can't play the fight on the big map of stage 1: waits for the next fight";
const END = 'lobby WRLD: the fight on stage 1 is over; the world moves to stage 4';
const timeline = ({ serverLog, lines = [], pageLines = [], frozenAt = Infinity }) => waitTimeline({
  serverLines: serverLog.map((x, i) => (typeof x === 'string' ? { t: i * 10000, l: `[server] ${x}` } : { t: x.t, l: `[server] ${x.l}` })),
  lines: [{ t: 2000, l: 'WORLD WRLD fighting seats=1/4 wait=bigmap' }, ...lines], pageLines, clickAt: 1000, frozenAt });
const okServer = [BIG, WAIT, 'lobby WRLD: P1 joined (monster 5), 2 player(s)', END,
  'lobby WRLD: match with 4 player(s) (P1,CPU2,CPU3,CPU4), stage 4, 0 win(s), seed 6, 30 Hz'];   // the end seen at 30 s
const match4 = { t: 60000, l: 'MATCH lobby=WRLD players=4 stage=4 wins=0 seed=6 you=0' };
const frame = (t, n) => ({ t, l: `${(t / 1000).toFixed(2)}s [native] frame ${n} redraws=${n - 10} blended=0 t=1 items=1 sky=1 rtx=` });
const boot = (t) => ({ t, l: `${(t / 1000).toFixed(2)}s [boot]   0.03 s  starting the runtime` });
const judged = (r, stage = '4') => judgeWait({ ...waited(stage), wait: { ...waited(stage).wait, ...r.wait }, next: { ...waited(stage).next, ...r.next } }, { stage });

test('waitTimeline: a page that waits out the whole big fight and then plays the next one', () => {
  const r = timeline({ serverLog: okServer, lines: [match4],
    pageLines: [{ t: 1500, l: '1.50s [web] whole-game prefetch: done' }, boot(61000), frame(71000, 300), frame(81000, 600)] });
  assert.deepEqual(r.wait, { logged: true, worldWait: true, ended: true, seatedInBigFight: false, matchedInBigFight: false,
    matchBeforeEnd: false, bootsBeforeMatch: 0, framesBeforeMatch: 0 });
  assert.equal(r.next.match, match4.l);
  assert.equal(r.next.stage, '4');
  assert.equal(r.next.bigmap, false);
  assert.equal(r.next.frames, 2);
  assert.equal(r.next.firstFrameS, 70);
  assert.equal(judged(r).ok, true);
});

test('waitTimeline: a game booted during the wait counts, even when the page reloaded since (its log started again)', () => {
  // the boot at 30 s is long after the 10 s the card is first watched for, and before the first MATCH
  const r = timeline({ serverLog: okServer, lines: [match4], pageLines: [boot(30000), { t: 40000, l: '0.10s [web] display 60 Hz' }, boot(61000)] });
  assert.equal(r.wait.bootsBeforeMatch, 1);
  assert.equal(judged(r).ok, false);
  // with no MATCH at all, every boot was during the wait
  assert.equal(timeline({ serverLog: okServer.slice(0, 3), pageLines: [boot(30000)] }).wait.bootsBeforeMatch, 1);
});

test('waitTimeline: a seat or a MATCH given late in the big fight, before it ended, counts; one after it does not', () => {
  const lateSeat = [...okServer.slice(0, 3), 'lobby WRLD: P1 joins the fight in seat 2', ...okServer.slice(3)];
  assert.equal(timeline({ serverLog: lateSeat }).wait.seatedInBigFight, true);
  const afterEnd = [...okServer, 'lobby WRLD: P1 joins the fight in seat 0'];
  assert.equal(timeline({ serverLog: afterEnd }).wait.seatedInBigFight, false);
  const lateMatch = [...okServer.slice(0, 3), 'lobby WRLD: match with 5 player(s) (N1,P1,CPU2,CPU3,CPU4), stage 1, 0 win(s), seed 5, 30 Hz', ...okServer.slice(3)];
  assert.equal(timeline({ serverLog: lateMatch }).wait.matchedInBigFight, true);
  // a big fight with no end in the log: the wait never ended, and nothing after it is judged as the next fight
  const r = timeline({ serverLog: okServer.slice(0, 3), lines: [match4], pageLines: [frame(71000, 300)] });
  assert.equal(r.wait.ended, false);
  assert.equal(judged(r).ok, false);
});

test('waitTimeline: the big fight is anchored on P1\'s own wait line, and only that lobby\'s end ends it', () => {
  // an earlier stage 1 fight with N1 that ended before P1 came, then the one P1 waits on; another lobby's end in the middle ends nothing
  const log = ['lobby WRLD: match with 4 player(s) (N1,CPU2,CPU3,CPU4), stage 1, 0 win(s), seed 1, 30 Hz', 'lobby WRLD: P1 joins the fight in seat 1',
    'lobby WRLD: match over; lobby waiting again with 1 member(s)', BIG, WAIT, 'lobby XYZ: match over; lobby waiting again with 0 member(s)',
    'lobby WRLD: P1 joins the fight in seat 3', END];
  const r = timeline({ serverLog: log });
  assert.equal(r.wait.ended, true);
  assert.equal(r.wait.seatedInBigFight, true);   // the seat after the other lobby's end, still in the big fight
  assert.equal(timeline({ serverLog: log.filter((l) => !/seat 3/.test(l)) }).wait.seatedInBigFight, false);   // the seat in the earlier fight
  assert.equal(timeline({ serverLog: log.slice(0, 6) }).wait.ended, false);
});

test('waitTimeline: the first MATCH must come after the big fight\'s end was seen', () => {
  const early = { t: 25000, l: 'MATCH lobby=WRLD players=4 stage=4 wins=0 seed=6 you=0' };   // the end is seen at 30 s
  const r = timeline({ serverLog: okServer, lines: [early], pageLines: [boot(26000), frame(40000, 300)] });
  assert.equal(r.wait.matchBeforeEnd, true);
  assert.match(judged(r).why, /first MATCH came before the big-map fight ended/);
});

test('waitTimeline: any game frame line before the first MATCH fails the run', () => {
  const r = timeline({ serverLog: okServer, lines: [match4], pageLines: [frame(45000, 300), boot(61000), frame(71000, 300)] });
  assert.equal(r.wait.framesBeforeMatch, 1);
  assert.match(judged(r).why, /drew 1 game frame line\(s\) before its first MATCH/);
});

test('waitTimeline: the next fight is the first MATCH the page got, whatever its stage, with its frames only up to the next MATCH', () => {
  const match1 = { t: 50000, l: 'MATCH lobby=WRLD players=4 stage=1 wins=0 seed=7 you=0' };
  const r = timeline({ serverLog: okServer, lines: [match1, match4], pageLines: [boot(51000), frame(55000, 300), frame(70000, 300)] });
  assert.equal(r.next.stage, '1');
  assert.equal(r.next.frames, 1);   // the frame at 70 s is in the fight after match4
  assert.equal(r.next.firstFrameS, 54);
  assert.match(judged(r).why, /first MATCH after the wait is on stage 1, not stage 4/);
  // frames only in the fight after the next MATCH: no first frame
  assert.equal(timeline({ serverLog: okServer, lines: [match1, match4], pageLines: [frame(70000, 300)] }).next.firstFrameS, null);
});

test('waitTimeline: server lines seen after the log was frozen for the verdict (before the cleanup stops N1) do not count', () => {
  const log = [...okServer.slice(0, 3), { t: 90000, l: 'lobby WRLD: match over; lobby waiting again with 1 member(s)' }];
  assert.equal(timeline({ serverLog: log, frozenAt: 80000 }).wait.ended, false);
  assert.equal(timeline({ serverLog: log, frozenAt: 95000 }).wait.ended, true);
});

// the game prints its frame lines only with PS2X_STATS (native/runtime/wotm_present.inc): without it every page reads as drawing nothing
test('the waiting page is started muted and with the variable that prints the game frame lines', () => {
  assert.equal(WAIT_PAGE_ENV.PS2X_STATS, '1');
  assert.equal(WAIT_PAGE_ENV.WOTM_MUTE, '1');
});

// ABOUTME: Tests for lib/joinmarks.mjs: which kind of download a site address is, and a visitor's marks from its page log, its
// ABOUTME: resource timings and the bytes sampled over its line. Run with `node --test tools/browser_mp_test/test/`.
import test from 'node:test';
import assert from 'node:assert/strict';
import { chunkKind, joinMarks, visitEnd, phaseGaps, windowGap, sampleFrameGaps, pageLogReader, chunkFetches, stoppedWhy } from '../lib/joinmarks.mjs';

const lists = {
  boot: { 'game.iso': [0, 1], 'SCUS_971.97': [0] },
  match: { stages: { 1: [1, 20, 21], 2: [30] }, monsters: { 3: { all: [40], costumes: [[41], [42]] } } },
  index: { files: { 'game.iso': { digest: 'iso1' }, 'SCUS_971.97': { digest: 'elf1' } } },
};

test('chunkKind names the wasm, the page, the ELF, and boot, stage, monster and other disc chunks', () => {
  const k = (path) => chunkKind(`http://localhost:9/${path}`, lists);
  assert.equal(k('b/wl-1/wotm.wasm'), 'wasm');
  assert.equal(k('wotm.wasm?x=1'), 'wasm');
  assert.equal(k(''), 'page');
  assert.equal(k('b/wl-1/front.js'), 'page');
  assert.equal(k('data/elf1/0.bin'), 'elf');
  assert.equal(k('data/iso1/1.bin'), 'boot');   // a boot chunk that a stage also reads is boot: every visit reads it first
  assert.equal(k('data/iso1/20.bin?retry=3'), 'stage');
  assert.equal(k('data/iso1/30.bin'), 'stage');
  assert.equal(k('data/iso1/42.bin'), 'monster');
  assert.equal(k('data/iso1/999.bin'), 'disc other');
  assert.equal(k('data/index.json'), 'disc other');
  assert.equal(k('data/game.iso'), 'disc other');
});

test('joinMarks places log lines on the navigation clock by the earliest sighting and reads the bytes by each mark', () => {
  // the page's log clock starts 300 ms after the navigation: a line logged at 1.00 s was first seen at 1.35 s, another at 2.00 s seen at 2.30 s
  const seen = [[1350, '1.00s [web] wasm compiled from the network'], [2300, '2.00s [boot]   0.10 s  starting the runtime'],
    [5400, '5.00s [boot]   3.00 s  ready: stage on screen'], [6400, '6.00s [thin] stream-first: first frame 900 drawn'],
    [9300, '9.00s [dropin] stream-first: promoted at frame 1000']];
  const samples = [[0, 0], [1000, 100], [2000, 200], [5000, 510], [6000, 620], [9000, 950]];
  const at = { click: { t: 800, bytes: 80 } };
  const perf = { nav: { responseEnd: 120 }, resources: [
    { name: 'http://h/wotm.wasm', end: 1500, size: 300 },
    { name: 'http://h/data/iso1/0.bin', end: 1800, size: 40 }, { name: 'http://h/data/iso1/1.bin', end: 2600, size: 50 },
    { name: 'http://h/data/iso1/21.bin', end: 4000, size: 70 }, { name: 'http://h/front.js', end: 200, size: 5 }] };
  const r = joinMarks({ seen, samples, at, perf, kind: (u) => chunkKind(u, lists) });
  assert.equal(r.marks.runtime.t, 2300);
  assert.equal(r.marks.bootReady.t, 5300);
  assert.equal(r.marks.firstFrame.t, 6300);
  assert.equal(r.marks.promoted.t, 9300);
  assert.deepEqual(r.marks.bootReady, { t: 5300, bytes: 510 });   // the last sample at or before the mark
  assert.deepEqual(r.marks.click, { t: 800, bytes: 80 });
  assert.equal(r.marks.html.t, 120);
  assert.equal(r.marks.wasm.t, 1500);
  assert.equal(r.marks.bootChunks.t, 2600);
  assert.deepEqual(r.byKind, { wasm: 300, boot: 90, stage: 70, page: 5 });
});

test('joinMarks leaves a mark out when its line never came', () => {
  const r = joinMarks({ seen: [[500, '0.40s [web] something']], samples: [[0, 0]], at: {}, perf: null, kind: () => 'page' });
  assert.equal(r.marks.firstFrame, undefined);
  assert.equal(r.marks.wasm, undefined);
  assert.deepEqual(r.byKind, {});
});

test('joinMarks places a member\'s own fight start (its game, no stream: a cold world\'s first fight)', () => {
  const seen = [[600, '0.50s [web] page'], [20700, '20.60s [net] start: player 1 of 8, delay 2 frames, ping 12 ms']];
  const r = joinMarks({ seen, samples: [[0, 0], [20000, 5000]], at: {}, perf: null, kind: () => 'page' });
  assert.deepEqual(r.marks.ownStart, { t: 20700, bytes: 5000 });
  assert.equal(r.marks.firstFrame, undefined);
});

test('visitEnd: a visit stays on after its promotion, after a cold world\'s own fight start, and ends at the runtime\'s start with --until runtime', () => {
  const streamFirst = '[dropin] on: joining on the stream first (bots 1,2)\n[net] start: player 5 of 8, delay 2 frames';
  assert.equal(visitEnd(streamFirst, {}), null);   // a stream-first joiner's game starts as a member before its stream's first frame
  assert.equal(visitEnd(`${streamFirst}\n[thin] stream-first: first frame`, {}), null);
  assert.equal(visitEnd(`${streamFirst}\n[dropin] stream-first: promoted at frame 900`, {}), 'promoted');
  assert.equal(visitEnd('[net] start: player 1 of 1, delay 2 frames', { cold: true }), 'ownStart');
  assert.equal(visitEnd('[boot] 0.03 s starting the runtime', { untilRuntime: true }), 'runtime');
  assert.equal(visitEnd('[boot] 0.03 s starting the runtime', {}), null);
  assert.equal(visitEnd('[dropin] stream-first: promoted at frame 900'), 'promoted');   // no options: none of them
});

// a page's frame record (join_probe's sampler): `gaps` [start, end] of each wait of 34 ms or more between two presents (page ms),
// `last` the last present and `now` when it was read; `seen` false when the game never presented
const record = (gaps, last, now) => ({ seen: true, gaps, last, now });

test('phaseGaps: a gap counts in the phase it ends in, a stall right after the promotion is the joiner\'s own game\'s', () => {
  // first stream frame at 1000, promoted at 5000: a 400 ms stall from 4950 (last present before the promotion) to 5350
  const r = record([[500, 900], [2000, 2120], [4950, 5350], [7000, 7080]], 9990, 10000);
  const g = phaseGaps(r, { firstFrameAt: 1000, promotedAt: 5000 });
  assert.equal(g.joinerStreamMs, 120);   // the load's gap (ends before the first frame) is in neither
  assert.equal(g.joinerOwnMs, 400);
});

test('phaseGaps: a wait still going on at the read counts in the phase it is in; no promotion, no own-game gap', () => {
  assert.equal(phaseGaps(record([], 6000, 9000), { firstFrameAt: 1000, promotedAt: 5000 }).joinerOwnMs, 3000);
  const stuck = phaseGaps(record([[1500, 1600]], 2000, 8000), { firstFrameAt: 1000, promotedAt: null });
  assert.equal(stuck.joinerStreamMs, 6000);
  assert.equal(stuck.joinerOwnMs, null);
});

test('phaseGaps and windowGap: a page whose game never presented has no gaps (null), not 0', () => {
  const none = { seen: false, gaps: [], last: 0, now: 5000 };
  assert.deepEqual(phaseGaps(none, { firstFrameAt: 1000, promotedAt: 2000 }), { joinerStreamMs: null, joinerOwnMs: null });
  assert.equal(windowGap(none, 0, 5000), null);
});

test('windowGap: the longest wait ending within the window, the one going on at its end included; none of 34 ms or more: 0', () => {
  const r = record([[100, 300], [1200, 1500], [4000, 4100]], 4900, 5000);
  assert.equal(windowGap(r, 1000, 5000), 300);
  assert.equal(windowGap(record([[100, 300]], 4990, 5000), 1000, 5000), 0);
  assert.equal(windowGap(record([], 3000, 5000), 1000, 5000), 2000);
});

// the game's present as native/wotm_webfs.cpp does it (wotm_web_wait_frame): one wotmFrames object, made if missing, whose fields it
// adds to; `at` is the time the animation frame resolves
function gamePresent(win, perf, at) {
  const s = win.wotmFrames = win.wotmFrames || { frames: 0, workMs: 0, waitMs: 0, last: perf.now() };
  const t0 = perf.now();
  s.workMs += t0 - s.last;
  perf.set(at);
  s.last = perf.now();
  s.waitMs += s.last - t0;
  s.frames++;
}

test('sampleFrameGaps: records each wait between presents at the present itself (no timer), and times the marks as they are logged', () => {
  let now = 0;
  const perf = { now: () => now, set: (t) => { now = t; } };
  const win = {};
  sampleFrameGaps.call(null, 34, { window: win, performance: perf });   // no setInterval: nothing polls
  const lines = [];
  win.wotmLog = lines;   // boot.js
  assert.equal(win.__fg.seen, false);
  gamePresent(win, perf, 10), gamePresent(win, perf, 26), gamePresent(win, perf, 43), gamePresent(win, perf, 60);
  assert.deepEqual(win.__fg.gaps, []);   // smooth frames are no gap, however late anything else ran
  now = 300;
  lines.push('[dropin] stream-first: promoted at frame 900');   // logged at 300, then the page stalls
  gamePresent(win, perf, 700), gamePresent(win, perf, 717);
  assert.deepEqual(win.__fg.gaps, [[60, 700]]);
  assert.equal(win.__fg.marks.promoted, 300);
  assert.equal(win.__fg.marks.firstFrame, undefined);
  assert.equal(win.wotmFrames.frames, 6);
  assert.ok(Number.isFinite(win.wotmFrames.workMs) && win.wotmFrames.workMs < 300, `${win.wotmFrames.workMs}`);   // the game's own sums intact
  const r = { seen: win.__fg.seen, gaps: win.__fg.gaps, last: win.__fg.last, now: 720, marks: win.__fg.marks };
  assert.equal(phaseGaps(r, { firstFrameAt: 0, promotedAt: r.marks.promoted }).joinerOwnMs, 640);
});

test('sampleFrameGaps: a null log is kept as it is, and a log set twice is not wrapped twice', () => {
  const win = {};
  sampleFrameGaps.call(null, 34, { window: win, performance: { now: () => 0 } });
  win.wotmLog = null;
  assert.equal(win.wotmLog, null);
  const lines = [];
  win.wotmLog = lines;
  win.wotmLog = lines;
  lines.push('[thin] stream-first: first frame');
  assert.deepEqual(lines, ['[thin] stream-first: first frame']);
  assert.equal(win.__fg.marks.firstFrame, 0);
});

test('windowGap and phaseGaps: a wait that began before the window counts only from the window\'s start', () => {
  // the keeper stalled from 49000 to 50001; the visit began at 50000: 1 ms of it is the visit's, no gap
  assert.equal(windowGap(record([[49000, 50001]], 60000, 60010), 50000, 60010), 0);
  assert.equal(windowGap(record([[49000, 50200]], 60000, 60010), 50000, 60010), 200);
  // the joiner's boot stall ends just after its first stream frame: only what follows the first frame is the stream's
  const g = phaseGaps(record([[500, 10002], [12000, 12100]], 15000, 15010), { firstFrameAt: 10000, promotedAt: 14000 });
  assert.equal(g.joinerStreamMs, 100);
});

test('windowGap: a wait that runs past the window\'s end counts up to that end', () => {
  assert.equal(windowGap(record([[2000, 5500]], 5990, 6000), 1000, 5000), 3000);
  assert.equal(windowGap(record([[500, 5500]], 5990, 6000), 1000, 5000), 4000);   // past both ends: the window, whole
});

test('pageLogReader: each poll gives only the lines not read yet, and a page that loaded again (a new timeOrigin) is read from its first line', () => {
  const read = pageLogReader();
  assert.deepEqual(read({ origin: 100, lines: ['a', 'b'] }), [['a', 0], ['b', 0]]);
  assert.deepEqual(read({ origin: 100, lines: ['a', 'b', 'c'] }), [['c', 0]]);
  // the page loaded again: its log starts over, shorter than what was read of the first
  assert.deepEqual(read({ origin: 90500, lines: ['x'] }), [['x', 1]]);
  assert.deepEqual(read({ origin: 90500, lines: ['x', 'y', 'z', 'w'] }), [['y', 1], ['z', 1], ['w', 1]]);
});

test('joinMarks: a page that loaded again has its own log clock; its tries are its joins, and promotedTry names the one promoted', () => {
  // first page: its clock starts 300 ms after the navigation; it joins, is taken out and the page loads again at 82.0 s, whose clock
  // starts there (a line at 15.00 s of the second page is at 97.0 s)
  const seen = [[1350, '1.00s [web] page'], [45300, '45.00s [dropin] on: joining on the stream first (bots 1,2)'],
    [60300, '60.00s [thin] stream-first: first frame 2300 drawn'], [80300, '80.00s [net] stopped: rejected by the server: taken out', 0],
    [82100, '0.10s [web] page', 1], [88000, '6.00s [dropin] on: joining on the stream first (bots 1,2)', 1],
    [92000, '10.00s [thin] stream-first: first frame 8800 drawn', 1], [97000, '15.00s [dropin] stream-first: promoted at frame 9000', 1]];
  const r = joinMarks({ seen, samples: [[0, 0], [60000, 30], [97000, 60]], at: {}, perf: null, kind: () => 'page' });
  assert.equal(r.marks.firstFrame.t, 60300);   // the first try's
  assert.equal(r.marks.promoted.t, 97000);     // on the second page's own clock
  assert.equal(r.tries, 2);
  assert.equal(r.promotedTry, 2);
});

test('joinMarks: one join promoted is try 1 of 1; no join at all is 0 tries and no promoted try', () => {
  const one = joinMarks({ seen: [[500, '0.40s [dropin] on: joining on the stream first (bots 1)'], [9000, '8.90s [dropin] stream-first: promoted at frame 10']],
    samples: [[0, 0]], at: {}, perf: null, kind: () => 'page' });
  assert.equal(one.tries, 1);
  assert.equal(one.promotedTry, 1);
  const none = joinMarks({ seen: [[500, '0.40s [web] page']], samples: [[0, 0]], at: {}, perf: null, kind: () => 'page' });
  assert.equal(none.tries, 0);
  assert.equal(none.promotedTry, null);
});

test('chunkFetches: the page\'s bytes over the network, and the chunk files it fetched more than once (a retry URL is the same file)', () => {
  const at = (path, transfer) => ({ name: `https://localhost:9/${path}`, transfer });
  const r = chunkFetches([
    at('wotm.wasm', 4000),
    at('data/iso1/7.bin', 100), at('data/iso1/7.bin', 100),                 // the game and a prefetch both downloaded chunk 7
    at('data/iso1/8.bin', 100), at('data/iso1/8.bin?retry=r1', 100),        // a retry after a bad copy is a second download too
    at('data/iso1/9.bin', 100), at('data/iso1/9.bin', 0),                    // the second came from the HTTP cache: not over the line
    at('data/elf1/0.bin', 50),
  ]);
  assert.deepEqual(r, { bytes: 4550, chunkFiles: 4, refetched: 2, refetchedBytes: 200 });
  assert.deepEqual(chunkFetches([]), { bytes: 0, chunkFiles: 0, refetched: 0, refetchedBytes: 0 });
});

test('stoppedWhy: the reason of the page\'s first "[net] stopped" line, null when its match never stopped', () => {
  const log = '24.07s [net] start: player 2 of 8\n38.10s [net] stopped: taken out: 20.0 s behind the server clock\n39.00s [net] stopped: again';
  assert.equal(stoppedWhy(log), 'taken out: 20.0 s behind the server clock');
  assert.equal(stoppedWhy('1.00s [web] display 60.0 Hz'), null);
});

// ABOUTME: Tests for lib/joinmarks.mjs: which kind of download a site address is, and a visitor's marks from its page log, its
// ABOUTME: resource timings and the bytes sampled over its line. Run with `node --test tools/browser_mp_test/test/`.
import test from 'node:test';
import assert from 'node:assert/strict';
import { chunkKind, joinMarks, visitEnd, phaseGaps, windowGap, sampleFrameGaps } from '../lib/joinmarks.mjs';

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

test('sampleFrameGaps: in a page, records waits of the given length or more between presents, and times the marks as they are logged', () => {
  let now = 0, tick = null;
  const win = {};
  const g = { window: win, performance: { now: () => now }, setInterval: (f) => { tick = f; } };
  sampleFrameGaps.call(null, 34, g);
  const lines = [];
  win.wotmLog = lines;   // boot.js
  const present = (t) => { now = t; win.wotmFrames.frames++; tick(); };
  win.wotmFrames = { frames: 0 };
  now = 5; tick();   // no present ended yet: nothing seen
  assert.equal(win.__fg.seen, false);
  present(10), present(26), present(43);
  now = 300;
  lines.push('[dropin] stream-first: promoted at frame 900');   // logged at 300, then the page stalls
  present(700), present(717);
  assert.deepEqual(win.__fg.gaps, [[43, 700]]);
  assert.equal(win.__fg.marks.promoted, 300);
  assert.equal(win.__fg.marks.firstFrame, undefined);
  assert.equal(lines.length, 1);
  // read as join_probe does: the stall after the promotion is the own game's
  const r = { seen: win.__fg.seen, gaps: win.__fg.gaps, last: win.__fg.last, now: 720, marks: win.__fg.marks };
  assert.equal(phaseGaps(r, { firstFrameAt: 0, promotedAt: r.marks.promoted }).joinerOwnMs, 657);
});

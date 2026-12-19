// ABOUTME: Tests window_summary.mjs: each player's first diag window of the fight and its worst one (latency, network waits, frame rate,
// ABOUTME: the longest frame) from the pages' periodic reports in a match's diagnostics file, with the server's and other lines left out.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { windowSummary } from '../window_summary.mjs';

const text = [
  '2026-12-18T10:00:00Z src=server lobby=ABCD event=start delay=2',
  '2026-12-18T10:00:02Z src=client lobby=ABCD player=Ana why=periodic frame=0 gfps=0.0 delay=0 wait_ms=0 wait_tot_ms=0 raf_max_ms=900',
  '2026-12-18T10:00:05Z src=client lobby=ABCD player=Ana why=periodic frame=150 delay=2 lat_ms=90 lat_max_ms=140 wait_ms=10 wait_tot_ms=10 gfps=60 raf_max_ms=33',
  '2026-12-18T10:00:05Z src=client lobby=ABCD player=Cy why=periodic frame=60 delay=15 lat_ms=900 lat_max_ms=1600 wait_ms=3000 wait_tot_ms=3000 gfps=20 raf_max_ms=600',
  '2026-12-18T10:00:10Z src=client lobby=ABCD player=Ana why=periodic frame=440 delay=2 lat_ms=95 lat_max_ms=300 wait_ms=120 wait_tot_ms=130 gfps=55 raf_max_ms=250',
  '2026-12-18T10:00:12Z src=client lobby=ABCD player=Ana why=end frame=500 lat_ms=999 lat_max_ms=9999 wait_ms=9999 gfps=1 raf_max_ms=9999',
].join('\n');

test("the fight's first window and the worst of each player, from periodic reports only (the window before the fight left out)", () => {
  const s = windowSummary(text);
  assert.deepEqual(Object.keys(s).sort(), ['Ana', 'Cy']);
  assert.equal(s.Ana.windows, 2);
  assert.deepEqual(s.Ana.first, { delay: 2, lat: 90, wait: 10, gfps: 60 });
  assert.deepEqual(s.Ana.worst, { latMax: 300, wait: 120, gfps: 55, frameMs: 250 });
  assert.equal(s.Ana.waitTotal, 130);
  assert.deepEqual(s.Cy.first, { delay: 15, lat: 900, wait: 3000, gfps: 20 });
});

test('a window with no presses has no latency', () => {
  const s = windowSummary('x src=client player=Bo why=periodic frame=30 delay=1 wait_ms=5 gfps=30');
  assert.deepEqual(s.Bo.first, { delay: 1, lat: null, wait: 5, gfps: 30 });
  assert.equal(s.Bo.worst.latMax, 0);
});

// ABOUTME: Tests for lib/ab_stats.mjs: medians, the Mann-Whitney test, a join_probe arm's summary and the state-at-fight A/B's
// ABOUTME: decision rule (state_at_fight_ab.mjs). Run with `node --test tools/browser_mp_test/test/`.
import test from 'node:test';
import assert from 'node:assert/strict';
import { median, mannWhitney, armSummary, decide } from '../lib/ab_stats.mjs';

test('median of odd and even counts, and of none', () => {
  assert.equal(median([3, 1, 2]), 2);
  assert.equal(median([4, 1, 3, 2]), 2.5);
  assert.ok(Number.isNaN(median([])));
});

test('mannWhitney: two clearly apart samples are significant, two alike are not, ties are handled', () => {
  const low = [20, 21, 22, 23, 24, 25, 26, 27, 28, 29];
  const high = [30, 31, 32, 33, 34, 35, 36, 37, 38, 39];
  const apart = mannWhitney(low, high);
  assert.ok(apart.p < 0.001, `p ${apart.p}`);
  assert.equal(apart.u, 0);
  const same = mannWhitney(low, [...low].reverse());
  assert.ok(same.p > 0.9, `p ${same.p}`);
  const tied = mannWhitney([1, 1, 1, 1, 1], [1, 1, 1, 1, 1]);
  assert.equal(tied.p, 1);
});

// rows as join_probe's results.json writes them (marks in ms since navigation)
const row = (click, firstFrame, promoted, extra = {}) => ({
  marks: { click: { t: click, bytes: 1 << 20 }, ...(firstFrame ? { firstFrame: { t: firstFrame, bytes: 30 << 20 } } : {}),
    ...(promoted ? { promoted: { t: promoted, bytes: 40 << 20 } } : {}) },
  total: 45 << 20, errors: [], gaps: { joinerStreamMs: 120, joinerOwnMs: 80, keeperMs: 60 }, ...extra,
});

test('armSummary: times from the click, bytes by each mark, gaps, and a visit with no promotion counts as a failed join', () => {
  const s = armSummary([row(1000, 17000, 30000), row(2000, 19000, 33000), row(1000, 18000, null)]);
  assert.deepEqual(s.promotedS, [29, 31]);
  assert.deepEqual(s.firstFrameS, [16, 17, 17]);
  assert.equal(s.failed, 1);
  assert.deepEqual(s.mibByPromotion, [40, 40]);
  assert.deepEqual(s.keeperGapMs, [60, 60, 60]);
  assert.deepEqual(s.joinerOwnGapMs, [80, 80, 80]);
  assert.equal(s.visits, 3);
});

// an arm's summary with these promotion times (s), every join made, gaps as given
const arm = (promotedS, { failed = 0, keeper = 60, joiner = 80 } = {}) => ({
  visits: promotedS.length + failed, promotedS, firstFrameS: promotedS.map((p) => p - 12), failed,
  keeperGapMs: promotedS.map(() => keeper), joinerOwnGapMs: promotedS.map(() => joiner), mibByFirstFrame: [], mibByPromotion: [], mibTotal: [],
});
const firefoxOff = [31, 32, 33, 34, 35, 36, 30, 31, 32, 33, 34, 35];
const firefoxOn = firefoxOff.map((x) => x - 3);
const chromiumOff = [22, 23, 22.5, 23.5, 22, 23, 22.5, 23.5, 22, 23, 22.5, 23.5];

test('decide: on when Firefox promotes 1 s or more sooner (p < 0.05), Chromium no more than 0.5 s later, no more failed joins, gaps no worse', () => {
  const d = decide({ firefox: { off: arm(firefoxOff), on: arm(firefoxOn) }, chromium: { off: arm(chromiumOff), on: arm(chromiumOff.map((x) => x + 0.2)) } });
  assert.equal(d.on, true, d.reasons.join('; '));
});

test('decide: off with the reason when any condition fails', () => {
  const both = (ffOn, chOn) => ({ firefox: { off: arm(firefoxOff), on: ffOn }, chromium: { off: arm(chromiumOff), on: chOn } });
  const small = decide(both(arm(firefoxOff.map((x) => x - 0.5)), arm(chromiumOff)));
  assert.equal(small.on, false);
  assert.match(small.reasons.join(' '), /firefox.*promotion/i);
  const chromiumWorse = decide(both(arm(firefoxOn), arm(chromiumOff.map((x) => x + 1))));
  assert.equal(chromiumWorse.on, false);
  assert.match(chromiumWorse.reasons.join(' '), /chromium.*promotion/i);
  const failed = decide(both(arm(firefoxOn, { failed: 1 }), arm(chromiumOff)));
  assert.equal(failed.on, false);
  assert.match(failed.reasons.join(' '), /failed join/i);
  const gaps = decide(both(arm(firefoxOn, { keeper: 200 }), arm(chromiumOff)));
  assert.equal(gaps.on, false);
  assert.match(gaps.reasons.join(' '), /keeper/i);
  const missing = decide({ firefox: { off: arm(firefoxOff), on: arm(firefoxOn) } });
  assert.equal(missing.on, false);
  assert.match(missing.reasons.join(' '), /chromium/i);
});

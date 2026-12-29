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

// an arm's summary with these promotion times (s), every join made, gaps as given; `retried` of them came only on the page's retry
// after a take-out (no first-try join)
const arm = (promotedS, { failed = 0, keeper = 60, joiner = 80, retried = 0 } = {}) => ({
  visits: promotedS.length + failed, promotedS, firstFrameS: promotedS.map((p) => p - 12), failed,
  firstTryJoined: promotedS.length - retried, firstTryPromotedS: promotedS.slice(retried),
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
  assert.match(failed.reasons.join(' '), /missed on the first try/i);   // a visit with no promotion at all misses its first try too
  const gaps = decide(both(arm(firefoxOn, { keeper: 200 }), arm(chromiumOff)));
  assert.equal(gaps.on, false);
  assert.match(gaps.reasons.join(' '), /keeper/i);
  const missing = decide({ firefox: { off: arm(firefoxOff), on: arm(firefoxOn) } });
  assert.equal(missing.on, false);
  assert.match(missing.reasons.join(' '), /chromium/i);
});

test('armSummary counts made-up visits, visits of a probe run that failed and visits with page errors', () => {
  const s = armSummary([row(1000, 17000, 30000), row(1000, 17000, 30000, { made_up: true }), { marks: {}, errors: ['probe run failed'], probeFailed: true, gaps: {} },
    row(1000, 17000, 30000, { errors: ['RuntimeError: unreachable'] })]);
  assert.equal(s.madeUp, 1);
  assert.equal(s.probeFailed, 1);
  assert.equal(s.crashed, 1);
});

// the decision fails closed: whatever is missing or not a real, whole measurement keeps the flag off, however good the times look
test('decide: missing or too few gap samples keep the flag off', () => {
  const noGaps = (a) => ({ ...a, keeperGapMs: [], joinerOwnGapMs: [] });
  const good = { firefox: { off: arm(firefoxOff), on: arm(firefoxOn) }, chromium: { off: arm(chromiumOff), on: arm(chromiumOff) } };
  const missing = decide({ ...good, firefox: { off: arm(firefoxOff), on: noGaps(arm(firefoxOn)) } });
  assert.equal(missing.on, false);
  assert.match(missing.reasons.join(' '), /gap samples/);
  const few = decide({ ...good, chromium: { off: arm(chromiumOff), on: { ...arm(chromiumOff), keeperGapMs: [60, 60] } } });
  assert.equal(few.on, false);
  assert.match(few.reasons.join(' '), /chromium.*gap samples/);
});

test('decide: a failed probe run, made-up visits or a crashed visitor keep the flag off', () => {
  const good = () => ({ firefox: { off: arm(firefoxOff), on: arm(firefoxOn) }, chromium: { off: arm(chromiumOff), on: arm(chromiumOff) } });
  for (const [k, re] of [['probeFailed', /probe run/], ['madeUp', /made-up/], ['crashed', /page error/]]) {
    const runs = good();
    runs.chromium.off = { ...runs.chromium.off, [k]: 1 };
    const d = decide(runs);
    assert.equal(d.on, false, k);
    assert.match(d.reasons.join(' '), re);
  }
  assert.equal(decide(good()).on, true);
});

test('mannWhitney gives the direction: u1 above its mean when the first sample is the larger', () => {
  const m = mannWhitney([30, 31, 32, 33, 34, 35, 36, 37], [20, 21, 22, 23, 24, 25, 26, 27]);
  assert.ok(m.u1 > m.mu);
  assert.ok(mannWhitney([20, 21, 22, 23, 24, 25, 26, 27], [30, 31, 32, 33, 34, 35, 36, 37]).u1 < m.mu);
});

test('decide: the flag stays off when Firefox is not faster on the whole with it, however the medians fall', () => {
  // the review's bimodal case: off twelve 10 s and twelve 50 s (median 30), on thirteen 28 s and eleven 100 s (median 28)
  const off = arm([...Array(12).fill(10), ...Array(12).fill(50)]), on = arm([...Array(13).fill(28), ...Array(11).fill(100)]);
  const d = decide({ firefox: { off, on }, chromium: { off: arm(chromiumOff), on: arm(chromiumOff) } });
  assert.equal(d.on, false);
  assert.match(d.reasons.join(' '), /firefox.*promotion/);
});

test('armSummary: a visit with no total (null) has none, not 0 MiB', () => {
  assert.deepEqual(armSummary([row(1000, 17000, 30000, { total: null })]).mibTotal, []);
});

test('armSummary: a join promoted on its first try counts in firstTryJoined; one promoted only after the page tried again does not, and is no failed join', () => {
  const s = armSummary([row(1000, 17000, 30000, { tries: 1, promotedTry: 1 }), row(1000, 17000, 95000, { tries: 2, promotedTry: 2 }),
    row(1000, 17000, null, { tries: 2, promotedTry: null })]);
  assert.equal(s.firstTryJoined, 1);
  assert.equal(s.failed, 1);
  assert.deepEqual(s.firstTryPromotedS, [29]);
});

test('decide: an arm whose joins came only on the page\'s retry after a take-out is judged by its first tries, and keeps the flag off', () => {
  const retriesOnly = arm(firefoxOn, { retried: firefoxOn.length });
  const d = decide({ firefox: { off: arm(firefoxOff), on: retriesOnly }, chromium: { off: arm(chromiumOff), on: arm(chromiumOff) } });
  assert.equal(d.on, false);
  assert.match(d.reasons.join(' '), /firefox.*first.try/i);
  // one first try taken out: more joins missed on the first try with the flag than without
  const some = decide({ firefox: { off: arm(firefoxOff), on: arm(firefoxOn, { retried: 1 }) }, chromium: { off: arm(chromiumOff), on: arm(chromiumOff) } });
  assert.equal(some.on, false);
  assert.match(some.reasons.join(' '), /first.try/i);
});

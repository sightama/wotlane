// ABOUTME: Statistics of a browser A/B of join_probe runs: medians, the Mann-Whitney U test, an arm's summary of its visits, and the
// ABOUTME: decision rule of the --state-at-fight A/B (state_at_fight_ab.mjs), written down before any run.

export function median(xs) {
  if (!xs.length) return NaN;
  const s = [...xs].sort((a, b) => a - b), m = s.length >> 1;
  return s.length % 2 ? s[m] : (s[m - 1] + s[m]) / 2;
}

// the standard normal distribution's cumulative function (Abramowitz and Stegun 7.1.26, error below 1.5e-7)
function normalCdf(z) {
  const x = Math.abs(z) / Math.SQRT2, t = 1 / (1 + 0.3275911 * x);
  const erf = 1 - (((((1.061405429 * t - 1.453152027) * t) + 1.421413741) * t - 0.284496736) * t + 0.254829592) * t * Math.exp(-x * x);
  return z >= 0 ? (1 + erf) / 2 : (1 - erf) / 2;
}

// Mann-Whitney U, two-sided, by the normal approximation with the tie and continuity corrections: u is the smaller U, p the chance of a
// difference at least this large between two samples of one distribution; u1 (a's U) against mu says which way: above, a is the larger
export function mannWhitney(a, b) {
  const all = [...a.map((v) => [v, 0]), ...b.map((v) => [v, 1])].sort((x, y) => x[0] - y[0]);
  const n1 = a.length, n2 = b.length, n = n1 + n2;
  let r1 = 0, ties = 0;
  for (let i = 0; i < n;) {
    let j = i;
    while (j < n && all[j][0] === all[i][0]) ++j;
    const rank = (i + 1 + j) / 2, t = j - i;
    ties += t * t * t - t;
    for (let k = i; k < j; ++k) if (all[k][1] === 0) r1 += rank;
    i = j;
  }
  const u1 = r1 - (n1 * (n1 + 1)) / 2, mu = (n1 * n2) / 2;
  const sigma = Math.sqrt(((n1 * n2) / 12) * (n + 1 - ties / (n * (n - 1))));
  if (!(sigma > 0)) return { u: Math.min(u1, n1 * n2 - u1), u1, mu, z: 0, p: 1 };
  const z = Math.max(0, (Math.abs(u1 - mu) - 0.5) / sigma);
  return { u: Math.min(u1, n1 * n2 - u1), u1, mu, z, p: Math.min(1, 2 * (1 - normalCdf(z))) };
}

const MiB = (b) => b / (1 << 20);

// one arm's visits (join_probe results.json rows): seconds from the Join click to the first stream frame and to the promotion, MiB over
// the visitor's line by each and in all, the worst frame gaps (the joiner on the stream and on its own game, the keeper during the
// visit), the failed joins (no promotion), the joins promoted on the game's first join (none after a take-out and the page's retry), and
// the visits that are no whole measurement: made up (a dry run's), of a probe run that failed (join_probe exited badly or gave fewer
// visits than asked), or with page errors (a crashed visitor)
export function armSummary(rows) {
  const since = (r, k) => (r.marks?.[k] && r.marks?.click ? (r.marks[k].t - r.marks.click.t) / 1000 : null);
  const kept = (f) => rows.map(f).filter((v) => v !== null && v !== undefined);
  return {
    visits: rows.length,
    failed: rows.filter((r) => !r.marks?.promoted).length,
    firstTryJoined: rows.filter((r) => r.promotedTry === 1).length,   // promoted on the game's first join: no retry after a take-out
    promotedS: kept((r) => since(r, 'promoted')),
    firstTryPromotedS: kept((r) => (r.promotedTry === 1 ? since(r, 'promoted') : null)),
    firstFrameS: kept((r) => since(r, 'firstFrame')),
    mibByFirstFrame: kept((r) => (r.marks?.firstFrame ? MiB(r.marks.firstFrame.bytes) : null)),
    mibByPromotion: kept((r) => (r.marks?.promoted ? MiB(r.marks.promoted.bytes) : null)),
    mibTotal: kept((r) => (r.total == null ? null : MiB(r.total))),
    joinerStreamGapMs: kept((r) => r.gaps?.joinerStreamMs),
    joinerOwnGapMs: kept((r) => r.gaps?.joinerOwnMs),
    keeperGapMs: kept((r) => r.gaps?.keeperMs),
    madeUp: rows.filter((r) => r.made_up).length,
    probeFailed: rows.filter((r) => r.probeFailed).length,
    crashed: rows.filter((r) => !r.probeFailed && (r.errors?.length ?? 0) > 0).length,
  };
}

// The rule, fixed before the first run. The flag goes on only if every condition holds; otherwise it stays off, with the reasons. A join
// counts only on its first try: one promoted after a take-out and the page's retry is a missed join, and its time is not counted:
// - Firefox (whose slow promotion it is for): the median Join-to-promotion is at least 1.0 s shorter with the flag, and the
//   Mann-Whitney test of the two arms gives p < 0.05 in that direction (the off arm the slower on the whole);
// - Chromium: the median Join-to-promotion is no more than 0.5 s longer with the flag;
// - in each browser, no more joins missed on the first try with the flag than without;
// - in each browser, the median worst frame gap of the keeper (the others) and of the joiner on its own game grows by no more than 50 ms;
// - each arm has at least RULE.minVisits first-try promotions, and as many of each gap's samples.
// It fails closed: an arm with a made-up visit, a visit of a failed probe run or a visit with page errors keeps the flag off, and so does
// anything that cannot be compared (no samples).
export const RULE = {
  firefoxGainS: 1.0, firefoxP: 0.05, chromiumLossS: 0.5, gapGrowthMs: 50, minVisits: 8,
};

export function decide(byBrowser) {
  const reasons = [], numbers = [];
  for (const browser of ['firefox', 'chromium']) {
    const b = byBrowser[browser];
    if (!b?.off || !b?.on) { reasons.push(`${browser}: no runs of both arms`); continue; }
    const { off, on } = b;
    for (const [arm, s] of [['off', off], ['on', on]]) {
      if (s.madeUp > 0) reasons.push(`${browser} ${arm}: ${s.madeUp} made-up visit(s) (a dry run's results): not a measurement`);
      if (s.probeFailed > 0) reasons.push(`${browser} ${arm}: ${s.probeFailed} visit(s) of a probe run that failed`);
      if (s.crashed > 0) reasons.push(`${browser} ${arm}: ${s.crashed} visit(s) with page errors (a crashed visitor)`);
    }
    const missed = (s) => s.visits - s.firstTryJoined;
    if (missed(on) > missed(off)) reasons.push(`${browser}: ${missed(on)} join(s) missed on the first try on, ${missed(off)} off`);
    const offS = off.firstTryPromotedS, onS = on.firstTryPromotedS;
    if (offS.length < RULE.minVisits || onS.length < RULE.minVisits) {
      reasons.push(`${browser}: too few first-try promotions (${offS.length} off, ${onS.length} on; ${RULE.minVisits} each needed)`);
      continue;
    }
    const gain = median(offS) - median(onS), mw = mannWhitney(offS, onS);
    numbers.push(`${browser}: first-try promotion median ${median(offS).toFixed(1)} s off, ${median(onS).toFixed(1)} s on (p ${mw.p.toFixed(3)})`);
    if (browser === 'firefox' && !(gain >= RULE.firefoxGainS && mw.p < RULE.firefoxP && mw.u1 > mw.mu))
      reasons.push(`firefox: promotion ${gain.toFixed(1)} s sooner by median (p ${mw.p.toFixed(3)}, ${mw.u1 > mw.mu ? 'faster' : 'not faster'} on the whole); `
        + `${RULE.firefoxGainS} s, p < ${RULE.firefoxP} and faster on the whole needed`);
    if (browser === 'chromium' && !(-gain <= RULE.chromiumLossS))
      reasons.push(`chromium: promotion ${(-gain).toFixed(1)} s later; no more than ${RULE.chromiumLossS} s allowed`);
    for (const [k, who] of [['keeperGapMs', 'keeper'], ['joinerOwnGapMs', 'joiner on its own game']]) {
      if (off[k].length < RULE.minVisits || on[k].length < RULE.minVisits) {
        reasons.push(`${browser}: too few gap samples of the ${who} (${off[k].length} off, ${on[k].length} on; ${RULE.minVisits} each needed)`);
        continue;
      }
      const grow = median(on[k]) - median(off[k]);
      if (!(grow <= RULE.gapGrowthMs)) reasons.push(`${browser}: the ${who}'s worst frame gap ${grow.toFixed(0)} ms longer; ${RULE.gapGrowthMs} ms allowed`);
    }
  }
  return { on: reasons.length === 0, reasons, numbers };
}

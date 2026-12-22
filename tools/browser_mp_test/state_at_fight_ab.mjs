// ABOUTME: Browser A/B of wotm_server --state-at-fight: join_probe runs with the flag off and on, alternating, headless, in Firefox and
// ABOUTME: Chromium; per arm the Join-to-play times, worst frame gaps, bytes and failed joins, and the decision of a rule fixed beforehand.
import { spawn, spawnSync } from 'node:child_process';
import { existsSync, mkdirSync, mkdtempSync, readFileSync, writeFileSync, createWriteStream, rmSync } from 'node:fs';
import { tmpdir, loadavg, cpus } from 'node:os';
import { join, resolve, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';
import { REPO } from './lib/infra.mjs';
import { abPlan, guardReasons, probeOutcome } from './lib/ab_plan.mjs';
import { armSummary, decide, median, RULE } from './lib/ab_stats.mjs';

const HERE = dirname(fileURLToPath(import.meta.url));
const HELP = `Usage: node tools/browser_mp_test/state_at_fight_ab.mjs [options]
Runs tools/browser_mp_test/join_probe.mjs with wotm_server --state-at-fight off and on, in turn (each block runs both arms in each
browser, the first arm alternating from block to block), and decides from the visits whether the flag goes on, by the rule printed
and written to <out>/rule.txt before the first run. Headless and muted (join_probe's own pages); nothing opens on screen.
It is a timing measurement: run it alone on a quiet machine, through the slot queue, for example
  ~/projects/agent-ops/bin/heavy-run --exclusive -- node tools/browser_mp_test/state_at_fight_ab.mjs
It refuses to start while the Teamfight Tactics client or gaming_mode.sh runs.

  --browsers <list>  comma-separated, of firefox and chromium (default firefox,chromium; the rule needs both)
  --blocks N         blocks of runs (default 4): each arm gets N probe runs per browser
  --visitors K       visitors per probe run (default 3): N * K visits per arm and browser (default 12)
  --mbps N --delay MS --fight S   join_probe's line and fight before the first visitor (defaults 20, 15, 20)
  --server <path>    the wotm_server that has --state-at-fight (default <repo>/native/net/build/wotm_server)
  --dist <dir> --runtime <dir> --data <dir>   as join_probe (the dist and the runtime's copy must be one build)
  --out <dir>        rule.txt, each probe run's folder and log, report.txt and report.json (default a temporary folder)
  --dry-run          opens no browser and starts no server: checks the guards and what the runs need, prints the plan, and runs the
                     summary and the decision on made-up visits (labelled so; they keep the flag off), to test this script
Exit status: 0 with the decision made (either way), 1 when a probe run failed to give results, 2 on bad options, 3 when it refuses
to start (a guard, or something the runs need is missing).`;

const args = process.argv.slice(2);
if (args.includes('-h') || args.includes('--help')) { console.log(HELP); process.exit(0); }
const opt = (name, dflt) => { const i = args.indexOf(`--${name}`); return i >= 0 ? args[i + 1] : dflt; };
const dryRun = args.includes('--dry-run');
const browsers = opt('browsers', 'firefox,chromium').split(',').filter(Boolean);
const blocks = Number(opt('blocks', '4')), visitors = Number(opt('visitors', '3'));
const mbps = opt('mbps', '20'), delay = opt('delay', '15'), fight = opt('fight', '20');
const server = resolve(opt('server', join(REPO, 'native/net/build/wotm_server')));
const dist = resolve(opt('dist', join(REPO, 'runtime/web_dist')));
const runtime = resolve(opt('runtime', join(REPO, 'runtime')));
const data = resolve(opt('data', join(REPO, 'runtime/prod_site/data')));
if (!browsers.length || browsers.some((b) => !['firefox', 'chromium'].includes(b)) || !(blocks >= 1) || !(visitors >= 1)) {
  console.error(HELP);
  process.exit(2);
}

// what stops a run from starting: the guards, and what the runs need
const ps = spawnSync('ps', ['-axo', 'command='], { encoding: 'utf8' });
const refusals = guardReasons(ps.error || ps.status !== 0 ? null : ps.stdout.split('\n'));
const needs = [];
const help = existsSync(server) ? spawnSync(server, ['--help'], { encoding: 'utf8', timeout: 5000 }) : null;
if (!help) needs.push(`no wotm_server at ${server}`);
else if (!`${help.stdout}${help.stderr}`.includes('--state-at-fight')) needs.push(`${server} has no --state-at-fight`);
const readText = (p) => { try { return readFileSync(p, 'utf8').trim(); } catch { return null; } };
const distSim = (() => { try { return JSON.parse(readFileSync(join(dist, 'version.json'), 'utf8')).sim; } catch { return null; } })();
const copySim = readText(join(runtime, 'build_dev/ps2xRuntime/wotm.buildid'));
if (!distSim) needs.push(`no ${join(dist, 'version.json')}`);
if (!copySim) needs.push(`no ${join(runtime, 'build_dev/ps2xRuntime/wotm.buildid')}`);
if (distSim && copySim && distSim !== copySim) needs.push(`the dist (${distSim}) and the copy (${copySim}) are of different builds`);
if (!existsSync(data)) needs.push(`no data folder ${data}`);

const plan = abPlan({ browsers, blocks });
// the run's folder: made only once the run may start (or for a dry run), and a temporary one only when --out is not given
const outGiven = opt('out', null);
const out = outGiven ? resolve(outGiven) : join(tmpdir(), 'state-at-fight-ab-<made at the start>');
const probeArgs = (p, base = out) => ['--browser', p.browser, '--runs', String(visitors), '--mbps', mbps, '--delay', delay, '--fight', fight,
  '--server', server, '--dist', dist, '--runtime', runtime, '--data', data, '--out', join(base, `${p.block}-${p.browser}-${p.arm}`),
  ...(p.arm === 'on' ? ['--server-arg', '--state-at-fight'] : [])];

const rule = [
  `state-at-fight A/B, ${new Date().toISOString()}: ${blocks} block(s) x ${visitors} visitor(s) per arm and browser (${blocks * visitors} visits each), `
    + `${mbps} Mbit/s, ${Number(delay) * 2} ms round trip, ${fight} s of fight first; machine load ${loadavg().map((x) => x.toFixed(1)).join(' ')} on ${cpus().length} cores`,
  'The flag goes on only if all of these hold; otherwise it stays off, with the reasons:',
  `- Firefox: the median Join-to-promotion is at least ${RULE.firefoxGainS} s shorter with the flag, and the Mann-Whitney test of the two arms gives p < ${RULE.firefoxP};`,
  `- Chromium: the median Join-to-promotion is no more than ${RULE.chromiumLossS} s longer with the flag;`,
  '- in each browser, no more failed joins (a visit with no promotion) with the flag than without;',
  `- in each browser, the median worst frame gap of the keeping member and of the joiner on its own game grows by no more than ${RULE.gapGrowthMs} ms;`,
  `- each arm has at least ${RULE.minVisits} promotions in each browser.`,
  'Reported besides, not in the rule: Join to the first stream frame, MiB over the joiner\'s line by its first frame, by its promotion and in all, and the joiner\'s worst gap on the stream.',
].join('\n');
console.log(rule);
console.log(`\nplan (${plan.length} probe runs; logs in ${out}):`);
for (const p of plan) console.log(`  ${p.block} ${p.browser.padEnd(8)} ${p.arm.padEnd(3)}  node join_probe.mjs ${probeArgs(p).join(' ')}`);

if (refusals.length || needs.length) {
  const all = [...refusals, ...needs];
  console.log(`\n${dryRun ? 'a real run would refuse to start' : 'refusing to start'}:\n${all.map((w) => `  - ${w}`).join('\n')}`);
  if (!dryRun) process.exit(3);
}
const runOut = outGiven ? out : mkdtempSync(join(tmpdir(), 'state-at-fight-ab-'));
mkdirSync(runOut, { recursive: true });
writeFileSync(join(runOut, 'rule.txt'), `${rule}\n`);

// one probe run: its visits and whether it was whole (lib/ab_plan.mjs probeOutcome; a failed run's visits are marked, and each visit it
// did not give is a failed join)
function runProbe(p) {
  const dir = join(runOut, `${p.block}-${p.browser}-${p.arm}`);
  mkdirSync(dir, { recursive: true });
  rmSync(join(dir, 'results.json'), { force: true });   // never a leftover one (an earlier run's, a dry run's made-up visits)
  if (dryRun) {
    // made-up visits, so that the summary and the decision run: the flag 3 s sooner in Firefox, the same in Chromium
    const rows = Array.from({ length: visitors }, (_, i) => {
      const base = p.browser === 'firefox' ? 31000 : 22500, promoted = base + i * 400 + p.block * 100 - (p.arm === 'on' && p.browser === 'firefox' ? 3000 : 0);
      return { n: i + 1, made_up: true, marks: { click: { t: 1000, bytes: 1 << 20 }, firstFrame: { t: 17000, bytes: 36 << 20 }, promoted: { t: promoted, bytes: 42 << 20 } },
        total: 46 << 20, errors: [], gaps: { joinerStreamMs: 90, joinerOwnMs: 70, keeperMs: 45 } };
    });
    writeFileSync(join(dir, 'results.json'), JSON.stringify({ made_up: true, rows }, null, 2) + '\n');
    return Promise.resolve({ rows, ok: true });
  }
  return new Promise((done) => {
    const log = createWriteStream(join(dir, 'probe.log'));
    let settled = false;
    const finish = (rows, why) => {
      if (settled) return;
      settled = true;
      log.end();
      console.log(`  ${p.block} ${p.browser} ${p.arm}: ${why}`);
      done(rows);
    };
    const child = spawn(process.execPath, [join(HERE, 'join_probe.mjs'), ...probeArgs(p, runOut)], { stdio: ['ignore', 'pipe', 'pipe'] });
    child.stdout.pipe(log, { end: false }), child.stderr.pipe(log, { end: false });
    child.on('error', (e) => finish(probeOutcome({ code: null, parsed: null, visitors }), `could not start (${e.message}); see ${join(dir, 'probe.log')}`));
    child.on('close', (code) => {
      let parsed = null;
      try { parsed = JSON.parse(readFileSync(join(dir, 'results.json'), 'utf8')); } catch {}
      const o = probeOutcome({ code, parsed, visitors });
      finish(o, `${o.rows.filter((r) => !r.errors?.includes('probe run failed')).length} of ${visitors} visit(s), exit ${code}${o.ok ? '' : `: failed; see ${join(dir, 'probe.log')}`}`);
    });
  });
}

const byArm = {};
let lost = 0;
console.log(dryRun ? '\nruns (dry run: made-up visits, no browser):' : '\nruns:');
for (const p of plan) {
  const { rows, ok } = await runProbe(p);
  const key = `${p.browser}/${p.arm}`;
  byArm[key] = byArm[key] || [];
  byArm[key].push(...rows);   // a failed run's visits keep the flag off (lib/ab_stats.mjs decide)
  if (!ok) lost++;
}

const summaries = {};
for (const b of browsers) summaries[b] = { off: armSummary(byArm[`${b}/off`] || []), on: armSummary(byArm[`${b}/on`] || []) };
const decision = decide(summaries);
const f = (xs, d = 1) => (xs.length ? median(xs).toFixed(d) : 'n/a');
const lines = [dryRun ? 'REPORT OF MADE-UP VISITS (dry run): not a measurement' : 'report', ''];
for (const b of browsers)
  for (const arm of ['off', 'on']) {
    const s = summaries[b][arm];
    lines.push(`${b} ${arm}: ${s.visits} visit(s), ${s.failed} failed join(s); medians: Join to first frame ${f(s.firstFrameS)} s, to promotion ${f(s.promotedS)} s; `
      + `MiB by first frame ${f(s.mibByFirstFrame)}, by promotion ${f(s.mibByPromotion)}, in all ${f(s.mibTotal)}; worst frame gap: joiner on the stream `
      + `${f(s.joinerStreamGapMs, 0)} ms, on its own game ${f(s.joinerOwnGapMs, 0)} ms, keeper ${f(s.keeperGapMs, 0)} ms`);
  }
lines.push('', ...decision.numbers, '', decision.on ? 'DECISION: the flag goes on (every condition of rule.txt holds)'
  : `DECISION: the flag stays off:\n${decision.reasons.map((r) => `  - ${r}`).join('\n')}`);
if (lost) lines.push(`${lost} probe run(s) gave no results (counted as failed joins)`);
writeFileSync(join(runOut, 'report.txt'), `${lines.join('\n')}\n`);
writeFileSync(join(runOut, 'report.json'), JSON.stringify({ dryRun, summaries, decision, lost }, null, 2) + '\n');
console.log(`\n${lines.join('\n')}\nreport: ${join(runOut, 'report.txt')}`);
process.exit(lost ? 1 : 0);

// ABOUTME: Tests for lib/ab_plan.mjs: the order of the state-at-fight A/B's probe runs (arms alternating) and the guards that keep it
// ABOUTME: from starting while Lane plays. Run with `node --test tools/browser_mp_test/test/`.
import test from 'node:test';
import assert from 'node:assert/strict';
import { abPlan, guardReasons, probeOutcome, parseAbArgs, runLimited } from '../lib/ab_plan.mjs';

test('abPlan: each block runs both arms in each browser, the arms in turn first (off-on, then on-off), browsers interleaved', () => {
  const plan = abPlan({ browsers: ['firefox', 'chromium'], blocks: 2 });
  assert.deepEqual(plan.map((p) => `${p.block}:${p.browser}:${p.arm}`), [
    '1:firefox:off', '1:firefox:on', '1:chromium:off', '1:chromium:on',
    '2:firefox:on', '2:firefox:off', '2:chromium:on', '2:chromium:off',
  ]);
  const count = (arm) => plan.filter((p) => p.arm === arm).length;
  assert.equal(count('off'), count('on'));
});

test('guardReasons: the Teamfight Tactics client or gaming_mode.sh running refuses the start; neither, none', () => {
  const quiet = ['/sbin/launchd', '/usr/bin/node tools/x.mjs', '/bin/zsh'];
  assert.deepEqual(guardReasons(quiet), []);
  const tft = [...quiet, '/Applications/Teamfight Tactics.app/Contents/MacOS/TFTClient-Mac-Shipping'];
  assert.match(guardReasons(tft).join(' '), /Teamfight Tactics/);
  const gaming = [...quiet, '/bin/bash /Users/vulcan/.claude/handoffs/bin/gaming_mode.sh'];
  assert.match(guardReasons(gaming).join(' '), /gaming_mode\.sh/);
  assert.equal(guardReasons([...tft, gaming.at(-1)]).length, 2);
  // a command that only names the script (an editor, a grep) is not it running
  assert.deepEqual(guardReasons([...quiet, 'grep gaming_mode.sh notes.txt', 'vim gaming_mode.sh']), []);
});

test('guardReasons: gaming_mode.sh run with shell flags is still it; when the processes cannot be listed, it refuses', () => {
  assert.match(guardReasons(['/bin/bash -e /Users/x/gaming_mode.sh']).join(' '), /gaming_mode\.sh/);
  assert.match(guardReasons(['bash -x -e gaming_mode.sh --quiet']).join(' '), /gaming_mode\.sh/);
  assert.match(guardReasons(null).join(' '), /could not list/);
});

test('probeOutcome: a whole run is kept; a bad exit, fewer visits, no results or made-up ones are a failed run, each missing visit a failed join', () => {
  const v = (n) => ({ n, marks: { promoted: { t: 1 } }, errors: [] });
  const whole = probeOutcome({ code: 0, parsed: { rows: [v(1), v(2), v(3)] }, visitors: 3 });
  assert.equal(whole.ok, true);
  assert.equal(whole.rows.length, 3);
  assert.ok(whole.rows.every((r) => !r.probeFailed));
  const crashed = probeOutcome({ code: 1, parsed: { rows: [v(1)] }, visitors: 3 });   // gave up after one visitor
  assert.equal(crashed.ok, false);
  assert.equal(crashed.rows.length, 3);
  assert.ok(crashed.rows.every((r) => r.probeFailed));
  assert.equal(crashed.rows.filter((r) => !r.marks.promoted).length, 2);
  const short = probeOutcome({ code: 0, parsed: { rows: [v(1), v(2)] }, visitors: 3 });
  assert.equal(short.ok, false);
  const none = probeOutcome({ code: 0, parsed: null, visitors: 3 });
  assert.equal(none.ok, false);
  assert.equal(none.rows.length, 3);
  const madeUp = probeOutcome({ code: 0, parsed: { made_up: true, rows: [v(1), v(2), v(3)] }, visitors: 3 });
  assert.equal(madeUp.ok, false);
  assert.ok(madeUp.rows.every((r) => r.probeFailed && !r.marks.promoted));
  const notRows = probeOutcome({ code: 0, parsed: { rows: 'x' }, visitors: 3 });
  assert.equal(notRows.ok, false);
});

test('guardReasons: gaming_mode.sh run through env, or with a shell option that takes a value, is still it', () => {
  assert.match(guardReasons(['/usr/bin/env bash /x/gaming_mode.sh']).join(' '), /gaming_mode\.sh/);
  assert.match(guardReasons(['bash -o pipefail /x/gaming_mode.sh']).join(' '), /gaming_mode\.sh/);
});

test('parseAbArgs: the defaults, and bad options refused with the reason', () => {
  const ok = parseAbArgs([]);
  assert.equal(ok.error, undefined);
  assert.deepEqual([ok.browsers, ok.blocks, ok.visitors, ok.mbps, ok.delay, ok.fight], [['firefox', 'chromium'], 4, 3, 20, 15, 20]);
  for (const bad of [['--blocks', '1.5'], ['--visitors', '0'], ['--browsers', 'firefox,firefox'], ['--browsers', 'safari'], ['--mbps', '-1'],
    ['--delay', 'x'], ['--fight', 'NaN'], ['--out'], ['--server']])
    assert.ok(parseAbArgs(bad).error, bad.join(' '));
  assert.equal(parseAbArgs(['--out', '/tmp/x', '--dry-run']).dryRun, true);
});

test('runLimited: a probe past its limit is ended with every process of its group, its own children included, and reported as timed out', async () => {
  const { mkdtempSync, readFileSync, existsSync } = await import('node:fs');
  const { tmpdir } = await import('node:os');
  const { join } = await import('node:path');
  const dir = mkdtempSync(join(tmpdir(), 'run-limited-'));
  const pids = join(dir, 'pids');
  const t0 = Date.now();
  const r = await runLimited(process.execPath, [new URL('./fixtures/hung_probe.mjs', import.meta.url).pathname, pids], { logPath: join(dir, 'log'), limitMs: 1500, graceMs: 500 });
  assert.equal(r.timedOut, true);
  assert.ok(Date.now() - t0 < 10000);
  assert.ok(existsSync(pids));
  const alive = (pid) => { try { process.kill(pid, 0); return true; } catch { return false; } };
  const [probe, child] = readFileSync(pids, 'utf8').trim().split(' ').map(Number);
  for (let i = 0; i < 50 && (alive(probe) || alive(child)); ++i) await new Promise((res) => setTimeout(res, 100));
  assert.equal(alive(probe), false);
  assert.equal(alive(child), false);
  const quick = await runLimited(process.execPath, ['-e', 'process.exit(4)'], { logPath: join(dir, 'log2'), limitMs: 5000 });
  assert.deepEqual([quick.code, quick.timedOut], [4, false]);
});

test('parseAbArgs: a blank value is refused, not read as 0', () => {
  for (const k of ['--mbps', '--delay', '--fight', '--blocks', '--visitors', '--probe-timeout']) assert.ok(parseAbArgs([k, ' ']).error, k);
  assert.equal(parseAbArgs([]).probeTimeout, 900);
});

test('probeOutcome: a run past its limit says so in each visit it did not give', () => {
  const o = probeOutcome({ code: null, parsed: null, visitors: 2, why: 'timed out' });
  assert.equal(o.ok, false);
  assert.deepEqual(o.rows.map((r) => r.errors), [['timed out'], ['timed out']]);
});

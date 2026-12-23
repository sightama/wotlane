// ABOUTME: The state-at-fight A/B's order of probe runs (state_at_fight_ab.mjs: arms alternating, browsers interleaved) and the
// ABOUTME: guards that refuse its start while Lane plays, its options, and a probe run held to a wall-clock limit (its whole process group).
import { spawn } from 'node:child_process';
import { createWriteStream } from 'node:fs';

// Each block runs both arms in each browser; the arm that goes first alternates from block to block (off-on, then on-off), so a drift
// of the machine over the session falls on both arms alike
export function abPlan({ browsers, blocks }) {
  const plan = [];
  for (let block = 1; block <= blocks; ++block)
    for (const browser of browsers)
      for (const arm of block % 2 ? ['off', 'on'] : ['on', 'off'])
        plan.push({ block, browser, arm });
  return plan;
}

// Why the A/B must not start, from the machine's process command lines (ps -axo command=): the Teamfight Tactics client running (Lane
// plays), or gaming_mode.sh running (the orchestrator keeps the Mac light for a game), its shell's flags or not. A command that only
// names them is not them (a shell started through env, or with options, is a shell). `commands` null (ps failed): the guards cannot be checked, so it refuses
const GUARDS = [
  [/\.app\/Contents\/MacOS\/TFTClient/, 'the Teamfight Tactics client is running (Lane plays)'],
  [/^((\S*\/)?env\s+)?(\S*\/)?(ba|z)?sh(\s+(-o\s+\S+|-\S+))*\s+(\S*\/)?gaming_mode\.sh(\s|$)|^(\S*\/)?gaming_mode\.sh(\s|$)/,
    'gaming_mode.sh is running (the Mac is kept light for a game)'],
];
export function guardReasons(commands) {
  if (!commands) return ['could not list the processes (ps failed): the guards cannot be checked'];
  return GUARDS.filter(([re]) => commands.some((c) => re.test(c))).map(([, why]) => why);
}

// What one join_probe run gave, from its exit status and its results.json (null when there is none): its visits, and whether it is a
// whole run (exit 0 and as many visits as asked, real ones). A failed run's visits are marked probeFailed and each visit it did not give
// counts as a failed join (`why`: 'timed out' for a run past its limit), so the decision (lib/ab_stats.mjs decide) never takes it for a
// measurement. Made-up visits (a dry run's, left in the folder) are none
export function probeOutcome({ code, parsed, visitors, why = 'probe run failed' }) {
  const rows = Array.isArray(parsed?.rows) && !parsed.made_up ? parsed.rows : [];
  const ok = code === 0 && rows.length === visitors;
  if (ok) return { rows, ok };
  const failed = rows.map((r) => ({ ...r, probeFailed: true }));
  for (let i = failed.length; i < visitors; ++i) failed.push({ marks: {}, errors: [why], gaps: {}, probeFailed: true });
  return { rows: failed, ok };
}

// state_at_fight_ab.mjs's options: { browsers, blocks, visitors, mbps, delay, fight, out, server, dist, runtime, data, dryRun }, or
// { error } for an option with no value, a count that is not a whole number of at least 1, a line figure that is not a number of at
// least 0, or browsers other than firefox and chromium, each once
export function parseAbArgs(args) {
  const valued = ['browsers', 'blocks', 'visitors', 'mbps', 'delay', 'fight', 'probe-timeout', 'out', 'server', 'dist', 'runtime', 'data'];
  const got = {};
  for (let i = 0; i < args.length; ++i) {
    const name = args[i].startsWith('--') ? args[i].slice(2) : null;
    if (name === 'dry-run') { got.dryRun = true; continue; }
    if (!valued.includes(name)) return { error: `unknown option ${args[i]}` };
    if (i + 1 >= args.length || args[i + 1].startsWith('--') || args[i + 1].trim() === '') return { error: `--${name} needs a value` };
    got[name] = args[++i];
  }
  const browsers = (got.browsers ?? 'firefox,chromium').split(',').filter(Boolean);
  if (!browsers.length || browsers.some((b) => !['firefox', 'chromium'].includes(b)) || new Set(browsers).size !== browsers.length)
    return { error: `--browsers takes firefox and chromium, each once (got ${got.browsers})` };
  const whole = (k, d) => { const v = Number(got[k] ?? d); return Number.isInteger(v) && v >= 1 ? v : null; };
  const figure = (k, d) => { const v = Number(got[k] ?? d); return Number.isFinite(v) && v >= 0 ? v : null; };
  const out = { browsers, blocks: whole('blocks', 4), visitors: whole('visitors', 3), mbps: figure('mbps', 20), delay: figure('delay', 15),
    fight: figure('fight', 20), probeTimeout: whole('probe-timeout', 900), out: got.out ?? null, server: got.server, dist: got.dist, runtime: got.runtime, data: got.data, dryRun: !!got.dryRun };
  for (const [k, o] of [['blocks', 'blocks'], ['visitors', 'visitors'], ['probe-timeout', 'probeTimeout']])
    if (out[o] === null) return { error: `--${k} takes a whole number of at least 1 (got ${got[k]})` };
  for (const k of ['mbps', 'delay', 'fight']) if (out[k] === null) return { error: `--${k} takes a number of at least 0 (got ${got[k]})` };
  return out;
}

// Runs `cmd args` as a process group of its own, its output to `logPath`, and resolves { code, timedOut } once it ended and its log is on
// disk. Past `limitMs` of wall time (a page that hung holds a probe for good) the whole group is ended, its own children included: TERM,
// then KILL after `graceMs`. Nothing is ended by name
export function runLimited(cmd, args, { logPath, limitMs, graceMs = 10000 }) {
  return new Promise((done) => {
    const log = createWriteStream(logPath);
    let timedOut = false, settled = false, killTimer = null;
    const child = spawn(cmd, args, { stdio: ['ignore', 'pipe', 'pipe'], detached: true });
    const group = (sig) => { try { process.kill(-child.pid, sig); } catch {} };
    const finish = (code) => {
      if (settled) return;
      settled = true;
      clearTimeout(limit), clearTimeout(killTimer);
      group('SIGKILL');   // anything of the group still there (a child that outlived the probe)
      log.end(() => done({ code, timedOut }));
    };
    const limit = setTimeout(() => {
      timedOut = true;
      log.write(`\n[ab] timed out after ${limitMs} ms: the probe's process group is ended\n`);
      group('SIGTERM');
      killTimer = setTimeout(() => group('SIGKILL'), graceMs);
    }, limitMs);
    child.stdout.pipe(log, { end: false }), child.stderr.pipe(log, { end: false });
    child.on('error', (e) => { log.write(`could not start: ${e.message}\n`); finish(null); });
    child.on('close', (code) => finish(code));
  });
}

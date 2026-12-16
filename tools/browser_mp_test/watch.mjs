#!/usr/bin/env node
// ABOUTME: Spectator check: a local wotm_server --world and a built site; N headless muted members fight in the global world, watchers come
// ABOUTME: mid-fight (one gets the kept state, one past the cap is refused), and the run checks their hashes, the members' waits and the rotation.
import { spawn } from 'node:child_process';
import { mkdirSync, mkdtempSync, openSync, readFileSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import os from 'node:os';
import { parseArgs } from 'node:util';
import { freePort, launchBrowsers, launchFirefox, loadPlaywright, REPO } from './lib/infra.mjs';
import { envInit } from './lib/player.mjs';

const USAGE = `Usage: node tools/browser_mp_test/watch.mjs --site <built web_dist> --data <folder with game.iso and SCUS_971.97> [options]
  --members N          players in the world (1 to 4; default 2)       --firefox K  the last K members in Firefox (the rest in Chromium)
  --watcher chromium|firefox   the first watcher's browser (default firefox; the second watcher takes the other one)
  --watch-after S      seconds of fight before the first watcher comes (default 20)   --run-after S  seconds watched after it caught up (default 40)
  --watcher-env N=V    a game variable for the watchers only (repeatable)
  --member-env N=V     a game variable for every member (repeatable; WOTM_ROLLBACK=2: the donors run the rollback netcode)
  --rotate S           the server rotates the world after S seconds of fight (default 0: never): the run then checks that the watcher's
                       page comes back as a watcher of the next fight
  --delay F            the server's fixed input delay in frames (default 3)    --timeout S  the longest a watcher may take to catch up (default 240)
  --server-arg A       one more wotm_server argument (repeatable: --server-arg=--world-monsters --server-arg=16 for a 16-monster world)
  --out <dir>          logs and results.json (default: a temporary folder)
Browsers are Playwright's bundled Chromium (software GL) and Firefox, headless and muted. Exit code 0 when every check passed.`;
const { values: v } = parseArgs({
  options: {
    site: { type: 'string' }, data: { type: 'string' }, members: { type: 'string', default: '2' }, firefox: { type: 'string', default: '0' },
    watcher: { type: 'string', default: 'firefox' }, 'watch-after': { type: 'string', default: '20' }, 'run-after': { type: 'string', default: '40' },
    'watcher-env': { type: 'string', multiple: true, default: [] }, 'member-env': { type: 'string', multiple: true, default: [] }, rotate: { type: 'string', default: '0' }, delay: { type: 'string', default: '3' },
    timeout: { type: 'string', default: '240' }, out: { type: 'string' }, 'server-arg': { type: 'string', multiple: true, default: [] }, help: { type: 'boolean', default: false },
  },
});
if (v.help || !v.site || !v.data) {
  console.log(USAGE);
  process.exit(v.help ? 0 : 2);
}
// the world's seats: wotm_server --players ("--players", "16" or "--players=16"), 8 by default
const seats = (() => {
  const a = v['server-arg'], i = a.findIndex((x) => x === '--players' || x.startsWith('--players='));
  return i < 0 ? 8 : Number(a[i].includes('=') ? a[i].split('=')[1] : a[i + 1]);
})();
const members = Number(v.members), firefoxMembers = Number(v.firefox), watchAfter = Number(v['watch-after']), runAfter = Number(v['run-after']);
const rotateS = Number(v.rotate);
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const results = [];
const check = (name, ok, detail = '') => { results.push({ name, ok, detail }); console.log(`${ok ? 'ok     ' : 'FAILED '} ${name}${detail ? ': ' + detail : ''}`); };

const work = v.out ?? mkdtempSync(join(os.tmpdir(), 'watch-'));
const loadAtStart = os.loadavg().map((l) => l.toFixed(1));
mkdirSync(work, { recursive: true });
const [tcp, ws, web] = [await freePort(), await freePort(), await freePort()];
const serverLogPath = join(work, 'servers.log');
const log = openSync(serverLogPath, 'w');
// two watchers at most: the third is refused by the cap
const serverArgs = ['--port', String(tcp), '--ws-port', String(ws), '--world', '--world-bots', '--world-wait', '20', '--spectators', '2',
  ...(Number(v.delay) > 0 ? ['--delay', v.delay] : []), ...(rotateS > 0 ? ['--world-rotate', String(rotateS), '--world-vote', '0'] : []), ...v['server-arg']];
const children = [
  spawn(join(REPO, 'native/net/build/wotm_server'), serverArgs, { stdio: ['ignore', log, log] }),
  spawn('python3', [join(REPO, 'tools/serve_web.py'), '--port', String(web), '--site', v.site, '--data', v.data], { stdio: ['ignore', log, log] }),
];
const stop = () => children.forEach((c) => c.kill());
process.on('exit', stop);
const serverLog = () => readFileSync(serverLogPath, 'utf8');

// the page's diagnostics, as the server journals them: per report, the game frame and the total ms the game waited for the network
const reports = (text, name) => [...text.matchAll(new RegExp(`src=client lobby=WRLD player=${name} [^\\n]*`, 'g'))].map((m) => ({
  frame: Number(/ frame=(\d+)/.exec(m[0])?.[1] ?? -1), waitMs: Number(/ wait_tot_ms=(\d+)/.exec(m[0])?.[1] ?? 0),
  upS: Number(/ up_s=(\d+)/.exec(m[0])?.[1] ?? 0),
}));
const frameOf = (name) => Math.max(-1, ...reports(serverLog(), name).map((r) => r.frame));
const count = (text, re) => [...text.matchAll(re)].length;

async function openWorldPage(browser, name, env = []) {
  const context = await browser.newContext({ viewport: { width: 640, height: 400 } });
  if (env.length) await context.addInitScript(envInit, Object.fromEntries(env.map((e) => e.split('='))));
  // where a page threw, kept across its reloads (Firefox's pageerror carries no stack)
  await context.addInitScript(() => {
    const keep = (line) => { try { localStorage.setItem('e2e.errors', (localStorage.getItem('e2e.errors') || '') + line.replace(/\n/g, ' | ') + '\n'); } catch { /* no storage */ } };
    window.addEventListener('error', (e) => keep(`${e.message} at ${e.filename}:${e.lineno}:${e.colno} ${e.error?.stack || ''}`));
    window.addEventListener('unhandledrejection', (e) => keep(`unhandled rejection: ${e.reason?.message || e.reason} ${e.reason?.stack || ''}`));
  });
  const page = await context.newPage();
  const errors = [];
  page.on('pageerror', (e) => errors.push(e.stack || e.message));
  await page.goto(`http://127.0.0.1:${web}/?world=1&server=ws://127.0.0.1:${ws}`, { timeout: 120000 });   // a loaded Mac serves the page slowly
  await page.fill('#name', name);
  await page.locator('#joinWorld:not([hidden])').waitFor({ timeout: 30000 });
  return { name, page, errors, gameLog: () => page.evaluate(() => (window.wotmLog || []).join('\n')).catch(() => ''),
    frontMsg: () => page.textContent('#frontMsg').catch(() => '') };
}

async function joinWorld(browser, name, monster, env = []) {
  const p = await openWorldPage(browser, name, env);
  await p.page.selectOption('#monster', monster);
  await p.page.click('#joinWorld');
  return p;
}

async function watchWorld(browser, name, env = []) {
  const p = await openWorldPage(browser, name, env);
  await p.page.locator('#watchWorld:not([hidden])').waitFor({ timeout: 30000 });
  await p.page.click('#watchWorld');
  return p;
}

const players = [];
const browsers = [];
let watchers = [];
try {
  for (let i = 0; i < 50; i++) { try { if ((await fetch(`http://127.0.0.1:${web}/`)).ok) break; } catch { /* not up yet */ } await sleep(200); }
  const pw = await loadPlaywright();
  // a browser of its own for every page: pages that share a headless browser get throttled behind the newest one
  const browserFor = async (engine) => {
    const b = engine === 'firefox' ? await launchFirefox(pw, {}) : (await launchBrowsers(pw, { n: 1, browser: 'chromium', unlockFrames: true }))[0];
    browsers.push(b);
    return b;
  };
  const picks = ['3', '1', '2', '4'];
  const memberBrowsers = [];
  for (let i = 0; i < members; i++) memberBrowsers.push(await browserFor(i >= members - firefoxMembers ? 'firefox' : 'chromium'));
  players.push(...await Promise.all(memberBrowsers.map((b, i) => joinWorld(b, `M${i + 1}`, picks[i], v['member-env']))));
  const fight = Date.now() + 600000;
  while (Date.now() < fight && !new RegExp(`lobby WRLD: match with ${seats} player\\(s\\)`).test(serverLog())) await sleep(1000);
  const seated = new RegExp(`lobby WRLD: match with ${seats} player\\(s\\) \\(([^)]*)\\)`).exec(serverLog())?.[1] ?? '';
  const seatNames = seated.split(',');   // the members in the order they reached the world, then the bots
  check(`the world fight started with ${members} member(s) and ${seats - members} bot(s)`,
    seatNames.length === seats && players.every((p) => seatNames.indexOf(p.name) >= 0 && seatNames.indexOf(p.name) < members) &&
      seatNames.slice(members).every((s) => /^CPU\d+$/.test(s)), seated);
  const started = Date.now();
  while (Date.now() < started + 600000 && players.some((p) => frameOf(p.name) < 1)) await sleep(1000);
  for (const p of v['member-env'].length ? players : []) {
    const env = await p.page.evaluate(() => ({ ...(window.Module?.ENV ?? {}) })).catch(() => ({}));
    const lost = v['member-env'].filter((e) => env[e.split('=')[0]] !== e.split('=')[1]);
    check(`${p.name}'s game has its --member-env`, lost.length === 0, lost.length ? `missing: ${lost.join(' ')}` : v['member-env'].join(' '));
  }
  await sleep(watchAfter * 1000);
  const before = Object.fromEntries(players.map((p) => [p.name, reports(serverLog(), p.name).at(-1)]));

  // the first watcher, mid-fight: the state from the donors, then the frames since, then watching
  const watchedAt = Date.now();
  const w1 = await watchWorld(await browserFor(v.watcher), 'W1', v['watcher-env']);
  watchers.push(w1);
  const until = watchedAt + Number(v.timeout) * 1000;
  const caughtUp = (name) => new RegExp(`\\[dropin\\] caught up at frame (\\d+): (\\d+) frames in ([\\d.]+) s \\(([\\d.]+) frames a second\\), watching`);
  const dropped = (name) => new RegExp(`lobby WRLD: ${name} stopped watching[^\\n]*`);
  let w1Log = '';
  while (Date.now() < until && !caughtUp('W1').test(w1Log) && !dropped('W1').test(serverLog())) {
    w1Log = await w1.gameLog();
    await sleep(1000);
  }
  let text = serverLog();
  check('the first watcher joined the fight in progress with no seat', /lobby WRLD: W1 watches the fight in progress/.test(text), /W1 watches[^\n]*/.exec(text)?.[0] ?? '');
  const state = /the fight's state at frame (\d+) arrived \((\d+) bytes, (\d+) ms, (\d+) of (\d+) donor/.exec(text);
  check('a member sent the fight\'s state and the server relayed it', !!state, state ? `frame ${state[1]}, ${state[2]} bytes, ${state[3]} ms, ${state[4]} of ${state[5]} donor(s) alike` : '');
  const restored = /\[dropin\] restored the state of frame (\d+): (\d+) bytes, waited (\d+) ms, decode ([\d.]+) ms, restore ([\d.]+) ms/.exec(w1Log);
  const caught = caughtUp('W1').exec(w1Log);
  check('the watcher restored the state and caught up, watching', !!restored && !!caught,
    caught ? `frame ${caught[1]}, ${caught[2]} frames in ${caught[3]} s (${caught[4]} frames a second)` : (dropped('W1').exec(text)?.[0] ?? 'timed out'));
  check('the watcher\'s game runs as a spectator (no seat)', /\[net\] start: watching the fight/.test(w1Log));
  const caughtAt = Date.now();

  // the second watcher, right after: the kept state, no new ask to the donors
  const asksBefore = count(text, /send[s]? the fight's state at frame/g);
  const w2 = await watchWorld(await browserFor(v.watcher === 'firefox' ? 'chromium' : 'firefox'), 'W2');
  watchers.push(w2);
  const w2Until = Date.now() + Number(v.timeout) * 1000;
  let w2Log = '';
  while (Date.now() < w2Until && !caughtUp('W2').test(w2Log) && !dropped('W2').test(serverLog())) {
    w2Log = await w2.gameLog();
    await sleep(1000);
  }
  text = serverLog();
  // the state is kept for half the lag limit (7.5 s): on a loaded machine the first watcher's catch-up can outlast it, and W2 then gets a
  // fresh one (one new ask), never a state too old to stay with
  const w2At = text.indexOf('W2 watches the fight in progress'), expiredAt = text.indexOf('the kept state of frame');
  const keptGone = expiredAt >= 0 && /expired/.test(text.slice(expiredAt, text.indexOf('\n', expiredAt))) && expiredAt < w2At;
  check(keptGone ? 'the kept state had expired: the second watcher got a fresh one with one new ask'
                 : 'the second watcher got the kept state and the donors were not asked again',
    keptGone ? count(text, /send[s]? the fight's state at frame/g) === asksBefore + 1 && !/W2 gets the kept state/.test(text)
             : /lobby WRLD: W2 gets the kept state of frame/.test(text) && count(text, /send[s]? the fight's state at frame/g) === asksBefore,
    /W2 gets the kept state[^\n]*/.exec(text)?.[0] ?? (dropped('W2').exec(text)?.[0] ?? ''));
  check('the second watcher caught up too', caughtUp('W2').test(w2Log), dropped('W2').exec(text)?.[0] ?? '');

  // the cap: a third watcher is refused with a sentence on the panel
  const w3 = await openWorldPage(await browserFor('chromium'), 'W3');
  await w3.page.locator('#watchWorld:not([hidden])').waitFor({ timeout: 30000 });
  await w3.page.click('#watchWorld');
  const refusedBy = Date.now() + 15000;
  let msg = '';
  while (Date.now() < refusedBy && !/watching/.test(msg)) { msg = await w3.frontMsg(); await sleep(300); }
  check('a third watcher is refused by the cap, in plain words', /Too many people are watching/.test(msg), msg);

  // the members' waits for the network while the watchers caught up, against the same span before the first watcher
  const after = Object.fromEntries(players.map((p) => [p.name, reports(serverLog(), p.name).at(-1)]));
  const baselineFrom = Object.fromEntries(players.map((p) => [p.name, reports(serverLog(), p.name).find((r) => r.frame > 0)]));
  const waits = players.map((p) => {
    const b0 = baselineFrom[p.name], b1 = before[p.name], a = after[p.name];
    const baseRate = b0 && b1 && b1.upS > b0.upS ? (b1.waitMs - b0.waitMs) / (b1.upS - b0.upS) : 0;
    const watchRate = b1 && a && a.upS > b1.upS ? (a.waitMs - b1.waitMs) / (a.upS - b1.upS) : 0;
    return { name: p.name, baseMsPerS: Math.round(baseRate), watchMsPerS: Math.round(watchRate), watchS: b1 && a ? a.upS - b1.upS : 0 };
  });
  check('no member waited for the network more while the watchers caught up than before (2x + 50 ms/s at most)',
    waits.every((w) => w.watchMsPerS <= 2 * w.baseMsPerS + 50), JSON.stringify(waits));

  // the fight plays on with the watchers in it: every state hash the watchers send matches the room's (none is dropped for a difference)
  // at the fight's own pace: a loaded Mac runs it well under 30 frames a second, and what matters is that the watchers keep up with it
  const paceFrom = Math.max(...players.map((p) => frameOf(p.name))), paceAt = Date.now();
  await sleep(20000);   // two of the pages' reports
  const rate = Math.max(1, (Math.max(...players.map((p) => frameOf(p.name))) - paceFrom) / ((Date.now() - paceAt) / 1000));
  const aim = Math.round(Math.max(...players.map((p) => frameOf(p.name))) + runAfter * Math.min(30, rate));
  const playUntil = Date.now() + (runAfter + 180) * 1000;
  while (Date.now() < playUntil && [...players, ...watchers].some((p) => frameOf(p.name) < aim)) await sleep(2000);
  text = serverLog();
  check(`everyone played ${runAfter} s more (${aim} frames at ${rate.toFixed(1)} a second), the watchers included`, [...players, ...watchers].every((p) => frameOf(p.name) >= aim),
    [...players, ...watchers].map((p) => `${p.name} ${frameOf(p.name)}`).join(', '));
  check('no watcher\'s state differed from the fight\'s, none stopped watching (a rotation\'s take-out aside)', !text.split('\n').some((l) => /state differs from the fight's|stopped watching/.test(l) && !/world-rotating/.test(l)),
    text.split('\n').filter((l) => /state differs|stopped watching/.test(l)).slice(0, 2).join(' | '));
  check('no seat changed hands (a watcher never takes one)', !/takes seat \d+ over/.test(text));
  check('the server saw no desync', !/DESYNC/i.test(text), text.split('\n').filter((l) => /DESYNC/i.test(l)).slice(0, 2).join(' | '));

  if (rotateS > 0) {
    // the rotation ends the fight: the watcher's page comes back as a watcher of the next fight, from its first frame
    const rotatedBy = Date.now() + (rotateS + 120) * 1000;
    while (Date.now() < rotatedBy && count(serverLog(), /lobby WRLD: W1 watches the fight/g) < 2) await sleep(2000);
    text = serverLog();
    const again = [...text.matchAll(/lobby WRLD: W1 watches the fight( in progress)?/g)];
    check('after the rotation the first watcher came back as a watcher of the next fight, from its start',
      /event=world_rotate/.test(text) && again.length >= 2 && !again[1][1], again.map((m) => m[0]).join(' | '));
  }
  for (const p of [...players, ...watchers]) p.errors.push(...(await p.page.evaluate(() => localStorage.getItem('e2e.errors') || '').catch(() => '')).split('\n').filter(Boolean));
  const errors = [...players, ...watchers].flatMap((p) => p.errors.filter((e) => !/pointer lock/i.test(e)));
  check('no page threw', errors.length === 0, errors.join('; '));
  const summary = { loadAtStart, loadAtEnd: os.loadavg().map((l) => l.toFixed(1)), delay: Number(v.delay), members, firefoxMembers, watcher: v.watcher, watchAfter,
    state: state?.slice(1), restored: restored?.slice(1), caught: caught?.slice(1), waits, catchUpS: Math.round((caughtAt - watchedAt) / 1000), rotate: rotateS };
  console.log(JSON.stringify(summary));
  writeFileSync(join(work, 'results.json'), JSON.stringify({ summary, checks: results }, null, 2));
  for (const p of [...players, ...watchers]) writeFileSync(join(work, `${p.name}.log`), await p.gameLog());
} catch (e) {
  check('the run', false, e.message);
} finally {
  for (const b of browsers) await b.close().catch(() => {});
  stop();
}
const failed = results.filter((r) => !r.ok).length;
console.log(`${results.length - failed} of ${results.length} checks passed (logs: ${work})`);
process.exit(failed ? 1 : 0);

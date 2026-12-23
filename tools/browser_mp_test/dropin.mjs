#!/usr/bin/env node
// ABOUTME: Mid-fight drop-in check: a local wotm_server --world and a built site; N headless muted members join the global world, a joiner
// ABOUTME: joins the fight in progress after a while, and the run checks its takeover, the state checks, no desync and the members' waits.
import { spawn } from 'node:child_process';
import { mkdirSync, mkdtempSync, openSync, readFileSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import os from 'node:os';
import { parseArgs } from 'node:util';
import { freePort, launchBrowsers, launchFirefox, loadPlaywright, REPO, drawsAsAsked, webglRenderer } from './lib/infra.mjs';
import { envInit } from './lib/player.mjs';

const USAGE = `Usage: node tools/browser_mp_test/dropin.mjs --site <built web_dist> --data <folder with game.iso and SCUS_971.97> [options]
  --members N          players in the world before the join (1 to 4: the joiner takes a bot's seat among 5 to the world's seats; default 2)
  --firefox K          the last K members in Firefox (the rest in --browser)    --joiner chromium|firefox (default firefox; chromium: --browser's, or Playwright's Chromium when --browser is firefox)
  --browser B          the other members' browser: firefox (Playwright's, on the GPU; default), chromium (Playwright's, software GL,
                       which renders 8 monsters too slowly to keep a fight at 30 frames a second), chromium-gpu (Playwright's Chromium
                       on the graphics card; the run fails if it draws in software), or chrome or brave (WOTM_LANE_AWAY=1)
  --join-after S       seconds of fight before the joiner joins (default 20)    --run-after S  seconds played after its takeover (default 40)
  --joiner-env N=V     a game variable for the joiner only (repeatable; WOTM_FRAMESPIN=<ms> makes its frames slow)
  --member-env N=V     a game variable for every member (repeatable; WOTM_ROLLBACK=2: the members donate with the rollback netcode on)
  --first-member-env N=V  a game variable for the first member only, on top of --member-env (repeatable; WOTM_ROLLBACK=2 with no
                       --member-env: one donor runs rollback and the other lockstep, and both must send the same bytes)
  --expect seat|giveup the joiner takes its seat (default), or it can't catch up and gives up while the members play on
  --delay F            the server's fixed input delay in frames (default 3, about an internet room's; 0: from ping, which on one
                       machine is 1 frame, shorter than headless pages relay inputs in, so the room paces itself down)
  --timeout S          the longest the join may take (default 240)    --out <dir>  logs and results.json (default: a temporary folder)
  --server-arg A       one more wotm_server argument (repeatable: --server-arg=--world-monsters --server-arg=16 for a 16-monster world)
Exit code 0 when every check passed.`;
const { values: v } = parseArgs({
  options: {
    site: { type: 'string' }, data: { type: 'string' }, members: { type: 'string', default: '2' }, firefox: { type: 'string', default: '0' },
    joiner: { type: 'string', default: 'firefox' }, browser: { type: 'string', default: 'firefox' }, 'join-after': { type: 'string', default: '20' }, 'run-after': { type: 'string', default: '40' },
    'joiner-env': { type: 'string', multiple: true, default: [] }, 'member-env': { type: 'string', multiple: true, default: [] }, 'first-member-env': { type: 'string', multiple: true, default: [] }, expect: { type: 'string', default: 'seat' }, timeout: { type: 'string', default: '240' },
    delay: { type: 'string', default: '3' }, out: { type: 'string' }, 'server-arg': { type: 'string', multiple: true, default: [] }, help: { type: 'boolean', default: false },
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
const members = Number(v.members), firefoxMembers = Number(v.firefox), joinAfter = Number(v['join-after']), runAfter = Number(v['run-after']);
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const results = [];
const check = (name, ok, detail = '') => { results.push({ name, ok, detail }); console.log(`${ok ? 'ok     ' : 'FAILED '} ${name}${detail ? ': ' + detail : ''}`); };

const work = v.out ?? mkdtempSync(join(os.tmpdir(), 'dropin-'));
const loadAtStart = os.loadavg().map((l) => l.toFixed(1));   // the machine's load (1, 5, 15 min) around the proof: timings mean little on a busy one
mkdirSync(work, { recursive: true });
const [tcp, ws, web] = [await freePort(), await freePort(), await freePort()];
const serverLogPath = join(work, 'servers.log');
const log = openSync(serverLogPath, 'w');
const children = [
  spawn(join(REPO, 'native/net/build/wotm_server'), ['--port', String(tcp), '--ws-port', String(ws), '--world', '--world-bots', '--world-wait', '20', ...(Number(v.delay) > 0 ? ['--delay', v.delay] : []), ...v['server-arg']], { stdio: ['ignore', log, log] }),
  spawn('python3', [join(REPO, 'tools/serve_web.py'), '--port', String(web), '--site', v.site, '--data', v.data], { stdio: ['ignore', log, log] }),
];
const stop = () => children.forEach((c) => c.kill());
process.on('exit', stop);
const serverLog = () => readFileSync(serverLogPath, 'utf8');

// the page's diagnostics, as the server journals them: per report, the game frame and the total ms the game waited for the network
const reports = (text, name) => [...text.matchAll(new RegExp(`src=client lobby=WRLD player=${name} [^\\n]*`, 'g'))].map((m) => ({
  frame: Number(/ frame=(\d+)/.exec(m[0])?.[1] ?? -1), waitMs: Number(/ wait_tot_ms=(\d+)/.exec(m[0])?.[1] ?? 0),
  upS: Number(/ up_s=(\d+)/.exec(m[0])?.[1] ?? 0), gfps: Number(/ gfps=([\d.]+)/.exec(m[0])?.[1] ?? 0),
}));
const frameOf = (name) => Math.max(-1, ...reports(serverLog(), name).map((r) => r.frame));

async function joinWorld(browser, name, monster, env = []) {
  const context = await browser.newContext({ viewport: { width: 640, height: 400 } });
  // the page passes only its own variables from the address on: test-only ones reach the game through the Module setter
  if (env.length) await context.addInitScript(envInit, Object.fromEntries(env.map((e) => e.split('='))));
  const page = await context.newPage();
  const errors = [];
  page.on('pageerror', (e) => errors.push(e.message));
  // a page that goes away mid-fight (its renderer crashed, or it navigated) closes its sockets: the server only sees "the page closed it"
  const gone = [];
  page.on('crash', () => gone.push(`${name}'s page crashed`));
  page.on('close', () => gone.push(`${name}'s page closed`));
  await page.goto(`http://127.0.0.1:${web}/?world=1&server=ws://127.0.0.1:${ws}`);
  page.on('framenavigated', (f) => { if (f === page.mainFrame()) gone.push(`${name}'s page navigated to ${f.url()}`); });
  await page.fill('#name', name);
  await page.locator('#joinWorld:not([hidden])').waitFor({ timeout: 30000 });
  await page.selectOption('#monster', monster);
  await page.click('#joinWorld');
  return { name, page, errors, gone, gameLog: () => page.evaluate(() => (window.wotmLog || []).join('\n')).catch(() => '') };
}

const players = [];
// which browser and renderer each player drew with, in the log; Chromium asked onto the graphics card must draw on it
const renderers = {};
async function noteRenderer(p, kind) {
  const r = renderers[p.name] = await webglRenderer(p.page);
  console.log(`${p.name}: ${kind}, WebGL renderer ${r || '(none)'}`);
  if (kind === 'chromium-gpu') check(`${p.name} (chromium-gpu) draws on the graphics card`, drawsAsAsked(kind, r), r || 'no renderer named');
}
const browsers = [];
try {
  for (let i = 0; i < 50; i++) { try { if ((await fetch(`http://127.0.0.1:${web}/`)).ok) break; } catch { /* not up yet */ } await sleep(200); }
  const pw = await loadPlaywright();
  // a browser of its own for every player: pages that share a headless browser get throttled behind the newest one
  const browserFor = async (kind) => {
    const b = kind === 'firefox' ? await launchFirefox(pw, {}) : (await launchBrowsers(pw, { n: 1, browser: kind, unlockFrames: true }))[0];
    browsers.push(b);
    return b;
  };
  const picks = ['3', '1', '2', '4'];
  // the members join together (their browsers first), so the fight starts with all of them rather than taking the late ones as joiners
  const memberBrowsers = [];
  const memberKind = (i) => (i >= members - firefoxMembers ? 'firefox' : v.browser);
  for (let i = 0; i < members; i++) memberBrowsers.push(await browserFor(memberKind(i)));
  players.push(...await Promise.all(memberBrowsers.map((b, i) => joinWorld(b, `M${i + 1}`, picks[i], i === 0 ? [...v['member-env'], ...v['first-member-env']] : v['member-env']))));
  for (const [i, p] of players.entries()) await noteRenderer(p, memberKind(i));
  // the fight starts on its own (--world-wait) and runs a while before the join
  const fight = Date.now() + 600000;
  while (Date.now() < fight && !new RegExp(`lobby WRLD: match with ${seats} player\\(s\\)`).test(serverLog())) await sleep(1000);
  const seated = new RegExp(`lobby WRLD: match with ${seats} player\\(s\\) \\(([^)]*)\\)`).exec(serverLog())?.[1] ?? '';
  // the members join at once, so their seats follow whichever join reached the server first
  const seatNames = seated.split(',');
  check(`the world fight started with ${members} member(s) and ${seats - members} bot(s)`,
    seatNames.length === seats && seatNames.slice(0, members).sort().join(',') === players.map((p) => p.name).sort().join(',') && seatNames.slice(members).every((s) => s.startsWith('CPU')), seated);
  const started = Date.now();
  while (Date.now() < started + 600000 && players.some((p) => frameOf(p.name) < 1)) await sleep(1000);
  const ranFrom = Date.now();
  await sleep(joinAfter * 1000);
  const before = Object.fromEntries(players.map((p) => [p.name, reports(serverLog(), p.name).at(-1)]));
  const joinedAt = Date.now();
  const joinerKind = v.joiner === 'firefox' ? 'firefox' : v.browser === 'firefox' ? 'chromium' : v.browser;
  const joiner = await joinWorld(await browserFor(joinerKind), 'J1', '10', v['joiner-env']);
  await noteRenderer(joiner, joinerKind);
  const joinMatch = /lobby WRLD: J1 joins the fight in seat (\d+)/;
  const until = joinedAt + Number(v.timeout) * 1000;
  const takeover = /lobby WRLD: J1 takes seat (\d+) over from frame (\d+) \((\d+) ms after joining[^)]*\)/;
  const refused = /J1 refused \(([^)]*)\)|J1's state differs/;
  let gaveUp = false;
  while (Date.now() < until && !takeover.test(serverLog()) && !refused.test(serverLog()) && !gaveUp) {
    gaveUp = /\[net\] stopped: [^\n]*catch up/.test(await joiner.gameLog());
    await sleep(1000);
  }
  const text = serverLog();
  const hasEnv = async (player, wanted, option) => {
    if (!wanted.length) return;
    const env = await player.page.evaluate(() => ({ ...(window.Module?.ENV ?? {}) })).catch(() => ({}));
    const lost = wanted.filter((e) => env[e.split('=')[0]] !== e.split('=')[1]);
    check(`${player.name}'s game has its ${option}`, lost.length === 0, lost.length ? `missing: ${lost.join(' ')}` : wanted.join(' '));
  };
  await hasEnv(joiner, v['joiner-env'], '--joiner-env');
  await hasEnv(players[0], v['first-member-env'], '--first-member-env');
  check(`the joiner got a bot's seat among 5 to ${seats}`, joinMatch.test(text), joinMatch.exec(text)?.[0] ?? '');
  const state = /the fight's state at frame (\d+) arrived \((\d+) bytes, (\d+) ms, (\d+) of (\d+) donor/.exec(text);
  check('a member sent the fight\'s state and the server relayed it', !!state, state ? `frame ${state[1]}, ${state[2]} bytes, ${state[3]} ms, ${state[4]} of ${state[5]} donor(s) alike` : '');
  const t = takeover.exec(text);
  if (v.expect === 'giveup') {
    check('the joiner could not catch up and gave up (or was refused for it)', !t && (gaveUp || /J1 refused \(you could not catch up/.test(text)),
      t ? `it took seat ${t[1]}` : '');
    // one that gives up leaves the fight then, so its seat is free for the next joiner while the members play on
    const leftBy = Date.now() + 10000;
    while (Date.now() < leftBy && !/lobby WRLD: J1 left the match/.test(serverLog())) await sleep(500);
    const left = /lobby WRLD: J1 left the match/.test(serverLog());
    check('the joiner left the fight when it gave up', left, left ? '' : 'its seat stayed held');
  } else {
    check('the joiner took its seat over at a frame', !!t, t ? `seat ${t[1]} from frame ${t[2]}, ${(Number(t[3]) / 1000).toFixed(1)} s after joining` : (refused.exec(text)?.[0] ?? 'timed out'));
  }
  const takenAt = Date.now();
  // the members' waits for the network while the joiner caught up, against the same span before the join
  const after = Object.fromEntries(players.map((p) => [p.name, reports(serverLog(), p.name).at(-1)]));
  const baselineFrom = Object.fromEntries(players.map((p) => [p.name, reports(serverLog(), p.name).find((r) => r.frame > 0)]));   // fighting
  const waits = players.map((p) => {
    const b0 = baselineFrom[p.name], b1 = before[p.name], a = after[p.name];
    const baseRate = b0 && b1 && b1.upS > b0.upS ? (b1.waitMs - b0.waitMs) / (b1.upS - b0.upS) : 0;
    const joinRate = b1 && a && a.upS > b1.upS ? (a.waitMs - b1.waitMs) / (a.upS - b1.upS) : 0;
    return { name: p.name, baseMsPerS: Math.round(baseRate), joinMsPerS: Math.round(joinRate), joinS: b1 && a ? a.upS - b1.upS : 0 };
  });
  check('no member waited for the network more during the join than before it (2x + 50 ms/s at most)',
    waits.every((w) => w.joinMsPerS <= 2 * w.baseMsPerS + 50), JSON.stringify(waits));
  // the fight plays on: the members (and the joiner once seated) keep running, and the server compares every state hash window
  const aim = Math.max(...players.map((p) => frameOf(p.name))) + runAfter * 30;
  const playUntil = Date.now() + (runAfter + 120) * 1000;
  const everyone = t ? [...players, joiner] : players;
  while (Date.now() < playUntil && everyone.some((p) => frameOf(p.name) < aim)) await sleep(2000);
  const end = serverLog();
  check(`everyone played ${runAfter} s more (${aim} frames)`, everyone.every((p) => frameOf(p.name) >= aim), everyone.map((p) => `${p.name} ${frameOf(p.name)}`).join(', '));
  if (t)
    check('the joiner\'s state matched the fight\'s (2 hash windows), then it joined the room\'s check', /J1's state matches the fight's/.test(end));
  const unsent = end.split('\n').filter((l) => /did not send the fight's state/.test(l));
  check('every donor asked sent the state', unsent.length === 0, unsent.slice(0, 2).join(' | '));
  check('the server saw no desync', !/DESYNC/i.test(end), end.split('\n').filter((l) => /DESYNC/i.test(l)).slice(0, 2).join(' | '));
  const joinerLog = await joiner.gameLog();
  const restored = /\[dropin\] restored the state of frame (\d+): (\d+) bytes, waited (\d+) ms, decode ([\d.]+) ms, restore ([\d.]+) ms/.exec(joinerLog);
  const caught = /\[dropin\] caught up at frame (\d+): (\d+) frames in ([\d.]+) s \(([\d.]+) frames a second\)/.exec(joinerLog);
  const sent = [...(await Promise.all(players.map((p) => p.gameLog()))).join('\n').matchAll(/\[dropin\] sent the state of frame (\d+): (\d+) bytes \(save ([\d.]+) ms, encode ([\d.]+) ms\)/g)].map((m) => m[0]);
  check('no page threw', [...players, joiner].every((p) => p.errors.length === 0), [...players, joiner].flatMap((p) => p.errors).join('; '));
  check('no page crashed or went away', [...players, joiner].every((p) => p.gone.length === 0), [...players, joiner].flatMap((p) => p.gone).join('; '));
  // the server takes out a member that holds the match back (too slow, or in the background): its line says who and why
  const dropped = [...end.matchAll(/lobby WRLD: (\S+) held the match back \(([^)]*)\): taken out/g)].map((m) => `${m[1]} (${m[2]})`);
  check('the server took nobody out of the fight', dropped.length === 0, dropped.join('; '));
  const summary = { loadAtStart, loadAtEnd: os.loadavg().map((l) => l.toFixed(1)), delay: Number(v.delay), browser: v.browser, renderers, members, firefoxMembers, joiner: v.joiner, joinAfter,
    takeover: t?.slice(1), state: state?.slice(1), restored: restored?.slice(1),
    caught: caught?.slice(1), sent, waits, joinS: Math.round((takenAt - joinedAt) / 1000), foughtS: Math.round((joinedAt - ranFrom) / 1000) };
  console.log(JSON.stringify(summary));
  writeFileSync(join(work, 'results.json'), JSON.stringify({ summary, checks: results }, null, 2));
  for (const p of [...players, joiner]) writeFileSync(join(work, `${p.name}.log`), await p.gameLog());
} catch (e) {
  check('the run', false, e.message);
} finally {
  for (const b of browsers) await b.close().catch(() => {});
  stop();
}
const failed = results.filter((r) => !r.ok).length;
console.log(`${results.length - failed} of ${results.length} checks passed (logs: ${work})`);
process.exit(failed ? 1 : 0);

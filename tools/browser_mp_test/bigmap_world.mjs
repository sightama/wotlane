// ABOUTME: A big-map world end to end on this machine: the 128 MB copy on a big-map city, a native 128 MB thin player and Chromium and
// ABOUTME: Firefox 128 MB thin pages; a 64 MB page refused, then let in once the world rotates off the big map. Measures fps, CPU, bandwidth.
import { cpSync, existsSync, mkdtempSync, mkdirSync, openSync, readFileSync, renameSync, rmSync, writeFileSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { spawn, spawnSync } from 'node:child_process';
import os from 'node:os';
import { REPO, freePort, loadPlaywright, launchBrowsers, launchFirefox, startLocal } from './lib/infra.mjs';
import { envInit, sleep } from './lib/player.mjs';
import { fillPlan, movedOffBigMap, past16FightMonsters, threadMsPerFrame } from './lib/bigmap.mjs';

const USAGE = `usage: node tools/browser_mp_test/bigmap_world.mjs --mods <folder> [--site <dist>] [--seconds S] [--c1 chromium|chrome|firefox] [--copy-env K=V]... [--monsters N] [--out <folder>] [--json <file>]
  --mods     a mods folder with one mod whose levels/CENTRAL.json says "bigMap": true (CENTRAL, stage 1, is the world's big-map city;
             the full Maua patch on CENTRAL is the dense case)
  --site     a web_dist built with tools/build_web.sh --big (default <runtime>/web_dist)
  --seconds  how long the fight is measured with every 128 MB player in it (default 60)
  --seats    the world's seats, 2 to 16 (default 8; wotm_server --players, with --world-build pinned past 8), bots in the empty ones
  --c1       C1's and S1's browser: chromium (Playwright's, draws with SwiftShader), chrome (the installed Chrome, its GPU) or firefox
             (Playwright's, its GPU: a second Firefox, beside F1's); default
             chromium
  --copy-env the server's copy also gets K=V (wotm_server --sim-env; repeatable), e.g. WOTM_THIN_AOI=1500 or WOTM_THIN_QPALETTE=1 to
             measure the thin stream's switches
  --monsters the fight's monsters past 16 (wotm_server --world-bigmap-monsters, 17 to 30; the world pinned to the site's build): every
             player is thin, so the copy and the players' games form the fight on the past-16 tables (MATCH past16=1)
  --big-seats the fight's seats past 16 (wotm_server --world-bigmap-seats, 17 to 30, at most --monsters): its AIs past the world's
             seats are bots the thin players' wire level 15 lets them take (MATCH players=<n>)
  --no-native no N1 (C1 starts the fight): N1 is a windowed game, which cannot open its window while the Mac's screen is locked
  --fill     N thin load bots (native/net/build/wotm_net_load --thin) take seats before N1, C1 and F1: as many as the world's places
             start the fight, the rest drop into it, so the pages drop in after them; it leaves a place each for N1 (not with
             --no-native), C1 and F1. Past 16 it needs --big-seats and takes the world's 16 places (--seats 16); from 16 the pages
             hold seats past 16, which is checked
What runs: wotm_server --world on cities 1,4 with --bigmap-stages 1, bots, the server clock and the thin stream, its copy the 128 MB
native build (runtime/build_server) with the repo's mods and --mods; the pages' sites get the same mods (tools/web_mods.py). In order:
  1. N1, a native 128 MB thin player (tools/net_lobby.py --thin --ram 128; the same build, hidden and muted), starts the fight;
  2. C1 (Chromium) and F1 (Firefox), headless and muted pages of the --big site, join as thin players (?world=1&thin=1);
  3. S1, a Chromium page of the same site without its 128 MB build, is refused with the big-map reason;
  4. the fight is measured for --seconds: each thin client's seat rate and wire bandwidth ("[thin] frame N: 300 frames drawn"), the
     copy's CPU per fight frame ("[headless]") and its stream size ("[thin] stream"), the copy process's CPU (ps);
  5. N1, C1 and F1 leave: the world moves off the big map (no 128 MB fighter left), and S1, joining again, gets a fight on stage 4.
Exit 0 when every check passes. Run it under heavy-run.`;

function args() {
  const o = { site: '', mods: '', seconds: 60, out: '', json: '', chrome: 'chromium', seats: 8, copyEnv: [], monsters: 0, bigSeats: 0, fill: 0, native: true };
  const a = process.argv.slice(2);
  for (let i = 0; i < a.length; i++) {
    const k = a[i], v = () => { if (i + 1 >= a.length) { console.error(USAGE); process.exit(2); } return a[++i]; };
    if (k === '-h' || k === '--help') { console.log(USAGE); process.exit(0); }
    else if (k === '--site') o.site = resolve(v());
    else if (k === '--mods') o.mods = resolve(v());
    else if (k === '--seconds') o.seconds = Number(v());
    else if (k === '--out') o.out = resolve(v());
    else if (k === '--json') o.json = resolve(v());
    else if (k === '--c1') o.chrome = v();
    else if (k === '--seats') o.seats = Number(v()), o.seatsGiven = true;
    else if (k === '--copy-env') o.copyEnv.push(v());
    else if (k === '--monsters') o.monsters = Number(v());
    else if (k === '--big-seats') o.bigSeats = Number(v());
    else if (k === '--fill') o.fill = Number(v());
    else if (k === '--no-native') o.native = false;
    else { console.error(`unknown option ${k}\n${USAGE}`); process.exit(2); }
  }
  if (!o.mods || !['chromium', 'chrome', 'firefox'].includes(o.chrome) || o.copyEnv.some((e) => !/^[A-Z0-9_]+=/.test(e)) ||
    !(o.monsters === 0 || (Number.isInteger(o.monsters) && o.monsters >= 17 && o.monsters <= 30)) ||
    !(o.bigSeats === 0 || (o.bigSeats >= 17 && o.bigSeats <= o.monsters))) {
    console.error(USAGE);
    process.exit(2);
  }
  o.fillPlan = fillPlan({ fill: o.fill, seats: o.seats, seatsGiven: !!o.seatsGiven, bigSeats: o.bigSeats, native: o.native });
  if (o.fillPlan.error) { console.error(`${o.fillPlan.error}\n${USAGE}`); process.exit(2); }
  o.seats = o.fillPlan.seats;
  return o;
}

const o = args();
const rt = join(REPO, 'runtime');
const site0 = o.site || join(rt, 'web_dist');
if (!existsSync(join(site0, 'big', 'wotm.wasm'))) { console.error(`no big/wotm.wasm in ${site0}: sh tools/build_web.sh --big`); process.exit(2); }
const exe = join(rt, 'build_server', 'ps2xRuntime', 'wotm');
if (!existsSync(exe)) { console.error(`no ${exe}: sh tools/setup_server_build.sh`); process.exit(2); }
const out = o.out || mkdtempSync(join(os.tmpdir(), 'bigmap-world-'));
mkdirSync(out, { recursive: true });

// the same mods for the copy, N1 and the pages
const mods = join(out, 'mods');
rmSync(mods, { recursive: true, force: true });
cpSync(join(REPO, 'mods'), mods, { recursive: true });
cpSync(o.mods, mods, { recursive: true });
const big = spawnSync('python3', [join(REPO, 'tools/bigmap_stages.py'), mods], { encoding: 'utf8' }).stdout.trim();
if (!`,${big},`.includes(',1,')) { console.error(`no mod in ${o.mods} makes CENTRAL a big map`); process.exit(2); }
function makeSite(dir, keepBig) {
  rmSync(dir, { recursive: true, force: true });
  cpSync(site0, dir, { recursive: true });
  const wm = spawnSync('python3', [join(REPO, 'tools/web_mods.py'), mods, join(dir, 'mods')], { encoding: 'utf8' });
  if (wm.status) { console.error(`web_mods.py failed: ${wm.stderr}`); process.exit(1); }
  if (!keepBig) {   // the 64 MB page: no 128 MB build to offer, so its HELLO says no ram=
    rmSync(join(dir, 'big'), { recursive: true, force: true });
    const v = JSON.parse(readFileSync(join(dir, 'version.json'), 'utf8'));
    delete v.big;
    writeFileSync(join(dir, 'version.json'), JSON.stringify(v));
  }
}
const site = join(out, 'site'), site64 = join(out, 'site64');
makeSite(site, true);
makeSite(site64, false);

const iso = readFileSync(join(rt, '.wotm_iso'), 'utf8').trim();
if (!(o.seats >= 2 && o.seats <= 16)) { console.error(`--seats takes 2 to 16\n${USAGE}`); process.exit(2); }
// past 8 seats, or past 16 monsters, the server needs the world pinned to a build (one with 16 controllers, or the past-16 tables): this site's
const pin = o.seats > 8 || o.monsters ? ['--world-build', JSON.parse(readFileSync(join(site, 'version.json'), 'utf8')).sim] : [];
const local = await startLocal({
  site, data: join(rt, 'web_data'), server: join(REPO, 'native/net/build/wotm_server'), outDir: out, maxPlayers: o.seats,
  serverArgs: [...pin, '--world', '--world-bots', '--world-wait', '15', '--world-stages', '1,4', '--bigmap-stages', '1', '--server-clock',
    '--thin-stream', '--sim-exe', exe, '--sim-elf', join(rt, 'discroot/SCUS_971.97'), '--sim-iso', iso, '--sim-log', out,
    '--sim-env', `WOTM_MODS=${mods}`, ...o.copyEnv.flatMap((e) => ['--sim-env', e]),
    ...(o.monsters ? ['--world-bigmap-monsters', String(o.monsters)] : []), ...(o.bigSeats ? ['--world-bigmap-seats', String(o.bigSeats)] : [])],
});
const web64 = await freePort();
const children = [];
children.push(spawn('python3', [join(REPO, 'tools/serve_web.py'), '--port', String(web64), '--site', site64, '--data', join(rt, 'web_data')],
  { stdio: 'ignore' }));
// a hidden window stalls once the display sleeps: kept awake (never -u, which would wake it)
children.push(spawn('caffeinate', ['-d', '-i', '-s', '-w', String(process.pid)], { stdio: 'ignore' }));

const failures = [];
const check = (ok, what, why = '') => { console.log(`${ok ? 'ok    ' : 'FAILED'}  ${what}${ok || !why ? '' : `: ${why}`}`); if (!ok) failures.push(what); };
const result = {};
const thinLines = (text) => [...text.matchAll(/\[thin\] frame (\d+): 300 frames drawn in [\d.]+ s \(([\d.]+) a second\), (\d+) kbit\/s on the wire/g)]
  .map((m) => ({ frame: Number(m[1]), fps: Number(m[2]), kbit: Number(m[3]) }));
// a process's threads' CPU times in seconds, in ps -M's order (macOS; none elsewhere)
function threadTimes(pid) {
  if (!pid || process.platform !== 'darwin') return [];
  const secs = (t) => t.split(':').reduce((a, p) => a * 60 + Number(p), 0);
  return spawnSync('ps', ['-M', '-p', String(pid)], { encoding: 'utf8' }).stdout.split('\n').slice(1).filter((l) => l.trim())
    .map((l) => (l.match(/\b(?:\d+:)?\d+:\d+\.\d+\b/g) || []).slice(0, 2).reduce((a, t) => a + secs(t), 0));   // STIME, UTIME
}
const median = (xs) => { const s = [...xs].sort((a, b) => a - b); return s.length ? s[Math.floor(s.length / 2)] : 0; };
const summary = (lines) => ({ n: lines.length, fpsMedian: median(lines.map((l) => l.fps)), fpsMin: Math.min(0 + (lines.length ? Infinity : 0), ...lines.map((l) => l.fps)),
  kbitMedian: median(lines.map((l) => l.kbit)), kbitMax: Math.max(0, ...lines.map((l) => l.kbit)) });

// N1: the native 128 MB thin player (its lobby connection stays open while it plays)
const n1 = { env: join(out, 'n1.env'), lobbyLog: join(out, 'n1.lobby.log'), log: join(out, 'n1.err.log'), procs: [] };
// --fill's load bots and the file that gives them the fight's game configuration
const fill = { procs: [], config: join(out, 'fill.config') };
function startNative() {
  const build = readFileSync(join(rt, 'build_server/ps2xRuntime/wotm.buildid'), 'utf8').trim();
  n1.procs.push(spawn('python3', [join(REPO, 'tools/net_lobby.py'), '--server', `127.0.0.1:${local.tcpPort}`, '--build', build, '--code', 'WRLD',
    '--name', 'N1', '--monster', '3', '--thin', '--ram', '128', '--stay'], { stdio: ['ignore', openSync(n1.env, 'w'), openSync(n1.lobbyLog, 'w')] }));
}
async function runNative() {
  const end = Date.now() + 120000;
  while (Date.now() < end && !/^WOTM_NET=/m.test(existsSync(n1.env) ? readFileSync(n1.env, 'utf8') : '')) await sleep(1000);
  const env = { ...process.env, PS2X_CD_IMAGE: iso, PS2X_NO_VU1: '1', PS2X_NO_VIF1: '1', PS2X_NO_GS: '1', PS2X_SCENE: '1', PS2X_FMV: '1',
    WOTM_MUTE: '1', WOTM_BACKGROUND: '2', WOTM_SETTINGS: '0', WOTM_MODS: mods };
  for (const line of readFileSync(n1.env, 'utf8').split('\n')) {
    const i = line.indexOf('=');
    if (i > 0) env[line.slice(0, i)] = line.slice(i + 1);
  }
  if (!env.WOTM_NET) return false;
  n1.procs.push(spawn(exe, [join(rt, 'discroot/SCUS_971.97')], { cwd: join(rt, 'discroot'), env, stdio: ['ignore', 'ignore', openSync(n1.log, 'w')] }));
  return true;
}
const nativeLog = () => (existsSync(n1.log) ? readFileSync(n1.log, 'utf8') : '');

// a page that joins the world as a thin player
async function openPage(browser, base, name, monster) {
  const context = await browser.newContext({ viewport: { width: 960, height: 540 } });
  await context.addInitScript(envInit, { WOTM_MUTE: '1' });
  const page = await context.newPage();
  const errors = [];
  page.on('pageerror', (e) => errors.push(e.stack || e.message));
  await page.goto(`${base}/?world=1&thin=1&server=ws://127.0.0.1:${local.wsPort}`, { timeout: 120000 });
  await page.fill('#name', name);
  await page.locator('#joinWorld:not([hidden])').waitFor({ timeout: 90000 });
  await page.selectOption('#monster', String(monster));
  await page.click('#joinWorld');
  return { context, page, errors, log: async () => (await page.evaluate(() => (window.wotmLog || []).join('\n')).catch(() => '')) || '',
    text: async () => (await page.evaluate(() => document.body.innerText).catch(() => '')) || '' };
}
async function until(what, cond, ms) {
  const end = Date.now() + ms;
  while (Date.now() < end) { if (await cond()) return true; await sleep(2000); }
  console.log(`  (gave up waiting for ${what})`);
  return false;
}

let chromium, firefox;
try {
  const pw = await loadPlaywright();
  chromium = o.chrome === 'firefox' ? await launchFirefox(pw, {}) : (await launchBrowsers(pw, { n: 1, browser: o.chrome }))[0];
  firefox = await launchFirefox(pw, {});
  const base = `http://127.0.0.1:${local.webPort}`, base64 = `http://127.0.0.1:${web64}`;

  // --fill: thin load bots (wotm_net_load --thin) seat the fight first: as many as the world's places start it, the rest drop in, so N1,
  // C1 and F1 drop in after them (lib/bigmap.mjs fillPlan). Their game configuration is the copy's (its "[net] connecting ... config
  // <hash>" line), which the fight takes; it is written whole (renamed into place), so a bot never reads half of it
  if (o.fill) {
    const loadBin = join(REPO, 'native/net/build/wotm_net_load');
    const sim = JSON.parse(readFileSync(join(site, 'version.json'), 'utf8')).sim;
    const load = (bots, prefix, dropIn) => spawn(loadBin, [`127.0.0.1:${local.tcpPort}`, '--world', '--thin', '--ram', '128', '--bots', String(bots),
      '--seconds', String(o.seconds + 600), '--build', sim, '--prefix', prefix, '--config-file', fill.config, '--wait', '120', ...(dropIn ? ['--drop-in'] : [])],
      { stdio: ['ignore', openSync(join(out, `fill-${prefix}.log`), 'w'), openSync(join(out, `fill-${prefix}.err.log`), 'w')] });
    const plan = o.fillPlan;
    fill.procs.push(load(plan.first, 'A', false));
    const configOf = () => /\[net\] connecting to \S+ as server \(build \S+, config (\S+)\)/.exec(existsSync(join(out, 'copy-WRLD.log')) ? readFileSync(join(out, 'copy-WRLD.log'), 'utf8') : '')?.[1];
    check(await until('the copy says its configuration', async () => !!configOf(), 120000), 'the copy says its game configuration');
    writeFileSync(`${fill.config}.tmp`, `${configOf()}\n`);
    renameSync(`${fill.config}.tmp`, fill.config);
    if (plan.dropIns) {
      fill.procs.push(load(plan.dropIns, 'B', true));
      const seated = async () => (local.serverLog().match(/B0r0n\d+ joins the fight in seat \d+/g) ?? []).length >= plan.dropIns;
      check(await until('the dropping-in load bots seated', seated, 120000), `${plan.dropIns} load bots drop into the fight after the first ${plan.first}`);
    }
  }
  // 1-2. N1 starts the fight (C1 with --no-native); C1 and F1 join it
  if (o.native) {
    startNative();
    check(await runNative(), 'N1 (native, ram=128) got the big-map fight');
  }
  const [c1, f1] = await Promise.all([openPage(chromium, base, 'C1', 3), openPage(firefox, base, 'F1', 4)]);
  const drawing = async () => thinLines(await c1.log()).length > 0 && thinLines(await f1.log()).length > 0 &&
    (!o.native || thinLines(nativeLog()).length > 0);
  await until('every thin player drawing', drawing, 240000);
  let serverLog = local.serverLog();
  check(/match with \d+ player\(s\) \([^)]*\), stage 1,/.test(serverLog), 'the fight is on the big-map city (stage 1)');
  for (const n of [...(o.native ? ['N1'] : []), 'C1', 'F1']) check(new RegExp(`${n} joined`).test(serverLog), `${n} is let into the big-map world`);
  check(/\[web\] big-map stage: the 128 MB build \(big\/\)/.test(await c1.log()) && /\[web\] big-map stage: the 128 MB build/.test(await f1.log()),
    'C1 and F1 load their 128 MB build');
  if (o.monsters) {   // past 16: the copy formed every monster on the past-16 tables, and the players' MATCH said so
    const copyText = existsSync(join(out, 'copy-WRLD.log')) ? readFileSync(join(out, 'copy-WRLD.log'), 'utf8') : '';
    const monsters = past16FightMonsters(o.bigSeats || o.seats, o.monsters);   // the server caps --monsters by the fight's seats
    check(new RegExp(`\\[bigfight\\] ${monsters} monsters \\(\\d+ players\\).*past-16 slots armed`).test(copyText),
      `the copy forms ${monsters} monsters on the past-16 tables`);
    check(o.native ? /^WOTM_PAST16=1$/m.test(readFileSync(n1.env, 'utf8')) : /past-16 slots armed/.test(await c1.log()),
      o.native ? "N1's MATCH says past16=1" : "C1's game forms the fight on the past-16 tables (MATCH past16=1)");
    result.monsters = monsters;
    if (o.bigSeats) check(new RegExp(`match with ${o.bigSeats} player\\(s\\) \\([^)]*\\), stage 1,`).test(serverLog), `the fight seats ${o.bigSeats} (seats past 16)`);
    result.bigSeats = o.bigSeats;
    if (o.fillPlan.past16) {   // every place below 17 held by a load bot: the pages hold seats past 16, and draw them (the checks below)
      const seatOf = (n) => Number(new RegExp(`${n} joins the fight in seat (\\d+)`).exec(serverLog)?.[1] ?? 0);
      check(seatOf('C1') > 16 && seatOf('F1') > 16, `C1 and F1 hold seats past 16 (${seatOf('C1')}, ${seatOf('F1')})`);
      result.pageSeats = { C1: seatOf('C1'), F1: seatOf('F1') };
    }
  }

  // 3. S1 (64 MB) is refused
  const s1 = await openPage(chromium, base64, 'S1', 5);
  const refused = await until('S1 refused', async () => /big map that this game can't load/.test(await s1.text()), 60000);
  check(refused && !/S1 joined/.test(local.serverLog()), 'S1 (64 MB, no ram=) is refused the big-map world', (await s1.text()).slice(0, 200));

  // 4. the measured fight
  const copyPid = Number(/the server's copy of the fight starts \(pid (\d+)\)/.exec(local.serverLog())?.[1] ?? 0);
  const marks = { c1: thinLines(await c1.log()).length, f1: thinLines(await f1.log()).length, n1: thinLines(nativeLog()).length };
  const copyLog = () => { const f = join(out, 'copy-WRLD.log'); return existsSync(f) ? readFileSync(f, 'utf8') : ''; };
  const copyMark = copyLog().length;
  const cpu = [];
  const threads0 = threadTimes(copyPid);
  const t0 = Date.now();
  while (Date.now() - t0 < o.seconds * 1000) {
    if (copyPid) cpu.push(Number(spawnSync('ps', ['-o', '%cpu=', '-p', String(copyPid)], { encoding: 'utf8' }).stdout.trim() || 0));
    await sleep(5000);
  }
  const threads1 = threadTimes(copyPid), wall = (Date.now() - t0) / 1000;
  const during = { C1: thinLines(await c1.log()).slice(marks.c1), F1: thinLines(await f1.log()).slice(marks.f1),
    ...(o.native ? { N1: thinLines(nativeLog()).slice(marks.n1) } : {}) };
  result.clients = Object.fromEntries(Object.entries(during).map(([k, v]) => [k, summary(v)]));
  const copyPart = copyLog().slice(copyMark);
  const headless = [...copyPart.matchAll(/\[headless\] fight frame \d+: ([\d.]+) frames\/s, ([\d.]+) ms of process CPU per frame/g)];
  const stream = [...copyPart.matchAll(/\[thin\] stream: 300 frames recorded, ([\d.]+) KB a frame \(largest ([\d.]+)\)/g)];
  result.copy = { cpuMsPerFrame: median(headless.map((m) => Number(m[2]))), rate: median(headless.map((m) => Number(m[1]))),
    psCpuMedian: median(cpu), psCpuMax: Math.max(0, ...cpu), streamKbMedian: median(stream.map((m) => Number(m[1]))),
    streamKbLargest: Math.max(0, ...stream.map((m) => Number(m[2]))), env: o.copyEnv };
  // each thread's CPU over the measured window, per fight frame at the copy's rate, busiest first (the first is the game thread); none
  // when the copy's threads changed in the window
  result.copy.threadMsPerFrame = threadMsPerFrame(threads0, threads1, wall * (result.copy.rate || 30));
  console.log(result.copy.threadMsPerFrame ? `copy threads: ${result.copy.threadMsPerFrame.join(', ')} ms of CPU per fight frame (busiest first)`
    : 'copy threads: none (the copy\'s threads changed during the window)');
  // the game thread's own CPU per fight frame, the [thin] link lines (frames replaced before they left the copy) and the game thread's
  // waits for its recording thread
  const game = [...copyPart.matchAll(/\[headless\] fight frame \d+: .* \(the game thread ([\d.]+)\)/g)].map((m) => Number(m[1]));
  const link = [...copyPart.matchAll(/\[thin\] link: (\d+) frames handed over, (\d+) replaced/g)];
  result.copy.gameMsMedian = median(game), result.copy.gameMsMax = Math.max(0, ...game);
  result.copy.handedOver = link.reduce((a, m) => a + Number(m[1]), 0), result.copy.replaced = link.reduce((a, m) => a + Number(m[2]), 0);
  const waits = [...copyPart.matchAll(/\[thin\] recording thread: .*; the game thread waited for it (\d+) times, ([\d.]+) ms in all/g)];
  result.copy.recorderWaits = waits.reduce((a, m) => a + Number(m[1]), 0);
  result.copy.recorderWaitMs = Math.round(waits.reduce((a, m) => a + Number(m[2]), 0));
  console.log(`copy game thread: ${result.copy.gameMsMedian} ms of CPU per fight frame median (max ${result.copy.gameMsMax}); frames handed ` +
    `over ${result.copy.handedOver}, replaced before they left ${result.copy.replaced}; waits for the recording thread ` +
    `${result.copy.recorderWaits} (${result.copy.recorderWaitMs} ms)`);
  for (const [k, s] of Object.entries(result.clients))
    console.log(`${k}: ${s.n} windows, seat ${s.fpsMedian} fps (min ${s.fpsMin}), ${s.kbitMedian} kbit/s median (max ${s.kbitMax})`);
  console.log(`copy: ${result.copy.cpuMsPerFrame} ms of CPU per fight frame at ${result.copy.rate} frames/s, ps ${result.copy.psCpuMedian}% median ` +
    `(max ${result.copy.psCpuMax}%), stream ${result.copy.streamKbMedian} KB a frame (largest ${result.copy.streamKbLargest})`);
  for (const [k, s] of Object.entries(result.clients)) check(s.n > 0 && s.fpsMedian >= 25, `${k} draws its seat at 25 fps or more (${s.fpsMedian})`);
  check(!/\[thin\] the server's level differs/.test(nativeLog() + (await c1.log()) + (await f1.log())), "every thin player's level is the copy's");
  check(!/FROZE/.test(copyLog()), 'the copy never froze');
  writeFileSync(join(out, 'c1.log'), await c1.log());
  writeFileSync(join(out, 'f1.log'), await f1.log());

  // 5. every 128 MB player leaves; the world moves off the big map and S1 gets in (with --no-native the world is empty by then: it
  // moves off at S1's admission)
  for (const p of [...n1.procs, ...fill.procs]) p.kill('SIGTERM');
  await c1.context.close();
  await f1.context.close();
  // the load bots gone before S1 tries again (with --no-native nothing else waits for the world to empty)
  const exited = (p) => p.exitCode !== null || p.signalCode !== null;
  check(await until('the load bots gone', async () => fill.procs.every(exited), 30000), 'the load bots leave the world');
  const moved = o.native && await until('the world off the big map', async () =>
    movedOffBigMap(local.serverLog(), '1', '4'), 180000);
  if (o.native) check(moved, 'with no 128 MB fighter left, the world moves off the big map to stage 4');
  await s1.context.close();
  const s1b = await openPage(chromium, base64, 'S1', 5);
  const s1in = await until('S1 in a stage-4 fight', async () => /S1 joined/.test(local.serverLog()) && thinLines(await s1b.log()).length > 0, 240000);
  serverLog = local.serverLog();
  check(s1in && /match with \d+ player\(s\) \([^)]*S1[^)]*\), stage 4,/.test(serverLog), 'S1 (64 MB) then plays the world on stage 4',
    serverLog.split('\n').filter((l) => /S1|stage 4/.test(l)).slice(-3).join(' | '));
  if (!o.native) check(movedOffBigMap(serverLog, '1', '4'), 'with no 128 MB fighter left, the world moves off the big map to stage 4');
  writeFileSync(join(out, 's1.log'), await s1b.log());
} finally {
  for (const p of [...n1.procs, ...fill.procs]) p.kill('SIGTERM');
  await chromium?.close().catch(() => {});
  await firefox?.close().catch(() => {});
  for (const c of children) c.kill('SIGTERM');
  await local.stop();
}
if (o.json) writeFileSync(o.json, JSON.stringify({ ...result, failures }, null, 1));
console.log(`${failures.length} failed (logs: ${out})`);
process.exit(failures.length ? 1 : 0);

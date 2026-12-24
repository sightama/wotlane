// ABOUTME: How a 128 MB page joins a big-map world, measured: thin (?thin=1) or the page's default stream-first join. Reports the time
// ABOUTME: to the first drawn frame, the seat's frame rate, the browser's CPU, memory and bytes received, and the server's promotion and desync events.
import { cpSync, existsSync, mkdtempSync, mkdirSync, openSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { spawn, spawnSync } from 'node:child_process';
import os from 'node:os';
import { REPO, cdpBrowser, drawsAsAsked, launchBrowsers, launchFirefox, loadPlaywright, startLocal, webglRenderer } from './lib/infra.mjs';
import { envInit, sleep } from './lib/player.mjs';
import { contextOptions } from './lib/phone.mjs';
import { bigMapRefusal, worldRefusals } from './lib/bigmap.mjs';
import { unexpectedConsoleErrors } from './lib/logs.mjs';

const USAGE = `usage: node tools/browser_mp_test/bigmap_join.mjs --mods <folder> --join thin|stream [--browser firefox|chromium|chromium-gpu|chrome|webkit] [--site <dist>] [--server <wotm_server>]
                                                     [--seconds S] [--phone | --phone-size] [--cpu-throttle N] [--device-memory GB] [--out <folder>] [--json <file>]
  --mods     a mods folder with one mod whose levels/CENTRAL.json says "bigMap": true (CENTRAL, stage 1, is the world's big-map city)
  --join     thin: the page opens with ?thin=1 and only draws the copy's frames; stream: the page's default join (stream-first: it
             draws the copy's frames while its own game catches up hidden, then switches to the game)
  --browser  firefox (Playwright's, on the graphics card; default), chromium (Playwright's, software GL: the big-map gate refuses it),
             chromium-gpu (Playwright's Chromium on the graphics card; a software renderer fails the run),
             chrome (the installed Chrome on its GPU; WOTM_LANE_AWAY=1) or webkit (Playwright's, Safari's engine, in a persistent profile for OPFS)
  --site     a web_dist built with tools/build_web.sh --big (default <runtime>/web_dist)
  --server   the wotm_server to run (default native/net/build/wotm_server): another commit's, to measure a join rule against
  --seconds  how long the page is measured once it draws (default 90)
  --phone    (chrome, chromium, chromium-gpu, webkit) a phone: in Chromium an Android phone (412x915 at 2.6x, touch, a mobile user agent), in WebKit
             Playwright's iPhone 13 held sideways: what web/lobby.js phoneDevice reads, so the RAM gate (helloRam) keeps it to the 64 MB
             build and the big map refuses it (reported as refused)
  --phone-size  that phone's screen with no phone signals: how a phone-class device the gate lets in draws
  --bigmap-phone  the page is opened with WOTM_BIGMAP_PHONE=1: a phone may load big maps, to draw the copy's stream only (web/lobby.js)
  --cpu-throttle N  (chrome, chromium, chromium-gpu) CDP slows the page's main thread N times (its workers keep their speed)
  --device-memory GB  what navigator.deviceMemory says (Chrome reports 0.25 to 8; the gate refuses under 4)
What runs: wotm_server --world on cities 1,4 with --bigmap-stages 1, bots, the server clock and the thin stream, its copy the 128 MB
native build (runtime/build_server) with the mods; N1, a native 128 MB thin player (hidden, muted), starts the big-map fight; then
P1, one headless muted page of the --big site, joins it as --join says and is measured:
  - first frame: seconds from the join click to the first frame the page draws (the copy's stream, or its game);
  - seat rate: the page's frames a second (its [thin] lines while it draws the stream, its [native] lines once it runs the game);
  - browser CPU (% of one core, the whole process tree, ps) and memory (MB resident, the tree), sampled every 5 s; WebKit's pages run
    in XPC services outside the tree, so for webkit only the page's own wasm memory (also reported for the others) is measured;
  - received: Mbit/s into the browser's processes (nettop), over the measured window;
  - events: promoted, demoted, desync, repaired and taken out, from the server's log and the page's;
  - console errors: the page's, less the signed-out /api/me 401 and what a local dist lacks (lib/logs.mjs unexpectedConsoleErrors).
Prints one summary line and writes --json. Run it under heavy-run; headless and muted.`;

function args() {
  const o = { site: '', mods: '', join: '', browser: 'firefox', seconds: 90, out: '', json: '', server: '', phone: false, phoneSize: false, bigmapPhone: false, cpuThrottle: 1, deviceMemory: 0 };
  const a = process.argv.slice(2);
  for (let i = 0; i < a.length; i++) {
    const k = a[i], v = () => { if (i + 1 >= a.length) { console.error(USAGE); process.exit(2); } return a[++i]; };
    if (k === '-h' || k === '--help') { console.log(USAGE); process.exit(0); }
    else if (k === '--site') o.site = resolve(v());
    else if (k === '--server') o.server = resolve(v());
    else if (k === '--mods') o.mods = resolve(v());
    else if (k === '--join') o.join = v();
    else if (k === '--browser') o.browser = v();
    else if (k === '--seconds') o.seconds = Number(v());
    else if (k === '--out') o.out = resolve(v());
    else if (k === '--json') o.json = resolve(v());
    else if (k === '--phone') o.phone = true;
    else if (k === '--phone-size') o.phoneSize = true;
    else if (k === '--bigmap-phone') o.bigmapPhone = true;
    else if (k === '--cpu-throttle') o.cpuThrottle = Number(v());
    else if (k === '--device-memory') o.deviceMemory = Number(v());
    else { console.error(`unknown option ${k}\n${USAGE}`); process.exit(2); }
  }
  if ((o.phone || o.phoneSize) && o.browser === 'firefox') { console.error(`error: ${o.phone ? '--phone' : '--phone-size'} needs --browser chrome, chromium, chromium-gpu or webkit (Firefox has no phone view)`); process.exit(2); }
  if (o.cpuThrottle > 1 && !cdpBrowser(o.browser)) { console.error('error: --cpu-throttle needs --browser chromium, chromium-gpu or chrome (DevTools protocol)'); process.exit(2); }
  if (!o.mods || !['thin', 'stream'].includes(o.join) || !['chrome', 'chromium', 'chromium-gpu', 'firefox', 'webkit'].includes(o.browser) || !(o.seconds > 0) ||
      !(o.cpuThrottle >= 1) || !(o.deviceMemory >= 0)) {
    console.error(USAGE);
    process.exit(2);
  }
  return o;
}

const o = args();
if (!existsSync(o.mods)) { console.error(`no mods folder at ${o.mods}`); process.exit(2); }
const rt = join(REPO, 'runtime');
const site0 = o.site || join(rt, 'web_dist');
if (!existsSync(join(site0, 'big', 'wotm.wasm'))) { console.error(`no big/wotm.wasm in ${site0}: sh tools/build_web.sh --big`); process.exit(2); }
if (!existsSync(join(site0, 'messages.js'))) { console.error(`no messages.js in ${site0}: not a web_dist (tools/build_web.sh)`); process.exit(2); }
// the big-map refusal as the site under test words it (its own messages.js: --site can be another build than this checkout)
const siteRefusals = worldRefusals(join(site0, 'messages.js'));
const exe = join(rt, 'build_server', 'ps2xRuntime', 'wotm');
if (!existsSync(exe)) { console.error(`no ${exe}: sh tools/setup_server_build.sh`); process.exit(2); }
const out = o.out || mkdtempSync(join(os.tmpdir(), 'bigmap-join-'));
mkdirSync(out, { recursive: true });
const mods = join(out, 'mods');
rmSync(mods, { recursive: true, force: true });
cpSync(join(REPO, 'mods'), mods, { recursive: true });
cpSync(o.mods, mods, { recursive: true });
const big = spawnSync('python3', [join(REPO, 'tools/bigmap_stages.py'), mods], { encoding: 'utf8' }).stdout.trim();
if (!`,${big},`.includes(',1,')) { console.error(`no mod in ${o.mods} makes CENTRAL a big map`); process.exit(2); }
const site = join(out, 'site');
rmSync(site, { recursive: true, force: true });
cpSync(site0, site, { recursive: true });
const wm = spawnSync('python3', [join(REPO, 'tools/web_mods.py'), mods, join(site, 'mods')], { encoding: 'utf8' });
if (wm.status) { console.error(`web_mods.py failed: ${wm.stderr}`); process.exit(1); }

const iso = readFileSync(join(rt, '.wotm_iso'), 'utf8').trim();
const local = await startLocal({
  site, data: join(rt, 'web_data'), server: o.server || join(REPO, 'native/net/build/wotm_server'), outDir: out,
  serverArgs: ['--world', '--world-bots', '--world-wait', '15', '--world-stages', '1,4', '--bigmap-stages', '1', '--server-clock',
    '--thin-stream', '--sim-exe', exe, '--sim-elf', join(rt, 'discroot/SCUS_971.97'), '--sim-iso', iso, '--sim-log', out,
    '--sim-env', `WOTM_MODS=${mods}`],
});
const children = [spawn('caffeinate', ['-d', '-i', '-s', '-w', String(process.pid)], { stdio: 'ignore' })];   // never -u
const median = (xs) => { const s = [...xs].sort((a, b) => a - b); return s.length ? s[Math.floor(s.length / 2)] : 0; };

// N1: the native 128 MB thin player that starts the big-map fight
const n1 = { env: join(out, 'n1.env'), log: join(out, 'n1.err.log'), procs: [] };
async function startNative() {
  const build = readFileSync(join(rt, 'build_server/ps2xRuntime/wotm.buildid'), 'utf8').trim();
  n1.procs.push(spawn('python3', [join(REPO, 'tools/net_lobby.py'), '--server', `127.0.0.1:${local.tcpPort}`, '--build', build, '--code', 'WRLD',
    '--name', 'N1', '--monster', '3', '--thin', '--ram', '128', '--stay'], { stdio: ['ignore', openSync(n1.env, 'w'), openSync(join(out, 'n1.lobby.log'), 'w')] }));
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

// The browser's processes: this script's descendants whose command is the browser's (Playwright's Browser has no process id; the
// server, its copy and N1 are descendants too). CPU (% of one core) and resident MB summed over them
const BROWSER_COMMAND = /chrom|firefox|plugin-container|Helper/i;
function tree() {
  const rows = spawnSync('ps', ['-axo', 'pid=,ppid=,%cpu=,rss=,comm='], { encoding: 'utf8' }).stdout.trim().split('\n').map((l) => {
    const m = /^\s*(\d+)\s+(\d+)\s+([\d.]+)\s+(\d+)\s+(.*)$/.exec(l);
    return m ? { pid: Number(m[1]), ppid: Number(m[2]), cpu: Number(m[3]), rss: Number(m[4]), comm: m[5] } : null;
  }).filter(Boolean);
  const kids = new Map();
  for (const r of rows) kids.set(r.ppid, [...(kids.get(r.ppid) ?? []), r.pid]);
  const below = new Set();
  for (const stack = [process.pid]; stack.length;) for (const k of kids.get(stack.pop()) ?? []) if (!below.has(k)) { below.add(k); stack.push(k); }
  const pids = new Set();
  let cpu = 0, rss = 0;
  for (const r of rows) if (below.has(r.pid) && BROWSER_COMMAND.test(r.comm)) { pids.add(r.pid); cpu += r.cpu; rss += r.rss; }
  return { pids, cpu, mb: rss / 1024 };
}
function bytesIn(pids) {
  const lines = spawnSync('nettop', ['-P', '-L', '1', '-n', '-x', '-J', 'bytes_in'], { encoding: 'utf8' }).stdout.split('\n');
  let sum = 0;
  for (const l of lines) {
    const m = /\.(\d+),(\d+),/.exec(l);
    if (m && pids.has(Number(m[1]))) sum += Number(m[2]);
  }
  return sum;
}

const rate = (text) => {   // the page's frames a second: its [thin] lines, then its [native] frame counter
  const thin = [...text.matchAll(/\[thin\] frame \d+: 300 frames drawn in [\d.]+ s \(([\d.]+) a second\)/g)].map((m) => Number(m[1]));
  const nat = [...text.matchAll(/^([\d.]+)s \[native\] frame (\d+) redraws=/gm)].map((m) => [Number(m[1]), Number(m[2])]);
  const game = [];
  for (let i = 1; i < nat.length; i++) if (nat[i][0] > nat[i - 1][0]) game.push((nat[i][1] - nat[i - 1][1]) / (nat[i][0] - nat[i - 1][0]));
  return { thin, game };
};
const firstFrameAt = (text) => {
  const m = /^([\d.]+)s \[(thin\] (stream-first: first frame|the fight's level is loaded)|native\] frame \d+ redraws=)/m.exec(text);
  return m ? Number(m[1]) : null;
};
// the stream's wire rate from the page's own [thin] lines ("... (59.8 a second), 412 kbit/s on the wire"), one per 300 frames
const thinKbit = (text) => [...text.matchAll(/\[thin\] frame \d+: 300 frames drawn in [\d.]+ s \([\d.]+ a second\), (\d+) kbit\/s on the wire/g)]
  .map((m) => Number(m[1]));

let browser, profile = '';
const consoleErrors = [];
const result = { join: o.join, browser: o.browser, device: { phone: o.phone, phoneSize: o.phoneSize, bigmapPhone: o.bigmapPhone, cpuThrottle: o.cpuThrottle, deviceMemory: o.deviceMemory } };
let failed = '';
try {
  if (!(await startNative())) throw new Error('N1 got no big-map fight');
  const pw = await loadPlaywright();
  // the device: a phone (what the page's phoneDevice reads: a mobile user agent, touch, a coarse pointer), or a phone's screen alone
  const device = contextOptions(pw.devices, o.browser, o.phone ? 'phone' : o.phoneSize ? 'phone-size' : 'desktop');
  let context;
  if (o.browser === 'webkit') {   // a persistent profile: Playwright's throwaway WebKit contexts refuse OPFS
    profile = mkdtempSync(join(os.tmpdir(), 'bigmap-join-webkit-'));
    context = browser = await pw.webkit.launchPersistentContext(profile, { headless: true, ...device });
  } else {
    browser = o.browser === 'firefox' ? await launchFirefox(pw, {}) : (await launchBrowsers(pw, { n: 1, browser: o.browser }))[0];
    context = await browser.newContext(device);
  }
  await context.addInitScript(envInit, { WOTM_MUTE: '1' });
  if (o.browser === 'webkit')   // WebKit has no mute switch: the page's master volume at 0 too (web/volume.js, front.js 'wotlane.' prefix)
    await context.addInitScript(() => { try { localStorage.setItem('wotlane.volume', '0'); } catch { /* no storage */ } });
  if (o.deviceMemory)   // what navigator.deviceMemory says (Chrome: 0.25 to 8)
    await context.addInitScript((gb) => Object.defineProperty(Navigator.prototype, 'deviceMemory', { get: () => gb, configurable: true }), o.deviceMemory);
  const page = context.pages()[0] ?? await context.newPage();
  // the renderer the page draws with (judgeJoin fails a chromium-gpu view in software)
  result.renderer = await webglRenderer(page);
  console.log(`${o.browser}: WebGL renderer ${result.renderer || '(none)'}`);
  if (!drawsAsAsked(o.browser, result.renderer)) throw new Error(`chromium-gpu drew in software (${result.renderer || 'no renderer named'})`);
  page.on('console', (m) => { if (m.type() === 'error') consoleErrors.push({ text: m.text(), url: m.location().url ?? '' }); });
  page.on('pageerror', (e) => consoleErrors.push({ text: `uncaught: ${e?.message ?? e}`, url: page.url() }));   // never on the console
  if (o.cpuThrottle > 1)   // CDP slows the page's main thread only (not its workers)
    await (await context.newCDPSession(page)).send('Emulation.setCPUThrottlingRate', { rate: o.cpuThrottle });
  const log = async () => (await page.evaluate(() => (window.wotmLog || []).join('\n')).catch(() => '')) || '';
  const pageText = async () => (await page.evaluate(() => document.body.innerText).catch(() => '')) || '';
  await page.goto(`http://127.0.0.1:${local.webPort}/?world=1${o.join === 'thin' ? '&thin=1' : ''}${o.bigmapPhone ? '&WOTM_BIGMAP_PHONE=1' : ''}&server=ws://127.0.0.1:${local.wsPort}`, { timeout: 120000 });
  await page.fill('#name', 'P1');
  await page.locator('#joinWorld:not([hidden])').waitFor({ timeout: 90000 });
  await page.selectOption('#monster', '3');
  const clickAt = await page.evaluate(() => performance.now() / 1000);
  await page.click('#joinWorld');
  const end = Date.now() + 300000;
  let first = null, refusal = '';
  while (Date.now() < end && first === null && !refusal) {
    first = firstFrameAt(await log());
    refusal = bigMapRefusal(await pageText(), siteRefusals) ?? '';
    if (first === null && !refusal) await sleep(1000);
  }
  result.refused = refusal || null;   // the gate (helloRam: a phone, under 4 GB or software GL) keeps the page to its 64 MB build
  if (refusal) result.refusedBy = await page.evaluate(() => window.wotmBigMapBlock ?? null).catch(() => null);   // which of them (web/lobby.js)
  if (refusal) throw new Error('refused');
  if (first === null) throw new Error(`P1 drew no frame in 300 s; its log ends:\n${(await log()).split('\n').slice(-12).join('\n')}`);
  result.firstFrameS = Number((first - clickAt).toFixed(1));
  // the measured window
  const textBefore = await log(), before = rate(textBefore);
  const pids0 = tree().pids, in0 = bytesIn(pids0), t0 = Date.now();
  const cpu = [], mb = [], wasmMb = [];
  while (Date.now() - t0 < o.seconds * 1000) {
    const t = tree();
    cpu.push(t.cpu), mb.push(t.mb);
    wasmMb.push(await page.evaluate(() => (window.Module?.HEAPF32 ? window.Module.HEAPF32.buffer.byteLength / 1048576 : 0)).catch(() => 0));
    await sleep(5000);
  }
  const secs = (Date.now() - t0) / 1000, in1 = bytesIn(tree().pids);
  const text = await log(), after = rate(text);
  const thinFps = after.thin.slice(before.thin.length), gameFps = after.game.slice(before.game.length);
  const server = local.serverLog();
  const count = (re, s) => (s.match(re) ?? []).length;
  Object.assign(result, {
    seatFps: { thin: median(thinFps), thinMin: thinFps.length ? Math.min(...thinFps) : null, game: median(gameFps),
      gameMin: gameFps.length ? Math.min(...gameFps) : null },
    // WebKit's processes are not in the tree (XPC services): no CPU, resident memory or nettop bytes for it
    cpuPct: o.browser === 'webkit' ? null : { median: median(cpu), max: Math.max(...cpu) },
    memMb: o.browser === 'webkit' ? null : { median: Math.round(median(mb)), max: Math.round(Math.max(...mb)) },
    wasmMb: Math.round(Math.max(...wasmMb)),   // the page's wasm memory (the 128 MB build's guest RAM and the heap around it)
    mbitIn: o.browser === 'webkit' ? null : Number(((in1 - in0) * 8 / secs / 1e6).toFixed(2)),
    wireKbit: median(thinKbit(text).slice(thinKbit(textBefore).length)),   // the page's own [thin] lines: the stream's kbit/s
    events: {
      promoted: count(/event=promoted player=P1/g, server) + count(/\[dropin\] stream-first: promoted/g, text),
      demoted: count(/\[dropin\] demotion/g, text), desync: count(/P1[^\n]*desync|desync[^\n]*P1/gi, server),
      repaired: count(/P1[^\n]*repair|repair[^\n]*P1/gi, server), takenOut: count(/P1[^\n]*(taken out|could not keep up)/g, server),
    },
    thinAtEnd: /\[thin\] (the fight's level is loaded|stream-first: drawing)/.test(text) && !/stream-first: switching to the game/.test(text),
  });
  writeFileSync(join(out, 'p1.log'), text);
} catch (e) {
  if (e.message !== 'refused') failed = e.message;
} finally {
  for (const p of n1.procs) p.kill('SIGTERM');
  await browser?.close().catch(() => {});
  if (profile) rmSync(profile, { recursive: true, force: true });
  for (const c of children) c.kill('SIGTERM');
  await local.stop();
}
const unexpected = unexpectedConsoleErrors(consoleErrors, { localSite: `http://127.0.0.1:${local.webPort}/` });
result.consoleErrors = { count: unexpected.length, first: unexpected.slice(0, 3).map((e) => `${e.text} (${e.url})`) };
writeFileSync(join(out, 'p1-console.log'), consoleErrors.map((e) => `${e.text} (${e.url})`).join('\n') + '\n');
if (failed) result.error = failed;
if (o.json) writeFileSync(o.json, JSON.stringify(result, null, 1));
console.log(JSON.stringify(result));
console.log(`logs: ${out}`);
process.exit(failed ? 1 : 0);

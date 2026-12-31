#!/usr/bin/env node
// ABOUTME: Check of the server's own copy of a world fight with browser (and native) members: a local wotm_server --world --sim-exe and a
// ABOUTME: built site; the copy must match every member's state, donate a joiner's state alone and take out a member made to desync.
import { spawn } from 'node:child_process';
import { mkdirSync, mkdtempSync, openSync, readdirSync, readFileSync, writeFileSync } from 'node:fs';
import { join, resolve } from 'node:path';
import os from 'node:os';
import { crc32, deflateSync } from 'node:zlib';
import { parseArgs } from 'node:util';
import { freePort, launchBrowsers, launchFirefox, loadPlaywright, REPO } from './lib/infra.mjs';
import { audioProbe, listen } from './lib/audio.mjs';
import { envInit } from './lib/player.mjs';
import { selfTop } from './lib/cpuprofile.mjs';

const USAGE = `Usage: node tools/browser_mp_test/server_copy.mjs --site <built web_dist> --data <folder with game.iso and SCUS_971.97>
                       --runtime <runtime folder of the same build> [options]
  --members N          browser members in the world (1 to 3; default 2)   --firefox K  the last K of them in Firefox (the rest --browser)
  --browser chromium|chrome   the other members' browser (default chromium: Playwright's bundled one; chrome: the installed Chrome)
  --native             one more member: the native game of the runtime (hidden, silent)
  --natives N          N such native members (N1..NN; with --native, at least 1): real games for the seats past the browsers' (16 humans)
  --native-stream-first  native member N1 sends promote=1 demote=1 (--stream-first) and runs with WOTM_STREAMFIRST=1
  --native-env K=V     more game environment for native member N1 (repeatable; e.g. WOTM_FRAMESPIN=50@350-470)
  --member-stream-first  browser member M1 opens with ?WOTM_STREAMFIRST=1 (sends promote=1 demote=1)
  --member-env K=V     more game environment for browser member M1 (repeatable; e.g. WOTM_FRAMESPIN=90@350-480)
  --expect-demote      with --clock --native-stream-first: checks that N1 was demoted instead of taken out, promoted back, and did not flap
  --expect-demote-stay with --clock --native-stream-first: checks that N1 was demoted twice within 30 s and stayed on the stream without flapping
  --expect-demote-slow with --clock --native-stream-first: checks that persistently slow N1 paused its hidden game fast and streamed at >= 20 fps
  --expect-member-demote with --clock --member-stream-first: checks that browser member M1 was demoted, promoted back, and did not flap
  --desync-at F        the last browser member's state is made to differ at fight frame F (WOTM_DESYNC_AT): the copy must take it out
  --repair             browser members open with ?WOTM_REPAIR=1 (sends repair=1 in HELLO): with --desync-at F, expects repair and play-on
  --clock              the server clock (wotm_server --server-clock): the fight runs on the server's frames
  --load-bots N        N network players from wotm_net_load (varied buttons every frame, no game) join after the members, with this
                       build's id. Load only: they send no state hashes, so while they hold seats the room's hashes never complete and
                       nothing is checked (no desync check, no joiner check); for state proofs use --natives
  --thin               a thin spectator (wotm_server --thin-stream; docs/ONLINE.md "Thin spectators"): a phone-sized page (--browser)
                       that watches with ?thin=1 and draws the copy's frames with no game; its rate, bytes and a screenshot per seat
                       it follows (1, 2, 5, and 13 in a world of more than 8 seats), and the copy's sounds placed for the seat; with
                       --server-arg=--sim-env --server-arg=WOTM_THIN_AOI=<radius> the copy's area of interest too
  --thin-player        a thin player (with --clock and --thin; docs/ONLINE.md "Thin players"): a phone-sized page with ?thin=1 that
                       joins the fight in progress as a player: it takes a seat with no state, its samples go to the server as
                       proposals and it draws its own seat's frames
  --thin-start         the thin player joins with the members instead, so it holds a seat from the fight's start (1 to 4: the orbit
                       camera), and its mouse and right stick turn the camera (WOTM_ORBITMOUSE, WOTM_RIGHTSTICK): its local camera
                       must turn ahead of the copy's, its turn math must give the copy's turn between two frames, and a press must
                       show at once
  --thin-profile S     with --thin and a Chrome-family --browser: once the thin page draws, its main thread is slowed (--thin-throttle,
                       default 4: the phone profile) and measured for S seconds: work per presented frame, frames drawn a second, the
                       game's GPU time per redraw (with --thin-env WOTM_DRAWSTATS=1) and a CPU profile by self time
  --thin-env K=V       more game environment for the thin page (repeatable; e.g. WOTM_DRAWSTATS=1, or a drawing switch for an A/B)
  --thin-firefox       the thin pages in Firefox instead of --browser (a phone-sized page with touch; Firefox has no mobile mode)
  --copy-exe <program>  what the server runs as its copy (default: the runtime's wotm; tools/linux_copy.sh: the x86-64 Linux build)
  --join-after S       seconds of fight before a joiner page comes (default 30; 0: none): its state must come from the copy alone
  --join-firefox       the joiner page in Firefox instead of --browser
  --park               a bots-off world with parked seats (wotm_server --world-park-seats instead of --world-bots): checks every
                       game parked the free seats from the first frame, the joiner took a seat with no restart and its seat unparked
  --host-after S       the copy runs on a copy host (a second wotm_server --copy-host) that connects S seconds into the fight: the
                       fight starts with no copy, the late copy takes a member's state and referees, and the joiner gets the copy's state
  --stream-first       with --clock and --join-after: the joiner page uses ?WOTM_STREAMFIRST=1 (starts on the copy's stream, then promotes)
  --run S              seconds of fight after that (default 60)    --delay F  the server's fixed input delay (default 3)
  --server-arg A       one more wotm_server argument (repeatable: --server-arg=--world-monsters --server-arg=16 for a 16-monster world)
  --own-texture <file>  M1 starts with a texture mod of its own (OPFS mods/texture_proof/<file>, e.g. MON/lizard0_t0004.png: its
                       Togera, solid magenta) and the last member without: M1 must draw it (magenta in its screenshots, before and
                       after a round's end, none in the last member's), and the state hashes of both pages and the copy stay alike
  --own-round S        with --own-texture, the longest wait for a round to end (default 300)
  --out <dir>          logs and results.json (default: a temporary folder)
The server starts the runtime's headless game (build_dev/ps2xRuntime/wotm) as its copy of every world fight. Browsers run headless and
muted; the native member and the copy are silent. Exit code 0 when every check passed.`;
const { values: v } = parseArgs({
  options: {
    site: { type: 'string' }, data: { type: 'string' }, runtime: { type: 'string' }, members: { type: 'string', default: '2' },
    firefox: { type: 'string', default: '0' }, browser: { type: 'string', default: 'chromium' }, native: { type: 'boolean', default: false },
    'desync-at': { type: 'string' }, 'join-after': { type: 'string', default: '30' }, run: { type: 'string', default: '60' }, 'copy-exe': { type: 'string' },
    clock: { type: 'boolean', default: false }, thin: { type: 'boolean', default: false }, 'load-bots': { type: 'string', default: '0' },
    'thin-player': { type: 'boolean', default: false }, 'thin-start': { type: 'boolean', default: false },
    'thin-profile': { type: 'string', default: '0' }, 'thin-throttle': { type: 'string', default: '4' },
    'thin-env': { type: 'string', multiple: true, default: [] },
    'thin-firefox': { type: 'boolean', default: false },
    'join-firefox': { type: 'boolean', default: false },
    park: { type: 'boolean', default: false }, 'host-after': { type: 'string', default: '0' },
    'stream-first': { type: 'boolean', default: false },
    'native-stream-first': { type: 'boolean', default: false },
    'native-env': { type: 'string', multiple: true, default: [] },
    'member-stream-first': { type: 'boolean', default: false },
    'member-env': { type: 'string', multiple: true, default: [] },
    'own-texture': { type: 'string' }, 'own-round': { type: 'string', default: '300' },
    'expect-demote': { type: 'boolean', default: false },
    'expect-demote-stay': { type: 'boolean', default: false },
    'expect-demote-slow': { type: 'boolean', default: false },
    'expect-member-demote': { type: 'boolean', default: false },
    repair: { type: 'boolean', default: false },
    natives: { type: 'string', default: '0' },
    delay: { type: 'string', default: '3' }, out: { type: 'string' }, 'server-arg': { type: 'string', multiple: true, default: [] },
    help: { type: 'boolean', default: false },
  },
});
if (v.help || !v.site || !v.data || !v.runtime) {
  console.log(USAGE);
  process.exit(v.help ? 0 : 2);
}
if (Number(v['thin-profile']) > 0 && (v['thin-firefox'] || !v.thin)) {   // the profile and the throttle go through Chrome's DevTools protocol
  console.error('--thin-profile needs --thin with a Chrome-family thin page (not --thin-firefox)');
  process.exit(2);
}
if (v['own-texture'] && (Number(v.members) < 2 || Number(v.firefox) > 0 || !/_(rtx_)?t\d+\.png$/i.test(v['own-texture']))) {
  console.error('--own-texture needs 2 or more Chromium-family members and a file named <file>_t<id>.png');
  process.exit(2);
}
// the server runs its copy in the ELF's folder and this script runs the native member there: every path is made absolute
for (const k of ['site', 'data', 'runtime', 'copy-exe']) if (v[k]) v[k] = resolve(v[k]);
const members = Number(v.members), firefoxMembers = Number(v.firefox), joinAfter = Number(v['join-after']), runS = Number(v.run);
const hostAfter = Number(v['host-after']);
const desyncAt = v['desync-at'];
const loadBots = Number(v['load-bots']);
const natives = Math.max(Number(v.natives), v.native ? 1 : 0);
// the world's seats: wotm_server --players ("--players", "16" or "--players=16"), 8 by default
const seats = (() => {
  const a = v['server-arg'], i = a.findIndex((x) => x === '--players' || x.startsWith('--players='));
  return i < 0 ? 8 : Number(a[i].includes('=') ? a[i].split('=')[1] : a[i + 1]);
})();
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const results = [];
let thinProfile = null;   // --thin-profile's numbers (profileThin)
const thinProfiled = Number(v['thin-profile']) > 0;
const check = (name, ok, detail = '') => { results.push({ name, ok, detail }); console.log(`${ok ? 'ok     ' : 'FAILED '} ${name}${detail ? ': ' + detail : ''}`); };

const work = v.out ?? mkdtempSync(join(os.tmpdir(), 'server-copy-'));
mkdirSync(join(work, 'diag'), { recursive: true });
const loadAtStart = os.loadavg().map((l) => l.toFixed(1));
const [tcp, ws, web] = [await freePort(), await freePort(), await freePort()];
const exe = join(v.runtime, 'build_dev/ps2xRuntime/wotm'), elf = join(v.runtime, 'discroot/SCUS_971.97');
const iso = readFileSync(join(v.runtime, '.wotm_iso'), 'utf8').trim();
const serverLogPath = join(work, 'servers.log');
const log = openSync(serverLogPath, 'w');
// the copy's files: the server's own (--sim-exe), or with --host-after a copy host's, which the server waits for on its copy port
const copyFiles = ['--sim-exe', v['copy-exe'] ?? exe, '--sim-elf', elf, '--sim-iso', iso, '--sim-log', work];
const copyPort = hostAfter > 0 ? await freePort() : 0;
if (hostAfter > 0) writeFileSync(join(work, 'copy.secret'), 'a-test-secret-of-the-copy-host-0123\n', { mode: 0o600 });
const serverArgs = ['--port', String(tcp), '--ws-port', String(ws), '--world', ...(v.park ? ['--world-park-seats'] : ['--world-bots']),
  '--world-wait', '20', '--diag-dir', join(work, 'diag'),
  ...(v.clock ? ['--server-clock'] : []),
  ...(v.thin || v['stream-first'] || v['native-stream-first'] || v['member-stream-first'] ? ['--thin-stream'] : []),
  // the copy checks the right-stick bytes the game makes against wotm_orbitturn's (a thin player from the start turns by those)
  ...(v['thin-player'] && v['thin-start'] ? ['--sim-env', 'WOTM_ORBITLOG=1'] : []),
  ...(Number(v.delay) > 0 && !v.clock ? ['--delay', v.delay] : []),
  ...(hostAfter > 0 ? ['--copy-secret-file', join(work, 'copy.secret'), '--copy-listen', `127.0.0.1:${copyPort}`] : copyFiles),
  ...v['server-arg']];
const children = [
  spawn(join(REPO, 'native/net/build/wotm_server'), serverArgs, { stdio: ['ignore', log, log] }),
  spawn('python3', [join(REPO, 'tools/serve_web.py'), '--port', String(web), '--site', v.site, '--data', v.data], { stdio: ['ignore', log, log] }),
  // a native game's hidden window hangs at "opening the window" once the display sleeps: kept awake while this runs
  spawn('caffeinate', ['-d', '-i', '-s', '-w', String(process.pid)], { stdio: 'ignore' }),
];
const stop = () => children.forEach((c) => c.kill());
process.on('exit', stop);
const serverLog = () => readFileSync(serverLogPath, 'utf8');
const diagText = () => readdirSync(join(work, 'diag')).map((f) => readFileSync(join(work, 'diag', f), 'utf8')).join('\n');
const copyLog = () => { try { return readFileSync(join(work, 'copy-WRLD.log'), 'utf8'); } catch { return ''; } };
const reports = (text, name) => [...text.matchAll(new RegExp(`src=client lobby=WRLD player=${name} [^\\n]*`, 'g'))].map((m) => Number(/ frame=(\d+)/.exec(m[0])?.[1] ?? -1));
const frameOf = (name) => Math.max(-1, ...reports(serverLog(), name));

// a page's game log, read each second: a page whose match ends reloads and its log starts over, so the logs before it are kept in front
function keptLog(page) {
  let before = '', last = '';
  const read = () => page.evaluate(() => (window.wotmLog || []).join('\n')).catch(() => null);
  const keep = async () => {
    const now = await read();
    if (now !== null) {
      if (now.length < last.length) before += last + '\n';
      last = now;
    }
    return before + last;
  };
  const timer = setInterval(keep, 1000);
  page.on('close', () => clearInterval(timer));
  return keep;
}

// --own-texture: a solid w x h PNG of one color (RGBA 8 bits, no filter)
function solidPng(w, h, [r, g, b]) {
  const row = Buffer.alloc(1 + 4 * w);
  for (let x = 0; x < w; x++) row.set([r, g, b, 255], 1 + 4 * x);
  const chunk = (type, data) => {
    const body = Buffer.concat([Buffer.from(type), data]), len = Buffer.alloc(4), crc = Buffer.alloc(4);
    len.writeUInt32BE(data.length);
    crc.writeUInt32BE(crc32(body));
    return Buffer.concat([len, body, crc]);
  };
  const ihdr = Buffer.alloc(13);
  ihdr.writeUInt32BE(w, 0);
  ihdr.writeUInt32BE(h, 4);
  ihdr.set([8, 6, 0, 0, 0], 8);
  return Buffer.concat([Buffer.from([137, 80, 78, 71, 13, 10, 26, 10]), chunk('IHDR', ihdr),
    chunk('IDAT', deflateSync(Buffer.concat(Array.from({ length: h }, () => row)))), chunk('IEND', Buffer.alloc(0))]);
}
const ownMod = 'texture_proof';
const ownPng = v['own-texture'] ? solidPng(256, 256, [255, 0, 255]) : null;
// --own-texture, M1's page before it joins: the texture written into the site's OPFS mods/, in a folder the built-in mods leave alone
async function writeOwnTexture(page) {
  await page.goto(`http://127.0.0.1:${web}/`, { timeout: 120000 });
  await page.evaluate(async ({ path, b64 }) => {
    let dir = await (await navigator.storage.getDirectory()).getDirectoryHandle('mods', { create: true });
    const parts = path.split('/');
    for (const part of parts.slice(0, -1)) dir = await dir.getDirectoryHandle(part, { create: true });
    const w = await (await dir.getFileHandle(parts.at(-1), { create: true })).createWritable();
    await w.write(await (await fetch(`data:image/png;base64,${b64}`)).blob());
    await w.close();
  }, { path: `${ownMod}/${v['own-texture']}`, b64: ownPng.toString('base64') });
}
// pixels of a page's screenshot (saved as `file`) that are magenta under any light: red and blue alike, green well below both
async function magentaPixels(page, file) {
  const png = await page.screenshot({ path: join(work, file) });
  return page.evaluate(async (b64) => {
    const bitmap = await createImageBitmap(await (await fetch(`data:image/png;base64,${b64}`)).blob());
    const canvas = new OffscreenCanvas(bitmap.width, bitmap.height), g = canvas.getContext('2d');
    g.drawImage(bitmap, 0, 0);
    const d = g.getImageData(0, 0, canvas.width, canvas.height).data;
    let n = 0;
    for (let i = 0; i < d.length; i += 4) {
      const [r, gr, b] = [d[i], d[i + 1], d[i + 2]];
      if (r >= 60 && b >= 60 && 3 * gr < Math.min(r, b) && Math.abs(r - b) < 0.35 * Math.max(r, b)) n++;
    }
    return n;
  }, png.toString('base64'));
}
// the "[net] hash of frame" lines of a game's log, by frame
const frameHashes = (text) => new Map([...text.matchAll(/\[net\] hash of frame (\d+): ([0-9a-f]+)/g)].map((m) => [Number(m[1]), m[2]]));

async function joinWorld(browser, name, monster, env = {}, queryExtra = '', prepare = null) {
  const context = await browser.newContext({ viewport: { width: 640, height: 400 } });
  if (Object.keys(env).length) await context.addInitScript(envInit, env);
  const page = await context.newPage();
  const errors = [];
  page.on('pageerror', (e) => errors.push(e.stack || e.message));
  if (prepare) await prepare(page);
  await page.goto(`http://127.0.0.1:${web}/?world=1&server=ws://127.0.0.1:${ws}${queryExtra}`, { timeout: 120000 });
  await page.fill('#name', name);
  await page.locator('#joinWorld:not([hidden])').waitFor({ timeout: 30000 });
  await page.selectOption('#monster', monster);
  await page.click('#joinWorld');
  return { name, page, errors, gameLog: keptLog(page) };
}

// a thin spectator: a phone-sized page (touch, mobile) that watches the world's fight with ?thin=1, so it draws the copy's frames
// a thin player: a phone-sized page with ?thin=1 that joins the world's fight as a player (the server makes it one on the server clock)
// (Firefox has no mobile mode: there the page is phone-sized with touch only)
const phoneContext = (browser) => browser.newContext({ viewport: { width: 390, height: 844 }, hasTouch: true, deviceScaleFactor: 2,
  ...(browser.browserType().name() === 'firefox' ? {} : { isMobile: true }) });
async function joinThinPlayer(browser, name, monster, env = {}) {
  const context = await phoneContext(browser);
  await context.addInitScript(envInit, env);
  const page = await context.newPage();
  const errors = [];
  page.on('pageerror', (e) => errors.push(e.stack || e.message));
  await page.goto(`http://127.0.0.1:${web}/?world=1&thin=1&server=ws://127.0.0.1:${ws}`, { timeout: 120000 });
  await page.fill('#name', name);
  await page.locator('#joinWorld:not([hidden])').waitFor({ timeout: 30000 });
  await page.selectOption('#monster', monster);
  await page.click('#joinWorld');
  return { name, page, errors, gameLog: keptLog(page) };
}

// --thin-profile: the thin page's main thread, slowed by `throttle`, over `secs` seconds after 10 of warm-up; the numbers go to the
// output and to results.json (thinProfile)
async function profileThin(page, secs, throttle) {
  const cdp = await page.context().newCDPSession(page);
  await cdp.send('Emulation.setCPUThrottlingRate', { rate: throttle });
  await sleep(10000);
  const read = () => page.evaluate(() => ({ t: performance.now(), frames: window.wotmFrames?.frames ?? 0, workMs: window.wotmFrames?.workMs ?? 0,
    lines: (window.wotmLog || []).length }));
  await cdp.send('Profiler.enable');
  await cdp.send('Profiler.start');
  const a = await read();
  await sleep(secs * 1000);
  const b = await read();
  const top = selfTop((await cdp.send('Profiler.stop')).profile, 15);
  await cdp.send('Emulation.setCPUThrottlingRate', { rate: 1 });
  const win = (await page.evaluate(() => window.wotmLog || [])).slice(a.lines, b.lines);
  const s = (b.t - a.t) / 1000, frames = b.frames - a.frames;
  // the copy's frames drawn: "[thin] frame <n>: 300 frames drawn" lines, by their timestamps
  const pts = win.map((l) => l.match(/^([\d.]+)s \[thin\] frame (\d+): 300 frames drawn/)).filter(Boolean).map((m) => [Number(m[1]), Number(m[2])]);
  const drawn = pts.length >= 2 ? (pts.at(-1)[1] - pts[0][1]) / (pts.at(-1)[0] - pts[0][0]) : NaN;
  const gpu = win.map((l) => l.match(/\[native\] GPU per redraw: ([\d.]+) ms \(x (\d+)\)/)).filter((m) => m && Number(m[2]) > 0).map((m) => Number(m[1]));
  const r = {
    throttle, seconds: s, fps: frames / s, workPerFrame: (b.workMs - a.workMs) / Math.max(1, frames), drawnPerSec: drawn,
    gpuPerRedraw: gpu.length ? gpu.sort((x, y) => x - y)[Math.floor(gpu.length / 2)] : null,
    drawLine: win.filter((l) => l.includes('[native] draw per view')).at(-1) ?? '', top,
  };
  thinProfile = r;
  console.log(`thin page, ${throttle}x throttle, ${s.toFixed(0)} s: ${r.fps.toFixed(1)} fps presented, work ${r.workPerFrame.toFixed(2)} ms/frame, ` +
    `${Number.isFinite(drawn) ? drawn.toFixed(1) : '?'} copy frames drawn/s${r.gpuPerRedraw ? `, GPU ${r.gpuPerRedraw.toFixed(2)} ms/redraw` : ''}`);
  if (r.drawLine) console.log(`  ${r.drawLine.replace(/^[\d.]+s \[native\] /, '').slice(0, 400)}`);
  for (const t of top) console.log(`  ${(100 * t.share).toFixed(1).padStart(5)}% ${t.ms.toFixed(0).padStart(6)} ms  ${t.fn}`);
}

async function watchThin(browser, name) {
  const context = await phoneContext(browser);
  const thinEnv = Object.fromEntries(v['thin-env'].map((kv) => [kv.slice(0, kv.indexOf('=')), kv.slice(kv.indexOf('=') + 1)]));
  // WOTM_DUSTLOG: a line per rebuild of the smoke texture (its phase), for the check below; it reads each GPU texture back, so a
  // profiled page (--thin-profile) goes without it
  await context.addInitScript(envInit, { ...(thinProfiled ? {} : { WOTM_DUSTLOG: '1' }), PS2X_STATS: '1', ...thinEnv });
  await context.addInitScript(audioProbe);   // what the game writes to its audio output, heard or not (the browser is muted)
  const page = await context.newPage();
  const errors = [];
  page.on('pageerror', (e) => errors.push(e.stack || e.message));
  await page.goto(`http://127.0.0.1:${web}/?world=1&thin=1&server=ws://127.0.0.1:${ws}`, { timeout: 120000 });
  await page.fill('#name', name);
  await page.locator('#watchWorld:not([hidden]):not([disabled])').waitFor({ timeout: 60000 });
  await page.click('#watchWorld');
  return { name, page, errors, gameLog: keptLog(page) };
}

// the native member: tools/net_lobby.py joins the world and prints the game's environment, then the game runs hidden and silent
// `headless`: no window or drawing (WOTM_HEADLESS, as the copy runs), for the members past the first that only add a seat's state
async function nativeMember(name, monster, headless = false, { streamFirst = false, extraEnv = {} } = {}) {
  const lobby = spawn('python3', [join(REPO, 'tools/net_lobby.py'), '--server', `127.0.0.1:${tcp}`, '--code', 'WRLD', '--name', name,
    '--monster', monster, '--build', readFileSync(join(v.runtime, 'build_dev/ps2xRuntime/wotm.buildid'), 'utf8').trim(),
    ...(streamFirst ? ['--stream-first'] : [])], { stdio: ['ignore', 'pipe', 'pipe'] });
  let envText = '';
  lobby.stdout.on('data', (d) => { envText += d; });
  await new Promise((r) => lobby.on('exit', r));
  const env = { ...process.env, PS2X_CD_IMAGE: iso, PS2X_NO_VU1: '1', PS2X_NO_VIF1: '1', PS2X_NO_GS: '1', PS2X_SCENE: '1', PS2X_FMV: '1',
    WOTM_MUTE: '1', WOTM_BACKGROUND: '2', WOTM_SETTINGS: '0', ...(headless ? { WOTM_HEADLESS: '1' } : {}), ...extraEnv };
  for (const line of envText.split('\n')) if (line.includes('=')) env[line.slice(0, line.indexOf('='))] = line.slice(line.indexOf('=') + 1);
  const errLog = openSync(join(work, `${name}.err.log`), 'w');
  const game = spawn(exe, [elf], { cwd: join(v.runtime, 'discroot'), env, stdio: ['ignore', 'ignore', errLog] });
  children.push(game);
  return { name, native: true, errors: [], gameLog: async () => readFileSync(join(work, `${name}.err.log`), 'utf8') };
}

const players = [];
const browsers = [];
try {
  for (let i = 0; i < 50; i++) { try { if ((await fetch(`http://127.0.0.1:${web}/`)).ok) break; } catch { /* not up yet */ } await sleep(200); }
  const pw = await loadPlaywright();
  const browserFor = async (engine) => {   // a browser of its own for every page: pages that share one get throttled behind the newest
    const b = engine === 'firefox' ? await launchFirefox(pw, {}) : (await launchBrowsers(pw, { n: 1, browser: engine, unlockFrames: engine === 'chromium' }))[0];
    browsers.push(b);
    return b;
  };
  const picks = ['3', '1', '2', '4'];
  const engines = Array.from({ length: members }, (_, i) => (i >= members - firefoxMembers ? 'firefox' : v.browser));
  const memberBrowsers = await Promise.all(engines.map((e) => browserFor(e)));
  // a thin player from the fight's start, joining with the members. From its frame 300, 60 frames of mouse (12 pixels a frame right or
  // left, 3 up or down), then 60 of right stick at values across the game's curve, and again: never 90 frames still, so the orbit never
  // recenters by itself
  const thinAtStart = v['thin-player'] && v['thin-start'];
  const mouseTurns = Array.from({ length: 12 }, (_, k) => `${300 + 120 * k}:60:${k % 2 ? -12 : 12}:${k % 4 < 2 ? 3 : -3}`).join(';');
  const stickTurns = Array.from({ length: 12 }, (_, k) => `${360 + 120 * k}:60:${[255, 0, 200, 60, 240, 20][k % 6]}:${[60, 200, 128, 30, 226, 100][k % 6]}`).join(';');
  const thinEngine = v['thin-firefox'] ? 'firefox' : v.browser;
  const thinBrowser = thinAtStart ? await browserFor(thinEngine) : null;
  const memberExtraEnv = Object.fromEntries(v['member-env'].map((kv) => [kv.slice(0, kv.indexOf('=')), kv.slice(kv.indexOf('=') + 1)]));
  const [startThin, ...memberPages] = await Promise.all([
    thinAtStart ? joinThinPlayer(thinBrowser, 'P1', '9', { WOTM_ORBITMOUSE: mouseTurns, WOTM_RIGHTSTICK: stickTurns }) : null,
    ...memberBrowsers.map((b, i) => joinWorld(b, `M${i + 1}`, picks[i],
      { ...(i === 0 ? memberExtraEnv : {}), ...(desyncAt && i === members - 1 ? { WOTM_DESYNC_AT: desyncAt } : {}) },
      (i === 0 && v['member-stream-first'] ? '&WOTM_STREAMFIRST=1' : '&WOTM_STREAMFIRST=0') + (v.repair ? '&WOTM_REPAIR=1' : '&WOTM_REPAIR=0'),
      ownPng && i === 0 ? writeOwnTexture : null))]);
  players.push(...memberPages);
  // network players beside the real games: they hold the seats after the members' until the fight's end. They join before the native
  // member (net_lobby.py returns only once the fight formed) and send the fight's game configuration, which the first member's game
  // logs once it has its MATCH ("[net] connecting to ... config <hash>)")
  if (loadBots > 0) {
    const loadLog = openSync(join(work, 'load.log'), 'w'), configFile = join(work, 'config.txt');
    children.push(spawn(join(REPO, 'native/net/build/wotm_net_load'), [`127.0.0.1:${tcp}`, '--world', '--bots', String(loadBots), '--build',
      readFileSync(join(v.runtime, 'build_dev/ps2xRuntime/wotm.buildid'), 'utf8').trim(), '--wait', '300', '--seconds', '3600',
      '--config-file', configFile], { stdio: ['ignore', loadLog, loadLog] }));
    (async () => {
      for (let i = 0; i < 600; i++) {
        const hash = /\[net\] connecting to [^\n]* config ([0-9a-f]+:[0-9a-f]+)\)/.exec(await players[0].gameLog())?.[1];
        if (hash) return writeFileSync(configFile, `${hash}\n`);
        await sleep(1000);
      }
    })();
  }
  // native members join together: each one's net_lobby.py returns only once the fight formed
  const nativePicks = ['4', '5', '7', '8', '9', '10', '11', '1', '2', '3', '4', '5', '7', '8'];
  const nativeExtraEnv = Object.fromEntries(v['native-env'].map((kv) => [kv.slice(0, kv.indexOf('=')), kv.slice(kv.indexOf('=') + 1)]));
  players.push(...await Promise.all(Array.from({ length: natives }, (_, i) => nativeMember(`N${i + 1}`, nativePicks[i % nativePicks.length], i > 0,
    i === 0 ? { streamFirst: v['native-stream-first'], extraEnv: nativeExtraEnv } : {}))));
  const fight = Date.now() + 600000;
  const fightLine = new RegExp(`lobby WRLD: match with ${seats} player\\(s\\)`);
  while (Date.now() < fight && !fightLine.test(serverLog())) await sleep(1000);
  const copyLine = /the server's copy of the fight starts \(pid \d+\)/;   // logged just after the match line: waited for too
  const copyBy = Date.now() + 30000;
  while (hostAfter === 0 && Date.now() < copyBy && fightLine.test(serverLog()) && !copyLine.test(serverLog())) await sleep(500);
  let text = serverLog();
  check('the world fight started', fightLine.test(text), new RegExp(`match with ${seats} player\\(s\\) \\([^)]*\\)`).exec(text)?.[0] ?? '');
  if (hostAfter === 0)
    check('the server started its copy of the fight', copyLine.test(text));
  else
    check('the fight started with no copy (no host yet)', /copy of the fight did not start \(no-host\)/.test(text));
  const started = Date.now();
  while (Date.now() < started + 600000 && players.filter((p) => !p.native).some((p) => frameOf(p.name) < 1)) await sleep(1000);
  if (hostAfter === 0)
    check('the copy reached the fight from its first frame', /\(server\) reached the match \(watching\)/.test(serverLog()) &&
      /event=watch_attached player=\(server\) from=0/.test(diagText()));
  if (v.park) {
    const logs = await Promise.all(players.map((p) => p.gameLog()));
    check('every member\'s game parked the free seats from the first frame', logs.every((l) => /\[world\] seat \d+ parked from frame 0 /.test(l)),
      /\[world\] seat \d+ parked from frame 0[^\n]*/.exec(logs[0])?.[0] ?? 'no parked seat line');
  }
  if (hostAfter > 0) {   // the copy VM wakes on a press and connects later: its copy starts from a member's state and referees
    await sleep(Math.max(0, started + hostAfter * 1000 - Date.now()));
    const hostAt = Date.now();
    children.push(spawn(join(REPO, 'native/net/build/wotm_server'), ['--copy-host', `127.0.0.1:${copyPort}`, '--copy-secret-file',
      join(work, 'copy.secret'), ...copyFiles], { stdio: ['ignore', log, log] }));
    const refereesBy = Date.now() + 120000;
    while (Date.now() < refereesBy && !/it referees from frame/.test(serverLog())) await sleep(500);
    text = serverLog();
    check('the late host started the copy in the fight in progress', /copy of the fight starts on the copy host in the fight in progress/.test(text));
    check('a member sent the copy the fight\'s state', /(M\d|N\d+)(,\w+)* sends? the fight's state at frame/.test(text),
      /[^\n]*sends? the fight's state[^\n]*/.exec(text)?.[0] ?? '');
    check('the late copy referees', /it referees from frame/.test(text), `${((Date.now() - hostAt) / 1000).toFixed(1)} s after the host started`);
  }
  check('the copy runs headless', /^\[boot\].*no window \(WOTM_HEADLESS\)/m.test(copyLog()));

  let thin = null;
  if (v.thin) {
    thin = await watchThin(await browserFor(thinEngine), 'T1');
    const until = Date.now() + 240000;
    while (Date.now() < until && !/\[thin\] frame \d+: 300 frames drawn/.test(await thin.gameLog())) await sleep(2000);
    check('the thin spectator got its MATCH thin=1 and stopped its game at the fight\'s first frame',
      /\[thin\] the fight's level is loaded/.test(await thin.gameLog()));
    check('it draws the copy\'s frames', /\[thin\] frame \d+: 300 frames drawn/.test(await thin.gameLog()),
      /\[thin\] frame [^\n]*/.exec(await thin.gameLog())?.[0] ?? '');
    check('the copy records and sends its frames', /\[thin\] stream: 300 frames recorded/.test(copyLog()),
      /\[thin\] stream:[^\n]*/.exec(copyLog())?.[0] ?? '');
    if (Number(v['thin-profile']) > 0) await profileThin(thin.page, Number(v['thin-profile']), Number(v['thin-throttle']));
    // the smoke texture follows the copy's frames, not this page's stopped game: it is rebuilt at more than one phase
    const phases = new Set([...(await thin.gameLog()).matchAll(/\[dust\] phase ([-\d.]+)/g)].map((m) => m[1]));
    if (thinProfiled) console.log('skipped (--thin-profile: no WOTM_DUSTLOG) its smoke texture follows the copy');
    else check('its smoke texture follows the copy', phases.size >= 2, `${phases.size} phase(s) of the smoke texture drawn`);
    // the copy's sounds: the engine plays them (its log line) and the audio output carries them (3 windows of 5 s, muted)
    const heard = [];
    for (let w = 0; w < 3; w++) heard.push(await listen(thin.page, 5000));
    const playing = [...(await thin.gameLog()).matchAll(/(\d+) of the copy's sounds playing/g)].map((m) => Number(m[1]));
    check('it plays the copy\'s sounds', heard.filter((m) => m.rms > 0.02).length >= 2 && playing.some((n) => n > 0),
      `rms/peak per 5 s ${heard.map((m) => `${m.rms.toFixed(4)}/${m.peak.toFixed(3)}`).join(' ')}; sounds playing per 300 frames ${playing.join(',')}`);
    // following another seat (key 2) it still draws the copy's view and that view's enemy bars: a screenshot before and after
    await thin.page.screenshot({ path: join(work, 'thin_seat1.png') }).catch(() => {});
    await thin.page.focus('#canvas').catch(() => {});
    await thin.page.keyboard.down('Digit2');   // held for a few frames: the game reads it once a frame
    await sleep(200);
    await thin.page.keyboard.up('Digit2');
    await sleep(3000);
    await thin.page.screenshot({ path: join(work, 'thin_seat2.png') }).catch(() => {});
    // following seat 2, the copy draws seat 2's view for it (its game view 1) as well as its own
    const seatsUntil = Date.now() + 20000;
    while (Date.now() < seatsUntil && !/\[thin\] other seats: \d+ frames drawn/.test(copyLog())) await sleep(1000);
    check('the copy draws the seat it follows', /\[thin\] other seats: \d+ frames drawn/.test(copyLog()),
      /\[thin\] other seats:[^\n]*/.exec(copyLog())?.[0] ?? 'no other seat drawn');
    const seat2Until = Date.now() + 25000;
    const drawsSeat2 = async () => /seat 2's view/.test(await thin.gameLog());
    while (Date.now() < seat2Until && !(await drawsSeat2())) await sleep(1000);
    check('it draws seat 2\'s frames', await drawsSeat2(), [...(await thin.gameLog()).matchAll(/\[thin\] frame [^\n]*/g)].pop()?.[0] ?? 'none');
    // seat 5 has no game view: the copy draws its chase camera's
    await thin.page.keyboard.down('Digit5');
    await sleep(200);
    await thin.page.keyboard.up('Digit5');
    const chased = () => [...copyLog().matchAll(/(\d+) chase views collected/g)].some((m) => Number(m[1]) > 0);
    const chaseUntil = Date.now() + 25000;
    while (Date.now() < chaseUntil && !chased()) await sleep(1000);
    await thin.page.screenshot({ path: join(work, 'thin_seat5.png') }).catch(() => {});
    check('the copy draws a followed chase seat', chased(), [...copyLog().matchAll(/\[thin\] other seats:[^\n]*/g)].pop()?.[0] ?? 'none');
    // and the page draws seat 5's frames, not seat 1's fallback (its next 300-frame line names the seat of the newest frame)
    const seatUntil = Date.now() + 25000;
    const drawsSeat5 = async () => /seat 5's view/.test(await thin.gameLog());
    while (Date.now() < seatUntil && !(await drawsSeat5())) await sleep(1000);
    check('it draws seat 5\'s frames', await drawsSeat5(), [...(await thin.gameLog()).matchAll(/\[thin\] frame [^\n]*/g)].pop()?.[0] ?? 'none');
    // past 8 seats: Shift + 5 follows seat 13, a chase camera the copy draws from the mask's bytes past the first (wire level 11)
    if (seats > 8) {
      await thin.page.keyboard.down('Shift');
      await thin.page.keyboard.down('Digit5');
      await sleep(200);
      await thin.page.keyboard.up('Digit5');
      await thin.page.keyboard.up('Shift');
      const seat13Until = Date.now() + 30000;
      const drawsSeat13 = async () => /seat 13's view/.test(await thin.gameLog());
      while (Date.now() < seat13Until && !(await drawsSeat13())) await sleep(1000);
      await thin.page.screenshot({ path: join(work, 'thin_seat13.png') }).catch(() => {});
      check('it draws seat 13\'s frames', await drawsSeat13(), [...(await thin.gameLog()).matchAll(/\[thin\] frame [^\n]*/g)].pop()?.[0] ?? 'none');
    }
    // the copy mixes its sounds again for each seat's listener (the game's single-player mix)
    const placedUntil = Date.now() + 15000;
    const placedLine = () => [...copyLog().matchAll(/\[thin\] sounds placed for their seat: (\d+)[^\n]*/g)].pop();
    while (Date.now() < placedUntil && !placedLine()) await sleep(1000);
    check('the copy places its sounds for each seat', Number(placedLine()?.[1] ?? 0) > 0, placedLine()?.[0] ?? 'no sound placed');
    if (v['server-arg'].some((a) => a.startsWith('WOTM_THIN_AOI='))) {
      const aoi = [...copyLog().matchAll(/\[thin\] area of interest [^\n]*/g)].pop()?.[0];
      check('the copy cuts each seat\'s frame to its area of interest', !!aoi, aoi ?? 'no area of interest line');
    }
  }

  // a thin player joins the fight in progress: a bot's seat with no state, its own seat's frames, its samples as proposals
  let thinPlayer = null;
  if (v['thin-player']) {
    let seated = null;
    if (startThin) {
      thinPlayer = startThin;
      const names = /lobby WRLD: match with \d+ player\(s\) \(([^)]*)\)/.exec(serverLog())?.[1]?.split(',') ?? [];
      seated = names.includes('P1') ? [null, String(names.indexOf('P1') + 1)] : null;
      check('the thin player holds a seat from the start', !!seated && Number(seated[1]) <= 4, names.join(',') || 'no fight line');
    } else {
      thinPlayer = await joinThinPlayer(await browserFor(thinEngine), 'P1', '9');
      const until = Date.now() + 120000;
      while (Date.now() < until && !/P1 takes seat \d+ over/.test(serverLog())) await sleep(2000);
      seated = /P1 takes seat (\d+) over[^\n]*/.exec(serverLog());
      check('the thin player takes a seat', !!seated, seated?.[0] ?? 'not seated');
    }
    check('with no state asked for it', !/sends the fight's state at frame \d+ for/.test(serverLog()), 'a state was asked');
    await thinPlayer.page.focus('#canvas').catch(() => {});
    for (const key of ['KeyJ', 'KeyK', 'Space', 'KeyJ']) {   // a few presses, held for some frames
      await thinPlayer.page.keyboard.down(key);
      await sleep(300);
      await thinPlayer.page.keyboard.up(key);
      await sleep(300);
    }
    const ownSeat = seated ? Number(seated[1]) : -1;
    const drawsOwn = async () => new RegExp(`seat ${ownSeat}'s view`).test(await thinPlayer.gameLog());
    const drawUntil = Date.now() + 30000;
    while (Date.now() < drawUntil && !(await drawsOwn())) await sleep(1000);
    check('it draws its own seat\'s frames', await drawsOwn(), [...(await thinPlayer.gameLog()).matchAll(/\[thin\] frame [^\n]*/g)].pop()?.[0] ?? 'none');
    const lagged = () => [...diagText().matchAll(/player=P1 [^\n]*clock_lag=(-?\d+)/g)].map((m) => Number(m[1]));
    const lagUntil = Date.now() + 30000;
    while (Date.now() < lagUntil && !lagged().length) await sleep(1000);
    // its proposals land on the frames its delay gives them: a few frames ahead of the sealed ones at most (a lead far past its delay is
    // input landing that much later)
    check('the server gets its samples on its clock, within its delay', lagged().length > 0 && lagged().every((l) => l >= -4) &&
      !/player=P1 [^\n]*reason=behind_clock/.test(diagText()), `clock_lag ${lagged().join(',')}`);
    if (startThin) {
      // its mouse and stick turn its camera at once (wotm_orbitahead.hpp): the frames it turned ahead of the copy's; its turn math against
      // the copy's own turn between two frames (exact); where it lands against the copy's angle once the copy ran its samples (a sample that
      // reaches the server late lands a frame later, merged: it lacks that one for a frame)
      const camLines = async () => [...(await thinPlayer.gameLog()).matchAll(/\[thin\] local camera: (\d+) of those frames turned \(up to ([\d.]+) degrees ahead[^)]*\), (\d+) checked against the copy's: ([\d.]+) degrees off on average, ([\d.]+) at most; its turn math, (\d+) checked between the copy's frames: ([\d.]+) degrees of angle and ([\d.]+) of elevation off at most/g)]
        .map((m) => ({ turned: Number(m[1]), ahead: Number(m[2]), checked: Number(m[3]), avg: Number(m[4]), max: Number(m[5]),
          math: Number(m[6]), mathAz: Number(m[7]), mathElev: Number(m[8]) }));
      const camUntil = Date.now() + 90000;
      while (Date.now() < camUntil && (await camLines()).filter((c) => c.math > 0).length < 4) await sleep(2000);
      const cams = await camLines();
      const summary = cams.map((c) => `${c.turned} turned, ${c.ahead} deg ahead, ${c.checked} landed ${c.avg}/${c.max} deg off, ` +
        `${c.math} math ${c.mathAz}/${c.mathElev} deg off`).join('; ');
      check('its local camera turns ahead of the copy\'s', cams.some((c) => c.turned > 0 && c.ahead > 1), summary || 'no local camera line');
      const mathAll = cams.reduce((n, c) => n + c.math, 0);
      check('its turn math gives the copy\'s turn between two frames (stick and mouse, angle and elevation)',
        mathAll > 0 && cams.every((c) => c.mathAz < 0.01 && c.mathElev < 0.01), `${mathAll} checks; ${summary}`);
      const checkedAll = cams.reduce((n, c) => n + c.checked, 0), offAll = cams.reduce((n, c) => n + c.checked * c.avg, 0);
      check('and it lands where the copy\'s camera does', checkedAll > 0 && offAll / checkedAll < 0.5,
        `${checkedAll ? (offAll / checkedAll).toFixed(2) : '-'} degrees off on average over ${checkedAll} checks; ${summary || 'nothing checked'}`);
      // the copy: the right-stick bytes the game made from each input against the ones the thin player's math makes
      const stickLines = [...copyLog().matchAll(/\[orbit\] right stick: (\d+) frames' GamePad bytes checked against wotm_orbitturn's, (\d+) differ/g)];
      const lastStick = stickLines.pop();
      check('the game\'s right-stick bytes are wotm_orbitturn\'s', !!lastStick && Number(lastStick[1]) > 0 && Number(lastStick[2]) === 0,
        lastStick?.[0] ?? 'no line');
      if (thin) {   // the thin spectator follows the thin player's seat: the copy's view of it beside the player's own, at the same moment
        await thin.page.focus('#canvas').catch(() => {});
        await thin.page.keyboard.down(`Digit${seated[1]}`);
        await sleep(200);
        await thin.page.keyboard.up(`Digit${seated[1]}`);
        await sleep(4000);
        await Promise.all([thin.page.screenshot({ path: join(work, 'thin_follows_player.png') }).catch(() => {}),
          thinPlayer.page.screenshot({ path: join(work, 'thin_player_turned.png') }).catch(() => {})]);
      }
      // its own mouse turns its camera: the page holds the cursor captured while its seat's orbit turns (the game is stopped, so the thin
      // player asks for it, as the orbit does in a game that runs; the page's own game had it before the fight, and lets it go once
      // nobody asks): its last [mouse] line says captured
      await thinPlayer.page.mouse.click(195, 420).catch(() => {});
      const lastMouse = async () => [...(await thinPlayer.gameLog()).matchAll(/\[mouse\][^\n]*/g)].pop()?.[0] ?? 'no [mouse] line';
      const captured = async () => /^\[mouse\] cursor captured \(camera\)/.test(await lastMouse());
      const captureUntil = Date.now() + 10000;
      while (Date.now() < captureUntil && !(await captured())) await sleep(500);
      await sleep(2000);   // and keeps it
      check('it captures the mouse for its camera', await captured(), await lastMouse());
      // and keeps it while walking forward with no camera input (past 90 frames the copy's orbit turns back behind the monster by
      // itself: the camera is still the mouse's to turn)
      const releases = async () => [...(await thinPlayer.gameLog()).matchAll(/\[mouse\] cursor released/g)].length;
      const releasedBefore = await releases();
      await thinPlayer.page.keyboard.down('ArrowUp');
      await sleep(8000);
      const walking = await lastMouse(), releasedWalking = (await releases()) - releasedBefore;
      await thinPlayer.page.keyboard.up('ArrowUp');
      check('it keeps the mouse while walking forward', releasedWalking === 0 && /^\[mouse\] cursor captured \(camera\)/.test(walking),
        `${releasedWalking} release(s) while walking; ${walking}`);
      // a press shows at once (its echo ring), before the server's frame with it comes back
      await thinPlayer.page.focus('#canvas').catch(() => {});
      await thinPlayer.page.keyboard.down('Space');
      await sleep(60);
      await thinPlayer.page.screenshot({ path: join(work, 'thin_player_echo.png') }).catch(() => {});
      await thinPlayer.page.keyboard.up('Space');
      const echoUntil = Date.now() + 25000;
      const echoed = async () => /\[thin\] presses shown at once: [1-9]/.test(await thinPlayer.gameLog());
      while (Date.now() < echoUntil && !(await echoed())) await sleep(1000);
      check('its presses show at once', await echoed(), [...(await thinPlayer.gameLog()).matchAll(/\[thin\] presses shown at once[^\n]*/g)].pop()?.[0] ?? 'none');
    }
    await thinPlayer.page.screenshot({ path: join(work, 'thin_player.png') }).catch(() => {});
  }

  // --own-texture: M1 draws its own texture and the last member does not, before and after a round's end; the fight frame of the round's
  // end, for the hash comparison at the end
  let ownRoundFrame = null;
  if (ownPng) {
    const [first, last] = [memberPages[0], memberPages.at(-1)];
    const shots = async (when) => [await magentaPixels(first.page, `own_texture_${first.name}_${when}.png`),
      await magentaPixels(last.page, `own_texture_${last.name}_${when}.png`)];
    const drawn = ([a, b]) => a >= 500 && a >= 20 * Math.max(1, b);
    await sleep(10000);
    const roundEnded = async () => /\[match\] round \d+ ended/.test(await first.gameLog());
    const before = await roundEnded() ? null : await shots('before');
    const roundBy = Date.now() + Number(v['own-round']) * 1000;
    while (Date.now() < roundBy && !(await roundEnded())) await sleep(2000);
    check('a round ended on M1', await roundEnded(), /\[match\] round \d+ ended[^\n]*/.exec(await first.gameLog())?.[0] ?? 'none');
    ownRoundFrame = frameOf(first.name);
    await sleep(20000);
    const after = await shots('after');
    check(`M1 draws its own texture before and after the round's end, ${last.name} does not`, before !== null && drawn(before) && drawn(after),
      `magenta pixels (M1, ${last.name}): before ${before ? before.join(', ') : '(round already over)'}, after ${after.join(', ')}`);
    const [firstNow, lastNow] = [await first.gameLog(), await last.gameLog()];
    const decoded = new RegExp(`\\[mods\\] [^\\n]*<- ${ownMod}/${v['own-texture'].replace(/[.*+?^${}()|[\]\\]/g, '\\$&')} [^\\n]*`, 'i');
    check('M1\'s game decoded its texture, the other member\'s none', decoded.test(firstNow) && !decoded.test(lastNow),
      decoded.exec(firstNow)?.[0] ?? 'no decode line');
    const stored = /\[mods\] \d+ built-in texture\(s\) stored for the next start/;
    check('both pages stored the built-in textures after the first frame', stored.test(firstNow) && stored.test(lastNow),
      stored.exec(lastNow)?.[0] ?? stored.exec(firstNow)?.[0] ?? 'none');
  }

  let joiner = null;
  let streamFirstTiming = null;
  if (joinAfter > 0) {
    await sleep(joinAfter * 1000);
    const joinAt = Date.now();
    const joinEngine = v['join-firefox'] ? 'firefox' : v.browser;
    joiner = await joinWorld(await browserFor(joinEngine), 'J1', '5', {}, v['stream-first'] ? '&WOTM_STREAMFIRST=1' : '&WOTM_STREAMFIRST=0');
    const until = Date.now() + 240000;
    let firstFrameMs = null;
    const waitRe = v['stream-first'] ? /J1 in seat \d+ runs the game from frame \d+/ : /J1 takes seat \d+ over/;
    while (Date.now() < until && !waitRe.test(serverLog())) {
      if (v['stream-first'] && firstFrameMs === null && /\[thin\] stream-first: first frame \d+ drawn/.test(await joiner.gameLog()))
        firstFrameMs = Date.now() - joinAt;
      await sleep(500);
    }
    const promotedMs = Date.now() - joinAt;
    text = serverLog();
    const joinerLog = await joiner.gameLog();
    if (v['stream-first'] && firstFrameMs === null && /\[thin\] stream-first: first frame \d+ drawn/.test(joinerLog))
      firstFrameMs = promotedMs;
    const sends = [...text.matchAll(/[^\n]*sends? the fight's state at frame[^\n]*/g)].map((m) => m[0]);   // (a late copy's own came from members)
    check('the joiner\'s state was asked of the copy alone', /\(server\) sends the fight's state at frame \d+ for/.test(sends.at(-1) ?? '') &&
      (hostAfter > 0 || !sends.some((l) => /(M\d|N\d+)[^\n]* sends? the fight's state/.test(l))), sends.at(-1) ?? '');
    check('the copy\'s state went to the joiner on its own', /state at frame \d+ arrived \([^)]*1 of 1 donor\(s\) alike\)/.test(text),
      /state at frame[^\n]*arrived[^\n]*/.exec(text)?.[0] ?? '');
    check('the joiner took its seat', /J1 takes seat \d+ over/.test(text), /J1 takes seat[^\n]*/.exec(text)?.[0] ?? '');
    if (v['stream-first']) {
      const firstLine = /\[thin\] stream-first: first frame \d+ drawn[^\n]*/.exec(joinerLog)?.[0] ?? '';
      const switchLine = /\[thin\] stream-first: switching to the game[^\n]*/.exec(joinerLog)?.[0] ?? '';
      const promLine = /\[dropin\] stream-first: promoted at frame \d+[^\n]*/.exec(joinerLog)?.[0] ?? '';
      const srvProm = /J1 in seat \d+ runs the game from frame \d+[^\n]*/.exec(text)?.[0] ?? '';
      check('stream-first joiner drew the copy\'s stream before promotion', !!firstLine, firstLine || 'no first frame line');
      check('stream-first joiner promoted to the game', !!promLine && !!srvProm && /event=promoted player=J1 /.test(diagText()),
        `${promLine || 'no client promote'} | ${srvProm || 'no server promote'}`);
      streamFirstTiming = { firstFrameMs, promotedMs, firstLine, switchLine, promLine, srvProm };
    }
    const memberLogs = await Promise.all(players.map((p) => p.gameLog()));
    if (hostAfter === 0)   // (with a late host the members sent the copy its state)
      check('no member uploaded a state', memberLogs.every((l) => !/\[dropin\] sent the state/.test(l)));
    if (v.park) {
      const seat = /J1 takes seat (\d+) over/.exec(text)?.[1];
      const unparked = new RegExp(`\\[world\\] seat ${seat} unparked \\(a player takes it\\) from frame \\d+ \\(special weapon [1-9]`);
      check('nobody\'s join restarted the fight', !/restarting the fight/.test(text));
      // each game unparks the seat when it runs the takeover frame (a member with rollback in its redo), a little after the server seats it
      let logs = memberLogs;
      for (const until = Date.now() + 20000; Date.now() < until && !(seat && logs.every((l) => unparked.test(l)) && unparked.test(copyLog()));) {
        await sleep(1000);
        logs = await Promise.all(players.map((p) => p.gameLog()));
      }
      check('the joiner\'s seat unparked on every member\'s game and the copy, with its special weapon',
        !!seat && logs.every((l) => unparked.test(l)) && unparked.test(copyLog()), unparked.exec(logs[0])?.[0] ?? `seat ${seat}: no unpark line`);
    }
    players.push(joiner);
  }

  // the fight plays on: every member's hashes are judged against the copy's
  const aim = Math.max(...players.filter((p) => !p.native).map((p) => frameOf(p.name))) + runS * 20;
  const playUntil = Date.now() + (runS + 120) * 1000;
  while (Date.now() < playUntil && players.filter((p) => !p.native && !(desyncAt && p.name === `M${members}`)).some((p) => frameOf(p.name) < aim)) await sleep(2000);
  text = serverLog();
  const diag = diagText();
  check('the copy stayed in the fight', !/copy of the fight is out/.test(text) && !/event=sim_desync/.test(diag),
    text.split('\n').filter((l) => /copy of the fight is out/.test(l)).join(' | '));
  if (desyncAt) {
    if (v.repair) {
      const mLog = await memberPages[members - 1].gameLog();
      const restored = /\[dropin\] repair: restored the copy's state of frame \d+[^\n]*/.exec(mLog)?.[0] ?? '';
      const caught = /\[dropin\] repair: caught up at frame \d+[^\n]*reported repaired\(\d+\)/.exec(mLog)?.[0] ?? '';
      const hasSecond = desyncAt.includes(',');
      check(`M${members} (made to desync at ${desyncAt}) was repaired by the copy and matched the fight again`,
        new RegExp(`DESYNC frame \\d+: M${members}'s state differs from the copy's: repaired with the copy's state`).test(text) &&
        new RegExp(`event=repair player=M${members} `).test(diag) &&
        new RegExp(`M${members}'s game loaded the copy's state of frame \\d+`).test(text) &&
        new RegExp(`M${members}'s state matches the fight's: a member like the others`).test(text) &&
        !!restored && !!caught,
        `${restored || 'no restore'} | ${caught || 'no catchup'}`);
      if (hasSecond) {
        check(`M${members}'s second desync within 60 s took it out`,
          new RegExp(`DESYNC frame \\d+: M${members}'s state differs from the others': taken out`).test(text),
          text.split('\n').filter((l) => /DESYNC/.test(l)).slice(0, 3).join(' | '));
      } else {
        check(`M${members} was not taken out and played on after repair`,
          !new RegExp(`DESYNC frame \\d+: M${members}'s state differs from the others': taken out`).test(text) &&
          !/\[net\] stopped/.test(mLog),
          text.split('\n').filter((l) => /DESYNC/.test(l)).slice(0, 2).join(' | '));
      }
    } else {
      check(`M${members} (made to desync at frame ${desyncAt}) was taken out and the rest played on`,
        new RegExp(`DESYNC frame \\d+: M${members}'s state differs from the others': taken out`).test(text) &&
        text.split('\n').filter((l) => /DESYNC/.test(l)).every((l) => new RegExp(`M${members}'s state differs`).test(l)),
        text.split('\n').filter((l) => /DESYNC/.test(l)).slice(0, 2).join(' | '));
    }
  } else
    check('the server saw no desync', !/DESYNC/.test(text), text.split('\n').filter((l) => /DESYNC/.test(l)).slice(0, 2).join(' | '));
  if (ownPng) {   // each game logs every 16th hash it sends: the frames two logs share must hash alike, some of them past the round's end
    const games = [[memberPages[0].name, frameHashes(await memberPages[0].gameLog())],
      [memberPages.at(-1).name, frameHashes(await memberPages.at(-1).gameLog())], ['the copy', frameHashes(copyLog())]];
    for (let a = 0; a < games.length; a++) {
      for (let b = a + 1; b < games.length; b++) {
        const shared = [...games[a][1].keys()].filter((f) => games[b][1].has(f));
        const differ = shared.filter((f) => games[a][1].get(f) !== games[b][1].get(f));
        const past = shared.filter((f) => ownRoundFrame !== null && f > ownRoundFrame);
        check(`${games[a][0]} and ${games[b][0]} hash alike on every frame both logged, past the round's end too`,
          shared.length > 0 && differ.length === 0 && past.length > 0,
          `${shared.length} shared frame(s), ${past.length} past frame ${ownRoundFrame}, last ${shared.at(-1)}` +
          (differ.length ? `; differ at ${differ.slice(0, 3).join(', ')}` : ''));
      }
    }
  }
  if (v['stream-first'] && joiner) {
    const jLog = await joiner.gameLog();
    const swLine = /\[thin\] stream-first: switching to the game[^\n]*/.exec(jLog)?.[0] ?? '';
    const sStart = /\[thin\] stream-first: presentation (?:speed-up starting|waiting for game|already at live)[^\n]*/.exec(jLog)?.[0] ?? '';
    const sDone = /\[thin\] stream-first: presentation speed-up done[^\n]*/.exec(jLog)?.[0] ?? '';
    const direct = /\[thin\] stream-first: presentation already at live/.test(jLog);
    check('stream-first presentation speed-up finished cleanly', !!sStart && (direct || !!sDone),
      `${sStart || 'no start'} | ${sDone || (direct ? 'direct' : 'no done')}`);
    check('stream-first had zero null particle shadow frames',
      /null_fx=0\)/.test(swLine) && (direct || /null_fx=0\)/.test(sDone)),
      `${swLine || 'no switch'} | ${sDone || (direct ? 'direct' : 'no done')}`);
    if (streamFirstTiming) Object.assign(streamFirstTiming, { speedupStart: sStart, speedupDone: sDone });
  }
  if (v['expect-demote'] || v['expect-demote-stay'] || v['expect-demote-slow']) {
    const n1 = players.find((p) => p.name === 'N1');
    const n1Log = n1 ? await n1.gameLog() : '';
    const demEvents = [...diag.matchAll(/event=demoted player=N1[^\n]*/g)].map((m) => m[0]);
    const promEvents = [...diag.matchAll(/event=promoted player=N1[^\n]*/g)].map((m) => m[0]);
    const droppedBehind = /event=dropped player=N1[^\n]*reason=behind_clock/.test(diag);
    check('N1 was demoted instead of taken out', demEvents.length >= 1 && !droppedBehind && !/\[net\] stopped/.test(n1Log),
      `${demEvents.length} demote(s): ${demEvents.join(' | ')}`);
    if (v['expect-demote']) {
      check('N1 promoted back after recovering with no flapping',
        demEvents.length === 1 && promEvents.length === 1 && /\[dropin\] demotion: promoted back at frame \d+/.test(n1Log) &&
        /\[thin\] stream-first: switching to the game[^\n]*null_fx=0\)/.test(n1Log),
        `${demEvents.length} demote, ${promEvents.length} promote | ${/\[dropin\] demotion: promoted back[^\n]*/.exec(n1Log)?.[0] ?? 'none'}`);
    }
    if (v['expect-demote-stay']) {
      check('N1 was demoted twice within 30 s and stayed on stream without flapping',
        demEvents.length === 2 && /again=1/.test(demEvents[1]) && promEvents.length === 1 &&
        /\[dropin\] demotion: server demoted seat at frame \d+ for good/.test(n1Log) &&
        /\[dropin\] stream-first: demoted again within 30 s; staying on the stream/.test(n1Log),
        `${demEvents.join(' | ')} | ${promEvents.length} promote`);
    }
    if (v['expect-demote-slow']) {
      const pauseLine = /\[dropin\] demotion: device slower than real time[^\n]*/.exec(n1Log)?.[0] ?? '';
      const streamWin = /\[thin\] frame \d+: 300 frames drawn in ([\d.]+) s \(([\d.]+) a second\)[^\n]*/.exec(n1Log);
      const waitDone = /\[thin\] stream-first: paused stream window finished \(\d+ frame\(s\) drawn in [\d.]+ s, ([\d.]+) frames\/s, null_fx=0\)/.exec(n1Log);
      const rate = streamWin ? Number(streamWin[2]) : (waitDone ? Number(waitDone[1]) : 0);
      check('persistently slow N1 paused hidden game fast and drew full-rate stream (>= 20 fps)',
        !!pauseLine && rate >= 20.0 && promEvents.length === 0,
        `${pauseLine || 'no pause'} | rate=${rate.toFixed(1)} fps | ${streamWin?.[0] ?? waitDone?.[0] ?? 'no stream rate'}`);
    }
  }
  if (v['expect-member-demote']) {
    const m1 = players.find((p) => p.name === 'M1');
    const m1Log = m1 ? await m1.gameLog() : '';
    const demEvents = [...diag.matchAll(/event=demoted player=M1[^\n]*/g)].map((m) => m[0]);
    const promEvents = [...diag.matchAll(/event=promoted player=M1[^\n]*/g)].map((m) => m[0]);
    const droppedBehind = /event=dropped player=M1[^\n]*reason=behind_clock/.test(diag);
    check('browser M1 was demoted instead of taken out', demEvents.length >= 1 && !droppedBehind && !/\[net\] stopped/.test(m1Log),
      `${demEvents.length} demote(s): ${demEvents.join(' | ')}`);
    check('browser M1 promoted back after recovering with zero null_fx and no flapping',
      demEvents.length === 1 && promEvents.length === 1 && /\[dropin\] demotion: promoted back at frame \d+/.test(m1Log) &&
      /\[thin\] stream-first: switching to the game[^\n]*null_fx=0\)/.test(m1Log),
      `${demEvents.length} demote, ${promEvents.length} promote | ${/\[dropin\] demotion: promoted back[^\n]*/.exec(m1Log)?.[0] ?? 'none'}`);
  }
  if (hostAfter === 0)
    check('the copy reported kills and deaths', /event=score frame=\d+ kills=/.test(diag), /event=score[^\n]*/.exec(diag)?.[0] ?? '');
  else   // a copy seeded from a member's state reports none (Slot::memberState)
    check('the late copy\'s kills and deaths were not heard', !/event=score/.test(diag));
  const headless = [...copyLog().matchAll(/\[headless\] fight frame (\d+): ([\d.]+) frames\/s, ([\d.]+) ms of process CPU per frame/g)]
    .map((m) => ({ frame: Number(m[1]), fps: Number(m[2]), cpuMs: Number(m[3]) }));
  check('the copy kept pace and reported its cost', headless.length > 0, JSON.stringify(headless.slice(-3)));

  const thinStats = [];
  if (thin) {
    const log = await thin.gameLog();
    for (const m of log.matchAll(/\[thin\] frame (\d+): 300 frames drawn in ([\d.]+) s \(([\d.]+) a second\), (\d+) kbit\/s on the wire \((\d+) opened\), play ([\d.]+) ms, (\d+) refused, (\d+) that did not open/g))
      thinStats.push({ frame: Number(m[1]), fps: Number(m[3]), kbits: Number(m[4]), openedKbits: Number(m[5]), playMs: Number(m[6]), refused: Number(m[7]), unopened: Number(m[8]) });
    await thin.page.screenshot({ path: join(work, 'thin.png') }).catch(() => {});
    // it watched from a few seconds into the fight: every window of the copy's but those must have reached it (through new rounds,
    // which start the game's frame counter again)
    const copyWindows = (copyLog().match(/\[thin\] stream: 300 frames recorded/g) || []).length;
    check('the thin spectator kept drawing to the end', thinStats.length >= Math.max(2, copyWindows - 3) && thinStats.every((s) => s.refused === 0 && s.unopened === 0),
      `${thinStats.length} of the copy's ${copyWindows} windows of 300 frames: ${JSON.stringify(thinStats.slice(-3))}`);
    check('it ran no game of its own (no state hashes)', !/\[net\] hash of frame [1-9]/.test(log));
    players.push(thin);
  if (thinPlayer)
    players.push(thinPlayer);
  }
  const copyStream = [...copyLog().matchAll(/\[thin\] stream: 300 frames recorded, ([\d.]+) KB a frame \(largest ([\d.]+)\), record ([\d.]+) ms/g)]
    .map((m) => ({ kb: Number(m[1]), largestKb: Number(m[2]), recordMs: Number(m[3]) }));

  // the members leave: the match ends and the copy with it, after deciding frames
  for (const b of browsers) await b.close().catch(() => {});
  browsers.length = 0;
  children.filter((c) => c.spawnfile === exe).forEach((c) => c.kill());
  const endBy = Date.now() + 60000;
  while (Date.now() < endBy && !/copy of the fight is out after deciding/.test(serverLog())) await sleep(1000);
  await sleep(3000);
  text = serverLog();
  const decided = /copy of the fight is out after deciding (\d+) frame\(s\) of hashes: ([^\n]*)/.exec(text);
  check('the copy decided frames of hashes and left with the fight\'s end', !!decided && Number(decided[1]) > 0, decided?.[0] ?? '');
  check('its process ended', /the server's copy of the fight ended \(exit status -?\d+\)/.test(text), /copy of the fight ended[^\n]*/.exec(text)?.[0] ?? '');
  const errors = players.flatMap((p) => p.errors.filter((e) => !/pointer lock/i.test(e)));
  check('no page threw', errors.length === 0, errors.join('; '));
  const summary = { loadAtStart, loadAtEnd: os.loadavg().map((l) => l.toFixed(1)), members, firefoxMembers, browser: v.browser, native: v.native, natives,
    desyncAt: desyncAt ?? null, joinAfter, decided: decided ? Number(decided[1]) : 0, headless,
    ...(thin ? { thin: thinStats, copyStream } : {}),
    ...(streamFirstTiming ? { streamFirst: streamFirstTiming } : {}) };
  console.log(JSON.stringify(summary));
  writeFileSync(join(work, 'results.json'), JSON.stringify({ summary, checks: results, thinProfile }, null, 2));
} catch (e) {
  check('the run', false, e.message);
} finally {
  for (const p of players) if (!p.native) writeFileSync(join(work, `${p.name}.log`), await p.gameLog());
  for (const b of browsers) await b.close().catch(() => {});
  stop();
}
const failed = results.filter((r) => !r.ok).length;
console.log(`${results.length - failed} of ${results.length} checks passed (logs: ${work})`);
process.exit(failed ? 1 : 0);

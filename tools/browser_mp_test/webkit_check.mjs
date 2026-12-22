// ABOUTME: Checks a built web dist in Playwright's WebKit (Safari's engine, headless and muted): as Safari on a Mac and as an iPhone held
// ABOUTME: sideways, it boots an AI vs AI fight and joins a local world alone, and prints a table: support, frames, GPU, saves, touch, errors.
import { closeSync, existsSync, mkdirSync, mkdtempSync, openSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { spawn } from 'node:child_process';
import { REPO, freePort, loadPlaywright } from './lib/infra.mjs';
import { netStart, unexpectedConsoleErrors, worldJoinLine } from './lib/logs.mjs';
import { runViews } from './lib/views.mjs';

const USAGE = `usage: node tools/browser_mp_test/webkit_check.mjs [--site DIR] [--data DIR | --url URL] [--world] [--server FILE] [--secs N] [--view mac|iphone|both] [--out DIR]
  --site   built page (default <runtime>/web_dist)        --data  game.iso and SCUS_971.97 (default <runtime>/web_data)
  --url    a live site instead of --site/--data (read only: the offline fight, no world join; e.g. https://playwotm.com/)
  --world  also join the global world alone on a local wotm_server --world, and wait for the fight's first frame (not with --url)
  --server the wotm_server for --world (default native/net/build/wotm_server; build it with sh tools/test_net.sh notest)
  --secs   how long the fight runs after it starts, at least 10 (default 30)   --view  which views to run (default both)
  --out    where screenshots and logs go (default a new folder under the OS temp dir)
Each view runs in its own new WebKit profile (persistent, so OPFS works as in Safari: Playwright's throwaway contexts refuse OPFS).
The game is muted (WOTM_MUTE=1 and the page volume at 0): WebKit has no mute switch. Exit 1 when a check fails.
A console error fails the run, except /api/me's 401 (signed out) and, on a local dist, what serve_web.py lacks (logs.mjs
  unexpectedConsoleErrors); every one is in <view>-console.log. Headless WebKit has no sound device: sound is not checked.
Run it under heavy-run: it boots the whole game. Before a release: --world on the dist, then --url on the live site.`;

function args() {
  const o = { site: '', data: '', url: '', world: false, server: '', secs: 30, view: 'both', out: '' };
  const a = process.argv.slice(2);
  for (let i = 0; i < a.length; i++) {
    const k = a[i], v = () => { if (i + 1 >= a.length) { console.error(USAGE); process.exit(2); } return a[++i]; };
    if (k === '-h' || k === '--help') { console.log(USAGE); process.exit(0); }
    else if (k === '--site') o.site = v();
    else if (k === '--data') o.data = v();
    else if (k === '--url') o.url = v();
    else if (k === '--world') o.world = true;
    else if (k === '--server') o.server = v();
    else if (k === '--secs') o.secs = Number(v());
    else if (k === '--view') o.view = v();
    else if (k === '--out') o.out = v();
    else { console.error(USAGE); process.exit(2); }
  }
  if (!['mac', 'iphone', 'both'].includes(o.view) || !(o.secs >= 10) || (o.url && (o.world || o.site || o.data || o.server))) { console.error(USAGE); process.exit(2); }
  if (o.url && !/^https?:$/.test(URL.parse(o.url)?.protocol ?? '')) { console.error(`--url ${o.url}: not an http(s) address\n${USAGE}`); process.exit(2); }
  const rt = join(REPO, 'runtime');
  o.site = resolve(o.site || join(rt, 'web_dist'));
  o.data = resolve(o.data || join(rt, 'web_data'));
  o.server = resolve(o.server || join(REPO, 'native/net/build/wotm_server'));
  if (o.world && !existsSync(o.server)) { console.error(`no ${o.server}: build it with sh tools/test_net.sh notest, or pass --server`); process.exit(2); }
  o.out = resolve(o.out || mkdtempSync(join(tmpdir(), 'webkit_check_')));
  mkdirSync(o.out, { recursive: true });
  return o;
}

// the game's environment before boot.js runs it, and the page's master volume at 0 (web/volume.js KEY, front.js 'wotlane.' prefix)
function muteInit() {
  try { localStorage.setItem('wotlane.volume', '0'); } catch { /* no storage */ }
  let module;
  Object.defineProperty(window, 'Module', {
    configurable: true,
    get() { return module; },
    set(v) {
      module = v;
      if (v && Array.isArray(v.preRun)) v.preRun.push(() => Object.assign(v.ENV, { WOTM_MUTE: '1' }));
    },
  });
}

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const FRAME = /\[native\] frame (\d+) redraws=/;

// `base`: the page's address; `world`: the local world server ({wsPort, log()}) or null; `check(name, ok, detail)` adds a row (runViews)
async function runView(pw, o, base, world, view, check) {
  const profile = mkdtempSync(join(tmpdir(), 'webkit_profile_'));
  const device = view === 'iphone' ? pw.devices['iPhone 13 landscape'] : { viewport: { width: 1280, height: 720 } };
  const context = await pw.webkit.launchPersistentContext(profile, { headless: true, ...device });
  const errors = [];
  const consoleErrors = [];
  try {
    await context.addInitScript(muteInit);
    const page = context.pages()[0] ?? await context.newPage();
    page.on('pageerror', (e) => errors.push(e.message));
    page.on('console', (m) => { if (m.type() === 'error') consoleErrors.push({ text: m.text(), url: m.location().url ?? '' }); });
    // the local page server takes a moment to come up: it is tried for 30 s; a live site once (a page that never loads fails the view)
    for (let t = 1; ; t++) {
      try { await page.goto(new URL('?WOTM_MATCH=3,1,1&WOTM_AIVSAI=1&PS2X_STATS=1', base).href); break; } catch (e) { if (o.url || t >= 60) throw e; await sleep(500); }
    }
    const problem = await page.evaluate(() => (typeof window.wotmSupportProblem === 'function' ? window.wotmSupportProblem() : 'no support.js'));
    check('the support check lets the game run', problem === null, problem ?? '');

    const log = () => page.evaluate(() => window.wotmLog || []);
    const t0 = Date.now();
    let started = false;
    while (Date.now() - t0 < 240000) {
      if ((await log()).some((l) => FRAME.test(l))) { started = true; break; }
      if ((await page.evaluate(() => document.getElementById('status')?.textContent || '')).startsWith('Stopped:')) break;
      await sleep(1000);
    }
    check('the fight starts', started, started ? `${((Date.now() - t0) / 1000).toFixed(1)} s` : (await log()).slice(-3).join(' | '));
    if (started) {
      // the game frame from the last [native] line (one every 300 game frames), read at the start, half way and the end: it must go up
      // in both halves (a fight that stalls or stops after a few seconds fails), and the page must not have stopped
      const lastFrame = async () => Number(FRAME.exec((await log()).filter((l) => FRAME.test(l)).at(-1) ?? '')?.[1] ?? -1);
      const at = [await lastFrame()];
      for (let i = 0; i < 2; i++) { await sleep(o.secs * 500); at.push(await lastFrame()); }
      const status = await page.evaluate(() => document.getElementById('status')?.textContent || '');
      check(`the fight keeps running for ${o.secs} s`, at[1] > at[0] && at[2] > at[1] && !status.startsWith('Stopped:'),
        `game frame ${at.join(' -> ')}${status.startsWith('Stopped:') ? `; ${status}` : ''}`);
    }

    const env = await page.evaluate(() => window.Module?.ENV ?? null).catch(() => null);
    const sw = await page.evaluate(() => window.wotmSoftwareGl).catch(() => undefined);
    check('WebGL2 is not in software (diag.js readSoftwareGl 0)', sw === 0, `gl_sw=${sw} gpu=${await page.evaluate(() => window.wotmGpu).catch(() => '?')}`);
    check('GPU drawing is on (WOTM_GPUMESH, WOTM_GPUDUST, WOTM_GPUSIL)', ['WOTM_GPUMESH', 'WOTM_GPUDUST', 'WOTM_GPUSIL'].every((k) => env?.[k] === '1'),
      env ? ['WOTM_GPUMESH', 'WOTM_GPUDUST', 'WOTM_GPUSIL'].map((k) => `${k}=${env[k]}`).join(' ') : 'no Module.ENV');
    const lines = await log();
    const saveTrouble = lines.filter((l) => /saved files failed|OPFS|\[save\].*(fail|error)/i.test(l));
    check('the save folder reads and writes (no OPFS errors in the log)', saveTrouble.length === 0, saveTrouble[0] ?? '');
    const opfs = await page.evaluate(async () => {
      const root = await navigator.storage.getDirectory();
      const names = [];
      for await (const name of root.keys()) names.push(name);
      return names;
    }).catch((e) => `error ${e.message}`);
    // the page writes OPFS before the game starts (web/builtin_mods.js mirrors mods/ with createWritable); the game's own /save writes
    // back only what changed, and an AI fight changes nothing
    check('OPFS takes the page\'s writes (the built-in mods mirrored)', Array.isArray(opfs) && opfs.includes('mods'),
      Array.isArray(opfs) ? `${opfs.length} entries: ${opfs.slice(0, 6).join(', ')}` : opfs);
    const memoryMb = await page.evaluate(() => (window.Module?.HEAPF32 ? window.Module.HEAPF32.buffer.byteLength / 1048576 : null)).catch(() => null);
    check('wasm memory (MB)', memoryMb !== null, memoryMb ?? '?');

    if (view === 'iphone') {
      const touch = await page.evaluate(() => ({
        on: document.getElementById('touchpad')?.classList.contains('on') ?? false,
        buttons: [...document.querySelectorAll('#touchpad .tp-ctl')].filter((b) => b.offsetParent !== null).length,
      }));
      check('the touch controls are up', touch.on && touch.buttons > 10, `${touch.buttons} buttons shown`);
      const cross = page.locator('#touchpad .tp-ctl[data-id=cross]');
      let pressed = false;
      const box = (await cross.count()) ? await cross.boundingBox() : null;   // null while the controls are hidden
      if (box) {
        const point = { x: box.x + box.width / 2, y: box.y + box.height / 2 };
        await page.evaluate(({ x, y }) => {
          document.elementFromPoint(x, y)?.dispatchEvent(new PointerEvent('pointerdown', { bubbles: true, pointerId: 7, pointerType: 'touch', clientX: x, clientY: y, isPrimary: true }));
        }, point);
        await sleep(100);
        pressed = await page.evaluate(() => navigator.getGamepads().some((p) => p?.buttons?.[0]?.pressed));
        await page.evaluate(({ x, y }) => {
          document.elementFromPoint(x, y)?.dispatchEvent(new PointerEvent('pointerup', { bubbles: true, pointerId: 7, pointerType: 'touch', clientX: x, clientY: y, isPrimary: true }));
        }, point);
      }
      check('a touch on the cross button presses the virtual pad', pressed);
      const tip = await page.evaluate(async () => {
        if (!window.wotTouch) return 'no touch overlay (touch.js did not run)';
        await window.wotTouch.overlay.enterFullscreen();
        return document.getElementById('toast')?.textContent ?? '';
      });
      check('Fullscreen on an iPhone shows the Add to Home Screen tip', /Add to Home Screen/.test(tip), tip);
    }
    await page.screenshot({ path: join(o.out, `${view}.png`) });
    writeFileSync(join(o.out, `${view}.log`), (await log()).join('\n') + '\n');

    if (world) {
      // the front panel on the local world server, a fighter named for this view, alone: the world's fight starts by itself
      const name = `WebKit${view}`;
      await page.goto(new URL(`?world=1&server=ws://127.0.0.1:${world.wsPort}`, base).href);
      await page.fill('#name', name);
      const button = page.locator('#joinWorld:not([hidden]):not([disabled])');
      await button.waitFor({ timeout: 60000 }).catch(() => {});
      const pressed = await (view === 'iphone' ? button.tap() : button.click()).then(() => true, () => false);
      const w0 = Date.now();
      let first = false;
      while (pressed && Date.now() - w0 < 240000) {
        if ((await page.evaluate(() => window.wotmFrames?.frames ?? 0).catch(() => 0)) > 0 && netStart((await log()).join('\n'))) { first = true; break; }
        await sleep(1000);
      }
      const joinLine = worldJoinLine(world.log(), name);
      check('the server lets the page into the world with a monster', joinLine !== null,
        joinLine ?? `no "${name} joined (monster" line in ${join(o.out, 'server.log')}`);
      check('a solo world join reaches the fight\'s first frame', first,
        first ? `${((Date.now() - w0) / 1000).toFixed(1)} s` : (await log()).slice(-3).join(' | '));
      if (first) {
        await sleep(5000);
        const frames = await page.evaluate(() => window.wotmFrames?.frames ?? 0);
        await sleep(5000);
        const later = await page.evaluate(() => window.wotmFrames?.frames ?? 0);
        check('the world fight keeps drawing', later > frames, `frames ${frames} -> ${later}`);
      }
      await page.screenshot({ path: join(o.out, `${view}-world.png`) });
      writeFileSync(join(o.out, `${view}-world.log`), (await log()).join('\n') + '\n');
    }
    check('no page errors', errors.length === 0, errors[0] ?? '');
    const unexpected = unexpectedConsoleErrors(consoleErrors, { localSite: o.url ? '' : base });
    writeFileSync(join(o.out, `${view}-console.log`), consoleErrors.map((e) => `${e.text} (${e.url})`).join('\n') + '\n');
    check(`no console errors (but signed-out /api/me${o.url ? '' : ' and what only a local dist lacks'})`, unexpected.length === 0,
      unexpected.length ? `${unexpected.length}, first: ${unexpected[0].text} (${unexpected[0].url}); all in ${view}-console.log` : '');
  } finally {
    await context.close().catch(() => {});
    rmSync(profile, { recursive: true, force: true });
  }
}

async function main() {
  const o = args();
  const children = [];
  // a child that cannot start (not found, not executable) says so: its checks then fail, and the others still end
  const start = (cmd, argv, opts) => children.push(spawn(cmd, argv, opts).on('error', (e) => console.error(`${cmd} did not start: ${e.message}`)));
  let base = o.url, world = null, rows = [], pw;
  try {   // the children go in any case, also when a later one fails to start
    if (!o.url) {
      const port = await freePort();
      start('python3', [join(REPO, 'tools/serve_web.py'), '--port', String(port), '--site', o.site, '--data', o.data], { stdio: 'ignore' });
      base = `http://127.0.0.1:${port}/`;
    }
    if (o.world) {
      // the world alone: its fight starts 2 s after the first fighter joins and stays on its first city
      const [tcpPort, wsPort] = [await freePort(), await freePort()];
      const logPath = join(o.out, 'server.log');
      const serverLog = openSync(logPath, 'w');
      try {
        start(o.server, ['--port', String(tcpPort), '--ws-port', String(wsPort), '--world', '--world-wait', '2', '--world-rotate', '0'],
          { stdio: ['ignore', serverLog, serverLog] });
      } finally {
        closeSync(serverLog);   // the server holds its own
      }
      world = { wsPort, log: () => readFileSync(logPath, 'utf8') };
    }
    pw = await loadPlaywright();
    rows = await runViews(o.view === 'both' ? ['mac', 'iphone'] : [o.view], (view, check) => runView(pw, o, base, world, view, check));
  } finally {
    for (const c of children) c.kill();
  }
  console.log(`\nWebKit ${pw.webkit.name()} (${o.url || o.site})`);
  for (const r of rows) console.log(`${r.ok ? 'PASS' : 'FAIL'}  ${r.name}${r.detail ? `  [${r.detail}]` : ''}`);
  const bad = rows.filter((r) => !r.ok).length;
  console.log(`\n${rows.length - bad}/${rows.length} passed; screenshots and logs in ${o.out}`);
  process.exit(bad ? 1 : 0);
}

main();

// ABOUTME: A browser thin player on a big-map world (docs/investigacoes/2026-12-16/supermap-thin-client): a local world on a big-map city with
// ABOUTME: the 128 MB copy, and a headless muted page that must load its 128 MB build (big/) and draw the copy's stream; prints fps and memory.
import { cpSync, existsSync, mkdtempSync, mkdirSync, readFileSync, writeFileSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { spawnSync } from 'node:child_process';
import os from 'node:os';
import { REPO, loadPlaywright, launchBrowsers, launchFirefox, startLocal } from './lib/infra.mjs';
import { envInit, sleep } from './lib/player.mjs';

const USAGE = `usage: node tools/browser_mp_test/bigmap_thin_page.mjs --mods <folder> [--browser chromium|firefox] [--site <dist>] [--seconds S]
                     [--out <folder>] [--json <file>]
  --mods     a mods folder with one mod whose levels/CENTRAL.json says "bigMap": true (CENTRAL, stage 1, is the world's city here)
  --site     a web_dist built with tools/build_web.sh --big (default <runtime>/web_dist): it needs big/wotm.wasm
  --browser  chromium (default; Playwright's, headless) or firefox (Playwright's, headless); both muted
  --seconds  how long the page draws after its first streamed frame (default 30)
What runs: wotm_server --world on cities 1,4 with --bigmap-stages 1, the server clock and the thin stream, its copy the 128 MB native
build (runtime/build_server) with the repo's mods and --mods; the page's site gets the same mods (tools/web_mods.py), so the mods
digest matches. The page (a computer's: phones keep to the 64 MB build, lobby.js helloRam) joins the world as a thin player with
?world=1&thin=1. Checks, then prints and exits 0:
  1. the page says ram=128 (its version.json has the 128 MB build) and the server lets it in;
  2. it loads big/wotm.js for the big-map match ("[web] big-map stage") and the game turns the big-map gate on;
  3. it draws the copy's frames of its seat ("[thin] frame N: 300 frames drawn", the rate read from it), with no level mismatch.
Memory: the game's wasm heap, and in Chromium the page's measureUserAgentSpecificMemory total. Run it under heavy-run.`;

function args() {
  const o = { browser: 'chromium', site: '', mods: '', seconds: 30, out: '', json: '' };
  const a = process.argv.slice(2);
  for (let i = 0; i < a.length; i++) {
    const k = a[i], v = () => { if (i + 1 >= a.length) { console.error(USAGE); process.exit(2); } return a[++i]; };
    if (k === '-h' || k === '--help') { console.log(USAGE); process.exit(0); }
    else if (k === '--browser') o.browser = v();
    else if (k === '--site') o.site = resolve(v());
    else if (k === '--mods') o.mods = resolve(v());
    else if (k === '--seconds') o.seconds = Number(v());
    else if (k === '--out') o.out = resolve(v());
    else if (k === '--json') o.json = resolve(v());
    else { console.error(`unknown option ${k}\n${USAGE}`); process.exit(2); }
  }
  if (!o.mods || !['chromium', 'firefox'].includes(o.browser)) { console.error(USAGE); process.exit(2); }
  return o;
}

const o = args();
const rt = join(REPO, 'runtime');
const site0 = o.site || join(rt, 'web_dist');
if (!existsSync(join(site0, 'big', 'wotm.wasm'))) { console.error(`no big/wotm.wasm in ${site0}: sh tools/build_web.sh --big`); process.exit(2); }
const copyExe = join(rt, 'build_server', 'ps2xRuntime', 'wotm');
if (!existsSync(copyExe)) { console.error(`no ${copyExe}: sh tools/setup_server_build.sh`); process.exit(2); }
const out = o.out || mkdtempSync(join(os.tmpdir(), 'bigmap-thin-page-'));
mkdirSync(out, { recursive: true });

// the same mods for the copy and the page: the repo's and --mods
const mods = join(out, 'mods');
cpSync(join(REPO, 'mods'), mods, { recursive: true });
cpSync(o.mods, mods, { recursive: true });
const site = join(out, 'site');
cpSync(site0, site, { recursive: true });
const wm = spawnSync('python3', [join(REPO, 'tools/web_mods.py'), mods, join(site, 'mods')], { encoding: 'utf8' });
if (wm.status) { console.error(`web_mods.py failed: ${wm.stderr}`); process.exit(1); }
const big = spawnSync('python3', [join(REPO, 'tools/bigmap_stages.py'), mods], { encoding: 'utf8' }).stdout.trim();
if (!`,${big},`.includes(',1,')) { console.error(`no mod in ${o.mods} makes CENTRAL a big map`); process.exit(2); }

const iso = readFileSync(join(rt, '.wotm_iso'), 'utf8').trim();
const local = await startLocal({
  site, data: join(rt, 'web_data'), server: join(REPO, 'native/net/build/wotm_server'), outDir: out,
  serverArgs: ['--world', '--world-bots', '--world-wait', '15', '--world-stages', '1,4', '--bigmap-stages', '1', '--server-clock',
    '--thin-stream', '--sim-exe', copyExe, '--sim-elf', join(rt, 'discroot/SCUS_971.97'), '--sim-iso', iso, '--sim-log', out,
    '--sim-env', `WOTM_MODS=${mods}`],
});
const failures = [];
const check = (ok, what) => { console.log(`${ok ? 'ok    ' : 'FAILED'}  ${what}`); if (!ok) failures.push(what); };
let browser;
const result = { browser: o.browser };
try {
  const pw = await loadPlaywright();
  browser = o.browser === 'firefox' ? await launchFirefox(pw, {}) : (await launchBrowsers(pw, { n: 1, browser: 'chromium' }))[0];
  const context = await browser.newContext({ viewport: { width: 960, height: 540 } });
  await context.addInitScript(envInit, { WOTM_MUTE: '1' });
  const page = await context.newPage();
  const errors = [];
  page.on('pageerror', (e) => errors.push(e.stack || e.message));
  await page.goto(`http://127.0.0.1:${local.webPort}/?world=1&thin=1&server=ws://127.0.0.1:${local.wsPort}`, { timeout: 120000 });
  await page.fill('#name', 'T1');
  try {
    await page.locator('#joinWorld:not([hidden])').waitFor({ timeout: 90000 });
  } catch (e) {   // what the front panel showed instead
    await page.screenshot({ path: join(out, 'no_join.png') }).catch(() => {});
    writeFileSync(join(out, 'no_join.log'), `${await page.evaluate(() => document.getElementById('frontMsg')?.textContent ?? '').catch(() => '')}\n` +
      `${await page.evaluate(() => (window.wotmLog || []).join('\n')).catch(() => '')}\n${errors.join('\n')}\n`);
    throw e;
  }
  await page.selectOption('#monster', '3');
  await page.click('#joinWorld');
  const log = async () => (await page.evaluate(() => (window.wotmLog || []).join('\n')).catch(() => '')) || '';
  let text = '';
  const t0 = Date.now();
  while (Date.now() - t0 < 240000 && !/\[thin\] frame \d+: 300 frames drawn/.test(text = await log())) await sleep(2000);
  const firstDrawn = Date.now();
  if (/\[thin\] frame \d+: 300 frames drawn/.test(text)) await sleep(o.seconds * 1000);
  text = await log();
  const serverLog = local.serverLog();
  check(/T1 joined/.test(serverLog), 'the page (ram=128 from its version.json) is let into the world');
  check(/match with \d+ player\(s\) \([^)]*\), stage 1,/.test(serverLog), 'the fight is on the big-map city (stage 1), not moved off it');
  check(/\[web\] big-map stage: the 128 MB build \(big\/\)/.test(text), 'the page loads big/wotm.js for the big-map match');
  check(/\[bigmap\] on/.test(text), "the page's game turns the big-map gate on");
  check(!/\[thin\] the server's level differs/.test(text), "the page's level is the copy's (no level mismatch)");
  const drawn = [...text.matchAll(/\[thin\] frame (\d+): 300 frames drawn in [\d.]+ s \(([\d.]+) a second\)[^\n]*/g)];
  result.fps = drawn.map((m) => Number(m[2]));
  result.fpsLast = result.fps.at(-1) ?? 0;
  check(drawn.length > 0, `the page draws the copy's frames of its seat: ${drawn.at(-1)?.[0] ?? 'none'}`);
  result.memory = await page.evaluate(async () => {
    const m = window.Module ?? {};
    const heap = m.HEAPU8?.length ?? m.wasmMemory?.buffer?.byteLength ?? globalThis.wasmMemory?.buffer?.byteLength ?? 0;
    let total = 0;
    try { if (performance.measureUserAgentSpecificMemory) total = (await performance.measureUserAgentSpecificMemory()).bytes; } catch { /* not isolated */ }
    return { heap, total };
  });
  console.log(`memory: wasm heap ${(result.memory.heap / 1048576).toFixed(0)} MB` +
    (result.memory.total ? `, the page ${(result.memory.total / 1048576).toFixed(0)} MB (measureUserAgentSpecificMemory)` : ''));
  console.log(`seat frame rate over ${((Date.now() - firstDrawn) / 1000).toFixed(0)} s: ${result.fps.join(', ') || '-'} a second`);
  if (errors.length) console.log(`page errors: ${errors.length}, the first: ${errors[0].slice(0, 300)}`);
  writeFileSync(join(out, 'page.log'), text);
} finally {
  await browser?.close().catch(() => {});
  await local.stop();
}
if (o.json) writeFileSync(o.json, JSON.stringify({ ...result, failures }, null, 1));
console.log(`${failures.length} failed (logs: ${out})`);
process.exit(failures.length ? 1 : 0);

#!/usr/bin/env node
// ABOUTME: Release check for a tab left open across a deploy: a page of an older build joins or watches the world, is refused as another
// ABOUTME: build, reloads once onto the site's current page and comes back with its name and choice; a server-first deploy does not loop.
import { spawn } from 'node:child_process';
import { cpSync, existsSync, mkdirSync, mkdtempSync, openSync, readdirSync, readFileSync, rmSync, symlinkSync, writeFileSync } from 'node:fs';
import { join, resolve } from 'node:path';
import os from 'node:os';
import { parseArgs } from 'node:util';
import { freePort, launchBrowsers, launchFirefox, loadPlaywright, REPO } from './lib/infra.mjs';

const USAGE = `Usage: node tools/browser_mp_test/world_build_reload.mjs --site <built web_dist> --data <folder with game.iso and SCUS_971.97> [options]
  --browser chromium|firefox   the pages' browser (default chromium)
  --out <dir>                  logs and results.json (default: a temporary folder)
What runs: a local wotm_server --world pinned to the site's simulation id, waiting (no fight starts), and two copies of the site:
  "new": the site at its root, plus b/<old page>/ whose version.json names another simulation id (a tab left open on the last release);
  "stale": the site whose root page names that other id too (the server moved, the site's page not yet).
Checks, headless and muted:
  1. a player on the old page clicks Join global world: one reload onto the root page, back in the world with the same name and monster,
     the line "The game was updated." on the waiting card, and the page's settings (localStorage) as they were;
  2. a watcher on the old page clicks Watch: the same, back as a watcher;
  3. on the stale site, Join global world: one reload only, then the refusal's own sentence stays on screen.
Exit code 0 when every check passed. Run it under heavy-run.`;
const { values: v } = parseArgs({
  options: { site: { type: 'string' }, data: { type: 'string' }, browser: { type: 'string', default: 'chromium' }, out: { type: 'string' },
    help: { type: 'boolean', default: false } },
});
if (v.help || !v.site || !v.data || !['chromium', 'firefox'].includes(v.browser)) {
  console.log(USAGE);
  process.exit(v.help ? 0 : 2);
}

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const results = [];
const check = (name, ok, detail = '') => { results.push({ name, ok, detail }); console.log(`${ok ? 'ok     ' : 'FAILED '} ${name}${detail ? ': ' + detail : ''}`); };
const work = v.out ?? mkdtempSync(join(os.tmpdir(), 'world-build-reload-'));
mkdirSync(work, { recursive: true });

const site = resolve(v.site);   // the links' targets: a relative one would resolve from the link's own folder
const version = JSON.parse(readFileSync(join(site, 'version.json'), 'utf8'));
const sim = version.sim;
if (!/^wl-[0-9a-f]{16}$/.test(sim ?? '')) { console.error(`no simulation id in ${site}/version.json`); process.exit(2); }
const oldSim = sim === 'wl-0000000000000a11' ? 'wl-0000000000000a12' : 'wl-0000000000000a11';
const oldPage = 'wl-00000000000001d0';

// a folder (made anew: a second run with the same --out starts clean) whose entries link to the site's, but for version.json, which
// names `simId`; `extra(dir)` adds entries of its own. serve_web.py serves links that lead outside its --site
function siteCopy(dir, simId, extra = () => {}) {
  rmSync(dir, { recursive: true, force: true });
  mkdirSync(dir, { recursive: true });
  for (const e of readdirSync(site)) if (e !== 'version.json' && e !== 'b') symlinkSync(join(site, e), join(dir, e));
  writeFileSync(join(dir, 'version.json'), JSON.stringify({ ...version, sim: simId }));
  if (existsSync(join(site, 'b'))) cpSync(join(site, 'b'), join(dir, 'b'), { recursive: true, dereference: false, verbatimSymlinks: true });
  extra(dir);
  return dir;
}
const newSite = siteCopy(join(work, 'site-new'), sim, (dir) => siteCopy(join(dir, 'b', oldPage), oldSim));
const staleSite = siteCopy(join(work, 'site-stale'), oldSim);

const [tcp, ws, webNew, webStale] = [await freePort(), await freePort(), await freePort(), await freePort()];
const serverLogPath = join(work, 'servers.log');
const log = openSync(serverLogPath, 'w');
const children = [
  spawn(join(REPO, 'native/net/build/wotm_server'), ['--port', String(tcp), '--ws-port', String(ws), '--world', '--world-build', sim,
    '--world-bots', '--world-wait', '600', '--spectators', '4'], { stdio: ['ignore', log, log] }),
  spawn('python3', [join(REPO, 'tools/serve_web.py'), '--port', String(webNew), '--site', newSite, '--data', v.data], { stdio: ['ignore', log, log] }),
  spawn('python3', [join(REPO, 'tools/serve_web.py'), '--port', String(webStale), '--site', staleSite, '--data', v.data], { stdio: ['ignore', log, log] }),
];
const stop = () => children.forEach((c) => c.kill());
process.on('exit', stop);
const serverLog = () => readFileSync(serverLogPath, 'utf8');

// a page at `path` of the site on `web`, with the server's address; its main-frame loads are counted (the first one included)
async function openPage(browser, web, path, name) {
  const context = await browser.newContext({ viewport: { width: 640, height: 400 } });
  const page = await context.newPage();
  const loads = [];
  page.on('framenavigated', (f) => { if (f === page.mainFrame()) loads.push(new URL(f.url()).pathname); });
  const errors = [];
  page.on('pageerror', (e) => errors.push(e.stack || e.message));
  await page.goto(`http://127.0.0.1:${web}${path}?world=1&server=ws://127.0.0.1:${ws}`, { timeout: 120000 });
  await page.locator('#joinWorld:not([hidden])').waitFor({ timeout: 60000 });
  await page.fill('#name', name);
  return { page, loads, errors, context };
}
const settingsOf = (page) => page.evaluate(() => Object.fromEntries(Object.keys(localStorage)
  .filter((k) => !['wotlane.name', 'wotlane.monster'].includes(k)).sort().map((k) => [k, localStorage.getItem(k)])));
const frontMsg = (page) => page.textContent('#frontMsg').catch(() => '');
async function until(what, fn, ms) {
  const end = Date.now() + ms;
  while (Date.now() < end) { if (await fn()) return true; await sleep(500); }
  console.log(`(timed out waiting for ${what})`);
  return false;
}

const browsers = [];
try {
  for (const web of [webNew, webStale])
    for (let i = 0; i < 100; i++) { try { if ((await fetch(`http://127.0.0.1:${web}/version.json`)).ok) break; } catch { /* not up yet */ } await sleep(200); }
  const pw = await loadPlaywright();
  const browser = v.browser === 'firefox' ? await launchFirefox(pw, {}) : (await launchBrowsers(pw, { n: 1, browser: 'chromium', unlockFrames: true }))[0];
  browsers.push(browser);

  // 1. a player on the old page
  const ola = await openPage(browser, webNew, `/b/${oldPage}/`, 'Ola');
  await ola.page.selectOption('#monster', '3');
  // a setting the player changed (not a default the reloaded page would write again): it must still be there after the reload
  await ola.page.evaluate(() => localStorage.setItem('wotlane.stage', '7'));
  const settingsBefore = await settingsOf(ola.page);
  await ola.page.click('#joinWorld');
  const back = await until('Ola back in the world', () => /lobby WRLD: Ola joined \(monster 3\)/.test(serverLog()), 60000);
  check('a player on an old page is back in the world as itself after the refusal (same name, same monster)', back);
  check('one reload, onto the site\'s current page', ola.loads.length === 2 && ola.loads[1] === '/', ola.loads.join(' -> '));
  // the waiting card itself (not the server's log line, which comes before the page shows the card), with the line alone on it
  const card = await until('the waiting card', () => ola.page.evaluate(() => !document.getElementById('inLobby').hidden &&
    document.getElementById('codeLabel').textContent === 'Global world').catch(() => false), 30000);
  check('the waiting card says the game was updated', card && (await frontMsg(ola.page)).trim() === 'The game was updated.', await frontMsg(ola.page));
  const settingsAfter = await settingsOf(ola.page);
  check('the page\'s settings are as they were (the one set before the reload included)',
    settingsAfter['wotlane.stage'] === '7' && JSON.stringify(settingsAfter) === JSON.stringify(settingsBefore), JSON.stringify(settingsAfter));

  // 2. a watcher on the old page
  const wes = await openPage(browser, webNew, `/b/${oldPage}/`, 'Wes');
  await wes.page.locator('#watchWorld:not([hidden])').waitFor({ timeout: 30000 });
  await wes.page.click('#watchWorld');
  const watching = await until('Wes back as a watcher', () => /lobby WRLD: Wes joined \(watching\)/.test(serverLog()), 60000);
  check('a watcher on an old page comes back as a watcher', watching && wes.loads.length === 2 && wes.loads[1] === '/', wes.loads.join(' -> '));

  // 3. the server moved, the site's page not yet: one reload, then the refusal stays
  const sam = await openPage(browser, webStale, '/', 'Sam');
  await sam.page.click('#joinWorld');
  await until('the refusal after the reload', async () => sam.loads.length >= 2 && /different version of the game/.test(await frontMsg(sam.page)), 60000);
  await sleep(5000);   // time for a second reload, which must not come
  check('a server-first deploy: one reload, then the refusal\'s own sentence stays', sam.loads.length === 2 &&
    /The world runs a different version of the game\. Reload the page and try again\./.test(await frontMsg(sam.page)) &&
    !/lobby WRLD: Sam joined/.test(serverLog()), `${sam.loads.join(' -> ')}: ${await frontMsg(sam.page)}`);

  for (const [who, p] of [['Ola', ola], ['Wes', wes], ['Sam', sam]]) check(`${who}'s page threw nothing`, p.errors.length === 0, p.errors.join(' | '));
} catch (e) {
  check('the run finished', false, e.stack || String(e));
} finally {
  for (const b of browsers) await b.close().catch(() => {});
  stop();
  writeFileSync(join(work, 'results.json'), JSON.stringify(results, null, 2));
  console.log(`logs: ${work}`);
}
process.exit(results.every((r) => r.ok) ? 0 : 1);

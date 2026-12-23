#!/usr/bin/env node
// ABOUTME: Release check for a tab left open across a deploy: a page of an older build joins or watches the world, is refused as another
// ABOUTME: build, reloads once onto the site's current page and comes back with its name and choice; a server-first deploy does not loop.
import { spawn } from 'node:child_process';
import { existsSync, mkdirSync, mkdtempSync, openSync, readdirSync, readFileSync, rmSync, symlinkSync, writeFileSync } from 'node:fs';
import { connect } from 'node:net';
import { join, resolve } from 'node:path';
import os from 'node:os';
import { parseArgs } from 'node:util';
import { freePort, launchBrowsers, launchFirefox, loadPlaywright, REPO } from './lib/infra.mjs';

const USAGE = `Usage: node tools/browser_mp_test/world_build_reload.mjs --site <built web_dist> --data <folder with game.iso and SCUS_971.97> [options]
  --browser chromium|firefox   the pages' browser (default chromium)
  --out <dir>                  logs and results.json (default: a temporary folder)
What runs: a local wotm_server --world pinned to the site's simulation id, waiting (no fight starts), and two sites laid out as the
live one is (deploy_web.sh): the dist's entry.html at /, which sends the browser on to b/<page id>/, the build:
  "new": / goes to the dist's build at b/<its page id>/; b/<old page>/ is the same build whose version.json names another simulation
         id (a tab left open on the last release);
  "stale": / goes to b/<old page>/ (the server moved, the site's page not yet).
Checks, headless and muted:
  1. a player on the old page clicks Join global world: one reload onto /, which goes on to the new build, back in the world with the
     same name and monster, the waiting card's lines led by "The game was updated." (also after a countdown change), and the page's settings (localStorage) as they were;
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
const { sim, page } = version;
if (!/^wl-[0-9a-f]{16}$/.test(sim ?? '') || !/^wl-[0-9a-f]{16}$/.test(page ?? '')) { console.error(`no simulation or page id in ${site}/version.json`); process.exit(2); }
const entry = join(site, 'entry.html');
if (!existsSync(entry)) { console.error(`no ${entry}: the site's entry page (sh tools/build_web.sh writes it)`); process.exit(2); }
const oldSim = sim === 'wl-0000000000000a11' ? 'wl-0000000000000a12' : 'wl-0000000000000a11';
const oldPage = 'wl-00000000000001d0';

// a build folder: its entries link to the dist's (serve_web.py serves links that lead outside its --site), but for version.json, which
// names `simId` and `pageId`; not the dist's entry page or kept builds (b/)
function buildAt(dir, simId, pageId) {
  mkdirSync(dir, { recursive: true });
  for (const e of readdirSync(site)) if (!['version.json', 'entry.html', 'b'].includes(e)) symlinkSync(join(site, e), join(dir, e));
  writeFileSync(join(dir, 'version.json'), JSON.stringify({ ...version, sim: simId, page: pageId }));
}
// a site as deploy_web.sh lays it out (made anew: a second run with the same --out starts clean): the entry page at /, sending the
// browser on to b/`current`/, and the builds `builds` ({page: sim}) under b/
function siteAt(dir, current, builds) {
  rmSync(dir, { recursive: true, force: true });
  mkdirSync(dir, { recursive: true });
  writeFileSync(join(dir, 'index.html'), readFileSync(entry, 'utf8').replaceAll(`b/${page}/`, `b/${current}/`));
  for (const [p, s] of Object.entries(builds)) buildAt(join(dir, 'b', p), s, p);
  return dir;
}
const newSite = siteAt(join(work, 'site-new'), page, { [page]: sim, [oldPage]: oldSim });
const staleSite = siteAt(join(work, 'site-stale'), oldPage, { [oldPage]: oldSim });

const [tcp, ws, webNew, webStale] = [await freePort(), await freePort(), await freePort(), await freePort()];
const serverLogPath = join(work, 'servers.log');
const log = openSync(serverLogPath, 'w');
const children = [
  spawn(join(REPO, 'native/net/build/wotm_server'), ['--port', String(tcp), '--ws-port', String(ws), '--world', '--world-build', sim,
    '--world-bots', '--world-wait', '600', '--spectators', '4'], { stdio: ['ignore', log, log] }),
  spawn('python3', [join(REPO, 'tools/serve_web.py'), '--port', String(webNew), '--site', newSite, '--data', v.data], { stdio: ['ignore', log, log] }),
  spawn('python3', [join(REPO, 'tools/serve_web.py'), '--port', String(webStale), '--site', staleSite, '--data', v.data], { stdio: ['ignore', log, log] }),
];
for (const c of children) c.on('error', (e) => { c.spawnError = e.message; });   // a program that cannot start (a missing binary)
const stop = () => children.forEach((c) => c.kill());
process.on('exit', stop);
for (const [sig, code] of [['SIGINT', 130], ['SIGTERM', 143]]) process.on(sig, () => { stop(); process.exit(code); });   // no orphans
const serverLog = () => readFileSync(serverLogPath, 'utf8');
// up within 20 s, or the run fails saying which: a web server answering `url`, or wotm_server alive and listening on its WebSocket port;
// one that could not start or already ended fails it at once
async function upOrFail(what, child, probe) {
  for (let i = 0; i < 100; i++) {
    if (child.spawnError || child.exitCode !== null || child.signalCode !== null)
      throw new Error(`${what} ${child.spawnError ? `could not start (${child.spawnError})` : 'ended'} (log: ${serverLogPath})`);
    if (await probe().catch(() => false)) return;
    await sleep(200);
  }
  throw new Error(`${what} did not come up (log: ${serverLogPath})`);
}
const listening = (port) => new Promise((res) => { const c = connect(port, '127.0.0.1', () => { c.end(); res(true); }); c.on('error', () => res(false)); });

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
  await upOrFail('wotm_server', children[0], () => listening(ws));
  await upOrFail('the new site\'s web server', children[1], async () => (await fetch(`http://127.0.0.1:${webNew}/b/${page}/version.json`)).ok);
  await upOrFail('the stale site\'s web server', children[2], async () => (await fetch(`http://127.0.0.1:${webStale}/b/${oldPage}/version.json`)).ok);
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
  const ontoNew = (loads) => loads.length === 3 && loads[1] === '/' && loads[2] === `/b/${page}/`;   // the old page, /, the new build
  check('one reload, onto / and on to the new build', ontoNew(ola.loads), ola.loads.join(' -> '));
  // the waiting card itself (not the server's log line, which comes before the page shows the card), with the line alone on it
  // the card's line leads with the note when the card comes up, and still after the countdown rewrites it (it ticks every second)
  const cardLine = () => ola.page.evaluate(() => !document.getElementById('inLobby').hidden &&
    document.getElementById('codeLabel').textContent === 'Global world' ? document.getElementById('frontMsg').textContent.trim() : '').catch(() => '');
  const note = 'The game was updated. ';
  const card = await until('the waiting card with the update line', async () => (await cardLine()).startsWith(note), 30000);
  const first = await cardLine();
  check('the waiting card says the game was updated', card, first);
  const ticked = await until('a countdown change on the card', async () => { const l = await cardLine(); return l !== '' && l !== first; }, 10000);
  check('the card still says it after the countdown changes its line', ticked && (await cardLine()).startsWith(note), await cardLine());
  const settingsAfter = await settingsOf(ola.page);
  check('the page\'s settings are as they were (the one set before the reload included)',
    settingsAfter['wotlane.stage'] === '7' && JSON.stringify(settingsAfter) === JSON.stringify(settingsBefore), JSON.stringify(settingsAfter));

  // 2. a watcher on the old page
  const wes = await openPage(browser, webNew, `/b/${oldPage}/`, 'Wes');
  await wes.page.locator('#watchWorld:not([hidden])').waitFor({ timeout: 30000 });
  await wes.page.click('#watchWorld');
  const watching = await until('Wes back as a watcher', () => /lobby WRLD: Wes joined \(watching\)/.test(serverLog()), 60000);
  check('a watcher on an old page comes back as a watcher', watching && ontoNew(wes.loads), wes.loads.join(' -> '));

  // 3. the server moved, the site's page not yet: one reload, then the refusal stays
  const sam = await openPage(browser, webStale, '/', 'Sam');
  await sam.page.click('#joinWorld');
  // /, the old build, then the one reload: / and the old build again
  const once = (loads) => loads.length === 4 && loads[0] === '/' && loads[2] === '/' && loads[1] === `/b/${oldPage}/` && loads[3] === `/b/${oldPage}/`;
  await until('the refusal after the reload', async () => sam.loads.length >= 4 && /different version of the game/.test(await frontMsg(sam.page)), 60000);
  await sleep(5000);   // time for a second reload, which must not come
  // the refusal's whole sentence, nothing in front of it (an update note left on would be a page that claims an update that did not come)
  const samLine = (await frontMsg(sam.page)).trim();
  check('a server-first deploy: one reload, then the refusal\'s own sentence stays', once(sam.loads) &&
    samLine === 'The world runs a different version of the game. Reload the page and try again.' &&
    !/lobby WRLD: Sam joined/.test(serverLog()), `${sam.loads.join(' -> ')}: ${samLine}`);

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

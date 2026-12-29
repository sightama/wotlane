// ABOUTME: A 64 MB page that comes into a big-map world fight waits it out on the waiting card, with no seat, and then plays the next fight
// ABOUTME: by itself: on stage 4 after the rotation (Chromium), or on CENTRAL's stock version once the big fight ends (Firefox). Exit 0 if it passes.
import { mkdtempSync, mkdirSync, readFileSync, existsSync, writeFileSync } from 'node:fs';
import { join, resolve } from 'node:path';
import os from 'node:os';
import { launchBrowsers, launchFirefox, loadPlaywright } from './lib/infra.mjs';
import { envInit, sleep } from './lib/player.mjs';
import { bigMapRefusal, judgeWait, startBigMapWorld } from './lib/bigmap.mjs';
import { unexpectedConsoleErrors } from './lib/logs.mjs';
import { parseLine } from '../../web/lobby.js';

const PASSES = {
  // software GL: web/lobby.js bigMapBlock says 'gl', so the page keeps to its 64 MB build (no ram= in its HELLO)
  chromium: { stage: '4', worldArgs: ['--world-stages', '1,4', '--world-rotate', '150', '--world-vote', '20'],
    what: "Playwright's Chromium (software GL); the world rotates to stage 4 after 150 s" },
  // on the graphics card, but navigator.deviceMemory says 2 GB: bigMapBlock says 'memory'. The world never rotates, so once N1 leaves
  // the big fight ends and the next one stays on CENTRAL, on its stock version for P1 (wotm_net_server.cpp startMatch)
  firefox: { stage: '1', worldArgs: ['--world-stages', '1,4', '--world-rotate', '0'],
    what: "Playwright's Firefox, deviceMemory 2; N1 leaves and the next fight stays on CENTRAL" },
};
const USAGE = `usage: node tools/browser_mp_test/bigmap_wait.mjs --mods <folder> --browser chromium|firefox [--site <dist>] [--server <wotm_server>] [--out <folder>] [--json <file>]
  --mods     a mods folder with one mod whose levels/CENTRAL.json says "bigMap": true (CENTRAL, stage 1, is the world's big-map city)
  --browser  the page's browser, one of Playwright's own (never the installed Chrome):
${Object.entries(PASSES).map(([k, p]) => `               ${k.padEnd(9)} ${p.what}`).join('\n')}
  --site     a web_dist built with tools/build_web.sh --big (default <runtime>/web_dist)
  --server   the wotm_server to run (default native/net/build/wotm_server)
What runs: lib/bigmap.mjs startBigMapWorld (wotm_server --world on cities 1,4 with --bigmap-stages 1, 4 seats so few monsters, bots,
the 128 MB copy with the mods, N1 a native 128 MB thin player that starts the big-map fight), then P1, one headless muted page of the
--big site that the page's gate keeps to its 64 MB build, joins the world during that fight. It passes (lib/bigmap.mjs judgeWait) when:
  - the server puts P1 on the waiting list ("P1 can't play the fight on the big map of stage 1: waits for the next fight"), sends it a
    WORLD line with wait=bigmap, and gives it no seat; the page shows the waiting card, no refusal, and does not start its game;
  - P1 then plays the next fight by itself: its MATCH names the pass's stage and no bigmap=1, and the page draws its game's frames; on
    CENTRAL the copy logs the stock stage ("a big-map patch, and this match is not on the big map: the stock stage");
  - the page logs no unexpected console error (lib/logs.mjs unexpectedConsoleErrors).
A take-out as slow after its first frames is printed and passes: the check is the card and the join, not the browser's pace.
Prints the verdict and the result as JSON, writes --json. Run it under heavy-run; headless and muted.`;

function args() {
  const o = { site: '', mods: '', browser: '', out: '', json: '', server: '' };
  const a = process.argv.slice(2);
  for (let i = 0; i < a.length; i++) {
    const k = a[i], v = () => { if (i + 1 >= a.length) { console.error(USAGE); process.exit(2); } return a[++i]; };
    if (k === '-h' || k === '--help') { console.log(USAGE); process.exit(0); }
    else if (k === '--site') o.site = resolve(v());
    else if (k === '--server') o.server = resolve(v());
    else if (k === '--mods') o.mods = resolve(v());
    else if (k === '--browser') o.browser = v();
    else if (k === '--out') o.out = resolve(v());
    else if (k === '--json') o.json = resolve(v());
    else { console.error(`unknown option ${k}\n${USAGE}`); process.exit(2); }
  }
  if (!o.mods || !Object.hasOwn(PASSES, o.browser)) {
    console.error(USAGE);
    process.exit(2);
  }
  return o;
}

const o = args();
const pass = PASSES[o.browser];
const out = o.out || mkdtempSync(join(os.tmpdir(), 'bigmap-wait-'));
mkdirSync(out, { recursive: true });
const world = await startBigMapWorld({ mods: o.mods, site: o.site, server: o.server, out, worldArgs: [...pass.worldArgs, '--players', '4'] })
  .catch((e) => {
    console.error(e.message);
    process.exit(e.exitCode ?? 1);
  });
const { local, siteRefusals } = world;
const copyLog = () => (existsSync(join(out, 'copy-WRLD.log')) ? readFileSync(join(out, 'copy-WRLD.log'), 'utf8') : '');
const gameFrames = (text) => (text.match(/^[\d.]+s \[native\] frame \d+ redraws=/gm) ?? []).length;
async function until(what, cond, ms) {
  const end = Date.now() + ms;
  while (Date.now() < end) { if (await cond()) return true; await sleep(2000); }
  console.log(`  (gave up waiting for ${what})`);
  return false;
}

let browser;
const consoleErrors = [], lines = [];   // the lobby lines the server sent the page (WORLD, MATCH)
const result = { browser: o.browser, stage: pass.stage, wait: {}, next: {}, takenOut: 0 };
let failed = '';
try {
  if (!(await world.startNative())) throw new Error('N1 got no big-map fight');
  if (!(await until('the big-map fight', async () => /match with \d+ player\(s\) \([^)]*N1[^)]*\), stage 1,/.test(local.serverLog()), 180000)))
    throw new Error('N1 got no big-map fight on stage 1');
  const pw = await loadPlaywright();
  browser = o.browser === 'firefox' ? await launchFirefox(pw, {}) : (await launchBrowsers(pw, { n: 1, browser: 'chromium' }))[0];
  const context = await browser.newContext({ viewport: { width: 960, height: 540 } });
  await context.addInitScript(envInit, { WOTM_MUTE: '1' });
  if (o.browser === 'firefox')   // a computer that says it has 2 GB (Firefox says nothing of its own): the gate keeps it to 64 MB
    await context.addInitScript(() => Object.defineProperty(Navigator.prototype, 'deviceMemory', { get: () => 2, configurable: true }));
  const page = await context.newPage();
  page.on('console', (m) => { if (m.type() === 'error') consoleErrors.push({ text: m.text(), url: m.location().url ?? '' }); });
  page.on('pageerror', (e) => consoleErrors.push({ text: `uncaught: ${e?.message ?? e}`, url: page.url() }));
  page.on('websocket', (ws) => ws.on('framereceived', (f) => {
    for (const line of String(f.payload).split('\n')) if (/^(WORLD|MATCH) /.test(line)) lines.push(line);
  }));
  const log = async () => (await page.evaluate(() => (window.wotmLog || []).join('\n')).catch(() => '')) || '';
  const pageText = async () => (await page.evaluate(() => document.body.innerText).catch(() => '')) || '';
  await page.goto(`http://127.0.0.1:${local.webPort}/?world=1&server=ws://127.0.0.1:${local.wsPort}`, { timeout: 120000 });
  await page.fill('#name', 'P1');
  await page.locator('#joinWorld:not([hidden])').waitFor({ timeout: 90000 });
  result.block = await page.evaluate(() => window.wotmBigMapBlock ?? null);   // why the page keeps to its 64 MB build
  await page.selectOption('#monster', '5');
  await page.click('#joinWorld');
  const clickAt = Date.now();

  // 1. the wait: on the list, the card, no seat and no game
  const card = async () => (await pageText()).split('\n').find((l) => /You'll join the next fight\./.test(l)) ?? null;
  await until('the waiting card', async () => (await card()) !== null || bigMapRefusal(await pageText(), siteRefusals) !== null, 90000);
  await sleep(10000);   // the card holds and the page stays out of the fight
  const waitEnd = local.serverLog();
  Object.assign(result.wait, {
    logged: /P1 can't play the fight on the big map of stage 1: waits for the next fight/.test(waitEnd),
    seated: /P1 joins the fight in seat/.test(waitEnd),
    card: await card(),
    worldWait: lines.some((l) => /^WORLD /.test(l) && /\bwait=bigmap\b/.test(l)),
    refusal: bigMapRefusal(await pageText(), siteRefusals),
    gameFrames: gameFrames(await log()),
  });
  if (result.wait.refusal || !result.wait.logged) throw new Error('no wait');

  // 2. the big fight ends: N1 leaves (Firefox), or the world rotates (Chromium)
  if (o.browser === 'firefox') world.stopNative();
  const matchLine = () => lines.find((l) => { const p = parseLine(l); return p.cmd === 'MATCH' && p.fields.stage === pass.stage; })
    ?? lines.filter((l) => /^MATCH /.test(l)).at(-1) ?? null;
  const played = await until('P1 in the next fight', async () => matchLine() !== null && gameFrames(await log()) > 0, 360000);
  const m = matchLine();
  const fields = m ? parseLine(m).fields : {};
  Object.assign(result.next, {
    match: m,
    stage: fields.stage ?? null,
    bigmap: fields.bigmap === '1',
    copyStock: /\[levels\] [^\n]*CENTRAL\.JSON \([^)]*\): a big-map patch, and this match is not on the big map: the stock stage/.test(copyLog()),
    firstFrameS: played ? Number(((Date.now() - clickAt) / 1000).toFixed(1)) : null,
  });
  await sleep(20000);   // a while in the fight: a take-out as slow shows in the server's log
  writeFileSync(join(out, 'p1.log'), await log());
} catch (e) {
  if (e.message !== 'no wait') failed = e.message;
} finally {
  world.stopNative();
  await browser?.close().catch(() => {});
  await world.stop();
}
const server = local.serverLog();
result.takenOut = (server.match(/P1[^\n]*(taken out|could not keep up)/g) ?? []).length;
const unexpected = unexpectedConsoleErrors(consoleErrors, { localSite: `http://127.0.0.1:${local.webPort}/` });
result.consoleErrors = { count: unexpected.length, first: unexpected.slice(0, 3).map((e) => `${e.text} (${e.url})`) };
writeFileSync(join(out, 'p1-console.log'), consoleErrors.map((e) => `${e.text} (${e.url})`).join('\n') + '\n');
writeFileSync(join(out, 'p1-lines.log'), lines.join('\n') + '\n');
if (failed) result.error = failed;
const verdict = judgeWait(result, { stage: pass.stage });
result.ok = verdict.ok;
if (o.json) writeFileSync(o.json, JSON.stringify(result, null, 1));
console.log(`${verdict.ok ? 'PASS' : 'FAIL'} ${o.browser}: ${verdict.why}`);
if (result.takenOut) for (const l of server.split('\n').filter((l) => /P1[^\n]*(taken out|could not keep up)/.test(l))) console.log(`  take-out: ${l}`);
console.log(JSON.stringify(result));
console.log(`logs: ${out}`);
process.exit(verdict.ok ? 0 : 1);

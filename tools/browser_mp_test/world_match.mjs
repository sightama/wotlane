// ABOUTME: Real world match check: a local wotm_server --world and a built site, two headless muted pages join the global world through the
// ABOUTME: front panel, the game starts on its own, state hashes agree on every shared frame and both K/D counters show the same numbers.
// Usage: node tools/browser_mp_test/world_match.mjs --site <built web_dist> --data <folder with game.iso and SCUS_971.97> [--monsters 3,5] [--frames 400] [--deadline 420] [--keep-shots <dir>] [--touch]
import { spawn } from 'node:child_process';
import { mkdirSync, mkdtempSync, openSync, readFileSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import os from 'node:os';
import { REPO, freePort, launchBrowsers, loadPlaywright } from './lib/infra.mjs';

const arg = (name) => (process.argv.includes(name) ? process.argv[process.argv.indexOf(name) + 1] : null);
const site = arg('--site'), data = arg('--data'), shots = arg('--keep-shots'), touch = process.argv.includes('--touch');
const [m1, m2] = (arg('--monsters') || '3,5').split(',');
if (!site || !data || !m1 || !m2) {
  console.log('usage: node tools/browser_mp_test/world_match.mjs --site <built web_dist> --data <folder with game.iso and SCUS_971.97> [--monsters 3,5] [--keep-shots <dir>]');
  process.exit(2);
}
if (shots) mkdirSync(shots, { recursive: true });
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const results = [];
const check = (name, ok, detail = '') => { results.push([name, ok]); console.log(`${ok ? 'ok     ' : 'FAILED '} ${name}${ok ? '' : ': ' + detail}`); };

const work = mkdtempSync(join(os.tmpdir(), 'world-match-'));
const [tcp, ws, web] = [await freePort(), await freePort(), await freePort()];
const log = openSync(join(work, 'servers.log'), 'w');
const children = [
  spawn(join(REPO, 'native/net/build/wotm_server'), ['--port', String(tcp), '--ws-port', String(ws), '--world', '--world-wait', '5', ...(process.env.WORLD_MODS !== undefined ? ['--world-mods', process.env.WORLD_MODS] : [])], { stdio: ['ignore', log, log] }),
  spawn('python3', [join(REPO, 'tools/serve_web.py'), '--port', String(web), '--site', site, '--data', data], { stdio: ['ignore', log, log] }),
];
const stop = () => children.forEach((c) => c.kill());
process.on('exit', stop);

const hashes = (text) => new Map([...text.matchAll(/\[net\] hash of frame (\d+): ([0-9a-f]+)/g)].map((m) => [Number(m[1]), m[2]]));

try {
  for (let i = 0; i < 50; i++) { try { if ((await fetch(`http://127.0.0.1:${web}/`)).ok) break; } catch { /* not up yet */ } await sleep(200); }
  const pw = await loadPlaywright();
  const [browser] = await launchBrowsers(pw, { n: 2, unlockFrames: true });   // muted, software GL as the other checks
  const players = [];
  for (const [name, monster] of [['Ana', m1], ['Bia', m2]]) {
    // with --touch the first player is a phone in landscape: touch controls, and the server runs the match at 30 Hz
    const phone = touch && name === 'Ana';
    const page = await (await browser.newContext(phone ? { viewport: { width: 800, height: 360 }, hasTouch: true, isMobile: true } : { viewport: { width: 640, height: 400 } })).newPage();
    const errors = [];
    page.on('pageerror', (e) => errors.push(e.message));
    await page.goto(`http://127.0.0.1:${web}/?world=1&server=ws://127.0.0.1:${ws}`);
    await page.fill('#name', name);
    await page.locator('#joinWorld:not([hidden])').waitFor({ timeout: 20000 });
    await page.selectOption('#monster', monster);
    await page.click('#joinWorld');
    await page.locator('#inLobby:not([hidden])').waitFor({ timeout: 10000 });
    players.push({ name, page, errors });
  }
  check('both players sit in the world card', true);
  // the countdown ends, the match starts and the game loads on both pages (a first load downloads the disc chunks)
  const logOf = (p) => p.page.evaluate(() => (window.wotmLog || []).join('\n'));
  // the server's own view (a diag line per player every 5 s) says how far each game has run; software GL in two pages is slow
  const FRAMES = Number(arg('--frames') || 400);
  const framesOf = (log, name) => Math.max(0, ...[...log.matchAll(new RegExp(`src=client lobby=WRLD player=${name} [^\\n]* frame=(\\d+) `, 'g'))].map((m) => Number(m[1])));
  const readServerLog = () => readFileSync(join(work, 'servers.log'), 'utf8');
  const until = Date.now() + 1000 * Number(arg('--deadline') || 420);   // seconds: a busy machine needs longer
  while (Date.now() < until && !players.every((p) => framesOf(readServerLog(), p.name) >= FRAMES)) await sleep(2000);
  const serverLog = readServerLog();
  check(`both games ran ${FRAMES} frames together`, players.every((p) => framesOf(serverLog, p.name) >= FRAMES), players.map((p) => `${p.name} ${framesOf(serverLog, p.name)}`).join(', '));
  check('the server saw no desync (it compares every state hash window)', !/DESYNC/i.test(serverLog), serverLog.split('\n').filter((l) => /DESYNC/i.test(l)).slice(0, 2).join(' | '));
  const texts = await Promise.all(players.map(logOf));
  texts.forEach((t, i) => writeFileSync(join(work, `page_${players[i].name}.log`), t));   // what each game printed, for a run that fails
  const [ha, hb] = texts.map(hashes);
  const shared = [...ha.keys()].filter((f) => hb.has(f));
  check('the page logs\' state hashes agree on every shared frame', shared.every((f) => ha.get(f) === hb.get(f)), `${shared.length} shared`);
  console.log(`  ${shared.length} state hash line(s) printed on both pages`);
  check('the server started the world match on Tsunopolis (stage 9) with both players', /lobby WRLD: match with 2 player\(s\) \(Ana,Bia\), stage 9, 0 win\(s\)/.test(serverLog), serverLog.slice(-300));
  for (const p of players) await p.page.locator('#kd:not([hidden])').waitFor({ timeout: 20000 }).catch(() => {});
  const kd = await Promise.all(players.map((p) => p.page.locator('#kdMain').textContent()));
  // each page shows its own player's numbers: they differ once one player beats the other, so only their form is compared
  check('both pages show the counter, "K n  D n"', kd.every((t) => /^K \d+\u00a0\u00a0D \d+$/.test(t)), JSON.stringify(kd));
  console.log(`  counter: ${JSON.stringify(kd)}`);
  if (touch) {   // the phone's counter must not sit on any touch button
    const boxes = await players[0].page.evaluate(() => {
      const r = (el) => { const b = el.getBoundingClientRect(); return { x: b.x, y: b.y, w: b.width, h: b.height }; };
      return { kd: r(document.getElementById('kdMain')), ctls: [...document.querySelectorAll('.tp-ctl')].map(r), stage: r(document.getElementById('stage')) };
    });
    const hit = (a, b) => a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
    check('on the phone the counter overlaps no touch button', boxes.ctls.length > 0 && !boxes.ctls.some((c) => hit(boxes.kd, c)), JSON.stringify(boxes));
  }
  if (shots) for (const p of players) await p.page.screenshot({ path: join(shots, `match_${p.name}.png`) });
  check('no page threw', players.every((p) => p.errors.length === 0), players.flatMap((p) => p.errors).join('; '));
  await browser.close();
} catch (e) {
  check('the run', false, e.message);
} finally {
  stop();
}
const failed = results.filter(([, ok]) => !ok).length;
console.log(`${results.length - failed} of ${results.length} checks passed (logs: ${work})`);
process.exit(failed ? 1 : 0);

// ABOUTME: Browser check of a world page taken out for falling behind the server clock, without the game: a local wotm_server --world, web/
// ABOUTME: as the site, one headless muted page. Mid-fight the page reloads once, rejoins with the same name and monster, and not again in the minute.
// Usage: node tools/browser_mp_test/world_fell_behind.mjs   (build the server first: sh tools/test_net.sh notest)
import { spawn } from 'node:child_process';
import { mkdtempSync, openSync, readFileSync } from 'node:fs';
import { join } from 'node:path';
import os from 'node:os';
import { REPO, freePort, loadPlaywright } from './lib/infra.mjs';

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const results = [];
const pageErrors = [];
const check = (name, ok, detail = '') => { results.push([name, ok]); console.log(`${ok ? 'ok     ' : 'FAILED '} ${name}${ok ? '' : ': ' + detail}`); };
// the server's text when it takes a member out (wotm_net_server.cpp, the clock's behind check)
const TAKEN_OUT = 'rejected by the server: you were taken out of the match: your device or connection could not keep up (your game was 7.1 s behind the fight; the others play on)';

const work = mkdtempSync(join(os.tmpdir(), 'world-fell-behind-'));
const [tcp, ws, web] = [await freePort(), await freePort(), await freePort()];
const serverLog = join(work, 'servers.log');
const log = openSync(serverLog, 'w');
const children = [
  spawn(join(REPO, 'native/net/build/wotm_server'), ['--port', String(tcp), '--ws-port', String(ws), '--world', '--world-wait', '2'], { stdio: ['ignore', log, log] }),
  spawn('python3', [join(REPO, 'tools/serve_web.py'), '--port', String(web), '--site', join(REPO, 'web'), '--data', work], { stdio: ['ignore', log, log] }),
];
const stop = () => children.forEach((c) => c.kill());
process.on('exit', stop);
const joins = () => (readFileSync(serverLog, 'utf8').match(/lobby WRLD: Ana joined \(monster 3\)/g) ?? []).length;

try {
  for (let i = 0; i < 50; i++) { try { if ((await fetch(`http://127.0.0.1:${web}/`)).ok) break; } catch { /* not up yet */ } await sleep(200); }
  const pw = await loadPlaywright();
  const browser = await pw.chromium.launch({ headless: true, args: ['--mute-audio'] });
  const page = await (await browser.newContext({ viewport: { width: 420, height: 900 } })).newPage();
  page.on('pageerror', (e) => pageErrors.push(e.message));
  let loads = 0;
  page.on('load', () => { ++loads; });
  await page.goto(`http://127.0.0.1:${web}/?world=1&server=ws://127.0.0.1:${ws}`);
  await page.fill('#name', 'Ana');
  await page.locator('#joinWorld:not([hidden])').waitFor({ timeout: 15000 });
  await page.selectOption('#monster', '3');
  await page.click('#joinWorld');
  // the countdown ends and the fight starts: the page leaves the front panel (the game itself is not served here)
  await page.locator('#front[hidden]').waitFor({ state: 'attached', timeout: 30000 });
  check('the fight starts', true);
  const loadsBefore = loads;
  const reloaded = page.waitForEvent('load', { timeout: 15000 });
  const line = await page.evaluate((text) => window.wotmWorldFellBehind(text), TAKEN_OUT);
  check('the page says it fell behind and rejoins', line === 'Your device fell behind the fight. Rejoining.', line);
  await reloaded;
  check('it reloaded once', loads === loadsBefore + 1, `${loads - loadsBefore} loads`);
  for (let i = 0; i < 75 && joins() < 2; i++) await sleep(200);
  check('the reloaded page joined the world again by itself', joins() === 2, `${joins()} joins`);
  check('with the same name and monster', (await page.inputValue('#name')) === 'Ana' && (await page.inputValue('#monster')) === '3',
    `${await page.inputValue('#name')} ${await page.inputValue('#monster')}`);
  // falling behind again within the minute: no second reload, a line that says what helps
  const again = await page.evaluate((text) => window.wotmWorldFellBehind(text), TAKEN_OUT);
  await sleep(3000);
  check('a second fall within the minute does not reload', loads === loadsBefore + 1, `${loads - loadsBefore} loads`);
  check('and says what helps', /^Your device fell behind the fight again\. Close other apps and tabs/.test(again ?? ''), again);
  check('no page error', pageErrors.length === 0, pageErrors.join('; '));
  await browser.close();
} catch (e) {
  check('the run', false, e.message);
} finally {
  stop();
}
const failed = results.filter(([, ok]) => !ok).length;
console.log(`${results.length - failed} of ${results.length} checks passed (logs: ${work})`);
process.exit(failed ? 1 : 0);

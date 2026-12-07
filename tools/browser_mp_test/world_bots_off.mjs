// ABOUTME: Browser check for the global world's Bots on/off toggle and restart-on-join flow, without the game: a local wotm_server --world
// ABOUTME: and web/ served as the site, headless and muted. Checks starter-only button, handover, Bots off status and mid-fight restart.
// Usage: node tools/browser_mp_test/world_bots_off.mjs   (build the server first: cmake --build native/net/build --target wotm_server)
import { spawn } from 'node:child_process';
import { mkdtempSync, openSync } from 'node:fs';
import { join } from 'node:path';
import os from 'node:os';
import { REPO, freePort, loadPlaywright } from './lib/infra.mjs';

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const results = [];
const pageErrors = [];
const check = (name, ok, detail = '') => { results.push([name, ok]); console.log(`${ok ? 'ok     ' : 'FAILED '} ${name}${ok ? '' : ': ' + detail}`); };

const work = mkdtempSync(join(os.tmpdir(), 'world-bots-off-'));
const [tcp, ws, web] = [await freePort(), await freePort(), await freePort()];
const log = openSync(join(work, 'servers.log'), 'w');
const children = [
  spawn(join(REPO, 'native/net/build/wotm_server'), ['--port', String(tcp), '--ws-port', String(ws), '--world', '--world-wait', '4'], { stdio: ['ignore', log, log] }),
  spawn('python3', [join(REPO, 'tools/serve_web.py'), '--port', String(web), '--site', join(REPO, 'web'), '--data', work], { stdio: ['ignore', log, log] }),
];
const stop = () => children.forEach((c) => c.kill());
process.on('exit', stop);

try {
  for (let i = 0; i < 50; i++) { try { if ((await fetch(`http://127.0.0.1:${web}/`)).ok) break; } catch { /* not up yet */ } await sleep(200); }
  const pw = await loadPlaywright();
  const browser = await pw.chromium.launch({ headless: true, args: ['--mute-audio'] });
  const open = async (name) => {
    const page = await (await browser.newContext({ viewport: { width: 420, height: 900 } })).newPage();
    page.on('pageerror', (e) => pageErrors.push(`${name}: ${e.message}`));
    await page.goto(`http://127.0.0.1:${web}/?world=1&server=ws://127.0.0.1:${ws}`);
    await page.fill('#name', name);
    return page;
  };

  // Ana starts the countdown and sees the Bots button
  const a = await open('Ana');
  await a.locator('#joinWorld:not([hidden])').waitFor({ timeout: 15000 });
  await a.selectOption('#monster', '3');
  await a.click('#joinWorld');
  await a.locator('#worldBots:not([hidden])').waitFor({ timeout: 10000 });
  check('countdown starter sees Bots: on button', (await a.locator('#worldBots').textContent()) === 'Bots: on' &&
    (await a.locator('#worldBots').getAttribute('aria-pressed')) === 'true');

  // Bia joins second and Wes watches: neither sees the Bots button
  const b = await open('Bia');
  await b.locator('#joinWorld:not([hidden])').waitFor({ timeout: 15000 });
  await b.selectOption('#monster', '5');
  await b.click('#joinWorld');
  await b.locator('#inLobby:not([hidden])').waitFor({ timeout: 10000 });
  await b.waitForFunction(() => /2 of 8 seated/.test(document.getElementById('frontMsg').textContent), null, { timeout: 5000 });
  check('second fighter does not see the Bots button', await b.locator('#worldBots').isHidden());

  const w = await open('Wes');
  await w.locator('#watchWorld:not([hidden])').waitFor({ timeout: 15000 });
  await w.click('#watchWorld');
  await w.locator('#inLobby:not([hidden])').waitFor({ timeout: 10000 });
  check('watcher does not see the Bots button', await w.locator('#worldBots').isHidden());

  // Ana turns bots off: Ana's button switches and Bia + Wes see "Bots off."
  await a.click('#worldBots');
  await a.waitForFunction(() => document.getElementById('worldBots').textContent === 'Bots: off', null, { timeout: 5000 });
  check('starter button switches to Bots: off', (await a.locator('#worldBots').getAttribute('aria-pressed')) === 'false');
  await b.waitForFunction(() => /Bots off\./.test(document.getElementById('frontMsg').textContent), null, { timeout: 5000 });
  await w.waitForFunction(() => /Bots off\./.test(document.getElementById('frontMsg').textContent), null, { timeout: 5000 });
  check('other fighter and watcher see Bots off in the status line', true);

  // Ana leaves: starter control hands over to Bia while keeping Bots off
  await a.click('#leave');
  await b.locator('#worldBots:not([hidden])').waitFor({ timeout: 5000 });
  check('starter handover shows Bots: off button to next fighter', (await b.locator('#worldBots').textContent()) === 'Bots: off');

  // countdown finishes: Bia enters the bots-off fight (the game itself is not served here, so #front hides)
  await b.locator('#front[hidden]').waitFor({ state: 'attached', timeout: 15000 });
  check('bots-off fight starts when countdown ends', true);

  // Cy arrives mid-fight, sees the restart warning, clicks Join: the bots-off fight restarts in the same city with bots locked off
  const c = await open('Cy');
  await c.waitForFunction(() => /1 of 8 fighting \(bots off\)\. Joining restarts the fight with you\./.test(document.getElementById('worldStatus').textContent), null, { timeout: 10000 });
  check('front panel warns that joining a bots-off fight restarts it', true);
  await c.selectOption('#monster', '1');
  await c.click('#joinWorld');
  await c.locator('#inLobby:not([hidden])').waitFor({ timeout: 10000 });
  await c.waitForFunction(() => /Bots off\./.test(document.getElementById('frontMsg').textContent), null, { timeout: 5000 });
  check('mid-fight joiner sees Bots off and cannot toggle bots back on', await c.locator('#worldBots').isHidden());

  // Bia's page reloads automatically (storeWorldRejoin) and rejoins Cy in the waiting card
  await b.waitForFunction(() => !document.getElementById('inLobby').hidden && /2 of 8 seated\. Bots off\./.test(document.getElementById('frontMsg').textContent), null, { timeout: 20000 });
  check('existing player reloads and rejoins the restarted bots-off countdown', await b.locator('#worldBots').isHidden());

  check('no page threw', pageErrors.length === 0, pageErrors.join('; '));
  await browser.close();
} catch (e) {
  check('the run', false, e.message);
} finally {
  stop();
}
const failed = results.filter(([, ok]) => !ok).length;
console.log(`\n${results.length - failed} passed, ${failed} failed`);
process.exit(failed ? 1 : 0);

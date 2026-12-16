// ABOUTME: Browser check for the global world's bots (off by default, Enable bots for the countdown starter) and restart-on-join flow,
// ABOUTME: without the game: local wotm_server --world and web/ served as the site, headless and muted. Reads the pages' MATCH lines.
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
// a second world, on the server's defaults too, for the fight whose starter enables bots
const [tcp2, ws2] = [await freePort(), await freePort()];
const server = (port, wsPort) => spawn(join(REPO, 'native/net/build/wotm_server'), ['--port', String(port), '--ws-port', String(wsPort), '--world', '--world-wait', '4'], { stdio: ['ignore', log, log] });
const children = [
  server(tcp, ws),
  server(tcp2, ws2),
  spawn('python3', [join(REPO, 'tools/serve_web.py'), '--port', String(web), '--site', join(REPO, 'web'), '--data', work], { stdio: ['ignore', log, log] }),
];
const stop = () => children.forEach((c) => c.kill());
process.on('exit', stop);

try {
  for (let i = 0; i < 50; i++) { try { if ((await fetch(`http://127.0.0.1:${web}/`)).ok) break; } catch { /* not up yet */ } await sleep(200); }
  const pw = await loadPlaywright();
  const browser = await pw.chromium.launch({ headless: true, args: ['--mute-audio'] });
  // each page's MATCH lines from the lobby server, as key=value fields: what the page hands the game (players, bots)
  const matches = new Map();
  const open = async (name, wsPort = ws) => {
    const page = await (await browser.newContext({ viewport: { width: 420, height: 900 } })).newPage();
    page.on('pageerror', (e) => pageErrors.push(`${name}: ${e.message}`));
    matches.set(name, []);
    page.on('websocket', (sock) => sock.on('framereceived', ({ payload }) => {
      for (const line of String(payload).split('\n'))
        if (line.startsWith('MATCH ')) matches.get(name).push(Object.fromEntries(line.split(' ').slice(1).filter((f) => f.includes('=')).map((f) => f.split('='))));
    }));
    await page.goto(`http://127.0.0.1:${web}/?world=1&server=ws://127.0.0.1:${wsPort}`);
    await page.fill('#name', name);
    return page;
  };
  const matchOf = async (name) => {
    for (let i = 0; i < 100 && matches.get(name).length === 0; i++) await sleep(100);
    return matches.get(name).at(-1);
  };

  // Ana starts the countdown in a world with no bots and is offered Enable bots
  const a = await open('Ana');
  await a.locator('#joinWorld:not([hidden])').waitFor({ timeout: 15000 });
  await a.selectOption('#monster', '3');
  await a.click('#joinWorld');
  await a.locator('#worldBots:not([hidden])').waitFor({ timeout: 10000 });
  check('countdown starter sees the Enable bots button', (await a.locator('#worldBots').textContent()) === 'Enable bots');
  check('a fresh join says Bots off', /Bots off\./.test(await a.locator('#frontMsg').textContent()));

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

  await b.waitForFunction(() => /Bots off\./.test(document.getElementById('frontMsg').textContent), null, { timeout: 5000 });
  await w.waitForFunction(() => /Bots off\./.test(document.getElementById('frontMsg').textContent), null, { timeout: 5000 });
  check('other fighter and watcher see Bots off in the status line', true);

  // Ana enables bots: her button offers Disable bots and Bots off goes from Bia's line; then she disables them again
  await a.click('#worldBots');
  await a.waitForFunction(() => document.getElementById('worldBots').textContent === 'Disable bots', null, { timeout: 5000 });
  await b.waitForFunction(() => !/Bots off\./.test(document.getElementById('frontMsg').textContent), null, { timeout: 5000 });
  check('Enable bots turns bots on for everyone in the countdown', true);
  await a.click('#worldBots');
  await a.waitForFunction(() => document.getElementById('worldBots').textContent === 'Enable bots', null, { timeout: 5000 });
  await b.waitForFunction(() => /Bots off\./.test(document.getElementById('frontMsg').textContent), null, { timeout: 5000 });
  check('Disable bots turns them back off', true);

  // Ana leaves: starter control hands over to Bia while keeping bots off
  await a.click('#leave');
  await b.locator('#worldBots:not([hidden])').waitFor({ timeout: 5000 });
  check('starter handover shows the Enable bots button to next fighter', (await b.locator('#worldBots').textContent()) === 'Enable bots');

  // countdown finishes: Bia enters the fight with no bots (the game itself is not served here, so #front hides)
  await b.locator('#front[hidden]').waitFor({ state: 'attached', timeout: 15000 });
  const quiet = await matchOf('Bia');
  check('the fight nobody enabled bots in seats only Bia', quiet?.players === '1' && !('bots' in quiet), JSON.stringify(quiet));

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

  // in the second world, Dee enables bots before the countdown ends: the fight fills its other seats with bots
  const d = await open('Dee', ws2);
  await d.locator('#joinWorld:not([hidden])').waitFor({ timeout: 15000 });
  await d.selectOption('#monster', '7');
  await d.click('#joinWorld');
  await d.locator('#worldBots:not([hidden])').waitFor({ timeout: 10000 });
  await d.click('#worldBots');
  await d.waitForFunction(() => document.getElementById('worldBots').textContent === 'Disable bots', null, { timeout: 5000 });
  await d.locator('#front[hidden]').waitFor({ state: 'attached', timeout: 15000 });
  const busy = await matchOf('Dee');
  check('enabling bots seats bots in the other seats', busy?.players === '8' && busy?.bots === '1,2,3,4,5,6,7', JSON.stringify(busy));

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

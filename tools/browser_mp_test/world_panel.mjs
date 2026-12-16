// ABOUTME: Front panel check for the global world, without the game: a local wotm_server --world and web/ served as the site, three headless
// ABOUTME: muted pages. Checks the Join global world button, the waiting card, the free species, the K/D counter and a mid-fight join (no bots: restart).
// Usage: node tools/browser_mp_test/world_panel.mjs [--keep-shots <dir>]   (build the server first: sh tools/test_net.sh notest)
import { spawn } from 'node:child_process';
import { mkdtempSync, mkdirSync, openSync } from 'node:fs';
import { join } from 'node:path';
import os from 'node:os';
import { REPO, freePort, loadPlaywright } from './lib/infra.mjs';

const shots = process.argv.includes('--keep-shots') ? process.argv[process.argv.indexOf('--keep-shots') + 1] : null;
if (shots) mkdirSync(shots, { recursive: true });
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const results = [];
const pageErrors = [];
const check = (name, ok, detail = '') => { results.push([name, ok]); console.log(`${ok ? 'ok     ' : 'FAILED '} ${name}${ok ? '' : ': ' + detail}`); };

const work = mkdtempSync(join(os.tmpdir(), 'world-panel-'));
const [tcp, ws, web] = [await freePort(), await freePort(), await freePort()];
const [tcpBots, wsBots] = [await freePort(), await freePort()];   // a second world that seats bots (--world-bots)
const log = openSync(join(work, 'servers.log'), 'w');
const children = [
  spawn(join(REPO, 'native/net/build/wotm_server'), ['--port', String(tcp), '--ws-port', String(ws), '--world', '--world-wait', '60'], { stdio: ['ignore', log, log] }),
  spawn(join(REPO, 'native/net/build/wotm_server'), ['--port', String(tcpBots), '--ws-port', String(wsBots), '--world', '--world-bots', '--world-wait', '3'], { stdio: ['ignore', log, log] }),
  spawn('python3', [join(REPO, 'tools/serve_web.py'), '--port', String(web), '--site', join(REPO, 'web'), '--data', work], { stdio: ['ignore', log, log] }),
];
const stop = () => children.forEach((c) => c.kill());
process.on('exit', stop);

try {
  for (let i = 0; i < 50; i++) { try { if ((await fetch(`http://127.0.0.1:${web}/`)).ok) break; } catch { /* not up yet */ } await sleep(200); }
  const pw = await loadPlaywright();
  const browser = await pw.chromium.launch({ headless: true, args: ['--mute-audio'] });
  const open = async (name, wsPort = ws) => {
    const page = await (await browser.newContext({ viewport: { width: 420, height: 900 } })).newPage();
    page.on('pageerror', (e) => pageErrors.push(`${name}: ${e.message}`));
    await page.goto(`http://127.0.0.1:${web}/?world=1&server=ws://127.0.0.1:${wsPort}`);
    await page.fill('#name', name);
    return page;
  };
  const text = (page, sel) => page.locator(sel).innerText();
  const shot = (page, name) => shots && page.screenshot({ path: join(shots, name + '.png') });

  // a visitor with ?world=0 never sees the button, even though the server lists the world
  const visitor = await (await browser.newContext({ viewport: { width: 420, height: 900 } })).newPage();
  await visitor.goto(`http://127.0.0.1:${web}/?world=0&server=ws://127.0.0.1:${ws}`);
  await visitor.waitForFunction(() => !/Looking for open lobbies/.test(document.getElementById('lobbies').textContent), null, { timeout: 15000 });
  check('a visitor with ?world=0 does not see the world button', await visitor.locator('#joinWorld').isHidden() && await visitor.locator('#worldStatus').isHidden());
  const a = await open('Ana');
  await a.locator('#joinWorld:not([hidden])').waitFor({ timeout: 15000 });
  check('the button shows once the server lists the world', true);
  check('an empty world invites the first player', (await text(a, '#worldStatus')) === 'Empty. Be the first in.', await text(a, '#worldStatus'));
  await a.selectOption('#monster', '3');
  await a.click('#joinWorld');
  await a.locator('#inLobby:not([hidden])').waitFor({ timeout: 10000 });
  check('the waiting card replaces the lobby view', (await a.locator('#codeLabel').textContent()) === 'Global world' && await a.locator('#start').isHidden() && await a.locator('#chat').isHidden());
  await a.waitForFunction(() => /fight starts in \d+ s/.test(document.getElementById('frontMsg').textContent), null, { timeout: 5000 });
  check('the card counts down to the fight', true);
  await shot(a, 'card');

  const b = await open('Bia');
  await b.waitForFunction(() => /1 of 8 waiting/.test(document.getElementById('worldStatus').textContent), null, { timeout: 8000 });
  check('a second page sees the world waiting with one in it', true);
  await b.selectOption('#monster', '3');
  await b.click('#joinWorld');
  await b.locator('#inLobby:not([hidden])').waitFor({ timeout: 10000 });
  const bOpt3Disabled = await b.evaluate(() => [...document.getElementById('monster').options].find((o) => o.value === '3')?.disabled);
  check('a second player can pick the same species and it stays enabled', !bOpt3Disabled);
  for (const name of ['Cy', 'Dan']) {
    const p = await open(name);
    await p.locator('#joinWorld:not([hidden])').waitFor({ timeout: 15000 });
    await p.selectOption('#monster', '3');
    await p.click('#joinWorld');
    await p.locator('#inLobby:not([hidden])').waitFor({ timeout: 10000 });
  }
  const e = await open('Eva');
  await e.locator('#joinWorld:not([hidden])').waitFor({ timeout: 15000 });
  await e.selectOption('#monster', '5');
  await e.click('#joinWorld');
  await e.locator('#inLobby:not([hidden])').waitFor({ timeout: 10000 });
  await e.waitForFunction(() => [...document.getElementById('monster').options].find((o) => o.value === '3')?.disabled, null, { timeout: 5000 });
  const bStillFree = await b.evaluate(() => ![...document.getElementById('monster').options].find((o) => o.value === '3')?.disabled);
  check('once four others have a species it is greyed out for a fifth player, not for the four', bStillFree);
  await shot(e, 'card_second');

  // the countdown ends and the fight starts: the pages leave the front panel (the game itself is not served here)
  await a.locator('#front[hidden]').waitFor({ state: 'attached', timeout: 90000 });
  check('the fight starts on its own when the countdown ends', true);

  // the kills and deaths counter on a phone-width stage, fed a made-up score through the page's own mount (the game is not served here)
  await a.evaluate(() => {
    const cells = new Array(54).fill(0);
    // two seats counted (21), deaths from 22 and kills from 38 (web/kd_overlay.js): Togera 3 kills, 1 death; Preytor 1 kill, 0 deaths
    Object.assign(cells, { 0: 1, 1: 2, 5: 3, 6: 0, 7: 5, 8: 0, 21: 2, 22: 1, 23: 0, 38: 3, 39: 1 });
    document.getElementById('stage').inert = false;
    window.wotmKd.mountKd({ doc: document, cell: (i) => cells[i], names: ['Ana', 'Bia'], you: 0, setTimer: (f) => setInterval(f, 50), clearTimer: clearInterval });
  });
  await a.locator('#kd:not([hidden])').waitFor({ timeout: 5000 });
  check('the counter reads K 3  D 1', (await a.locator('#kdMain').textContent()) === 'K 3  D 1', await a.locator('#kdMain').textContent());
  const box = await a.locator('#kdMain').boundingBox();
  const fontPx = parseFloat(await a.locator('#kdMain').evaluate((el) => getComputedStyle(el).fontSize));
  // the page's --target is 24 px for a mouse and 44 px for touch (this headless page has a mouse)
  check('the counter is large type in a target inside the screen', box && box.height >= 24 && box.x >= 0 && box.x + box.width <= 420 && fontPx >= 20, `${JSON.stringify(box)} font ${fontPx}px`);
  await a.locator('#kdMain').click();
  check('a tap opens the standings, best first', (await a.locator('#kdList li').allTextContents()).join('|') === '1. Ana  K 3  D 1|2. Bia  K 1  D 0' &&
    (await a.locator('#kdMain').getAttribute('aria-expanded')) === 'true');
  await shot(a, 'kd');

  // nobody enabled bots, so the fight seats only the five humans and a sixth page's join restarts it with them
  const c = await open('Caio');
  await c.waitForFunction(() => /fighting/.test(document.getElementById('worldStatus').textContent), null, { timeout: 8000 });
  check('a page that arrives mid-fight is told joining restarts the no-bots fight',
    (await text(c, '#worldStatus')) === '5 of 8 fighting (bots off). Joining restarts the fight with you.', await text(c, '#worldStatus'));
  await c.selectOption('#monster', '1');
  await c.click('#joinWorld');
  await c.locator('#inLobby:not([hidden])').waitFor({ timeout: 10000 });
  await c.waitForFunction(() => /Bots off\./.test(document.getElementById('frontMsg').textContent), null, { timeout: 5000 });
  check('and its click puts it in the restarted fight\'s waiting card', true);
  await shot(c, 'busy');
  // in the world with bots, a fight of one fills its other seats with bots; a visitor still sees seats free, not a full world
  const f = await open('Fay', wsBots);
  await f.locator('#joinWorld:not([hidden])').waitFor({ timeout: 15000 });
  await f.selectOption('#monster', '7');
  await f.click('#joinWorld');
  await f.locator('#front[hidden]').waitFor({ state: 'attached', timeout: 20000 });
  const g = await open('Gus', wsBots);
  await g.waitForFunction(() => /fighting/.test(document.getElementById('worldStatus').textContent), null, { timeout: 8000 });
  check('a bots-on fight of one is listed with its bot seats free',
    (await text(g, '#worldStatus')) === '1 of 8 fighting. A fight is on: join takes a free seat.', await text(g, '#worldStatus'));

  check('no page threw', pageErrors.length === 0, pageErrors.join('; '));
  await browser.close();
} catch (e) {
  check('the run', false, e.message);
} finally {
  stop();
}
const failed = results.filter(([, ok]) => !ok).length;
console.log(`${results.length - failed} of ${results.length} checks passed (logs: ${work})`);
process.exit(failed ? 1 : 0);

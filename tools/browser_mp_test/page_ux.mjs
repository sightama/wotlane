// ABOUTME: Front panel and stage check for the master volume slider (web/volume.js) and the mouse capture hint (web/mouse_hint.js) on web/
// ABOUTME: served as the site, without the game: one headless muted page. Checks the Settings slider, the bar slider, the storage, the gain and the hint texts.
// Usage: node tools/browser_mp_test/page_ux.mjs [--keep-shots <dir>] [--headed]   (headless Chromium refuses the pointer lock, so the
// granted path, the Esc hint and the release, is checked only with --headed: a short visible window)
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

const work = mkdtempSync(join(os.tmpdir(), 'page-ux-'));
const web = await freePort();
const log = openSync(join(work, 'servers.log'), 'w');
const server = spawn('python3', [join(REPO, 'tools/serve_web.py'), '--port', String(web), '--site', join(REPO, 'web'), '--data', work], { stdio: ['ignore', log, log] });
process.on('exit', () => server.kill());

try {
  for (let i = 0; i < 50; i++) { try { if ((await fetch(`http://127.0.0.1:${web}/`)).ok) break; } catch { /* not up yet */ } await sleep(200); }
  const pw = await loadPlaywright();
  const browser = await pw.chromium.launch({ headless: !process.argv.includes('--headed'), args: ['--mute-audio'] });
  const context = await browser.newContext({ viewport: { width: 1280, height: 720 } });
  const page = await context.newPage();
  page.on('pageerror', (e) => pageErrors.push(e.message));
  const shot = (name) => shots && page.screenshot({ path: join(shots, name + '.png') });
  const stored = () => page.evaluate(() => localStorage.getItem('wotlane.volume'));
  // a context made now: its destination is the page's master gain
  const gainOfNewContext = () => page.evaluate(() => { const c = new AudioContext(); window.keptCtx ??= c; const g = c.destination.gain?.value; return g; });
  const value = (sel) => page.locator(sel).inputValue();

  await page.goto(`http://127.0.0.1:${web}/`);
  await page.locator('#openSettings:not([hidden])').waitFor({ timeout: 15000 });
  await page.click('#openSettings');
  await page.click('#tab-game');
  await page.locator('#opt_VOLUME').waitFor({ timeout: 5000 });
  check('the Game tab has the master volume slider at 100%', (await value('#opt_VOLUME')) === '100' && (await page.locator('#opt_VOLUME + output').innerText()) === '100%');
  check('a fresh page has no remembered volume and a unity gain', (await stored()) === null && (await gainOfNewContext()) === 1);
  await page.locator('#opt_VOLUME').fill('40');
  check('moving the Settings slider remembers 40 and shows 40%', (await stored()) === '40' && (await page.locator('#opt_VOLUME + output').innerText()) === '40%', `stored ${await stored()}`);
  check('the bar slider follows', (await value('#volume')) === '40', await value('#volume'));
  check('a context made now plays through a gain at 0.4', Math.abs((await gainOfNewContext()) - 0.4) < 1e-6, String(await gainOfNewContext()));
  check('the context made before the change follows too', Math.abs((await page.evaluate(() => window.keptCtx.destination.gain.value)) - 0.4) < 1e-6);
  await shot('settings-volume');

  await page.reload();
  await page.locator('#openSettings:not([hidden])').waitFor({ timeout: 15000 });
  check('after a reload the bar slider reads the remembered 40', (await value('#volume')) === '40', await value('#volume'));
  await page.click('#openSettings');
  await page.click('#tab-game');
  check('and so does the Settings slider', (await value('#opt_VOLUME')) === '40', await value('#opt_VOLUME'));
  check('a context on the reloaded page starts at 0.4', Math.abs((await gainOfNewContext()) - 0.4) < 1e-6);
  await page.click('#closeSettings');

  // the stage as during a game (the front panel gone): the bar's slider mutes
  await page.evaluate(() => { document.getElementById('front').hidden = true; document.getElementById('stage').inert = false; });
  await page.locator('#volume').fill('0');
  check('the bar slider at 0 mutes: stored 0, gain 0', (await stored()) === '0' && (await page.evaluate(() => window.keptCtx.destination.gain.value)) === 0);
  await shot('bar-volume');

  // the mouse hint, as boot.js installs it when the game starts; a click on the canvas asks for the pointer as the game's GLFW does
  await page.evaluate(() => {
    const canvas = document.getElementById('canvas');
    window.wotmInstallMouseHint({ win: window, canvas });
    canvas.addEventListener('click', () => {
      canvas.requestPointerLock();
      // the raw request too, for its reason when the browser refuses (the page's own guard, web/support.js, drops it)
      Promise.resolve(HTMLElement.prototype.requestPointerLock.call(canvas)).catch((e) => { window.lockRefusal = String(e); });
    }, { once: true });
  });
  await page.bringToFront();
  await page.click('#canvas', { position: { x: 400, y: 300 } });
  await sleep(700);   // past TAKE_MS: a granted lock shows the Esc hint, a refused one the click hint
  const hint = await page.locator('#mouseHint').evaluate((el) => ({ hidden: el.hidden, text: el.textContent }));
  const locked = await page.evaluate(() => document.pointerLockElement?.id === 'canvas');
  if (!locked) console.log('pointer lock refused: ' + (await page.evaluate(() => window.lockRefusal ?? 'no reason given')));
  const expected = locked ? 'Esc releases the mouse' : 'Click the game to capture the mouse. Esc releases it.';
  check(`after the game asks for the pointer (${locked ? 'granted' : 'refused by this browser'}) the hint shows "${expected}"`, !hint.hidden && hint.text === expected, JSON.stringify(hint));
  await shot('mouse-hint-' + (locked ? 'locked' : 'unlocked'));
  if (locked) {
    // Esc is the browser's own gesture, out of a synthetic key event's reach: the raw exit, past the page's wrapper, is what it does
    await page.evaluate(() => Document.prototype.exitPointerLock.call(document));
    const released = await page.waitForFunction(() => document.pointerLockElement === null, null, { timeout: 3000 }).then(() => true, () => false);
    await sleep(100);
    check('the browser released the pointer', released);
    const after = await page.locator('#mouseHint').evaluate((el) => ({ hidden: el.hidden, text: el.textContent }));
    check('the pointer released by the browser (Esc) leaves the hint saying to click the game', !after.hidden && after.text === 'Click the game to capture the mouse. Esc releases it.', JSON.stringify(after));
    await shot('mouse-hint-unlocked');
  }
  await sleep(4200);
  check('the hint goes away after a few seconds', await page.locator('#mouseHint').evaluate((el) => el.hidden));
  check('no page errors', pageErrors.length === 0, pageErrors.join('; '));
  await browser.close();
} finally {
  server.kill();
}
const failed = results.filter(([, ok]) => !ok).length;
console.log(`${results.length - failed} of ${results.length} checks passed`);
process.exit(failed ? 1 : 0);

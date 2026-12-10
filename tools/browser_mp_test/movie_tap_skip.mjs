// ABOUTME: Checks that a tap skips a startup movie on a phone (WebKit as an iPhone 15, Chromium as a Pixel 9 Pro XL): the touch
// ABOUTME: controls must not catch the tap meant for the movie. Boots the game (headless, muted); run it under heavy-run.
// Usage: node tools/browser_mp_test/movie_tap_skip.mjs --site <dist> --data <folder with game.iso, SCUS_971.97 and movies/>
// The data folder needs the startup movies (movies/movies.json and its files, as the site serves them). Exit 1 when a check fails.
import { spawn } from 'node:child_process';
import { mkdtempSync, rmSync } from 'node:fs';
import { join, resolve } from 'node:path';
import os from 'node:os';
import { REPO, freePort, loadPlaywright, muted } from './lib/infra.mjs';

const arg = (name) => (process.argv.includes(name) ? resolve(process.argv[process.argv.indexOf(name) + 1]) : '');
const site = arg('--site'), data = arg('--data');
if (!site || !data) { console.error('usage: node tools/browser_mp_test/movie_tap_skip.mjs --site <dist> --data <folder>'); process.exit(2); }
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const results = [];
const check = (name, ok, detail = '') => { results.push(ok); console.log(`${ok ? 'ok     ' : 'FAILED '} ${name}${ok ? '' : ': ' + detail}`); };

const port = await freePort();
const server = spawn('python3', [join(REPO, 'tools/serve_web.py'), '--port', String(port), '--site', site, '--data', data], { stdio: 'ignore' });
process.on('exit', () => server.kill());
for (let i = 0; i < 50; i++) { try { if ((await fetch(`http://127.0.0.1:${port}/`)).ok) break; } catch { /* not up yet */ } await sleep(200); }

const pw = await loadPlaywright();
const movie = (page) => page.evaluate(() => ({
  shown: !document.getElementById('movie').hidden,
  file: (document.getElementById('movieVideo').currentSrc || '').split('/').pop(),
  touch: !!document.querySelector('#touchpad.on'),
}));
try {
  for (const [engine, device] of [['webkit', 'iPhone 15 landscape'], ['chromium', 'Pixel 9 Pro XL landscape']]) {
    const profile = mkdtempSync(join(os.tmpdir(), 'movie-tap-'));
    const opts = { ...pw.devices[device] };
    delete opts.defaultBrowserType;
    const context = await pw[engine].launchPersistentContext(profile, muted(engine, { headless: true, ...opts }));
    await context.addInitScript(() => { try { localStorage.setItem('wotlane.volume', '0'); } catch { /* no storage */ } });
    const page = context.pages()[0] ?? await context.newPage();
    await page.goto(`http://127.0.0.1:${port}/`);
    await page.locator('#single:not([disabled])').waitFor({ timeout: 30000 });
    await page.locator('#single').tap();
    let before = await movie(page);
    for (let i = 0; i < 40 && !(before.shown && before.file && before.touch); i++) { await sleep(250); before = await movie(page); }
    check(`${device}: the first movie plays with the touch controls up`, before.shown && !!before.file && before.touch, JSON.stringify(before));
    const { width, height } = page.viewportSize();
    for (const [x, y] of [[width * 0.75, height * 0.5], [width * 0.2, height * 0.6]]) {   // the look zone, then the stick zone
      const was = (await movie(page)).file;
      await page.touchscreen.tap(x, y);
      await sleep(1500);
      const now = await movie(page);
      check(`${device}: a tap at ${Math.round(x)},${Math.round(y)} skips ${was}`, now.file !== was || !now.shown, JSON.stringify(now));
    }
    check(`${device}: after two taps the movies are over`, !(await movie(page)).shown, JSON.stringify(await movie(page)));
    await context.close();
    rmSync(profile, { recursive: true, force: true });
  }
} finally {
  server.kill();
}
const failed = results.filter((ok) => !ok).length;
console.log(`${results.length - failed} of ${results.length} checks passed`);
process.exit(failed ? 1 : 0);

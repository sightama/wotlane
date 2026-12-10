// ABOUTME: Checks that a phone held sideways shows Single player, Join global world and Host online without scrolling, and that a
// ABOUTME: computer keeps the one-column panel. Front panel only (the world buttons shown as the server would), headless and muted, no game.
// Usage: node tools/browser_mp_test/front_fold.mjs [--site DIR] [--shots DIR]   (default web/ of this checkout; --shots keeps a
// screenshot of each view; exit 1 when a check fails)
import { spawn } from 'node:child_process';
import { mkdtempSync } from 'node:fs';
import { join, resolve } from 'node:path';
import os from 'node:os';
import { REPO, freePort, loadPlaywright, muted } from './lib/infra.mjs';

const shots = process.argv.includes('--shots') ? resolve(process.argv[process.argv.indexOf('--shots') + 1]) : '';
const site = process.argv.includes('--site') ? resolve(process.argv[process.argv.indexOf('--site') + 1]) : join(REPO, 'web');
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const results = [];
const check = (name, ok, detail = '') => { results.push(ok); console.log(`${ok ? 'ok     ' : 'FAILED '} ${name}${ok ? '' : ': ' + detail}`); };

const port = await freePort();
const server = spawn('python3', [join(REPO, 'tools/serve_web.py'), '--port', String(port), '--site', site, '--data', mkdtempSync(join(os.tmpdir(), 'front-fold-'))], { stdio: 'ignore' });
process.on('exit', () => server.kill());
for (let i = 0; i < 50; i++) { try { if ((await fetch(`http://127.0.0.1:${port}/`)).ok) break; } catch { /* not up yet */ } await sleep(200); }

const pw = await loadPlaywright();
// [engine, Playwright device or a viewport]: the phones as their browsers report them held sideways, and a computer window
const views = [
  ['webkit', 'iPhone 15 landscape'],
  ['webkit', 'iPhone 12 Mini landscape'],
  ['webkit', 'iPhone SE landscape'],
  ['webkit', 'iPhone SE (3rd gen) landscape'],
  ['chromium', 'Pixel 9 Pro XL landscape'],
  ['chromium', 'Pixel 10 landscape'],
  ['firefox', { viewport: { width: 1280, height: 720 } }],
];
const MUST_SHOW = ['single', 'joinWorld', 'watchWorld', 'host'];
try {
  for (const [engine, view] of views) {
    const phone = typeof view === 'string';
    const label = `${engine} ${phone ? view : `${view.viewport.width}x${view.viewport.height}`}`;
    const browser = await pw[engine].launch(muted(engine, { headless: true }));
    const opts = phone ? { ...pw.devices[view] } : view;
    delete opts.defaultBrowserType;
    const page = await (await browser.newContext(opts)).newPage();
    await page.goto(`http://127.0.0.1:${port}/`);
    await page.locator('#host:not([disabled])').waitFor({ timeout: 30000 });
    // the world buttons and their line, as front.js shows them when the server lists the world
    await page.evaluate(() => {
      for (const id of ['joinWorld', 'watchWorld', 'worldStatus']) document.getElementById(id).hidden = false;
      document.getElementById('worldStatus').textContent = 'Empty. Be the first in.';
    });
    await sleep(300);
    const boxes = await page.evaluate((ids) => Object.fromEntries(ids.map((id) => {
      const r = document.getElementById(id).getBoundingClientRect();
      return [id, { top: r.top, bottom: r.bottom, left: r.left, right: r.right }];
    })), MUST_SHOW);
    const overflowX = await page.evaluate(() => document.documentElement.scrollWidth - innerWidth);
    const vh = opts.viewport.height, vw = opts.viewport.width;
    if (phone) {
      const out = MUST_SHOW.filter((id) => boxes[id].top < 0 || boxes[id].bottom > vh);
      check(`${label}: ${MUST_SHOW.join(', ')} fit without scrolling`, out.length === 0, out.map((id) => `${id} ${boxes[id].top.toFixed(0)}..${boxes[id].bottom.toFixed(0)} of ${vh}`).join('; '));
    } else {
      check(`${label}: one column, Host under Single player`, boxes.host.top > boxes.single.bottom && Math.abs(boxes.host.left - boxes.single.left) < 1, JSON.stringify(boxes));
    }
    check(`${label}: no sideways scrolling`, overflowX <= 0 && Object.values(boxes).every((b) => b.left >= 0 && b.right <= vw), `overflow ${overflowX}`);
    if (shots) await page.screenshot({ path: join(shots, `${label.replace(/[^A-Za-z0-9]+/g, '_')}.png`) });
    await browser.close();
  }
} finally {
  server.kill();
}
const failed = results.filter((ok) => !ok).length;
console.log(`${results.length - failed} of ${results.length} checks passed`);
process.exit(failed ? 1 : 0);

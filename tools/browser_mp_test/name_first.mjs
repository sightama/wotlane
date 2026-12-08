// ABOUTME: Checks that an online button pressed with an empty name points at the name box on a phone held sideways and on a computer
// ABOUTME: (web/name_field.js): focused, on screen, marked; a typed name clears the mark. Front panel only, headless and muted, no game.
// Usage: node tools/browser_mp_test/name_first.mjs [--site DIR]   (default web/ of this checkout; exit 1 when a check fails)
import { spawn } from 'node:child_process';
import { mkdtempSync } from 'node:fs';
import { join, resolve } from 'node:path';
import os from 'node:os';
import { REPO, freePort, loadPlaywright, muted } from './lib/infra.mjs';

const site = process.argv.includes('--site') ? resolve(process.argv[process.argv.indexOf('--site') + 1]) : join(REPO, 'web');
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const results = [];
const check = (name, ok, detail = '') => { results.push(ok); console.log(`${ok ? 'ok     ' : 'FAILED '} ${name}${ok ? '' : ': ' + detail}`); };

const port = await freePort();
const server = spawn('python3', [join(REPO, 'tools/serve_web.py'), '--port', String(port), '--site', site, '--data', mkdtempSync(join(os.tmpdir(), 'name-first-'))], { stdio: 'ignore' });
process.on('exit', () => server.kill());
for (let i = 0; i < 50; i++) { try { if ((await fetch(`http://127.0.0.1:${port}/`)).ok) break; } catch { /* not up yet */ } await sleep(200); }

const pw = await loadPlaywright();
const views = [
  ['webkit', 'iPhone 15 landscape', '#host'],
  ['chromium', 'Pixel 9 Pro XL landscape', '#host'],
  ['firefox', null, '#join'],
];
try {
  for (const [engine, device, button] of views) {
    const label = `${engine}${device ? ` as ${device}` : ''}`;
    const browser = await pw[engine].launch(muted(engine, { headless: true }));
    const opts = device ? { ...pw.devices[device] } : { viewport: { width: 1280, height: 720 } };
    delete opts.defaultBrowserType;
    const page = await (await browser.newContext(opts)).newPage();
    await page.goto(`http://127.0.0.1:${port}/`);
    await page.locator(`${button}:not([disabled])`).waitFor({ timeout: 30000 });
    await page.locator('#name').fill('');
    await page.locator(button).click();
    await sleep(500);
    const box = await page.evaluate(() => {
      const el = document.getElementById('name');
      const r = el.getBoundingClientRect();
      return { focused: document.activeElement === el, onScreen: r.top >= 0 && r.bottom <= innerHeight, invalid: el.getAttribute('aria-invalid') };
    });
    check(`${label}: ${button} with no name focuses the name box, on screen and marked`, box.focused && box.onScreen && box.invalid === 'true', JSON.stringify(box));
    await page.locator('#name').pressSequentially('Lane');
    const after = await page.locator('#name').getAttribute('aria-invalid');
    check(`${label}: typing a name clears the mark`, after === null, String(after));
    await browser.close();
  }
} finally {
  server.kill();
}
const failed = results.filter((ok) => !ok).length;
console.log(`${results.length - failed} of ${results.length} checks passed`);
process.exit(failed ? 1 : 0);

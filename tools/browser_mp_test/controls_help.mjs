// ABOUTME: Front page check for the Controls section (web/controls_help.js) on web/ served as the site, without the game: headless, muted
// ABOUTME: Chromium, Firefox and WebKit at phone and desktop sizes. No sideways scroll, every tab fills its table, tabs big enough to tap.
// Usage: node tools/browser_mp_test/controls_help.mjs [--keep-shots <dir>] [--browser chromium|firefox|webkit]   (all three by default)
import { spawn } from 'node:child_process';
import { mkdtempSync, mkdirSync, openSync } from 'node:fs';
import { join } from 'node:path';
import os from 'node:os';
import { REPO, freePort, loadPlaywright, muted } from './lib/infra.mjs';

const arg = (name) => (process.argv.includes(name) ? process.argv[process.argv.indexOf(name) + 1] : null);
const shots = arg('--keep-shots');
if (shots) mkdirSync(shots, { recursive: true });
const engines = arg('--browser') ? [arg('--browser')] : ['chromium', 'firefox', 'webkit'];
// [name, viewport, touch]: the narrow and wide ends of today's phones, and a laptop window
const SIZES = [['phone360', { width: 360, height: 780 }, true], ['phone430', { width: 430, height: 932 }, true], ['desktop', { width: 1280, height: 800 }, false]];
const TABS = ['keys', 'pad', 'touch'];
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const results = [];
const check = (name, ok, detail = '') => { results.push([name, ok]); console.log(`${ok ? 'ok     ' : 'FAILED '} ${name}${ok ? '' : ': ' + detail}`); };

const work = mkdtempSync(join(os.tmpdir(), 'controls-help-'));
const web = await freePort();
const log = openSync(join(work, 'server.log'), 'w');
const server = spawn('python3', [join(REPO, 'tools/serve_web.py'), '--port', String(web), '--site', join(REPO, 'web'), '--data', work], { stdio: ['ignore', log, log] });
process.on('exit', () => server.kill());

try {
  for (let i = 0; i < 50; i++) { try { if ((await fetch(`http://127.0.0.1:${web}/`)).ok) break; } catch { /* not up yet */ } await sleep(200); }
  const pw = await loadPlaywright();
  for (const engine of engines) {
    const browser = await pw[engine].launch(muted(engine, { headless: true }));
    for (const [size, viewport, touch] of SIZES) {
      const at = `${engine} ${size}`;
      const context = await browser.newContext({ viewport, hasTouch: touch, ...(touch && engine !== 'firefox' ? { isMobile: true } : {}) });
      const page = await context.newPage();
      const errors = [];
      page.on('pageerror', (e) => errors.push(e.message));
      await page.goto(`http://127.0.0.1:${web}/`);
      await page.locator('#helpPanel-keys tbody tr').first().waitFor({ state: 'attached', timeout: 15000 });   // controls_help.js has filled the section
      const wide = viewport.width >= 700;
      const start = await page.evaluate(() => ({ open: document.getElementById('helpFold').open, tall: document.getElementById('help').getBoundingClientRect().height, settings: document.getElementById('openSettings').getBoundingClientRect().top }));
      check(`${at}: starts ${wide ? 'open' : 'closed, one short line'}`, start.open === wide && (wide || start.tall < 80), JSON.stringify(start));
      if (shots) await page.screenshot({ path: join(shots, `${engine}-${size}-start.png`) });
      if (!wide) await page.click('#help summary');
      const fine = await page.evaluate(() => matchMedia('(any-pointer: fine)').matches);
      const open = await page.locator('#helpTabs [aria-selected="true"]').getAttribute('id');
      check(`${at}: opens on ${fine ? 'Keyboard and mouse' : 'Touch'} (any-pointer: fine is ${fine})`, open === (fine ? 'help-keys' : 'help-touch'), open);
      for (const tab of TABS) {
        await page.click(`#help-${tab}`);
        const panel = page.locator(`#helpPanel-${tab}`);
        const shown = await panel.isVisible();
        const rows = await panel.locator('tbody tr').count();
        const others = await page.locator('#help [role="tabpanel"]:not([hidden])').count();
        check(`${at} ${tab}: its panel alone shows, with ${rows} rows`, shown && rows > 5 && others === 1, `shown ${shown}, rows ${rows}, visible panels ${others}`);
        const wide = await page.evaluate(() => {
          const card = document.getElementById('home').getBoundingClientRect();
          const parts = [...document.querySelectorAll('#help table, #help ul, #helpTabs')].map((e) => e.getBoundingClientRect()).filter((r) => r.width > 0);
          return { page: document.scrollingElement.scrollWidth - innerWidth, out: parts.filter((r) => r.right > card.right + 0.5 || r.left < card.left - 0.5).length };
        });
        check(`${at} ${tab}: no sideways scroll, the section stays in its card`, wide.page <= 0 && wide.out === 0, JSON.stringify(wide));
        if (shots) await panel.screenshot({ path: join(shots, `${engine}-${size}-${tab}.png`) });
      }
      const tabBoxes = await page.locator('#helpTabs button').evaluateAll((b) => b.map((e) => e.getBoundingClientRect()).map((r) => [r.width, r.height]));
      const coarse = await page.evaluate(() => matchMedia('(pointer: coarse), (any-pointer: coarse)').matches);
      const least = coarse ? 44 : 24;
      check(`${at}: every tab is at least ${least}px tall and wide`, tabBoxes.every(([w, h]) => w >= least && h >= least), JSON.stringify(tabBoxes));
      const strip = await page.locator('#helpTabs').evaluate((e) => e.scrollWidth - e.clientWidth);
      check(`${at}: the three tabs fit on one row without scrolling`, strip <= 0, `${strip}px past the edge`);
      await page.focus('#help-keys');
      await page.click('#help-keys');
      await page.keyboard.press('ArrowRight');
      const moved = await page.evaluate(() => document.activeElement.id === 'help-pad' && document.getElementById('helpPanel-pad').hidden === false);
      check(`${at}: the right arrow moves to the Controller tab`, moved);
      await page.keyboard.press('End');
      const end = await page.evaluate(() => document.activeElement.id);
      await page.keyboard.press('Home');
      const home = await page.evaluate(() => document.activeElement.id);
      check(`${at}: End and Home go to the last and first tab`, end === 'help-touch' && home === 'help-keys', `${end} ${home}`);
      check(`${at}: no page errors`, errors.length === 0, errors.join('; '));
      if (shots) await page.locator('#help').screenshot({ path: join(shots, `${engine}-${size}-section.png`) });
      await context.close();
    }
    await browser.close();
  }
} finally {
  server.kill();
}
const failed = results.filter(([, ok]) => !ok).length;
console.log(`${results.length - failed}/${results.length} checks passed`);
process.exit(failed ? 1 : 0);

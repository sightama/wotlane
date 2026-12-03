// ABOUTME: Checks that a first-time visitor sees the Join global world button on the live site (no ?world=1), and that ?world=0 hides
// ABOUTME: it: one headless, muted page per case with fresh storage. Usage: node tools/browser_mp_test/world_button.mjs [--url <site>]
import { launchBrowsers, loadPlaywright } from './lib/infra.mjs';

const arg = (name, d) => (process.argv.includes(name) ? process.argv[process.argv.indexOf(name) + 1] : d);
const base = new URL(arg('--url', 'https://playwotm.com/'));
const pw = await loadPlaywright();
const [browser] = await launchBrowsers(pw, { n: 1 });   // headless, muted
let ok = true;
try {
  for (const [query, want] of [['', true], ['?world=0', false]]) {
    const page = await (await browser.newContext({ viewport: { width: 640, height: 400 } })).newPage();
    const u = new URL(base);
    u.search = query;
    await page.goto(u.href);
    await page.locator('#host:not([disabled])').waitFor({ timeout: 30000 });   // the front panel is up and has the lobby list
    await page.waitForTimeout(3000);
    const shown = await page.locator('#joinWorld').isVisible();
    const pass = shown === want;
    ok &&= pass;
    console.log(`${pass ? 'ok    ' : 'FAILED'} ${u.href}: the world button is ${shown ? 'shown' : 'hidden'}`);
  }
} finally {
  await browser.close().catch(() => {});
}
console.log(ok ? 'PASSED' : 'FAILED');
process.exit(ok ? 0 : 1);

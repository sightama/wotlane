// ABOUTME: Runs an AI vs AI fight on a served page in a headless, muted browser and saves a screenshot after it starts,
// ABOUTME: a quick check of a web dist before a deploy (fights that draw black, a page that never reaches the fight).

import { writeFileSync } from 'node:fs';
import { chromiumOptions, loadPlaywright, muted } from './lib/infra.mjs';

const USAGE = `Usage: node tools/browser_mp_test/fightshot.mjs <chromium|chrome|firefox|brave> <page url> <png> [secs] [--log <file>]
  page url  a served page (python3 tools/serve_web.py --site <dist> --data <disc folder>), e.g. http://localhost:8080/; a WOTM_MATCH, WOTM_AIVSAI or PS2X_STATS
            in it stays (default 3,1,1, 1 and 1: Togera against Congar, AI against AI)
  png       where the screenshot goes
  secs      how long the fight runs before the screenshot (default 15)
  --log     writes the page's whole log there
Prints how long the fight took to start and its last frame line; exit 1 when the fight did not start within 180 s or the page
stopped (its status shows "Stopped: ...", the runtime's abort).`;

const args = process.argv.slice(2);
if (args.includes('-h') || args.includes('--help')) { console.log(USAGE); process.exit(0); }
const li = args.indexOf('--log');
const logFile = li >= 0 ? args.splice(li, 2)[1] : null;
const [which, url, png, secs = '15'] = args;
if (!['chromium', 'chrome', 'firefox', 'brave'].includes(which) || !url || !png || !(Number(secs) >= 0)) { console.error(USAGE); process.exit(2); }

const fight = new URL(url);
for (const [k, v] of [['WOTM_MATCH', '3,1,1'], ['WOTM_AIVSAI', '1'], ['PS2X_STATS', '1']]) if (!fight.searchParams.has(k)) fight.searchParams.set(k, v);

const pw = await loadPlaywright();
const browser = which === 'firefox' ? await pw.firefox.launch(muted('firefox', { headless: true }))
  : await pw.chromium.launch(chromiumOptions({ browser: which, headed: false }));
let status = 0;
try {
  const page = await (await browser.newContext({ viewport: { width: 1280, height: 720 } })).newPage();
  await page.goto(fight.href);
  const log = () => page.evaluate(() => window.wotmLog || []);
  const stopped = async () => {
    const s = await page.evaluate(() => document.getElementById('status')?.textContent || '');
    if (s.startsWith('Stopped:')) throw new Error(`the page stopped: ${s}; the log ends:\n` + (await log()).slice(-15).join('\n'));
  };
  const t0 = Date.now();
  while (!(await log()).some((l) => /\[native\] frame \d+ redraws=/.test(l))) {
    await stopped();
    if (Date.now() - t0 > 180000) throw new Error('no fight after 180 s; the log ends:\n' + (await log()).slice(-15).join('\n'));
    await page.waitForTimeout(1000);
  }
  const started = (Date.now() - t0) / 1000;
  await page.waitForTimeout(Number(secs) * 1000);
  await stopped();
  await page.screenshot({ path: png });
  const lines = await log();
  if (logFile) writeFileSync(logFile, lines.join('\n') + '\n');
  const frames = lines.filter((l) => /\[native\] frame \d+ redraws=/.test(l));
  console.log(`${which}: fight started in ${started.toFixed(1)} s; last: ${frames.at(-1) ?? 'none'}`);
  console.log(`screenshot: ${png}`);
} catch (e) {
  console.error(e.message);
  status = 1;
} finally {
  await browser.close();
}
process.exit(status);

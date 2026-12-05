// ABOUTME: Drop-in on a live site: two headless, muted members join the global world (?world=1), and once their fight runs a third page
// ABOUTME: joins it; prints when each page started the match. The takeover itself is in the server's journal (J<tag> takes seat N over).
// Usage: node tools/browser_mp_test/dropin_live.mjs [--url https://playwotm.com/] [--join-after 25] [--run-after 40] [--browser chrome]
//        [--joiner firefox]   (the joiner must simulate faster than the fight to catch up: a browser drawing in software cannot)
import { launchBrowsers, launchFirefox, loadPlaywright } from './lib/infra.mjs';

const arg = (name, d) => (process.argv.includes(name) ? process.argv[process.argv.indexOf(name) + 1] : d);
const site = new URL(arg('--url', 'https://playwotm.com/'));
site.searchParams.set('world', '1');
const joinAfter = Number(arg('--join-after', '25')), runAfter = Number(arg('--run-after', '40'));
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const tag = Math.random().toString(16).slice(2, 6);
const pw = await loadPlaywright();
const [browser] = await launchBrowsers(pw, { n: 3, browser: arg('--browser', 'chrome'), unlockFrames: true });   // headless, muted; chrome: the GPU, so a joiner can catch up
const firefox = arg('--joiner', '') === 'firefox' ? await launchFirefox(pw, {}) : null;   // headless, muted
const pages = [];
const logOf = (p) => p.evaluate(() => (window.wotmLog || []).join('\n')).catch(() => '');
async function join(name, monster, from = browser) {
  const page = await (await from.newContext({ viewport: { width: 640, height: 400 } })).newPage();
  await page.goto(site.href);
  await page.fill('#name', name);
  await page.locator('#joinWorld:not([hidden])').waitFor({ timeout: 30000 });
  await page.selectOption('#monster', monster);
  await page.click('#joinWorld');
  pages.push({ name, page });
  return page;
}
let ok = false;
try {
  await join(`M1-${tag}`, '3');
  await join(`M2-${tag}`, '5');
  const started = Date.now() + 120000;
  while (Date.now() < started && !(await Promise.all(pages.map((p) => logOf(p.page)))).every((t) => /\[net\] start/.test(t))) await sleep(1000);
  console.log(`members in the fight: ${pages.map((p) => p.name).join(', ')}; the joiner comes in ${joinAfter} s later`);
  await sleep(joinAfter * 1000);
  const joiner = await join(`J${tag}`, '1', firefox ?? browser);
  const until = Date.now() + 240000;
  let text = '';
  while (Date.now() < until && !/\[net\] start/.test(text = await logOf(joiner))) await sleep(1000);
  const joined = /\[net\] start/.test(text);
  console.log(joined ? `J${tag} started the match: ${(/\[net\] start[^\n]*/.exec(text) || [''])[0]}` : `J${tag} never started the match`);
  await sleep(runAfter * 1000);
  const texts = await Promise.all(pages.map((p) => logOf(p.page)));
  const desync = texts.some((t) => /state differs|desync/i.test(t));
  console.log(desync ? 'a page reported a desync' : 'no page reported a desync');
  ok = joined && !desync;
  console.log(`names: M1-${tag} M2-${tag} J${tag} (look for "J${tag} takes seat" in the server's journal)`);
} finally {
  await browser.close().catch(() => {});
  await firefox?.close().catch(() => {});
}
console.log(ok ? 'PASSED' : 'FAILED');
process.exit(ok ? 0 : 1);

// ABOUTME: Live global world check: two headless, muted pages join the world on the live site (?world=1) through the front panel, the
// ABOUTME: server starts the fight by itself, and the pages' state hashes agree on every shared frame and their K/D counters match.
// Usage: node tools/browser_mp_test/world_live.mjs [--url https://playwotm.com/] [--frames 400] [--wait-secs 600] [--monsters 3,5] [--browser chromium|firefox|chrome]
//   --browser: chromium (default) is Playwright's bundled one, which draws with SwiftShader and is a known slow device; firefox (Playwright's) and
//   chrome (the installed one) draw on the real GPU
import { launchBrowsers, loadPlaywright } from './lib/infra.mjs';

const arg = (name, d) => (process.argv.includes(name) ? process.argv[process.argv.indexOf(name) + 1] : d);
const worldUrl = new URL(arg('--url', 'https://playwotm.com/'));   // the site, with ?world=1 added to whatever query it has
worldUrl.searchParams.set('world', '1');
const FRAMES = Number(arg('--frames', '400'));
const WAIT_SECS = Number(arg('--wait-secs', '600'));   // how long the pages may take to reach FRAMES (a world rotation needs over 600)
if (!(FRAMES > 0)) { console.log('usage: node tools/browser_mp_test/world_live.mjs [--url <site>] [--frames <n>]'); process.exit(2); }
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const results = [];
const check = (name, ok, detail = '') => { results.push(ok); console.log(`${ok ? 'ok     ' : 'FAILED '} ${name}${ok ? '' : ': ' + detail}`); };
const hashes = (text) => new Map([...text.matchAll(/\[net\] hash of frame (\d+): ([0-9a-f]+)/g)].map((m) => [Number(m[1]), m[2]]));
const tag = Math.random().toString(16).slice(2, 6);

const pw = await loadPlaywright();
const [browser] = await launchBrowsers(pw, { n: 2, browser: arg('--browser', 'chromium'), unlockFrames: true });   // headless, muted
try {
  const players = [];
  const monsters = arg('--monsters', '3,5').split(',');   // the two players' monsters (the same twice: one species shared)
  for (const [name, monster] of [[`W1-${tag}`, monsters[0]], [`W2-${tag}`, monsters[1] ?? monsters[0]]]) {
    const page = await (await browser.newContext({ viewport: { width: 640, height: 400 } })).newPage();
    const errors = [];
    page.on('pageerror', (e) => errors.push(e.message));
    await page.goto(worldUrl.href);
    await page.fill('#name', name);
    await page.locator('#joinWorld:not([hidden])').waitFor({ timeout: 30000 });
    await page.selectOption('#monster', monster);
    await page.click('#joinWorld');
    await page.locator('#inLobby:not([hidden])').waitFor({ timeout: 15000 });
    players.push({ name, page, errors });
  }
  check('both players sit in the world card', true);
  const logOf = (p) => p.page.evaluate(() => (window.wotmLog || []).join('\n'));
  const lastHash = (t) => Math.max(-1, ...hashes(t).keys());
  const until = Date.now() + WAIT_SECS * 1000;
  let texts = [];
  while (Date.now() < until) {
    texts = await Promise.all(players.map(logOf));
    if (texts.every((t) => lastHash(t) >= FRAMES)) break;
    await sleep(3000);
  }
  check(`both games hashed frame ${FRAMES} or later`, texts.every((t) => lastHash(t) >= FRAMES), texts.map(lastHash).join(', '));
  const [ha, hb] = texts.map(hashes);
  const shared = [...ha.keys()].filter((f) => hb.has(f));
  check('the state hashes agree on every shared frame', shared.length > 0 && shared.every((f) => ha.get(f) === hb.get(f)), `${shared.length} shared`);
  console.log(`  ${shared.length} shared hash frame(s); world line: ${(texts[0].match(/WORLD WRLD [^\n]*/g) || []).slice(-1)[0] ?? 'none seen'}`);
  check('no desync message on either page', texts.every((t) => !/state differs|desync/i.test(t)));
  for (const p of players) await p.page.locator('#kd:not([hidden])').waitFor({ timeout: 20000 }).catch(() => {});
  // each page's counter is its own player's; the standings (everyone's K/D, the list behind the counter) are the same on both
  const kd = await Promise.all(players.map((p) => p.page.locator('#kdMain').textContent().catch(() => '')));
  const tables = await Promise.all(players.map((p) => p.page.locator('#kdList li').allTextContents().catch(() => [])));
  check('both pages show their K/D counter', kd.every((t) => /^K \d+/.test(t)), JSON.stringify(kd));
  check('both pages show the same standings', tables[0].length > 0 && JSON.stringify(tables[0]) === JSON.stringify(tables[1]), JSON.stringify(tables));
  check('no page errors', players.every((p) => p.errors.length === 0), players.map((p) => p.errors.slice(0, 2).join(' | ')).join(' || '));
  console.log(`  players ${players.map((p) => p.name).join(', ')}; counter ${JSON.stringify(kd)}`);
} finally {
  await browser.close().catch(() => {});
}
const ok = results.every(Boolean);
console.log(ok ? 'PASSED' : 'FAILED');
process.exit(ok ? 0 : 1);

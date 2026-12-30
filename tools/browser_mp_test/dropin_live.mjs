// ABOUTME: Drop-in on a live site: two headless, muted members join the global world (?world=1), and once their fight runs a third page
// ABOUTME: joins it; passes only when the joiner restored a donor's state and took its seat over, no desync, and both members stayed in.
// Usage: node tools/browser_mp_test/dropin_live.mjs --url <site> [--join-after 25] [--run-after 40] [--browser firefox|chromium|chromium-gpu|chrome]
//                                                   [--out <folder>] [--server-log <file>] [--copy [--no-press]]
//   --url (required): the site, https://playwotm.com/ for the live one (its public world, beside anyone in it) or a local page with its
//   server (http://127.0.0.1:<port>/?server=ws://127.0.0.1:<ws port>). Without it, or with an unknown option, a missing value or the next
//   option in a value's place, the run stops (exit 2) before any browser starts.
//   --browser: firefox (default, Playwright's), chromium-gpu (Playwright's Chromium on the graphics card) and chrome (the installed one,
//   WOTM_LANE_AWAY=1) draw on the real GPU, so a joiner can catch up; chromium (Playwright's) draws with SwiftShader. Every page prints its
//   WebGL renderer, and a chromium-gpu page that draws in software stops the run (FAILED)
//   The joiner takes its seat over the classic way ("[dropin] seat N is this player's") or, with stream-first joins (the page's default),
//   by promoting from the copy's stream ("[dropin] stream-first: promoted"); the server's journal says "takes seat N over" and "runs the
//   game from frame" for the same events. It must then keep the seat to the end: no "[net] stopped", no going back to the stream, no
//   reload of its page. --server-log (a local server's log, or a copy of the journal) also requires the server's own check of the
//   joiner's state ("J<tag>'s state matches the fight's"). Every page's log is saved in --out (default a new temporary folder), pass or fail.
//   --copy (needs --server-log, a live copy of the server's journal): the path a real joiner takes after a quiet time. The members press
//   buttons through the fight, which wakes the copy VM (the server wants it only for real input); the joiner comes in once the server's
//   copy referees the fight (and not before --join-after), and the run passes only if the copy alone sent the joiner its state
//   ("(server) sends the fight's state"). With the copy VM asleep at the start this starts it: on the live site only in a release QA.
//   The server's log is read from M1's own join on: run it while the world is empty, so the members start the fight (the run never
//   begins inside a fight already going).
//   --no-press (with --copy): the same run without the presses, a run that must fail when only real input wakes the copy
//   (tools/browser_mp_test/dropin_copy_local.sh runs both against a local server and copy host)
import { mkdirSync, mkdtempSync, readFileSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join as joinPath, resolve } from 'node:path';
import { drawsAsAsked, launchBrowsers, loadPlaywright, webglRenderer } from './lib/infra.mjs';
import { liveOptions } from './lib/live_cli.mjs';
import { copyReferees, copyServedJoin, dropInLost, dropInSeat, fromRunStart, joinerChecked, membersStayed, seatKept } from './lib/logs.mjs';

function stop(why) {
  console.log(`stopped: ${why}`);
  console.log('FAILED');
  process.exit(2);
}
const { values: opts, error } = liveOptions(process.argv.slice(2), {
  'join-after': { type: 'string', default: '25' }, 'run-after': { type: 'string', default: '40' }, browser: { type: 'string', default: 'firefox' },
  out: { type: 'string', default: '' }, 'server-log': { type: 'string', default: '' }, copy: { type: 'boolean', default: false },
  'no-press': { type: 'boolean', default: false },
});
if (error) stop(error);
const serverLog = opts['server-log'];
const copy = opts.copy;
const noPress = opts['no-press'];
if (noPress && !copy) stop('--no-press needs --copy');
if (copy && !serverLog) stop("--copy needs --server-log (the server's journal shows which copy or member sent the joiner its state)");
const site = new URL(opts.url);
site.searchParams.set('world', '1');
const joinAfter = Number(opts['join-after']), runAfter = Number(opts['run-after']);
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const tag = Math.random().toString(16).slice(2, 6);
const out = resolve(opts.out || mkdtempSync(joinPath(tmpdir(), 'dropin-live-')));
mkdirSync(out, { recursive: true });
const pw = await loadPlaywright();
const browserName = opts.browser;
const [browser] = await launchBrowsers(pw, { n: 3, browser: browserName, unlockFrames: true });   // headless, muted; firefox: the GPU, so a joiner can catch up
const pages = [];
// --copy: the server's log from this run's first member joining the world on, so an earlier fight's copy lines do not count
const serverText = () => fromRunStart(readFileSync(serverLog, 'utf8'), `M1-${tag}`);
// --copy: each member presses Up and Space about once a second until the run ends (real input: the server wakes the copy VM for it)
let pressing = false, pressed = Promise.resolve();
async function press(entries) {
  while (pressing) {
    for (const { page } of entries) {
      for (const key of ['ArrowUp', 'Space']) {
        if (!pressing) return;
        await page.keyboard.down(key).catch(() => {});
        await sleep(150);
        await page.keyboard.up(key).catch(() => {});
      }
    }
    await sleep(700);
  }
}
const logOf = (p) => p.evaluate(() => (window.wotmLog || []).join('\n')).catch(() => '');
// how many times the tab's page loaded (counted in its own sessionStorage, which a reload keeps): wotmLog starts over on a reload, so
// a page that reloaded after its join (wotmWorldFellBehind does that) would otherwise look like one that never stopped
const loadsOf = (p) => p.evaluate(() => Number(sessionStorage.getItem('dropinLiveLoads') || 0)).catch(() => -1);
async function join(name, monster) {
  const context = await browser.newContext({ viewport: { width: 640, height: 400 } });
  await context.addInitScript(() => {
    try { sessionStorage.setItem('dropinLiveLoads', String(Number(sessionStorage.getItem('dropinLiveLoads') || 0) + 1)); } catch { /* none */ }
  });
  const page = await context.newPage();
  const errors = [];
  page.on('pageerror', (e) => errors.push(`page error: ${e.stack || e.message}`));
  const entry = { name, page, errors, loadsAtJoin: -1 };
  pages.push(entry);   // listed at once: a page that fails to join still has its log saved
  await page.goto(site.href);
  const renderer = await webglRenderer(page);
  console.log(`${name}: ${browserName}, WebGL renderer ${renderer || '(none)'}`);
  if (!drawsAsAsked(browserName, renderer)) throw new Error(`${name} (chromium-gpu) draws in software, not on the graphics card: ${renderer || 'no renderer named'}`);
  await page.fill('#name', name);
  await page.locator('#joinWorld:not([hidden])').waitFor({ timeout: 30000 });
  await page.selectOption('#monster', monster);
  await page.click('#joinWorld');
  // the loads so far, the live entry page's move to b/<page id>/ among them: a reload from here on, before or after its fight starts,
  // means the page did not stay in the fight
  entry.loadsAtJoin = await loadsOf(page);
  return page;
}
let ok = false;
try {
  const m1 = await join(`M1-${tag}`, '3');
  // the world has no bots by default, and a join into a fight without bots restarts it: M1, who starts the countdown, turns bots on
  // (Enable bots), so the fight has bot seats and the joiner drops into one
  const bots = m1.locator('#worldBots:not([hidden])');
  if (await bots.waitFor({ timeout: 30000 }).then(() => true, () => false) && (await bots.textContent()) === 'Enable bots') {
    await bots.click();
    await m1.waitForFunction(() => document.getElementById('worldBots').textContent === 'Disable bots', null, { timeout: 10000 });
    console.log(`M1-${tag} turned bots on for the fight`);
  } else console.log(`M1-${tag} was offered no Enable bots (the world's fight has bots already, or it runs)`);
  await join(`M2-${tag}`, '5');
  const started = Date.now() + 120000;
  while (Date.now() < started && !(await Promise.all(pages.map((p) => logOf(p.page)))).every((t) => /\[net\] start/.test(t))) await sleep(1000);
  console.log(`members in the fight: ${pages.map((p) => p.name).join(', ')}; the joiner comes in ${joinAfter} s later` +
    (copy ? ', once the server\'s copy referees the fight' : ''));
  const joinAt = Date.now() + joinAfter * 1000;
  if (copy) {
    pressing = !noPress;
    if (noPress) console.log('the members press nothing (--no-press)');
    pressed = press(pages.slice());   // runs beside the rest; stopped and awaited in finally, before the browser closes
    const refereeBy = Date.now() + 240000;
    let referees = null;
    while (Date.now() < refereeBy && !(referees = copyReferees(serverText()))) await sleep(1000);
    if (!referees) throw new Error("the server's copy never refereed the fight within 240 s (no wake for the presses, or no copy host)");
    console.log(`the server's copy referees the fight: ${referees}`);
  }
  await sleep(Math.max(0, joinAt - Date.now()));
  const joiner = await join(`J${tag}`, '1');
  const { loadsAtJoin } = pages.find((p) => p.page === joiner);   // a reload from here on, before or after its takeover, means it did not keep its seat
  const until = Date.now() + 240000;
  let text = '';
  while (Date.now() < until && !/\[net\] start/.test(text = await logOf(joiner))) await sleep(1000);
  const joined = /\[net\] start/.test(text);
  console.log(joined ? `J${tag} started the match: ${(/\[net\] start[^\n]*/.exec(text) || [''])[0]}` : `J${tag} never started the match`);
  // the joiner restores a donor's state, catches up, and plays the bot's seat with its own game: its log says so with the frame
  const seatBy = Date.now() + 120000;
  while (joined && Date.now() < seatBy && !dropInSeat(text = await logOf(joiner)).seat) await sleep(1000);
  const { restored, seat, how } = dropInSeat(text);
  console.log(restored ? `J${tag} ${restored}` : `J${tag} never restored a state`);
  console.log(seat ? `J${tag} took its seat over (${how}): ${seat}` : `J${tag} never took its seat over`);
  // the server's own check of the joiner's state after its takeover (it compares the hashes from there on); only with --server-log
  let checked = true;
  if (serverLog) {
    const checkBy = Date.now() + 60000;
    while (seat && Date.now() < checkBy && !(checked = joinerChecked(readFileSync(serverLog, 'utf8'), `J${tag}`))) await sleep(1000);
    console.log(checked ? `the server checked J${tag}'s state: it matches the fight's` : `the server never said J${tag}'s state matches the fight's`);
  } else console.log("the server's check of the joiner's state is not read (no --server-log)");
  // --copy: the state the joiner restored came from the server's copy alone
  let served = { ok: true };
  if (copy) {
    served = copyServedJoin(serverText(), `J${tag}`);
    console.log(served.why);
  }
  await sleep(runAfter * 1000);
  const texts = await Promise.all(pages.map((p) => logOf(p.page)));
  const desync = texts.some((t) => /state differs|desync/i.test(t));
  console.log(desync ? 'a page reported a desync' : 'no page reported a desync');
  // the joiner kept its seat to the end: no stop, no return to the stream, no reload of its page since it joined
  const lost = dropInLost(await logOf(joiner));
  const verdict = seatKept({ lost, loadsAtJoin, loadsNow: await loadsOf(joiner) });
  console.log(`J${tag} ${verdict.why}`);
  // the members stayed in the fight too: the server takes out a member whose game does not start the fight in time or falls behind
  const members = membersStayed(await Promise.all(pages.filter((p) => p.page !== joiner)
    .map(async (p) => ({ name: p.name, log: await logOf(p.page), loadsAtJoin: p.loadsAtJoin, loadsNow: await loadsOf(p.page) }))));
  for (const line of members.lines) console.log(line);
  ok = joined && !!restored && !!seat && checked && served.ok && !desync && verdict.kept && members.ok;
  console.log(`names: M1-${tag} M2-${tag} J${tag} (the server's journal shows the same takeover as "J${tag} takes seat N over")`);
} catch (e) {
  console.log(`stopped: ${e.message}`);
} finally {
  pressing = false;
  await Promise.race([pressed, sleep(5000)]);   // a hung page must not keep the logs below from being written
  // every page's log, pass or fail: a run that fails on a live site can't be run again the same way
  for (const p of pages) writeFileSync(joinPath(out, `${p.name}.log`), [await logOf(p.page), ...p.errors].join('\n') + '\n');
  console.log(`page logs: ${out}`);
  await browser.close().catch(() => {});
}
console.log(ok ? 'PASSED' : 'FAILED');
process.exit(ok ? 0 : 1);

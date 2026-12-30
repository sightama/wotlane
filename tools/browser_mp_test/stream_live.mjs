// ABOUTME: Stream-first join, demotion and desync repair on a live site, against its server and the server's copy: headless, muted
// ABOUTME: members join the global world, then one scenario runs (a stream-first joiner, a member made slow, or a member made to desync).
// Usage: node tools/browser_mp_test/stream_live.mjs --check join|demote|repair|repair-twice|bots-off|seats-full|park-fill --url <site> [--browser firefox]
//          [--join-after 25] [--run-after 40] [--vm <site VM> --zone <zone> --project <project>] [--defaults] [--lobby <host:port>] [--late-copy] [--out <dir>]
//          [--shot <png>]
//   --shot        join: a screenshot of the thin spectator's page once it has drawn 300 of the copy's frames, to look at the monsters
//                 on the server's stream (bent or missing bones)
//   --defaults    no ?WOTM_STREAMFIRST=1 or ?WOTM_REPAIR=1 in any address: the scenarios rely on the site's defaults
//   join          a joiner opens with ?WOTM_STREAMFIRST=1&WOTM_REPAIR=1 and must draw the copy's stream, then promote to its own game;
//                 a thin spectator (?thin=1, neither switch) watches the same fight and must keep drawing
//   demote        member M1 opens with ?WOTM_STREAMFIRST=1 and is made slow on fight frames 600 to 730 (WOTM_FRAMESPIN=90@600-730):
//                 the server must demote it to the copy's stream instead of taking it out, and it must promote back
//   repair        both members open with ?WOTM_REPAIR=1; M2's state is made to differ at fight frame 900 (WOTM_DESYNC_AT): the copy's
//                 state must repair it and it plays on
//   repair-twice  as repair, with a second desync at frame 1500 (within 60 s): the first is repaired, the second takes M2 out
//   bots-off      the world's default (no bots) on a server without --world-park-seats, every page with both switches: a joiner
//                 restarts the fight with everyone in it, as without the switches. The other scenarios have M1 press Enable bots first: a fight without bots takes no mid-fight
//                 joiner (it restarts), so stream-first joins and demotion need bot seats
//   seats-full    five joiners from tools/net_lobby.py (the lobby only, no game) 300 ms apart: the first four take the four bot seats a
//                 joiner can take (5 to 8 of 8; seats 3 and 4 stay the game's), the fifth is refused at its JOIN (world-busy), and the
//                 members play on. --lobby: the server's TCP lobby, required unless --url is the live site (net_lobby.py's default
//                 is the shared game server, so a run against another server without it is refused)
//   park-fill     a solo bots-off start on a server with --world-park-seats (the site's defaults, no bots, no M2): the fight seats
//                 every place and parks the free ones (MATCH park=1), a browser joiner takes seat 2 with no restart, six joiners from
//                 tools/net_lobby.py take seats 3 to 8, a seventh is refused (world-full: all 8 places are players), and M1 and the joiner play on. --lobby as
//                 for seats-full. --late-copy: the copy VM was asleep at the start, so the copy must start in the fight in progress
//   --url (required): the site, https://playwotm.com/ for the live one (its scenarios then play in the public world, beside anyone in
//                 it) or a local page with its server. Without it, or with an unknown option, a missing value or the next option in a
//                 value's place, the run stops (exit 2) before any browser starts.
//   tools/browser_mp_test/dropin_live.mjs checks the other kind of mid-fight join: a donor member's state, then the bot's seat.
//   --vm, --zone, --project: the site VM (gcloud compute ssh over IAP): the server's journal and diag files of this run are read
//                 back and checked too (the server's side of each scenario); without them only the pages' own logs are checked
//   --server-log <file> --diag-dir <dir>: the same for a server on this machine (its output and its --diag-dir), in place of --vm;
//                 --url then names the local page with its server (http://127.0.0.1:<port>/?server=ws://127.0.0.1:<ws port>)
//   The members press a key every 3 s, so the server counts them as playing (the copy VM is wanted while someone plays). The scenario's
//   frames count from the fight's first frame: run it while the world is empty, so the members start the fight.
// Prints one ok/FAILED line per check, the scenario's timings as JSON, and PASSED or FAILED; logs in --out (default a temp dir).
import { execFileSync, spawn } from 'node:child_process';
import { existsSync, mkdtempSync, mkdirSync, readdirSync, readFileSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { launchBrowsers, loadPlaywright } from './lib/infra.mjs';
import { envInit } from './lib/player.mjs';
import { liveOptions } from './lib/live_cli.mjs';
import { lastJoinerRefused, lobbyRefusal, PageLog, serverLogsRead, shotRefusal } from './lib/stream_live.mjs';

const USAGE = 'usage: node tools/browser_mp_test/stream_live.mjs --check join|demote|repair|repair-twice|bots-off|seats-full|park-fill --url <site> [--browser firefox|chrome|chromium] ' +
  '[--join-after <s>] [--run-after <s>] [--vm <name> --zone <zone> --project <project> | --server-log <file> --diag-dir <dir>] [--defaults] [--lobby <host:port>] [--late-copy] [--out <dir>] [--shot <png>]';
const stop = (why) => {
  console.log(`stopped: ${why}`);
  console.log(USAGE);
  process.exit(2);
};
const { values: opts, error } = liveOptions(process.argv.slice(2), {
  check: { type: 'string' }, browser: { type: 'string', default: 'firefox' }, 'join-after': { type: 'string', default: '25' },
  'run-after': { type: 'string', default: '40' }, vm: { type: 'string' }, zone: { type: 'string' }, project: { type: 'string' },
  'server-log': { type: 'string' }, 'diag-dir': { type: 'string' }, defaults: { type: 'boolean', default: false },
  lobby: { type: 'string' }, 'late-copy': { type: 'boolean', default: false }, out: { type: 'string' }, shot: { type: 'string' },
});
if (error) stop(error);
const scenario = opts.check;
const vm = opts.vm, zone = opts.zone, project = opts.project;
const serverLog = opts['server-log'], diagDir = opts['diag-dir'];
const lobby = opts.lobby;
if (!['join', 'demote', 'repair', 'repair-twice', 'bots-off', 'seats-full', 'park-fill'].includes(scenario) || [vm, zone, project].filter(Boolean).length % 3 ||
    !serverLog !== !diagDir || (vm && serverLog)) {
  stop('--check names no scenario, or --vm/--zone/--project or --server-log/--diag-dir are not given together');
}
const site = new URL(opts.url);
site.searchParams.set('world', '1');
const shot = opts.shot;   // a --shot with no path stops the run above (a missing value)
const refusal = lobbyRefusal({ scenario, url: site.href, serverLog, lobby }) || shotRefusal({ scenario, shot });
if (refusal) {
  console.log(`error: ${refusal}`);
  process.exit(2);
}
const engine = opts.browser;
const defaults = opts.defaults;   // the switches left out of every address: the site's own defaults
const lateCopy = opts['late-copy'];   // park-fill: the copy VM was asleep at the start, so the copy must start mid-fight
const joinAfter = Number(opts['join-after']), runAfter = Number(opts['run-after']);
const out = opts.out || mkdtempSync(join(tmpdir(), 'stream_live_'));
mkdirSync(out, { recursive: true });
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const tag = Math.random().toString(16).slice(2, 6);
const startedAt = Math.floor(Date.now() / 1000);
const results = [];
function check(name, ok, detail = '') {
  results.push({ name, ok });
  console.log(`${ok ? 'ok     ' : 'FAILED '} ${name}${detail ? `: ${detail}` : ''}`);
}

const pw = await loadPlaywright();
const browsers = [];
const pages = [];
const pollers = [];
// every page in a browser of its own: pages that share one get throttled behind the newest
async function open(name, { query = '', env = {}, phone = false } = {}) {
  const [browser] = await launchBrowsers(pw, { n: 1, browser: engine, unlockFrames: true });   // headless, muted
  browsers.push(browser);
  // a thin spectator: phone-sized with touch (Firefox has no mobile mode)
  const context = await browser.newContext(phone
    ? { viewport: { width: 390, height: 844 }, hasTouch: true, deviceScaleFactor: 2, ...(engine === 'firefox' ? {} : { isMobile: true }) }
    : { viewport: { width: 640, height: 400 } });
  if (Object.keys(env).length) await context.addInitScript(envInit, env);
  const page = await context.newPage();
  const errors = [];
  page.on('pageerror', (e) => errors.push(e.stack || e.message));
  await page.goto(site.href + (defaults ? query.replace(/&WOTM_(STREAMFIRST|REPAIR)=1/g, '') : query), { timeout: 120000 });
  await page.fill('#name', name);
  // wotmLog starts over on every load (a world page taken out goes back to the choice and rejoins): the log is kept across loads, and
  // the reloads are counted, so a page taken out and back in never reads as one that stayed in the fight
  const pageLog = new PageLog();
  page.on('load', () => pageLog.loaded());
  const p = {
    name, page, errors, reloads: () => pageLog.reloads,
    log: async () => {
      pageLog.update(await page.evaluate(() => (window.wotmLog || []).join('\n')).catch(() => null));
      return pageLog.text();
    },
  };
  // read every 500 ms, so lines written just before a reload (a take-out reloads 1.2 to 3 s after it) are kept
  pollers.push(setInterval(() => p.log(), 500));
  pages.push(p);
  return p;
}
async function joinWorld(name, monster, opts) {
  const p = await open(name, opts);
  await p.page.locator('#joinWorld:not([hidden])').waitFor({ timeout: 30000 });
  await p.page.selectOption('#monster', monster);
  await p.page.click('#joinWorld');
  return p;
}
async function watch(name) {
  const p = await open(name, { query: '&thin=1', phone: true });
  await p.page.locator('#watchWorld:not([hidden]):not([disabled])').waitFor({ timeout: 60000 });
  await p.page.click('#watchWorld');
  return p;
}
const waitFor = async (p, re, ms) => {
  const until = Date.now() + ms;
  let text = '';
  while (Date.now() < until && !re.test(text = await p.log())) await sleep(1000);
  return re.exec(text)?.[0] ?? '';
};
// the server's side: its journal lines and diag events from this run that name one of this run's players, and the copy's starts (which
// name no player)
const COPY_START = 'copy of the fight starts';
function serverText() {
  if (serverLog) {
    const files = [serverLog, ...readdirSync(diagDir).map((f) => join(diagDir, f))];
    return files.flatMap((f) => readFileSync(f, 'utf8').split('\n').filter((l) => l.includes(tag) || l.includes(COPY_START))).join('\n');
  }
  const cmd = `sudo journalctl -u wotlane-server --since @${startedAt} -o cat --no-pager | grep -F -e '${tag}' -e '${COPY_START}'; ` +
    `sudo find /var/log/wotlane -maxdepth 1 -type f -newermt @${startedAt} -exec grep -hF -e '${tag}' -e '${COPY_START}' {} + ; true`;
  try {
    return execFileSync('gcloud', ['compute', 'ssh', vm, '--zone', zone, '--project', project, '--tunnel-through-iap', '--quiet', '--command', cmd],
      { encoding: 'utf8', stdio: ['ignore', 'pipe', 'ignore'], timeout: 120000 });
  } catch (e) {
    return `(the server's logs could not be read: ${e.message.split('\n')[0]})`;
  }
}

// n joiners from tools/net_lobby.py (the lobby only, no game) 300 ms apart, J1 to Jn, read 20 s after the last one started
async function lobbyJoiners(n) {
  const sim = (await (await fetch(new URL('version.json', site))).json()).sim;
  const lobbyTool = fileURLToPath(new URL('../net_lobby.py', import.meta.url));
  const joiners = [];
  for (let i = 1; i <= n; i++) {
    const j = { name: `J${i}-${tag}`, text: '', exit: null };
    j.child = spawn('python3', [lobbyTool, ...(lobby ? ['--server', lobby] : []), '--code', 'WRLD', '--name', j.name,
      '--monster', String((i - 1) % 9 + 1), '--build', sim, '--stay'], { stdio: ['ignore', 'pipe', 'pipe'] });
    j.child.stdout.on('data', (d) => { j.text += d; });
    j.child.stderr.on('data', (d) => { j.text += d; });
    j.child.on('exit', (code) => { j.exit = code; });
    joiners.push(j);
    await sleep(300);
  }
  await sleep(20000);
  return joiners;
}
const seatOf = (j) => /WOTM_LOCALPLAYER=(\d+)/.exec(j.text)?.[1] ?? '';
const isSeated = (j) => !!seatOf(j) && j.exit === null;
const refusalOf = (j) => /lobby: [^\n]*/.exec(j.text)?.[0] ?? '';
const joinerSummary = (joiners) => joiners.map((j) => `${j.name}: ${seatOf(j) ? `seat ${seatOf(j)}` : refusalOf(j) || `exit ${j.exit}`}`).join(' | ');
function endLobbyJoiners(joiners) {
  for (const j of joiners) j.child.kill();
  writeFileSync(join(out, 'joiners.log'), joiners.map((j) => `== ${j.name} (exit ${j.exit})\n${j.text}`).join('\n'));
}
const timings = {};
const BOTH = '&WOTM_STREAMFIRST=1&WOTM_REPAIR=1';
let pressing = true;
try {
  const m1Opts = scenario === 'demote' ? { query: '&WOTM_STREAMFIRST=1', env: { WOTM_FRAMESPIN: '90@600-730' } }
    : scenario.startsWith('repair') ? { query: '&WOTM_REPAIR=1' } : scenario === 'bots-off' ? { query: BOTH } : {};
  const m2Opts = scenario === 'repair' ? { query: '&WOTM_REPAIR=1', env: { WOTM_DESYNC_AT: '900' } }
    : scenario === 'repair-twice' ? { query: '&WOTM_REPAIR=1', env: { WOTM_DESYNC_AT: '900,1500' } } : scenario === 'bots-off' ? { query: BOTH } : {};
  const m1 = await joinWorld(`M1-${tag}`, '3', m1Opts);
  if (!['bots-off', 'park-fill'].includes(scenario)) {
    // M1 starts the countdown and turns bots on (Enable bots), so the fight has bot seats for mid-fight joiners
    const bots = m1.page.locator('#worldBots:not([hidden])');
    const offered = await bots.waitFor({ timeout: 30000 }).then(() => true, () => false) && (await bots.textContent()) === 'Enable bots';
    if (offered) {
      await bots.click();
      await m1.page.waitForFunction(() => document.getElementById('worldBots').textContent === 'Disable bots', null, { timeout: 10000 });
    }
    check('M1 turned bots on for the fight (Enable bots)', offered);
  }
  // park-fill is a solo start: M1 alone
  const m2 = scenario === 'park-fill' ? null : await joinWorld(`M2-${tag}`, '5', m2Opts);
  const members = [m1, m2].filter(Boolean);
  const startBy = Date.now() + 180000;
  while (Date.now() < startBy && !(await Promise.all(members.map((p) => p.log()))).every((t) => /\[net\] start/.test(t))) await sleep(1000);
  check(`${members.length === 1 ? 'M1' : 'both members'} started the fight`, (await Promise.all(members.map((p) => p.log()))).every((t) => /\[net\] start/.test(t)));
  // a key tap every 3 s from each member: real input, so the server counts them as playing
  (async () => {
    while (pressing) {
      for (const p of members) await p.page.keyboard.press('ArrowLeft', { delay: 150 }).catch(() => {});
      await sleep(3000);
    }
  })();

  if (scenario === 'join') {
    const spectator = await watch(`T-${tag}`);
    // --shot: once the spectator has drawn its first 300 of the copy's frames (the stream is up, not the loading screen), beside the rest
    const shotDone = !shot ? null : (async () => {
      const drawn = await waitFor(spectator, /\[thin\] frame \d+: 300 frames drawn/, 120000);
      if (!drawn) return 'the spectator drew no 300 frames in 120 s';
      mkdirSync(dirname(shot), { recursive: true });
      await spectator.page.screenshot({ path: shot });
      return existsSync(shot) ? '' : 'no file written';
    })().catch((e) => (e?.message || String(e)).split('\n').find(Boolean) || 'the screenshot failed');
    await sleep(joinAfter * 1000);
    const joinAt = Date.now();
    const joiner = await joinWorld(`J-${tag}`, '1', { query: '&WOTM_STREAMFIRST=1&WOTM_REPAIR=1' });
    const until = Date.now() + 240000;
    const firstRe = /\[thin\] stream-first: first frame \d+ drawn[^\n]*/, promRe = /\[dropin\] stream-first: promoted at frame \d+[^\n]*/;
    let first = '', prom = '';
    while (Date.now() < until && !prom) {
      const text = await joiner.log();
      if (!first && (first = firstRe.exec(text)?.[0] ?? '')) timings.firstStreamFrameMs = Date.now() - joinAt;
      if ((prom = promRe.exec(text)?.[0] ?? '')) timings.promotedMs = Date.now() - joinAt;
      await sleep(500);
    }
    check('the joiner drew the copy\'s stream first', !!first, first || 'no first stream frame');
    check('the joiner promoted to its own game', !!prom, prom || 'no promotion');
    const sped = await waitFor(joiner, /\[thin\] stream-first: presentation (speed-up done|already at live)[^\n]*/, 60000);
    check('its presentation caught up to the live frame', !!sped, sped || 'no speed-up end');
    await sleep(runAfter * 1000);
    const jText = await joiner.log();
    check('the joiner stayed in the fight', !/\[net\] stopped/.test(jText) && !/staying on the stream/.test(jText) && joiner.reloads() === 0,
      /\[net\] stopped[^\n]*|[^\n]*staying on the stream/.exec(jText)?.[0] ?? (joiner.reloads() ? `the page reloaded ${joiner.reloads()} time(s)` : ''));
    const tText = await spectator.log();
    const windows = [...tText.matchAll(/\[thin\] frame \d+: 300 frames drawn in [\d.]+ s \(([\d.]+) a second\)[^\n]*, (\d+) refused, (\d+) that did not open/g)];
    check('the thin spectator (no switches) kept drawing the copy\'s frames', windows.length >= 2 && windows.every((w) => w[2] === '0' && w[3] === '0'),
      `${windows.length} window(s) of 300 frames, ${windows.map((w) => w[1]).join(', ')} a second`);
    check('the thin spectator ran no game of its own', !/\[net\] hash of frame [1-9]/.test(tText));
    timings.spectatorFps = windows.map((w) => Number(w[1]));
    if (shotDone) {
      const why = await shotDone;
      check(`the thin spectator's screenshot is in ${shot}`, !why, why);
    }
  } else if (scenario === 'demote') {
    const demoted = await waitFor(m1, /\[dropin\] demotion: server demoted seat at frame \d+[^\n]*/, 240000);
    check('M1 (slow on frames 600 to 730) was demoted to the stream', !!demoted, demoted || 'no demotion');
    const back = await waitFor(m1, /\[dropin\] demotion: promoted back at frame \d+[^\n]*/, 120000);
    check('M1 promoted back to its own game', !!back, back || 'no promotion back');
    timings.demotedToPromotedMs = Number(/\((\d+) ms after demotion/.exec(back)?.[1] ?? NaN);
    await sleep(runAfter * 1000);
    const text = await m1.log();
    check('M1 was demoted once and stayed in the fight', (text.match(/server demoted seat at frame/g) || []).length === 1 && !/\[net\] stopped/.test(text) &&
      m1.reloads() === 0, `${(text.match(/server demoted seat at frame/g) || []).length} demotion(s), ${m1.reloads()} reload(s)`);
  } else if (scenario === 'bots-off') {
    // the joiner restarts the fight: everyone, the joiner too, starts the new one (the members' pages reload and rejoin)
    await sleep(joinAfter * 1000);
    const joiner = await joinWorld(`J-${tag}`, '1', { query: BOTH });
    const started = await waitFor(joiner, /\[net\] start[^\n]*/, 240000);
    check('the joiner started the restarted fight', !!started, started || 'never started');
    await sleep(runAfter * 1000);
    const jText = await joiner.log();
    check('the joiner played a whole fight of its own (no stream-first, no demotion)',
      !/stream-first|demotion|\[net\] stopped/.test(jText), /[^\n]*(stream-first|demotion|\[net\] stopped)[^\n]*/.exec(jText)?.[0] ?? '');
  } else if (scenario === 'seats-full') {
    await sleep(joinAfter * 1000);
    const joiners = await lobbyJoiners(5);
    // the five connect in the order their lines reach the server, not always the order they were started: count, not position
    const seated = joiners.filter(isSeated);
    const busy = joiners.filter((j) => /world-busy[^\n]*the seats a joiner can take are all held/.test(j.text) && j.exit === 1);
    check('four joiners took a seat each', seated.length === 4 && new Set(seated.map(seatOf)).size === 4, joinerSummary(joiners));
    check('the fifth was refused at its JOIN (world-busy, the seats a joiner can take are all held)', busy.length === 1,
      busy.map((j) => `${j.name}: ${refusalOf(j)}`).join(' | '));
    endLobbyJoiners(joiners);
    await sleep(runAfter * 1000);
    const stopped = (await Promise.all(members.map((p) => p.log()))).map((t) => /\[net\] stopped[^\n]*/.exec(t)?.[0]).filter(Boolean);
    const reloaded = members.filter((p) => p.reloads()).map((p) => `${p.name} reloaded ${p.reloads()} time(s)`);
    check('both members played on', stopped.length === 0 && reloaded.length === 0, [...stopped, ...reloaded].join(' | '));
  } else if (scenario === 'park-fill') {
    const parked = await waitFor(m1, /\[world\] parked seats:[^\n]*/, 30000);
    check('M1\'s game parks the free seats (a solo start)', !!parked && /\[net\] start: player 1 of 8/.test(await m1.log()), parked || 'no parked-seats line');
    await sleep(joinAfter * 1000);
    const joinAt = Date.now();
    const joiner = await joinWorld(`J-${tag}`, '1');
    members.push(joiner);
    const started = await waitFor(joiner, /\[net\] start[^\n]*/, 240000);
    check('the joiner took seat 2 in the fight in progress', /player 2 of 8/.test(started), started || 'never started');
    const unparked = await waitFor(m1, /\[world\] seat 2 unparked[^\n]*/, 120000);
    check('seat 2 unparked on M1\'s game', !!unparked, unparked || 'seat 2 never unparked');
    timings.seat2UnparkedMs = unparked ? Date.now() - joinAt : null;
    const joiners = await lobbyJoiners(7);
    const seated = joiners.filter(isSeated);
    // the places this run's players hold: M1, the joiner in seat 2 and the seated lobby joiners (a lobby joiner's reserved seat holds a
    // place); all 8 held makes the server's refusal world-full, fewer world-busy
    const players = 1 + (/player 2 of 8/.test(started) ? 1 : 0) + seated.length;
    const refused = joiners.filter((j) => j.exit === 1 && lastJoinerRefused({ refusal: refusalOf(j), players }));
    check('six lobby joiners took seats 3 to 8', seated.map(seatOf).sort().join() === '3,4,5,6,7,8', joinerSummary(joiners));
    check(`the seventh was refused at its JOIN (${players} of 8 places held by this run's players: ${players >= 8 ? 'world-full' : 'world-busy'})`,
      refused.length === 1, joiners.filter((j) => !isSeated(j)).map((j) => `${j.name}: ${refusalOf(j) || `exit ${j.exit}`}`).join(' | '));
    endLobbyJoiners(joiners);
    await sleep(runAfter * 1000);
    const m1Text = await m1.log(), jText = await joiner.log();
    check('M1 played one fight through the joins (no restart)', (m1Text.match(/\[net\] start/g) || []).length === 1 && !/\[net\] stopped/.test(m1Text) &&
      m1.reloads() === 0, `${(m1Text.match(/\[net\] start/g) || []).length} start(s), ${m1.reloads()} reload(s)`);
    check('the joiner stayed in the fight', !/\[net\] stopped/.test(jText) && joiner.reloads() === 0,
      /\[net\] stopped[^\n]*/.exec(jText)?.[0] ?? (joiner.reloads() ? `the page reloaded ${joiner.reloads()} time(s)` : ''));
  } else {
    const restored = await waitFor(m2, /\[dropin\] repair: restored the copy's state of frame \d+[^\n]*/, 300000);
    check('M2 (made to desync at frame 900) loaded the copy\'s state', !!restored, restored || 'no repair');
    const caught = await waitFor(m2, /\[dropin\] repair: caught up at frame \d+[^\n]*reported repaired\(\d+\)/, 60000);
    check('M2 caught up and reported itself repaired', !!caught, caught || 'no catch-up');
    if (scenario === 'repair-twice') {
      const stopped = await waitFor(m2, /\[net\] stopped[^\n]*/, 120000);
      check('the second desync (frame 1500) took M2 out', !!stopped, stopped || 'M2 still in the fight');
    } else {
      await sleep(runAfter * 1000);
      const stopped = /\[net\] stopped[^\n]*/.exec(await m2.log())?.[0] ?? '';
      check('M2 played on after the repair', !stopped && m2.reloads() === 0, stopped || (m2.reloads() ? `the page reloaded ${m2.reloads()} time(s)` : ''));
    }
  }
  // in the repair scenarios M2 is made to desync: every other page must stay in step
  const steady = pages.filter((p) => !(scenario.startsWith('repair') && p.name === `M2-${tag}`));
  const texts = await Promise.all(steady.map((p) => p.log()));
  check(`no page${scenario.startsWith('repair') ? ' but M2' : ''} reported a desync`, texts.every((t) => !/state differs|desync/i.test(t)));
  const errors = pages.flatMap((p) => p.errors.filter((e) => !/pointer lock/i.test(e)));
  check('no page threw', errors.length === 0, errors.join('; ').slice(0, 300));

  // the server's side, when it can be read
  if (vm || serverLog) {
    await sleep(5000);
    const s = serverText();
    writeFileSync(join(out, 'server.log'), s);
    const has = (re) => re.test(s);
    // a read that failed, or found nothing of this run, must not let the "nobody was taken out" checks pass on an empty text
    const read = serverLogsRead(s, tag);
    check('server: its logs were read (lines naming this run)', read, read ? '' : (s.split('\n')[0] || 'no line names this run').slice(0, 200));
    if (!read) {
      // the server's side cannot be judged: its checks are left out, and the run has failed on the one above
    } else if (scenario === 'join') {
      check('server: the joiner ran the game from a frame after the stream', has(new RegExp(`J-${tag} in seat \\d+ runs the game from frame \\d+`)),
        new RegExp(`[^\\n]*J-${tag} in seat[^\\n]*`).exec(s)?.[0] ?? '');
      check('server: no one was taken out', !has(/taken out/), /[^\n]*taken out[^\n]*/.exec(s)?.[0] ?? '');
    } else if (scenario === 'demote') {
      // each event is in the server's output and in its diag file: counted once by its frame
      const events = (kind) => new Set([...s.matchAll(new RegExp(`event=${kind} player=M1-${tag}\\b[^\\n]*?frame=(\\d+)`, 'g'))].map((m) => m[1])).size;
      check('server: M1 demoted and promoted once, never dropped as behind',
        events('demoted') === 1 && events('promoted') === 1 &&
        !has(new RegExp(`event=dropped player=M1-${tag}[^\\n]*behind_clock`)),
        [...s.matchAll(new RegExp(`event=(demoted|promoted|dropped) player=M1-${tag}[^\\n]*`, 'g'))].map((m) => m[0].slice(0, 120)).join(' | '));
    } else if (scenario === 'bots-off') {
      check('server: the join restarted the bots-off fight', has(new RegExp(`J-${tag} joined a bots-off fight[^\\n]*restarting the fight`)),
        new RegExp(`[^\\n]*J-${tag} joined a bots-off[^\\n]*`).exec(s)?.[0] ?? '');
      const restarted = new RegExp(`match with 3 player\\(s\\) \\([^)]*J-${tag}[^)]*\\)`).exec(s)?.[0] ?? '';
      check('server: the new fight has the three players and no bots', !!restarted && !/CPU/.test(restarted), restarted);
      check('server: no one was taken out and no desync', !has(/taken out|DESYNC/), /[^\n]*(taken out|DESYNC)[^\n]*/.exec(s)?.[0] ?? '');
    } else if (scenario === 'seats-full') {
      const reserved = new Set([...s.matchAll(new RegExp(`J\\d-${tag} joins the fight in seat (\\d+)`, 'g'))].map((m) => m[1]));
      check('server: four joiners reserved seats 5 to 8', [...reserved].sort().join() === '5,6,7,8', [...reserved].sort().join());
      check('server: no member was taken out and no desync', !has(new RegExp(`M[12]-${tag}[^\\n]*taken out`)) && !has(/DESYNC/),
        /[^\n]*(taken out|DESYNC)[^\n]*/.exec(s)?.[0] ?? '');
    } else if (scenario === 'park-fill') {
      const started = new RegExp(`match with 8 player\\(s\\) \\(M1-${tag}[^\\n]*`).exec(s)?.[0] ?? '';
      check('server: the solo start seated every place (8 seats, the free ones parked)', !!started, started || 'no 8-seat match for M1');
      check('server: no join restarted the fight', !has(/restarting the fight/), /[^\n]*restarting the fight[^\n]*/.exec(s)?.[0] ?? '');
      const seats = [...s.matchAll(new RegExp(`(J\\d?-${tag}) joins the fight in seat (\\d+)`, 'g'))].map((m) => `${m[1].split('-')[0]}:${m[2]}`);
      check('server: the joiner reserved seat 2 and the lobby joiners seats 3 to 8',
        seats.includes('J:2') && seats.filter((x) => !x.startsWith('J:')).map((x) => x.split(':')[1]).sort().join() === '3,4,5,6,7,8', seats.join(' '));
      const copy = /[^\n]*copy of the fight starts[^\n]*/.exec(s)?.[0] ?? '';
      check(`server: the copy started${lateCopy ? ' in the fight in progress (the copy VM was asleep at the start)' : ''}`,
        lateCopy ? /in the fight in progress/.test(copy) : !!copy, copy || 'no copy start');
      check('server: no member was taken out and no desync', !has(new RegExp(`(M1|J)-${tag}[^\\n]*taken out`)) && !has(/DESYNC/),
        /[^\n]*(taken out|DESYNC)[^\n]*/.exec(s)?.[0] ?? '');
    } else {
      check('server: M2\'s first desync was repaired with the copy\'s state',
        has(new RegExp(`DESYNC frame \\d+: M2-${tag}'s state differs from the copy's: repaired with the copy's state`)),
        [...s.matchAll(/[^\n]*DESYNC[^\n]*/g)].map((m) => m[0].slice(0, 160)).join(' | '));
      if (scenario === 'repair-twice')
        check('server: the second desync took M2 out', has(new RegExp(`DESYNC frame \\d+: M2-${tag}'s state differs from the others': taken out`)));
      else check('server: M2 was not taken out', !has(new RegExp(`M2-${tag}[^\\n]*taken out`)));
      check('server: only M2 desynced', [...s.matchAll(/DESYNC frame \d+: (\S+)'s state/g)].every((m) => m[1] === `M2-${tag}`));
    }
  }
} catch (e) {
  check('the run', false, e.message.split('\n')[0]);
} finally {
  pressing = false;
  for (const t of pollers) clearInterval(t);
  for (const p of pages) writeFileSync(join(out, `${p.name}.log`), await p.log());
  for (const b of browsers) await b.close().catch(() => {});
}
console.log(JSON.stringify({ scenario, tag, browser: engine, ...timings }));
const failed = results.filter((r) => !r.ok).length;
console.log(`${results.length - failed} of ${results.length} checks passed (logs: ${out})`);
console.log(failed ? 'FAILED' : 'PASSED');
process.exit(failed ? 1 : 0);

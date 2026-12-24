#!/usr/bin/env node
// ABOUTME: Times a first visitor's join of the global world, from opening the site to the first frame of the copy's stream and to the
// ABOUTME: promotion to its own game, with what came over a throttled line by then (page, wasm, disc chunks, stream), per step.
import { spawn } from 'node:child_process';
import { mkdirSync, mkdtempSync, openSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir, loadavg } from 'node:os';
import { join, resolve } from 'node:path';
import { chromiumOptions, firefoxOptions, freePort, loadPlaywright, REPO } from './lib/infra.mjs';
import { startThrottleProxy } from './lib/throttle_proxy.mjs';
import { startProdSite, ensureChunks, ensureBrotli } from './lib/prod_site.mjs';
import { joinMarks, chunkKind, visitEnd, phaseGaps, windowGap, kGapMs, sampleFrameGaps, pageLogReader, chunkFetches, stoppedWhy } from './lib/joinmarks.mjs';
import { traceDisc, discTraceSummary, traceWarmer, lobbyAsksAfterBoot } from './lib/disc_trace.mjs';

const HELP = `Usage: node tools/browser_mp_test/join_probe.mjs [options]
  --dist <dir>      the web dist (default <repo>/runtime/web_dist); the server and its copy must be of the same build
  --data <dir>      a folder with game.iso and SCUS_971.97 (links will do) for the chunk files (default <repo>/runtime/prod_site/data)
  --runtime <dir>   the runtime whose native game is the server's copy (default <repo>/runtime)
  --server <path>   the wotm_server to run (default <repo>/native/net/build/wotm_server)
  --browser chromium|firefox   the visitor's browser (default chromium, Playwright's bundled one); the member that keeps the fight
                    going is always a bundled Chromium thin player, on its own unthrottled path
  --mbps N          the visitor's line: download rate shared by everything it fetches, WebSockets included (default 20; 0 = no cap)
  --delay MS        one-way delay on that line (default 15: a 30 ms round trip)
  --runs N          visitors, one after the other, each in a fresh profile (default 1)
  --visitors N      first visitors at once in each run, each in its own fresh profile and on its own line (--mbps, --delay) (default 1);
                    with --no-keeper they start the world's fight together, and each visit ends --stay s after its first fight frame
  --shared-line     the --visitors share one line (--mbps, --delay) as pages on one home connection do; each visitor's own bytes then
                    come from its resource timings
  --fight S         seconds of fight before the first visitor comes (default 20)
  --stay S          seconds a visitor stays after its promotion, or after its own fight start (--cold) (default 5)
  --dwell S         seconds a visitor stays on the front panel before it presses Join (default 0: at once), as a player who reads it
  --no-keeper       no member keeps a fight going: the visitor joins an empty world, whose fight starts with it after --world-wait
  --world-wait S    the world's countdown before a fight (default 5; the site's is 15)
  --start-now       the visitor presses the waiting card's Start now (the countdown's starter ends it at once) as soon as it shows (mark startNow)
  --cold            a cold world, as the site is after a quiet while: the server has no copy (the copy VM asleep: it wakes only on a
                    fighter's real input, about 20 s later) and nobody plays (implies --no-keeper); the visitor's game starts the
                    fight as a member, and the visit ends at its own fight start ("[net] start: player", mark ownStart)
  --until runtime   end a visit at the runtime's start (the page's downloads and the wasm), not at its promotion
  --server-arg A    one more wotm_server argument (repeatable: --server-arg --bigmap-stages --server-arg 9)
  --env K=V         another WOTM_* switch on the visitor's address (repeatable; web/pageenv.js decides which reach the game)
  --page-arg K=V    another page address parameter (repeatable; e.g. WOTM_STREAMFIRST=0)
  --timeout S       give up on a visitor after S seconds (default 180)
  --out <dir>       logs, the visitors' page logs and results.json (default a temporary folder)
  --json            print results.json's content instead of the table
  --no-trace        leave out the disc cache and match warmer traces (lib/disc_trace.mjs): a visit to check they do not slow the page
A visitor opens the site's entry page in a fresh profile, presses Join global world as soon as it shows (its name typed at once), and
is timed from the navigation: page usable, wasm downloaded, MATCH, runtime start, the game's "[boot] ready", the first
stream frame and the promotion. The bytes over its line by each mark come from the throttling proxy (site and WebSockets apart).
Each visit also has its worst frame gaps (the longest wait between two frames a page's game presented): the visitor's from its first
stream frame to its promotion and from there to the visit's end, and the keeping member's over the visit.
Local only: Caddy with the deploy owner's Caddyfile over HTTPS (HTTP/2; /lobby and /match go to the server, as on the site), a wotm_server --world --world-bots --server-clock --thin-stream with its copy.
Headless and muted; the copy runs hidden and silent.`;

const args = process.argv.slice(2);
if (args.includes('-h') || args.includes('--help')) { console.log(HELP); process.exit(0); }
const opt = (name, dflt) => { const i = args.indexOf(`--${name}`); return i >= 0 ? args[i + 1] : dflt; };
const many = (name) => args.flatMap((a, i) => (args[i - 1] === `--${name}` ? [a] : []));
const dist = resolve(opt('dist', join(REPO, 'runtime/web_dist')));
const data = resolve(opt('data', join(REPO, 'runtime/prod_site/data')));
const runtime = resolve(opt('runtime', join(REPO, 'runtime')));
const serverExe = resolve(opt('server', join(REPO, 'native/net/build/wotm_server')));
const browserName = opt('browser', 'chromium');
if (!['chromium', 'firefox'].includes(browserName)) { console.error(HELP); process.exit(2); }
const mbps = Number(opt('mbps', '20')), delayMs = Number(opt('delay', '15'));
const visitors = Number(opt('visitors', '1'));
const runs = Number(opt('runs', '1')), fightSecs = Number(opt('fight', '20')), staySecs = Number(opt('stay', '5'));
const timeoutSecs = Number(opt('timeout', '180'));
const dwellSecs = Number(opt('dwell', '0')), worldWait = opt('world-wait', '5'), cold = args.includes('--cold');
const keeper = !args.includes('--no-keeper') && !cold, startNow = args.includes('--start-now');
const untilRuntime = opt('until', '') === 'runtime';
const query = ['world=1', ...many('page-arg'), ...many('env')].join('&');
const out = resolve(opt('out', mkdtempSync(join(tmpdir(), 'join-probe-'))));
mkdirSync(join(out, 'diag'), { recursive: true });
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
// the page's frame record (lib/joinmarks.mjs sampleFrameGaps), read with its clock's time now
const frameRecord = (page) => page.evaluate(() => {
  const g = window.__fg;
  return g ? { seen: g.seen, gaps: g.gaps.slice(), last: g.last, now: performance.now(), marks: { ...g.marks } } : null;
}).catch(() => null);
const MiB = (n) => (n / (1 << 20)).toFixed(1);

const boot = JSON.parse(readFileSync(join(dist, 'boot_chunks.json'), 'utf8'));
const match = JSON.parse(readFileSync(join(dist, 'match_chunks.json'), 'utf8'));
ensureChunks(data);
const index = JSON.parse(readFileSync(join(data, 'index.json'), 'utf8'));
{
  const iso = new Set(boot['game.iso']);
  for (const list of Object.values(match.stages)) list.forEach((n) => iso.add(n));
  for (const m of Object.values(match.monsters)) { m.all.forEach((n) => iso.add(n)); m.costumes.flat().forEach((n) => iso.add(n)); }
  await ensureBrotli(data, { 'game.iso': [...iso], 'SCUS_971.97': boot['SCUS_971.97'] });
}

const children = [];
const stopAll = () => { for (const c of children) if (c.exitCode === null) c.kill(); };
process.on('exit', stopAll);
const [tcp, ws] = [await freePort(), await freePort()];
// HTTPS (HTTP/2, as the edge serves the site) with /lobby and /match going to the server, as on the site
const site = await startProdSite({ dists: [dist], data, outDir: join(out, 'site'), tls: true, sockets: ws });
const exe = join(runtime, 'build_dev/ps2xRuntime/wotm');
const serverLog = openSync(join(out, 'server.log'), 'w');
// the copy: the runtime's game in a process here, or (--cold) a copy port no host has dialed, as the site's server has while the copy
// VM sleeps
let copy;
if (cold) {
  const secret = join(out, 'copy.secret');
  writeFileSync(secret, 'cold-world-probe-secret\n');
  copy = ['--copy-secret-file', secret, '--copy-listen', `127.0.0.1:${await freePort()}`];
} else {
  copy = ['--sim-exe', exe, '--sim-elf', join(runtime, 'discroot/SCUS_971.97'), '--sim-iso', readFileSync(join(runtime, '.wotm_iso'), 'utf8').trim(),
    '--sim-log', out];
}
children.push(spawn(serverExe, ['--port', String(tcp), '--ws-port', String(ws), '--world', '--world-bots',
  '--world-wait', worldWait, '--server-clock', '--thin-stream', '--diag-dir', join(out, 'diag'), ...copy,
  ...many('server-arg')],
{ stdio: ['ignore', serverLog, serverLog] }));
children.push(spawn('caffeinate', ['-i', '-s', '-w', String(process.pid)], { stdio: 'ignore' }));   // no display wake (hands off)
// each visitor's own line (--visitors: one each), or one line for them all (--shared-line)
const sharedLine = args.includes('--shared-line');
const lineCount = sharedLine ? 1 : visitors;
const proxies = await Promise.all(Array.from({ length: lineCount }, () => startThrottleProxy({ target: { host: '127.0.0.1', port: site.port }, mbps, delayMs })));
const lineOf = (i) => proxies[sharedLine ? 0 : i];

const pw = await loadPlaywright();
// Caddy's own certificate: Chromium trusts its key (an ignored certificate error would turn the HTTP cache off), Firefox ignores the error
const chromium = () => { const o = chromiumOptions({}); return { ...o, args: [...o.args, `--ignore-certificate-errors-spki-list=${site.spki}`] }; };
const insecureOk = browserName === 'firefox' ? { ignoreHTTPSErrors: true } : {};
const host = await pw.chromium.launch(chromium());
const log = (page) => page.evaluate(() => (window.wotmLog || []).join('\n')).catch(() => '');
const rows = [];
let keeperPage = null;   // the member that keeps the fight going (its frame gaps are the others' during each visit)
const lines = [`visitor ${browserName}, ${sharedLine ? `${visitors} visitors on one line` : 'line'} ${mbps ? mbps + ' Mbit/s' : 'no cap'}, ${delayMs * 2} ms round trip; load ${loadavg().map((x) => x.toFixed(1)).join(' ')}`];

async function joinWorld(page, name, monster) {
  await page.locator('#joinWorld:not([hidden])').waitFor({ timeout: 60000 });
  await page.fill('#name', name);
  await page.selectOption('#monster', monster);
  await page.click('#joinWorld');
}

// the visitor: a fresh profile over the throttled line, timed from its navigation
async function visit(n, proxy) {
  const profile = mkdtempSync(join(tmpdir(), 'join-probe-profile-'));
  const engine = browserName === 'firefox' ? pw.firefox : pw.chromium;
  const context = await engine.launchPersistentContext(profile, { ...(browserName === 'firefox' ? firefoxOptions({}) : chromium()),
    viewport: { width: 960, height: 600 }, ...insecureOk });
  await context.addInitScript(sampleFrameGaps, kGapMs);
  if (!args.includes('--no-trace')) {
    await context.addInitScript(traceDisc);   // cache hit or miss, and how long, for each disc read (visitor<n>_disc_trace.json)
    await context.addInitScript(traceWarmer);   // the match warmer's asks: a lobby ask while the game loads may replace the boot's fetch
  }
  await context.addInitScript(() => {
    performance.setResourceTimingBufferSize?.(20000);
    window.__disc = { game: 0, background: 0 };   // the page's disc channel: bytes the game waited for, and the prefetches'
    new BroadcastChannel('wotlane-disc').onmessage = (e) => {
      if (typeof e.data === 'number') window.__disc.game += e.data;
      else if (typeof e.data?.prefetch === 'number') window.__disc.background += e.data.prefetch;
    };
  });
  const page = context.pages()[0] ?? await context.newPage();
  const errors = [];
  page.on('pageerror', (e) => errors.push(e.message));
  const before = proxy.stats().bytesDown;
  const bytesNow = () => proxy.stats().bytesDown - before;
  const seen = [];   // [probe ms since navigation, log line] as each line first shows
  const samples = [];   // [probe ms since navigation, bytes over the line]
  const at = {};   // probe-side marks: ms since navigation and the bytes by then
  const mark = (k, t) => { if (at[k] === undefined) at[k] = { t, bytes: bytesNow() }; };
  // worst frame gaps (ms): the joiner from its first stream frame to its promotion and from there to the visit's end, the keeper over
  // the whole visit
  const gaps = { joinerStreamMs: null, joinerOwnMs: null, keeperMs: null };
  const keeperFrom = keeperPage ? (await frameRecord(keeperPage))?.now ?? null : null;
  const t0 = Date.now();
  const nav = page.goto(`https://localhost:${proxy.port}/?${query}`, { timeout: timeoutSecs * 1000 });
  let clicked = false, pressed = false, endAt = Infinity;
  const readLog = pageLogReader();   // a page that loads again (its game retries after a take-out) is read from its first line
  while (Date.now() - t0 < timeoutSecs * 1000 && Date.now() < endAt) {
    const s = await page.evaluate(() => {
      const b = document.getElementById('joinWorld'), now = document.getElementById('worldStartNow');
      // the game's frame in its fight (boot.js waits for it to clear the loading); a crashed wasm throws here, and the log must still come
      let fight = 0;
      try { fight = window.Module?._wotm_web_net_stat?.(0) ?? 0; } catch { fight = 0; }
      return { origin: performance.timeOrigin, lines: window.wotmLog || [], front: !!document.getElementById('monster')?.options.length,
        button: !!b && !b.hidden && b.offsetParent !== null, startNow: !!now && !now.hidden && now.offsetParent !== null, started: !!window.Module,
        fight };
    }).catch(() => null);
    const t = Date.now() - t0;
    samples.push([t, bytesNow()]);
    if (s) {
      for (const [line, pageN] of readLog(s)) seen.push([t, line, pageN]);
      if (s.front) mark('front', t);
      if (s.started) mark('match', t);
      if (s.fight > 0) mark('fightFrame', t);
      if (s.button) mark('button', t);
      if (s.button && !clicked && t >= dwellSecs * 1000) { clicked = true; joinWorld(page, `V${n}`, '1').then(() => mark('click', Date.now() - t0), (e) => errors.push(e.message)); }
      if (startNow && s.startNow && !pressed) { pressed = true; page.click('#worldStartNow').then(() => mark('startNow', Date.now() - t0), (e) => errors.push(e.message)); }
      const text = s.lines.join('\n');
      if (/\[thin\] stream-first: first frame/.test(text)) mark('firstFrame', t);
      if (/\[dropin\] stream-first: promoted/.test(text)) mark('promoted', t);
      const end = endAt === Infinity && (visitEnd(text, { cold, untilRuntime }) || (!keeper && at.fightFrame && 'fightFrame'));
      if (end) endAt = Date.now() + (end === 'runtime' ? 500 : staySecs * 1000);
    }
    await sleep(100);
  }
  await nav.catch(() => {});
  const own = await frameRecord(page);
  if (own) Object.assign(gaps, phaseGaps(own, { firstFrameAt: own.marks.firstFrame ?? null, promotedAt: own.marks.promoted ?? null }));
  const kept = keeperPage && keeperFrom !== null ? await frameRecord(keeperPage) : null;
  if (kept) gaps.keeperMs = windowGap(kept, keeperFrom, kept.now);
  const perf = await page.evaluate(() => ({
    nav: performance.getEntriesByType('navigation').map((e) => ({ responseEnd: e.responseEnd, domContentLoaded: e.domContentLoadedEventEnd, load: e.loadEventEnd }))[0],
    resources: performance.getEntriesByType('resource').map((e) => ({ name: e.name, start: e.startTime, end: e.responseEnd, size: e.encodedBodySize, transfer: e.transferSize })),
    disc: window.__disc,
    discTrace: window.__discTrace ?? [],
    warmerTrace: window.__warmerTrace ?? [],
  })).catch(() => null);
  // the trace's times are the page's performance.now(), on the navigation's clock like the marks
  const discTrace = discTraceSummary(perf?.discTrace ?? [], { file: 'game.iso', chunks: boot['game.iso'] ?? [] });
  const lobbyAsks = lobbyAsksAfterBoot(perf?.warmerTrace ?? []);
  writeFileSync(join(out, `visitor${n}_disc_trace.json`), JSON.stringify({ summary: discTrace, trace: perf?.discTrace ?? [], warmer: perf?.warmerTrace ?? [] }, null, 1) + '\n');
  writeFileSync(join(out, `visitor${n}.log`), seen.map(([t, l]) => `${(t / 1000).toFixed(2).padStart(7)} ${l}`).join('\n') + '\n');
  await context.close();
  rmSync(profile, { recursive: true, force: true });
  const marks = joinMarks({ seen, samples, at, perf, kind: (url) => chunkKind(url, { boot, match, index }) });
  // the game's disc reads that took 100 ms or more (its "[boot] ... disc: LSN ... in <ms> ms" lines): the ones the cache did not serve at once
  const slow = seen.map(([, l]) => /disc: LSN \d+, \d+ sectors \(ISO\) in ([0-9.]+) ms/.exec(l)).filter((m) => m && Number(m[1]) >= 100).map((m) => Number(m[1]));
  const slowReads = { count: slow.length, ms: Math.round(slow.reduce((a, b) => a + b, 0)) };
  const fetches = chunkFetches(perf?.resources ?? []);   // this page's own, also on a shared line
  const matchToFightMs = at.match && at.fightFrame ? at.fightFrame.t - at.match.t : null;
  rows.push({ n, browser: browserName, ...marks, total: bytesNow(), gaps, errors, slowReads, discTrace, lobbyAsks, resources: perf?.resources ?? [], disc: perf?.disc ?? null,
    fetches, matchToFightMs, stopped: stoppedWhy(seen.map(([, l]) => l).join('\n')) });
}

try {
  if (keeper) {
    const member = await (await host.newContext({ viewport: { width: 390, height: 844 } })).newPage();
    await member.addInitScript(sampleFrameGaps, kGapMs);
    keeperPage = member;
    await member.goto(`https://localhost:${site.port}/?world=1&thin=1`, { timeout: 120000 });
    await joinWorld(member, 'Keeper', '3');
    const until = Date.now() + 180000;
    while (Date.now() < until && !/\[thin\] (stream-first: first frame|frame \d+)|\[net\] start/.test(await log(member))) await sleep(1000);
    if (Date.now() >= until) throw new Error('the member that keeps the fight going never saw it start');
    await sleep(fightSecs * 1000);
  }
  for (let r = 0; r < runs; ++r) await Promise.all(Array.from({ length: visitors }, (_, i) => visit(r * visitors + i + 1, lineOf(i))));
} catch (e) {
  lines.push(`error: ${e.stack || e.message}`);
  process.exitCode = 1;
} finally {
  await host.close().catch(() => {});
  await Promise.all(proxies.map((proxy) => proxy.stop()));
  await site.stop();
  stopAll();
}
writeFileSync(join(out, 'results.json'), JSON.stringify({ mbps, delayMs, browser: browserName, rows }, null, 2) + '\n');
if (args.includes('--json')) console.log(JSON.stringify(rows, null, 2));
else {
  const f = (m) => (m ? `${(m.t / 1000).toFixed(1).padStart(5)} s ${MiB(m.bytes).padStart(5)} MiB` : "      n/a");
  lines.push('mark (s since navigation, MiB over the line by then: site and WebSockets)');
  for (const r of rows) {
    lines.push(`visitor ${r.n}:`);
    for (const k of ['html', 'front', 'button', 'click', 'startNow', 'wasm', 'bootChunks', 'match', 'runtime', 'bootReady', 'firstFrame', 'promoted', 'ownStart', 'fightFrame'])
      lines.push(`  ${k.padEnd(11)} ${f(r.marks[k])}`);
    lines.push(`  disc reads of 100 ms or more: ${r.slowReads.count}, ${(r.slowReads.ms / 1000).toFixed(1)} s in all`);
    const h = r.discTrace.helper, sec = (t) => (t === null ? 'never' : `${(t / 1000).toFixed(2)} s`);
    lines.push(`  helper gets: ${h.hits} hits (${(h.hitMs / 1000).toFixed(1)} s in all, slowest ${h.slowestHitMs} ms), ${h.misses} misses, ${h.unanswered} unanswered, ${h.unknown} answered but unknown which way; pings ${h.pings}, unanswered at ${h.pingsUnanswered.map(sec).join(' ') || 'none'}`);
    const la = r.lobbyAsks;
    lines.push(`  boot's match ask ${sec(la.bootAt)}; lobby asks after it with a new choice (each replaces its fetch unless the warmer ignores lobby asks once the game boots): ${la.count}${la.at.length ? ` at ${la.at.map(sec).join(' ')}` : ''}; warmer stopped ${sec(la.endAt)}`);
    for (const [i, c] of Object.entries(r.discTrace.chunks)) {
      const gets = c.gets.map((g) => `${g.status} at ${sec(g.t)} in ${g.ms === null ? '?' : Math.round(g.ms)} ms`).join(', ') || 'none';
      const looks = c.lookups.map((l) => `${l.hit ? 'hit' : 'miss'} at ${sec(l.t)}`).join(', ') || 'none';
      lines.push(`  boot chunk ${i}: stored ${sec(c.stored)}; helper gets ${gets}; page lookups ${looks}; worker reads ${c.workerPuts.length}`);
    }
    lines.push(`  joins ${r.tries}, promoted on join ${r.promotedTry ?? 'none'} (a later join is the page's retry after a take-out)`);
    lines.push(`  bytes by kind (MiB over the line): ${Object.entries(r.byKind).map(([k, b]) => `${k} ${MiB(b)}`).join(', ')}`);
    lines.push(`  total ${MiB(r.total)} MiB over the line${sharedLine ? ' (every visitor\'s)' : ''}${r.errors.length ? `; page errors: ${r.errors.slice(0, 3).join(' | ')}` : ''}`);
    const fx = r.fetches;
    lines.push(`  match start to first fight frame ${r.matchToFightMs === null ? 'n/a' : `${(r.matchToFightMs / 1000).toFixed(1)} s`}; this page ${MiB(fx.bytes)} MiB over the network, ${fx.chunkFiles} chunk files, ${fx.refetched} fetched more than once (${MiB(fx.refetchedBytes)} MiB extra); match stopped: ${r.stopped ?? 'no'}`);
    const ms = (v) => (v === null ? 'n/a' : `${v} ms`);
    lines.push(`  worst frame gap: joiner on the stream ${ms(r.gaps.joinerStreamMs)}, on its own game ${ms(r.gaps.joinerOwnMs)}, keeper ${ms(r.gaps.keeperMs)}`);
  }
  lines.push(`logs: ${out}`);
  console.log(lines.join('\n'));
}

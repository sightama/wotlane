// ABOUTME: Times a visit to the game on a local copy of the public site behind a throttled line: first visit, repeat visit, and the
// ABOUTME: first visit after a deploy that left the wasm alone, to the title or to a fight, in Chrome or Firefox, with the bytes moved.
import { mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { execFileSync } from 'node:child_process';
import { tmpdir, loadavg } from 'node:os';
import { join } from 'node:path';
import { loadPlaywright, chromiumOptions, firefoxOptions, REPO } from './lib/infra.mjs';
import { startThrottleProxy } from './lib/throttle_proxy.mjs';
import { startProdSite, laterDeploy, ensureChunks, ensureBrotli } from './lib/prod_site.mjs';

const HELP = `Usage: node tools/browser_mp_test/load_probe.mjs [options]
  --dist <dir>     the web dist to measure (default <repo>/runtime/web_dist, from tools/build_web.sh)
  --data <dir>     a folder holding game.iso and SCUS_971.97 (links will do); the chunk files and their brotli copies are made in it
                   (default <repo>/runtime/prod_site/data)
  --browser chromium|firefox|chrome   (default chromium, Playwright's bundled one, headless; chrome is the installed Chrome: it takes the
                   focus on a Mac someone is using, so only with the machine to yourself)
  --mbps N         the line's download rate, shared by every connection (default 20; 0 = no cap)
  --delay MS       one-way delay (default 15, a 30 ms round trip)
  --kind title|fight   what a visit waits for: the game's title (the front panel's Single player pressed at once) or a direct fight
                   (WOTM_MATCH=--fight, with the AI in both seats; default title)
  --fight M,M,S    the fight (default 3,1,1)
  --env K=V        another WOTM_* switch on the game's address (repeatable; only those web/pageenv.js lets through)
  --visits LIST    comma list of: cold (fresh profile), warm (same build again), deploy (a later deploy, same wasm), (default all three)
  --later <dist>   the build the deploy visit opens (default: --dist with another page id and the same wasm); use the build of a
                   change under test, as long as its wasm is the one of --dist
  --expect-wasm-cache  exit 1 unless the warm and deploy visits ran from the wasm kept in the Cache API (the page logs "wasm from the cache"):
                   catches a page that downloads the wasm again, as a direct fight link once did
  --settle S       with --fights: how long the first (title) visit stays on the title after it is ready, the whole-game prefetch running (default 30)
  --fights LIST    ';'-separated WOTM_MATCH specs (e.g. '3,1,1;7,9,8'): a title visit that settles, then each fight in a copy of that profile,
                   timed to the first fight frame: the wait of a player who reads the menus first (replaces --visits)
  --after S        stay S seconds after a fight is ready before the visit ends, so the log holds the music's own lines (default 0)
  --log-dir <dir>  write each visit's page log (the game's [boot] lines with their times) to <dir>/<label>.log
  --timeout S      give up on a visit after S seconds (default 240)
  --out <dir>      where the site and the profiles are made (default <repo>/runtime/load_probe)
A visit's time runs from the navigation to the game log's "[boot] ... ready:" (title) or "[boot] ... ready: stage on screen" (fight: the stage is loaded; the frame counter lines come seconds later).
The site is Caddy with the deploy owner's Caddyfile (WOTLANE_COORD, default ~/projects/wotlane-coord), reached through a throttling
proxy, so Chrome and Firefox see the same line. Local only, headless and muted.`;

const args = process.argv.slice(2);
if (args.includes('-h') || args.includes('--help')) { console.log(HELP); process.exit(0); }
const opt = (name, dflt) => { const i = args.indexOf(`--${name}`); return i >= 0 ? args[i + 1] : dflt; };
const dist = opt('dist', join(REPO, 'runtime/web_dist'));
const data = opt('data', join(REPO, 'runtime/prod_site/data'));
const browserName = opt('browser', 'chromium');
const envExtra = args.map((a, i) => (args[i - 1] === '--env' ? '&' + a : '')).join('');   // more WOTM_* switches for the game (pageenv.js's list)
const titleUrl = (d) => `/b/${pageOf(d)}/${envExtra ? '?' + envExtra.slice(1) : ''}`;
const fightUrl = (d, spec) => `/b/${pageOf(d)}/?WOTM_MATCH=${spec}&WOTM_AIVSAI=1&PS2X_STATS=1${envExtra}`;
const mbps = Number(opt('mbps', '20'));
const delayMs = Number(opt('delay', '15'));
const kind = opt('kind', 'title');
const fightSpec = opt('fight', '3,1,1');
const expectWasmCache = args.includes('--expect-wasm-cache');
const logDir = opt('log-dir', '');
if (logDir) mkdirSync(logDir, { recursive: true });
const fights = opt('fights', '') ? opt('fights', '').split(';') : [];
const settleSecs = Number(opt('settle', '30'));
const afterSecs = Number(opt('after', '0'));
const visits = opt('visits', 'cold,warm,deploy').split(',');
const later = opt('later', '');
const out = opt('out', join(REPO, 'runtime/load_probe'));
const MiB = (n) => (n / (1 << 20)).toFixed(1);

// every chunk number the game's pages ask for (web/boot_chunks.json, web/match_chunks.json): these get their brotli copies
function wantedChunks() {
  const boot = JSON.parse(readFileSync(join(dist, 'boot_chunks.json'), 'utf8'));
  const match = JSON.parse(readFileSync(join(dist, 'match_chunks.json'), 'utf8'));
  const iso = new Set(boot['game.iso']);
  for (const list of Object.values(match.stages)) list.forEach((n) => iso.add(n));
  for (const m of Object.values(match.monsters)) { m.all.forEach((n) => iso.add(n)); m.costumes.flat().forEach((n) => iso.add(n)); }
  return { 'game.iso': [...iso], 'SCUS_971.97': boot['SCUS_971.97'] };
}

mkdirSync(out, { recursive: true });
ensureChunks(data);
await ensureBrotli(data, wantedChunks());
const laterDist = later || laterDeploy(dist, join(out, 'dist_later'), `a later deploy of ${new Date().toISOString()}`);
const pageOf = (d) => JSON.parse(readFileSync(join(d, 'version.json'), 'utf8')).page;
const site = await startProdSite({ dists: [dist, laterDist], data, outDir: join(out, 'site') });
const proxy = await startThrottleProxy({ target: { host: '127.0.0.1', port: site.port }, mbps, delayMs });
const base = `http://localhost:${proxy.port}`;
const pw = await loadPlaywright();
const engine = browserName === 'firefox' ? pw.firefox : pw.chromium;
const launchOpts = browserName === 'firefox' ? firefoxOptions({}) : chromiumOptions({ browser: browserName });
const profile = mkdtempSync(join(tmpdir(), 'wotm-load-'));
const lines = [`${browserName}, ${kind}${kind === 'fight' ? ' ' + fightSpec : ''}, ${mbps ? mbps + ' Mbit/s' : 'no cap'}, ${delayMs * 2} ms round trip; load ${loadavg().map((x) => x.toFixed(1)).join(' ')}`];
const rows = [];

async function visit(label, path, { k = kind, dir = profile, settle = 0 } = {}) {
  const context = await engine.launchPersistentContext(dir, { ...launchOpts, viewport: { width: 960, height: 600 } });
  await context.addInitScript(() => {   // the page's disc channel: bytes the game waited for against the background prefetch's
    window.__disc = { game: 0, background: 0 };
    new BroadcastChannel('wotlane-disc').onmessage = (e) => {
      if (typeof e.data === 'number') window.__disc.game += e.data;
      else if (typeof e.data?.prefetch === 'number') window.__disc.background += e.data.prefetch;
    };
  });
  const page = await context.newPage();
  const wasmBytes = { n: 0 };
  if (browserName !== 'firefox') {
    const cdp = await context.newCDPSession(page);
    await cdp.send('Network.enable');
    const urls = new Map();
    cdp.on('Network.responseReceived', (e) => urls.set(e.requestId, e.response.url));
    cdp.on('Network.loadingFinished', (e) => { if (/\/wotm\.wasm$/.test((urls.get(e.requestId) || '').replace(/\?.*/, ''))) wasmBytes.n += e.encodedDataLength; });
  }
  const before = proxy.stats().bytesDown;
  const t0 = Date.now();
  await page.goto(`${base}${path}`);
  const marks = {};
  const done = k === 'fight' ? /\[boot\].*ready: stage on screen/ : /\[boot\].*ready:/;
  let clicked = false;
  for (;;) {
    if (Date.now() - t0 > (Number(opt("timeout", "240")) * 1000)) { marks.timeout = true; lines.push(`  log tail (${label}): ` + (await page.evaluate(() => (window.wotmLog || []).slice(-8).join(" | ")).catch(() => "unreadable")) + ` state clicked=${clicked}`); break; }
    const state = await page.evaluate(({ done, title }) => {
      const log = window.wotmLog || [];
      const single = document.getElementById('single');
      return { front: !!document.getElementById('monster')?.options.length, canClick: !!single && !single.hidden && single.offsetParent !== null,
        runtime: log.some((l) => /starting the runtime/.test(l)), fromCache: log.some((l) => /wasm compiled from the cache/.test(l)), ready: log.some((l) => new RegExp(done).test(l)), title };
    }, { done: done.source, title: k === 'title' }).catch(() => null);
    if (state) {
      const t = (Date.now() - t0) / 1000;
      if (state.front && marks.front === undefined) marks.front = t;
      if (state.runtime && marks.runtime === undefined) marks.runtime = t;
      if (state.fromCache) marks.fromCache = true;
      if (k === 'title' && state.canClick && !clicked) { clicked = true; await page.click('#single'); }
      if (state.ready) { marks.ready = t; break; }
    }
    await new Promise((r) => setTimeout(r, 100));
  }
  if (!settle && afterSecs && k === 'fight' && marks.ready !== undefined) settle = afterSecs;
  if (settle && marks.ready !== undefined) await new Promise((r) => setTimeout(r, settle * 1000));
  if (logDir) writeFileSync(join(logDir, `${label.replace(/[^a-z0-9,+-]+/gi, '_')}.log`), (await page.evaluate(() => (window.wotmLog || []).join('\n')).catch(() => '')) + '\n');
  const disc = await page.evaluate(() => window.__disc).catch(() => ({ game: 0, background: 0 }));
  const bytes = proxy.stats().bytesDown - before;
  await context.close();
  rows.push({ label, ...marks, bytes, wasm: wasmBytes.n, disc });
}

// a player who reads the menus first: the title with the prefetch running, then each fight from a copy of that profile
async function menuFlow() {
  await visit('title+idle', titleUrl(dist), { k: 'title', settle: settleSecs });
  for (const spec of fights) {
    const copy = mkdtempSync(join(tmpdir(), 'wotm-load-copy-'));
    rmSync(copy, { recursive: true, force: true });
    execFileSync('cp', ['-c', '-R', profile, copy]);
    try { await visit(`fight ${spec}`, fightUrl(dist, spec), { k: 'fight', dir: copy, settle: afterSecs }); }
    finally { rmSync(copy, { recursive: true, force: true }); }
  }
}

try {
  if (fights.length) await menuFlow();
  else {
  if (visits.includes('cold')) await visit('cold', kind === 'fight' ? fightUrl(dist, fightSpec) : titleUrl(dist));
  if (visits.includes('warm')) await visit('warm', kind === 'fight' ? fightUrl(dist, fightSpec) : titleUrl(dist));
  if (visits.includes('deploy')) await visit('deploy', kind === 'fight' ? fightUrl(laterDist, fightSpec) : titleUrl(laterDist));
  }
  const f = (x) => (x === undefined ? '   n/a' : x.toFixed(1).padStart(6));
  lines.push('visit    page usable  runtime start  ready   MiB over the line  wasm MiB  from cache  disc: game / background MiB (uncompressed)');
  for (const r of rows) lines.push(`${r.label.padEnd(14)} ${f(r.front)} s    ${f(r.runtime)} s    ${f(r.ready)} s  ${MiB(r.bytes).padStart(8)}           ${browserName === 'firefox' ? 'n/a' : MiB(r.wasm)}    ${r.fromCache ? 'yes' : 'no '}        ${MiB(r.disc.game)} / ${MiB(r.disc.background)}${r.timeout ? '  TIMEOUT' : ''}`);
} catch (e) {
  lines.push(`error: ${e.stack || e.message}`);
  process.exitCode = 1;
} finally {
  rmSync(profile, { recursive: true, force: true });
  await proxy.stop();
  await site.stop();
}
if (expectWasmCache) {
  const hit = (x) => x.fromCache && (browserName === 'firefox' || x.wasm === 0);   // the page logged the Cache API as the source, and in Chromium no wasm bytes came over the line
  for (const r of rows.filter((x) => x.label !== 'cold' && !hit(x))) { lines.push(`FAILED: the ${r.label} visit did not run from the cached wasm`); process.exitCode = 1; }
}
console.log(lines.join('\n'));

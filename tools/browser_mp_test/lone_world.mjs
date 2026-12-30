// ABOUTME: One page alone in a local world fight on the server clock with no copy (its host never connects), on a slow line and a slow
// ABOUTME: device, for minutes and across a city change: says whether the server took it out and what the page showed meanwhile.
import { appendFileSync, mkdirSync, readdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { spawn } from 'node:child_process';
import { randomBytes } from 'node:crypto';
import { REPO, chromiumOptions, freePort, loadPlaywright, startLagProxy, startLocal, webglRenderer } from './lib/infra.mjs';
import { Player, sleep } from './lib/player.mjs';

const USAGE = `usage: node tools/browser_mp_test/lone_world.mjs --site <web_dist> --data <web_data> [options]
  A local wotm_server with the live world's flags (LIVE_FLAGS) whose copy host never connects (--copy-listen on a port nobody dials:
  every fight's copy fails no-host, as on live while the copy VM sleeps), and one headless muted page that joins the world alone. First
  an unthrottled visit in the same browser profile to a second local server whose world plays --warm-stages: the page, its wasm, boot
  files and that stage's disc chunks are cached, the test stages' are not (a returning visitor whose game is there, as on the phone).
  Then the throttled visit to the test server; the page joins again whenever the join button comes back, as a player would.
  --server <file>     the wotm_server to test (default native/net/build/wotm_server)
  --secs 240          how long the page plays once it joined
  --rotate 180        the world's rotation (--world-rotate, seconds): a city change within --secs
  --stages 11,4       the test world's cities (--world-stages); --warm-stages 1,2 the warm visit's cities (two at least), none among them
  --expect stay       stay: pass when never taken out, with a city change and in a fight at the end; out: pass when taken out both
                      for no_first_frame and for behind_clock (the server before the lone-player rule); behind: pass when taken out for
                      behind_clock (the second old-server setup, with --http-mbps 0); with --cold, join-out: pass
                      when its seat went before its game connected, join-in: pass when its game reached the fight
  --cold              no warm visit: a first time visitor with an empty profile, throttled from the first byte
  --hands-off         never click the join button or the stall card's button for the page (it must join again by itself; with
                      --expect stay, the city changes too); with --cold, --expect self-rejoin: pass when its seat went before its
                      game connected, it said why and reached a fight by itself (self-rejoin needs --hands-off)
  --rtt 245           the page's round trip to the server, ms (a lag proxy link)
  --http-mbps 1.4     the page's downloads (the disc read over the network) at most this many megabits/s, on the test visit (the warm one is not held back); 0: not held back
  --spin 0            WOTM_FRAMESPIN=<ms> for the page's game: a slower device (0: none)
  --browser chromium  chromium (software GL: a slow device already) or chromium-gpu
  --out <dir>         default runtime/lone_world/<time>: server.log, diag/, page.log, summary.json
Prints the server's take-outs and their reasons, the fights the page started, the city changes, the page's game frames a second (its
diag reports), its reloads and rejoins, the stall texts it showed and the disc chunks cached before and during the test. Exit 0 when
the arm passed (--expect).`;

function parseArgs(argv) {
  const o = { site: '', data: '', server: join(REPO, 'native/net/build/wotm_server'), secs: 240, rotate: 180, rtt: 245, httpMbps: 1.4, spin: 0,
    stages: '11,4', warmStages: '1,2', expect: 'stay', cold: false, handsOff: false, browser: 'chromium', out: join(REPO, 'runtime/lone_world', new Date().toISOString().replace(/[:.]/g, '-')) };
  for (let i = 0; i < argv.length; i++) {
    const a = argv[i], v = () => { if (i + 1 >= argv.length) { console.error(`${a} needs a value\n${USAGE}`); process.exit(2); } return argv[++i]; };
    if (a === '--site') o.site = v();
    else if (a === '--data') o.data = v();
    else if (a === '--server') o.server = v();
    else if (a === '--secs') o.secs = Number(v());
    else if (a === '--rotate') o.rotate = Number(v());
    else if (a === '--rtt') o.rtt = Number(v());
    else if (a === '--http-mbps') o.httpMbps = Number(v());
    else if (a === '--spin') o.spin = Number(v());
    else if (a === '--stages') o.stages = v();
    else if (a === '--warm-stages') o.warmStages = v();
    else if (a === '--expect') o.expect = v();
    else if (a === '--cold') o.cold = true;
    else if (a === '--hands-off') o.handsOff = true;
    else if (a === '--browser') o.browser = v();
    else if (a === '--out') o.out = v();
    else if (a === '-h' || a === '--help') { console.log(USAGE); process.exit(0); }
    else { console.error(`unknown option ${a}\n${USAGE}`); process.exit(2); }
  }
  if (!o.site || !o.data) { console.error(USAGE); process.exit(2); }
  if (!['chromium', 'chromium-gpu'].includes(o.browser)) { console.error('--browser: chromium or chromium-gpu'); process.exit(2); }
  if (!['stay', 'out', 'behind', 'join-out', 'join-in', 'self-rejoin'].includes(o.expect)) { console.error('--expect: stay, out, behind, join-out, join-in or self-rejoin'); process.exit(2); }
  if (['join-out', 'join-in', 'self-rejoin'].includes(o.expect) !== o.cold) { console.error('--expect join-out, join-in and self-rejoin go with --cold, stay and out without it'); process.exit(2); }
  if (o.expect === 'self-rejoin' && !o.handsOff) { console.error('--expect self-rejoin goes with --hands-off'); process.exit(2); }
  if (o.warmStages.split(',').some((s) => o.stages.split(',').includes(s))) { console.error('--warm-stages must share no city with --stages'); process.exit(2); }
  return o;
}

// what the server log says about the page ("Lone"): take-outs, fights started with it, city changes
export function serverEvents(log) {
  const lines = log.split('\n');
  return {
    takenOut: lines.filter((l) => /Lone.*taken out|Lone's game did not run/.test(l)),
    fights: lines.filter((l) => /lobby WRLD: match with .*Lone/.test(l)).length,
    rotations: lines.filter((l) => /the world moves to stage/.test(l)).length,
    reached: lines.filter((l) => /Lone reached the match/.test(l)).length,
    // its seat went before its game ever connected (joinTimeoutMs: a first visit still downloading)
    leftUnconnected: (() => {
      const left = lines.findIndex((l) => /Lone left the match \(neutral from frame 0\)/.test(l));
      const reached = lines.findIndex((l) => /Lone reached the match/.test(l));
      return left >= 0 && (reached < 0 || left < reached);
    })(),
  };
}

// whether the page is in a fight at the end: it reached one after the last city change and has not left it since
export function inFightAtEnd(log) {
  const since = log.split('the world moves to stage').pop();
  return since.lastIndexOf('Lone reached the match') > since.lastIndexOf('Lone left the match');
}

// why the server took the page out (its diag event=dropped reasons), in order
export function droppedReasons(diagText) {
  return diagText.split('\n').map((l) => / event=dropped player=Lone reason=([a-z_]+)/.exec(l)?.[1]).filter(Boolean);
}

// the arm's verdict: the old server must take the page out both ways (or, behind, for falling behind its clock: a second setup whose
// page downloads unthrottled, so its first frame comes in time and only its slow game is left); the new one must keep it in, across a city change, to the end;
// a first time visitor (--cold): the old server lets its seat go while it downloads (join-out), the new one lets it in (join-in);
// with --hands-off, self-rejoin: its seat went, the page said why and joined a fight again by itself (web/world.js seatLetGo)
export function armPassed({ expect, reasons, rotations, inFight, reached = 0, leftUnconnected = false, notes = [] }) {
  if (expect === 'self-rejoin') return leftUnconnected && reached > 0 && notes.some((n) => /took too long to load/.test(n));
  if (expect === 'join-out') return leftUnconnected && reached === 0;
  if (expect === 'join-in') return reached > 0;
  if (expect === 'out') return reasons.includes('no_first_frame') && reasons.includes('behind_clock');
  if (expect === 'behind') return reasons.includes('behind_clock');
  return reasons.length === 0 && rotations > 0 && inFight;
}

// the live world server's flags (server.env on wotlane-small), less the copy VM's wake and the voice
const LIVE_FLAGS = ['--world', '--world-vote', '45', '--world-park-seats', '--clock-own-start', '--copy-stall-keeps-seats', '--copy-restart',
  '--server-clock', '--thin-stream'];

// a page with nothing of the site, for Player.open (it waits for the monster picker) before a cold visit: nothing is fetched or cached
const BLANK_FRONT = 'data:text/html,<input id="name"><select id="monster"><option>3</option></select>';

// the page's storage use and quota, MB (navigator.storage.estimate)
async function storageMb(page) {
  return page.evaluate(async () => {
    const e = await navigator.storage.estimate();
    return { usage: Math.round(e.usage / 1048576), quota: Math.round(e.quota / 1048576) };
  }).catch(() => null);
}

// the disc chunks (1 MiB each) the page keeps in its Cache API (disc_cache.js), all files
async function cachedDiscChunks(page) {
  return page.evaluate(async () => {
    let n = 0;
    for (const name of await caches.keys()) if (name.includes('game.iso')) n += (await (await caches.open(name)).keys()).length;
    return n;
  }).catch(() => -1);
}

// the page's game frames a second over its periodic diag reports in a fight (frame above 0)
export function pageGfps(diagText) {
  return diagText.split('\n').filter((l) => l.includes('src=client') && l.includes('why=periodic') && / frame=[1-9]/.test(l))
    .map((l) => Number(/ gfps=([0-9.]+)/.exec(l)?.[1])).filter((g) => Number.isFinite(g));
}

async function main() {
  const o = parseArgs(process.argv.slice(2));
  mkdirSync(o.out, { recursive: true });
  const diagDir = join(o.out, 'diag');
  rmSync(diagDir, { recursive: true, force: true });   // a run in a folder used before reads only its own server's diagnostics
  rmSync(join(o.out, 'page.log'), { force: true });   // appended to line by line
  const secret = join(o.out, 'copy.secret');
  writeFileSync(secret, randomBytes(16).toString('hex') + '\n');
  const build = JSON.parse(readFileSync(join(o.site, 'version.json'), 'utf8')).sim;
  const worldArgs = async (stages) => [...LIVE_FLAGS, '--world-build', build, '--world-rotate', String(o.rotate), '--world-stages', stages,
    '--copy-secret-file', secret, '--copy-listen', `127.0.0.1:${await freePort()}`];
  const warmLog = join(o.out, 'warm_server.log');
  const profile = join(o.out, 'profile');
  const notes = [];
  let reloads = -1, rejoins = 0, code = 1, warmChunks = -1, warmStorage = null;
  // started inside the try, so a start that fails leaves nothing running
  let target = null, warm = null, proxy = null, browser = null, warmText = '', warmWs = 0;
  try {
    target = await startLocal({ site: o.site, data: o.data, server: o.server, outDir: o.out, diagDir, serverArgs: await worldArgs(o.stages) });
    if (!o.cold) {
      // the warm visit's server: same page origin (the web server above), so the same caches
      warmWs = await freePort();
      warm = spawn(o.server, ['--port', String(await freePort()), '--ws-port', String(warmWs), ...(await worldArgs(o.warmStages))],
        { stdio: ['ignore', 'pipe', 'pipe'] });
      warm.stdout.on('data', (d) => { warmText += d; });
      warm.stderr.on('data', (d) => { warmText += d; });
      // a server that refuses its flags exits at once: say so with its own words, not a page that waits for a join button
      for (const until = Date.now() + 10000; !/WebSocket \(browser\) lobby/.test(warmText); await sleep(100))
        if (warm.exitCode !== null || Date.now() > until) throw new Error(`the warm visit's server did not start:\n${warmText}`);
    }
    proxy = await startLagProxy({ wsPort: target.wsPort, links: [{ rtt: o.rtt, jitter: 0 }], spikes: [], losses: [], uplinks: [], logPath: join(o.out, 'proxy.log') });
    const pw = await loadPlaywright();
    // a persistent profile, as a phone's browser has: an incognito context's small storage quota stops the disc cache (disc_cache.js
    // stores nothing past 90 % of the quota) after the warm visit, and the test stage's chunks would never be kept
    browser = await pw.chromium.launchPersistentContext(profile, { ...chromiumOptions({ browser: o.browser }), viewport: { width: 640, height: 900 } });
    const url = `http://127.0.0.1:${target.webPort}/?server=ws://127.0.0.1:${proxy.ports[0]}&WOTM_AIVSAI=1&world=1`;
    const warmUrl = `http://127.0.0.1:${target.webPort}/?server=ws://127.0.0.1:${warmWs}&WOTM_AIVSAI=1&world=1`;
    // the game's and the page's own lines go to window.wotmLog (web/boot.js), not to the console: each one pushed there is echoed to it
    await browser.addInitScript(() => {
      Object.defineProperty(window, 'wotmLog', {
        configurable: true,
        get() { return this.wotmLogLines; },
        set(lines) {
          const push = lines.push.bind(lines);
          lines.push = (...more) => { for (const l of more) console.debug(`[log] ${l}`); return push(...more); };
          this.wotmLogLines = lines;
        },
      });
    });
    // every line the page prints, the lines just before a reload included (the page's own log is read every 2 s and starts over on a reload)
    browser.on('console', (m) => appendFileSync(join(o.out, 'page.log'), `${new Date().toISOString().slice(11, 23)} ${m.text()}\n`));
    const p = await Player.open(null, { context: browser, name: 'Lone', index: 0, monster: 3, url: o.cold ? BLANK_FRONT : warmUrl, env: o.spin > 0 ? { WOTM_FRAMESPIN: String(o.spin) } : {} });
    // warm visit: unthrottled, until the page's game reached the warm fight and played 15 s of it (5 min at most)
    if (!o.cold) {
      await p.page.locator('#joinWorld:not([hidden])').waitFor({ timeout: 60000 });
      await p.page.click('#joinWorld');
      const warmUntil = Date.now() + 300000;
      while (!/Lone reached the match/.test(warmText) && Date.now() < warmUntil) await sleep(1000);
      if (!/Lone reached the match/.test(warmText)) throw new Error('the warm visit never reached its fight (warm_server.log)');
      await sleep(15000);
      warmChunks = await cachedDiscChunks(p.page);
      warmStorage = await storageMb(p.page);
      console.log(`warm visit: stages ${o.warmStages}, ${warmChunks} disc chunk(s) cached, storage ${warmStorage?.usage} of ${warmStorage?.quota} MB`);
      await p.page.goto('about:blank');
      warm.kill('SIGTERM');
    }
    if (o.httpMbps > 0) {
      const cdp = await p.page.context().newCDPSession(p.page);
      await cdp.send('Network.enable');
      await cdp.send('Network.emulateNetworkConditions', { offline: false, latency: 0, downloadThroughput: (o.httpMbps * 1e6) / 8, uploadThroughput: -1 });
    }
    await p.page.goto(url);
    const renderer = await webglRenderer(p.page);
    console.log(`page draws with ${renderer || 'no renderer named'}`);
    p.page.on('load', () => { ++reloads; });
    reloads = 0;
    await p.page.locator('#joinWorld:not([hidden])').waitFor({ timeout: 240000 });
    await p.page.fill('#name', 'Lone');   // a cold profile has no name kept from a visit before
    await p.page.selectOption('#monster', '3');
    await p.page.click('#joinWorld');
    await p.toGameViewport().catch(() => {});
    const testStartChunks = await cachedDiscChunks(p.page);
    const until = Date.now() + o.secs * 1000;
    let last = '', stopped = false;   // stopped: the page showed that its match stopped, since the last join by hand
    while (Date.now() < until) {
      // the stall line and the front message as the player sees them, each change once
      const seen = await p.page.evaluate(() => {
        const vis = (id) => { const e = document.getElementById(id); return e && e.offsetParent !== null ? e.textContent.trim() : ''; };
        return [vis('stallText'), vis('frontMsg')].filter(Boolean).join(' | ');
      }).catch(() => '(page reloading)');
      if (seen && seen !== last) { notes.push(`${new Date().toISOString().slice(11, 19)} ${seen}`); last = seen; }
      stopped = stopped || /The match stopped/.test(seen);
      // a player whose match stopped goes back to the front page (the stall card's button reloads it) and joins again there
      if (!o.handsOff && stopped && await p.page.locator('#leaveMatch').isVisible().catch(() => false)) await p.page.click('#leaveMatch').catch(() => {});
      if (!o.handsOff && stopped && await p.page.locator('#joinWorld:not([hidden])').isVisible().catch(() => false)) {
        await p.page.click('#joinWorld').catch(() => {});
        notes.push(`${new Date().toISOString().slice(11, 19)} (joined again)`);
        stopped = false;
        ++rejoins;
      }
      await sleep(o.handsOff ? 500 : 2000);   // the line before a rejoin shows for about 1.2 s
    }
    const ev = serverEvents(target.serverLog());
    const diagText = readdirSync(diagDir, { recursive: true }).map(String).filter((f) => f.endsWith('.log')).map((f) => readFileSync(join(diagDir, f), 'utf8')).join('\n');
    const gfps = pageGfps(diagText);
    const median = gfps.length ? [...gfps].sort((a, b) => a - b)[gfps.length >> 1] : NaN;
    const inFight = inFightAtEnd(target.serverLog());
    const reasons = droppedReasons(diagText);
    const endChunks = await cachedDiscChunks(p.page);
    const summary = { options: o, build, renderer, ...ev, takenOutCount: ev.takenOut.length, reasons, gfpsMedian: median, gfpsReports: gfps.length,
      reloads, rejoins, inFightAtEnd: inFight, discChunks: { warm: warmChunks, testStart: testStartChunks, end: endChunks }, storageMb: { warm: warmStorage, end: await storageMb(p.page) }, notes };
    writeFileSync(join(o.out, 'summary.json'), JSON.stringify(summary, null, 2));
    console.log(`taken out ${ev.takenOut.length}x${ev.takenOut.length ? ': ' + ev.takenOut.map((l) => l.replace(/^.*lobby WRLD: /, '')).join(' / ') : ''}`);
    console.log(`fights with the page ${ev.fights}, reached ${ev.reached}, city changes ${ev.rotations}, in a fight at the end ${inFight}`);
    console.log(`page gfps median ${Number.isFinite(median) ? median.toFixed(1) : '-'} over ${gfps.length} reports; reloads ${reloads}`);
    console.log(`take-out reasons: ${reasons.join(', ') || '-'}; rejoins ${rejoins}; disc chunks cached: warm ${warmChunks}, test start ${testStartChunks}, end ${endChunks}`);
    for (const n of notes) console.log(`page: ${n}`);
    console.log(`results: ${o.out}`);
    const passed = armPassed({ expect: o.expect, reasons, rotations: ev.rotations, inFight, reached: ev.reached, leftUnconnected: ev.leftUnconnected, notes });
    console.log(`arm ${o.expect}: ${passed ? 'passed' : 'FAILED'}`);
    code = passed ? 0 : 1;
  } finally {
    if (warm && warm.exitCode === null) warm.kill('SIGTERM');
    if (warm) writeFileSync(warmLog, warmText);
    await browser?.close().catch(() => {});
    rmSync(profile, { recursive: true, force: true });   // hundreds of MB of cached disc
    proxy?.stop?.();
    await target?.stop();
  }
  process.exit(code);
}

if (import.meta.url === `file://${process.argv[1]}`) main().catch((e) => { console.error(e.stack || String(e)); process.exit(1); });

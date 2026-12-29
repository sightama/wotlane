// ABOUTME: Measures the input latency of an online match: N browser tabs on a local wotm_server (or a live site's world with --url), each
// ABOUTME: behind its own latency proxy link (round trip, jitter, spikes), pressing a button now and then; prints each player's latency stages.
import { execFileSync } from 'node:child_process';
import { lookup } from 'node:dns/promises';
import { existsSync, mkdirSync, readdirSync, readFileSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { REPO, chromiumOptions, launchBrowsers, launchFirefox, loadPlaywright, startLagProxy, startLocal, webglRenderer } from './lib/infra.mjs';
import { browsersToLaunch, tabBrowsers, tabDrawsAsAsked } from './lib/tabs.mjs';
import { Player, sleep } from './lib/player.mjs';
import { formLobby, startMatch, waitAll, hasStart, stopped, MONSTER_IDS } from './lib/session.mjs';
import { latencySummary } from './lib/latency.mjs';

const USAGE = `Usage: node tools/browser_mp_test/latency.mjs [options]
  --players 4              tabs in the match (2 to 8; 3 or more play at 30 Hz)
  --rtt 60,60,60,70        each player's round trip to the server, ms (one value: everyone)
  --jitter 15,15,15,300    each player's link jitter, ms, spread evenly around the round trip (one value: everyone)
  --spike 4:6:160:400      player 4 (1-based) gets +160 ms for 400 ms every 6 s (repeatable)
  --loss 4:3               player 4's link loses 3% of what it carries, each way (TCP: a retransmission later; repeatable)
  --uplink 4:256           player 4's uplink sends 256 kbit/s at most (a slow upload; repeatable)
  --player-env 4:NAME=VALUE  a game environment variable for player 4 only (WOTM_FRAMESPIN=<ms>: a starved CPU; repeatable)
  --join-after S           with --world: the last tab joins S seconds after the fight starts (a drop-in joiner)
  --secs 90                seconds of play once every tab has started
  --press-ms 700           mean time between one tab's presses (each a 120 ms tap of Space, the cross button)
  --browser chromium|chromium-gpu|chrome|brave  --firefox K (the last K tabs use Playwright's Firefox)  --headed  --unlock-frames
  --software-gl K          the K tabs before the Firefox ones open in a headless Playwright Chromium drawing with software GL (SwiftShader):
                           a slow device, well under 60 frames a second (local only)
  --site <dir>  --data <dir>  --server <file>   as in run.mjs (defaults: <repo>/runtime/web_dist, <repo>/runtime/web_data,
                                                native/net/build/wotm_server)
  --env NAME=VALUE         a game environment variable for every tab (repeatable; test only, as run.mjs adds WOTM_PADLOG)
  --http-mbps M            limit each Chromium tab's downloads to M megabits/s once its page has loaded (the disc as a slow line gets it)
  --lobby-secs S           wait S seconds in the formed lobby before the start (players idle there while the others join)
  --world                  the tabs join the global world instead of a lobby: a world fight (8 seats, bots in the free ones, 30 Hz)
                           with the server's own copy of it (--sim-exe: <runtime>/build_dev, its discroot ELF and ISO)
  --clock                  with --world: the server clock (wotm_server --server-clock, docs/ONLINE.md "The server clock")
  --thin                   with --world: the copy records its drawing for thin clients (wotm_server --thin-stream, as in prod)
  --server-arg ARG         one more wotm_server argument for a local run (repeatable; --server-arg --clock-own-start)
  --runtime <dir>          the runtime folder the copy comes from (default <repo>/runtime)
  --url <site>             live: the tabs join that site's global world (its server, its copy and clock as deployed; nothing starts here).
                           A player whose --rtt is above 0 (default: none) reaches the site's direct WebSocket host (ws.<host>, the page's ?path=direct)
                           through a local latency proxy link adding that round trip on top of its own path (its own Chromium,
                           --host-resolver-rules: TLS stays end to end); 0: straight. --firefox, --spike and --http-mbps: local only
  --vm <name:zone:project> live: the VM whose diagnostics files (/var/log/private/wotlane) are fetched with gcloud compute ssh
                           (default wotlane-server:us-east1-b:heylane-c6002)
  --out <dir>              results (default <repo>/runtime/latency/<time>): summary.json, the diag files, each tab's log (P1.log...),
                           server.log, proxy.log
The game's AI plays every seat (WOTM_AIVSAI=1), so the match runs on its own; live (--url) it does not (the copy's configuration must match), the bots do; the presses only feed the latency probe (they reach
the game like any press). Run under caffeinate -dis on a Mac (display sleep freezes tabs).`;

function parseArgs(argv) {
  const o = { players: 4, rtt: [60], jitter: [15], spikes: [], losses: [], uplinks: [], playerEnv: {}, joinAfter: 0, serverArgs: [], secs: 90, pressMs: 700, browser: 'chromium', firefox: 0, softwareGl: 0, headed: false,
    unlockFrames: false, env: {}, httpMbps: 0, lobbySecs: 0, world: false, clock: false, runtime: join(REPO, 'runtime'), url: '', vm: 'wotlane-server:us-east1-b:heylane-c6002',
    site: join(REPO, 'runtime/web_dist'), data: join(REPO, 'runtime/web_data'), server: join(REPO, 'native/net/build/wotm_server'),
    out: join(REPO, 'runtime/latency', new Date().toISOString().replace(/[:.]/g, '-')) };
  for (let i = 2; i < argv.length; i++) {
    const a = argv[i], v = () => argv[++i];
    if (a === '--help' || a === '-h') { console.log(USAGE); process.exit(0); }
    else if (a === '--players') o.players = Number(v());
    else if (a === '--rtt') { o.rtt = v().split(',').map(Number); o.rttGiven = true; }
    else if (a === '--jitter') o.jitter = v().split(',').map(Number);
    else if (a === '--spike') o.spikes.push(v());
    else if (a === '--loss') o.losses.push(v());
    else if (a === '--uplink') o.uplinks.push(v());
    else if (a === '--player-env') { const [p, ...kv] = v().split(':'); const [k, ...rest] = kv.join(':').split('='); (o.playerEnv[Number(p) - 1] ??= {})[k] = rest.join('='); }
    else if (a === '--join-after') o.joinAfter = Number(v());
    else if (a === '--secs') o.secs = Number(v());
    else if (a === '--press-ms') o.pressMs = Number(v());
    else if (a === '--browser') o.browser = v();
    else if (a === '--firefox') o.firefox = Number(v());
    else if (a === '--software-gl') o.softwareGl = Number(v());
    else if (a === '--headed') o.headed = true;
    else if (a === '--unlock-frames') o.unlockFrames = true;
    else if (a === '--site') o.site = v();
    else if (a === '--data') o.data = v();
    else if (a === '--server') o.server = v();
    else if (a === '--out') o.out = v();
    else if (a === '--http-mbps') o.httpMbps = Number(v());
    else if (a === '--lobby-secs') o.lobbySecs = Number(v());
    else if (a === '--world') o.world = true;
    else if (a === '--clock') o.world = o.clock = true;
    else if (a === '--thin') o.world = o.thin = true;
    else if (a === '--server-arg') o.serverArgs.push(v());
    else if (a === '--runtime') o.runtime = v();
    else if (a === '--url') o.url = v();
    else if (a === '--vm') o.vm = v();
    else if (a === '--env') { const [k, ...rest] = v().split('='); o.env[k] = rest.join('='); }
    else { console.error(`unknown option ${a}\n${USAGE}`); process.exit(2); }
  }
  if (!(o.players >= 2 && o.players <= 8)) { console.error('--players: 2 to 8'); process.exit(2); }
  try {
    o.tabs = tabBrowsers({ players: o.players, firefox: o.firefox, softwareGl: o.softwareGl });
  } catch (e) {
    console.error(e.message);
    process.exit(2);
  }
  if (o.url && (o.firefox > 0 || o.softwareGl > 0 || o.spikes.length || o.losses.length || o.uplinks.length || o.joinAfter > 0 || o.httpMbps > 0 || o.clock)) {
    console.error('--url: --firefox, --software-gl, --spike, --loss, --uplink, --join-after, --http-mbps and --clock are local only');
    process.exit(2);
  }
  if (o.joinAfter > 0 && !o.world) { console.error('--join-after needs --world'); process.exit(2); }
  if (o.url) {
    o.world = true;
    if (!o.rttGiven) o.rtt = [0];   // live: everyone on their own path unless a round trip is added
    if (Object.keys(o.env).length)   // the server's copy runs with the site's settings only: one in its configuration hash makes it leave
      console.error(`WARNING: --env ${Object.keys(o.env).join(',')} reaches the tabs only; a variable in the configuration hash (native/net/wotm_confighash.hpp) gets the server's copy taken out`);
  }
  return o;
}

// limits a Chromium page's downloads to `mbps` (DevTools network emulation; no added latency: the proxy links model the round trip)
async function throttle(page, mbps) {
  const cdp = await page.context().newCDPSession(page);
  await cdp.send('Network.enable');
  await cdp.send('Network.emulateNetworkConditions', { offline: false, latency: 0, downloadThroughput: (mbps * 1e6) / 8, uploadThroughput: -1 });
}

// taps Space at random intervals around `meanMs` until `until`
async function pressLoop(player, meanMs, until) {
  await player.focusGame();
  while (Date.now() < until && !player.closed) {
    await player.page.keyboard.down('Space').catch(() => {});
    await sleep(120);
    await player.page.keyboard.up('Space').catch(() => {});
    await sleep(meanMs * (0.5 + Math.random()));
  }
}

const fmt = (x) => (x === undefined ? '-' : x.toFixed(1));

async function main() {
  const o = parseArgs(process.argv);
  mkdirSync(o.out, { recursive: true });
  const diagDir = join(o.out, 'diag');
  const pw = await loadPlaywright();
  // a world fight: the server's copy runs it headless (and the clock, with --clock); the countdown leaves every tab time to join
  const rttOf = (i) => o.rtt[Math.min(i, o.rtt.length - 1)];
  const jitterOf = (i) => o.jitter[Math.min(i, o.jitter.length - 1)];
  let target = null, proxy = null, siteProxy = null, chromium = null, firefox = null, softwareGl = null;
  const farBrowsers = [], tag = Math.random().toString(16).slice(2, 6);
  const urlOf = [];   // each tab's page
  let far = [];      // live: the players behind a proxy link
  const players = [];
  const renderers = {};   // each tab's WebGL renderer, as its page names it (summary.json)
  try {   // from the first proxy or browser on: whatever started is stopped in the finally, an error or not
    if (o.url) {
      // live: the site's world as deployed. A far player (--rtt above 0) reaches the site through its own proxy links, one to the direct
      // WebSocket host and one to the site's own host (the page falls back to it when the direct host is slow to answer): its Chromium
      // resolves each host to its link's port and the proxy forwards the TLS bytes to the host's address, unchanged. Either path has the round trip
      const site = new URL(o.url), wsHost = `ws.${site.hostname}`;
      far = Array.from({ length: o.players }, (_, i) => i).filter((i) => rttOf(i) > 0);
      if (far.length) {
        const farLinks = far.map((i) => ({ rtt: rttOf(i), jitter: jitterOf(i) }));
        proxy = await startLagProxy({ to: `${(await lookup(wsHost, { family: 4 })).address}:443`, links: farLinks, logPath: join(o.out, 'proxy.log') });
        siteProxy = await startLagProxy({ to: `${(await lookup(site.hostname, { family: 4 })).address}:443`, links: farLinks,
          logPath: join(o.out, 'proxy-site.log') });
      }
      [chromium] = await launchBrowsers(pw, { n: 1, browser: o.browser, headed: o.headed, unlockFrames: o.unlockFrames });
      for (let i = 0; i < o.players; i++) {
        const page = new URL(site.href);
        page.searchParams.set('world', '1');
        // no WOTM_AIVSAI here: it is part of the fight's configuration hash, and the server's copy (as real players) runs without it, so the
        // copy would be taken out for a differing configuration. The world's bots keep the fight going; the presses feed the probe
        const link = far.indexOf(i);
        if (link >= 0) {
          page.searchParams.set('path', 'direct');
          const opts = chromiumOptions({ browser: o.browser, headed: o.headed, unlockFrames: o.unlockFrames });
          opts.args.push(`--host-resolver-rules=MAP ${wsHost} 127.0.0.1:${proxy.ports[link]}, MAP ${site.hostname} 127.0.0.1:${siteProxy.ports[link]}`);
          farBrowsers[i] = await pw.chromium.launch(opts);
        }
        urlOf.push(page.href);
      }
      console.log(`live: ${site.origin}; far: ${far.map((i) => `P${i + 1} +${rttOf(i)} ms`).join(', ') || 'none'}`);
    } else {
      const exe = join(o.runtime, 'build_dev/ps2xRuntime/wotm'), elf = join(o.runtime, 'discroot/SCUS_971.97'), isoFile = join(o.runtime, '.wotm_iso');
      if (o.world && !(existsSync(exe) && existsSync(elf) && existsSync(isoFile))) { console.error(`--world: no ${exe}, ${elf} or ${isoFile}`); process.exit(2); }
      const serverArgs = o.world ? ['--world', '--world-bots', '--world-wait', '30', '--sim-exe', exe, '--sim-elf', elf, '--sim-iso', readFileSync(isoFile, 'utf8').trim(),
        '--sim-log', o.out, '--sim-env', 'WOTM_AIVSAI=1', ...(o.clock ? ['--server-clock'] : []), ...(o.thin ? ['--thin-stream'] : [])] : [];
      serverArgs.push(...o.serverArgs);
      target = await startLocal({ site: o.site, data: o.data, server: o.server, outDir: o.out, diagDir, serverArgs });
      // one link per tab: link i listens on proxy.ports[i]
      const links = Array.from({ length: o.players }, (_, i) => ({ rtt: rttOf(i), jitter: jitterOf(i) }));
      proxy = await startLagProxy({ wsPort: target.wsPort, links, spikes: o.spikes, losses: o.losses, uplinks: o.uplinks, logPath: join(o.out, 'proxy.log') });
      const launch = browsersToLaunch(o.tabs);   // only those some tab uses (with every tab in Firefox, no Chromium starts)
      if (launch.includes('main'))
        [chromium] = await launchBrowsers(pw, { n: o.players, browser: o.browser, headed: o.headed, unlockFrames: o.unlockFrames });
      firefox = launch.includes('firefox') ? await launchFirefox(pw, { headed: o.headed }) : null;
      // a slow device: Playwright's Chromium, headless, drawing with SwiftShader (chromiumOptions' default for it, muted as every launch)
      softwareGl = launch.includes('software-gl') ? await pw.chromium.launch(chromiumOptions({ browser: 'chromium' })) : null;
      for (let i = 0; i < o.players; i++)
        urlOf.push(`http://127.0.0.1:${target.webPort}/?server=ws://127.0.0.1:${proxy.ports[i]}&WOTM_AIVSAI=1${o.world ? '&world=1' : ''}`);
    }
    for (let i = 0; i < o.players; i++) {
      const browser = farBrowsers[i] ?? { main: chromium, firefox, 'software-gl': softwareGl }[o.tabs[i]];
      players.push(await Player.open(browser, { name: o.url ? `P${i + 1}-${tag}` : `P${i + 1}`, index: i, monster: MONSTER_IDS[i], url: urlOf[i], env: { ...o.env, ...(o.playerEnv[i] ?? {}) },
        viewport: { width: 640, height: 900 }, gameViewport: { width: 640, height: 400 } }));
      const p = players[players.length - 1];
      renderers[p.name] = await webglRenderer(p.page);
      console.log(`${p.name} (${o.tabs[i] === 'main' ? o.browser : o.tabs[i]}) draws with ${renderers[p.name] || 'no renderer named'}`);
      // a chromium-gpu tab drawing in software would be a slow device and void what the run measures
      if (!tabDrawsAsAsked(o.tabs[i], o.browser, renderers[p.name]))
        throw new Error(`${p.name} (chromium-gpu) draws in software, not on the graphics card: ${renderers[p.name] || 'no renderer named'}`);
    }
    if (o.httpMbps > 0) await Promise.all(players.filter((p, i) => i < o.players - o.firefox).map((p) => throttle(p.page, o.httpMbps)));
    let code = 'WRLD';
    const joiner = o.joinAfter > 0 ? players[players.length - 1] : null;   // --join-after: drops in later
    const starters = players.filter((p) => p !== joiner);
    if (o.world) {   // every tab joins the world; its countdown starts the fight
      for (const p of starters) {
        await p.page.locator('#joinWorld:not([hidden])').waitFor({ timeout: 60000 });
        await p.page.click('#joinWorld');
      }
      await Promise.all(starters.map((p) => p.toGameViewport()));
      const started = await waitAll(starters, (p) => hasStart(p) || stopped(p), { timeoutMs: 240000 });
      if (!started.ok) throw new Error(`world fight did not start on ${started.missing.join(', ')}`);
      if (joiner)
        setTimeout(async () => {   // the joiner drops into the running fight; its presses start with everyone's and reach the game once seated
          try {
            await joiner.page.locator('#joinWorld:not([hidden])').waitFor({ timeout: 60000 });
            await joiner.page.click('#joinWorld');
            await joiner.toGameViewport();
            console.log(`${joiner.name} joined the fight in progress`);
          } catch (e) {
            console.error(`WARNING: ${joiner.name} could not join: ${e.message}`);
          }
        }, o.joinAfter * 1000);
    } else {
      const lobby = await formLobby(players);
      if (!lobby.ok) throw new Error(`lobby: ${lobby.detail}`);
      if (o.lobbySecs > 0) await sleep(o.lobbySecs * 1000);
      const started = await startMatch(players);
      if (!started.ok) throw new Error(`match did not start on ${started.missing.join(', ')}`);
      code = lobby.code;
    }
    console.log(`match ${code} started${o.clock ? ' on the server clock' : ''}; ${o.secs} s of presses`);
    const until = Date.now() + o.secs * 1000;
    await Promise.all(players.map((p) => pressLoop(p, o.pressMs, until)));
    await Promise.all(players.map((p) => p.page.evaluate(() => window.wotmDiagFinish?.()).catch(() => {})));
    await sleep(1000);
  } finally {
    for (const p of players) {
      await p.pollLog();
      writeFileSync(join(o.out, `${p.name}.log`), p.logText);
      await p.close().catch(() => {});
    }
    await chromium?.close().catch(() => {});
    await firefox?.close().catch(() => {});
    await softwareGl?.close().catch(() => {});
    for (const b of farBrowsers) await b?.close().catch(() => {});
    proxy?.stop();
    siteProxy?.stop();
    await target?.stop();
  }
  if (o.url) {
    // the server's diagnostics files are on its VM: the newest world fights' files that name this run's players
    const [vm, zone, project] = o.vm.split(':');
    const cmd = `sudo sh -c 'cd /var/log/private/wotlane && for f in $(ls -t *-WRLD-match.log | head -12); do grep -q -- "-${tag}" "$f" && cat "$f"; done; true'`;   // true: the last file not naming them is no failure
    mkdirSync(diagDir, { recursive: true });
    let fetched = '';
    try {
      fetched = execFileSync('gcloud', ['compute', 'ssh', vm, '--zone', zone, '--project', project, '--tunnel-through-iap', '--quiet',
        '--command', cmd], { encoding: 'utf8', maxBuffer: 256 * 1024 * 1024, stdio: ['ignore', 'pipe', 'pipe'] });
    } catch (e) {   // the tabs' logs are written already: the run still ends with its (empty) summary
      console.error(`WARNING: fetching the diagnostics from ${vm} failed: ${String(e.stderr || e.message).trim().split('\n').slice(-3).join(' | ')}`);
    }
    writeFileSync(join(diagDir, 'live-WRLD-match.log'), fetched);
    if (!fetched.includes(`-${tag}`)) console.error(`WARNING: no world fight's diagnostics on ${vm} name this run's players (-${tag})`);
    // the path each far player's reports name (direct, or the site's own host after a fallback: both go through its links)
    for (const i of far) {
      const paths = [...new Set([...fetched.matchAll(new RegExp(`player=P${i + 1}-${tag} [^\\n]*?path=([a-z]+)`, 'g'))].map((m) => m[1]))];
      if (paths.length) console.log(`P${i + 1}-${tag} (+${rttOf(i)} ms) played on the ${paths.join(' then ')} path`);
      else console.error(`WARNING: P${i + 1}-${tag} sent no report naming its path`);
    }
  }
  const files = readdirSync(diagDir, { recursive: true }).map(String).filter((f) => f.endsWith('-match.log'));
  const text = files.map((f) => readFileSync(join(diagDir, f), 'utf8')).join('\n');
  const summary = { options: o, renderers, ...latencySummary(text) };
  // live, the world fight's file can name players of other runs (a fight goes on while they come and go): only this run's
  if (o.url) summary.players = Object.fromEntries(Object.entries(summary.players).filter(([name]) => name.endsWith(`-${tag}`)));
  writeFileSync(join(o.out, 'summary.json'), JSON.stringify(summary, null, 2));
  console.log(`start delay ${summary.startDelay}, ${summary.delayChanges.length} delay changes`);
  console.log("each stage: the mean of the windows' medians weighted by presses; p95 and max: the worst window's");
  console.log('player  presses  total  p95  max | sample delay stall sim present | blend | delays  ping ms  gfps | waits wait_ms rb_frames raf_p95');
  for (const [name, p] of Object.entries(summary.players))
    console.log(`${name.padEnd(7)} ${String(p.presses).padStart(7)}  ${fmt(p.total)}  ${fmt(p.p95)}  ${fmt(p.max)} | ${fmt(p.sample)} ${fmt(p.delay)} ${fmt(p.stall)} ` +
      `${fmt(p.sim)} ${fmt(p.present)} | ${fmt(p.blend)} | ${p.delays.join(',')}  ${p.pingMs.join('-')}  ${p.gfps.join('-')} | ` +
      `${p.waits} ${p.waitMs} ${p.rbFrames} ${fmt(p.rafP95)}`);
  console.log(`results: ${o.out}`);
}

main().catch((e) => { console.error(e.stack || e.message); process.exit(1); });

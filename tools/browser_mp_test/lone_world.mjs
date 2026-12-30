// ABOUTME: One page alone in a local world fight on the server clock with no copy (its host never connects), on a slow line and a slow
// ABOUTME: device, for minutes and across a city change: says whether the server took it out and what the page showed meanwhile.
import { mkdirSync, readdirSync, readFileSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { randomBytes } from 'node:crypto';
import { REPO, chromiumOptions, freePort, loadPlaywright, startLagProxy, startLocal, webglRenderer } from './lib/infra.mjs';
import { Player, sleep } from './lib/player.mjs';

const USAGE = `usage: node tools/browser_mp_test/lone_world.mjs --site <web_dist> --data <web_data> [options]
  A local wotm_server --world --world-bots --server-clock whose copy host never connects (--copy-listen on a port nobody dials: every
  fight's copy fails no-host, as on live while the copy VM sleeps), and one headless muted page that joins the world alone (7 bots).
  --server <file>     the wotm_server to test (default native/net/build/wotm_server)
  --secs 240          how long the page plays once it joined
  --rotate 180        the world's rotation (--world-rotate, seconds): a city change within --secs
  --rtt 245           the page's round trip to the server, ms (a lag proxy link)
  --http-mbps 1.4     the page's downloads (the disc read over the network) at most this many megabits/s, from its first join
  --spin 0            WOTM_FRAMESPIN=<ms> for the page's game: a slower device (0: none)
  --browser chromium  chromium (software GL: a slow device already) or chromium-gpu
  --out <dir>         default runtime/lone_world/<time>: server.log, diag/, page.log, summary.json
Prints the server's take-outs, the fights the page started, the city changes, the page's game frames a second (its diag reports),
its reloads and the stall texts it showed. Exit 0 when the page was never taken out, saw a city change and is in a fight at the end.`;

function parseArgs(argv) {
  const o = { site: '', data: '', server: join(REPO, 'native/net/build/wotm_server'), secs: 240, rotate: 180, rtt: 245, httpMbps: 1.4, spin: 0,
    browser: 'chromium', out: join(REPO, 'runtime/lone_world', new Date().toISOString().replace(/[:.]/g, '-')) };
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
    else if (a === '--browser') o.browser = v();
    else if (a === '--out') o.out = v();
    else if (a === '-h' || a === '--help') { console.log(USAGE); process.exit(0); }
    else { console.error(`unknown option ${a}\n${USAGE}`); process.exit(2); }
  }
  if (!o.site || !o.data) { console.error(USAGE); process.exit(2); }
  if (!['chromium', 'chromium-gpu'].includes(o.browser)) { console.error('--browser: chromium or chromium-gpu'); process.exit(2); }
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
  };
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
  const secret = join(o.out, 'copy.secret');
  writeFileSync(secret, randomBytes(16).toString('hex') + '\n');
  const target = await startLocal({ site: o.site, data: o.data, server: o.server, outDir: o.out, diagDir,
    serverArgs: ['--world', '--world-bots', '--world-wait', '5', '--world-rotate', String(o.rotate), '--server-clock',
      '--copy-secret-file', secret, '--copy-listen', `127.0.0.1:${await freePort()}`] });
  const proxy = await startLagProxy({ wsPort: target.wsPort, links: [{ rtt: o.rtt, jitter: 0 }], spikes: [], losses: [], uplinks: [], logPath: join(o.out, 'proxy.log') });
  const pw = await loadPlaywright();
  const browser = await pw.chromium.launch(chromiumOptions({ browser: o.browser }));
  const notes = [];
  let reloads = -1, code = 1;
  try {
    const url = `http://127.0.0.1:${target.webPort}/?server=ws://127.0.0.1:${proxy.ports[0]}&WOTM_AIVSAI=1&world=1`;
    const p = await Player.open(browser, { name: 'Lone', index: 0, monster: 3, url, env: o.spin > 0 ? { WOTM_FRAMESPIN: String(o.spin) } : {} });
    const renderer = await webglRenderer(p.page);
    console.log(`page draws with ${renderer || 'no renderer named'}`);
    p.page.on('load', () => { ++reloads; });
    reloads = 0;
    if (o.httpMbps > 0) {
      const cdp = await p.page.context().newCDPSession(p.page);
      await cdp.send('Network.enable');
      await cdp.send('Network.emulateNetworkConditions', { offline: false, latency: 0, downloadThroughput: (o.httpMbps * 1e6) / 8, uploadThroughput: -1 });
    }
    await p.page.locator('#joinWorld:not([hidden])').waitFor({ timeout: 60000 });
    await p.page.click('#joinWorld');
    await p.toGameViewport().catch(() => {});
    const until = Date.now() + o.secs * 1000;
    let last = '';
    while (Date.now() < until) {
      // the stall line and the front message as the player sees them, each change once
      const seen = await p.page.evaluate(() => {
        const vis = (id) => { const e = document.getElementById(id); return e && e.offsetParent !== null ? e.textContent.trim() : ''; };
        return [vis('stallText'), vis('frontMsg')].filter(Boolean).join(' | ');
      }).catch(() => '(page reloading)');
      if (seen && seen !== last) { notes.push(`${new Date().toISOString().slice(11, 19)} ${seen}`); last = seen; }
      await sleep(2000);
    }
    const ev = serverEvents(target.serverLog());
    const diagText = readdirSync(diagDir, { recursive: true }).map(String).filter((f) => f.endsWith('.log')).map((f) => readFileSync(join(diagDir, f), 'utf8')).join('\n');
    const gfps = pageGfps(diagText);
    const median = gfps.length ? [...gfps].sort((a, b) => a - b)[gfps.length >> 1] : NaN;
    const inFight = /Lone reached the match/.test(target.serverLog().split('the world moves to stage').pop());
    const summary = { options: o, renderer, ...ev, takenOutCount: ev.takenOut.length, gfpsMedian: median, gfpsReports: gfps.length, reloads, inFightAtEnd: inFight, notes };
    writeFileSync(join(o.out, 'summary.json'), JSON.stringify(summary, null, 2));
    console.log(`taken out ${ev.takenOut.length}x${ev.takenOut.length ? ': ' + ev.takenOut.map((l) => l.replace(/^.*lobby WRLD: /, '')).join(' / ') : ''}`);
    console.log(`fights with the page ${ev.fights}, reached ${ev.reached}, city changes ${ev.rotations}, in a fight at the end ${inFight}`);
    console.log(`page gfps median ${Number.isFinite(median) ? median.toFixed(1) : '-'} over ${gfps.length} reports; reloads ${reloads}`);
    for (const n of notes) console.log(`page: ${n}`);
    console.log(`results: ${o.out}`);
    code = ev.takenOut.length === 0 && ev.rotations > 0 && inFight ? 0 : 1;
  } finally {
    await browser.close().catch(() => {});
    proxy.stop?.();
    await target.stop();
  }
  process.exit(code);
}

if (import.meta.url === `file://${process.argv[1]}`) main().catch((e) => { console.error(e.stack || String(e)); process.exit(1); });

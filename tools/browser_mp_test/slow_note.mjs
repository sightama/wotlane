// ABOUTME: Checks the "who holds the match back" note (web/hold_note.js, the server's HOLD line) in real browsers on a local wotm_server: a
// ABOUTME: fair 2-player match shows no note, a member with a slow device or a spiking connection shows it on the other's screen.
import { mkdirSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { REPO, launchBrowsers, loadPlaywright, startLagProxy, startLocal } from './lib/infra.mjs';
import { Player, sleep } from './lib/player.mjs';
import { formLobby, startMatch, MONSTER_IDS } from './lib/session.mjs';

const USAGE = `Usage: node tools/browser_mp_test/slow_note.mjs [options]
  --cases fair,device,connection   which matches to play (each one is a fresh server and two tabs; default: all three)
  --secs 70                        seconds of play watched per match once both tabs have started
  --spin 25                        device case: P2's game thread burns this many ms at the end of every frame (WOTM_FRAMESPIN)
  --spike 2:6:1500:2500             connection case: link 2 gets +1500 ms for 2500 ms every 6 s (net_lagproxy spike spec)
  --rtt 40                         every link's round trip, ms
  --site <dir>  --data <dir>  --server <file>   as in latency.mjs (default <repo>/runtime/web_dist, runtime/web_data, native/net/build/wotm_server)
  --out <dir>                      results (default <repo>/runtime/slow_note/<time>): results.json, one screenshot per case, logs
The game's AI plays both seats (WOTM_AIVSAI=1). Headless and muted: nothing opens on screen and no sound plays. Exit code 1 when a case fails.`;

function parseArgs(argv) {
  const o = { cases: ['fair', 'device', 'connection'], secs: 70, spin: 25, spike: '2:6:1500:2500', rtt: 40, site: join(REPO, 'runtime/web_dist'),
    data: join(REPO, 'runtime/web_data'), server: join(REPO, 'native/net/build/wotm_server'),
    out: join(REPO, 'runtime/slow_note', new Date().toISOString().replace(/[:.]/g, '-')) };
  for (let i = 2; i < argv.length; i++) {
    const a = argv[i], v = () => argv[++i];
    if (a === '--help' || a === '-h') { console.log(USAGE); process.exit(0); }
    else if (a === '--cases') o.cases = v().split(',');
    else if (a === '--secs') o.secs = Number(v());
    else if (a === '--spin') o.spin = Number(v());
    else if (a === '--spike') o.spike = v();
    else if (a === '--rtt') o.rtt = Number(v());
    else if (a === '--site') o.site = v();
    else if (a === '--data') o.data = v();
    else if (a === '--server') o.server = v();
    else if (a === '--out') o.out = v();
    else { console.error(`unknown option ${a}\n${USAGE}`); process.exit(2); }
  }
  const bad = o.cases.filter((c) => !['fair', 'device', 'connection'].includes(c));
  if (bad.length) { console.error(`unknown case ${bad.join(',')}\n${USAGE}`); process.exit(2); }
  return o;
}

// what the note shows on a page now: null when hidden, else its two lines
const readNote = (page) => page.evaluate(() => {
  const el = document.getElementById('hold');
  return !el || el.hidden ? null : { head: document.getElementById('holdHead').textContent, detail: document.getElementById('holdDetail').textContent, you: el.classList.contains('you') };
}).catch(() => null);

// plays one match of two tabs and watches both notes; `p2env` is P2's game environment, `spikes` the proxy's
async function playCase(pw, o, name, { p2env = {}, spikes = [] }) {
  const outDir = join(o.out, name);
  mkdirSync(outDir, { recursive: true });
  const target = await startLocal({ site: o.site, data: o.data, server: o.server, outDir });
  const proxy = await startLagProxy({ wsPort: target.wsPort, links: [{ rtt: o.rtt, jitter: 5 }, { rtt: o.rtt, jitter: 5 }], spikes, logPath: join(outDir, 'proxy.log') });
  const [browser] = await launchBrowsers(pw, { n: 2, browser: 'chromium' });
  const players = [];
  const seen = [[], []];   // per page, each change of what its note shows, with the seconds since the match began
  let shot = '';
  try {
    for (let i = 0; i < 2; i++) {
      const url = `http://127.0.0.1:${target.webPort}/?server=ws://127.0.0.1:${proxy.ports[i]}&WOTM_AIVSAI=1`;
      players.push(await Player.open(browser, { name: `P${i + 1}`, index: i, monster: MONSTER_IDS[i], url, env: i === 1 ? p2env : {},
        viewport: { width: 640, height: 900 }, gameViewport: { width: 640, height: 400 } }));
    }
    const lobby = await formLobby(players);
    if (!lobby.ok) throw new Error(`lobby: ${lobby.detail}`);
    const started = await startMatch(players);
    if (!started.ok) throw new Error(`match did not start on ${started.missing.join(', ')}`);
    const begin = Date.now(), until = begin + o.secs * 1000;
    let last = [null, null];
    while (Date.now() < until) {
      for (let i = 0; i < 2; i++) {
        const note = await readNote(players[i].page);
        if (JSON.stringify(note) !== JSON.stringify(last[i])) {
          seen[i].push({ s: Math.round((Date.now() - begin) / 100) / 10, note });
          last[i] = note;
          if (note && !shot && i === 0) { await sleep(500); shot = join(outDir, 'observer.png'); await players[0].page.screenshot({ path: shot }).catch(() => { shot = ''; }); }
        }
      }
      await sleep(500);
    }
  } finally {
    for (const p of players) {
      await p.pollLog();
      writeFileSync(join(outDir, `${p.name}.log`), p.logText);
      await p.close().catch(() => {});
    }
    await browser.close().catch(() => {});
    proxy.stop();
    await target.stop();
  }
  return { seen, shot };
}

const shown = (events) => events.filter((e) => e.note);

// the verdict of each case on what the two pages saw
const JUDGE = {
  fair: ({ seen }) => (shown(seen[0]).length + shown(seen[1]).length === 0 ? [] : ['a fair match showed a note']),
  device: ({ seen }) => {
    const bad = [];
    const other = shown(seen[0]).at(0)?.note, own = shown(seen[1]).at(0)?.note;
    if (!other) bad.push('P1 never saw a note about P2');
    else if (other.head !== 'P2 holds the match back' || !/device/.test(other.detail)) bad.push(`P1 saw "${other.head}: ${other.detail}"`);
    if (!own) bad.push('P2 never saw a note about itself');
    else if (own.head !== 'You hold the match back' || !own.you) bad.push(`P2 saw "${own.head}: ${own.detail}"`);
    return bad;
  },
  connection: ({ seen }) => {
    const bad = [];
    const other = shown(seen[0]).at(0)?.note;
    if (!other) bad.push('P1 never saw a note about P2');
    else if (other.head !== 'P2 holds the match back' || !/connection/.test(other.detail)) bad.push(`P1 saw "${other.head}: ${other.detail}"`);
    return bad;
  },
};

async function main() {
  const o = parseArgs(process.argv);
  mkdirSync(o.out, { recursive: true });
  const pw = await loadPlaywright();
  const plans = {
    fair: {},
    device: { p2env: { WOTM_FRAMESPIN: String(o.spin) } },
    connection: { spikes: [o.spike] },
  };
  const results = {};
  let failed = false;
  for (const name of o.cases) {
    console.log(`case ${name}: ${o.secs} s`);
    const r = await playCase(pw, o, name, plans[name]);
    const problems = JUDGE[name](r);
    results[name] = { ok: problems.length === 0, problems, seen: r.seen, screenshot: r.shot };
    failed ||= problems.length > 0;
    console.log(`  ${problems.length ? 'FAIL: ' + problems.join('; ') : 'ok'}`);
    for (let i = 0; i < 2; i++) for (const e of r.seen[i]) console.log(`  P${i + 1} at ${e.s} s: ${e.note ? `${e.note.head} (${e.note.detail})` : 'hidden'}`);
    if (r.shot) console.log(`  screenshot: ${r.shot}`);
  }
  writeFileSync(join(o.out, 'results.json'), JSON.stringify({ options: o, results }, null, 2));
  console.log(`results: ${o.out}`);
  process.exit(failed ? 1 : 0);
}

main().catch((e) => { console.error(e.stack || e.message); process.exit(1); });

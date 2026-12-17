// ABOUTME: The game's match socket on a direct host that does not answer: one headless, muted page joins a local world through a direct
// ABOUTME: host that lets the page's /match probe through and then holds the game's own /match socket; it must reach the match on the other path.
import { mkdirSync, mkdtempSync, writeFileSync } from 'node:fs';
import net from 'node:net';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { REPO, freePort, launchBrowsers, loadPlaywright, startLocal } from './lib/infra.mjs';

const USAGE = `usage: node tools/browser_mp_test/match_open_retry.mjs [--site <web_dist>] [--data <folder>] [--browser chromium|firefox|chrome] [--out <folder>]
  --site     a web_dist built from this checkout (default <repo>/runtime/web_dist): its wasm must ask the page for its match socket
  --data     the folder with game.iso and SCUS_971.97 (default <repo>/runtime/web_data)
Two cases, each a fresh local world (wotm_server --world --server-clock) and one page with ?path=direct:
  hang     the direct host answers /lobby and the page's first /match (its recheck probe), then holds every later /match unanswered: the
           game's socket must give up on it within MATCH_OPEN_TIMEOUT_MS and reach the match on the proxied path, the server seeing one
           member reach the match once;
  answer   the direct host answers everything: the game opens on it at once, with no second try.
Headless and muted. Exit 0 when both pass. Run it under heavy-run.`;

const args = process.argv.slice(2);
if (args.includes('-h') || args.includes('--help')) { console.log(USAGE); process.exit(0); }
const opt = (name, d) => { const i = args.indexOf(`--${name}`); return i >= 0 ? args[i + 1] : d; };
const site = resolve(opt('site', join(REPO, 'runtime/web_dist')));
const data = resolve(opt('data', join(REPO, 'runtime/web_data')));
const out = resolve(opt('out', '') || mkdtempSync(join(tmpdir(), 'match-open-retry-')));
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const { MATCH_OPEN_TIMEOUT_MS } = await import(join(site, 'server_path.js'));

// a stand-in for the direct hostname: WebSocket upgrades go through to the server, except /match ones past the first `passMatch`, which it
// holds open with no answer, as a host that stopped answering does
function directHost(listen, target, passMatch) {
  let matches = 0;
  const held = [];
  const server = net.createServer((client) => {
    let head = Buffer.alloc(0);
    const onData = (chunk) => {
      head = Buffer.concat([head, chunk]);
      if (head.indexOf('\r\n\r\n') < 0) return;
      client.off('data', onData);
      if (/^GET \/match/.test(head.toString('latin1')) && ++matches > passMatch) return held.push(client);
      const up = net.connect(target, '127.0.0.1', () => {
        up.write(head);
        client.pipe(up).pipe(client);
      });
      up.on('error', () => client.destroy());
      client.on('error', () => up.destroy());
    };
    client.on('data', onData);
  }).listen(listen, '127.0.0.1');
  return { held, stop: () => { for (const c of held) c.destroy(); server.close(); } };
}

async function runCase(name, passMatch, browserName) {
  const dir = join(out, name);
  mkdirSync(dir, { recursive: true });
  writeFileSync(join(dir, 'copy.secret'), `local-${Date.now()}`);   // the clock as on the site, with no copy host connected (its VM asleep)
  const local = await startLocal({ site, data, server: join(REPO, 'native/net/build/wotm_server'), outDir: dir,
    serverArgs: ['--world', '--world-wait', '2', '--server-clock', '--copy-secret-file', join(dir, 'copy.secret'), '--copy-listen',
      `127.0.0.1:${await freePort()}`] });
  const port = await freePort();
  const direct = directHost(port, local.wsPort, passMatch);
  const pw = await loadPlaywright();
  const [browser] = await launchBrowsers(pw, { n: 1, browser: browserName });   // headless, muted
  let log = '';
  try {
    const page = await (await browser.newContext({ viewport: { width: 640, height: 400 } })).newPage();
    await page.goto(`${local.pageUrl}&direct=ws://127.0.0.1:${port}&path=direct&world=1`);
    await page.fill('#name', 'Ana');
    await page.locator('#joinWorld:not([hidden])').waitFor({ timeout: 60000 });
    await page.selectOption('#monster', '3');
    await page.click('#joinWorld');
    const until = Date.now() + 120000;
    while (Date.now() < until && !/\[net\] start/.test(log = await page.evaluate(() => (window.wotmLog || []).join('\n')).catch(() => ''))) await sleep(500);
  } finally {
    writeFileSync(join(dir, 'page.log'), log + '\n');
    await browser.close().catch(() => {});
    direct.stop();
    await local.stop();
  }
  const server = local.serverLog();
  const at = (re) => { const m = re.exec(log); return m ? Number(m[1]) : null; };
  const tried = at(/(\d+\.\d+)s \[net\] match connection: trying ws:\/\/127\.0\.0\.1:\d+\/match \(1 of 2\)/);
  const opened = /\[net\] match connection: open on (ws:\/\/[^ ]+) after (\d+) ms/.exec(log);
  const openedAt = at(/(\d+\.\d+)s \[net\] match connection: open on/);
  return { name, log, server, tried, opened: opened?.[1] ?? null, openedAt, started: /\[net\] start/.test(log), direct: `ws://127.0.0.1:${port}/match`,
    proxied: `ws://127.0.0.1:${local.wsPort}/match`, reached: (server.match(/reached the match/g) || []).length, retried: /\(2 of 2\)/.test(log) };
}

const browserName = opt('browser', 'chromium');
const failures = [];
const check = (ok, what) => { console.log(`${ok ? 'ok    ' : 'FAILED'}  ${what}`); if (!ok) failures.push(what); };
const hang = await runCase('hang', 1, browserName);
check(hang.started, 'hang: the game started the match');
check(hang.opened === hang.proxied, `hang: the game's socket opened on the proxied path (${hang.opened})`);
check(hang.retried, 'hang: the page log names the second try');
const took = hang.tried !== null && hang.openedAt !== null ? (hang.openedAt - hang.tried) * 1000 : Infinity;
check(took <= MATCH_OPEN_TIMEOUT_MS + 5000, `hang: open on the other path ${Math.round(took)} ms after the first try (timeout ${MATCH_OPEN_TIMEOUT_MS} ms)`);
check(hang.reached === 1, `hang: the server saw the member reach the match once (${hang.reached})`);
const answer = await runCase('answer', Infinity, browserName);
check(answer.started && answer.opened === answer.direct, `answer: the game's socket opened on the direct host (${answer.opened})`);
check(!answer.retried && answer.reached === 1, 'answer: no second try, one member reached the match');
console.log(`${failures.length} failed (logs: ${out})`);
process.exit(failures.length ? 1 : 0);

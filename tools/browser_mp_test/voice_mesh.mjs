// ABOUTME: Voice chat in a full private lobby, without the game: 8 muted pages with a fake microphone link to each other (28 links)
// ABOUTME: through a local relay, renew their credentials (every link restarts) and leave, with no signal the server refuses.
// Usage: node tools/browser_mp_test/voice_mesh.mjs [--browser chromium|firefox] [--pages 8]
// Needs native/net/build/wotm_server (sh tools/test_net.sh notest) and coturn's turnserver on the PATH (brew install coturn).
import { execFileSync, spawn } from 'node:child_process';
import { mkdtempSync, openSync } from 'node:fs';
import { join } from 'node:path';
import os from 'node:os';
import { REPO, freePort, loadPlaywright } from './lib/infra.mjs';
import { startRelay } from './lib/voice_relay.mjs';
import { allLinked, host, join as joinLobby, launchVoiceBrowser, voiceOn, openVoicePage, until, voiceState } from './lib/voice_pages.mjs';

const arg = (name) => (process.argv.includes(name) ? process.argv[process.argv.indexOf(name) + 1] : null);
const browserKind = arg('--browser') || 'chromium', n = Number(arg('--pages') || 8);
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const results = [];
const check = (name, ok, detail = '') => { results.push([name, ok]); console.log(`${ok ? 'ok     ' : 'FAILED '} ${name}${ok || !detail ? '' : ': ' + detail}`); };
const note = (text) => console.log(`  ${text}`);

const TTL_S = 60;   // the shortest the server takes: every page renews (at 80%, 48 s) inside the run, and every link restarts
const work = mkdtempSync(join(os.tmpdir(), 'voice-mesh-'));
const [tcp, ws, web] = [await freePort(), await freePort(), await freePort()];
const relay = await startRelay(work);
const serverArgs = relay.serverArgs.filter((a, i, all) => a !== '--turn-ttl' && all[i - 1] !== '--turn-ttl');
const log = openSync(join(work, 'servers.log'), 'w');
const children = [
  spawn(join(REPO, 'native/net/build/wotm_server'), ['--port', String(tcp), '--ws-port', String(ws), ...serverArgs, '--turn-ttl', String(TTL_S),
    '--voice-mints-per-address', '64'],   // the 8 pages share 127.0.0.1; in the field they are 8 addresses
    { stdio: ['ignore', log, log] }),
  spawn('python3', [join(REPO, 'tools/serve_web.py'), '--port', String(web), '--site', join(REPO, 'web'), '--data', work], { stdio: ['ignore', log, log] }),
];
const stop = () => { children.forEach((c) => c.kill()); relay.stop(); };
process.on('exit', stop);

// every voice line the server sends a page, kept: its credentials and any refusal
const RECORD = () => {
  window.voiceIn = [];
  const desc = Object.getOwnPropertyDescriptor(WebSocket.prototype, 'onmessage');
  Object.defineProperty(WebSocket.prototype, 'onmessage', {
    set(fn) {
      desc.set.call(this, fn && ((e) => { if (typeof e.data === 'string' && /^(VOICE \S+ turn |ERROR voice|ERROR VOICE)/.test(e.data)) window.voiceIn.push(e.data); return fn(e); }));
    },
    get() { return desc.get.call(this); },
  });
};
const received = (page) => page.evaluate(() => window.voiceIn);

try {
  for (let i = 0; i < 50; i++) { try { if ((await fetch(`http://127.0.0.1:${web}/`)).ok) break; } catch { /* not up yet */ } await sleep(200); }
  const pw = await loadPlaywright();
  const browser = await launchVoiceBrowser(pw, browserKind);
  const errors = [];
  const names = ['Ana', 'Bia', 'Caio', 'Duda', 'Eva', 'Fabi', 'Gil', 'Hugo'].slice(0, n);
  const pages = [];
  for (const name of names) {
    const page = await openVoicePage(browser, browserKind, `http://127.0.0.1:${web}/?server=ws://127.0.0.1:${ws}`, name, errors);
    await page.context().addInitScript(RECORD);
    await page.reload();
    await page.fill('#name', name);
    await page.selectOption('#monster', String([1, 2, 3, 4, 5, 7, 8, 9][pages.length]));   // a lobby takes up to 4 of a monster
    pages.push(page);
  }
  const code = await host(pages[0]);
  for (const p of pages.slice(1)) await joinLobby(p, code);
  check(`${n} pages in one lobby`, (await pages[0].locator('#members li').count()) === n);

  // every page on open mic: each sends to its 7 links, 56 streams through the relay (the worst case: everyone talking at once)
  for (const p of pages) await p.check('input[name="voiceMode"][value="open"]');
  const t0 = Date.now();
  for (const p of pages) await voiceOn(p);   // on by itself as each page joined
  const joined = await until(() => allLinked(pages, n - 1), 90000);
  check(`every page links to the ${n - 1} others through the relay (${(n * (n - 1)) / 2} links, relay to relay)`, joined,
    JSON.stringify(await Promise.all(pages.map(async (p) => (await p.evaluate(() => window.wotmVoice.stats())).map((s) => s.state[0]).join('')))));
  note(`the whole mesh connected ${((Date.now() - t0) / 1000).toFixed(1)} s after the clicks`);
  // coturn's CPU over 20 s with every stream flowing (ps: cumulative CPU time [[hh:]mm:]ss.cc), and the packets the pages received
  const cpuSeconds = () => execFileSync('ps', ['-o', 'time=', '-p', String(relay.pid)], { encoding: 'utf8' }).trim().split(':').reduce((s, v) => s * 60 + Number(v), 0);
  const packets = async () => (await Promise.all(pages.map((p) => p.evaluate(() => window.wotmVoice.stats())))).flat().reduce((s, l) => s + l.packetsReceived, 0);
  const [c0, p0, w0] = [cpuSeconds(), await packets(), Date.now()];
  await sleep(20000);
  const [c1, p1, w1] = [cpuSeconds(), await packets(), Date.now()];
  const secs = (w1 - w0) / 1000, cpu = (c1 - c0) / secs, pps = (p1 - p0) / secs;
  note(`coturn with ${n} pages all talking: ${(cpu * 100).toFixed(1)}% of one core (this Mac) for ${pps.toFixed(0)} packets/s delivered to the pages, ` +
    `${((cpu * 100) / (pps / 50)).toFixed(2)}% per stream of 50 packets/s`);
  check('the pages received a talking stream on every link (about 50 packets/s each)', pps > 40 * n * (n - 1), pps.toFixed(0));

  // the credential renewal: each page asks again at 80% of its credential's life and restarts every link it offered
  const renewed = await until(async () => (await Promise.all(pages.map(received))).every((r) => r.filter((l) => / turn /.test(l)).length >= 2), 90000);
  check('every page renewed its credential', renewed);
  const relinked = await until(() => allLinked(pages, n - 1), 60000);
  check('after the renewal (every link restarted) every link is connected again, relay to relay', relinked,
    JSON.stringify(await Promise.all(pages.map(async (p) => (await p.evaluate(() => window.wotmVoice.stats())).map((s) => s.state[0]).join('')))));
  const ins = await Promise.all(pages.map(received));
  const refusals = ins.flat().filter((l) => l.startsWith('ERROR'));
  check('the server refused no voice line (no signal dropped by the rate limit)', refusals.length === 0, refusals.slice(0, 3).join(' | '));
  const users = new Set(ins.flat().filter((l) => / turn /.test(l)).map((l) => l.split(' ')[4]));
  check('each credential is a page\'s own: as many user names as credentials handed out', users.size === ins.flat().filter((l) => / turn /.test(l)).length, `${users.size}`);
  const asks = await Promise.all(pages.map((p) => p.evaluate(() => window.micAsks)));
  check('one microphone request per page', asks.every((a) => a === 1), JSON.stringify(asks));
  const notes = await Promise.all(pages.map((p) => p.locator('#voiceNote').textContent()));
  check('no voice error note on any page', notes.every((t) => !/hiccup|too fast|could not|too many|full/.test(t)), JSON.stringify([...new Set(notes)]));

  // everyone turns voice off
  for (const p of pages) await p.click('#voiceToggle');
  check('voice off on every page', await until(async () => (await Promise.all(pages.map(voiceState))).every((s) => !s.on)));
  check('no page threw', errors.length === 0, errors.join('; '));
  await browser.close();
} catch (e) {
  check('the run', false, e.stack || e.message);
} finally {
  stop();
}
const failed = results.filter(([, ok]) => !ok).length;
console.log(`${results.length - failed} of ${results.length} checks passed (logs: ${work})`);
process.exit(failed ? 1 : 0);

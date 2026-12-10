// ABOUTME: Real-browser voice chat check: a local relay (lib/voice_relay.mjs) and wotm_server --world, two muted pages with a fake
// ABOUTME: microphone join the world and turn voice on: relay-only links, push to talk, and proximity that cuts a voice out of range.
// Usage: node tools/browser_mp_test/voice.mjs --site <built web_dist> --data <folder with game.iso and SCUS_971.97> [--browser chromium|chrome|firefox]
//        [--frames 400] [--deadline 900] [--keep-shots <dir>]
//        node tools/browser_mp_test/voice.mjs --url https://playwotm.com/ [--relay-host ws.playwotm.com] [--browser firefox|chrome] [...]
// Needs native/net/build/wotm_server (sh tools/test_net.sh notest) and coturn's turnserver on the PATH (brew install coturn).
// --url checks the live site instead: its world, server and relay (nothing starts here). The two pages join a world that may already
// be fighting, so they drop in: use --browser firefox or chrome there (the server refuses a drop-in from a page drawing in software,
// which the bundled headless Chromium is). The relay's addresses are --relay-host's (default ws.<the site's host>) in DNS.
// --trace writes each page's voice timeline (RTP counters, sender tracks, audio context states, heard level, VOICE lines, main-thread lag)
// as trace_<name>.json next to the logs (lib/voice_trace.mjs).
// --local-voice (with --url) serves this checkout's web/voice*.js in place of the live site's: a voice fix checked live before a deploy.
import { spawn, execFileSync } from 'node:child_process';
import { lookup } from 'node:dns/promises';
import { mkdirSync, mkdtempSync, openSync, readFileSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import os from 'node:os';
import { REPO, chromiumOptions, freePort, launchFirefox, loadPlaywright } from './lib/infra.mjs';
import { startRelay } from './lib/voice_relay.mjs';
import { TRACE, mark } from './lib/voice_trace.mjs';
import { voiceOn } from './lib/voice_pages.mjs';
import { CELLS, distance } from '../../web/voice_space.js';
import { parseLine } from '../../web/lobby.js';

const USAGE = `usage: node tools/browser_mp_test/voice.mjs --site <built web_dist> --data <folder with game.iso and SCUS_971.97> [--browser chromium|chrome|firefox] [--frames 400] [--deadline 900] [--keep-shots <dir>]
       node tools/browser_mp_test/voice.mjs --url <live site> [--relay-host <TURN host>] [--browser firefox|chrome] [--frames 400] [--deadline 900] [--keep-shots <dir>]`;
const arg = (name) => (process.argv.includes(name) ? process.argv[process.argv.indexOf(name) + 1] : null);
const usage = () => { console.log(USAGE); process.exit(2); };
let live = null;
if (process.argv.includes('--url')) try { live = new URL(arg('--url')); } catch { usage(); }
const site = arg('--site'), data = arg('--data'), shots = arg('--keep-shots');
// live, the pages drop into a running fight, which the server refuses a page drawing in software (the bundled headless Chromium)
const browserKind = arg('--browser') || (live ? 'firefox' : 'chromium');
if (live ? site || data : !site || !data || process.argv.includes('--relay-host')) usage();
if (shots) mkdirSync(shots, { recursive: true });
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const results = [];
// --trace: each page keeps a timeline of its voice chat (lib/voice_trace.mjs), written as trace_<name>.json with the logs
const tracing = process.argv.includes('--trace');
const traced = [];
const check = (name, ok, detail = '') => {
  results.push([name, ok]);
  console.log(`${ok ? 'ok     ' : 'FAILED '} ${name}${ok || !detail ? '' : ': ' + detail}`);
  for (const p of traced) mark(p.page, `${ok ? 'ok' : 'FAILED'} ${name}`);
};
async function dumpTraces() {
  for (const p of traced) {
    const tr = await p.page.evaluate(() => window.voiceTrace).catch(() => null);
    if (tr) writeFileSync(join(work, `trace_${p.name}.json`), JSON.stringify(tr));
  }
}
// Ana's push to talk, marked in both timelines
async function talk(page, down) {
  for (const p of traced) await mark(p.page, down ? 'V down' : 'V up');
  await (down ? page.keyboard.down('KeyV') : page.keyboard.up('KeyV'));
}
const note = (text) => console.log(`  ${text}`);

const work = mkdtempSync(join(os.tmpdir(), 'voice-check-'));
const wav = join(work, 'voice.wav');
execFileSync('python3', [join(REPO, 'tools/browser_mp_test/lib/voice_wav.py'), wav, '30']);

// local: a coturn locked down as the production one is, wotm_server --world and the built page, all on this machine; live: the site's
let pageUrl, relay = null, relayAddresses, stop = () => {};
process.on('exit', () => stop());   // registered first: a start that fails half way still stops what it started
if (live) {
  live.searchParams.set('world', '1');
  pageUrl = live.href;
  const relayHost = arg('--relay-host') || `ws.${live.hostname}`;
  relayAddresses = (await lookup(relayHost, { all: true, family: 4 })).map((a) => a.address);
  note(`live: ${pageUrl}, relay ${relayHost} (${relayAddresses.join(', ')})`);
} else {
  const [tcp, ws, web] = [await freePort(), await freePort(), await freePort()];
  relay = await startRelay(work);
  stop = () => relay.stop();
  relayAddresses = ['127.0.0.1'];
  const log = openSync(join(work, 'servers.log'), 'w');
  const children = [
    spawn(join(REPO, 'native/net/build/wotm_server'), ['--port', String(tcp), '--ws-port', String(ws), '--world', '--world-wait', '45', ...relay.serverArgs], { stdio: ['ignore', log, log] }),
    spawn('python3', [join(REPO, 'tools/serve_web.py'), '--port', String(web), '--site', site, '--data', data], { stdio: ['ignore', log, log] }),
  ];
  stop = () => { children.forEach((c) => c.kill()); relay.stop(); };
  pageUrl = `http://127.0.0.1:${web}/?world=1&server=ws://127.0.0.1:${ws}`;
  for (let i = 0; i < 50; i++) { try { if ((await fetch(`http://127.0.0.1:${web}/`)).ok) break; } catch { /* not up yet */ } await sleep(200); }
}


// every VOICE line a page sends, kept for the audit of what left it, and the MATCH lines it gets (the seats: monster slot i is seat i)
const RECORD = () => {
  window.voiceSent = [];
  window.matchLines = [];
  const send = WebSocket.prototype.send;
  WebSocket.prototype.send = function (data) {
    if (typeof data === 'string' && data.startsWith('VOICE ')) { window.voiceSent.push(data); window.voiceTraceLine?.('out', data); }
    return send.call(this, data);
  };
  // the page sets socket.onmessage: the handler it set is what it reads back, and non-functions are ignored as by the platform
  const handler = Object.getOwnPropertyDescriptor(WebSocket.prototype, 'onmessage');
  const given = new WeakMap();
  Object.defineProperty(WebSocket.prototype, 'onmessage', {
    ...handler,
    get() { return given.get(this) ?? null; },
    set(fn) {
      const callable = typeof fn === 'function' ? fn : null;
      given.set(this, callable);
      handler.set.call(this, callable && function (e) {
        if (typeof e.data === 'string' && e.data.startsWith('MATCH ')) window.matchLines.push(e.data);
        if (typeof e.data === 'string' && /^(VOICE|ERROR voice|ERROR VOICE) /.test(e.data)) window.voiceTraceLine?.('in', e.data);
        return callable.call(this, e);
      });
    },
  });
};
// the monster slot of each player's seat, from the last MATCH line a page got: { [name]: slot }
const seatsOf = async (page) => {
  const line = (await page.evaluate(() => window.matchLines)).at(-1);
  const names = line ? (parseLine(line).fields.names ?? '').split(',') : [];
  return Object.fromEntries(names.map((n, i) => [n, i]));
};

// the highest heard level of `name` on `page` over `ms`
async function peakHeard(page, name, ms) {
  return page.evaluate(async ([n, wait]) => {
    let peak = 0;
    const end = performance.now() + wait;
    while (performance.now() < end) {
      peak = Math.max(peak, window.wotmVoice.heard(n));
      await new Promise((r) => setTimeout(r, 20));
    }
    return peak;
  }, [name, ms]);
}
const statsOf = (page) => page.evaluate(() => window.wotmVoice.stats());
const linkTo = async (page, name) => (await statsOf(page)).find((s) => s.name === name) ?? {};
// The page's own voice_space.js (the URL it loaded, so --local-voice's too): its cell layout is the one its game publishes, which
// another build's (this checkout's) need not be
const PAGE_VOICE_SPACE = `import(performance.getEntriesByType('resource').map((e) => e.name).find((n) => /\\/voice_space\\.js(\\?|$)/.test(n))
  ?? new URL('voice_space.js', document.baseURI).href)`;
const positionsOf = (page) => page.evaluate(`${PAGE_VOICE_SPACE}.then((m) => m.readPositions((i) => window.Module?._wotm_web_voice?.(i)))`);
// the page's build (version.json's page id) and its cell layout; warns when that layout is not this checkout's
async function pageLayout(page) {
  const [cells, id] = await Promise.all([
    page.evaluate(`${PAGE_VOICE_SPACE}.then((m) => m.CELLS)`),
    page.evaluate(() => fetch('version.json', { cache: 'no-store' }).then((r) => r.json()).then((v) => v.page ?? v.build).catch(() => null)),
  ]);
  if (JSON.stringify(cells) !== JSON.stringify(CELLS))
    note(`WARNING: page ${id ?? '(no version.json)'} publishes voice cells in another layout than this checkout's web/voice_space.js (the page's ${JSON.stringify(cells)}, this checkout's ${JSON.stringify(CELLS)}): positions are read with the page's`);
  else note(`page ${id ?? '(no version.json)'}: voice cell layout as this checkout's`);
}
// as another tab would: the page reads its voice preferences again on a storage event
const setSpace = (page, space) => mark(page, `space ${JSON.stringify(space)}`).then(() => page.evaluate((s) => {
  for (const [k, v] of Object.entries(s)) localStorage.setItem('wotlane.voice' + k, String(v));
  window.dispatchEvent(new StorageEvent('storage'));
}, space));

const HEARD = 0.01, SILENT = 0.002;   // a heard voice is well above this floor; a cut one well under it

try {
  const pw = await loadPlaywright();
  let browser;
  if (browserKind === 'firefox') {   // Firefox's fake microphone is a steady tone (it takes no file); no permission prompt
    // Firefox leaves loopback addresses out of ICE, and a local run's relay is on 127.0.0.1 (a real one never is)
    browser = await launchFirefox(pw, { prefs: { 'media.navigator.streams.fake': true, 'media.navigator.permission.disabled': true,
      ...(live ? {} : { 'media.peerconnection.ice.loopback': true }) } });
  } else {
    const opts = chromiumOptions({ browser: browserKind, unlockFrames: true });
    opts.args.push('--use-fake-device-for-media-stream', '--use-fake-ui-for-media-stream', `--use-file-for-fake-audio-capture=${wav}`);
    browser = await pw.chromium.launch(opts);
  }
  const players = [];
  const localVoice = live && process.argv.includes('--local-voice'), served = new Set();
  const tag = live ? `-${Math.random().toString(16).slice(2, 6)}` : '';   // live: names nobody else in the world has
  const [A, B] = [`Ana${tag}`, `Bia${tag}`];
  for (const [name, monster] of [[A, '3'], [B, '5']]) {
    const context = await browser.newContext({ viewport: { width: 640, height: 400 }, ...(browserKind === 'firefox' ? {} : { permissions: ['microphone'] }) });
    // --local-voice: the live site with this checkout's voice modules in place of its own (a fix proven against the live relay and server
    // before it is deployed)
    if (localVoice)
      await context.route(/\/voice[a-z_]*\.js(\?.*)?$/, (route) => {
        const file = new URL(route.request().url()).pathname.split('/').pop();
        served.add(file);
        return route.fulfill({ path: join(REPO, 'web', file), contentType: 'text/javascript' });
      });
    if (tracing) await context.addInitScript(TRACE, name === A ? B : A);
    await context.addInitScript(RECORD);
    const page = await context.newPage();
    const errors = [];
    page.on('pageerror', (e) => errors.push(e.message));
    await page.goto(pageUrl);
    await page.fill('#name', name);
    await page.locator('#joinWorld:not([hidden])').waitFor({ timeout: 20000 });
    await page.selectOption('#monster', monster);
    await page.click('#joinWorld');
    // in the world's card, or (live) dropped straight into its running fight, which hides the card at once
    await page.waitForFunction(() => document.getElementById('inLobby')?.hidden === false || window.matchLines.length > 0, null, { timeout: 10000 });
    players.push({ name, page, errors });
    if (tracing) traced.push({ name, page });
  }
  const [ana, bia] = players;
  await pageLayout(ana.page);
  // voice turns on by itself as a page joins; live, an older site's page is turned on with its button, clicked through the DOM (a page
  // that dropped into the fight already has the panel hidden)
  for (const p of players) await voiceOn(p.page);
  // each page's link to the other (live, the world can hold more players with voice on: their links are checked as relay only too)
  const linked = async () => (await Promise.all([linkTo(ana.page, B), linkTo(bia.page, A)])).every((s) => s.state === 'connected');
  for (let i = 0; i < 60 && !(await linked()); i++) await sleep(250);
  check('both pages turned voice on with a microphone and linked to each other', await linked(),
    JSON.stringify(await Promise.all(players.map((p) => p.page.evaluate(() => window.wotmVoice.state())))));
  // a site that renamed its voice modules would run its own code here unnoticed
  if (localVoice) check('--local-voice: the pages run this checkout\'s voice.js', served.has('voice.js'), [...served].join(' '));

  // relay only: the pair each link uses is relay on both ends, and nothing a page sent carried another kind of address
  // the two pages' links to each other, and (live) every other link that has connected: a third player's link still being set up
  // has no selected pair yet
  const pairs = (await Promise.all(players.map((p) => statsOf(p.page)))).flat().filter((s) => s.name === A || s.name === B || s.state === 'connected');
  check('every link\'s selected candidate pair is relay to relay', pairs.filter((s) => s.name === A || s.name === B).length === 2 &&
    pairs.every((s) => s.local === 'relay' && s.remote === 'relay'), JSON.stringify(pairs));
  const sent = (await Promise.all(players.map((p) => p.page.evaluate(() => window.voiceSent)))).flat();
  const bodies = sent.filter((l) => /^VOICE to \S+ (offer|answer|ice) /.test(l)).map((l) => Buffer.from(l.split(' ')[4], 'base64').toString('utf8'));
  const candidates = bodies.flatMap((b) => [...b.matchAll(/candidate:[^"\\]*/g)].map((m) => m[0]));
  check('no signal a page sent carried a host, reflexive or peer address', candidates.length > 0 && candidates.every((c) => / typ relay /.test(c)) &&
    bodies.every((b) => !/ typ (host|srflx|prflx)/.test(b)), candidates.filter((c) => !/ typ relay /.test(c)).slice(0, 3).join(' | '));
  note(`${sent.length} VOICE line(s) sent, ${candidates.length} candidate(s), all relay`);
  // no address but the relay's anywhere in a signal: a relay candidate's related address is blanked (0.0.0.0), and the descriptions'
  // own lines hold only 0.0.0.0 or this run's relay (127.0.0.1 here, the relay host's public address live)
  // (a description's origin line, o=, carries a placeholder address: Chrome's is 127.0.0.1, Firefox's 0.0.0.0)
  const addresses = new Set(bodies.flatMap((b) => [...b.replace(/(\\n|\n|")o=[^\r\n\\"]*/g, '$1').matchAll(/\b\d{1,3}(?:\.\d{1,3}){3}\b/g)].map((m) => m[0])));
  check('no IPv4 address but the relay\'s (or 0.0.0.0) in any signal; every relay candidate says raddr 0.0.0.0 rport 0',
    [...addresses].every((a) => relayAddresses.includes(a) || a === '0.0.0.0') && candidates.every((c) => !/ raddr /.test(c) || / raddr 0\.0\.0\.0 rport 0\b/.test(c)),
    `${[...addresses].join(', ')} | ${candidates.slice(0, 2).join(' | ')}`);
  check('one whole description per link: no trickled candidate was sent', !sent.some((l) => /^VOICE to \S+ ice /.test(l)), sent.filter((l) => / ice /.test(l)).length + ' ice line(s)');

  // push to talk in the world's waiting room: Ana holds V, Bia hears her; released, nothing. Live, the pages may have dropped into a
  // fight already, where proximity applies: radii wider than any stage keep both at full volume until the proximity checks below
  for (const p of players) await setSpace(p.page, { Near: 1e6, Far: 2e6 });
  await talk(ana.page, true);
  const held = await peakHeard(bia.page, A, 3000);
  await talk(ana.page, false);
  await sleep(500);
  const released = await peakHeard(bia.page, A, 2000);
  check('push to talk: Bia hears Ana while she holds V', held > HEARD, `peak ${held}`);
  check('push to talk: nothing once she lets go', released < SILENT, `peak ${released}`);
  const quiet = await peakHeard(ana.page, B, 2000);
  check('Ana hears nothing from Bia, who never pressed V', quiet < SILENT, `peak ${quiet}`);

  // the relay's egress toward one listener while one player talks: Bia's received bytes and packets over 10 s of Ana talking
  await talk(ana.page, true);
  await sleep(1000);
  const before = await linkTo(bia.page, A);
  const t0 = Date.now();
  await sleep(10000);
  const after = await linkTo(bia.page, A);
  const secs = (Date.now() - t0) / 1000;
  await talk(ana.page, false);
  const bps = ((after.bytesReceived - before.bytesReceived) * 8) / secs, pps = (after.packetsReceived - before.packetsReceived) / secs;
  // on the wire each packet also carries IPv4 + UDP headers (28 bytes) and the TURN ChannelData header (4 bytes)
  const wireBps = bps + pps * 32 * 8;
  note(`egress to one listener while one player talks: ${(bps / 1000).toFixed(1)} kbps of payload, ${pps.toFixed(1)} packets/s, ` +
    `${(wireBps / 1000).toFixed(1)} kbps on the wire, ${((wireBps / 8) * 3600 / 1e6).toFixed(1)} MB an hour`);
  writeFileSync(join(work, 'egress.json'), JSON.stringify({ secs, bps, pps, wireBps }, null, 2));
  check('the measured stream is a talking voice (more than 40 packets a second)', pps > 40, `${pps}`);

  // the fight: the world starts on its own; the game publishes the monsters' positions; proximity follows them
  const until = Date.now() + 1000 * Number(arg('--deadline') || 900);
  // each player's monster slot is their seat in the MATCH line (live, the world's seats are whatever the server gave them)
  let pa = null, pb = null, sa, sb;
  while (Date.now() < until) {
    const seats = await seatsOf(bia.page);
    [sa, sb] = [seats[A], seats[B]];   // undefined until the page got a MATCH line seating both
    [pa, pb] = await Promise.all([positionsOf(ana.page), positionsOf(bia.page)]);
    if (A in seats && B in seats && pa?.slots[sa] && pa?.slots[sb] && pb?.slots[sa] && pb?.slots[sb]) break;
    await sleep(2000);
  }
  check('both games publish both monsters\' positions in the fight', !!(pa?.slots[sa] && pa?.slots[sb] && pb?.slots[sa] && pb?.slots[sb]), JSON.stringify([sa, sb, pa, pb]));
  const d = distance(pa.slots[sa], pa.slots[sb]);
  note(`Ana (slot ${sa}) at ${pa.slots[sa].map((v) => v.toFixed(1))}, Bia (slot ${sb}) at ${pa.slots[sb].map((v) => v.toFixed(1))}: ${d.toFixed(1)} units apart; camera right ${pa.cam.right.map((v) => v.toFixed(2))}`);
  check('the camera\'s screen right is a unit vector', Math.abs(Math.hypot(...pa.cam.right) - 1) < 1e-3, JSON.stringify(pa.cam));

  note(`monster heights: ${pa.heights.map((h) => h.toFixed(1)).join(', ')} units`);
  // in range, inside the near radius: full volume
  await setSpace(bia.page, { Near: d * 1.5, Far: d * 4 });
  await talk(ana.page, true);
  await sleep(1500);
  const inRange = await peakHeard(bia.page, A, 3000);
  check('in range, Bia hears Ana in the fight', inRange > HEARD, `peak ${inRange}`);
  // past the near radius the voice falls as near/d: the gain Bia's page applies against the distance read at the same moment (the
  // monsters may have moved since d was read: a player can still be landing), and the voice still heard, quieter
  await setSpace(bia.page, { Near: d / 4, Far: d * 4 });
  await sleep(1000);
  const farther = await peakHeard(bia.page, A, 3000);
  const [gainNow, posNow] = await Promise.all([bia.page.evaluate((n) => window.wotmVoice.gain(n), A), positionsOf(bia.page)]);
  const dNow = distance(posNow.slots[sa], posNow.slots[sb]);
  note(`past near: distance now ${dNow.toFixed(1)}, gain ${gainNow?.toFixed(3)} (near/d ${(d / 4 / dNow).toFixed(3)}), heard peak ${farther.toFixed(4)} vs ${inRange.toFixed(4)} at full volume`);
  check('past the near radius the gain is near/d and the voice is still heard, quieter', Math.abs(gainNow - d / 4 / dNow) < 0.02 && farther > SILENT && farther < inRange, `gain ${gainNow}, near/d ${d / 4 / dNow}, ${farther} vs ${inRange}`);
  // out of range: Bia's far radius inside the distance; her page cuts Ana and tells Ana's page to stop sending
  await setSpace(bia.page, { Near: Math.max(1, d / 10), Far: d / 2 });
  await sleep(1500);
  const sentA = await linkTo(ana.page, B);
  await sleep(3000);
  const sentB = await linkTo(ana.page, B);
  const outOfRange = await peakHeard(bia.page, A, 3000);
  check('out of range, Bia hears nothing of Ana', outOfRange < SILENT, `peak ${outOfRange}`);
  const keptSending = (sentB.packetsSent - sentA.packetsSent) / 3;
  check('out of range, Ana\'s page stops sending to Bia (range gating: no relay traffic)', keptSending < 5, `${keptSending} packets/s`);
  // back in range: heard again
  await setSpace(bia.page, { Near: d * 1.5, Far: d * 4 });
  await sleep(1500);
  const back = await peakHeard(bia.page, A, 3000);
  check('back in range, Bia hears Ana again', back > HEARD, `peak ${back}`);
  await talk(ana.page, false);
  if (shots) for (const p of players) await p.page.screenshot({ path: join(shots, `voice_${p.name}.png`) });

  // voice never touches the simulation: the game runs on with voice on and the state hashes agree
  const FRAMES = Number(arg('--frames') || 400);
  const pageLogs = () => Promise.all(players.map((p) => p.page.evaluate(() => (window.wotmLog || []).join('\n'))));
  if (live) {   // no server log here: the pages' own frame hashes and desync messages (as world_live.mjs reads them)
    // the frames a page ran since its first hash line: the steps between its hash lines in log order (a page may join a fight already
    // far along, and the world's next fight starts again from frame 0)
    const framesRun = (t) => {
      let prev = -1, run = 0;
      for (const m of t.matchAll(/\[net\] hash of frame (\d+):/g)) { const f = Number(m[1]); if (prev >= 0 && f > prev) run += f - prev; prev = f; }
      return run;
    };
    let run = (await pageLogs()).map(framesRun);
    while (Date.now() < until && !run.every((n) => n >= FRAMES)) { await sleep(3000); run = (await pageLogs()).map(framesRun); }
    check(`both games ran ${FRAMES} frames on with voice on`, run.every((n) => n >= FRAMES), players.map((p, i) => `${p.name} ${run[i]}`).join(', '));
    const logs = await pageLogs();
    check('no desync message on either page', logs.every((t) => !/state differs|desync/i.test(t)));
  } else {
    const framesOf = (text, name) => Math.max(0, ...[...text.matchAll(new RegExp(`src=client lobby=WRLD player=${name} [^\\n]* frame=(\\d+) `, 'g'))].map((m) => Number(m[1])));
    const readServerLog = () => readFileSync(join(work, 'servers.log'), 'utf8');
    while (Date.now() < until && !players.every((p) => framesOf(readServerLog(), p.name) >= FRAMES)) await sleep(2000);
    const serverLog = readServerLog();
    check(`both games ran ${FRAMES} frames together with voice on`, players.every((p) => framesOf(serverLog, p.name) >= FRAMES), players.map((p) => `${p.name} ${framesOf(serverLog, p.name)}`).join(', '));
    check('the server saw no desync', !/DESYNC/i.test(serverLog), serverLog.split('\n').filter((l) => /DESYNC/i.test(l)).slice(0, 2).join(' | '));
  }
  // each page's hash lines by fight (the world's next fight starts again from frame 0), paired from the latest backwards: live, the two
  // pages may have joined in different fights but share the latest one; read again while one page has begun a fight the other has not
  const fights = (t) => {
    const all = [];
    let prev = -1;
    for (const [, f, h] of t.matchAll(/\[net\] hash of frame (\d+): ([0-9a-f]+)/g)) {
      if (Number(f) <= prev || !all.length) all.push(new Map());
      all.at(-1).set(Number(f), h);
      prev = Number(f);
    }
    return all;
  };
  const last = (m) => Math.max(...m.keys());
  const sameFight = ([a, b]) => a.length > 0 && b.length > 0 && Math.abs(last(a.at(-1)) - last(b.at(-1))) < 600;
  let texts = await pageLogs();
  for (let i = 0; i < 5 && !sameFight(texts.map(fights)); i++) { await sleep(3000); texts = await pageLogs(); }
  texts.forEach((t, i) => writeFileSync(join(work, `page_${players[i].name}.log`), t));
  const [fa, fb] = texts.map(fights);
  const pairs2 = sameFight([fa, fb]) ? Array.from({ length: Math.min(fa.length, fb.length) }, (_, k) => [fa.at(-1 - k), fb.at(-1 - k)]) : [];
  const shared = pairs2.flatMap(([ha, hb]) => [...ha.keys()].filter((f) => hb.has(f)).map((f) => ha.get(f) === hb.get(f)));
  check('the page logs\' state hashes agree on every shared frame', shared.length > 0 && shared.every(Boolean), `${shared.length} shared, ${shared.filter((s) => !s).length} differ`);
  note(`${shared.length} state hash line(s) printed on both pages, over ${pairs2.length} fight(s)`);
  check('no page threw', players.every((p) => p.errors.length === 0), players.flatMap((p) => p.errors).join('; '));

  // voice off: the links close and the relay's sessions end (coturn logs their usage)
  for (const p of players) await p.page.evaluate(() => document.getElementById('voiceToggle').click());   // the panel is hidden in the match
  await sleep(1500);
  if (relay) {   // live, the relay's log is on the VM (journalctl -u coturn); the relay to relay pairs above already show it relayed
    const turnText = readFileSync(relay.turnLog, 'utf8');
    const allocations = (turnText.match(/ALLOCATE processed, success|new relay socket/gi) ?? []).length;
    check('the relay allocated for the voice links', allocations > 0, turnText.slice(-400));
    note(`relay: ${allocations} allocation(s); usage lines: ${(turnText.match(/usage: .*/g) ?? []).slice(-4).join(' | ')}`);
  }
  await dumpTraces();
  await browser.close();
} catch (e) {
  check('the run', false, e.stack || e.message);
  await dumpTraces();
} finally {
  stop();
}
const failed = results.filter(([, ok]) => !ok).length;
console.log(`${results.length - failed} of ${results.length} checks passed (logs: ${work})`);
process.exit(failed ? 1 : 0);

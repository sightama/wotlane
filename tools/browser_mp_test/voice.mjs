// ABOUTME: Real-browser voice chat check: a local relay (lib/voice_relay.mjs) and wotm_server --world, two muted pages with a fake
// ABOUTME: microphone join the world and turn voice on: relay-only links, push to talk, and proximity that cuts a voice out of range.
// Usage: node tools/browser_mp_test/voice.mjs --site <built web_dist> --data <folder with game.iso and SCUS_971.97> [--browser chromium|chrome|firefox] [--relay cloudflare|coturn]
//        [--frames 400] [--deadline 900] [--keep-shots <dir>]
// Needs native/net/build/wotm_server (sh tools/test_net.sh notest) and coturn's turnserver on the PATH (brew install coturn).
import { spawn, execFileSync } from 'node:child_process';
import { mkdirSync, mkdtempSync, openSync, readFileSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import os from 'node:os';
import { REPO, chromiumOptions, freePort, launchFirefox, loadPlaywright } from './lib/infra.mjs';
import { startRelay } from './lib/voice_relay.mjs';
import { CELLS, distance, readPositions } from '../../web/voice_space.js';

const arg = (name) => (process.argv.includes(name) ? process.argv[process.argv.indexOf(name) + 1] : null);
const site = arg('--site'), data = arg('--data'), shots = arg('--keep-shots'), browserKind = arg('--browser') || 'chromium';
const relayMode = arg('--relay') || 'cloudflare';
if (!site || !data) {
  console.log('usage: node tools/browser_mp_test/voice.mjs --site <built web_dist> --data <folder with game.iso and SCUS_971.97> [--browser chromium|chrome|firefox] [--relay cloudflare|coturn] [--frames 400] [--deadline 900] [--keep-shots <dir>]');
  process.exit(2);
}
if (shots) mkdirSync(shots, { recursive: true });
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const results = [];
const check = (name, ok, detail = '') => { results.push([name, ok]); console.log(`${ok ? 'ok     ' : 'FAILED '} ${name}${ok || !detail ? '' : ': ' + detail}`); };
const note = (text) => console.log(`  ${text}`);

const work = mkdtempSync(join(os.tmpdir(), 'voice-check-'));
const [tcp, ws, web] = [await freePort(), await freePort(), await freePort()];
// the relay: Cloudflare's path (wotm_server fetches from a stand-in of the API, which mints coturn credentials) or coturn's own
const relay = await startRelay(work, relayMode);

const wav = join(work, 'voice.wav');
execFileSync('python3', [join(REPO, 'tools/browser_mp_test/lib/voice_wav.py'), wav, '30']);

const log = openSync(join(work, 'servers.log'), 'w');
const children = [
  spawn(join(REPO, 'native/net/build/wotm_server'), ['--port', String(tcp), '--ws-port', String(ws), '--world', '--world-wait', '45', ...relay.serverArgs], { stdio: ['ignore', log, log] }),
  spawn('python3', [join(REPO, 'tools/serve_web.py'), '--port', String(web), '--site', site, '--data', data], { stdio: ['ignore', log, log] }),
];
const stop = () => { children.forEach((c) => c.kill()); relay.stop(); };
process.on('exit', stop);

const hashes = (text) => new Map([...text.matchAll(/\[net\] hash of frame (\d+): ([0-9a-f]+)/g)].map((m) => [Number(m[1]), m[2]]));

// every VOICE line a page sends, kept for the audit of what left it
const RECORD = () => {
  window.voiceSent = [];
  const send = WebSocket.prototype.send;
  WebSocket.prototype.send = function (data) {
    if (typeof data === 'string' && data.startsWith('VOICE ')) window.voiceSent.push(data);
    return send.call(this, data);
  };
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
const positionsOf = async (page) => {
  const cells = await page.evaluate((n) => Array.from({ length: n }, (_, i) => window.Module?._wotm_web_voice?.(i)), CELLS.total);
  return readPositions((i) => cells[i]);
};
// as another tab would: the page reads its voice preferences again on a storage event
const setSpace = (page, space) => page.evaluate((s) => {
  for (const [k, v] of Object.entries(s)) localStorage.setItem('wotlane.voice' + k, String(v));
  window.dispatchEvent(new StorageEvent('storage'));
}, space);

const HEARD = 0.01, SILENT = 0.002;   // a heard voice is well above this floor; a cut one well under it

try {
  for (let i = 0; i < 50; i++) { try { if ((await fetch(`http://127.0.0.1:${web}/`)).ok) break; } catch { /* not up yet */ } await sleep(200); }
  const pw = await loadPlaywright();
  let browser;
  if (browserKind === 'firefox') {   // Firefox's fake microphone is a steady tone (it takes no file); no permission prompt
    // Firefox leaves loopback addresses out of ICE, and this run's relay is on 127.0.0.1 (a real one never is)
    browser = await launchFirefox(pw, { prefs: { 'media.navigator.streams.fake': true, 'media.navigator.permission.disabled': true,
      'media.peerconnection.ice.loopback': true } });
  } else {
    const opts = chromiumOptions({ browser: browserKind, unlockFrames: true });
    opts.args.push('--use-fake-device-for-media-stream', '--use-fake-ui-for-media-stream', `--use-file-for-fake-audio-capture=${wav}`);
    browser = await pw.chromium.launch(opts);
  }
  const players = [];
  for (const [name, monster] of [['Ana', '3'], ['Bia', '5']]) {
    const context = await browser.newContext({ viewport: { width: 640, height: 400 }, ...(browserKind === 'firefox' ? {} : { permissions: ['microphone'] }) });
    await context.addInitScript(RECORD);
    const page = await context.newPage();
    const errors = [];
    page.on('pageerror', (e) => errors.push(e.message));
    await page.goto(`http://127.0.0.1:${web}/?world=1&server=ws://127.0.0.1:${ws}`);
    await page.fill('#name', name);
    await page.locator('#joinWorld:not([hidden])').waitFor({ timeout: 20000 });
    await page.selectOption('#monster', monster);
    await page.click('#joinWorld');
    await page.locator('#inLobby:not([hidden])').waitFor({ timeout: 10000 });
    players.push({ name, page, errors });
  }
  const [ana, bia] = players;
  for (const p of players) await p.page.click('#voiceToggle');
  const linked = async () => (await Promise.all(players.map((p) => statsOf(p.page)))).every((s) => s.length === 1 && s[0].state === 'connected');
  for (let i = 0; i < 60 && !(await linked()); i++) await sleep(250);
  check('both pages turned voice on with a microphone and linked to each other', await linked(),
    JSON.stringify(await Promise.all(players.map((p) => p.page.evaluate(() => window.wotmVoice.state())))));

  if (relayMode === 'cloudflare')   // the server's credential came from the API: one fetch for both pages, with the key's secret as bearer
    check('wotm_server fetched one credential from the Cloudflare API stand-in, authorized, for both pages', relay.requests.length === 1 &&
      /^Bearer /.test(relay.requests[0].auth ?? '') && JSON.parse(relay.requests[0].body).ttl === 600, JSON.stringify(relay.requests));
  // relay only: the pair each link uses is relay on both ends, and nothing a page sent carried another kind of address
  const pairs = await Promise.all(players.map((p) => statsOf(p.page)));
  check('every link\'s selected candidate pair is relay to relay', pairs.flat().every((s) => s.local === 'relay' && s.remote === 'relay'), JSON.stringify(pairs));
  const sent = (await Promise.all(players.map((p) => p.page.evaluate(() => window.voiceSent)))).flat();
  const bodies = sent.filter((l) => /^VOICE to \S+ (offer|answer|ice) /.test(l)).map((l) => Buffer.from(l.split(' ')[4], 'base64').toString('utf8'));
  const candidates = bodies.flatMap((b) => [...b.matchAll(/candidate:[^"\\]*/g)].map((m) => m[0]));
  check('no signal a page sent carried a host, reflexive or peer address', candidates.length > 0 && candidates.every((c) => / typ relay /.test(c)) &&
    bodies.every((b) => !/ typ (host|srflx|prflx)/.test(b)), candidates.filter((c) => !/ typ relay /.test(c)).slice(0, 3).join(' | '));
  note(`${sent.length} VOICE line(s) sent, ${candidates.length} candidate(s), all relay`);
  // no address but the relay's anywhere in a signal: a relay candidate's related address is blanked (0.0.0.0), and the descriptions'
  // own lines hold only 0.0.0.0 or this run's relay, 127.0.0.1
  const addresses = new Set(bodies.flatMap((b) => [...b.matchAll(/\b\d{1,3}(?:\.\d{1,3}){3}\b/g)].map((m) => m[0])));
  check('no IPv4 address but the relay\'s (or 0.0.0.0) in any signal; every relay candidate says raddr 0.0.0.0 rport 0',
    [...addresses].every((a) => a === '127.0.0.1' || a === '0.0.0.0') && candidates.every((c) => !/ raddr /.test(c) || / raddr 0\.0\.0\.0 rport 0\b/.test(c)),
    `${[...addresses].join(', ')} | ${candidates.slice(0, 2).join(' | ')}`);
  check('one whole description per link: no trickled candidate was sent', !sent.some((l) => /^VOICE to \S+ ice /.test(l)), sent.filter((l) => / ice /.test(l)).length + ' ice line(s)');

  // push to talk in the world's waiting room: Ana holds V, Bia hears her; released, nothing
  await ana.page.keyboard.down('KeyV');
  const held = await peakHeard(bia.page, 'Ana', 3000);
  await ana.page.keyboard.up('KeyV');
  await sleep(500);
  const released = await peakHeard(bia.page, 'Ana', 2000);
  check('push to talk: Bia hears Ana while she holds V', held > HEARD, `peak ${held}`);
  check('push to talk: nothing once she lets go', released < SILENT, `peak ${released}`);
  const quiet = await peakHeard(ana.page, 'Bia', 2000);
  check('Ana hears nothing from Bia, who never pressed V', quiet < SILENT, `peak ${quiet}`);

  // the relay's egress toward one listener while one player talks: Bia's received bytes and packets over 10 s of Ana talking
  await ana.page.keyboard.down('KeyV');
  await sleep(1000);
  const before = await linkTo(bia.page, 'Ana');
  const t0 = Date.now();
  await sleep(10000);
  const after = await linkTo(bia.page, 'Ana');
  const secs = (Date.now() - t0) / 1000;
  await ana.page.keyboard.up('KeyV');
  const bps = ((after.bytesReceived - before.bytesReceived) * 8) / secs, pps = (after.packetsReceived - before.packetsReceived) / secs;
  // on the wire each packet also carries IPv4 + UDP headers (28 bytes) and the TURN ChannelData header (4 bytes)
  const wireBps = bps + pps * 32 * 8;
  note(`egress to one listener while one player talks: ${(bps / 1000).toFixed(1)} kbps of payload, ${pps.toFixed(1)} packets/s, ` +
    `${(wireBps / 1000).toFixed(1)} kbps on the wire, ${((wireBps / 8) * 3600 / 1e6).toFixed(1)} MB an hour`);
  writeFileSync(join(work, 'egress.json'), JSON.stringify({ secs, bps, pps, wireBps }, null, 2));
  check('the measured stream is a talking voice (more than 40 packets a second)', pps > 40, `${pps}`);

  // the fight: the world starts on its own; the game publishes the monsters' positions; proximity follows them
  const until = Date.now() + 1000 * Number(arg('--deadline') || 900);
  let pa = null, pb = null;
  while (Date.now() < until) {
    [pa, pb] = await Promise.all([positionsOf(ana.page), positionsOf(bia.page)]);
    if (pa?.slots[0] && pa?.slots[1] && pb?.slots[0] && pb?.slots[1]) break;
    await sleep(2000);
  }
  check('both games publish both monsters\' positions in the fight', !!(pa?.slots[1] && pb?.slots[0]), JSON.stringify([pa, pb]));
  const d = distance(pa.slots[0], pa.slots[1]);
  note(`Ana at ${pa.slots[0].map((v) => v.toFixed(1))}, Bia at ${pa.slots[1].map((v) => v.toFixed(1))}: ${d.toFixed(1)} units apart; camera right ${pa.cam.right.map((v) => v.toFixed(2))}`);
  check('the camera\'s screen right is a unit vector', Math.abs(Math.hypot(...pa.cam.right) - 1) < 1e-3, JSON.stringify(pa.cam));

  note(`monster heights: ${pa.heights.map((h) => h.toFixed(1)).join(', ')} units`);
  // in range, inside the near radius: full volume
  await setSpace(bia.page, { Near: d * 1.5, Far: d * 4 });
  await ana.page.keyboard.down('KeyV');
  await sleep(1500);
  const inRange = await peakHeard(bia.page, 'Ana', 3000);
  check('in range, Bia hears Ana in the fight', inRange > HEARD, `peak ${inRange}`);
  // past the near radius the voice falls as near/d: the gain Bia's page applies against the distance read at the same moment (the
  // monsters may have moved since d was read: a player can still be landing), and the voice still heard, quieter
  await setSpace(bia.page, { Near: d / 4, Far: d * 4 });
  await sleep(1000);
  const farther = await peakHeard(bia.page, 'Ana', 3000);
  const [gainNow, posNow] = await Promise.all([bia.page.evaluate(() => window.wotmVoice.gain('Ana')), positionsOf(bia.page)]);
  const dNow = distance(posNow.slots[0], posNow.slots[1]);
  note(`past near: distance now ${dNow.toFixed(1)}, gain ${gainNow?.toFixed(3)} (near/d ${(d / 4 / dNow).toFixed(3)}), heard peak ${farther.toFixed(4)} vs ${inRange.toFixed(4)} at full volume`);
  check('past the near radius the gain is near/d and the voice is still heard, quieter', Math.abs(gainNow - d / 4 / dNow) < 0.02 && farther > SILENT && farther < inRange, `gain ${gainNow}, near/d ${d / 4 / dNow}, ${farther} vs ${inRange}`);
  // out of range: Bia's far radius inside the distance; her page cuts Ana and tells Ana's page to stop sending
  await setSpace(bia.page, { Near: Math.max(1, d / 10), Far: d / 2 });
  await sleep(1500);
  const sentA = await linkTo(ana.page, 'Bia');
  await sleep(3000);
  const sentB = await linkTo(ana.page, 'Bia');
  const outOfRange = await peakHeard(bia.page, 'Ana', 3000);
  check('out of range, Bia hears nothing of Ana', outOfRange < SILENT, `peak ${outOfRange}`);
  const keptSending = (sentB.packetsSent - sentA.packetsSent) / 3;
  check('out of range, Ana\'s page stops sending to Bia (range gating: no relay traffic)', keptSending < 5, `${keptSending} packets/s`);
  // back in range: heard again
  await setSpace(bia.page, { Near: d * 1.5, Far: d * 4 });
  await sleep(1500);
  const back = await peakHeard(bia.page, 'Ana', 3000);
  check('back in range, Bia hears Ana again', back > HEARD, `peak ${back}`);
  await ana.page.keyboard.up('KeyV');
  if (shots) for (const p of players) await p.page.screenshot({ path: join(shots, `voice_${p.name}.png`) });

  // voice never touches the simulation: the game runs on with voice on and the state hashes agree
  const FRAMES = Number(arg('--frames') || 400);
  const framesOf = (text, name) => Math.max(0, ...[...text.matchAll(new RegExp(`src=client lobby=WRLD player=${name} [^\\n]* frame=(\\d+) `, 'g'))].map((m) => Number(m[1])));
  const readServerLog = () => readFileSync(join(work, 'servers.log'), 'utf8');
  while (Date.now() < until && !players.every((p) => framesOf(readServerLog(), p.name) >= FRAMES)) await sleep(2000);
  const serverLog = readServerLog();
  check(`both games ran ${FRAMES} frames together with voice on`, players.every((p) => framesOf(serverLog, p.name) >= FRAMES), players.map((p) => `${p.name} ${framesOf(serverLog, p.name)}`).join(', '));
  check('the server saw no desync', !/DESYNC/i.test(serverLog), serverLog.split('\n').filter((l) => /DESYNC/i.test(l)).slice(0, 2).join(' | '));
  const texts = await Promise.all(players.map((p) => p.page.evaluate(() => (window.wotmLog || []).join('\n'))));
  texts.forEach((t, i) => writeFileSync(join(work, `page_${players[i].name}.log`), t));
  const [ha, hb] = texts.map(hashes);
  const shared = [...ha.keys()].filter((f) => hb.has(f));
  check('the page logs\' state hashes agree on every shared frame', shared.length > 0 && shared.every((f) => ha.get(f) === hb.get(f)), `${shared.length} shared`);
  note(`${shared.length} state hash line(s) printed on both pages`);
  check('no page threw', players.every((p) => p.errors.length === 0), players.flatMap((p) => p.errors).join('; '));

  // voice off: the links close and the relay's sessions end (coturn logs their usage)
  for (const p of players) await p.page.evaluate(() => document.getElementById('voiceToggle').click());   // the panel is hidden in the match
  await sleep(1500);
  const turnText = readFileSync(relay.turnLog, 'utf8');
  const allocations = (turnText.match(/ALLOCATE processed, success|new relay socket/gi) ?? []).length;
  check('the relay allocated for the voice links', allocations > 0, turnText.slice(-400));
  note(`relay: ${allocations} allocation(s); usage lines: ${(turnText.match(/usage: .*/g) ?? []).slice(-4).join(' | ')}`);
  await browser.close();
} catch (e) {
  check('the run', false, e.stack || e.message);
} finally {
  stop();
}
const failed = results.filter(([, ok]) => !ok).length;
console.log(`${results.length - failed} of ${results.length} checks passed (logs: ${work})`);
process.exit(failed ? 1 : 0);

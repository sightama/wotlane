// ABOUTME: Voice chat's lobby controls in real browsers, without the game: a local relay and wotm_server, web/ served as the site, two
// ABOUTME: muted pages in a private lobby. The owner turns voice off and on for the lobby, and safe mode hides voice chat in a browser.
// Usage: node tools/browser_mp_test/voice_lobby.mjs [--browser chromium|firefox] [--keep-shots <dir>]
// Needs native/net/build/wotm_server (sh tools/test_net.sh notest) and coturn's turnserver on the PATH (brew install coturn).
import { spawn } from 'node:child_process';
import { mkdirSync, mkdtempSync, openSync } from 'node:fs';
import { join } from 'node:path';
import os from 'node:os';
import { REPO, freePort, loadPlaywright } from './lib/infra.mjs';
import { allLinked, host, join as joinLobby, voiceOn, launchVoiceBrowser, openVoicePage, until, voiceState as state } from './lib/voice_pages.mjs';
import { startRelay } from './lib/voice_relay.mjs';

const arg = (name) => (process.argv.includes(name) ? process.argv[process.argv.indexOf(name) + 1] : null);
const shots = arg('--keep-shots'), browserKind = arg('--browser') || 'chromium';
if (shots) mkdirSync(shots, { recursive: true });
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const results = [];
const check = (name, ok, detail = '') => { results.push([name, ok]); console.log(`${ok ? 'ok     ' : 'FAILED '} ${name}${ok || !detail ? '' : ': ' + detail}`); };

const work = mkdtempSync(join(os.tmpdir(), 'voice-lobby-'));
const [tcp, ws, web] = [await freePort(), await freePort(), await freePort()];
const relay = await startRelay(work);
const log = openSync(join(work, 'servers.log'), 'w');
const children = [
  spawn(join(REPO, 'native/net/build/wotm_server'), ['--port', String(tcp), '--ws-port', String(ws), ...relay.serverArgs], { stdio: ['ignore', log, log] }),
  spawn('python3', [join(REPO, 'tools/serve_web.py'), '--port', String(web), '--site', join(REPO, 'web'), '--data', work], { stdio: ['ignore', log, log] }),
];
const stop = () => { children.forEach((c) => c.kill()); relay.stop(); };
process.on('exit', stop);

const linked = (pages) => allLinked(pages, 1);

try {
  for (let i = 0; i < 50; i++) { try { if ((await fetch(`http://127.0.0.1:${web}/`)).ok) break; } catch { /* not up yet */ } await sleep(200); }
  const pw = await loadPlaywright();
  const browser = await launchVoiceBrowser(pw, browserKind);
  const errors = [];
  const open = (name) => openVoicePage(browser, browserKind, `http://127.0.0.1:${web}/?server=ws://127.0.0.1:${ws}`, name, errors);
  const ana = await open('Ana');
  const code = await host(ana);
  const bia = await open('Bia');
  await joinLobby(bia, code);
  check('both pages sit in the private lobby with the Voice button', await ana.locator('#voiceToggle').isVisible() && await bia.locator('#voiceToggle').isVisible());
  check('voice turns on by itself as each page joins, one microphone request each', await voiceOn(ana) && await voiceOn(bia)
    && (await Promise.all([ana, bia].map((p) => p.evaluate(() => window.micAsks)))).every((n) => n === 1));
  check('both link through the relay', await until(() => linked([ana, bia])));

  // the owner turns voice off for the lobby: every member drops out of voice and cannot turn it on again
  await ana.uncheck('#lobbyVoice');
  check('the owner\'s Voice chat box off: both pages leave voice', await until(async () => !(await state(ana)).on && !(await state(bia)).on));
  check('the guest\'s Voice button is disabled, with the reason', await bia.locator('#voiceToggle').isDisabled() &&
    (await bia.locator('#voiceNote').textContent()) === 'The lobby owner turned voice chat off.', await bia.locator('#voiceNote').textContent());
  check('the owner\'s note says why, with no voice error (the page sent nothing the server would refuse)',
    (await ana.locator('#voiceNote').textContent()) === 'The lobby owner turned voice chat off.', await ana.locator('#voiceNote').textContent());
  check('the guest\'s settings line says voice chat is off', /voice chat off/.test(await bia.locator('#guestSettings').textContent()), await bia.locator('#guestSettings').textContent());
  if (shots) await bia.screenshot({ path: join(shots, 'lobby_voice_off.png') });
  await ana.check('#lobbyVoice');
  check('on again: the guest\'s button works again', await until(async () => !(await bia.locator('#voiceToggle').isDisabled())));
  for (const p of [ana, bia]) await p.click('#voiceToggle');
  check('both link again', await until(() => linked([ana, bia])));

  // safe mode: Hide voice chat turns it off and keeps it hidden in this browser, until Show voice chat
  await bia.click('#voiceHide');
  check('Hide voice chat: Bia leaves voice and sees only Show voice chat', await until(async () => !(await state(bia)).on) &&
    await bia.locator('#voiceControls').isHidden() && await bia.locator('#voiceShow').isVisible());
  await bia.click('#leave');
  await bia.locator('#choose:not([hidden])').waitFor({ timeout: 10000 });
  await joinLobby(bia, code);
  check('back in a lobby, voice chat stays hidden in this browser', await bia.locator('#voiceControls').isHidden() && await bia.locator('#voiceShow').isVisible());
  if (shots) await bia.screenshot({ path: join(shots, 'lobby_voice_hidden.png') });
  await bia.click('#voiceShow');
  check('Show voice chat brings the controls back, voice still off', await bia.locator('#voiceToggle').isVisible() && !(await state(bia)).on);
  // after Leave and Join again in the same page, the Voice button runs one session: one microphone request, voice on, linked again
  const asksBefore = await bia.evaluate(() => window.micAsks);
  await bia.click('#voiceToggle');
  check('voice on again after a rejoin: one session, one microphone request', await until(async () => (await state(bia)).on) &&
    await until(() => linked([ana, bia])) && (await bia.evaluate(() => window.micAsks)) - asksBefore === 1,
    `mic asked ${(await bia.evaluate(() => window.micAsks)) - asksBefore} time(s), state ${JSON.stringify(await state(bia))}`);
  // voice turned off while the browser still asks about the microphone: once allowed, the mic is stopped at once, the page throws
  // nothing and the others never see this player in voice
  await bia.click('#voiceToggle');   // off
  check('voice off again', await until(async () => !(await state(bia)).on));
  await bia.evaluate(() => { window.micDelayMs = 1500; });
  await bia.click('#voiceToggle');   // on: the prompt is open
  await bia.click('#voiceToggle');   // off before it is answered
  await sleep(2500);
  const live = await bia.evaluate(() => window.micTracks.filter((t) => t.readyState === 'live').length);
  check('off while the mic prompt is open: no live microphone afterwards, voice off, Ana has no link to Bia', live === 0 &&
    !(await state(bia)).on && !(await state(ana)).peers.includes('Bia'), `${live} live track(s), ${JSON.stringify(await state(bia))}, Ana ${JSON.stringify(await state(ana))}`);
  await bia.evaluate(() => { window.micDelayMs = 0; });
  const notes = await Promise.all([ana, bia].map((p) => p.locator('#voiceNote').textContent()));
  check('no voice error note on either page', notes.every((n) => !/hiccup|too fast|could not/.test(n)), JSON.stringify(notes));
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

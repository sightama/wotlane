// ABOUTME: Voice chat's lobby controls in real browsers, without the game: a local relay and wotm_server, web/ served as the site, two
// ABOUTME: muted pages in a private lobby. The owner turns voice off and on for the lobby, and safe mode hides voice chat in a browser.
// Usage: node tools/browser_mp_test/voice_lobby.mjs [--browser chromium|firefox] [--relay cloudflare|coturn] [--keep-shots <dir>]
// Needs native/net/build/wotm_server (sh tools/test_net.sh notest) and coturn's turnserver on the PATH (brew install coturn).
import { spawn } from 'node:child_process';
import { mkdirSync, mkdtempSync, openSync } from 'node:fs';
import { join } from 'node:path';
import os from 'node:os';
import { REPO, chromiumOptions, freePort, launchFirefox, loadPlaywright } from './lib/infra.mjs';
import { startRelay } from './lib/voice_relay.mjs';

const arg = (name) => (process.argv.includes(name) ? process.argv[process.argv.indexOf(name) + 1] : null);
const shots = arg('--keep-shots'), browserKind = arg('--browser') || 'chromium', relayMode = arg('--relay') || 'cloudflare';
if (shots) mkdirSync(shots, { recursive: true });
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const results = [];
const check = (name, ok, detail = '') => { results.push([name, ok]); console.log(`${ok ? 'ok     ' : 'FAILED '} ${name}${ok || !detail ? '' : ': ' + detail}`); };

const work = mkdtempSync(join(os.tmpdir(), 'voice-lobby-'));
const [tcp, ws, web] = [await freePort(), await freePort(), await freePort()];
const relay = await startRelay(work, relayMode);
const log = openSync(join(work, 'servers.log'), 'w');
const children = [
  spawn(join(REPO, 'native/net/build/wotm_server'), ['--port', String(tcp), '--ws-port', String(ws), ...relay.serverArgs], { stdio: ['ignore', log, log] }),
  spawn('python3', [join(REPO, 'tools/serve_web.py'), '--port', String(web), '--site', join(REPO, 'web'), '--data', work], { stdio: ['ignore', log, log] }),
];
const stop = () => { children.forEach((c) => c.kill()); relay.stop(); };
process.on('exit', stop);

const state = (page) => page.evaluate(() => window.wotmVoice.state());
const linked = async (pages) => (await Promise.all(pages.map((p) => p.evaluate(() => window.wotmVoice.stats())))).every((s) => s.length === 1 && s[0].state === 'connected');
async function until(fn, ms = 15000) {
  const end = Date.now() + ms;
  while (Date.now() < end) { if (await fn()) return true; await sleep(250); }
  return false;
}

try {
  for (let i = 0; i < 50; i++) { try { if ((await fetch(`http://127.0.0.1:${web}/`)).ok) break; } catch { /* not up yet */ } await sleep(200); }
  const pw = await loadPlaywright();
  let browser;
  if (browserKind === 'firefox') {   // the relay is on 127.0.0.1, which Firefox leaves out of ICE unless told
    browser = await launchFirefox(pw, { prefs: { 'media.navigator.streams.fake': true, 'media.navigator.permission.disabled': true, 'media.peerconnection.ice.loopback': true } });
  } else {
    const opts = chromiumOptions({ browser: 'chromium' });
    opts.args.push('--use-fake-device-for-media-stream', '--use-fake-ui-for-media-stream');
    browser = await pw.chromium.launch(opts);
  }
  const errors = [];
  const open = async (name) => {
    const ctx = await browser.newContext({ viewport: { width: 480, height: 900 }, ...(browserKind === 'firefox' ? {} : { permissions: ['microphone'] }) });
    // every microphone request, counted: a page must hold one session (and one live mic) at most
    await ctx.addInitScript(() => {
      window.micAsks = 0;
      const md = navigator.mediaDevices;
      const ask = md.getUserMedia.bind(md);
      md.getUserMedia = (c) => { ++window.micAsks; return ask(c); };
    });
    const page = await ctx.newPage();
    page.on('pageerror', (e) => errors.push(`${name}: ${e.message}`));
    await page.goto(`http://127.0.0.1:${web}/?server=ws://127.0.0.1:${ws}`);
    await page.fill('#name', name);
    return page;
  };
  const ana = await open('Ana');
  await ana.locator('#host:not([disabled])').waitFor({ timeout: 20000 });
  await ana.click('#host');
  await ana.locator('#inLobby:not([hidden])').waitFor({ timeout: 10000 });
  const code = (await ana.locator('#code').textContent()).trim();
  const bia = await open('Bia');
  await bia.locator('#join:not([disabled])').waitFor({ timeout: 20000 });
  await bia.fill('#joinCode', code);
  await bia.click('#join');
  await bia.locator('#inLobby:not([hidden])').waitFor({ timeout: 10000 });
  check('both pages sit in the private lobby with the Voice button', await ana.locator('#voiceToggle').isVisible() && await bia.locator('#voiceToggle').isVisible());
  check('voice is off until the player turns it on (nothing asked of the microphone, no link)', !(await state(ana)).on && !(await state(bia)).on);

  for (const p of [ana, bia]) await p.click('#voiceToggle');
  check('both turn voice on and link through the relay', await until(() => linked([ana, bia])));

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
  await bia.fill('#joinCode', code);
  await bia.click('#join');
  await bia.locator('#inLobby:not([hidden])').waitFor({ timeout: 10000 });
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

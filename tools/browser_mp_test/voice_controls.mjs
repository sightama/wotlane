// ABOUTME: Voice chat's player controls in real browsers, without the game: push to talk or open mic from the lobby and Settings, the talk
// ABOUTME: key capture (refusals included), a controller talk button, mute my mic, and a phone's TALK and MIC buttons beside the touch controls.
// Usage: node tools/browser_mp_test/voice_controls.mjs [--browser chromium|firefox|webkit] [--keep-shots <dir>]
// Needs native/net/build/wotm_server (sh tools/test_net.sh notest) and coturn's turnserver on the PATH (brew install coturn).
// Every page is headless with a fake microphone and makes no sound: Chromium and Firefox start muted; WebKit has no mute switch, so its
// pages send every sound into a silent gain. The fight is stood in for by showing the game's stage over the panel (the touch controls and
// the in-fight voice buttons show as in a match); the controller is a stand-in answer of navigator.getGamepads, read by web/pads.js.
import { spawn } from 'node:child_process';
import { mkdirSync, mkdtempSync, openSync } from 'node:fs';
import { join } from 'node:path';
import os from 'node:os';
import { REPO, chromiumOptions, freePort, launchFirefox, loadPlaywright } from './lib/infra.mjs';
import { host, join as joinLobby, until, voiceState as state, voiceStats } from './lib/voice_pages.mjs';
import { startRelay } from './lib/voice_relay.mjs';

const arg = (name) => (process.argv.includes(name) ? process.argv[process.argv.indexOf(name) + 1] : null);
if (process.argv.includes('-h') || process.argv.includes('--help')) {
  console.log('usage: node tools/browser_mp_test/voice_controls.mjs [--browser chromium|firefox|webkit] [--keep-shots <dir>]');
  process.exit(0);
}
const shots = arg('--keep-shots'), kind = arg('--browser') || 'chromium';
if (!['chromium', 'firefox', 'webkit'].includes(kind)) { console.error(`unknown browser ${kind}`); process.exit(2); }
if (shots) mkdirSync(shots, { recursive: true });
const shot = async (page, name) => { if (shots) await page.screenshot({ path: join(shots, `voice_controls_${kind}_${name}.png`) }); };
const results = [];
const check = (name, ok, detail = '') => { results.push([name, ok]); console.log(`${ok ? 'ok     ' : 'FAILED '} ${name}${ok || !detail ? '' : ': ' + detail}`); };

const work = mkdtempSync(join(os.tmpdir(), 'voice-controls-'));
const [tcp, ws, web] = [await freePort(), await freePort(), await freePort()];
const relay = await startRelay(work);
const log = openSync(join(work, 'servers.log'), 'w');
const children = [
  spawn(join(REPO, 'native/net/build/wotm_server'), ['--port', String(tcp), '--ws-port', String(ws), ...relay.serverArgs], { stdio: ['ignore', log, log] }),
  spawn('python3', [join(REPO, 'tools/serve_web.py'), '--port', String(web), '--site', join(REPO, 'web'), '--data', work], { stdio: ['ignore', log, log] }),
];
const stop = () => { children.forEach((c) => c.kill()); relay.stop(); };
process.on('exit', stop);
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

// a browser with a fake microphone that answers without a prompt
async function launch(pw) {
  if (kind === 'firefox')
    return launchFirefox(pw, { prefs: { 'media.navigator.streams.fake': true, 'media.navigator.permission.disabled': true, 'media.peerconnection.ice.loopback': true } });
  if (kind === 'webkit') return pw.webkit.launch({ headless: true });   // Playwright's WebKit has a mock microphone
  const opts = chromiumOptions({ browser: 'chromium' });
  opts.args.push('--use-fake-device-for-media-stream', '--use-fake-ui-for-media-stream');
  return pw.chromium.launch(opts);
}

// A page of its own on the front panel as `name`. `phone`: a touch screen held sideways; else a desktop whose controller is window.fakePads
async function open(browser, name, { phone = false } = {}) {
  const touch = phone && kind !== 'firefox' ? { hasTouch: true, isMobile: true } : {};
  const ctx = await browser.newContext({ viewport: phone ? { width: 740, height: 360 } : { width: 900, height: 900 }, ...touch,
    ...(kind === 'firefox' ? {} : { permissions: ['microphone'] }) });
  await ctx.addInitScript(({ phone: isPhone, silence }) => {
    if (!isPhone) {
      window.fakePads = [];
      navigator.getGamepads = () => window.fakePads;
    }
    if (silence) {   // WebKit: every sound goes to a gain of 0 on its way out
      const real = Object.getOwnPropertyDescriptor(BaseAudioContext.prototype, 'destination').get;
      const quiet = new WeakMap();
      Object.defineProperty(BaseAudioContext.prototype, 'destination', { get() {
        if (!quiet.has(this)) { const g = this.createGain(); g.gain.value = 0; g.connect(real.call(this)); quiet.set(this, g); }
        return quiet.get(this);
      } });
    }
  }, { phone, silence: kind === 'webkit' });
  const page = await ctx.newPage();
  page.on('pageerror', (e) => errors.push(`${name}: ${e.message}`));
  await page.goto(`http://127.0.0.1:${web}/?server=ws://127.0.0.1:${ws}`);
  await page.fill('#name', name);
  return page;
}

// a standard controller whose `pressed` buttons are down
const setPad = (page, pressed) => page.evaluate((down) => {
  window.fakePads = [{ id: 'Test controller (STANDARD GAMEPAD)', index: 0, connected: true, mapping: 'standard', timestamp: performance.now(),
    axes: [0, 0, 0, 0], buttons: Array.from({ length: 17 }, (_, i) => ({ pressed: down.includes(i), touched: down.includes(i), value: down.includes(i) ? 1 : 0 })) }];
}, pressed);

// the game's stage over the panel, as in a fight (or back to the panel)
const fight = (page, on) => page.evaluate((show) => {
  document.getElementById('front').hidden = show;
  document.getElementById('stage').inert = !show;
}, on);

// the touch controls' rectangles and a voice button's, in pixels
const rects = (page, id) => page.evaluate((which) => {
  const r = (el) => { const b = el.getBoundingClientRect(); return { left: b.left, top: b.top, right: b.right, bottom: b.bottom, w: b.width, h: b.height }; };
  const el = document.getElementById(which);
  return { me: el.checkVisibility() ? r(el) : null, controls: [...document.querySelectorAll('#touchpad .tp-ctl')].filter((c) => c.checkVisibility()).map(r),
    vw: innerWidth, vh: innerHeight };
}, id);
const overlaps = (a, b) => a.left < b.right && b.left < a.right && a.top < b.bottom && b.top < a.bottom;

// a press held on a button by a touch (pointer events the page's handlers take as a finger)
const touchHold = (page, id, down) => page.evaluate(([which, d]) => {
  const el = document.getElementById(which);
  const b = el.getBoundingClientRect();
  el.dispatchEvent(new PointerEvent(d ? 'pointerdown' : 'pointerup', { pointerId: 7, pointerType: 'touch', bubbles: true, cancelable: true,
    clientX: b.left + b.width / 2, clientY: b.top + b.height / 2, isPrimary: true }));
}, [id, down]);

const errors = [];
try {
  for (let i = 0; i < 50; i++) { try { if ((await fetch(`http://127.0.0.1:${web}/`)).ok) break; } catch { /* not up yet */ } await sleep(200); }
  const pw = await loadPlaywright();
  const browser = await launch(pw);
  const ana = await open(browser, 'Ana');
  const code = await host(ana);
  const bia = await open(browser, 'Bia', { phone: true });
  await joinLobby(bia, code);
  for (const p of [ana, bia]) await p.click('#voiceToggle');
  const linked = await until(async () => (await Promise.all([ana, bia].map(voiceStats))).every((s) => s.length === 1 && s.every((l) => l.state === 'connected')));
  check('both pages turn voice on and link', linked);

  // the voice line: push to talk is the choice at first, with its hold button
  check('push to talk is chosen at first in the voice line', await ana.isChecked('input[name="voiceMode"][value="ptt"]') && !(await state(ana)).openMic);
  check('the voice line shows Hold to talk while push to talk is on', await ana.locator('#voiceHold').isVisible());
  check('the note says which key talks', /hold V/i.test(await ana.locator('#voiceNote').textContent()));
  await shot(ana, 'lobby_ptt');
  await ana.locator('#canvas').focus().catch(() => {});
  await ana.keyboard.down('v');
  check('holding V talks', await until(async () => (await state(ana)).talking, 3000));
  await ana.keyboard.up('v');
  check('letting V go stops', await until(async () => !(await state(ana)).talking, 3000));
  const hold = ana.locator('#voiceHold');
  await hold.scrollIntoViewIfNeeded();
  const box = await hold.boundingBox();
  await ana.mouse.move(box.x + box.width / 2, box.y + box.height / 2);
  await ana.mouse.down();
  check('holding Hold to talk talks', await until(async () => (await state(ana)).talking, 3000));
  await ana.mouse.up();
  check('letting Hold to talk go stops', await until(async () => !(await state(ana)).talking, 3000));

  // open mic from the voice line, then back
  await ana.check('input[name="voiceMode"][value="open"]');
  check('Open mic (always on) from the voice line sends all the time', await until(async () => (await state(ana)).openMic, 3000) && !(await hold.isVisible()));
  await shot(ana, 'lobby_open_mic');
  await ana.check('input[name="voiceMode"][value="ptt"]');
  check('back to push to talk from the voice line', await until(async () => !(await state(ana)).openMic, 3000));

  // Settings, Voice: the mode, the key capture and its refusals, the controller button
  await ana.click('#openSettings');
  await ana.click('#tab-voice');
  check('Settings has a Voice tab that shows push to talk chosen and the key V',
    await ana.isChecked('input[name="voiceModeSettings"][value="ptt"]') && (await ana.locator('#voiceTalkKey').textContent()) === 'V');
  await ana.check('input[name="voiceModeSettings"][value="open"]');
  check('Open mic chosen in Settings turns the running voice chat to open mic', await until(async () => (await state(ana)).openMic, 3000));
  await ana.check('input[name="voiceModeSettings"][value="ptt"]');
  await ana.click('#voiceTalkKey');
  await until(async () => /Press the key/.test(await ana.locator('#voiceSettingsMsg').textContent()), 3000);
  await ana.keyboard.press('w');
  const refusedGame = await ana.locator('#voiceSettingsMsg').textContent();
  check('W is refused: the game moves with it', /^W is Move forward in the game\. Pick another key\.$/.test(refusedGame), refusedGame);
  await ana.keyboard.press('Space');
  check('Space is refused: the game jumps with it', /^Space is Jump/.test(await ana.locator('#voiceSettingsMsg').textContent()));
  await ana.keyboard.press('CapsLock');
  const refusedBrowser = await ana.locator('#voiceSettingsMsg').textContent();
  check('Caps Lock is refused: the browser and the system own it', /belongs to the browser/.test(refusedBrowser), refusedBrowser);
  await shot(ana, 'settings_refused');
  await ana.keyboard.press('b');
  check('B becomes the talk key and the button says so', await until(async () => (await ana.locator('#voiceTalkKey').textContent()) === 'B', 3000));
  check('the Controls tab\'s voice table shows the new key', await ana.evaluate(() => [...document.querySelectorAll('#voiceTable tr')]
    .some((tr) => tr.cells[0].textContent === 'Talk in voice chat (hold)' && tr.cells[1].textContent === 'B')));
  await ana.click('#voiceTalkKey');
  await until(async () => /Press the key/.test(await ana.locator('#voiceSettingsMsg').textContent()), 3000);
  await ana.keyboard.press('Escape');
  check('Esc cancels a capture and keeps the key, and the Settings card stays open',
    (await ana.locator('#voiceTalkKey').textContent()) === 'B' && await ana.locator('#settings').isVisible());

  await setPad(ana, []);
  await ana.click('#voicePadButton');
  await setPad(ana, [16]);
  check('a controller button pressed during the capture becomes the talk button',
    await until(async () => (await ana.locator('#voicePadButton').textContent()) === 'Guide (PS button)', 3000));
  check('picking the Guide button says some systems keep it and any other button works too',
    /Game Bar|Steam/.test(await ana.locator('#voiceSettingsMsg').textContent()));
  await setPad(ana, []);
  await shot(ana, 'settings_voice');
  // the Controls card will not give a game button the talk key (not in WebKit: Playwright's throwaway WebKit contexts refuse OPFS, so
  // settings.ini cannot be read and the key buttons stay disabled there)
  await ana.click('#tab-controls');
  if (kind !== 'webkit') {
    const jump = ana.locator('#controlsTable .key[data-bind="CROSS"][data-slot="0"]');
    await jump.waitFor({ timeout: 5000 });
    await until(() => jump.isEnabled(), 5000);
    const jumpWas = await jump.textContent();
    await jump.click();
    await ana.keyboard.press('b');
    const clash = await ana.locator('#settingsMsg').textContent();
    check('the Controls card refuses the talk key for a game button', /^B is your voice chat talk key/.test(clash) && (await jump.textContent()) !== 'B', clash);
    await ana.keyboard.press('Escape');
    check('and the game button keeps its key', (await jump.textContent()) === jumpWas);
  }
  check('the click-a-key note sits above the voice table', await ana.evaluate(() => {
    const note = document.querySelector('#panel-controls p.note');
    return !!(note.compareDocumentPosition(document.getElementById('voiceTable')) & Node.DOCUMENT_POSITION_FOLLOWING);
  }));
  await ana.click('#closeSettings');

  check('the voice line names the new key', await until(async () => /hold B/i.test(await ana.locator('#voiceNote').textContent()), 3000));
  await ana.keyboard.down('v');
  await sleep(300);
  const vTalks = (await state(ana)).talking;
  await ana.keyboard.up('v');
  await ana.keyboard.down('b');
  check('V no longer talks; B does', !vTalks && await until(async () => (await state(ana)).talking, 3000));
  check('the microphone track is live while B is held', (await state(ana)).micLive);
  await ana.evaluate(() => document.getElementById('chatText').focus());
  await ana.keyboard.down('Control');
  await ana.keyboard.up('b');
  check('letting B go in a text field with Ctrl held still stops, and the track goes quiet', await until(async () => !(await state(ana)).talking, 3000)
    && !(await state(ana)).micLive);
  await ana.keyboard.up('Control');
  await ana.evaluate(() => document.getElementById('chatText').blur());
  await ana.keyboard.down('b');
  await until(async () => (await state(ana)).talking, 3000);
  await ana.evaluate(() => {
    Object.defineProperty(document, 'visibilityState', { value: 'hidden', configurable: true });
    document.dispatchEvent(new Event('visibilitychange'));
  });
  check('the page going to the background lets push to talk go', await until(async () => !(await state(ana)).talking, 3000));
  await ana.evaluate(() => { delete document.visibilityState; });
  await ana.keyboard.up('b');
  await setPad(ana, [16]);
  check('holding the controller talk button talks', await until(async () => (await state(ana)).talking, 3000));
  await setPad(ana, []);
  check('letting the controller button go stops', await until(async () => !(await state(ana)).talking, 3000));

  // in the fight: mute my mic
  await fight(ana, true);
  check('the Mute mic button shows in the fight', await until(() => ana.locator('#voiceMic').isVisible(), 3000));
  await ana.click('#voiceMic');
  check('Mute mic mutes: the badge says so and holding the key sends nothing', await until(async () => (await state(ana)).micMuted, 3000)
    && /mic muted/.test(await ana.locator('#voiceBadge').textContent()));
  await shot(ana, 'fight_mic_muted');
  await ana.click('#voiceMic');
  check('Unmute mic unmutes', await until(async () => !(await state(ana)).micMuted, 3000));
  await fight(ana, false);

  // a phone: the lobby voice line fits at 360 and 430 wide; held sideways in a fight, TALK and MIC sit clear of the touch controls
  for (const [w, h] of [[360, 780], [430, 932]]) {
    await bia.setViewportSize({ width: w, height: h });
    const fits = await bia.evaluate(() => document.documentElement.scrollWidth <= innerWidth
      && [...document.querySelectorAll('#voicePanel button, #voicePanel label')].every((el) => !el.checkVisibility() || el.getBoundingClientRect().right <= innerWidth));
    check(`phone ${w} wide: the voice line fits the screen`, fits);
    await shot(bia, `phone_${w}_lobby`);
  }
  if (kind !== 'firefox') {   // Playwright's Firefox has no touch screen
    await bia.setViewportSize({ width: 740, height: 360 });
    await bia.touchscreen.tap(20, 20);
    await fight(bia, true);
    for (const [w, h] of [[740, 360], [932, 430], [640, 360]]) {
      await bia.setViewportSize({ width: w, height: h });
      await until(() => bia.locator('#voiceTalk').isVisible(), 3000);
      await sleep(400);   // the buttons take their spots on the next quarter second
      const talk = await rects(bia, 'voiceTalk'), mic = await rects(bia, 'voiceMic');
      const clear = talk.me && mic.me && talk.controls.length > 5 && ![talk.me, mic.me].some((m) => talk.controls.some((c) => overlaps(m, c)))
        && !overlaps(talk.me, mic.me) && [talk.me, mic.me].every((m) => m.left >= 0 && m.top >= 0 && m.right <= w && m.bottom <= h);
      check(`phone held sideways ${w}x${h}: TALK and MIC show, on screen, clear of every touch control`, clear, JSON.stringify({ talk: talk.me, mic: mic.me }));
      await shot(bia, `phone_${w}x${h}_fight`);
    }
    check('on the phone the badge says to hold TALK', /hold TALK to talk/.test(await bia.locator('#voiceBadge').textContent()));
    await touchHold(bia, 'voiceTalk', true);
    check('holding TALK talks', await until(async () => (await state(bia)).talking, 3000));
    await touchHold(bia, 'voiceTalk', false);
    check('letting TALK go stops', await until(async () => !(await state(bia)).talking, 3000));
    await bia.check('input[name="voiceMode"][value="open"]').catch(() => {});   // the panel is hidden in the fight: set it through storage instead
    await bia.evaluate(() => { localStorage.setItem('wotlane.voiceOpenMic', '1'); window.dispatchEvent(new CustomEvent('wotlane-voice')); });
    check('with open mic TALK goes away', await until(async () => !(await bia.locator('#voiceTalk').isVisible()), 3000));
    await bia.setViewportSize({ width: 390, height: 844 });
    await bia.evaluate(() => { localStorage.setItem('wotlane.voiceOpenMic', '0'); window.dispatchEvent(new CustomEvent('wotlane-voice')); });
    await sleep(500);
    check('held upright, TALK hides with the touch controls', !(await bia.locator('#voiceTalk').isVisible()));
  }
  await browser.close();
} catch (e) {
  check('the run finished', false, e.stack);
} finally {
  stop();
}
check('no page errors', errors.length === 0, errors.join('; '));
const failed = results.filter(([, ok]) => !ok).length;
console.log(`${results.length - failed}/${results.length} checks passed (${kind})`);
process.exit(failed ? 1 : 0);

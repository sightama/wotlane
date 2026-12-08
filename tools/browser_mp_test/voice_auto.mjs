// ABOUTME: Voice chat turning on by itself in real browsers, without the game: joining the global world asks for the microphone once, push
// ABOUTME: to talk; a refusal listens only and is not asked again; the Voice menu in the fight (desktop and phone); open mic starts muted.
// Usage: node tools/browser_mp_test/voice_auto.mjs [--browser chromium|firefox|webkit] [--keep-shots <dir>]
// Needs native/net/build/wotm_server (sh tools/test_net.sh notest) and coturn's turnserver on the PATH (brew install coturn).
// Every page is headless with a fake microphone that one browser allows and another refuses, and makes no sound (Chromium and Firefox start
// muted; WebKit pages send every sound into a silent gain). The fight is stood in for by showing the game's stage over the panel.
import { spawn } from 'node:child_process';
import { mkdirSync, mkdtempSync, openSync } from 'node:fs';
import { join } from 'node:path';
import os from 'node:os';
import { REPO, chromiumOptions, freePort, launchFirefox, loadPlaywright } from './lib/infra.mjs';
import { host, until, voiceState as state } from './lib/voice_pages.mjs';
import { startRelay } from './lib/voice_relay.mjs';

const arg = (name) => (process.argv.includes(name) ? process.argv[process.argv.indexOf(name) + 1] : null);
if (process.argv.includes('-h') || process.argv.includes('--help')) {
  console.log('usage: node tools/browser_mp_test/voice_auto.mjs [--browser chromium|firefox|webkit] [--keep-shots <dir>]');
  process.exit(0);
}
const shots = arg('--keep-shots'), kind = arg('--browser') || 'chromium';
if (!['chromium', 'firefox', 'webkit'].includes(kind)) { console.error(`unknown browser ${kind}`); process.exit(2); }
if (shots) mkdirSync(shots, { recursive: true });
const shot = async (page, name) => { if (shots) await page.screenshot({ path: join(shots, `voice_auto_${kind}_${name}.png`) }); };
const results = [];
const check = (name, ok, detail = '') => { results.push([name, ok]); console.log(`${ok ? 'ok     ' : 'FAILED '} ${name}${ok || !detail ? '' : ': ' + detail}`); };

const work = mkdtempSync(join(os.tmpdir(), 'voice-auto-'));
const [tcp, ws, web] = [await freePort(), await freePort(), await freePort()];
const relay = await startRelay(work);
const log = openSync(join(work, 'servers.log'), 'w');
const children = [
  spawn(join(REPO, 'native/net/build/wotm_server'), ['--port', String(tcp), '--ws-port', String(ws), '--world', '--world-wait', '120', ...relay.serverArgs],
    { stdio: ['ignore', log, log] }),
  spawn('python3', [join(REPO, 'tools/serve_web.py'), '--port', String(web), '--site', join(REPO, 'web'), '--data', work], { stdio: ['ignore', log, log] }),
];
const stop = () => { children.forEach((c) => c.kill()); relay.stop(); };
process.on('exit', stop);
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

// a browser whose fake microphone is allowed without a prompt, or refused (`allow` false). `strictAudio`: Chromium's audio waits for the
// user's first activation, as in Chrome (the checks otherwise let audio start without one); the other engines run audio from the start here
async function launch(pw, allow, strictAudio = false) {
  if (kind === 'firefox') {
    return launchFirefox(pw, { prefs: { 'media.navigator.streams.fake': true, 'media.peerconnection.ice.loopback': true,
      ...(allow ? { 'media.navigator.permission.disabled': true } : { 'media.navigator.permission.disabled': false, 'permissions.default.microphone': 2 }) } });
  }
  if (kind === 'webkit') return pw.webkit.launch({ headless: true });   // allowed per context (permissions), else refused
  const opts = chromiumOptions({ browser: 'chromium' });
  opts.args.push('--use-fake-device-for-media-stream', allow ? '--use-fake-ui-for-media-stream' : '--use-fake-ui-for-media-stream=deny');
  if (strictAudio) opts.args = [...opts.args.filter((a) => !a.startsWith('--autoplay-policy=')), '--autoplay-policy=document-user-activation-required'];
  return pw.chromium.launch(opts);
}

// A page of its own on the front panel as `name`; window.micAsks counts its microphone requests. `phone`: a touch screen held sideways
async function open(browser, name, { allow = true, phone = false } = {}) {
  const touch = phone && kind !== 'firefox' ? { hasTouch: true, isMobile: true } : {};
  const ctx = await browser.newContext({ viewport: phone ? { width: 740, height: 360 } : { width: 900, height: 900 }, ...touch,
    ...(kind !== 'firefox' && allow ? { permissions: ['microphone'] } : {}) });
  await ctx.addInitScript((silence) => {
    // the browser turns full screen down, as a phone may: the first tap on a button asks for it (web/touch.js), and a full screen window
    // cannot take the next screen size of the placement checks
    Element.prototype.requestFullscreen = () => Promise.reject(new TypeError('fullscreen refused'));
    window.micAsks = 0;
    const md = navigator.mediaDevices;
    const ask = md.getUserMedia.bind(md);
    md.getUserMedia = (c) => { ++window.micAsks; return ask(c); };
    if (silence) {   // WebKit: every sound goes to a gain of 0 on its way out
      const real = Object.getOwnPropertyDescriptor(BaseAudioContext.prototype, 'destination').get;
      const quiet = new WeakMap();
      Object.defineProperty(BaseAudioContext.prototype, 'destination', { get() {
        if (!quiet.has(this)) { const g = this.createGain(); g.gain.value = 0; g.connect(real.call(this)); quiet.set(this, g); }
        return quiet.get(this);
      } });
    }
  }, kind === 'webkit');
  const page = await ctx.newPage();
  page.on('pageerror', (e) => errors.push(`${name}: ${e.message}`));
  await page.goto(`http://127.0.0.1:${web}/?world=1&server=ws://127.0.0.1:${ws}`);
  await page.fill('#name', name);
  return page;
}

const joinWorld = async (page) => {
  await page.locator('#joinWorld:not([disabled])').waitFor({ timeout: 20000 });
  await page.click('#joinWorld');
  await page.locator('#inLobby:not([hidden])').waitFor({ timeout: 10000 });
};
const leave = async (page) => {
  await page.click('#leave');
  await page.locator('#choose:not([hidden])').waitFor({ timeout: 10000 });
};
const asks = (page) => page.evaluate(() => window.micAsks);
const toast = (page) => page.evaluate(() => document.getElementById('toast')?.textContent ?? '');
const declined = (page) => page.evaluate(() => localStorage.getItem('wotlane.voiceDeclined'));
const permission = (page) => page.evaluate(() => navigator.permissions.query({ name: 'microphone' }).then((p) => p.state).catch(() => 'prompt'));
// the game's stage over the panel, as in a fight (or back to the panel)
const fight = (page, on) => page.evaluate((show) => {
  document.getElementById('front').hidden = show;
  document.getElementById('stage').inert = !show;
}, on);
const overlaps = (a, b) => a.left < b.right && b.left < a.right && a.top < b.bottom && b.top < a.bottom;

const errors = [];
try {
  for (let i = 0; i < 50; i++) { try { if ((await fetch(`http://127.0.0.1:${web}/`)).ok) break; } catch { /* not up yet */ } await sleep(200); }
  const pw = await loadPlaywright();
  const allowing = await launch(pw, true), refusing = kind === 'webkit' ? allowing : await launch(pw, false);

  // allowed: joining the world turns voice on, one microphone request, push to talk, a toast that says the key
  const ana = await open(allowing, 'Ana');
  await joinWorld(ana);
  check('joining the world turns voice on by itself', await until(async () => (await state(ana))?.on && (await state(ana)).mic, 8000), JSON.stringify(await state(ana)));
  check('one microphone request', (await asks(ana)) === 1, String(await asks(ana)));
  check('push to talk, never open mic, at first', !(await state(ana)).openMic && !(await state(ana)).micLive);
  check('a toast says how to talk', await until(async () => (await toast(ana)) === 'Voice on: hold V to talk', 3000), await toast(ana));
  await shot(ana, 'world_join_toast');

  // in the fight: the Voice menu (on or off, push to talk or open mic, hide) and Mute mic
  await fight(ana, true);
  check('the Voice button shows in the fight', await until(() => ana.locator('#voiceMenu').isVisible(), 3000));
  await ana.click('#voiceMenu');
  check('it opens the voice menu', await ana.locator('#voiceSheet').isVisible() && (await ana.getAttribute('#voiceMenu', 'aria-expanded')) === 'true'
    && (await ana.locator('#voiceSheetToggle').textContent()) === 'Turn voice off');
  await ana.check('input[name="voiceModeHud"][value="open"]');
  check('Open mic from the menu', await until(async () => (await state(ana)).openMic, 3000));
  await shot(ana, 'fight_menu');
  await ana.check('input[name="voiceModeHud"][value="ptt"]');
  check('Push to talk from the menu', await until(async () => !(await state(ana)).openMic, 3000));
  // what the page shows around Mute mic, for a check that fails: the page's voice state, where the button is and what a press there hits
  const around = (page, id) => page.evaluate((which) => {
    const el = document.getElementById(which), r = el.getBoundingClientRect();
    const hit = document.elementFromPoint(r.left + r.width / 2, r.top + r.height / 2);
    return JSON.stringify({ state: window.wotmVoice.state(), rect: [r.left, r.top, r.width, r.height].map(Math.round), hit: hit?.id || hit?.tagName,
      hint: !document.getElementById('mouseHint').hidden, hud: getComputedStyle(document.getElementById('voiceHud')).bottom, t: Math.round(performance.now()) });
  }, id);
  const beforeMute = await around(ana, 'voiceMic');
  await ana.click('#voiceMic');
  check('Mute mic next to the menu', await until(async () => (await state(ana)).micMuted, 3000), `before ${beforeMute}, after ${await around(ana, 'voiceMic')}`);
  await ana.click('#voiceMic');
  check('a press outside the open menu (Mute mic) folds it', await ana.locator('#voiceSheet').isHidden());
  await ana.click('#voiceMenu');
  await ana.click('#voiceSheetToggle');
  check('Turn voice off from the menu, remembered', await until(async () => !(await state(ana)).on, 3000) && (await declined(ana)) === '1');
  await fight(ana, false);

  // turned off by the player: the next join does not ask; the menu still turns it on
  await leave(ana);
  await joinWorld(ana);
  await sleep(2500);
  check('after the player turned voice off, joining again asks nothing', !(await state(ana)).on && (await asks(ana)) === 1, `${await asks(ana)} asks`);
  await fight(ana, true);
  await ana.click('#voiceMenu');
  check('the menu offers Turn voice on', (await ana.locator('#voiceSheetToggle').textContent()) === 'Turn voice on');
  await ana.click('#voiceSheetToggle');
  check('Turn voice on works, and joining turns it on again later', await until(async () => (await state(ana)).on, 5000) && (await declined(ana)) === '0');
  // safe mode from the menu hides every voice control
  await ana.click('#voiceMenu').catch(() => {});
  if (!(await ana.locator('#voiceSheet').isVisible())) await ana.click('#voiceMenu');
  await ana.click('#voiceSheetHide');
  check('Hide voice chat from the menu: voice off, every voice control gone', await until(async () => !(await state(ana)).on, 3000)
    && await ana.locator('#voiceHud').isHidden() && await ana.locator('#voiceTalk').isHidden());
  await fight(ana, false);
  await leave(ana);
  await joinWorld(ana);
  await sleep(2000);
  check('safe mode: joining again asks nothing', !(await state(ana)).on && (await asks(ana)) === 2, `${await asks(ana)} asks`);
  await leave(ana);

  // refused: listening only, a toast that says so, not asked again (a browser whose permission already says 'denied' is not asked at all)
  const bia = await open(refusing, 'Bia', { allow: false });
  const before = await permission(bia);
  await joinWorld(bia);
  if (before === 'denied') {
    await sleep(2500);
    check(`the browser's microphone permission is denied: joining asks nothing (${kind})`, !(await state(bia)).on && (await asks(bia)) === 0);
    await bia.click('#voiceToggle');
    check('Voice chat on by hand listens only', await until(async () => (await state(bia))?.on && !(await state(bia)).mic, 5000), JSON.stringify(await state(bia)));
  } else {
    check('refused: voice is on, listening only', await until(async () => (await state(bia))?.on && !(await state(bia)).mic, 8000), JSON.stringify(await state(bia)));
    check('a toast says the mic is blocked and others are still heard', await until(async () => (await toast(bia)) === 'Mic blocked: you can still hear others', 3000), await toast(bia));
    await shot(bia, 'world_join_refused');
  }
  check('the refusal is remembered', (await declined(bia)) === '1');
  const biaAsks = await asks(bia);
  await leave(bia);
  await joinWorld(bia);
  await sleep(2500);
  check('after a refusal, joining again asks nothing', !(await state(bia)).on && (await asks(bia)) === biaAsks, `${await asks(bia)} asks`);
  await leave(bia);

  // open mic chosen earlier: on by itself it starts muted, so nothing is sent before the player acts
  const dan = await open(allowing, 'Dan');
  await dan.evaluate(() => localStorage.setItem('wotlane.voiceOpenMic', '1'));
  await joinWorld(dan);
  check('open mic turned on by itself starts muted, sending nothing', await until(async () => (await state(dan))?.on && (await state(dan)).mic, 8000)
    && (await state(dan)).micMuted && !(await state(dan)).micLive);
  check('its toast says how to unmute', /mic muted \(open mic\)/.test(await toast(dan)), await toast(dan));
  await leave(dan);

  // a private lobby with voice on does the same
  const eve = await open(allowing, 'Eve');
  await host(eve);
  check('hosting a lobby turns voice on by itself too', await until(async () => (await state(eve))?.on, 8000));

  // a phone: the toast names TALK; in the fight VOICE sits clear of the touch controls and of TALK and MIC
  if (kind !== 'firefox') {   // Playwright's Firefox has no touch screen
    const phoneBrowser = kind === 'chromium' ? await launch(pw, true, true) : allowing;
    const cara = await open(phoneBrowser, 'Cara', { phone: true });
    await joinWorld(cara);
    check('phone: the toast says hold TALK', await until(async () => (await toast(cara)) === 'Voice on: hold TALK to talk', 8000), await toast(cara));
    await cara.touchscreen.tap(20, 20);
    await fight(cara, true);
    // TALK, MIC and VOICE: off the stick side (the stick floats where the thumb lands), clear of its zone and its resting circle, of every
    // control, of the counter and of each other, on screen; touch sizes 1.0 to 1.4 (set on the overlay, as its Size slider does), either hand
    const misses = [], menuMisses = [];
    for (const [w, h] of [[568, 320], [640, 360], [740, 360], [844, 390], [932, 430]]) {
      await cara.setViewportSize({ width: w, height: h });
      for (const scale of [1, 1.2, 1.4]) {
        for (const mirror of [false, true]) {
          await cara.evaluate(([sc, m]) => { const o = window.wotTouch.overlay; Object.assign(o.settings, { scale: sc, mirror: m }); o.apply(); }, [scale, mirror]);
          // the buttons take their places on the page's next quarter second tick (a busy machine runs late): measured once they and the
          // touch controls stand still, the same in two reads 400 ms apart
          const layout = () => cara.evaluate(() => JSON.stringify([...document.querySelectorAll('#touchpad .tp-ctl, #voiceTalk, #voiceMic, #voiceMenu')]
            .map((e) => { const b = e.getBoundingClientRect(); return [e.id, Math.round(b.left), Math.round(b.top), Math.round(b.width)]; })));
          let last = '';
          await until(async () => { const now = await layout(); const still = now === last; last = now; await sleep(400); return still; }, 6000);
          const r = await cara.evaluate(() => {
            const box = (el) => { const b = el.getBoundingClientRect(); return { left: b.left, top: b.top, right: b.right, bottom: b.bottom }; };
            const o = window.wotTouch.overlay, vh = innerHeight, u = o.u, mirror = o.settings.mirror;
            const cx = mirror ? innerWidth - 2.6 * u : 2.6 * u, cy = vh - 2.6 * u, rad = 1.5 * u;   // touch.js restStick, STICK_RADIUS
            const kd = document.getElementById('kd');
            const clipped = ['voiceTalk', 'voiceMic', 'voiceMenu'].filter((id) => { const e = document.getElementById(id); return e.checkVisibility() && e.scrollWidth > e.clientWidth + 1; });
            return { clipped, mirror, mine: ['voiceTalk', 'voiceMic', 'voiceMenu'].map((id) => document.getElementById(id).checkVisibility() ? box(document.getElementById(id)) : null),
              zone: box(o.zoneLeft), circle: { left: cx - rad, top: cy - rad, right: cx + rad, bottom: cy + rad },
              others: [...document.querySelectorAll('#touchpad .tp-ctl')].filter((c) => c.checkVisibility()).map(box).concat(kd.hidden ? [] : [box(kd)]) };
          });
          const where = `${w}x${h} size ${scale}${mirror ? ' left handed' : ''}`;
          for (const id of r.clipped) misses.push(`${where}: ${id}'s label is cut off`);
          r.mine.forEach((m, i) => {
            const name = ['TALK', 'MIC', 'VOICE'][i];
            if (!m) return misses.push(`${where}: ${name} not shown`);
            const offStick = r.mirror ? m.right <= r.zone.left : m.left >= r.zone.right;
            if (m.right > w / 3 && m.left < w * 2 / 3) misses.push(`${where}: ${name} over the middle third ${JSON.stringify(m)}`);
            const over = [r.zone, r.circle, ...r.others, ...r.mine.filter((x, j) => x && j !== i)].filter((c) => overlaps(m, c));
            if (!offStick || over.length || m.left < 0 || m.top < 0 || m.right > w || m.bottom > h) misses.push(`${where}: ${name} ${JSON.stringify(m)}`);
          });
          if (scale === 1 && !mirror) await shot(cara, `phone_${w}x${h}_fight`);
          if (scale === 1.4 && mirror && w === 568) await shot(cara, 'phone_568x320_size1.4_lefthanded_fight');
          // the open menu: VOICE stays the button under its centre (a second tap folds the menu), off the stick's zone, in the face third
          await cara.locator('#voiceMenu').tap();
          await until(() => cara.locator('#voiceSheet').isVisible(), 3000);
          await sleep(300);
          const s = await cara.evaluate(() => {
            const box = (el) => { const b = el.getBoundingClientRect(); return { left: b.left, top: b.top, right: b.right, bottom: b.bottom }; };
            const v = box(document.getElementById('voiceMenu'));
            const hit = document.elementFromPoint((v.left + v.right) / 2, (v.top + v.bottom) / 2);
            return { hit: hit?.id || hit?.tagName, sheet: box(document.getElementById('voiceSheet')), zone: box(window.wotTouch.overlay.zoneLeft) };
          });
          const inThird = mirror ? s.sheet.right <= w / 3 + 1 : s.sheet.left >= w * 2 / 3 - 1;
          if (s.hit !== 'voiceMenu' || overlaps(s.sheet, s.zone) || !inThird || s.sheet.top < 0 || s.sheet.bottom > h) {
            menuMisses.push(`${where}: under VOICE ${s.hit}, menu ${JSON.stringify(s.sheet)}`);
          }
          if (scale === 1.4 && w === 568 && !mirror) await shot(cara, 'phone_568x320_size1.4_menu');
          await cara.locator('#voiceMenu').tap({ timeout: 3000 }).catch(() => {});
          if (!(await until(() => cara.locator('#voiceSheet').isHidden(), 3000))) {
            menuMisses.push(`${where}: a second tap on VOICE left the menu open`);
            await cara.evaluate(() => document.getElementById('voiceMenu').click());   // folded by hand, for the next size
          }
        }
      }
    }
    check('phone 568x320 to 932x430, sizes 1.0 to 1.4, either hand: the open voice menu leaves VOICE uncovered (a second tap folds it), off the stick\'s zone, in the face buttons\' third',
      menuMisses.length === 0, menuMisses.slice(0, 6).join('; '));
    check('phone 568x320 to 932x430, sizes 1.0 to 1.4, either hand: TALK, MIC and VOICE off the stick side and the middle third, labels whole, clear of its zone and resting circle, the controls, the counter and each other',
      misses.length === 0, misses.slice(0, 6).join('; '));
    await cara.evaluate(() => { const o = window.wotTouch.overlay; Object.assign(o.settings, { scale: 1, mirror: false }); o.apply(); });
    await cara.setViewportSize({ width: 740, height: 360 });
    await cara.locator('#voiceMenu').tap();
    check('phone: VOICE opens the menu', await until(() => cara.locator('#voiceSheet').isVisible(), 3000));
    await shot(cara, 'phone_menu');
    for (const mirror of [false, true]) {
      await cara.evaluate((m) => { const o = window.wotTouch.overlay; Object.assign(o.settings, { mirror: m }); o.apply(); }, mirror);
      await sleep(400);
      const m = await cara.evaluate(() => {
        const box = (el) => { const b = el.getBoundingClientRect(); return { left: b.left, top: b.top, right: b.right, bottom: b.bottom }; };
        // every control of the open menu is on top where it is pressed (no touch button or voice button drawn over it)
        const covered = [...document.querySelectorAll('#voiceSheet button, #voiceSheet input')].filter((el) => {
          const r = el.getBoundingClientRect(), hit = document.elementFromPoint(r.left + r.width / 2, r.top + r.height / 2);
          return !(hit === el || el.contains(hit) || hit?.closest('label')?.contains(el));
        }).map((el) => el.id || el.value);
        return { sheet: box(document.getElementById('voiceSheet')), zone: box(window.wotTouch.overlay.zoneLeft), vw: innerWidth, vh: innerHeight, covered };
      });
      check(`phone${mirror ? ', left handed' : ''}: nothing is drawn over the open voice menu`, m.covered.length === 0, m.covered.join(', '));
      const faceThird = mirror ? m.sheet.right <= m.vw / 3 + 1 : m.sheet.left >= m.vw * 2 / 3 - 1;
      check(`phone${mirror ? ', left handed' : ''}: the voice menu opens on the face buttons' side, never over the stick's zone`,
        !overlaps(m.sheet, m.zone) && faceThird && m.sheet.top >= 0 && m.sheet.bottom <= m.vh, JSON.stringify(m));
      if (!mirror) await shot(cara, 'phone_menu_face_side');
    }
    await cara.evaluate(() => { const o = window.wotTouch.overlay; Object.assign(o.settings, { mirror: false }); o.apply(); });
    await until(() => cara.locator('#voiceSheet').isVisible(), 1000);
    await cara.locator('#voiceSheetClose').tap({ timeout: 3000 }).catch(() => {});
    check('phone: Close folds the voice menu', await until(() => cara.locator('#voiceSheet').isHidden(), 3000));
    await cara.locator('#voiceMenu').tap();
    await until(() => cara.locator('#voiceSheet').isVisible(), 3000);
    await cara.touchscreen.tap(Math.round(cara.viewportSize().width / 2), Math.round(cara.viewportSize().height / 2));
    check('phone: a tap outside folds the voice menu', await until(() => cara.locator('#voiceSheet').isHidden(), 3000));
    // the world's move to its next city reloads the page, which joins again and turns voice on with no tap behind it: its audio may wait
    // (the autoplay policy) until the player's first tap, and a tap on a phone is a touch (its pointerdown is no user activation)
    await fight(cara, false);
    await cara.evaluate(() => window.wotmWorldRotated('4'));
    await cara.waitForEvent('load', { timeout: 15000 });
    check('after the reload at the next city, voice turns on again by itself', await until(async () => (await state(cara))?.on && (await state(cara)).mic, 15000),
      JSON.stringify(await state(cara)));
    const waiting = (await state(cara)).audio;
    await cara.touchscreen.tap(8, 8);
    // This only shows voice coming back after the reload with its audio running. Headless engines start audio without a press, and
    // page.evaluate counts as one, so it cannot show the audio waiting for a phone's tap: the unit test on WAKE_EVENTS guards that
    check(`after the reload at the next city, voice audio runs (it was ${waiting}; the wait for a tap is guarded by the WAKE_EVENTS unit test, not here)`, await until(async () => (await state(cara)).audio === 'running', 3000), JSON.stringify(await state(cara)));
    if (phoneBrowser !== allowing) await phoneBrowser.close();
  }
  await allowing.close();
  if (refusing !== allowing) await refusing.close();
} catch (e) {
  check('the run finished', false, e.stack);
} finally {
  stop();
}
check('no page errors', errors.length === 0, errors.join('; '));
const failed = results.filter(([, ok]) => !ok).length;
console.log(`${results.length - failed}/${results.length} checks passed (${kind})`);
process.exit(failed ? 1 : 0);

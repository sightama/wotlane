// ABOUTME: Cross-platform check of the page: each engine (Chromium, Firefox, WebKit) as the devices players use (a computer, a Pixel 9
// ABOUTME: Pro XL, an iPhone 15), headless and muted: front panel, first load, Single player, sound unlock, touch controls, a fight's frame rate.
import { mkdirSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { spawn } from 'node:child_process';
import { createRequire } from 'node:module';
import { REPO, freePort, loadPlaywright, muted } from './lib/infra.mjs';

const { TOUCH_MIN } = createRequire(import.meta.url)(join(REPO, 'web/touch.js'));   // the smallest touch target the page draws

const COMBOS = ['chromium-desktop', 'firefox-desktop', 'webkit-desktop', 'chromium-pixel', 'firefox-pixel', 'webkit-iphone'];
const USAGE = `usage: node tools/browser_mp_test/xplat_matrix.mjs [--site DIR --data DIR | --url URL] [--only a,b] [--no-game] [--world | --world-play] [--angle NAME] [--secs N] [--out DIR]
  --site, --data  a built page and the folder with game.iso and SCUS_971.97 (served by tools/serve_web.py)
  --url           a live site instead (keep it to one or two short runs: no load tests against the live site)
  --only          combos to run (default all): ${COMBOS.join(', ')}
  --no-game       only the front panel (no Single player, no fight)
  --world         also press Watch the world's fight and wait for the picture (live site only: a watcher, no seat; leaves after it starts)
  --world-play    press Join global world instead: joins the LIVE world as a real player named xplatNNN, seen by everyone in it
  --angle NAME    Chromium's ANGLE backend (--use-angle=NAME, e.g. metal on a Mac, d3d11 on Windows); default: the browser's own
  --secs          how long the fight's frame rate is measured (default 20)
  --out           where results.md, results.json and screenshots go (default a new folder under the OS temp dir)
Each combo runs in its own new persistent profile (WebKit refuses OPFS in throwaway contexts). Sound is muted: Chromium --mute-audio,
Firefox media.volume_scale 0.0, and the page's master volume at 0 everywhere (WebKit has no mute switch). Run it under heavy-run.`;

function args() {
  const o = { site: '', data: '', url: '', only: COMBOS, game: true, world: '', angle: '', secs: 20, out: '' };
  const a = process.argv.slice(2);
  for (let i = 0; i < a.length; i++) {
    const k = a[i], v = () => { if (i + 1 >= a.length) { console.error(USAGE); process.exit(2); } return a[++i]; };
    if (k === '-h' || k === '--help') { console.log(USAGE); process.exit(0); }
    else if (k === '--site') o.site = resolve(v());
    else if (k === '--data') o.data = resolve(v());
    else if (k === '--url') o.url = v();
    else if (k === '--only') o.only = v().split(',');
    else if (k === '--no-game') o.game = false;
    else if (k === '--world') o.world = 'watch';
    else if (k === '--world-play') o.world = 'play';
    else if (k === '--angle') o.angle = v();
    else if (k === '--secs') o.secs = Number(v());
    else if (k === '--out') o.out = v();
    else { console.error(USAGE); process.exit(2); }
  }
  if (!o.url && !(o.site && o.data)) { console.error(USAGE); process.exit(2); }
  if (o.only.some((c) => !COMBOS.includes(c)) || !(o.secs >= 5)) { console.error(USAGE); process.exit(2); }
  o.out = resolve(o.out || mkdtempSync(join(tmpdir(), 'xplat_')));
  mkdirSync(o.out, { recursive: true });
  return o;
}

const FIREFOX_ANDROID_UA = 'Mozilla/5.0 (Android 15; Mobile; rv:146.0) Gecko/146.0 Firefox/146.0';

// the launch and context options of a combo; Firefox takes no isMobile, so its phone is a touch screen of the Pixel's size with
// Firefox for Android's user agent
function comboOptions(pw, combo, angle) {
  const [engine, device] = combo.split('-');
  // Chromium's new headless mode (channel 'chromium') draws with the graphics card; the default headless shell draws in software
  const launch = muted(engine, engine === 'chromium'
    ? { headless: true, channel: 'chromium', args: ['--ignore-gpu-blocklist', ...(angle ? [`--use-angle=${angle}`] : [])] }
    : { headless: true });
  let ctx = { viewport: { width: 1280, height: 720 } };
  if (device === 'pixel') {
    const d = pw.devices['Pixel 9 Pro XL landscape'];
    ctx = engine === 'firefox'
      ? { viewport: d.viewport, deviceScaleFactor: d.deviceScaleFactor, hasTouch: true, userAgent: FIREFOX_ANDROID_UA }
      : { ...d };
    delete ctx.defaultBrowserType;
  }
  if (device === 'iphone') { ctx = { ...pw.devices['iPhone 15 landscape'] }; delete ctx.defaultBrowserType; }
  return { engine, device, launch, ctx, touch: device !== 'desktop' };
}

// before the page's scripts: the master volume at 0 (web/volume.js, 'wotlane.' prefix), every AudioContext kept in window.xpAudio so
// its state can be read after the first tap, and an animation frame counter (window.xpRaf)
function pageInit() {
  try { localStorage.setItem('wotlane.volume', '0'); } catch { /* no storage */ }
  const Native = window.AudioContext ?? window.webkitAudioContext;
  if (Native) {
    window.xpAudio = [];
    class Kept extends Native { constructor(...a) { super(...a); window.xpAudio.push(this); } }
    window.AudioContext = Kept;
    if (window.webkitAudioContext) window.webkitAudioContext = Kept;
  }
  window.xpRaf = 0;
  const tick = () => { window.xpRaf++; requestAnimationFrame(tick); };
  requestAnimationFrame(tick);
}

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

// the front panel's state: what a player sees before pressing anything
async function frontFacts(page) {
  return page.evaluate(() => {
    const $ = (id) => document.getElementById(id);
    const shown = (el) => !!el && !el.hidden && el.offsetParent !== null;
    return {
      problem: typeof window.wotmSupportProblem === 'function' ? window.wotmSupportProblem() : 'no support.js',
      frontMsg: $('frontMsg')?.textContent ?? '',
      single: $('single') ? !$('single').disabled : false,
      joinWorld: shown($('joinWorld')),
      deviceNote: shown($('deviceNote')) ? $('deviceNote').textContent : '',
      firefoxTip: shown($('firefoxTip')),
      overflowX: document.documentElement.scrollWidth - window.innerWidth,
      gamepadApi: typeof navigator.getGamepads === 'function',
      isolated: window.crossOriginIsolated === true,
      jspi: typeof WebAssembly.Suspending === 'function',
      opfs: typeof navigator.storage?.getDirectory === 'function',
      webgl2: !!document.createElement('canvas').getContext('webgl2'),
      ua: navigator.userAgent,
    };
  });
}

// the Settings card's tabs and the Saves tab's Account section (the sign-in): shown, and whether Sign in is there
async function settingsTabs(page) {
  const open = page.locator('#openSettings');
  if (!(await open.isVisible().catch(() => false))) return null;
  await open.click();
  await sleep(500);
  const tabs = await page.evaluate(() => [...document.querySelectorAll('#settingsTabs [role=tab]')].map((t) => t.textContent.trim()));
  await page.locator('#settingsTabs [role=tab]', { hasText: 'Saves' }).click().catch(() => {});
  await sleep(1500);
  const account = await page.evaluate(() => {
    const a = document.getElementById('account');
    return { shown: !!a && !a.hidden && a.offsetParent !== null, signIn: document.getElementById('signIn')?.offsetParent != null,
      text: (document.getElementById('accountText')?.textContent ?? '').slice(0, 120) };
  });
  await page.locator('#closeSettings').click().catch(() => {});
  return { tabs, account };
}

// the game's counters: frames presented (wotmFrames), the game frame (the last "[native] frame N" log line, one every 300 game frames,
// so a 20 s window reads to about 15 game fps), animation frames
const counters = (page) => page.evaluate(() => ({
  t: performance.now(),
  presented: window.wotmFrames?.frames ?? 0,
  game: Number(/\[native\] frame (\d+) /.exec((window.wotmLog ?? []).filter((l) => /\[native\] frame \d+ /.test(l)).at(-1) ?? '')?.[1] ?? 0),
  raf: window.xpRaf,
}));

async function waitFor(page, fn, ms) {
  const t0 = Date.now();
  while (Date.now() - t0 < ms) {
    if (await page.evaluate(fn).catch(() => false)) return Date.now() - t0;
    const status = await page.evaluate(() => document.getElementById('status')?.textContent || '').catch(() => '');
    if (status.startsWith('Stopped:')) return -1;
    await sleep(250);
  }
  return -1;
}

// the touch overlay: shown, how many buttons, any outside the screen or covering another, any under the smallest touch target, and
// whether a touch on Cross presses the pad. The face buttons and the chords are round, so two of them (or one and a rectangle) cover
// each other only where their circles do (web/touch.test.mjs touching)
async function touchFacts(page) {
  const facts = await page.evaluate((min) => {
    const ROUND = ['cross', 'square', 'triangle', 'circle', 'chord'];
    const pad = document.getElementById('touchpad');
    const btns = [...document.querySelectorAll('#touchpad .tp-ctl')].filter((b) => b.offsetParent !== null);
    const boxes = btns.map((b) => ({ id: b.dataset.id, r: b.getBoundingClientRect(), round: ROUND.some((c) => b.classList.contains(c)) }));
    const centre = (r) => [(r.left + r.right) / 2, (r.top + r.bottom) / 2];
    const touching = (a, b) => {
      if (a.round && b.round) {
        const [ax, ay] = centre(a.r), [bx, by] = centre(b.r);
        return Math.hypot(ax - bx, ay - by) < a.r.width / 2 + b.r.width / 2 - 1;
      }
      if (!a.round && !b.round) return a.r.left < b.r.right - 1 && b.r.left < a.r.right - 1 && a.r.top < b.r.bottom - 1 && b.r.top < a.r.bottom - 1;
      const [c, r] = a.round ? [a.r, b.r] : [b.r, a.r];
      const [cx, cy] = centre(c);
      const nx = Math.min(r.right, Math.max(r.left, cx)), ny = Math.min(r.bottom, Math.max(r.top, cy));
      return Math.hypot(cx - nx, cy - ny) < c.width / 2 - 1;
    };
    const out = boxes.filter(({ r }) => r.left < 0 || r.top < 0 || r.right > innerWidth + 0.5 || r.bottom > innerHeight + 0.5).map((b) => b.id);
    const overlaps = [];
    for (let i = 0; i < boxes.length; i++) for (let j = i + 1; j < boxes.length; j++) {
      if (touching(boxes[i], boxes[j])) overlaps.push(`${boxes[i].id}/${boxes[j].id}`);
    }
    const small = boxes.filter(({ r }) => Math.min(r.width, r.height) < min - 0.5).map((b) => b.id);
    return { on: pad?.classList.contains('on') ?? false, buttons: btns.length, out, overlaps, small };
  }, TOUCH_MIN);
  const cross = page.locator('#touchpad .tp-ctl[data-id=cross]');
  const box = (await cross.count()) ? await cross.boundingBox() : null;
  facts.crossPresses = false;
  if (box) {
    const p = { x: box.x + box.width / 2, y: box.y + box.height / 2 };
    const fire = (type) => page.evaluate(({ x, y, type }) => document.elementFromPoint(x, y)?.dispatchEvent(
      new PointerEvent(type, { bubbles: true, pointerId: 7, pointerType: 'touch', clientX: x, clientY: y, isPrimary: true })), { ...p, type });
    await fire('pointerdown');
    await sleep(100);
    facts.crossPresses = await page.evaluate(() => [...navigator.getGamepads()].some((g) => g?.buttons?.[0]?.pressed));
    await fire('pointerup');
  }
  return facts;
}

async function runCombo(pw, o, base, combo) {
  const { engine, launch, ctx, touch } = comboOptions(pw, combo, o.angle);
  const r = { combo, errors: [] };
  const profile = mkdtempSync(join(tmpdir(), 'xplat_profile_'));
  const shot = (page, name) => page.screenshot({ path: join(o.out, `${combo}-${name}.png`) }).catch(() => {});
  let context;
  try {
    context = await pw[engine].launchPersistentContext(profile, { ...launch, ...ctx });
    await context.addInitScript(pageInit);
    const page = context.pages()[0] ?? await context.newPage();
    page.on('pageerror', (e) => r.errors.push(e.message.slice(0, 200)));
    page.on('console', (m) => { if (m.type() === 'error') r.errors.push(`console: ${m.text().slice(0, 200)}`); });

    // front panel, cold profile
    let t0 = Date.now();
    await page.goto(base, { waitUntil: 'domcontentloaded', timeout: 60000 });
    r.domMs = Date.now() - t0;
    const ready = await waitFor(page, () => document.getElementById('single')?.disabled === false || !!window.wotmSupportProblem?.(), 60000);
    r.frontReadyMs = ready < 0 ? -1 : Date.now() - t0;
    // the lobby list and the world button arrive from the server
    const world = await waitFor(page, () => document.getElementById('joinWorld')?.hidden === false, o.url ? 15000 : 2500);
    r.worldButtonMs = world < 0 ? -1 : Date.now() - t0;
    r.front = await frontFacts(page);
    await shot(page, 'front');
    r.settings = await settingsTabs(page).catch((e) => ({ error: e.message }));

    const worldButton = o.world === 'play' ? '#joinWorld' : '#watchWorld';
    if (o.world && await page.locator(worldButton).isVisible()) {
      const w0 = Date.now();
      await page.locator('#name').fill(`xplat${Math.floor(Math.random() * 1000)}`);
      await page.locator(worldButton).click();
      const started = await waitFor(page, () => (window.wotmFrames?.frames ?? 0) > 0, 180000);
      r.worldMs = started < 0 ? -1 : Date.now() - w0;
      r.worldStatus = await page.evaluate(() => document.getElementById('status')?.textContent ?? '');
      await sleep(8000);
      await shot(page, 'world');
      return r;
    }
    if (!o.game || !r.front.single) return r;

    // Single player: a real click or tap (the gesture that unlocks sound), then the game boots behind the startup movies
    t0 = Date.now();
    if (touch) await page.locator('#single').tap(); else await page.locator('#single').click();
    const first = await waitFor(page, () => (window.wotmFrames?.frames ?? 0) > 0, 240000);
    r.singleFirstFrameMs = first < 0 ? -1 : Date.now() - t0;
    await sleep(3000);
    r.audioAfterClick = await page.evaluate(() => (window.xpAudio ?? []).map((c) => c.state));
    // one more tap on the picture, as a player who hears nothing would do
    const canvas = page.locator('#screen');
    if (touch) await canvas.tap({ position: { x: 300, y: 200 } }).catch(() => {}); else await canvas.click({ position: { x: 300, y: 200 } }).catch(() => {});
    await sleep(1500);
    r.audioAfterTap = await page.evaluate(() => (window.xpAudio ?? []).map((c) => c.state));
    if (touch) {
      // the touch controls hide while a startup movie plays (web/index.html): skip the movies with a tap first, as a player would
      const movieUp = () => page.evaluate(() => !document.getElementById('movie')?.hidden);
      for (let i = 0; i < 6 && await movieUp(); i++) {
        const { width, height } = page.viewportSize();
        await page.touchscreen.tap(width / 2, height / 2);
        await sleep(1000);
      }
      r.touch = { ...await touchFacts(page), movieUp: await movieUp() };
    }
    await sleep(10000);
    await shot(page, 'single');

    // a fight against the AI on the warm profile: load time and frame rate
    t0 = Date.now();
    await page.goto(new URL('?WOTM_MATCH=3,1,1&WOTM_AIVSAI=1&PS2X_STATS=1', base).href, { waitUntil: 'domcontentloaded', timeout: 60000 });
    const fight = await waitFor(page, () => (window.wotmFrames?.frames ?? 0) > 0, 240000);
    r.fightFirstFrameMs = fight < 0 ? -1 : Date.now() - t0;
    if (fight >= 0) {
      await sleep(5000);   // past the fight's load
      const a = await counters(page);
      await sleep(o.secs * 1000);
      const b = await counters(page);
      const s = (b.t - a.t) / 1000;
      r.fps = +((b.presented - a.presented) / s).toFixed(1);
      r.gfps = +((b.game - a.game) / s).toFixed(1);
      r.rafHz = +((b.raf - a.raf) / s).toFixed(1);
      await shot(page, 'fight');
    }
    r.status = await page.evaluate(() => document.getElementById('status')?.textContent ?? '');
    r.gpu = await page.evaluate(() => window.wotmGpu ?? '').catch(() => '');
    r.softwareGl = await page.evaluate(() => window.wotmSoftwareGl).catch(() => undefined);
  } catch (e) {
    r.crash = e.message.split('\n')[0];
  } finally {
    await context?.close().catch(() => {});
    rmSync(profile, { recursive: true, force: true });
  }
  return r;
}

const secs = (ms) => (ms === undefined ? '' : ms < 0 ? 'never' : `${(ms / 1000).toFixed(1)} s`);

function table(rows) {
  const lines = ['| combo | front ready | support | Single: 1st frame | sound after click / tap | touch | fight: 1st frame | fps / game fps / rAF | errors |',
    '|---|---|---|---|---|---|---|---|---|'];
  for (const r of rows) {
    const t = r.touch ? `${r.touch.on ? 'on' : 'OFF'} ${r.touch.buttons} btn${r.touch.out.length ? ` out:${r.touch.out}` : ''}${r.touch.overlaps.length ? ` overlap:${r.touch.overlaps.join(',')}` : ''}${r.touch.small.length ? ` small:${r.touch.small}` : ''} cross:${r.touch.crossPresses ? 'ok' : 'NO'}` : '';
    lines.push(`| ${r.combo} | ${secs(r.frontReadyMs)} | ${r.front?.problem ?? 'ok'} | ${secs(r.singleFirstFrameMs)} | ${(r.audioAfterClick ?? []).join(',')} / ${(r.audioAfterTap ?? []).join(',')} | ${t} | ${secs(r.fightFirstFrameMs)} | ${r.fps ?? ''} / ${r.gfps ?? ''} / ${r.rafHz ?? ''} | ${r.crash ? `CRASH ${r.crash}` : r.errors.length} |`);
  }
  return lines.join('\n');
}

async function main() {
  const o = args();
  let web, base = o.url;
  if (!o.url) {
    const port = await freePort();
    web = spawn('python3', [join(REPO, 'tools/serve_web.py'), '--port', String(port), '--site', o.site, '--data', o.data], { stdio: 'ignore' });
    base = `http://127.0.0.1:${port}/`;
    for (let t = 0; t < 60; t++) { try { await fetch(base); break; } catch { await sleep(500); } }
  }
  const pw = await loadPlaywright();
  const rows = [];
  try {
    for (const combo of o.only) {
      console.log(`${combo} ...`);
      const r = await runCombo(pw, o, base, combo);
      rows.push(r);
      writeFileSync(join(o.out, 'results.json'), JSON.stringify(rows, null, 1));
    }
  } finally {
    web?.kill();
  }
  const md = `${base}\n\n${table(rows)}\n`;
  writeFileSync(join(o.out, 'results.md'), md);
  console.log(md);
  console.log(`details: ${join(o.out, 'results.json')}`);
}

main();

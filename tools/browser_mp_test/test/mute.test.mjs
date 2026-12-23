// ABOUTME: Tests that every browser the checks start is muted (Lane's rule: no test makes a sound): the Chromium-family launch
// ABOUTME: options and Firefox's preferences from lib/infra.mjs. Run: node --test tools/browser_mp_test/test/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { chromiumOptions, firefoxOptions, launchBrowsers, muted, MUTE_ARGS, MUTE_PREFS, drawsAsAsked, softwareRenderer, webglRenderer } from '../lib/infra.mjs';

// the installed Chrome and Brave, and a visible window, start only with WOTM_LANE_AWAY=1 (launch_guard.test.mjs); these tests only build options
const allowInstalled = (fn) => {
  const before = process.env.WOTM_LANE_AWAY;
  process.env.WOTM_LANE_AWAY = '1';
  try { return fn(); } finally {
    if (before === undefined) delete process.env.WOTM_LANE_AWAY;
    else process.env.WOTM_LANE_AWAY = before;
  }
};

test('every Chromium-family browser starts muted', () => allowInstalled(() => {
  for (const browser of ['chromium', 'chrome', 'brave'])
    for (const unlockFrames of [false, true])
      assert.ok(chromiumOptions({ browser, unlockFrames }).args.includes('--mute-audio'), `${browser} unlockFrames=${unlockFrames}`);
  assert.deepEqual(MUTE_ARGS, ['--mute-audio']);
}));

test('Firefox starts with its volume scaled to 0, also when other preferences are asked for', () => allowInstalled(() => {
  assert.equal(firefoxOptions({}).firefoxUserPrefs['media.volume_scale'], '0.0');
  const opts = firefoxOptions({ headed: true, prefs: { 'a.b': 1 } });
  assert.equal(opts.firefoxUserPrefs['media.volume_scale'], '0.0');
  assert.equal(opts.firefoxUserPrefs['a.b'], 1);
  assert.equal(opts.headless, false);
  assert.deepEqual(MUTE_PREFS, { 'media.volume_scale': '0.0' });
}));

test('muted() adds the switch to any launch options and keeps the rest', () => allowInstalled(() => {
  assert.deepEqual(muted('chromium', { channel: 'chrome', args: ['--a'] }), { channel: 'chrome', args: ['--a', '--mute-audio'] });
  assert.deepEqual(muted('chromium'), { args: ['--mute-audio'] });
  assert.deepEqual(muted('firefox', { headless: true, firefoxUserPrefs: { 'a.b': 1 } }),
    { headless: true, firefoxUserPrefs: { 'a.b': 1, 'media.volume_scale': '0.0' } });
  assert.deepEqual(muted('webkit', { headless: true }), { headless: true });
}));

test('Chrome and Brave keep their own launch options next to the mute', () => allowInstalled(() => {
  const chrome = chromiumOptions({ browser: 'chrome' });
  assert.equal(chrome.channel, 'chrome');
  assert.deepEqual(chrome.args, ['--autoplay-policy=no-user-gesture-required', '--mute-audio']);
  const brave = chromiumOptions({ browser: 'brave', unlockFrames: true });
  assert.ok(brave.executablePath);
  assert.ok(brave.args.includes('--disable-renderer-backgrounding') && brave.args.includes('--mute-audio'));
  assert.ok(!brave.args.includes('--disable-gpu-vsync'));   // only headless Chromium draws unthrottled
}));

test('launchBrowsers starts Playwright Firefox, muted, for browser firefox (the real GPU without the installed Chrome)', async () => {
  const calls = [];
  const launcher = (kind) => ({ launch: async (opts) => { calls.push({ kind, opts }); return { kind }; } });
  const pw = { chromium: launcher('chromium'), firefox: launcher('firefox') };
  const list = await launchBrowsers(pw, { n: 3, browser: 'firefox', unlockFrames: true });
  assert.deepEqual(list, [{ kind: 'firefox' }]);
  assert.equal(calls.length, 1);
  assert.equal(calls[0].kind, 'firefox');
  assert.equal(calls[0].opts.headless, true);
  assert.equal(calls[0].opts.firefoxUserPrefs['media.volume_scale'], '0.0');
  calls.length = 0;
  await launchBrowsers(pw, { n: 2, isolation: 'browser' });
  assert.deepEqual(calls.map((c) => c.kind), ['chromium', 'chromium']);
});

test('launchBrowsers refuses a browser name it does not know instead of falling back to SwiftShader Chromium', async () => {
  const pw = { chromium: { launch: async () => ({}) }, firefox: { launch: async () => ({}) } };
  await assert.rejects(launchBrowsers(pw, { n: 1, browser: 'firfox' }), /unknown browser firfox/);
});

test("chromium-gpu is Playwright's Chromium in its new headless mode on the graphics card, muted, never refused", async () => {
  const before = process.env.WOTM_LANE_AWAY;
  delete process.env.WOTM_LANE_AWAY;
  try {
    const opts = chromiumOptions({ browser: 'chromium-gpu', unlockFrames: true });
    assert.equal(opts.channel, 'chromium');
    assert.equal(opts.headless, true);
    assert.ok(!opts.executablePath);
    assert.ok(opts.args.includes('--mute-audio') && opts.args.includes('--ignore-gpu-blocklist'));
    assert.ok(!opts.args.some((a) => /swiftshader/.test(a)), opts.args.join(' '));
    if (process.platform === 'darwin') assert.ok(opts.args.includes('--use-angle=metal'));
    const calls = [];
    const pw = { chromium: { launch: async (o) => { calls.push(o); return {}; } }, firefox: { launch: async () => ({}) } };
    await launchBrowsers(pw, { n: 1, browser: 'chromium-gpu' });
    assert.equal(calls[0].channel, 'chromium');
  } finally {
    if (before !== undefined) process.env.WOTM_LANE_AWAY = before;
  }
});

test('a WebGL renderer string tells software drawing from a graphics card', () => {
  for (const r of ['ANGLE (Google, Vulkan 1.3.0 (SwiftShader Device (Subzero) (0x0000C0DE)), SwiftShader driver)', 'llvmpipe (LLVM 15.0.7, 256 bits)',
    'Google SwiftShader', 'Software Rasterizer', 'softpipe', 'Microsoft Basic Render Driver', '', null, undefined])
    assert.equal(softwareRenderer(r), true, String(r));
  for (const r of ['ANGLE (Apple, ANGLE Metal Renderer: Apple M3 Max, Unspecified Version)', 'Apple M1', 'Mesa Intel(R) UHD Graphics 620'])
    assert.equal(softwareRenderer(r), false, r);
});

// a page whose evaluate() runs the function against a document whose WebGL2 context is `gl` (null: no WebGL2)
const pageWithGl = (gl) => ({
  evaluate: async (fn) => {
    const before = globalThis.document;
    globalThis.document = { createElement: () => ({ getContext: () => gl }) };
    try { return fn(); } finally { globalThis.document = before; }
  },
});
const fakeGl = (unmasked) => ({ RENDERER: 0x1f01, getParameter: (k) => (k === 0x9246 ? unmasked : 'WebKit WebGL'),
  getExtension: (name) => (name === 'WEBGL_debug_renderer_info' ? (unmasked ? { UNMASKED_RENDERER_WEBGL: 0x9246 } : null) : null) });

test('webglRenderer reads the unmasked renderer, and says nothing (\'\') when the browser hides it or has no WebGL2', async () => {
  assert.equal(await webglRenderer(pageWithGl(fakeGl('ANGLE (Apple, ANGLE Metal Renderer: Apple M1 Max)'))), 'ANGLE (Apple, ANGLE Metal Renderer: Apple M1 Max)');
  assert.equal(await webglRenderer(pageWithGl(fakeGl(null))), '');   // only the masked name ("WebKit WebGL", "Mozilla"): unknown
  assert.equal(await webglRenderer(pageWithGl(null)), '');
});

test('drawsAsAsked: chromium-gpu must name a graphics card; the other browsers draw as they do', () => {
  assert.equal(drawsAsAsked('chromium-gpu', 'ANGLE (Apple, ANGLE Metal Renderer: Apple M1 Max)'), true);
  for (const r of ['ANGLE (Google, Vulkan 1.3.0 (SwiftShader Device (Subzero)), SwiftShader driver)', '']) assert.equal(drawsAsAsked('chromium-gpu', r), false, r);
  for (const kind of ['chromium', 'firefox', 'chrome']) assert.equal(drawsAsAsked(kind, ''), true, kind);
});

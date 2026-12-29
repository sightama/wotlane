// ABOUTME: Tests for lib/tabs.mjs (which browser each tab of latency.mjs opens in: the main one, Firefox, or a software-GL Chromium as a
// ABOUTME: slow device) and for private_clock_ab.sh's options, through its --dry-run (no browser opens). Run: node --test tools/browser_mp_test/test/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { browsersToLaunch, tabBrowsers, tabDrawsAsAsked } from '../lib/tabs.mjs';

const here = dirname(dirname(fileURLToPath(import.meta.url)));   // tools/browser_mp_test

test('the last tabs are Firefox, the ones before them software-GL Chromium, the rest the main browser', () => {
  assert.deepEqual(tabBrowsers({ players: 3 }), ['main', 'main', 'main']);
  assert.deepEqual(tabBrowsers({ players: 3, firefox: 1 }), ['main', 'main', 'firefox']);
  assert.deepEqual(tabBrowsers({ players: 2, softwareGl: 1 }), ['main', 'software-gl']);
  assert.deepEqual(tabBrowsers({ players: 4, firefox: 1, softwareGl: 2 }), ['main', 'software-gl', 'software-gl', 'firefox']);
});

test('a main tab of --browser chromium-gpu must draw on the graphics card; the software-GL and Firefox tabs draw as they do', () => {
  const card = 'ANGLE (Apple, ANGLE Metal Renderer: Apple M1 Max)', soft = 'ANGLE (Google, Vulkan 1.3.0 (SwiftShader Device (Subzero)))';
  assert.equal(tabDrawsAsAsked('main', 'chromium-gpu', card), true);
  assert.equal(tabDrawsAsAsked('main', 'chromium-gpu', soft), false);
  assert.equal(tabDrawsAsAsked('main', 'chromium-gpu', ''), false);   // no renderer named: not proven on the card
  assert.equal(tabDrawsAsAsked('software-gl', 'chromium-gpu', soft), true);
  assert.equal(tabDrawsAsAsked('firefox', 'chromium-gpu', ''), true);
  assert.equal(tabDrawsAsAsked('main', 'chromium', soft), true);
});

test('more special tabs than players, or a count that is no whole number, is refused', () => {
  assert.throws(() => tabBrowsers({ players: 2, firefox: 1, softwareGl: 2 }), /--firefox and --software-gl: 3 tabs of 2/);
  assert.throws(() => tabBrowsers({ players: 2, softwareGl: -1 }), /--software-gl/);
  assert.throws(() => tabBrowsers({ players: 2, firefox: 0.5 }), /--firefox/);
});

function ab(...args) {
  return spawnSync('sh', [join(here, 'private_clock_ab.sh'), '--site', 'S', '--data', 'D', '--dry-run', ...args], { encoding: 'utf8' });
}

test('private_clock_ab.sh passes the browser, Firefox and software-GL tabs to every latency.mjs run', () => {
  const r = ab('--browser', 'brave', '--firefox', '1', '--software-gl', '1', '--rtt', '40,40,1500');
  assert.equal(r.status, 0, r.stderr);
  const runs = r.stdout.split('\n').filter((l) => l.includes('latency.mjs'));
  assert.equal(runs.length, 2);   // off, then on: one round
  for (const run of runs) assert.match(run, /--players 3 --rtt 40,40,1500 .*--browser brave --firefox 1 --software-gl 1 /);
  assert.ok(!runs[0].includes('--private-clock') && runs[1].includes('--server-arg --server-clock --server-arg --private-clock'));
});

test('private_clock_ab.sh defaults to Playwright Chromium and refuses a browser latency.mjs does not drive', () => {
  const r = ab();
  assert.equal(r.status, 0, r.stderr);
  assert.match(r.stdout, /--browser chromium --firefox 0 --software-gl 0 /);
  const bad = ab('--browser', 'safari');
  assert.equal(bad.status, 2);
  assert.match(bad.stderr, /--browser: chrome, brave or chromium/);
});

test('latency.mjs refuses software-GL tabs that do not fit, and on a live site (it exits on its options, before any browser)', () => {
  const run = (...args) => spawnSync(process.execPath, [join(here, 'latency.mjs'), ...args], { encoding: 'utf8' });
  const tooMany = run('--players', '2', '--firefox', '1', '--software-gl', '2');
  assert.equal(tooMany.status, 2);
  assert.match(tooMany.stderr, /--firefox and --software-gl: 3 tabs of 2/);
  const live = run('--players', '2', '--url', 'https://example.invalid', '--software-gl', '1');
  assert.equal(live.status, 2);
  assert.match(live.stderr, /--software-gl.*local only/);
});

test('only the browsers some tab uses are launched (with every tab in Firefox, no Chromium starts)', () => {
  assert.deepEqual(browsersToLaunch(tabBrowsers({ players: 2, firefox: 2 })), ['firefox']);
  assert.deepEqual(browsersToLaunch(tabBrowsers({ players: 3, softwareGl: 1 })), ['main', 'software-gl']);
  assert.deepEqual(browsersToLaunch(tabBrowsers({ players: 2 })), ['main']);
});

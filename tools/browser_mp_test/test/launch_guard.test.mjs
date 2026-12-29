// ABOUTME: Tests that the checks start no visible window and never the installed Chrome or Brave unless WOTM_LANE_AWAY=1 (a headless Chrome
// ABOUTME: took Lane's focus while Lane was at the Mac), that every browser start goes through the guard, and that no tool picks Chrome by default. Run: node --test tools/browser_mp_test/test/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readdirSync, readFileSync, statSync } from 'node:fs';
import { join } from 'node:path';
import { chromiumOptions, firefoxOptions, guardPlaywright, launchBrowsers, muted, REPO } from '../lib/infra.mjs';

const withEnv = async (value, fn) => {
  const before = process.env.WOTM_LANE_AWAY;
  if (value === undefined) delete process.env.WOTM_LANE_AWAY;
  else process.env.WOTM_LANE_AWAY = value;
  try { return await fn(); } finally {
    if (before === undefined) delete process.env.WOTM_LANE_AWAY;
    else process.env.WOTM_LANE_AWAY = before;
  }
};
const installed = /^(?=[^]*installed Chrome or Brave)(?=[^]*WOTM_LANE_AWAY=1)(?=[^]*firefox)(?=[^]*chromium)/;
const visible = /^(?=[^]*visible browser window)(?=[^]*WOTM_LANE_AWAY=1)(?=[^]*headless)/;

test('the installed Chrome and Brave are refused by default, with the rule and what to use instead', () => withEnv(undefined, () => {
  assert.throws(() => chromiumOptions({ browser: 'chrome' }), installed);
  assert.throws(() => chromiumOptions({ browser: 'brave' }), installed);
  assert.throws(() => muted('chromium', { channel: 'chrome' }), installed);
  assert.throws(() => muted('chromium', { channel: 'chrome-beta' }), installed);
  assert.throws(() => muted('chromium', { channel: 'msedge' }), installed);
  assert.throws(() => muted('chromium', { executablePath: '/Applications/Brave Browser.app/Contents/MacOS/Brave Browser' }), installed);
}));

test('a visible window is refused by default for every engine, also through the option helpers', () => withEnv(undefined, () => {
  for (const engine of ['chromium', 'firefox', 'webkit']) assert.throws(() => muted(engine, { headless: false }), visible, engine);
  assert.throws(() => chromiumOptions({ browser: 'chromium', headed: true }), visible);
  assert.throws(() => firefoxOptions({ headed: true }), visible);
  for (const engine of ['chromium', 'firefox', 'webkit']) assert.equal(muted(engine, { headless: true }).headless, true, engine);
  assert.ok(muted('firefox', {}).firefoxUserPrefs);   // Playwright starts headless when headless is not given
}));

test('launchBrowsers refuses chrome, brave and a headed browser before launching anything', () => withEnv(undefined, async () => {
  let launched = 0;
  const pw = { chromium: { launch: async () => { launched++; return {}; } }, firefox: { launch: async () => { launched++; return {}; } } };
  await assert.rejects(launchBrowsers(pw, { n: 1, browser: 'chrome' }), installed);
  await assert.rejects(launchBrowsers(pw, { n: 1, browser: 'brave' }), installed);
  await assert.rejects(launchBrowsers(pw, { n: 1, browser: 'chromium', headed: true }), visible);
  await assert.rejects(launchBrowsers(pw, { n: 1, browser: 'firefox', headed: true }), visible);
  assert.equal(launched, 0);
}));

test('the Playwright that loadPlaywright gives refuses them on every engine, whatever built the options', () => withEnv(undefined, async () => {
  const calls = [];
  const engine = (name) => ({
    launch: async (opts) => { calls.push([name, 'launch', opts]); return { name }; },
    launchPersistentContext: async (dir, opts) => { calls.push([name, 'persistent', opts]); return { name, dir }; },
    executablePath: () => `/pw/${name}`,
  });
  const pw = guardPlaywright({ chromium: engine('chromium'), firefox: engine('firefox'), webkit: engine('webkit'), devices: { Phone: {} } });
  for (const name of ['chromium', 'firefox', 'webkit']) {
    await assert.rejects(pw[name].launch({ headless: false }), visible, name);
    await assert.rejects(pw[name].launchPersistentContext('/tmp/p', { headless: false }), visible, name);
    assert.deepEqual(await pw[name].launch({ headless: true }), { name });
    assert.deepEqual(await pw[name].launchPersistentContext('/tmp/p', {}), { name, dir: '/tmp/p' });
    assert.equal(pw[name].executablePath(), `/pw/${name}`);
  }
  await assert.rejects(pw.chromium.launch({ channel: 'chrome', headless: true }), installed);
  await assert.rejects(pw.chromium.launchPersistentContext('/tmp/p', { executablePath: '/Applications/Brave Browser.app/x' }), installed);
  assert.deepEqual(pw.devices, { Phone: {} });
  assert.equal(calls.length, 6);
}));

test('WOTM_LANE_AWAY=1 lets them start; any other value does not', async () => {
  await withEnv('1', () => {
    assert.equal(chromiumOptions({ browser: 'chrome' }).channel, 'chrome');
    assert.ok(chromiumOptions({ browser: 'brave' }).executablePath);
    assert.equal(muted('firefox', { headless: false }).headless, false);
    assert.equal(chromiumOptions({ browser: 'chromium', headed: true }).headless, false);
  });
  await withEnv('0', () => assert.throws(() => chromiumOptions({ browser: 'chrome' }), installed));
  await withEnv('yes', () => assert.throws(() => muted('webkit', { headless: false }), visible));
});

test("Playwright's own headless browsers are never refused", () => withEnv(undefined, () => {
  assert.ok(chromiumOptions({ browser: 'chromium' }).args.includes('--mute-audio'));
  assert.equal(muted('chromium', { channel: 'chromium' }).channel, 'chromium');
  assert.ok(muted('chromium', { headless: true }).args.includes('--mute-audio'));
  assert.equal(firefoxOptions({}).headless, true);
  assert.deepEqual(muted('webkit', { headless: true }), { headless: true });
}));

// every file under tools/ with one of these endings (third-party copies left out)
const files = (ends, dir = join(REPO, 'tools')) => readdirSync(dir).flatMap((name) => {
  const path = join(dir, name);
  if (statSync(path).isDirectory()) return ['node_modules', 'vendor'].includes(name) ? [] : files(ends, path);
  return ends.some((e) => name.endsWith(e)) ? [path] : [];
});
const rel = (path) => path.slice(REPO.length + 1);
const lines = (paths) => paths.flatMap((path) => readFileSync(path, 'utf8').split('\n').map((line, i) => ({ path, line, n: i + 1 })));
const where = ({ path, n, line }) => `${rel(path)}:${n}: ${line.trim().slice(0, 140)}`;

test('every browser start goes through the guard: Playwright only from loadPlaywright, no spawn of the installed Chrome', () => {
  const scripts = files(['.mjs', '.js']).filter((p) => !p.endsWith('.test.mjs'));
  const bypass = lines(scripts).filter(({ path, line }) =>
    (/(require|import)\(\s*['"]playwright['"]|from ['"]playwright['"]/.test(line) && !rel(path).endsWith('browser_mp_test/lib/infra.mjs')) ||
    /\/Applications\/Google Chrome\.app/.test(line));
  assert.deepEqual(bypass.map(where), []);
});

test('no tool starts the installed Chrome or Brave by default', () => {
  const defaults = [
    /default: '(chrome|brave)'/,                       // parseArgs
    /\b(opt|arg)\('(--)?browser', '(chrome|brave)'\)/, // opt('browser', 'chrome'), arg('--browser', 'chrome')
    /\bbrowser: '(chrome|brave)'/,                     // option objects and launchBrowsers calls
    /\[which = '(chrome|brave)'/,                      // positional
    /^browser=(chrome|brave)\b/,                       // shell defaults
  ];
  const found = lines(files(['.mjs', '.sh']).filter((p) => !p.endsWith('.test.mjs'))).filter(({ line }) => defaults.some((re) => re.test(line.trim())));
  assert.deepEqual(found.map(where), []);
});

test('bootstall.mjs stops on --throttle with a browser that has no DevTools protocol (Firefox, its default) instead of skipping it', async () => {
  const { spawnSync } = await import('node:child_process');
  const run = (...args) => spawnSync(process.execPath, [join(REPO, 'tools/browser_mp_test/bootstall.mjs'), '--site', '/nonexistent', ...args], { encoding: 'utf8' });
  const r = run('--throttle', '4');
  assert.equal(r.status, 2, r.stdout + r.stderr);
  assert.match(r.stderr, /--throttle needs --browser chromium or chrome/);
  assert.equal(run('--throttle', '4', '--browser', 'webkit').status, 2);
});

test('a browser binary from outside Playwright is refused for every engine, not only Chromium', () => withEnv(undefined, () => {
  for (const engine of ['firefox', 'webkit'])
    assert.throws(() => muted(engine, { executablePath: '/Applications/Firefox.app/Contents/MacOS/firefox' }), /refusing to start a browser outside Playwright's own/);
}));

test('no tool starts Playwright\'s browser binary by its path (that bypasses the guard and, on macOS, starts the full Chrome for Testing app)', () => {
  const found = lines(files(['.mjs', '.js']).filter((p) => !p.endsWith('.test.mjs') && !p.endsWith('lib/infra.mjs')))
    .filter(({ line }) => /\.executablePath\(\)/.test(line));
  assert.deepEqual(found.map(where), []);
});

test('bigmap_join.mjs defaults to Firefox and says in one line why --phone and --cpu-throttle need another browser', async () => {
  const { spawnSync } = await import('node:child_process');
  const run = (...args) => spawnSync(process.execPath, [join(REPO, 'tools/browser_mp_test/bigmap_join.mjs'), '--mods', '/nonexistent', '--join', 'thin', ...args], { encoding: 'utf8' });
  let r = run('--phone');
  assert.equal(r.status, 2, r.stdout + r.stderr);
  assert.match(r.stderr, /^error: --phone needs --browser chrome, chromium, chromium-gpu or webkit/);
  r = run('--cpu-throttle', '4');
  assert.equal(r.status, 2, r.stdout + r.stderr);
  assert.match(r.stderr, /^error: --cpu-throttle needs --browser chromium, chromium-gpu or chrome/);
  assert.equal(run('--cpu-throttle', '4', '--browser', 'webkit').status, 2);
  // chromium-gpu speaks the DevTools protocol: past the option checks, it stops on the missing mods folder (the same on CI and on a Mac
  // with a dist)
  r = run('--cpu-throttle', '4', '--browser', 'chromium-gpu');
  assert.equal(r.status, 2, r.stdout + r.stderr);
  assert.equal(r.stderr, 'no mods folder at /nonexistent\n');
});

test('bigmap_join.mjs stops with one line and exit 2 on a site with no big build or no messages.js, before it loads anything', async () => {
  const { spawnSync } = await import('node:child_process');
  const { mkdirSync, mkdtempSync, rmSync, writeFileSync } = await import('node:fs');
  const { tmpdir } = await import('node:os');
  const dir = mkdtempSync(join(tmpdir(), 'bigmap-site-'));
  try {
    const mods = join(dir, 'mods'), site = join(dir, 'site');
    mkdirSync(mods), mkdirSync(join(site, 'big'), { recursive: true });
    const run = (s) => spawnSync(process.execPath, [join(REPO, 'tools/browser_mp_test/bigmap_join.mjs'), '--mods', mods, '--join', 'thin', '--site', s], { encoding: 'utf8' });
    let r = run(join(dir, 'nosite'));
    assert.equal(r.status, 2, r.stdout + r.stderr);
    assert.equal(r.stderr, `no big/wotm.wasm in ${join(dir, 'nosite')}: sh tools/build_web.sh --big\n`);
    writeFileSync(join(site, 'big', 'wotm.wasm'), '');
    r = run(site);
    assert.equal(r.status, 2, r.stdout + r.stderr);
    assert.equal(r.stderr, `no messages.js in ${site}: not a web_dist (tools/build_web.sh)\n`);
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
});

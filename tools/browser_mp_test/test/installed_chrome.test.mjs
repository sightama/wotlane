// ABOUTME: Tests that the checks never start the installed Chrome or Brave unless WOTM_ALLOW_INSTALLED_CHROME=1 (it took Lane's focus while
// ABOUTME: Lane was at the Mac), that every launch goes through the guard, and that no tool picks them by default. Run: node --test tools/browser_mp_test/test/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readdirSync, readFileSync, statSync } from 'node:fs';
import { join } from 'node:path';
import { chromiumOptions, launchBrowsers, muted, REPO } from '../lib/infra.mjs';

const withEnv = (value, fn) => {
  const before = process.env.WOTM_ALLOW_INSTALLED_CHROME;
  if (value === undefined) delete process.env.WOTM_ALLOW_INSTALLED_CHROME;
  else process.env.WOTM_ALLOW_INSTALLED_CHROME = value;
  try { return fn(); } finally {
    if (before === undefined) delete process.env.WOTM_ALLOW_INSTALLED_CHROME;
    else process.env.WOTM_ALLOW_INSTALLED_CHROME = before;
  }
};
const refusal = /^(?=[^]*installed Chrome or Brave)(?=[^]*WOTM_ALLOW_INSTALLED_CHROME=1)(?=[^]*firefox)(?=[^]*chromium)/;

test('the installed Chrome and Brave are refused by default, with the rule and what to use instead', () => withEnv(undefined, () => {
  assert.throws(() => chromiumOptions({ browser: 'chrome' }), refusal);
  assert.throws(() => chromiumOptions({ browser: 'brave' }), refusal);
  assert.throws(() => muted('chromium', { channel: 'chrome' }), refusal);
  assert.throws(() => muted('chromium', { channel: 'chrome-beta' }), refusal);
  assert.throws(() => muted('chromium', { channel: 'msedge' }), refusal);
  assert.throws(() => muted('chromium', { executablePath: '/Applications/Brave Browser.app/Contents/MacOS/Brave Browser' }), refusal);
}));

test('launchBrowsers refuses chrome and brave before launching anything', async () => withEnv(undefined, async () => {
  let launched = 0;
  const pw = { chromium: { launch: async () => { launched++; return {}; } }, firefox: { launch: async () => { launched++; return {}; } } };
  await assert.rejects(launchBrowsers(pw, { n: 1, browser: 'chrome' }), refusal);
  await assert.rejects(launchBrowsers(pw, { n: 1, browser: 'brave' }), refusal);
  assert.equal(launched, 0);
}));

test('WOTM_ALLOW_INSTALLED_CHROME=1 lets them start; any other value does not', () => {
  withEnv('1', () => {
    assert.equal(chromiumOptions({ browser: 'chrome' }).channel, 'chrome');
    assert.ok(chromiumOptions({ browser: 'brave' }).executablePath);
  });
  withEnv('0', () => assert.throws(() => chromiumOptions({ browser: 'chrome' }), refusal));
  withEnv('yes', () => assert.throws(() => chromiumOptions({ browser: 'brave' }), refusal));
});

test("Playwright's own browsers are never refused", () => withEnv(undefined, () => {
  assert.ok(chromiumOptions({ browser: 'chromium' }).args.includes('--mute-audio'));
  assert.equal(muted('chromium', { channel: 'chromium' }).channel, 'chromium');
  assert.ok(muted('chromium', { headless: true }).args.includes('--mute-audio'));
  assert.ok(muted('firefox', {}).firefoxUserPrefs);
  assert.deepEqual(muted('webkit', { headless: true }), { headless: true });
}));

// every .mjs under tools/ (third-party copies left out)
const tools = (dir = join(REPO, 'tools')) => readdirSync(dir).flatMap((name) => {
  const path = join(dir, name);
  if (statSync(path).isDirectory()) return ['node_modules', 'vendor'].includes(name) ? [] : tools(path);
  return name.endsWith('.mjs') && !name.endsWith('.test.mjs') ? [path] : [];
});
const rel = (path) => path.slice(REPO.length + 1);

test('every launch that names an installed browser goes through the guard (muted or chromiumOptions)', () => {
  const bypass = tools().flatMap((path) => readFileSync(path, 'utf8').split('\n').map((line, i) => ({ path, line, n: i + 1 })))
    .filter(({ line }) => /\.(launch|launchPersistentContext)\(.*(channel: '(chrome|msedge)|executablePath)/.test(line) && !/muted\(|chromiumOptions\(/.test(line))
    .map(({ path, n, line }) => `${rel(path)}:${n}: ${line.trim()}`);
  assert.deepEqual(bypass, []);
});

test('no tool starts the installed Chrome or Brave by default', () => {
  const defaults = [
    /default: '(chrome|brave)'/,                       // parseArgs
    /\b(opt|arg)\('(--)?browser', '(chrome|brave)'\)/, // opt('browser', 'chrome'), arg('--browser', 'chrome')
    /\bbrowser: '(chrome|brave)'/,                     // option objects and launchBrowsers calls
    /\[which = '(chrome|brave)'/,                      // positional
    /^browser=(chrome|brave)\b/,                       // shell defaults
  ];
  const sh = (dir = join(REPO, 'tools')) => readdirSync(dir).flatMap((name) => {
    const path = join(dir, name);
    if (statSync(path).isDirectory()) return ['node_modules', 'vendor'].includes(name) ? [] : sh(path);
    return name.endsWith('.sh') ? [path] : [];
  });
  const found = [...tools(), ...sh()].flatMap((path) => readFileSync(path, 'utf8').split('\n').map((line, i) => ({ path, line, n: i + 1 })))
    .filter(({ line }) => defaults.some((re) => re.test(line.trim())))
    .map(({ path, n, line }) => `${rel(path)}:${n}: ${line.trim().slice(0, 140)}`);
  assert.deepEqual(found, []);
});

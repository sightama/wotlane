// ABOUTME: Tests for the accounts service's command line: --help, the refusals (no data folder, no sign-in method, the dev identity on an
// ABOUTME: address other than loopback), and that a started service answers /api/config with the client id from the environment.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { spawn, spawnSync } from 'node:child_process';
import { mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

const MAIN = new URL('./wotlane_accounts.mjs', import.meta.url).pathname;
const run = (args, env = {}) => spawnSync(process.execPath, [MAIN, ...args], { encoding: 'utf8', env: { PATH: process.env.PATH, ...env } });

function dataDir(t) {
  const dir = mkdtempSync(join(tmpdir(), 'wl-accounts-cli-'));
  t.after(() => rmSync(dir, { recursive: true, force: true }));
  return dir;
}

test('--help prints the usage and exits 0', () => {
  const r = run(['--help']);
  assert.equal(r.status, 0);
  assert.match(r.stdout, /--data/);
  assert.match(r.stdout, /--dev-identity/);
});

test('it refuses to start without a data folder, without a sign-in method, or with the dev identity off loopback', (t) => {
  const dir = dataDir(t);
  const cases = [
    [[], {}, /--data/],
    [['--data', dir], {}, /WOTLANE_GOOGLE_CLIENT_ID|--dev-identity/],
    [['--data', dir, '--dev-identity', '--bind', '0.0.0.0'], {}, /loopback/],
    [['--data', dir, '--dev-identity'], {}, /--origin/],
    [['--data', dir, '--dev-identity', '--origin', 'https://playwotm.com'], {}, /--origin/],
    [['--data', dir, '--port', 'x', '--dev-identity'], {}, /--port/],
    [['--data', dir, '--bogus'], {}, /--bogus/],
  ];
  for (const [args, env, message] of cases) {
    const r = run(args, env);
    assert.equal(r.status, 2, args.join(' '));
    assert.match(r.stderr, message, args.join(' '));
  }
});

test('a started service answers /api/config with the client id from the environment', async (t) => {
  const dir = dataDir(t);
  const child = spawn(process.execPath, [MAIN, '--data', dir, '--port', '0'], {
    env: { PATH: process.env.PATH, WOTLANE_GOOGLE_CLIENT_ID: 'cli-test.apps.googleusercontent.com' },
  });
  t.after(() => child.kill());
  const port = await new Promise((resolve, reject) => {
    let out = '';
    child.stderr.on('data', (d) => {
      out += d;
      const m = /listening on 127\.0\.0\.1:(\d+)/.exec(out);
      if (m) resolve(Number(m[1]));
    });
    child.on('exit', (code) => reject(new Error(`exited ${code}: ${out}`)));
  });
  const res = await fetch(`http://127.0.0.1:${port}/api/config`);
  assert.deepEqual(await res.json(), { google_client_id: 'cli-test.apps.googleusercontent.com', dev_identity: false });
});

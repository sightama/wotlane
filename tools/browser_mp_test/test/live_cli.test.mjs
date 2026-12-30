// ABOUTME: Tests for lib/live_cli.mjs: the scripts that can play on a site (dropin_live.mjs, stream_live.mjs) need --url and refuse
// ABOUTME: unknown options and missing values, so a typing mistake stops the run instead of landing on the live site.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { liveOptions } from '../lib/live_cli.mjs';

const options = { copy: { type: 'boolean' }, 'server-log': { type: 'string' } };

test('liveOptions gives the values when --url is there', () => {
  assert.deepEqual(liveOptions(['--url', 'http://127.0.0.1:9/', '--copy', '--server-log', 's.log'], options),
    { values: { url: 'http://127.0.0.1:9/', copy: true, 'server-log': 's.log' } });
});

test('liveOptions refuses a run without --url and says how to give it', () => {
  const { error } = liveOptions(['--copy', '--server-log', 's.log'], options);
  assert.match(error, /--url is required/);
  assert.match(error, /--url https:\/\/playwotm\.com\//);
  assert.match(error, /--url "http:\/\/127\.0\.0\.1:<port>\/\?server=ws:\/\/127\.0\.0\.1:<ws port>"/);
});

test('liveOptions refuses an unknown option, a missing value, the next option as a value and a stray argument', () => {
  for (const argv of [
    ['--url', 'http://127.0.0.1:9/', '--bogus'],
    ['--url', 'http://127.0.0.1:9/', '--server-log'],
    ['--url', 'http://127.0.0.1:9/', '--server-log', '--copy'],
    ['--url', 'http://127.0.0.1:9/', 'copy'],
    ['--url'],
    ['--url', 'not a url'],
  ]) assert.ok(liveOptions(argv, options).error, `refused: ${argv.join(' ')}`);
});

// the scripts themselves stop with exit 2 before any browser starts
const here = dirname(fileURLToPath(import.meta.url));
for (const script of ['dropin_live.mjs', 'stream_live.mjs']) {
  for (const argv of [[], ['--check', 'join'], ['--url', 'http://127.0.0.1:9/', '--check', 'join', '--bogus'], ['--url']]) {
    test(`${script} ${argv.join(' ') || '(no options)'} stops with exit 2 and starts no browser`, () => {
      const r = spawnSync(process.execPath, [join(here, '..', script), ...argv], { encoding: 'utf8', timeout: 20000 });
      assert.equal(r.status, 2, r.stdout + r.stderr);
      assert.match(r.stdout, /stopped: /);
      assert.doesNotMatch(r.stdout, /WebGL renderer|members in the fight/);
    });
  }
}

// ABOUTME: Tests for lib/prod_site.mjs against the deploy owner's real Caddyfile (skipped when the coord repo is not on this Mac):
// ABOUTME: the local Caddyfile keeps the build and chunk rules, drops the www and old-host redirects, and serves plain HTTP on its port.
import test from 'node:test';
import assert from 'node:assert/strict';
import { existsSync, readFileSync, mkdtempSync, writeFileSync, cpSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { execFileSync } from 'node:child_process';
import { COORD, localCaddyfile, laterDeploy } from '../lib/prod_site.mjs';

const haveCoord = existsSync(join(COORD, 'web/Caddyfile'));

test('the local Caddyfile keeps the deploy owner rules for builds and chunks', { skip: !haveCoord }, () => {
  const text = localCaddyfile(18080);
  assert.match(text, /\n:18080 \{/);
  assert.match(text, /auto_https off/);
  assert.match(text, /max-age=31536000, immutable/);
  assert.match(text, /precompressed br/);
  assert.doesNotMatch(text, /\n\{\$WOTLANE_OLD_HOST\} \{/);
  assert.doesNotMatch(text, /\nwww\./);
});

test('with tls the local site is HTTPS on localhost (HTTP/2, as the edge serves it) and sends /lobby and /match to the given server', { skip: !haveCoord }, () => {
  const text = localCaddyfile(18081, { tls: true, sockets: 17790 });
  assert.match(text, /\nhttps:\/\/localhost:18081 \{\n\ttls internal\n/);
  assert.doesNotMatch(text, /\n:18081 \{/);
  assert.match(text, /reverse_proxy 127\.0\.0\.1:17790 \{/);
  assert.doesNotMatch(text, /127\.0\.0\.1:7780/);
  assert.match(text, /skip_install_trust/);
});

test('a later deploy keeps the wasm and has another page id the entry page opens', () => {
  const dir = mkdtempSync(join(tmpdir(), 'prod_site_test-'));
  try {
    const dist = join(dir, 'dist');
    cpSync(new URL('./fixtures/dist', import.meta.url).pathname, dist, { recursive: true });
    const before = JSON.parse(readFileSync(join(dist, 'version.json'), 'utf8'));
    const later = laterDeploy(dist, join(dir, 'later'), 'a note');
    const after = JSON.parse(readFileSync(join(later, 'version.json'), 'utf8'));
    assert.notEqual(after.page, before.page);
    assert.equal(after.wasm, before.wasm);
    assert.ok(readFileSync(join(later, 'entry.html'), 'utf8').includes(`b/${after.page}/`));
    assert.equal(readFileSync(join(later, 'wotm.wasm'), 'utf8'), readFileSync(join(dist, 'wotm.wasm'), 'utf8'));
  } finally { rmSync(dir, { recursive: true, force: true }); }
});

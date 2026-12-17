// ABOUTME: Tests for lib/infra.mjs's pure helpers (what the runs' command lines turn into before a browser starts).
// ABOUTME: Run: node --test tools/browser_mp_test/test/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { firefoxPref, lagProxyArgs } from '../lib/infra.mjs';

test('firefoxPref reads a boolean, a number or a string value', () => {
  assert.deepEqual(firefoxPref('javascript.options.wasm_baselinejit=false'), ['javascript.options.wasm_baselinejit', false]);
  assert.deepEqual(firefoxPref('a.b=true'), ['a.b', true]);
  assert.deepEqual(firefoxPref('a.b=12'), ['a.b', 12]);
  assert.deepEqual(firefoxPref('a.b=x=y'), ['a.b', 'x=y']);
});

test('firefoxPref rejects a spec without a name or a value', () => {
  assert.throws(() => firefoxPref('a.b'), /NAME=VALUE/);
  assert.throws(() => firefoxPref('=1'), /NAME=VALUE/);
});

test('lagProxyArgs gives each tab its link, and a spike, loss or uplink cap the port of the tab it names (1-based)', () => {
  const args = lagProxyArgs({ to: '127.0.0.1:9000', ports: [7001, 7002], links: [{ rtt: 60, jitter: 15 }, { rtt: 200, jitter: 150 }],
    spikes: ['2:6:160:400'], losses: ['2:3'], uplinks: ['2:256'] });
  assert.deepEqual(args.slice(1), ['--tcp', '--to', '127.0.0.1:9000', '--link', '7001:60:15', '--link', '7002:200:150',
    '--spike', '7002:6:160:400', '--loss', '7002:3', '--uplink', '7002:256']);
  assert.match(args[0], /net_lagproxy\.py$/);
});

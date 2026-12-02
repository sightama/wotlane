// ABOUTME: Tests for web/server_path.js: which host the lobby and match WebSockets use (the page's own, through Cloudflare, or the
// ABOUTME: direct hostname), the fallback when the direct one does not answer, and the country read from Cloudflare's trace. Run: node --test web/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { DIRECT_SHARE, ServerPath, chooseArm, countryFromTrace, directHost } from './server_path.js';

const PROD = { protocol: 'https:', hostname: 'playwotm.com', host: 'playwotm.com', search: '' };

// a WebSocket whose connection attempt ends as the test says: 'open', 'error' or 'hang' (never answers)
function fakeSockets(mode) {
  const made = [];
  class FakeWebSocket {
    constructor(url) {
      this.url = url;
      this.closed = false;
      made.push(this);
      if (mode() === 'open') setTimeout(() => this.onopen?.({}), 0);
      else if (mode() === 'error') setTimeout(() => this.onerror?.({}), 0);
    }
    close() { this.closed = true; }
  }
  return { FakeWebSocket, made };
}

function memoryStorage(initial = {}) {
  const data = { ...initial };
  return { data, getItem: (k) => data[k] ?? null, setItem: (k, v) => { data[k] = String(v); } };
}

const trace = (loc) => async () => ({ ok: true, text: async () => `fl=1\nip=203.0.113.9\nloc=${loc}\nwarp=off\n` });

function make({ mode = 'open', location = PROD, storage = memoryStorage(), random = () => 0, fetchFn = trace('DE'), timeoutMs = 30 } = {}) {
  const s = fakeSockets(() => mode);
  const path = new ServerPath({ location, WebSocketCtor: s.FakeWebSocket, fetchFn, storage, random, timeoutMs });
  return { path, sockets: s.made, storage };
}

test('directHost: the production site has a direct hostname, local and other hosts do not', () => {
  assert.equal(directHost('playwotm.com'), 'ws.playwotm.com');
  for (const h of ['localhost', '127.0.0.1', '35-185-58-174.sslip.io', 'example.org', 'www.playwotm.com']) assert.equal(directHost(h), '');
});

test('chooseArm: a query forces it, a stored arm sticks, otherwise a share of browsers gets the direct hostname', () => {
  const base = { direct: 'ws.playwotm.com', stored: null, random: () => 0.9, search: '' };
  assert.equal(chooseArm({ ...base, search: '?path=direct' }), 'direct');
  assert.equal(chooseArm({ ...base, search: '?path=proxied', random: () => 0 }), 'proxied');
  assert.equal(chooseArm({ ...base, stored: 'direct' }), 'direct');
  assert.equal(chooseArm({ ...base, stored: 'proxied', random: () => 0 }), 'proxied');
  assert.equal(chooseArm({ ...base, random: () => DIRECT_SHARE - 0.01 }), 'direct');
  assert.equal(chooseArm({ ...base, random: () => DIRECT_SHARE }), 'proxied');
  assert.equal(chooseArm({ ...base, direct: '', search: '?path=direct' }), 'proxied');   // no direct hostname for this host
  assert.equal(chooseArm({ ...base, stored: 'nonsense', random: () => 0 }), 'direct');
});

test('countryFromTrace reads loc= from Cloudflare\'s trace, two letters only', () => {
  assert.equal(countryFromTrace('fl=1\nloc=BR\nwarp=off\n'), 'BR');
  assert.equal(countryFromTrace('loc=T1\n'), 'T1');
  assert.equal(countryFromTrace('loc=\n'), '');
  assert.equal(countryFromTrace('loc=<script>\n'), '');
  assert.equal(countryFromTrace('<html>not the trace</html>'), '');
});

test('a direct arm whose probe opens uses the direct hostname and says its country', async () => {
  const { path, sockets } = make();
  await path.ready();
  assert.equal(path.arm, 'direct');
  assert.equal(path.url('/lobby'), 'wss://ws.playwotm.com/lobby');
  assert.equal(path.url('/match'), 'wss://ws.playwotm.com/match');
  assert.deepEqual(path.hello(), { path: 'direct', country: 'DE' });
  assert.equal(sockets.length, 1);
  assert.equal(sockets[0].url, 'wss://ws.playwotm.com/lobby');
  assert.ok(sockets[0].closed, 'the probe closes its socket');
});

test('a direct arm whose probe fails or hangs falls back to the proxied site', async () => {
  for (const mode of ['error', 'hang']) {
    const { path } = make({ mode });
    await path.ready();
    assert.equal(path.arm, 'proxied');
    assert.equal(path.fellBack, true);
    assert.equal(path.url('/lobby'), 'wss://playwotm.com/lobby');
    assert.deepEqual(path.hello(), { path: 'proxied', country: '' });
  }
});

test('a proxied arm never touches the direct hostname and leaves the country to Cloudflare\'s header', async () => {
  const { path, sockets } = make({ random: () => 0.99 });
  await path.ready();
  assert.equal(path.arm, 'proxied');
  assert.equal(path.fellBack, false);
  assert.equal(path.url('/lobby'), 'wss://playwotm.com/lobby');
  assert.deepEqual(path.hello(), { path: 'proxied', country: '' });
  assert.equal(sockets.length, 0);
});

test('the arm is kept in the browser\'s storage so a player stays on one path, and a failed direct path is not kept', async () => {
  const storage = memoryStorage();
  const first = make({ storage, random: () => 0 });
  await first.path.ready();
  assert.equal(storage.data['wotlane.path'], 'direct');
  const second = make({ storage, random: () => 0.99 });
  await second.path.ready();
  assert.equal(second.path.arm, 'direct');
  const failing = make({ storage, mode: 'error' });
  await failing.path.ready();
  assert.equal(failing.path.arm, 'proxied');
  assert.equal(storage.data['wotlane.path'], 'direct');   // the assignment stays, so the A/B groups stay what they were
  const broken = make({ storage: { getItem() { throw new Error('private window'); }, setItem() { throw new Error('private window'); } } });
  await broken.path.ready();
  assert.equal(broken.path.arm, 'direct');
});

test('the country is left out when the trace fails, and a slow trace does not hold the page up', async () => {
  const failed = make({ fetchFn: async () => { throw new Error('offline'); } });
  await failed.path.ready();
  assert.equal(failed.path.arm, 'direct');
  assert.equal(failed.path.hello().country, '');
  const slow = make({ fetchFn: () => new Promise(() => {}), timeoutMs: 20 });
  await slow.path.ready();
  assert.equal(slow.path.hello().country, '');
});

test('markFailed drops to the proxied site for the rest of the session', async () => {
  const { path } = make();
  await path.ready();
  path.markFailed();
  assert.equal(path.arm, 'proxied');
  assert.equal(path.url('/match'), 'wss://playwotm.com/match');
  assert.equal(path.hello().path, 'proxied');
});

test('recheck before a match probes the direct hostname again and falls back when it no longer answers', async () => {
  let mode = 'open';
  const s = fakeSockets(() => mode);
  const path = new ServerPath({ location: PROD, WebSocketCtor: s.FakeWebSocket, fetchFn: trace('DE'), storage: memoryStorage(), random: () => 0, timeoutMs: 30 });
  await path.ready();
  await path.recheck();
  assert.equal(path.arm, 'direct');
  assert.equal(s.made.length, 2);
  mode = 'error';
  await path.recheck();
  assert.equal(path.arm, 'proxied');
  assert.equal(path.url('/match'), 'wss://playwotm.com/match');
});

test('on a local page ?server= is the proxied base and ?direct= the direct one; nothing else can point the page elsewhere', async () => {
  const local = { protocol: 'http:', hostname: 'localhost', host: 'localhost:8080', search: '?server=ws://127.0.0.1:7780&direct=ws://127.0.0.1:7781&path=direct' };
  const a = make({ location: local });
  await a.path.ready();
  assert.equal(a.path.arm, 'direct');
  assert.equal(a.path.url('/lobby'), 'ws://127.0.0.1:7781/lobby');
  const dead = make({ location: local, mode: 'error' });
  await dead.path.ready();
  assert.equal(dead.path.url('/lobby'), 'ws://127.0.0.1:7780/lobby');
  const remote = make({ location: { ...PROD, search: '?server=ws://evil.example&direct=ws://evil.example&path=direct' } });
  await remote.path.ready();
  assert.equal(remote.path.url('/lobby'), 'wss://ws.playwotm.com/lobby');
  const plain = make({ location: { protocol: 'http:', hostname: 'localhost', host: 'localhost:8080', search: '' } });
  await plain.path.ready();
  assert.equal(plain.path.arm, 'proxied');
  assert.equal(plain.path.url('/lobby'), 'ws://localhost:8080/lobby');
});

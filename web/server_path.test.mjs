// ABOUTME: Tests for web/server_path.js: which host the lobby and match WebSockets use (the page's own, through Cloudflare, or the
// ABOUTME: direct hostname), the fallback when the direct one does not answer, and the country read from Cloudflare's trace. Run: node --test web/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { DIRECT_SHARE, ServerPath, chooseArm, countryFromTrace, directHost, openLobby, openMatchSocket } from './server_path.js';
import { CLOSED_BY_PAGE, LOST_CONNECTION } from './lobby.js';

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
    assert.deepEqual(path.hello(), { path: 'fallback', country: '' });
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
  assert.equal(path.hello().path, 'fallback');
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

test('chooseArm: DIRECT_SHARE 0 and 1 are kill and all-in switches that beat a remembered arm', () => {
  const base = { direct: 'ws.playwotm.com', stored: null, random: () => 0.1, search: '' };
  assert.equal(chooseArm({ ...base, share: 0, stored: 'direct' }), 'proxied');
  assert.equal(chooseArm({ ...base, share: 0, random: () => 0 }), 'proxied');
  assert.equal(chooseArm({ ...base, share: 1, stored: 'proxied', random: () => 0.99 }), 'direct');
  assert.equal(chooseArm({ ...base, share: 0, search: '?path=direct' }), 'direct');   // a forced load still tests the path
  assert.equal(chooseArm({ ...base, share: 0.5, stored: 'direct' }), 'direct');
});

test('a share of 0 or 1 does not overwrite the arm a browser was given', async () => {
  for (const share of [0, 1]) {
    const storage = memoryStorage({ 'wotlane.path': 'direct' });
    const s = fakeSockets(() => 'open');
    const path = new ServerPath({ location: PROD, WebSocketCtor: s.FakeWebSocket, fetchFn: trace('DE'), storage, random: () => 0.7, timeoutMs: 30, share });
    await path.ready();
    assert.equal(path.arm, share === 0 ? 'proxied' : 'direct');
    assert.equal(storage.data['wotlane.path'], 'direct');
  }
});

test('the HELLO says fallback when the direct hostname failed, so the fallback rate is visible', async () => {
  const { path } = make({ mode: 'error' });
  await path.ready();
  assert.deepEqual(path.hello(), { path: 'fallback', country: '' });
});

test('a failed probe settles at once, without waiting for the country, and a stalled trace body is bounded by the timeout', async () => {
  const quick = make({ mode: 'error', fetchFn: () => new Promise(() => {}), timeoutMs: 5000 });
  const t0 = Date.now();
  await quick.path.ready();
  assert.ok(Date.now() - t0 < 1000, 'ready waited for the trace');
  assert.equal(quick.path.arm, 'proxied');
  const stalled = make({ fetchFn: async () => ({ ok: true, text: () => new Promise(() => {}) }), timeoutMs: 40 });
  const t1 = Date.now();
  await stalled.path.ready();
  assert.ok(Date.now() - t1 < 1000);
  assert.equal(stalled.path.arm, 'direct');
  assert.equal(stalled.path.hello().country, '');
});

test('recheck probes the match socket path, the one the game is about to use', async () => {
  const { path, sockets } = make();
  await path.ready();
  await path.recheck();
  assert.equal(sockets.at(-1).url, 'wss://ws.playwotm.com/match');
});

// a lobby client as the page makes one: a socket and the promise of its welcome
function fakeLobby(behaviour) {
  const lobby = { socket: { closed: false }, ready: null };
  lobby.ready = new Promise((resolve, reject) => {
    lobby.socket.close = () => { lobby.socket.closed = true; reject(new Error(LOST_CONNECTION)); };
    if (behaviour === 'welcome') resolve(lobby);
    else if (behaviour === 'lost') reject(new Error(LOST_CONNECTION));
    else if (behaviour === 'refused') reject(new Error('different build'));
  });
  lobby.ready.catch(() => {});
  return lobby;
}

function opener(behaviours) {
  const calls = [];
  const open = (url, hello) => {
    calls.push({ url, hello });
    return fakeLobby(behaviours.shift());
  };
  return { open, calls };
}

test('openLobby: a direct connection that is welcomed is used as it is', async () => {
  const { path } = make();
  const { open, calls } = opener(['welcome']);
  await openLobby(path, open, '/lobby');
  assert.deepEqual(calls.map((c) => c.url), ['wss://ws.playwotm.com/lobby']);
  assert.equal(calls[0].hello.path, 'direct');
});

test('openLobby: a direct connection lost before the welcome, or silent past the timeout, is retried once on the proxied site', async () => {
  for (const first of ['lost', 'silent']) {
    const { path } = make({ timeoutMs: 30 });
    const { open, calls } = opener([first, 'welcome']);
    await openLobby(path, open, '/lobby');
    assert.deepEqual(calls.map((c) => c.url), ['wss://ws.playwotm.com/lobby', 'wss://playwotm.com/lobby']);
    assert.equal(calls[1].hello.path, 'fallback');
    assert.equal(path.arm, 'proxied');
  }
});

test('openLobby: a refusal from the server is not a path problem and is not retried; a proxied loss is not retried either', async () => {
  const refused = make();
  const a = opener(['refused', 'welcome']);
  await assert.rejects(openLobby(refused.path, a.open, '/lobby'), /different build/);
  assert.equal(a.calls.length, 1);
  assert.equal(refused.path.arm, 'direct');
  const proxied = make({ random: () => 0.99 });
  const b = opener(['lost', 'welcome']);
  await assert.rejects(openLobby(proxied.path, b.open, '/lobby'), new RegExp(LOST_CONNECTION));
  assert.equal(b.calls.length, 1);
});

test('openLobby: when the proxied retry is lost too the loss is reported', async () => {
  const { path } = make();
  const { open, calls } = opener(['lost', 'lost']);
  await assert.rejects(openLobby(path, open, '/lobby'), new RegExp(LOST_CONNECTION));
  assert.equal(calls.length, 2);
});

test('openLobby: a connection the page closed itself (the panel moved on) says nothing about the path', async () => {
  const { path } = make();
  const calls = [];
  const open = (url) => {
    calls.push(url);
    const lobby = { socket: { close() {} }, ready: Promise.reject(new Error(CLOSED_BY_PAGE)) };
    lobby.ready.catch(() => {});
    return lobby;
  };
  await assert.rejects(openLobby(path, open, '/lobby'), new RegExp(CLOSED_BY_PAGE));
  assert.equal(calls.length, 1);
  assert.equal(path.arm, 'direct');
  assert.equal(path.fellBack, false);
});

test('a stall of the page\'s own thread is not counted against the direct hostname: a probe that was due while the thread was busy gets its time again', async () => {
  // the browser runs a due timer before the network event that arrived meanwhile; the open that arrived during the stall is handled right after the thread frees
  class SlowThreadSocket {
    constructor(url) {
      this.url = url;
      const end = Date.now() + 120;   // the thread is busy for four times the timeout right after the socket is made
      while (Date.now() < end);
      setTimeout(() => this.onopen?.({}), 5);
    }
    close() {}
  }
  const path = new ServerPath({ location: PROD, WebSocketCtor: SlowThreadSocket, fetchFn: trace('DE'), storage: memoryStorage(), random: () => 0, timeoutMs: 30 });
  await path.ready();
  assert.equal(path.arm, 'direct');
  assert.equal(path.fellBack, false);
});

test('openLobby: a direct connection that stays silent is closed by the page and a welcome that arrives just after is ignored', async () => {
  const { path } = make({ timeoutMs: 30 });
  const firsts = [];
  const open = (url) => {
    let welcome;
    const lobby = { socket: { close() {} }, closed: false, ready: new Promise((resolve) => { welcome = resolve; }) };
    lobby.close = () => { lobby.closed = true; welcome(lobby);   /* the welcome was already on its way */ };
    firsts.push(lobby);
    if (firsts.length === 2) { lobby.ready = Promise.resolve(lobby); lobby.close = () => {}; }
    return lobby;
  };
  const got = await openLobby(path, open, '/lobby');
  assert.equal(firsts.length, 2);
  assert.ok(firsts[0].closed, 'the silent connection is closed through the client');
  assert.equal(got, firsts[1]);
  assert.equal(path.arm, 'proxied');
});

test('openLobby: a socket that cannot even be made on the direct path falls back, on the proxied one the error stands', async () => {
  const direct = make();
  const calls = [];
  const open = (url) => {
    calls.push(url);
    if (url.includes('ws.playwotm.com')) throw new Error('SecurityError');
    return { socket: { close() {} }, ready: Promise.resolve() };
  };
  await openLobby(direct.path, open, '/lobby');
  assert.deepEqual(calls, ['wss://ws.playwotm.com/lobby', 'wss://playwotm.com/lobby']);
  const proxied = make({ random: () => 0.99 });
  await assert.rejects(openLobby(proxied.path, () => { throw new Error('SecurityError'); }, '/lobby'), /SecurityError/);
});

test('a hidden tab\'s throttled timers are not a stall: its time counts in full', async () => {
  class SlowThreadSocket {
    constructor() {
      const end = Date.now() + 120;   // late ticks, as a background tab's timers are
      while (Date.now() < end);
      setTimeout(() => this.onopen?.({}), 5);
    }
    close() {}
  }
  globalThis.document = { hidden: true };
  try {
    const path = new ServerPath({ location: PROD, WebSocketCtor: SlowThreadSocket, fetchFn: trace('DE'), storage: memoryStorage(), random: () => 0, timeoutMs: 30 });
    await path.ready();
    assert.equal(path.fellBack, true);
  } finally {
    delete globalThis.document;
  }
});

test('the country request is aborted when it takes too long', async () => {
  let signal;
  const fetchFn = (url, init) => { signal = init.signal; return new Promise(() => {}); };
  const { path } = make({ fetchFn, timeoutMs: 30 });
  await path.ready();
  assert.equal(signal.aborted, true);
  assert.equal(path.hello().country, '');
});

test('the country read ends at once when it is aborted, even if the fetch ignores the signal', async () => {
  const { path } = make({ fetchFn: () => new Promise(() => {}), timeoutMs: 5000 });
  const controller = new AbortController();
  const read = path.readCountry(controller);
  controller.abort();
  const t0 = Date.now();
  assert.equal(await read, '');
  assert.ok(Date.now() - t0 < 1000);
});

// ---- the game's match socket: its own open timeout and one retry on the other path (MatchSocket) ----

// WebSockets the test opens, errors or closes by hand (`opened`, `failed`), recording what the page did with them
function manualSockets() {
  const made = [];
  class ManualWebSocket {
    constructor(url) {
      this.url = url;
      this.sent = [];
      this.closed = false;
      this.readyState = 0;
      made.push(this);
    }
    opened() { this.readyState = 1; this.onopen?.({}); }
    failed() { this.readyState = 3; this.onerror?.({}); this.onclose?.({ code: 1006, wasClean: false }); }
    send(data) { this.sent.push(data); }
    close() { this.closed = true; this.readyState = 3; }
  }
  return { ManualWebSocket, made };
}
const settle = (ms) => new Promise((r) => setTimeout(r, ms));
async function until(cond, ms = 2000) {
  for (const end = Date.now() + ms; !cond() && Date.now() < end;) await settle(2);
}

function matchSocket({ alternate = 'wss://playwotm.com/match', timeoutMs = 40 } = {}) {
  const s = manualSockets();
  const lines = [], fellBack = [];
  const ws = openMatchSocket('wss://ws.playwotm.com/match', { alternate, WebSocketCtor: s.ManualWebSocket, timeoutMs, log: (t) => lines.push(t),
    onFellBack: (url) => fellBack.push(url) });
  const events = [];
  ws.onopen = () => events.push('open');
  ws.onmessage = (e) => events.push(`message ${e.data}`);
  ws.onclose = (e) => events.push(`close ${e.code}`);
  ws.onerror = () => events.push('error');
  return { ws, made: s.made, lines, fellBack, events };
}

test('MatchSocket: a first socket that opens in time is the socket, as before: no second one, its events and sends go straight through', async () => {
  const m = matchSocket();
  m.ws.binaryType = 'arraybuffer';
  assert.equal(m.made.length, 1);
  assert.equal(m.made[0].url, 'wss://ws.playwotm.com/match');
  assert.equal(m.made[0].binaryType, 'arraybuffer');
  assert.equal(m.ws.readyState, 0);
  m.made[0].opened();
  assert.equal(m.ws.readyState, 1);
  m.ws.send('join');
  m.made[0].onmessage({ data: 'welcome' });
  await settle(120);   // well past the timeout: nothing more happens to an open socket
  assert.equal(m.made.length, 1);
  assert.deepEqual(m.made[0].sent, ['join']);
  m.made[0].onclose({ code: 1000, wasClean: true });
  assert.deepEqual(m.events, ['open', 'message welcome', 'close 1000']);
  assert.deepEqual(m.fellBack, []);
  assert.match(m.lines[0], /^\[net\] match connection: trying wss:\/\/ws\.playwotm\.com\/match \(1 of 2\)$/);
  assert.match(m.lines[1], /^\[net\] match connection: open on wss:\/\/ws\.playwotm\.com\/match after \d+ ms$/);
});

test('MatchSocket: a first socket that does not open within the timeout is dropped and the other path is tried once', async () => {
  const m = matchSocket();
  await until(() => m.made.length === 2);
  assert.equal(m.made.length, 2);
  assert.equal(m.made[0].closed, true);
  assert.equal(m.made[1].url, 'wss://playwotm.com/match');
  m.made[0].onopen?.({});   // a late open of the dropped socket is nobody's
  assert.deepEqual(m.events, []);
  m.made[1].opened();
  assert.deepEqual(m.events, ['open']);
  m.ws.send('join');
  assert.deepEqual(m.made[0].sent, []);   // the Join only ever goes on the socket that opened: one member, one seat
  assert.deepEqual(m.made[1].sent, ['join']);
  assert.deepEqual(m.fellBack, ['wss://playwotm.com/match']);
  assert.ok(m.lines.some((l) => /^\[net\] match connection: wss:\/\/ws\.playwotm\.com\/match did not open within \d+ ms; trying wss:\/\/playwotm\.com\/match \(2 of 2\)$/.test(l)), m.lines.join('\n'));
  assert.ok(m.lines.some((l) => /^\[net\] match connection: open on wss:\/\/playwotm\.com\/match after \d+ ms$/.test(l)));
});

test('MatchSocket: a first socket that fails at once goes to the other path at once, without waiting for the timeout', async () => {
  const m = matchSocket({ timeoutMs: 5000 });
  m.made[0].failed();
  assert.equal(m.made.length, 2);
  assert.deepEqual(m.events, []);   // the game does not hear about the first path
  m.made[1].opened();
  assert.deepEqual(m.events, ['open']);
  assert.ok(m.lines.some((l) => /did not open \(closed\); trying wss:\/\/playwotm\.com\/match \(2 of 2\)$/.test(l)), m.lines.join('\n'));
});

test('MatchSocket: when the other path does not open either the game hears one close, in its own timeout, instead of waiting for the server to give up', async () => {
  const m = matchSocket();
  await settle(250);
  assert.equal(m.made.length, 2);
  assert.equal(m.made[1].closed, true);
  assert.deepEqual(m.events, ['error', 'close 1006']);   // as a WebSocket that fails: an error, then its close
  assert.equal(m.ws.readyState, 3);
  assert.ok(m.lines.some((l) => /^\[net\] match connection: wss:\/\/playwotm\.com\/match did not open within \d+ ms; no path left$/.test(l)), m.lines.join('\n'));
});

test('MatchSocket: with no other path the one socket is left as it was, with no timeout of its own', async () => {
  const m = matchSocket({ alternate: '' });
  await settle(150);
  assert.equal(m.made.length, 1);
  assert.equal(m.made[0].closed, false);
  assert.deepEqual(m.events, []);
  m.made[0].opened();
  assert.deepEqual(m.events, ['open']);
});

test('MatchSocket: the game closing the socket while the first path is still trying ends it: no retry afterwards', async () => {
  const m = matchSocket();
  m.ws.close();
  await settle(120);
  assert.equal(m.made.length, 1);
  assert.equal(m.made[0].closed, true);
  assert.deepEqual(m.events, []);
});

test('ServerPath.alternate: the same path on the other host, or nothing when the page has one host only', () => {
  const both = new ServerPath({ location: { ...PROD, search: '?path=direct' }, WebSocketCtor: class {}, fetchFn: trace('DE'), storage: memoryStorage() });
  assert.equal(both.alternate('wss://ws.playwotm.com/match'), 'wss://playwotm.com/match');
  assert.equal(both.alternate('wss://playwotm.com/match'), 'wss://ws.playwotm.com/match');
  assert.equal(both.alternate('wss://elsewhere.example/match'), '');
  const local = new ServerPath({ location: { protocol: 'http:', hostname: 'localhost', host: 'localhost:8080', search: '' }, WebSocketCtor: class {},
    fetchFn: trace('DE'), storage: memoryStorage() });
  assert.equal(local.alternate('ws://localhost:8080/match'), '');
});

test('MatchSocket: a second socket that cannot even be made ends it at once, with the reason, instead of leaving the game to wait', async () => {
  const made = [];
  class Picky {
    constructor(url) {
      if (url.startsWith('wss://playwotm.com')) throw new Error('blocked by the page');
      this.url = url;
      made.push(this);
    }
    close() { this.closed = true; }
  }
  const lines = [], events = [];
  const ws = openMatchSocket('wss://ws.playwotm.com/match', { alternate: 'wss://playwotm.com/match', WebSocketCtor: Picky, timeoutMs: 40,
    log: (t) => lines.push(t) });
  ws.onerror = () => events.push('error');
  ws.onclose = (e) => events.push(`close ${e.code}`);
  await until(() => events.length === 2, 1000);
  assert.deepEqual(events, ['error', 'close 1006']);   // in the timer's turn, not the server's 90 s
  assert.equal(ws.readyState, 3);
  assert.ok(lines.some((l) => /^\[net\] match connection: wss:\/\/playwotm\.com\/match could not be made \(blocked by the page\); no path left$/.test(l)), lines.join('\n'));
});

test('MatchSocket: when no socket can be made at all the game still hears its close, once it has set its handlers', async () => {
  class Never { constructor() { throw new Error('no sockets here'); } }
  const events = [];
  const ws = openMatchSocket('wss://ws.playwotm.com/match', { alternate: 'wss://playwotm.com/match', WebSocketCtor: Never, timeoutMs: 40 });
  ws.onclose = (e) => events.push(`close ${e.code}`);   // set right after, as wotm_net_transport_web.cpp does
  await settle(10);
  assert.deepEqual(events, ['close 1006']);
});

// ABOUTME: Tests for the accounts service over real HTTP on a free port: Google's form POST (CSRF double submit, a token signed by a key made
// ABOUTME: here), the dev identity, sessions, saves with versions, delete-my-data, CSRF header, size caps, rate limits and no-store answers.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { generateKeyPairSync, createSign } from 'node:crypto';
import { mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { connect } from 'node:net';
import { Store } from './store.mjs';
import { createAccountsServer } from './server.mjs';

const CLIENT = 'test-client.apps.googleusercontent.com';
const { publicKey, privateKey } = generateKeyPairSync('rsa', { modulusLength: 2048 });
const KEYS = { keys: [{ ...publicKey.export({ format: 'jwk' }), kid: 'k1', alg: 'RS256' }] };
const HASH = 'c'.repeat(64);
const ZIP = new Uint8Array([0x50, 0x4b, 0x03, 0x04, 1, 2, 3, 4]);

const b64url = (v) => Buffer.from(JSON.stringify(v)).toString('base64url');
function idToken(over = {}) {
  const now = Math.floor(Date.now() / 1000);
  const head = b64url({ alg: 'RS256', kid: 'k1' });
  const body = b64url({ iss: 'accounts.google.com', aud: CLIENT, sub: 'g-1', email: 'ana@example.com', email_verified: true, exp: now + 600, ...over });
  return `${head}.${body}.${createSign('RSA-SHA256').update(`${head}.${body}`).sign(privateKey).toString('base64url')}`;
}

async function start(t, opts = {}) {
  const dir = mkdtempSync(join(tmpdir(), 'wl-accounts-http-'));
  const store = new Store(dir, opts.storeNow ? { now: opts.storeNow } : {});
  const server = createAccountsServer({ store, keys: { get: async () => KEYS }, clientId: CLIENT, ...opts });
  await new Promise((r) => server.listen(0, '127.0.0.1', r));
  t.after(() => { server.close(); rmSync(dir, { recursive: true, force: true }); });
  const base = `http://127.0.0.1:${server.address().port}`;
  const call = (path, init = {}) => fetch(base + path, { redirect: 'manual', ...init });
  return { base, call, store };
}

const cookieOf = (res) => /wl_account=([^;]*)/.exec(res.headers.get('set-cookie') ?? '')?.[1];
const authed = (token, headers = {}) => ({ cookie: `wl_account=${token}`, 'x-wotlane': '1', ...headers });

async function googleSignIn(call, { jwt = idToken(), csrf = 'abc123', cookieCsrf = csrf, ip } = {}) {
  return call('/api/auth/google', {
    method: 'POST',
    headers: { 'content-type': 'application/x-www-form-urlencoded', cookie: `g_csrf_token=${cookieCsrf}`, ...(ip ? { 'cf-connecting-ip': ip } : {}) },
    body: new URLSearchParams({ credential: jwt, g_csrf_token: csrf }).toString(),
  });
}

async function devSignIn(call, email = 'dev@example.com') {
  const res = await call('/api/auth/dev', { method: 'POST', headers: { 'content-type': 'application/json', 'x-wotlane': '1' }, body: JSON.stringify({ email }) });
  assert.equal(res.status, 204);
  return cookieOf(res);
}

test('config: the client id, or 404 when sign-in is off', async (t) => {
  const { call } = await start(t);
  const res = await call('/api/config');
  assert.deepEqual(await res.json(), { google_client_id: CLIENT, dev_identity: false });
  assert.equal(res.headers.get('cache-control'), 'no-store');
  const off = await start(t, { clientId: null });
  assert.equal((await off.call('/api/config')).status, 404);
});

test("Google's form POST with a good token and matching CSRF cookie signs in and goes back to the page", async (t) => {
  const { call } = await start(t);
  const res = await googleSignIn(call);
  assert.equal(res.status, 303);
  assert.equal(res.headers.get('location'), '/');
  const cookie = res.headers.get('set-cookie');
  assert.match(cookie, /HttpOnly/);
  assert.match(cookie, /Secure/);
  assert.match(cookie, /SameSite=Lax/);
  assert.match(cookie, /Path=\/api/);
  const me = await call('/api/me', { headers: authed(cookieOf(res)) });
  assert.deepEqual(await me.json(), { email: 'ana@example.com', saves: null });
});

test("Google's form POST is refused without the CSRF double submit or with a bad token, and no session is made", async (t) => {
  const { call } = await start(t);
  for (const r of [
    await googleSignIn(call, { cookieCsrf: 'other' }),
    await googleSignIn(call, { csrf: '' , cookieCsrf: '' }),
    await googleSignIn(call, { jwt: idToken({ aud: 'not-us' }) }),
    await googleSignIn(call, { jwt: idToken({ exp: 1 }) }),
  ]) {
    assert.equal(r.status, 303);
    assert.match(r.headers.get('location'), /^\/api\/signin\?error=/);
    assert.equal(cookieOf(r), undefined);
  }
});

test("the sign-in page carries Google's button for this client, posting to the origin's /api/auth/google, and the privacy text", async (t) => {
  const { call } = await start(t, { origin: 'https://playwotm.com' });
  const res = await call('/api/signin');
  assert.equal(res.status, 200);
  assert.match(res.headers.get('content-type'), /text\/html/);
  const html = await res.text();
  assert.match(html, /<script src="https:\/\/accounts\.google\.com\/gsi\/client" async><\/script>/);
  assert.match(html, new RegExp(`data-client_id="${CLIENT.replace(/\./g, '\\.')}"`));
  assert.match(html, /data-ux_mode="redirect"/);
  assert.match(html, /data-login_uri="https:\/\/playwotm\.com\/api\/auth\/google"/);
  assert.match(html, /id="privacy"/);
  assert.doesNotMatch(html, /id="devEmail"/);
});

test('the sign-in page names the reason a sign-in was refused, from a fixed list only', async (t) => {
  const { call } = await start(t);
  assert.match(await (await call('/api/signin?error=busy')).text(), /Too many sign-ins/);
  assert.match(await (await call('/api/signin?error=csrf')).text(), /try again/i);
  const odd = await (await call('/api/signin?error=%3Cscript%3E')).text();
  assert.doesNotMatch(odd, /<script>/);
});

test('with only the dev identity the sign-in page has an email box and no Google script', async (t) => {
  const { call } = await start(t, { clientId: null, devIdentity: true });
  const html = await (await call('/api/signin')).text();
  assert.match(html, /id="devEmail"/);
  assert.doesNotMatch(html, /accounts\.google\.com/);
});

test('the dev identity exists only when the service is started with it', async (t) => {
  const { call } = await start(t);
  const res = await call('/api/auth/dev', { method: 'POST', headers: { 'content-type': 'application/json', 'x-wotlane': '1' }, body: '{"email":"a@b.c"}' });
  assert.equal(res.status, 404);
  const dev = await start(t, { devIdentity: true });
  assert.equal((await (await dev.call('/api/config')).json()).dev_identity, true);
  const proxied = await dev.call('/api/auth/dev', { method: 'POST', headers: { 'content-type': 'application/json', 'x-wotlane': '1', 'cf-connecting-ip': '203.0.113.9' }, body: '{"email":"a@b.c"}' });
  assert.equal(proxied.status, 404, 'a request through the public proxy never reaches the dev identity');
  const token = await devSignIn(dev.call, 'x@example.com');
  assert.equal((await (await dev.call('/api/me', { headers: authed(token) })).json()).email, 'x@example.com');
});

test('without a session /api/me and the saves answer 401', async (t) => {
  const { call } = await start(t);
  assert.equal((await call('/api/me')).status, 401);
  assert.equal((await call('/api/saves')).status, 401);
  assert.equal((await call('/api/me', { headers: authed('y'.repeat(43)) })).status, 401);
});

test('saves: upload, read back, then an upload from a stale version gets 412 with the server version', async (t) => {
  const { call } = await start(t, { devIdentity: true });
  const token = await devSignIn(call);
  assert.equal((await call('/api/saves', { headers: authed(token) })).status, 404);
  const put = (headers, body = ZIP) => call('/api/saves', { method: 'PUT', headers: authed(token, { 'x-saves-hash': HASH, ...headers }), body });
  const first = await put({ 'if-none-match': '*' });
  assert.equal(first.status, 200);
  assert.equal((await first.json()).version, 1);
  const got = await call('/api/saves', { headers: authed(token) });
  assert.equal(got.headers.get('etag'), '"1"');
  assert.deepEqual(new Uint8Array(await got.arrayBuffer()), ZIP);
  assert.equal((await put({ 'if-match': '"1"' })).status, 200);
  const stale = await put({ 'if-match': '"1"' });
  assert.equal(stale.status, 412);
  assert.equal((await stale.json()).version, 2);
  assert.equal((await put({ 'if-none-match': '*' })).status, 412);
  const me = await (await call('/api/me', { headers: authed(token) })).json();
  assert.equal(me.saves.version, 2);
  assert.equal(me.saves.hash, HASH);
  assert.equal(me.saves.size, ZIP.length);
});

test('an upload without a version condition, a hash, or a zip body is refused', async (t) => {
  const { call } = await start(t, { devIdentity: true });
  const token = await devSignIn(call);
  const put = (headers, body = ZIP) => call('/api/saves', { method: 'PUT', headers: authed(token, headers), body });
  assert.equal((await put({ 'x-saves-hash': HASH })).status, 428);
  assert.equal((await put({ 'if-none-match': '*' })).status, 400);
  assert.equal((await put({ 'if-none-match': '*', 'x-saves-hash': 'nothex' })).status, 400);
  assert.equal((await put({ 'if-none-match': '*', 'x-saves-hash': HASH }, new Uint8Array([1, 2, 3, 4]))).status, 400);
  assert.equal((await put({ 'if-none-match': '*', 'x-saves-hash': HASH }, new Uint8Array(0))).status, 400);
});

test('an upload over the size cap is refused with 413 and nothing is kept', async (t) => {
  const { call } = await start(t, { devIdentity: true, maxSaves: 1024 });
  const token = await devSignIn(call);
  const big = new Uint8Array(2048);
  big.set(ZIP);
  const res = await call('/api/saves', { method: 'PUT', headers: authed(token, { 'x-saves-hash': HASH, 'if-none-match': '*' }), body: big });
  assert.equal(res.status, 413);
  assert.equal((await (await call('/api/me', { headers: authed(token) })).json()).saves, null);
});

test('past the disk cap uploads are refused with 507', async (t) => {
  const { call } = await start(t, { devIdentity: true, maxTotal: 10 });
  const token = await devSignIn(call);
  const put = (headers) => call('/api/saves', { method: 'PUT', headers: authed(token, { 'x-saves-hash': HASH, ...headers }), body: ZIP });
  assert.equal((await put({ 'if-none-match': '*' })).status, 200);
  assert.equal((await put({ 'if-match': '"1"' })).status, 507);
});

test('requests that change something need the X-Wotlane header (a cross-site form cannot send it)', async (t) => {
  const { call } = await start(t, { devIdentity: true });
  const token = await devSignIn(call);
  const cookie = { cookie: `wl_account=${token}` };
  assert.equal((await call('/api/saves', { method: 'PUT', headers: { ...cookie, 'x-saves-hash': HASH, 'if-none-match': '*' }, body: ZIP })).status, 403);
  assert.equal((await call('/api/me', { method: 'DELETE', headers: cookie })).status, 403);
  assert.equal((await call('/api/auth/logout', { method: 'POST', headers: cookie })).status, 403);
  assert.equal((await call('/api/auth/dev', { method: 'POST', headers: { 'content-type': 'application/json' }, body: '{"email":"a@b.c"}' })).status, 403);
  assert.equal((await call('/api/me', { headers: cookie })).status, 200);
});

test('sign out ends only this session; delete my data removes the account and every session', async (t) => {
  const { call } = await start(t, { devIdentity: true });
  const a = await devSignIn(call);
  const b = await devSignIn(call);
  await call('/api/saves', { method: 'PUT', headers: authed(a, { 'x-saves-hash': HASH, 'if-none-match': '*' }), body: ZIP });
  const out = await call('/api/auth/logout', { method: 'POST', headers: authed(a) });
  assert.equal(out.status, 204);
  assert.match(out.headers.get('set-cookie'), /wl_account=;.*Max-Age=0/);
  assert.equal((await call('/api/me', { headers: authed(a) })).status, 401);
  assert.equal((await call('/api/me', { headers: authed(b) })).status, 200);
  const c = await devSignIn(call);
  assert.equal((await call('/api/me', { method: 'DELETE', headers: authed(c) })).status, 204);
  assert.equal((await call('/api/me', { headers: authed(b) })).status, 401);
  const again = await devSignIn(call);
  assert.equal((await (await call('/api/me', { headers: authed(again) })).json()).saves, null);
});

test('sign-ins from one address are rate limited; another address is not held back', async (t) => {
  const { call } = await start(t, { signInsPerMinute: 3 });
  for (let i = 0; i < 3; i++) assert.equal((await googleSignIn(call, { ip: '203.0.113.5' })).status, 303);
  const limited = await googleSignIn(call, { ip: '203.0.113.5' });
  assert.equal(limited.status, 303);
  assert.match(limited.headers.get('location'), /error=busy/);
  assert.equal(cookieOf(limited), undefined);
  assert.ok(cookieOf(await googleSignIn(call, { ip: '203.0.113.6' })));
});

test('new accounts from one address are capped per day; signing in to an existing one still works', async (t) => {
  const { call } = await start(t, { newAccountsPerDay: 2 });
  const ip = '198.51.100.7';
  assert.ok(cookieOf(await googleSignIn(call, { ip, jwt: idToken({ sub: 'n1' }) })));
  assert.ok(cookieOf(await googleSignIn(call, { ip, jwt: idToken({ sub: 'n2' }) })));
  assert.equal(cookieOf(await googleSignIn(call, { ip, jwt: idToken({ sub: 'n3' }) })), undefined);
  assert.ok(cookieOf(await googleSignIn(call, { ip, jwt: idToken({ sub: 'n1' }) })));
});

test('uploads per account are rate limited', async (t) => {
  const { call } = await start(t, { devIdentity: true, uploadsPerHour: 2 });
  const token = await devSignIn(call);
  const put = (headers) => call('/api/saves', { method: 'PUT', headers: authed(token, { 'x-saves-hash': HASH, ...headers }), body: ZIP });
  assert.equal((await put({ 'if-none-match': '*' })).status, 200);
  assert.equal((await put({ 'if-match': '"1"' })).status, 200);
  assert.equal((await put({ 'if-match': '"2"' })).status, 429);
});

test('unknown paths and methods answer 404 or 405, all with no-store', async (t) => {
  const { call } = await start(t);
  const nope = await call('/api/nothing');
  assert.equal(nope.status, 404);
  assert.equal(nope.headers.get('cache-control'), 'no-store');
  assert.equal((await call('/api/config', { method: 'POST', headers: { 'x-wotlane': '1' } })).status, 405);
});

test('a request line the URL parser refuses gets 400 and the service keeps running', async (t) => {
  const { base, call } = await start(t);
  const { port } = new URL(base);
  const answer = await new Promise((resolve, reject) => {
    const s = connect(Number(port), '127.0.0.1', () => s.write('GET // HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n'));
    let out = '';
    s.on('data', (d) => { out += d; });
    s.on('end', () => resolve(out));
    s.on('error', reject);
  });
  assert.match(answer, /^HTTP\/1\.1 400/);
  assert.equal((await call('/api/config')).status, 200);
});

test('a session renewed on use sends a fresh cookie with it', async (t) => {
  let clock = Date.now();
  const { call } = await start(t, { devIdentity: true, storeNow: () => clock });
  const token = await devSignIn(call);
  assert.equal((await call('/api/me', { headers: authed(token) })).headers.get('set-cookie'), null);
  clock += 86400_000 + 1000;
  const renewed = await call('/api/me', { headers: authed(token) });
  assert.equal(renewed.status, 200);
  assert.match(renewed.headers.get('set-cookie'), new RegExp(`wl_account=${token};.*Max-Age=2592000`));
});

test('the client address comes from CF-Connecting-IP only when it is an address; anything else counts as the peer', async (t) => {
  const { call } = await start(t, { signInsPerMinute: 2 });
  assert.ok(cookieOf(await googleSignIn(call, { ip: 'not-an-ip' })));
  assert.ok(cookieOf(await googleSignIn(call, { ip: 'also not one' })));
  assert.equal(cookieOf(await googleSignIn(call)), undefined, 'both junk values were the peer, 127.0.0.1, whose limit is now spent');
  assert.ok(cookieOf(await googleSignIn(call, { ip: '2001:db8::1' })));
});

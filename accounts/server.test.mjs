// ABOUTME: Tests for the accounts service over real HTTP on a free port: Google's form POST (CSRF double submit, nonce, a token signed by a key
// ABOUTME: made here), the dev identity, sessions, saves with versions, delete-my-data, CSRF header, caps, rate limits, timeouts and headers.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { generateKeyPairSync, createSign } from 'node:crypto';
import { mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { connect } from 'node:net';
import { Store } from './store.mjs';
import { createAccountsServer, RateLimit } from './server.mjs';

const CLIENT = 'test-client.apps.googleusercontent.com';
const { publicKey, privateKey } = generateKeyPairSync('rsa', { modulusLength: 2048 });
const KEYS = { keys: [{ ...publicKey.export({ format: 'jwk' }), kid: 'k1', alg: 'RS256' }] };
const HASH = 'c'.repeat(64);
const NONCE = 'n'.repeat(43);
const ZIP = new Uint8Array([0x50, 0x4b, 0x03, 0x04, 1, 2, 3, 4]);

const b64url = (v) => Buffer.from(JSON.stringify(v)).toString('base64url');
function idToken(over = {}) {
  const now = Math.floor(Date.now() / 1000);
  const head = b64url({ alg: 'RS256', kid: 'k1' });
  const body = b64url({ iss: 'accounts.google.com', aud: CLIENT, sub: 'g-1', email: 'ana@example.com', email_verified: true, exp: now + 600, nonce: NONCE, ...over });
  return `${head}.${body}.${createSign('RSA-SHA256').update(`${head}.${body}`).sign(privateKey).toString('base64url')}`;
}

async function start(t, opts = {}) {
  const dir = mkdtempSync(join(tmpdir(), 'wl-accounts-http-'));
  const store = new Store(dir, opts.storeNow ? { now: opts.storeNow } : {});
  const server = createAccountsServer({ store, keys: { get: async () => KEYS }, clientId: CLIENT, ...opts });
  await new Promise((r) => server.listen(0, '127.0.0.1', r));
  t.after(() => { server.closeAllConnections(); server.close(); rmSync(dir, { recursive: true, force: true }); });
  const base = `http://127.0.0.1:${server.address().port}`;
  const call = (path, init = {}) => fetch(base + path, { redirect: 'manual', ...init });
  return { base, call, store, server };
}

const cookieOf = (res) => /__Host-wl_account=([^;]*)/.exec(res.headers.get('set-cookie') ?? '')?.[1];
const authed = (token, headers = {}) => ({ cookie: `__Host-wl_account=${token}`, 'x-wotlane': '1', ...headers });

async function googleSignIn(call, { jwt = idToken(), csrf = 'abc123', cookieCsrf = csrf, nonce = NONCE, cookie = '', ip } = {}) {
  const jar = [`g_csrf_token=${cookieCsrf}`, ...(nonce ? [`__Host-wl_nonce=${nonce}`] : []), ...(cookie ? [cookie] : [])].join('; ');
  return call('/api/auth/google', {
    method: 'POST',
    headers: { 'content-type': 'application/x-www-form-urlencoded', cookie: jar, ...(ip ? { 'cf-connecting-ip': ip } : {}) },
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
  assert.match(cookie, /Path=\/;/);
  const me = await call('/api/me', { headers: authed(cookieOf(res)) });
  assert.deepEqual(await me.json(), { email: 'ana@example.com', saves: null, deleted: null });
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

test("deleting the saves needs the version it deletes; versions keep counting, so a browser that saw an old one cannot match a new one", async (t) => {
  const { call, store } = await start(t, { devIdentity: true });
  const token = await devSignIn(call);
  const put = (headers) => call('/api/saves', { method: 'PUT', headers: authed(token, { 'x-saves-hash': HASH, ...headers }), body: ZIP });
  const del = (headers) => call('/api/saves', { method: 'DELETE', headers: authed(token, headers) });
  assert.equal((await del({ 'if-match': '"1"' })).status, 412, 'deleted saves that were never there');
  assert.equal((await put({ 'if-none-match': '*' })).status, 200);
  assert.equal((await put({ 'if-match': '"1"' })).status, 200);
  assert.equal((await del({})).status, 428);
  const stale = await del({ 'if-match': '"1"' });
  assert.equal(stale.status, 412);
  assert.equal((await stale.json()).version, 2);
  assert.equal((await call('/api/saves', { method: 'DELETE', headers: { cookie: `__Host-wl_account=${token}`, 'if-match': '"2"' } })).status, 403);
  assert.equal((await del({ 'if-match': '"2"' })).status, 204);
  const gone = await (await call('/api/me', { headers: authed(token) })).json();
  assert.equal(gone.saves, null);
  assert.equal(gone.deleted, 3, '/api/me does not say at which version the saves were deleted');
  assert.equal((await call('/api/saves', { headers: authed(token) })).status, 404);
  assert.equal(await store.savesBytes(), 0);
  const behind = await put({ 'if-match': '"2"' });
  assert.equal(behind.status, 412, 'a browser that saw version 2 replaced the deletion');
  assert.equal((await behind.json()).version, null);
  const again = await put({ 'if-none-match': '*' });
  assert.equal(again.status, 200);
  assert.equal((await again.json()).version, 4);
  assert.equal((await (await call('/api/me', { headers: authed(token) })).json()).deleted, null);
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
  const cookie = { cookie: `__Host-wl_account=${token}` };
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
  assert.match(out.headers.get('set-cookie'), /__Host-wl_account=;.*Max-Age=0/);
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

test('deletions of the saves count with the uploads against the same rate limit', async (t) => {
  const { call } = await start(t, { devIdentity: true, uploadsPerHour: 2 });
  const token = await devSignIn(call);
  const put = (headers) => call('/api/saves', { method: 'PUT', headers: authed(token, { 'x-saves-hash': HASH, ...headers }), body: ZIP });
  assert.equal((await put({ 'if-none-match': '*' })).status, 200);
  assert.equal((await call('/api/saves', { method: 'DELETE', headers: authed(token, { 'if-match': '"1"' }) })).status, 204);
  assert.equal((await put({ 'if-none-match': '*' })).status, 429);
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
  assert.match(renewed.headers.get('set-cookie'), new RegExp(`__Host-wl_account=${token};.*Max-Age=2592000`));
});

test('the client address comes from CF-Connecting-IP only when it is an address; anything else counts as the peer', async (t) => {
  const { call } = await start(t, { signInsPerMinute: 2 });
  assert.ok(cookieOf(await googleSignIn(call, { ip: 'not-an-ip' })));
  assert.ok(cookieOf(await googleSignIn(call, { ip: 'also not one' })));
  assert.equal(cookieOf(await googleSignIn(call)), undefined, 'both junk values were the peer, 127.0.0.1, whose limit is now spent');
  assert.ok(cookieOf(await googleSignIn(call, { ip: '2001:db8::1' })));
});

test("the sign-in page asks Google for a nonce it keeps in a cookie no other site or subdomain can set", async (t) => {
  const { call } = await start(t);
  const res = await call('/api/signin');
  const set = res.headers.get('set-cookie');
  const nonce = /__Host-wl_nonce=([A-Za-z0-9_-]{43});/.exec(set)?.[1];
  assert.ok(nonce, set);
  assert.match(set, /HttpOnly/);
  assert.match(set, /Secure/);
  assert.match(set, /SameSite=None/, "Google's form POST comes from accounts.google.com: a Lax cookie would not come with it");
  assert.match(set, /Path=\/;/);
  assert.doesNotMatch(set, /Domain=/i);
  assert.match(await res.text(), new RegExp(`data-nonce="${nonce}"`));
  const again = /__Host-wl_nonce=([^;]*)/.exec((await call('/api/signin')).headers.get('set-cookie'))[1];
  assert.notEqual(again, nonce, 'a new nonce for each page');
});

test("Google's form POST is refused when the token's nonce is not the one in this browser's cookie", async (t) => {
  const { call } = await start(t);
  for (const r of [
    await googleSignIn(call, { nonce: '' }),
    await googleSignIn(call, { nonce: 'm'.repeat(43) }),
    await googleSignIn(call, { jwt: idToken({ nonce: undefined }) }),
  ]) {
    assert.match(r.headers.get('location'), /error=/);
    assert.equal(cookieOf(r), undefined);
  }
});

test('a sign-in uses its nonce once: the cookie is cleared with the new session', async (t) => {
  const { call } = await start(t);
  const res = await googleSignIn(call);
  const set = res.headers.getSetCookie();
  assert.ok(set.some((c) => /^__Host-wl_account=[A-Za-z0-9_-]{43};/.test(c)));
  assert.ok(set.some((c) => /^__Host-wl_nonce=;.*Max-Age=0/.test(c)));
});

test('when a cookie name comes twice the first one counts (a subdomain cannot push a second one in front)', async (t) => {
  const { call } = await start(t, { devIdentity: true });
  const token = await devSignIn(call);
  const other = await devSignIn(call, 'other@example.com');
  const res = await call('/api/me', { headers: { cookie: `__Host-wl_account=${token}; __Host-wl_account=${other}` } });
  assert.equal((await res.json()).email, 'dev@example.com');
  assert.equal((await googleSignIn(call, { cookieCsrf: 'abc123; g_csrf_token=zzz' })).status, 303);
  assert.equal(cookieOf(await googleSignIn(call, { csrf: 'zzz', cookieCsrf: 'abc123; g_csrf_token=zzz' })), undefined);
});

test('a token signed by a key Google published after the keys were fetched gets the keys again once', async (t) => {
  const fresh = generateKeyPairSync('rsa', { modulusLength: 2048 });
  const both = { keys: [...KEYS.keys, { ...fresh.publicKey.export({ format: 'jwk' }), kid: 'k2', alg: 'RS256' }] };
  const asked = [];
  const keys = { get: async ({ fresh: f = false } = {}) => { asked.push(f); return f ? both : KEYS; } };
  const { call } = await start(t, { keys });
  const now = Math.floor(Date.now() / 1000);
  const head = b64url({ alg: 'RS256', kid: 'k2' });
  const body = b64url({ iss: 'accounts.google.com', aud: CLIENT, sub: 'g-2', email: 'k2@example.com', email_verified: true, exp: now + 600, nonce: NONCE });
  const jwt = `${head}.${body}.${createSign('RSA-SHA256').update(`${head}.${body}`).sign(fresh.privateKey).toString('base64url')}`;
  assert.ok(cookieOf(await googleSignIn(call, { jwt })));
  assert.deepEqual(asked, [false, true]);
});

test('the sign-in page cannot be framed, keeps its opener apart, and runs only Google\'s script', async (t) => {
  const { call } = await start(t);
  const res = await call('/api/signin');
  const csp = res.headers.get('content-security-policy');
  assert.match(csp, /frame-ancestors 'none'/);
  assert.match(csp, /default-src 'none'/);
  assert.match(csp, /script-src https:\/\/accounts\.google\.com\/gsi\/client(;|$)/);
  assert.match(csp, /form-action 'self'/);
  assert.match(csp, /base-uri 'none'/);
  assert.equal(res.headers.get('x-frame-options'), 'DENY');
  assert.equal(res.headers.get('cross-origin-opener-policy'), 'same-origin-allow-popups');
  assert.equal(res.headers.get('referrer-policy'), 'strict-origin-when-cross-origin');
  assert.equal(res.headers.get('x-content-type-options'), 'nosniff');
  const dev = await start(t, { clientId: null, devIdentity: true });
  const devCsp = (await dev.call('/api/signin')).headers.get('content-security-policy');
  assert.match(devCsp, /script-src 'unsafe-inline'/, 'the dev email box is an inline script');
  assert.match(devCsp, /connect-src 'self'/);
});

test('signing in again from a browser that has a session ends that session', async (t) => {
  const { call } = await start(t, { devIdentity: true });
  const first = await devSignIn(call);
  const res = await call('/api/auth/dev', { method: 'POST', headers: { 'content-type': 'application/json', 'x-wotlane': '1', cookie: `__Host-wl_account=${first}` }, body: '{"email":"dev@example.com"}' });
  assert.equal(res.status, 204);
  assert.equal((await call('/api/me', { headers: authed(first) })).status, 401);
  assert.equal((await call('/api/me', { headers: authed(cookieOf(res)) })).status, 200);
});

test('sign out everywhere ends every session of the account and keeps its saves', async (t) => {
  const { call } = await start(t, { devIdentity: true });
  const a = await devSignIn(call);
  const b = await devSignIn(call);
  const other = await devSignIn(call, 'other@example.com');
  await call('/api/saves', { method: 'PUT', headers: authed(a, { 'x-saves-hash': HASH, 'if-none-match': '*' }), body: ZIP });
  assert.equal((await call('/api/auth/logout-everywhere', { method: 'POST', headers: { cookie: `__Host-wl_account=${a}` } })).status, 403);
  const out = await call('/api/auth/logout-everywhere', { method: 'POST', headers: authed(a) });
  assert.equal(out.status, 204);
  assert.match(out.headers.get('set-cookie'), /__Host-wl_account=;.*Max-Age=0/);
  assert.equal((await call('/api/me', { headers: authed(a) })).status, 401);
  assert.equal((await call('/api/me', { headers: authed(b) })).status, 401);
  assert.equal((await call('/api/me', { headers: authed(other) })).status, 200);
  const again = await devSignIn(call);
  assert.equal((await (await call('/api/me', { headers: authed(again) })).json()).saves.version, 1);
  assert.equal((await call('/api/auth/logout-everywhere', { method: 'POST', headers: authed('z'.repeat(43)) })).status, 401);
});

test('a request refused for its missing X-Wotlane header touches no session (no renewal, no cookie)', async (t) => {
  let clock = Date.now();
  const { call } = await start(t, { devIdentity: true, storeNow: () => clock });
  const token = await devSignIn(call);
  clock += 86400_000 + 1000;
  for (const [method, path] of [['DELETE', '/api/me'], ['PUT', '/api/saves']]) {
    const res = await call(path, { method, headers: { cookie: `__Host-wl_account=${token}` }, body: method === 'PUT' ? ZIP : undefined });
    assert.equal(res.status, 403);
    assert.equal(res.headers.get('set-cookie'), null, path);
  }
});

test('the renewed cookie lasts only as long as the session has left', async (t) => {
  let clock = Date.now();
  const { call } = await start(t, { devIdentity: true, storeNow: () => clock });
  const token = await devSignIn(call);
  for (let d = 0; d < 80; d++) {
    clock += 86400_000;
    assert.equal((await call('/api/me', { headers: authed(token) })).status, 200);
  }
  clock += 86400_000;
  const res = await call('/api/me', { headers: authed(token) });
  assert.match(res.headers.get('set-cookie'), /Max-Age=(777600|777599)$/);
});

test('rate limits count an IPv6 /64 as one client, and IPv4 written as IPv6 as itself', async (t) => {
  const { call } = await start(t, { signInsPerMinute: 2 });
  assert.ok(cookieOf(await googleSignIn(call, { ip: '2001:db8:1:2::1' })));
  assert.ok(cookieOf(await googleSignIn(call, { ip: '2001:db8:1:2:ffff:ffff:ffff:fffe' })));
  assert.equal(cookieOf(await googleSignIn(call, { ip: '2001:0db8:0001:0002::9' })), undefined);
  assert.ok(cookieOf(await googleSignIn(call, { ip: '2001:db8:1:3::1' })));
  assert.ok(cookieOf(await googleSignIn(call, { ip: '::ffff:198.51.100.1' })));
  assert.ok(cookieOf(await googleSignIn(call, { ip: '198.51.100.1' })));
  assert.equal(cookieOf(await googleSignIn(call, { ip: '::ffff:c633:6401' })), undefined);
});

test('a flood of addresses never grows a rate limit past its key cap; the newest keys are kept', async (t) => {
  const { call, server } = await start(t, { signInsPerMinute: 1, rateLimitKeys: 4 });
  for (let i = 1; i <= 10; i++) await googleSignIn(call, { ip: `203.0.113.${i}` });
  assert.ok(server.rateLimitKeys() <= 4 * 3);
  assert.equal(cookieOf(await googleSignIn(call, { ip: '203.0.113.10' })), undefined, 'a recent client is still held back');
});

// sends the headers and part of a body, then waits; resolves with the status line once the server answers, if it does
function slowUpload(base, token, { length = 1000, sent = 10 } = {}) {
  const { port } = new URL(base);
  const s = connect(Number(port), '127.0.0.1');
  const answer = new Promise((resolve) => {
    let out = '';
    s.on('data', (d) => { out += d; });
    s.on('close', () => resolve(out.split('\r\n')[0]));
    s.on('error', () => resolve(out.split('\r\n')[0]));
  });
  s.write(`PUT /api/saves HTTP/1.1\r\nHost: x\r\nCookie: __Host-wl_account=${token}\r\nX-Wotlane: 1\r\nX-Saves-Hash: ${HASH}\r\n` +
    `If-None-Match: *\r\nContent-Length: ${length}\r\n\r\n` + 'PK\x03\x04'.padEnd(sent, 'x'));
  return { answer, close: () => s.destroy() };
}

test('one upload at a time per account, and at most maxUploadsInFlight in all', async (t) => {
  const { call, base } = await start(t, { devIdentity: true, maxUploadsInFlight: 1 });
  const a = await devSignIn(call);
  const b = await devSignIn(call, 'b@example.com');
  const slow = slowUpload(base, a);
  t.after(slow.close);
  await new Promise((r) => setTimeout(r, 100));
  const put = (token) => call('/api/saves', { method: 'PUT', headers: authed(token, { 'x-saves-hash': HASH, 'if-none-match': '*' }), body: ZIP });
  assert.equal((await put(a)).status, 429);
  const busy = await put(b);
  assert.equal(busy.status, 503);
  assert.ok(Number(busy.headers.get('retry-after')) > 0);
  slow.close();
  await new Promise((r) => setTimeout(r, 100));
  assert.equal((await put(b)).status, 200, 'a closed upload frees its place');
});

test('a body that stops coming is cut off after the request timeout', async (t) => {
  const { call, base } = await start(t, { devIdentity: true, requestTimeoutMs: 300 });
  const token = await devSignIn(call);
  const slow = slowUpload(base, token);
  t.after(slow.close);
  const started = Date.now();
  const line = await slow.answer;
  assert.match(line, /^HTTP\/1\.1 408/);
  assert.ok(Date.now() - started < 5000);
  assert.equal((await call('/api/saves', { method: 'PUT', headers: authed(token, { 'x-saves-hash': HASH, 'if-none-match': '*' }), body: ZIP })).status, 200);
});

test('a rate limit at its key cap takes a new key in constant time, not a walk of every key', () => {
  const limit = new RateLimit(1, 60_000, () => 1000, 50_000);
  for (let i = 0; i < 50_000; i++) limit.allow(`a${i}`);
  const started = performance.now();
  for (let i = 0; i < 5_000; i++) limit.allow(`b${i}`);
  const ms = performance.now() - started;
  assert.equal(limit.seen.size, 50_000);
  assert.ok(ms < 1000, `5000 new keys at the cap took ${ms.toFixed(0)} ms`);
  assert.equal(limit.allow('b4999'), false, 'the newest keys are still held back');
});

test('a sign-in whose session is ended at once (sign out everywhere elsewhere) answers, not 500', async (t) => {
  const dir = mkdtempSync(join(tmpdir(), 'wl-accounts-race-'));
  t.after(() => rmSync(dir, { recursive: true, force: true }));
  const store = new Store(dir);
  const start = store.startSession.bind(store);
  store.startSession = async (id) => { const token = await start(id); await store.endAllSessions(id); return token; };
  const server = createAccountsServer({ store, keys: { get: async () => KEYS }, clientId: CLIENT, devIdentity: true });
  await new Promise((r) => server.listen(0, '127.0.0.1', r));
  t.after(() => server.close());
  const res = await fetch(`http://127.0.0.1:${server.address().port}/api/auth/dev`,
    { method: 'POST', headers: { 'content-type': 'application/json', 'x-wotlane': '1' }, body: '{"email":"a@b.c"}' });
  assert.equal(res.status, 204);
});

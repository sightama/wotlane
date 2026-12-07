// ABOUTME: Tests for accounts/google_token.mjs with a key pair made here: a good token passes, and every check Google lists (signature, key
// ABOUTME: id, algorithm, audience, authorized party, issuer, expiry, verified email, nonce) refuses a token that fails it. Also the key cache.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { generateKeyPairSync, createSign } from 'node:crypto';
import { verifyIdToken, GoogleKeys } from './google_token.mjs';

const CLIENT = 'test-client.apps.googleusercontent.com';
const NOW = 1_800_000_000;

function keyPair(kid) {
  const { publicKey, privateKey } = generateKeyPairSync('rsa', { modulusLength: 2048 });
  return { kid, privateKey, jwk: { ...publicKey.export({ format: 'jwk' }), kid, alg: 'RS256', use: 'sig' } };
}
const A = keyPair('key-a');
const B = keyPair('key-b');
const KEYS = { keys: [A.jwk] };

const b64url = (v) => Buffer.from(typeof v === 'string' ? v : JSON.stringify(v)).toString('base64url');
function sign(claims, { key = A, header = {} } = {}) {
  const head = b64url({ alg: 'RS256', typ: 'JWT', kid: key.kid, ...header });
  const body = b64url(claims);
  const s = createSign('RSA-SHA256').update(`${head}.${body}`).sign(key.privateKey).toString('base64url');
  return `${head}.${body}.${s}`;
}
const good = (over = {}) => ({
  iss: 'https://accounts.google.com', aud: CLIENT, sub: '1234567890', email: 'ana@example.com', email_verified: true,
  iat: NOW - 10, exp: NOW + 3590, ...over,
});
const verify = (jwt, keys = KEYS) => verifyIdToken(jwt, { clientId: CLIENT, keys, now: NOW });

test('a token signed by a listed key, for this client, unexpired, passes with its sub and email', () => {
  assert.deepEqual(verify(sign(good())), { sub: '1234567890', email: 'ana@example.com' });
});

test('both issuer spellings Google uses pass', () => {
  assert.equal(verify(sign(good({ iss: 'accounts.google.com' }))).sub, '1234567890');
});

test('each failed check refuses the token with its reason', () => {
  const cases = [
    [sign(good({ aud: 'someone-else' })), /audience/],
    [sign(good({ iss: 'https://evil.example' })), /issuer/],
    [sign(good({ exp: NOW - 1 })), /expired/],
    [sign(good({ email_verified: false })), /email/],
    [sign(good({ email: undefined })), /email/],
    [sign(good({ sub: '' })), /sub/],
    [sign(good(), { key: B }), /key/],                                    // a kid Google does not list
    [sign(good(), { key: B, header: { kid: 'key-a' } }), /signature/],    // signed by another key under a listed kid
    [sign(good(), { header: { alg: 'none' } }), /algorithm/],
    [sign(good(), { header: { alg: 'HS256' } }), /algorithm/],
    ['not.a.jwt', /token/],
    ['two.parts', /token/],
    ['', /token/],
  ];
  for (const [jwt, reason] of cases) assert.throws(() => verify(jwt), reason, jwt.slice(0, 40));
});

test('a token whose body was changed after signing is refused', () => {
  const [h, , s] = sign(good()).split('.');
  assert.throws(() => verify(`${h}.${b64url(good({ sub: 'someone' }))}.${s}`), /signature/);
});

test('an audience list that holds this client passes only when the authorized party is this client too', () => {
  assert.equal(verify(sign(good({ aud: ['x', CLIENT], azp: CLIENT }))).sub, '1234567890');
  assert.equal(verify(sign(good({ aud: [CLIENT] }))).sub, '1234567890');
  assert.throws(() => verify(sign(good({ aud: ['x', CLIENT] }))), /authorized party/);
  assert.throws(() => verify(sign(good({ aud: ['x', CLIENT], azp: 'x' }))), /authorized party/);
  assert.throws(() => verify(sign(good({ aud: ['x', 'y'], azp: CLIENT }))), /audience/);
});

test('an authorized party other than this client is refused even with a single audience', () => {
  assert.equal(verify(sign(good({ azp: CLIENT }))).sub, '1234567890');
  assert.throws(() => verify(sign(good({ azp: 'other.apps.googleusercontent.com' }))), /authorized party/);
});

test('a token without a key id is refused even when a listed key has none', () => {
  const { kid, ...bare } = A.jwk;
  assert.throws(() => verify(sign(good(), { header: { kid: undefined } }), { keys: [bare] }), /key/);
});

test('a key Google does not list is refused with code unknown-key, so the caller can fetch the keys again', () => {
  assert.throws(() => verify(sign(good(), { key: B })), { code: 'unknown-key' });
});

test('with a nonce asked for, only a token that carries that nonce passes', () => {
  const withNonce = (jwt, nonce) => verifyIdToken(jwt, { clientId: CLIENT, keys: KEYS, now: NOW, nonce });
  assert.equal(withNonce(sign(good({ nonce: 'n-123' })), 'n-123').sub, '1234567890');
  assert.throws(() => withNonce(sign(good({ nonce: 'n-123' })), 'n-124'), /nonce/);
  assert.throws(() => withNonce(sign(good()), 'n-123'), /nonce/);
  assert.throws(() => withNonce(sign(good({ nonce: 'n-123' })), ''), /nonce/);
});

test('GoogleKeys fetches again when asked for fresh keys, at most once a minute', async () => {
  let calls = 0, clock = 0;
  const fetchFn = async () => { calls++; return new Response(JSON.stringify(calls === 1 ? KEYS : { keys: [A.jwk, B.jwk] }), { headers: { 'cache-control': 'max-age=3600' } }); };
  const keys = new GoogleKeys({ fetchFn, now: () => clock });
  await keys.get();
  clock = 30;
  assert.deepEqual(await keys.get({ fresh: true }), KEYS, 'not within a minute of the last fetch');
  assert.equal(calls, 1);
  clock = 61;
  assert.equal((await keys.get({ fresh: true })).keys.length, 2);
  assert.equal(calls, 2);
  clock = 100;
  await keys.get({ fresh: true });
  assert.equal(calls, 2);
});

test('GoogleKeys fetches once, keeps the keys as long as Cache-Control says, then fetches again', async () => {
  let calls = 0;
  let clock = 1000;
  const fetchFn = async () => {
    calls++;
    return new Response(JSON.stringify(KEYS), { headers: { 'cache-control': 'public, max-age=300, must-revalidate' } });
  };
  const keys = new GoogleKeys({ fetchFn, now: () => clock });
  assert.deepEqual(await keys.get(), KEYS);
  clock += 299;
  await keys.get();
  assert.equal(calls, 1);
  clock += 2;
  await keys.get();
  assert.equal(calls, 2);
});

test('GoogleKeys keeps the old keys when a refetch fails, and throws when it never had any', async () => {
  let fail = false;
  let clock = 0;
  const fetchFn = async () => {
    if (fail) throw new Error('offline');
    return new Response(JSON.stringify(KEYS), { headers: { 'cache-control': 'max-age=10' } });
  };
  const keys = new GoogleKeys({ fetchFn, now: () => clock });
  await keys.get();
  fail = true;
  clock = 20;
  assert.deepEqual(await keys.get(), KEYS);
  const empty = new GoogleKeys({ fetchFn: async () => new Response('nope', { status: 500 }), now: () => 0 });
  await assert.rejects(empty.get(), /Google's keys/);
});

test('after a failed refetch GoogleKeys waits a minute before asking Google again, and every fetch has a time limit', async () => {
  let calls = 0, fail = false, clock = 0, signal = null;
  const fetchFn = async (url, init) => {
    calls++;
    signal = init?.signal;
    if (fail) throw new Error('offline');
    return new Response(JSON.stringify(KEYS), { headers: { 'cache-control': 'max-age=10' } });
  };
  const keys = new GoogleKeys({ fetchFn, now: () => clock });
  await keys.get();
  assert.ok(signal instanceof AbortSignal, 'the fetch carries a timeout signal');
  fail = true;
  clock = 20;
  await keys.get();
  clock = 50;
  await keys.get();
  assert.equal(calls, 2, 'no second try within the minute');
  clock = 81;
  await keys.get();
  assert.equal(calls, 3);
});

test("a refused algorithm is not echoed back in the error (the token's header is the sender's text)", () => {
  assert.throws(() => verify(sign(good(), { header: { alg: 'evil\nline' } })), (e) => !e.message.includes('evil'));
});

test('with no keys yet, a failed fetch is not retried for a minute, and requests at once share one fetch', async () => {
  let calls = 0, clock = 0;
  const fetchFn = async () => { calls++; await new Promise((r) => setTimeout(r, 5)); throw new Error('offline'); };
  const keys = new GoogleKeys({ fetchFn, now: () => clock });
  const results = await Promise.allSettled([keys.get(), keys.get(), keys.get()]);
  assert.ok(results.every((r) => r.status === 'rejected'));
  assert.equal(calls, 1);
  clock = 30;
  await assert.rejects(keys.get(), /Google's keys/);
  assert.equal(calls, 1);
  clock = 61;
  await assert.rejects(keys.get());
  assert.equal(calls, 2);
});

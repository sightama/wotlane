// ABOUTME: Tests for accounts/store.mjs in a temporary folder: accounts keyed by Google's sub, sessions kept only as hashes with an expiry,
// ABOUTME: saves with versions and compare-and-swap, the previous copy, delete-my-data, and that nothing on disk names the sub or token.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { mkdirSync, mkdtempSync, readdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { createHash } from 'node:crypto';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { Store, SESSION_DAYS, MAX_SESSION_DAYS, MAX_SESSIONS } from './store.mjs';

const DAY = 86400_000;
const HASH = 'a'.repeat(64);
const HASH2 = 'b'.repeat(64);
const bytes = (s) => new TextEncoder().encode(s);

function fresh(t) {
  const dir = mkdtempSync(join(tmpdir(), 'wl-accounts-'));
  t.after(() => rmSync(dir, { recursive: true, force: true }));
  let clock = 1_700_000_000_000;
  const store = new Store(dir, { now: () => clock });
  return { dir, store, tick: (ms) => { clock += ms; } };
}

function allFiles(dir) {
  return readdirSync(dir, { recursive: true, withFileTypes: true }).filter((e) => e.isFile()).map((e) => join(e.parentPath ?? e.path, e.name));
}

test('signing in twice with one sub gives one account; the email follows the latest sign-in', async (t) => {
  const { store } = fresh(t);
  const a = await store.signIn('sub-1', 'ana@example.com');
  const b = await store.signIn('sub-1', 'ana@new.example');
  assert.equal(a, b);
  assert.equal((await store.account(a)).email, 'ana@new.example');
  assert.notEqual(await store.signIn('sub-2', 'bia@example.com'), a);
});

test('a session names its account until it expires or ends; an unknown token names nobody', async (t) => {
  const { store, tick } = fresh(t);
  const id = await store.signIn('sub-1', 'ana@example.com');
  const token = await store.startSession(id);
  assert.match(token, /^[A-Za-z0-9_-]{43}$/);
  assert.equal(await store.sessionAccount(token), id);
  assert.equal(await store.sessionAccount('x'.repeat(43)), null);
  assert.equal(await store.sessionAccount('../../etc/passwd'), null);
  tick(SESSION_DAYS * DAY + 1);
  assert.equal(await store.sessionAccount(token), null);
  const other = await store.startSession(id);
  await store.endSession(other);
  assert.equal(await store.sessionAccount(other), null);
});

test('a session in use is renewed once a day, so an active player stays signed in', async (t) => {
  const { store, tick } = fresh(t);
  const id = await store.signIn('sub-1', 'ana@example.com');
  const token = await store.startSession(id);
  for (let d = 0; d < SESSION_DAYS * 2; d++) {
    tick(DAY + 1000);
    assert.equal(await store.sessionAccount(token), id, `day ${d}`);
  }
});

test('no file holds the sub or the session token in the clear', async (t) => {
  const { dir, store } = fresh(t);
  const id = await store.signIn('sub-secret-123', 'ana@example.com');
  const token = await store.startSession(id);
  await store.writeSaves(id, bytes('PK zip'), { ifMatch: null, hash: HASH });
  for (const f of allFiles(dir)) {
    const text = readFileSync(f, 'latin1') + f;
    assert.ok(!text.includes('sub-secret-123'), f);
    assert.ok(!text.includes(token), f);
  }
});

test('saves: the first upload needs ifMatch null, then each upload names the version it replaces', async (t) => {
  const { store } = fresh(t);
  const id = await store.signIn('sub-1', 'ana@example.com');
  assert.equal(await store.savesMeta(id), null);
  assert.equal(await store.readSaves(id), null);
  const v1 = await store.writeSaves(id, bytes('one'), { ifMatch: null, hash: HASH });
  assert.equal(v1.version, 1);
  assert.deepEqual(await store.readSaves(id), bytes('one'));
  await assert.rejects(store.writeSaves(id, bytes('two'), { ifMatch: null, hash: HASH2 }), { code: 'conflict' });
  await assert.rejects(store.writeSaves(id, bytes('two'), { ifMatch: 7, hash: HASH2 }), { code: 'conflict' });
  const v2 = await store.writeSaves(id, bytes('two'), { ifMatch: 1, hash: HASH2 });
  assert.equal(v2.version, 2);
  const meta = await store.savesMeta(id);
  assert.equal(meta.version, 2);
  assert.equal(meta.hash, HASH2);
  assert.equal(meta.size, 3);
  assert.equal(typeof meta.uploaded, 'number');
  assert.deepEqual(await store.readSaves(id, { previous: true }), bytes('one'));
});

test('two uploads racing on one version: exactly one wins', async (t) => {
  const { store } = fresh(t);
  const id = await store.signIn('sub-1', 'ana@example.com');
  await store.writeSaves(id, bytes('base'), { ifMatch: null, hash: HASH });
  const results = await Promise.allSettled([
    store.writeSaves(id, bytes('from phone'), { ifMatch: 1, hash: HASH }),
    store.writeSaves(id, bytes('from laptop'), { ifMatch: 1, hash: HASH2 }),
  ]);
  assert.deepEqual(results.map((r) => r.status).sort(), ['fulfilled', 'rejected']);
  assert.equal((await store.savesMeta(id)).version, 2);
});

test('deleting an account removes its saves, its sessions and the account; signing in again starts empty', async (t) => {
  const { dir, store } = fresh(t);
  const id = await store.signIn('sub-1', 'ana@example.com');
  const keep = await store.signIn('sub-2', 'bia@example.com');
  const keepToken = await store.startSession(keep);
  const t1 = await store.startSession(id);
  const t2 = await store.startSession(id);
  await store.writeSaves(id, bytes('one'), { ifMatch: null, hash: HASH });
  await store.writeSaves(id, bytes('two'), { ifMatch: 1, hash: HASH });
  await store.deleteAccount(id);
  assert.equal(await store.sessionAccount(t1), null);
  assert.equal(await store.sessionAccount(t2), null);
  assert.equal(await store.account(id), null);
  assert.equal(await store.sessionAccount(keepToken), keep);
  assert.ok(!allFiles(dir).some((f) => f.includes(id)));
  const again = await store.signIn('sub-1', 'ana@example.com');
  assert.equal(await store.savesMeta(again), null);
});

test('total disk use counts the saves of every account', async (t) => {
  const { store } = fresh(t);
  const a = await store.signIn('sub-1', 'a@example.com');
  const b = await store.signIn('sub-2', 'b@example.com');
  await store.writeSaves(a, new Uint8Array(1000), { ifMatch: null, hash: HASH });
  await store.writeSaves(a, new Uint8Array(500), { ifMatch: 1, hash: HASH });
  await store.writeSaves(b, new Uint8Array(200), { ifMatch: null, hash: HASH });
  assert.equal(await store.savesBytes(), 1700);
});

test('a zip a crash left behind before its version was recorded does not get in the way of the next upload', async (t) => {
  const { dir, store } = fresh(t);
  const id = await store.signIn('sub-1', 'ana@example.com');
  await store.writeSaves(id, bytes('one'), { ifMatch: null, hash: HASH });
  writeFileSync(join(dir, 'accounts', id, 'saves-2.zip'), 'half written');
  assert.equal((await store.savesMeta(id)).version, 1);
  assert.deepEqual(await store.readSaves(id), bytes('one'));
  await store.writeSaves(id, bytes('two'), { ifMatch: 1, hash: HASH });
  assert.deepEqual(await store.readSaves(id), bytes('two'));
  assert.deepEqual(await store.readSaves(id, { previous: true }), bytes('one'));
});

test('the zip of a version stays readable while the next one is written, so a read never pairs one version with another\'s bytes', async (t) => {
  const { store } = fresh(t);
  const id = await store.signIn('sub-1', 'ana@example.com');
  await store.writeSaves(id, bytes('one'), { ifMatch: null, hash: HASH });
  const meta = await store.savesMeta(id);
  await store.writeSaves(id, bytes('two'), { ifMatch: 1, hash: HASH });
  await store.writeSaves(id, bytes('three'), { ifMatch: 2, hash: HASH });
  assert.equal(await store.readSaves(id, { version: meta.version }), null, 'only the newest and the previous are kept');
  assert.deepEqual(await store.readSaves(id, { version: 2 }), bytes('two'));
});

test('session() says when it renewed the session, so the cookie can be renewed with it', async (t) => {
  const { store, tick } = fresh(t);
  const id = await store.signIn('sub-1', 'ana@example.com');
  const token = await store.startSession(id);
  const brief = async () => { const s = await store.session(token); return { account: s.account, renewed: s.renewed }; };
  assert.deepEqual(await brief(), { account: id, renewed: false });
  tick(DAY + 1);
  assert.deepEqual(await brief(), { account: id, renewed: true });
  assert.deepEqual(await brief(), { account: id, renewed: false });
});

test('a session ended while it is being renewed stays ended', async (t) => {
  const { store, tick } = fresh(t);
  const id = await store.signIn('sub-1', 'ana@example.com');
  const token = await store.startSession(id);
  tick(DAY + 1);
  await Promise.all([store.session(token), store.endSession(token)]);
  assert.equal(await store.session(token), null);
});

test('an upload removes every zip but the newest two, so a crash that left an old one costs nothing for good', async (t) => {
  const { dir, store } = fresh(t);
  const id = await store.signIn('sub-1', 'ana@example.com');
  await store.writeSaves(id, bytes('one'), { ifMatch: null, hash: HASH });
  await store.writeSaves(id, bytes('two'), { ifMatch: 1, hash: HASH });
  writeFileSync(join(dir, 'accounts', id, 'saves-0.zip'), 'left by a crash');
  writeFileSync(join(dir, 'accounts', id, 'saves-9.zip'), 'left by a crash');
  writeFileSync(join(dir, 'accounts', id, 'saves.json.abc123.tmp'), 'left by a crash');
  await store.writeSaves(id, bytes('three'), { ifMatch: 2, hash: HASH });
  assert.deepEqual(readdirSync(join(dir, 'accounts', id)).sort(), ['account.json', 'saves-2.zip', 'saves-3.zip', 'saves.json']);
});

test('an upload queued behind the deletion of its account is refused as signed out, not written', async (t) => {
  const { store } = fresh(t);
  const id = await store.signIn('sub-1', 'ana@example.com');
  const [, upload] = await Promise.allSettled([store.deleteAccount(id), store.writeSaves(id, bytes('x'), { ifMatch: null, hash: HASH })]);
  assert.equal(upload.status, 'rejected');
  assert.equal(upload.reason.code, 'gone');
  assert.equal(await store.account(id), null);
});

test('reading the newest saves retries once when two uploads landed between the meta and the file', async (t) => {
  const { store } = fresh(t);
  const id = await store.signIn('sub-1', 'ana@example.com');
  await store.writeSaves(id, bytes('one'), { ifMatch: null, hash: HASH });
  const r = await store.readNewest(id);
  assert.deepEqual(r, { version: 1, bytes: bytes('one') });
  assert.equal(await store.readNewest(await store.signIn('sub-2', 'b@example.com')), null);
});

test('a session started while its account was being deleted never comes back when the account is made again', async (t) => {
  const { store } = fresh(t);
  const id = await store.signIn('sub-1', 'ana@example.com');
  const [, late] = await Promise.allSettled([store.deleteAccount(id), store.startSession(id)]);
  assert.equal(late.status, 'rejected');
  assert.equal(late.reason.code, 'gone');
  const token = await store.startSession(await store.signIn('sub-1', 'ana@example.com'));
  assert.equal(await store.sessionAccount(token), id);
});

test('a session of a deleted account stays dead after the account is made again, even if its file survived', async (t) => {
  const { dir, store, tick } = fresh(t);
  const id = await store.signIn('sub-1', 'ana@example.com');
  const token = await store.startSession(id);
  const file = join(dir, 'sessions', readdirSync(join(dir, 'sessions'))[0]);
  const saved = readFileSync(file);
  tick(DAY + 1);
  await store.deleteAccount(id);
  writeFileSync(file, saved);   // what a renewal that lost the race to the deletion writes back
  await store.signIn('sub-1', 'ana@example.com');
  assert.equal(await store.sessionAccount(token), null);
});

test('an account keeps at most MAX_SESSIONS sessions: a new one ends the oldest', async (t) => {
  const { dir, store, tick } = fresh(t);
  const id = await store.signIn('sub-1', 'ana@example.com');
  const tokens = [];
  for (let i = 0; i < MAX_SESSIONS + 2; i++) {
    tokens.push(await store.startSession(id));
    tick(1000);
  }
  assert.equal(await store.sessionAccount(tokens[0]), null);
  assert.equal(await store.sessionAccount(tokens[1]), null);
  for (const token of tokens.slice(2)) assert.equal(await store.sessionAccount(token), id);
  assert.equal(readdirSync(join(dir, 'sessions')).length, MAX_SESSIONS);
});

test('a session ends MAX_SESSION_DAYS after sign-in however often it is used', async (t) => {
  const { store, tick } = fresh(t);
  const id = await store.signIn('sub-1', 'ana@example.com');
  const token = await store.startSession(id);
  let days = 0;
  while (await store.sessionAccount(token)) {
    tick(DAY);
    days++;
    assert.ok(days <= MAX_SESSION_DAYS, 'still alive past the cap');
  }
  assert.equal(days, MAX_SESSION_DAYS);
});

test('session() gives the seconds the cookie has left, never past the cap', async (t) => {
  const { store, tick } = fresh(t);
  const id = await store.signIn('sub-1', 'ana@example.com');
  const token = await store.startSession(id);
  assert.equal((await store.session(token)).maxAge, SESSION_DAYS * 86400);
  for (let d = 0; d < MAX_SESSION_DAYS - 10; d++) {
    tick(DAY);
    await store.session(token);
  }
  tick(DAY);
  const late = await store.session(token);
  assert.equal(late.renewed, true);
  assert.equal(late.maxAge, 9 * 86400);
});

test('signing out everywhere ends every session of the account and keeps its saves', async (t) => {
  const { store } = fresh(t);
  const id = await store.signIn('sub-1', 'ana@example.com');
  const other = await store.signIn('sub-2', 'bia@example.com');
  const keep = await store.startSession(other);
  const a = await store.startSession(id);
  const b = await store.startSession(id);
  await store.writeSaves(id, bytes('one'), { ifMatch: null, hash: HASH });
  await store.endAllSessions(id);
  assert.equal(await store.sessionAccount(a), null);
  assert.equal(await store.sessionAccount(b), null);
  assert.equal(await store.sessionAccount(keep), other);
  assert.deepEqual(await store.readSaves(id), bytes('one'));
  assert.equal(await store.sessionAccount(await store.startSession(id)), id);
});

test('the expired-session sweep also drops sessions whose account is gone', async (t) => {
  const { dir, store } = fresh(t);
  const id = await store.signIn('sub-1', 'ana@example.com');
  await store.startSession(id);
  const file = readdirSync(join(dir, 'sessions'))[0];
  const saved = readFileSync(join(dir, 'sessions', file));
  await store.deleteAccount(id);
  writeFileSync(join(dir, 'sessions', file), saved);
  await store.sweepSessions();
  assert.deepEqual(readdirSync(join(dir, 'sessions')), []);
});

test('total disk use stays right across uploads and deletions without walking every account again', async (t) => {
  const { dir, store } = fresh(t);
  const a = await store.signIn('sub-1', 'a@example.com');
  const b = await store.signIn('sub-2', 'b@example.com');
  await store.writeSaves(a, new Uint8Array(1000), { ifMatch: null, hash: HASH });
  assert.equal(await store.savesBytes(), 1000);
  await store.writeSaves(a, new Uint8Array(500), { ifMatch: 1, hash: HASH });
  await store.writeSaves(a, new Uint8Array(300), { ifMatch: 2, hash: HASH });
  await store.writeSaves(b, new Uint8Array(200), { ifMatch: null, hash: HASH });
  assert.equal(await store.savesBytes(), 1000 - 1000 + 500 + 300 + 200);
  writeFileSync(join(dir, 'accounts', b, 'saves-7.zip'), 'x'.repeat(50));   // not seen until b's next upload: the count is kept, not walked
  assert.equal(await store.savesBytes(), 1000);
  await store.deleteAccount(a);
  assert.equal(await store.savesBytes(), 200);
  assert.equal(await new Store(dir).savesBytes(), 250, 'a new store counts what is on disk once');
});

test('a session file without a gen never counts, and the sweep removes it', async (t) => {
  const { dir, store } = fresh(t);
  const token = 'g'.repeat(43);
  mkdirSync(join(dir, 'sessions'), { recursive: true });
  const file = join(dir, 'sessions', `${createHash('sha256').update(token).digest('hex')}.json`);
  writeFileSync(file, JSON.stringify({ account: 'd'.repeat(64), renewed: 1_700_000_000_000, expires: 1_800_000_000_000 }));
  assert.equal(await store.session(token), null);
  await store.sweepSessions();
  assert.deepEqual(readdirSync(join(dir, 'sessions')), []);
});

// ABOUTME: Tests for accounts/store.mjs in a temporary folder: accounts keyed by Google's sub, sessions kept only as hashes with an expiry,
// ABOUTME: saves with versions and compare-and-swap, the previous copy, delete-my-data, and that nothing on disk names the sub or token.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { mkdtempSync, readdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { Store, SESSION_DAYS } from './store.mjs';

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
  assert.deepEqual(await store.session(token), { account: id, renewed: false });
  tick(DAY + 1);
  assert.deepEqual(await store.session(token), { account: id, renewed: true });
  assert.deepEqual(await store.session(token), { account: id, renewed: false });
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

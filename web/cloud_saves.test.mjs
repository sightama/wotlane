// ABOUTME: Tests for web/cloud_saves.js: the hash of a set of saves, the sync plan for every case, and the sync itself between fake
// ABOUTME: browser file systems and the real accounts service (accounts/server.mjs with the dev identity) on a free port.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { Dir } from './fakefs.mjs';
import { readSaves, listAutoBackups, clearSaves } from './saves.js';
import {
  savesHash, plan, accountsApi, syncSaves, settleConflict, settleDeleted, forgetAccount, startFresh, startedFresh, useForAccount,
  restoreFromAccount, deleteEverywhere,
} from './cloud_saves.js';
import { Store } from '../accounts/store.mjs';
import { createAccountsServer } from '../accounts/server.mjs';

const enc = (s) => new TextEncoder().encode(s);
const dec = (b) => new TextDecoder().decode(b);
const save = (tokens) => JSON.stringify({ battleTokens: tokens, saves: [{ level: 'ufo', monster: 'congar', lives: 3, score: tokens }] });

async function put(root, path, data) {
  const parts = path.split('/');
  let d = root;
  for (const p of parts.slice(0, -1)) d = await d.getDirectoryHandle(p, { create: true });
  const w = await (await d.getFileHandle(parts.at(-1), { create: true })).createWritable();
  await w.write(typeof data === 'string' ? enc(data) : data);
  await w.close();
}
async function browser(tokens) {
  const root = new Dir();
  if (tokens !== undefined) {
    await put(root, 'save.json', save(tokens));
    await put(root, 'mc0/BASCUS-97197/savegame.dat', new Uint8Array([tokens % 256, 1, 2]));
  }
  return root;
}
const tokensOf = async (root) => {
  const json = (await readSaves(root)).entries.find((e) => e.name === 'save.json');
  return json ? JSON.parse(dec(json.data)).battleTokens : null;
};
// localStorage's stand-in
const memoryStore = () => { const m = new Map(); return { getItem: (k) => m.get(k) ?? null, setItem: (k, v) => m.set(k, String(v)), removeItem: (k) => m.delete(k) }; };

async function service(t) {
  const dir = mkdtempSync(join(tmpdir(), 'wl-cloud-saves-'));
  const server = createAccountsServer({ store: new Store(dir), keys: { get: async () => ({ keys: [] }) }, clientId: null, devIdentity: true });
  await new Promise((r) => server.listen(0, '127.0.0.1', r));
  t.after(() => { server.close(); rmSync(dir, { recursive: true, force: true }); });
  const base = `http://127.0.0.1:${server.address().port}`;
  // one browser: a fetch that keeps its own cookie, as a page does
  return async (email) => {
    let cookie = '';
    const fetchFn = async (path, init = {}) => {
      const res = await fetch(base + path, { ...init, headers: { ...init.headers, ...(cookie ? { cookie } : {}) } });
      const set = res.headers.get('set-cookie');
      if (set) cookie = set.split(';')[0];
      return res;
    };
    if (email) {
      const res = await fetchFn('/api/auth/dev', { method: 'POST', headers: { 'content-type': 'application/json', 'x-wotlane': '1' }, body: JSON.stringify({ email }) });
      assert.equal(res.status, 204);
    }
    return accountsApi(fetchFn);
  };
}

test('savesHash depends on names and contents, not on the order the files were listed in', async () => {
  const a = [{ name: 'save.json', data: enc('x') }, { name: 'mc0/a', data: enc('y') }];
  const b = [a[1], a[0]];
  assert.equal(await savesHash(a), await savesHash(b));
  assert.match(await savesHash(a), /^[0-9a-f]{64}$/);
  assert.notEqual(await savesHash(a), await savesHash([{ name: 'save.json', data: enc('x') }, { name: 'mc0/a', data: enc('z') }]));
  assert.notEqual(await savesHash([{ name: 'ab', data: enc('c') }]), await savesHash([{ name: 'a', data: enc('bc') }]));
});

test('plan covers every case of this browser, the account and what they last agreed on', () => {
  const L = 'l'.repeat(64), S = 's'.repeat(64), M = 'm'.repeat(64);
  const cases = [
    [{ localHash: null, server: null, memory: null }, 'none'],
    [{ localHash: L, server: null, memory: null }, 'upload'],
    [{ localHash: null, server: { version: 3, hash: S }, memory: null }, 'download'],
    [{ localHash: null, server: { version: 3, hash: S }, memory: { version: 3, hash: S } }, 'download'],   // never replace progress with nothing
    [{ localHash: S, server: { version: 3, hash: S }, memory: null }, 'same'],
    [{ localHash: L, server: { version: 3, hash: S }, memory: null }, 'ask'],
    [{ localHash: L, server: { version: 3, hash: S }, memory: { version: 3, hash: M } }, 'upload'],
    [{ localHash: M, server: { version: 4, hash: S }, memory: { version: 3, hash: M } }, 'download'],
    [{ localHash: L, server: { version: 4, hash: S }, memory: { version: 3, hash: M } }, 'ask'],
    [{ localHash: M, server: { version: 3, hash: M }, memory: { version: 3, hash: M } }, 'same'],
    [{ localHash: L, server: null, memory: { version: 3, hash: M } }, 'upload'],   // the account was deleted and made again
    [{ localHash: L, server: null, memory: { version: 3, hash: M }, deleted: 4 }, 'deleted'],   // deleted on another device after this sync
    [{ localHash: null, server: null, memory: { version: 3, hash: M }, deleted: 4 }, 'none'],
    [{ localHash: L, server: null, memory: null, deleted: 4 }, 'upload'],   // a first sync here: these saves are new to the account
    [{ localHash: L, server: null, memory: { version: null, hash: null }, deleted: 4 }, 'upload'],   // progress after this browser's own delete
    [{ localHash: L, server: null, memory: { version: 4, hash: M }, deleted: 4 }, 'upload'],
  ];
  for (const [input, want] of cases) assert.equal(plan(input), want, JSON.stringify(input));
});

test('signed out, sync says so and touches nothing', async (t) => {
  const open = await service(t);
  const root = await browser(100);
  const r = await syncSaves({ root, api: await open(null), memory: memoryStore() });
  assert.equal(r.state, 'signed-out');
  assert.equal(await tokensOf(root), 100);
});

test('start fresh: nothing comes down or goes up until Restore from account brings the account\'s saves in', async (t) => {
  const open = await service(t);
  const laptop = await browser(100);
  const phone = await browser();
  const [laptopApi, phoneApi] = [await open('ana@example.com'), await open('ana@example.com')];
  const [laptopMem, phoneMem] = [memoryStore(), memoryStore()];
  await syncSaves({ root: laptop, api: laptopApi, memory: laptopMem });
  await syncSaves({ root: phone, api: phoneApi, memory: phoneMem });
  await clearSaves(phone);
  assert.equal(startedFresh(phoneMem, 'ana@example.com'), false);
  startFresh({ memory: phoneMem, email: 'ana@example.com' });
  assert.equal(startedFresh(phoneMem, 'ana@example.com'), true);
  assert.equal(startedFresh(phoneMem, 'bia@example.com'), false);
  assert.equal((await syncSaves({ root: phone, api: phoneApi, memory: phoneMem })).state, 'fresh');
  assert.equal(await tokensOf(phone), null, 'an empty browser that started fresh downloaded');
  await put(laptop, 'save.json', save(200));
  await syncSaves({ root: laptop, api: laptopApi, memory: laptopMem });
  await put(phone, 'save.json', save(50));
  assert.equal((await syncSaves({ root: phone, api: phoneApi, memory: phoneMem })).state, 'fresh');
  assert.equal((await phoneApi.me()).saves.version, 2, 'a fresh start sent its progress over the account\'s saves');
  const backups = (await listAutoBackups(phone)).length;
  assert.equal((await restoreFromAccount({ root: phone, api: phoneApi, memory: phoneMem })).state, 'downloaded');
  assert.equal(await tokensOf(phone), 200);
  assert.equal((await listAutoBackups(phone)).length, backups + 1, 'the fresh progress was not kept as an automatic backup');
  assert.equal((await syncSaves({ root: phone, api: phoneApi, memory: phoneMem })).state, 'in-sync');
  await put(phone, 'save.json', save(250));
  assert.equal((await syncSaves({ root: phone, api: phoneApi, memory: phoneMem })).state, 'uploaded', 'sync did not carry on after the restore');
});

test('start fresh needs no connection: it only marks this browser', async () => {
  const memory = memoryStore();
  startFresh({ memory, email: 'ana@example.com' });
  assert.equal(startedFresh(memory, 'ana@example.com'), true);
});

test('started fresh, this device\'s saves can become the account\'s; the account\'s are kept here as an automatic backup', async (t) => {
  const open = await service(t);
  const laptop = await browser(100);
  const phone = await browser();
  const [laptopApi, phoneApi] = [await open('ana@example.com'), await open('ana@example.com')];
  const [laptopMem, phoneMem] = [memoryStore(), memoryStore()];
  await syncSaves({ root: laptop, api: laptopApi, memory: laptopMem });
  await syncSaves({ root: phone, api: phoneApi, memory: phoneMem });
  await clearSaves(phone);
  startFresh({ memory: phoneMem, email: 'ana@example.com' });
  await put(phone, 'save.json', save(50));
  const backups = (await listAutoBackups(phone)).length;
  assert.equal((await useForAccount({ root: phone, api: phoneApi, memory: phoneMem })).state, 'uploaded');
  assert.equal(await tokensOf(phone), 50);
  assert.equal((await listAutoBackups(phone)).length, backups + 1, 'the account\'s saves were not kept as an automatic backup');
  assert.equal(startedFresh(phoneMem, 'ana@example.com'), false);
  assert.equal((await syncSaves({ root: phone, api: phoneApi, memory: phoneMem })).state, 'in-sync');
  assert.equal((await syncSaves({ root: laptop, api: laptopApi, memory: laptopMem })).state, 'downloaded');
  assert.equal(await tokensOf(laptop), 50);
});

test('using this device\'s saves for the account works when the account has none, and refuses an empty device', async (t) => {
  const open = await service(t);
  const api = await open('ana@example.com');
  const memory = memoryStore();
  const empty = await browser();
  startFresh({ memory, email: 'ana@example.com' });
  const r = await useForAccount({ root: empty, api, memory });
  assert.equal(r.state, 'error');
  assert.match(r.message, /no saves/);
  assert.equal(startedFresh(memory, 'ana@example.com'), true, 'a refused upload ended the fresh start');
  const root = await browser(70);
  assert.equal((await useForAccount({ root, api, memory })).state, 'uploaded');
  assert.equal((await api.me()).saves.version, 1);
});

test('delete everywhere without a connection says it needs one and deletes nothing', async () => {
  const offline = accountsApi(async () => { throw new TypeError('Failed to fetch'); });
  const memory = memoryStore();
  await assert.rejects(deleteEverywhere({ api: offline, memory }), /needs a connection.*Nothing was deleted/);
});

test('delete everywhere: the account\'s saves go, only from the version this browser saw', async (t) => {
  const open = await service(t);
  const laptop = await browser(100);
  const phone = await browser();
  const [laptopApi, phoneApi] = [await open('ana@example.com'), await open('ana@example.com')];
  const [laptopMem, phoneMem] = [memoryStore(), memoryStore()];
  await syncSaves({ root: laptop, api: laptopApi, memory: laptopMem });
  await syncSaves({ root: phone, api: phoneApi, memory: phoneMem });
  await put(phone, 'save.json', save(300));
  await syncSaves({ root: phone, api: phoneApi, memory: phoneMem });
  await assert.rejects(deleteEverywhere({ api: laptopApi, memory: laptopMem }), /another device/, 'deleted saves this browser never saw');
  assert.equal((await laptopApi.me()).saves.version, 2);
  await syncSaves({ root: laptop, api: laptopApi, memory: laptopMem });
  await deleteEverywhere({ api: laptopApi, memory: laptopMem });
  assert.equal((await laptopApi.me()).saves, null);
  await clearSaves(laptop);
  assert.equal((await syncSaves({ root: laptop, api: laptopApi, memory: laptopMem })).state, 'in-sync');
  // another signed-in browser that synced before the deletion asks, once, whether to clear its saves too or send them up
  const asked = await syncSaves({ root: phone, api: phoneApi, memory: phoneMem });
  assert.equal(asked.state, 'deleted');
  assert.equal(asked.local.tokens, 300);
  assert.equal((await laptopApi.me()).saves, null, 'the other browser sent its saves up without asking');
  assert.equal((await syncSaves({ root: phone, api: phoneApi, memory: phoneMem, uploadOnly: true })).state, 'later');
  const backups = (await listAutoBackups(phone)).length;
  assert.equal((await settleDeleted({ root: phone, api: phoneApi, memory: phoneMem, keep: 'clear' })).state, 'in-sync');
  assert.equal(await tokensOf(phone), null);
  assert.equal((await listAutoBackups(phone)).length, backups + 1, 'the cleared saves were not kept as an automatic backup');
  assert.equal((await syncSaves({ root: phone, api: phoneApi, memory: phoneMem })).state, 'in-sync', 'it asked again');
});

test('after a delete on another device, keeping this browser\'s saves sends them up once, and sync carries on', async (t) => {
  const open = await service(t);
  const laptop = await browser(100);
  const phone = await browser();
  const [laptopApi, phoneApi] = [await open('ana@example.com'), await open('ana@example.com')];
  const [laptopMem, phoneMem] = [memoryStore(), memoryStore()];
  await syncSaves({ root: laptop, api: laptopApi, memory: laptopMem });
  await syncSaves({ root: phone, api: phoneApi, memory: phoneMem });
  await deleteEverywhere({ api: laptopApi, memory: laptopMem });
  await clearSaves(laptop);
  assert.equal((await syncSaves({ root: phone, api: phoneApi, memory: phoneMem })).state, 'deleted', 'unchanged saves did not ask');
  assert.equal((await settleDeleted({ root: phone, api: phoneApi, memory: phoneMem, keep: 'local' })).state, 'uploaded');
  assert.equal(await tokensOf(phone), 100);
  assert.equal((await syncSaves({ root: phone, api: phoneApi, memory: phoneMem })).state, 'in-sync');
  assert.equal((await syncSaves({ root: laptop, api: laptopApi, memory: laptopMem })).state, 'downloaded');
});

test('upload only: local progress goes up, but nothing comes down and nothing is asked', async (t) => {
  const open = await service(t);
  const laptop = await browser(100);
  const phone = await browser();
  const [laptopApi, phoneApi] = [await open('ana@example.com'), await open('ana@example.com')];
  const [laptopMem, phoneMem] = [memoryStore(), memoryStore()];
  const sync = (root, api, memory) => syncSaves({ root, api, memory, uploadOnly: true });
  assert.equal((await sync(laptop, laptopApi, laptopMem)).state, 'uploaded');
  assert.equal((await sync(phone, phoneApi, phoneMem)).state, 'later', 'an empty browser downloaded');
  assert.equal(await tokensOf(phone), null);
  assert.equal((await syncSaves({ root: phone, api: phoneApi, memory: phoneMem })).state, 'downloaded');
  await put(laptop, 'save.json', save(200));
  assert.equal((await sync(laptop, laptopApi, laptopMem)).state, 'uploaded');
  assert.equal((await sync(phone, phoneApi, phoneMem)).state, 'later', 'a browser behind the account downloaded');
  assert.equal(await tokensOf(phone), 100);
  await put(phone, 'save.json', save(300));
  assert.equal((await sync(phone, phoneApi, phoneMem)).state, 'later', 'progress on both sides asked');
  assert.equal(await tokensOf(phone), 300);
  assert.equal((await phoneApi.me()).saves.version, 2);
});

test('progress made in one browser reaches another, and back', async (t) => {
  const open = await service(t);
  const laptop = await browser(100), phone = await browser();
  const laptopMem = memoryStore(), phoneMem = memoryStore();
  const laptopApi = await open('ana@example.com'), phoneApi = await open('ana@example.com');

  assert.equal((await syncSaves({ root: laptop, api: laptopApi, memory: laptopMem })).state, 'uploaded');
  assert.equal((await syncSaves({ root: phone, api: phoneApi, memory: phoneMem })).state, 'downloaded');
  assert.equal(await tokensOf(phone), 100);
  assert.equal((await syncSaves({ root: phone, api: phoneApi, memory: phoneMem })).state, 'in-sync');

  await put(phone, 'save.json', save(250));   // played on the phone
  assert.equal((await syncSaves({ root: phone, api: phoneApi, memory: phoneMem })).state, 'uploaded');
  const back = await syncSaves({ root: laptop, api: laptopApi, memory: laptopMem });
  assert.equal(back.state, 'downloaded');
  assert.equal(await tokensOf(laptop), 250);
  assert.equal((await listAutoBackups(laptop)).length, 1, 'the laptop kept what it replaced');
  assert.equal((await syncSaves({ root: laptop, api: laptopApi, memory: laptopMem })).state, 'in-sync');
});

test('progress on both sides since the last sync is a conflict; either choice settles it and the other side is kept', async (t) => {
  const open = await service(t);
  const laptop = await browser(100), phone = await browser();
  const laptopMem = memoryStore(), phoneMem = memoryStore();
  const laptopApi = await open('ana@example.com'), phoneApi = await open('ana@example.com');
  await syncSaves({ root: laptop, api: laptopApi, memory: laptopMem });
  await syncSaves({ root: phone, api: phoneApi, memory: phoneMem });
  await put(phone, 'save.json', save(300));
  await syncSaves({ root: phone, api: phoneApi, memory: phoneMem });
  await put(laptop, 'save.json', save(200));

  const c = await syncSaves({ root: laptop, api: laptopApi, memory: laptopMem });
  assert.equal(c.state, 'conflict');
  assert.equal(c.local.tokens, 200);
  assert.equal(c.server.tokens, 300);
  assert.equal(await tokensOf(laptop), 200, 'nothing changes before the player picks');

  assert.equal((await settleConflict({ root: laptop, api: laptopApi, memory: laptopMem, keep: 'local', conflict: c })).state, 'uploaded');
  assert.equal((await syncSaves({ root: phone, api: phoneApi, memory: phoneMem })).state, 'downloaded');
  assert.equal(await tokensOf(phone), 200);

  await put(phone, 'save.json', save(400));
  await syncSaves({ root: phone, api: phoneApi, memory: phoneMem });
  await put(laptop, 'save.json', save(210));
  const c2 = await syncSaves({ root: laptop, api: laptopApi, memory: laptopMem });
  assert.equal(c2.state, 'conflict');
  assert.equal((await settleConflict({ root: laptop, api: laptopApi, memory: laptopMem, keep: 'server', conflict: c2 })).state, 'downloaded');
  assert.equal(await tokensOf(laptop), 400);
  assert.ok((await listAutoBackups(laptop)).length >= 1, "this browser's progress is kept as an automatic backup");
});

test('an upload that loses a race to another browser becomes a conflict, not an overwrite', async (t) => {
  const open = await service(t);
  const laptop = await browser(100), phone = await browser();
  const laptopMem = memoryStore(), phoneMem = memoryStore();
  const laptopApi = await open('ana@example.com'), phoneApi = await open('ana@example.com');
  await syncSaves({ root: laptop, api: laptopApi, memory: laptopMem });
  await syncSaves({ root: phone, api: phoneApi, memory: phoneMem });
  await put(laptop, 'save.json', save(150));
  await put(phone, 'save.json', save(160));
  // the phone uploads between the laptop reading the account and uploading
  const racing = { ...laptopApi, upload: async (...a) => { await syncSaves({ root: phone, api: phoneApi, memory: phoneMem }); return laptopApi.upload(...a); } };
  const r = await syncSaves({ root: laptop, api: racing, memory: laptopMem });
  assert.equal(r.state, 'conflict');
  assert.equal(r.server.tokens, 160);
  assert.equal(await tokensOf(laptop), 150);
});

test('another account on the same browser starts from no agreement', async (t) => {
  const open = await service(t);
  const root = await browser(100);
  const mem = memoryStore();
  await syncSaves({ root, api: await open('ana@example.com'), memory: mem });
  const bia = await open('bia@example.com');
  const other = await browser(900);
  await syncSaves({ root: other, api: bia, memory: memoryStore() });
  const r = await syncSaves({ root, api: bia, memory: mem });
  assert.equal(r.state, 'conflict', "Ana's agreement says nothing about Bia's account");
});

test('a download that is not a valid saves zip is refused and the local saves stay', async (t) => {
  const open = await service(t);
  const root = await browser();
  const api = await open('ana@example.com');
  const junk = new Uint8Array([0x50, 0x4b, 0x03, 0x04, 9, 9, 9]);
  await api.upload(junk, { base: null, hash: 'e'.repeat(64) });
  const r = await syncSaves({ root, api, memory: memoryStore() });
  assert.equal(r.state, 'error');
  assert.match(r.message, /zip|saves/i);
  assert.equal((await readSaves(root)).entries.length, 0);
});

// laptop and phone of one account, synced once, then both make progress: the laptop's next sync is a conflict
async function conflicted(t) {
  const open = await service(t);
  const laptop = await browser(100), phone = await browser();
  const laptopMem = memoryStore(), phoneMem = memoryStore();
  const laptopApi = await open('ana@example.com'), phoneApi = await open('ana@example.com');
  await syncSaves({ root: laptop, api: laptopApi, memory: laptopMem });
  await syncSaves({ root: phone, api: phoneApi, memory: phoneMem });
  await put(phone, 'save.json', save(300));
  await syncSaves({ root: phone, api: phoneApi, memory: phoneMem });
  await put(laptop, 'save.json', save(200));
  const conflict = await syncSaves({ root: laptop, api: laptopApi, memory: laptopMem });
  assert.equal(conflict.state, 'conflict');
  return { laptop, phone, laptopMem, phoneMem, laptopApi, phoneApi, conflict };
}

test('a choice made on a conflict the account has moved past since asks again with what it holds now', async (t) => {
  for (const keep of ['local', 'server']) {
    const { laptop, phone, laptopMem, phoneMem, laptopApi, phoneApi, conflict } = await conflicted(t);
    await put(phone, 'save.json', save(350));
    await syncSaves({ root: phone, api: phoneApi, memory: phoneMem });
    const again = await settleConflict({ root: laptop, api: laptopApi, memory: laptopMem, keep, conflict });
    assert.equal(again.state, 'conflict', keep);
    assert.equal(again.server.tokens, 350, keep);
    assert.equal(await tokensOf(laptop), 200, keep);
  }
});

test('a conflict answered after another device deleted everywhere asks the deleted question instead', async (t) => {
  for (const keep of ['local', 'server']) {
    const { laptop, laptopMem, laptopApi, phoneApi, phoneMem, conflict } = await conflicted(t);
    await deleteEverywhere({ api: phoneApi, memory: phoneMem });
    const r = await settleConflict({ root: laptop, api: laptopApi, memory: laptopMem, keep, conflict });
    assert.equal(r.state, 'deleted', `${keep}: ${r.message}`);
    assert.equal(r.local.tokens, 200, keep);
    assert.equal(await tokensOf(laptop), 200, keep);
    assert.equal((await laptopApi.me()).saves, null, `${keep}: something went up before the answer`);
  }
});

test('an upload that loses a race to a deletion on another device asks the deleted question', async (t) => {
  const open = await service(t);
  const laptop = await browser(100), phone = await browser();
  const laptopMem = memoryStore(), phoneMem = memoryStore();
  const laptopApi = await open('ana@example.com'), phoneApi = await open('ana@example.com');
  await syncSaves({ root: laptop, api: laptopApi, memory: laptopMem });
  await syncSaves({ root: phone, api: phoneApi, memory: phoneMem });
  await put(laptop, 'save.json', save(150));
  const racing = { ...laptopApi, upload: async (...a) => { await deleteEverywhere({ api: phoneApi, memory: phoneMem }); return laptopApi.upload(...a); } };
  const r = await syncSaves({ root: laptop, api: racing, memory: laptopMem });
  assert.equal(r.state, 'deleted', r.message);
  assert.equal(r.local.tokens, 150);
});

test("keeping this browser's saves after they were deleted elsewhere uploads nothing", async (t) => {
  const { laptop, laptopMem, laptopApi, phoneApi, conflict } = await conflicted(t);
  await laptop.removeEntry('save.json');
  await laptop.removeEntry('mc0', { recursive: true });
  const r = await settleConflict({ root: laptop, api: laptopApi, memory: laptopMem, keep: 'local', conflict });
  assert.equal(r.state, 'error');
  assert.equal((await phoneApi.me()).saves.version, 2, 'the account keeps its saves');
});

test("forgetting the account leaves nothing of it in this browser's storage, so the next sync starts from no agreement", async (t) => {
  const open = await service(t);
  const root = await browser(5);
  const memory = memoryStore();
  await syncSaves({ root, api: await open('ana@example.com'), memory });
  assert.match(String(memory.getItem('wotlane.cloudSaves')), /ana@example\.com/);
  forgetAccount(memory);
  assert.equal(memory.getItem('wotlane.cloudSaves'), null);
  forgetAccount({ removeItem: () => { throw new Error('storage off'); } });
});

test('sign out everywhere ends the sessions of every browser of the account', async (t) => {
  const open = await service(t);
  const laptop = await open('ana@example.com');
  const phone = await open('ana@example.com');
  await phone.logoutEverywhere();
  assert.equal(await laptop.me(), null);
  assert.equal(await phone.me(), null);
});

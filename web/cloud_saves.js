// ABOUTME: Keeps this browser's memory-card saves and the signed-in account's saves (the accounts service, /api) in step: uploads local
// ABOUTME: progress, downloads progress made elsewhere, and turns progress on both sides into a choice for the player. Never drops a side.
import { readSaves, summarize, backupZip, readBackup, replaceSaves, clearSaves, keepAutoBackup, stamp } from './saves.js';

const MEMORY_KEY = 'wotlane.cloudSaves';
const enc = new TextEncoder();

// SHA-256 (hex) of a set of saves: every file's name and contents, in name order, each part prefixed by its length
export async function savesHash(entries) {
  const parts = [];
  for (const e of [...entries].sort((a, b) => (a.name < b.name ? -1 : a.name > b.name ? 1 : 0))) {
    const name = enc.encode(e.name);
    parts.push(enc.encode(`${name.length}:`), name, enc.encode(`${e.data.length}:`), e.data);
  }
  const digest = await crypto.subtle.digest('SHA-256', await new Blob(parts).arrayBuffer());
  return [...new Uint8Array(digest)].map((b) => b.toString(16).padStart(2, '0')).join('');
}

// What to do, from this browser's saves (`localHash`, null for none), the account's (`server`: {version, hash} or null) and what the two
// last agreed on in this browser (`memory`: {version, hash} or null) and the version the account's saves were deleted at (`deleted`, or
// null): 'none', 'same' (equal already: just remember it), 'upload', 'download', 'deleted' or 'ask'. Saves never give way to no saves
export function plan({ localHash, server, memory, deleted = null }) {
  if (!server) {
    if (!localHash) return 'none';
    // the account's saves were deleted (Delete everywhere, on another device) after this browser last synced: 'deleted' asks first
    return deleted !== null && memory?.version != null && memory.version < deleted ? 'deleted' : 'upload';
  }
  if (!localHash) return 'download';
  if (localHash === server.hash) return 'same';
  if (!memory) return 'ask';
  const localChanged = localHash !== memory.hash;
  const serverChanged = server.version !== memory.version;
  if (localChanged && !serverChanged) return 'upload';
  if (serverChanged && !localChanged) return 'download';
  return 'ask';
}

// The accounts service's routes; `fetchFn` sends this origin's cookie (the page's own fetch does)
export function accountsApi(fetchFn = (...a) => fetch(...a)) {
  const send = (path, init = {}) => fetchFn(path, { credentials: 'same-origin', ...init, headers: { 'x-wotlane': '1', ...init.headers } });
  const failed = async (res) => new Error((await res.json().catch(() => null))?.error ?? `the server answered ${res.status}`);
  return {
    // {google_client_id, dev_identity}, or null when this site has no sign-in
    async config() {
      const res = await send('/api/config').catch(() => null);
      return res?.ok ? res.json() : null;
    },
    // {email, saves: {version, size, hash, uploaded} or null}, or null when signed out
    async me() {
      const res = await send('/api/me');
      if (res.status === 401) return null;
      if (!res.ok) throw await failed(res);
      return res.json();
    },
    async download() {
      const res = await send('/api/saves');
      if (!res.ok) throw await failed(res);
      const version = Number(/^"(\d+)"$/.exec(res.headers.get('etag') ?? '')?.[1]);
      if (!version) throw new Error('the server did not say which version its saves are');
      return { bytes: new Uint8Array(await res.arrayBuffer()), version };
    },
    // `base`: the account's version these saves replace (null: it has none). {version, ...} or {conflict: true, version}
    async upload(bytes, { base, hash }) {
      const res = await send('/api/saves', {
        method: 'PUT', body: bytes,
        headers: { 'content-type': 'application/zip', 'x-saves-hash': hash, ...(base === null ? { 'if-none-match': '*' } : { 'if-match': `"${base}"` }) },
      });
      if (res.status === 412) return { conflict: true, version: (await res.json()).version };
      if (!res.ok) throw await failed(res);
      return res.json();
    },
    // deletes the account's saves when its version is still `version`: true, or false when another browser changed them since
    async deleteSaves(version) {
      const res = await send('/api/saves', { method: 'DELETE', headers: { 'if-match': `"${version}"` } });
      if (res.status === 412) return false;
      if (!res.ok) throw await failed(res);
      return true;
    },
    async logout() {
      const res = await send('/api/auth/logout', { method: 'POST' });
      if (!res.ok) throw await failed(res);
    },
    // ends the account's sessions in every browser, this one included
    async logoutEverywhere() {
      const res = await send('/api/auth/logout-everywhere', { method: 'POST' });
      if (!res.ok) throw await failed(res);
    },
    async deleteAccount() {
      const res = await send('/api/me', { method: 'DELETE' });
      if (!res.ok) throw await failed(res);
    },
  };
}

// `memory`: localStorage (or a stand-in). The agreement is per email, so another account on this browser starts from none. `fresh`: this
// browser started fresh, so nothing syncs until Restore from account
function recall(memory, email) {
  try {
    const m = JSON.parse(memory.getItem(MEMORY_KEY));
    return m?.email === email ? { version: m.version, hash: m.hash, fresh: m.fresh === true } : null;
  } catch {
    return null;
  }
}
function remember(memory, email, version, hash, fresh = false) {
  try {
    memory.setItem(MEMORY_KEY, JSON.stringify({ email, version, hash, ...(fresh ? { fresh } : {}) }));
  } catch { /* a browser that keeps nothing asks again next time */ }
}
// drops what this browser remembers of the account (its email among it), for a sign out or a deletion on a shared browser
export function forgetAccount(memory) {
  try { memory.removeItem(MEMORY_KEY); } catch { /* nothing kept, nothing to drop */ }
}

async function local(root) {
  const { entries } = await readSaves(root);
  return { entries, hash: entries.length ? await savesHash(entries) : null };
}

async function upload({ root, api, memory, me, mine, base, uploadOnly = false }) {
  if (!mine.entries.length) throw new Error('this browser has no saves to send');
  const r = await api.upload(await backupZip(mine.entries), { base, hash: mine.hash });
  if (r.conflict) return uploadOnly ? { state: 'later', email: me.email } : conflict({ api, me, mine });
  remember(memory, me.email, r.version, mine.hash);
  return { state: 'uploaded', email: me.email, version: r.version };
}

// the account's saves in place of this browser's, which are kept as an automatic backup first
// `expect`: the version the player chose (a conflict's), so a newer one that arrived since is asked about instead
async function download({ root, api, memory, me, mine, expect }) {
  const { bytes, version } = await api.download();
  if (expect !== undefined && version !== expect) return conflict({ api, me, mine });
  const incoming = await readBackup(bytes);
  if (mine.entries.length) await keepAutoBackup(root, await backupZip(mine.entries), stamp(new Date()));
  await replaceSaves(root, incoming.entries);
  remember(memory, me.email, version, await savesHash(incoming.entries));
  return { state: 'downloaded', email: me.email, version };
}

// the question for the player after the account's saves were deleted on another device: settleDeleted takes the answer
const deletedChoice = (me, mine) => ({ state: 'deleted', email: me.email, local: summarize(mine.entries) });

async function conflict({ api, me, mine }) {
  // the account's saves may have been deleted (Delete everywhere, on another device) since `me` was read
  const now = await api.me();
  if (now && !now.saves) return deletedChoice(me, mine);
  const { bytes, version } = await api.download();
  const theirs = await readBackup(bytes);
  return { state: 'conflict', email: me.email, version, local: summarize(mine.entries), server: summarize(theirs.entries) };
}

// One sync of `root` (the browser's private file system) with the signed-in account. Returns {state, ...}: 'signed-out', 'in-sync',
// 'uploaded', 'downloaded', 'later', 'fresh' (startFresh), 'deleted' (with a `local` summary: settleDeleted takes the player's choice),
// 'conflict' (with `local` and `server` summaries: settleConflict takes the player's choice) or 'error' (with a plain `message`; nothing
// was changed). `uploadOnly` (a page going away): only this browser's progress goes up; what would download or ask is 'later', for a
// sync with the page in front. The caller makes sure no game runs in this browser
export async function syncSaves({ root, api, memory, uploadOnly = false }) {
  try {
    const me = await api.me();
    if (!me) return { state: 'signed-out' };
    const agreed = recall(memory, me.email);
    if (agreed?.fresh) return { state: 'fresh', email: me.email };
    const mine = await local(root);
    const ctx = { root, api, memory, me, mine, uploadOnly };
    switch (plan({ localHash: mine.hash, server: me.saves, memory: agreed, deleted: me.deleted ?? null })) {
      case 'none': return { state: 'in-sync', email: me.email };
      case 'same':
        remember(memory, me.email, me.saves.version, mine.hash);
        return { state: 'in-sync', email: me.email };
      case 'upload': return await upload({ ...ctx, base: me.saves?.version ?? null });
      case 'download': return uploadOnly ? { state: 'later', email: me.email } : await download(ctx);
      case 'deleted':
        return uploadOnly ? { state: 'later', email: me.email } : deletedChoice(me, mine);
      default: return uploadOnly ? { state: 'later', email: me.email } : await conflict(ctx);
    }
  } catch (e) {
    return { state: 'error', message: e.message };
  }
}

// The player's answer to 'deleted' (what syncSaves returned): 'clear' this browser's saves too (kept as an automatic backup first) or
// keep them, 'local', and send them up. Saves another browser sent since turn the answer into a sync as usual
export async function settleDeleted({ root, api, memory, keep }) {
  try {
    const me = await api.me();
    if (!me) return { state: 'signed-out' };
    if (me.saves) return await syncSaves({ root, api, memory });
    const mine = await local(root);
    if (keep === 'local') return await upload({ root, api, memory, me, mine, base: null });
    if (mine.entries.length) await keepAutoBackup(root, await backupZip(mine.entries), stamp(new Date()));
    await clearSaves(root);
    remember(memory, me.email, null, null);
    return { state: 'in-sync', email: me.email };
  } catch (e) {
    return { state: 'error', message: e.message };
  }
}

// The player's answer to `conflict` (what syncSaves returned): keep 'local' (this browser's saves go up; the account keeps its old copy
// as the previous one) or 'server' (the account's come down; this browser's are kept as an automatic backup). Either applies only to the
// account's version the player saw: a newer one turns into a new conflict
export async function settleConflict({ root, api, memory, keep, conflict: seen }) {
  try {
    const me = await api.me();
    if (!me) return { state: 'signed-out' };
    const ctx = { root, api, memory, me, mine: await local(root) };
    // the account's saves were deleted on another device since the player saw the conflict: that is the question now
    if (!me.saves) return deletedChoice(me, ctx.mine);
    if (keep === 'local') return await upload({ ...ctx, base: seen.version });
    return await download({ ...ctx, expect: seen.version });
  } catch (e) {
    return { state: 'error', message: e.message };
  }
}

// This browser starts fresh (the caller deletes its saves) for the account of `email`: the account keeps its saves, and nothing syncs,
// either way, until restoreFromAccount or useForAccount. Needs no connection
export function startFresh({ memory, email }) {
  remember(memory, email, null, null, true);
}
export function startedFresh(memory, email) {
  return recall(memory, email)?.fresh === true;
}

// This browser's saves become the account's, which are kept here as an automatic backup first; sync carries on from there (the way
// out of a fresh start that keeps this browser's progress). Returns like syncSaves
export async function useForAccount({ root, api, memory }) {
  try {
    const me = await api.me();
    if (!me) return { state: 'signed-out' };
    const mine = await local(root);
    if (!mine.entries.length) throw new Error('this browser has no saves to send');
    let base = null;
    if (me.saves) {
      const { bytes, version } = await api.download();
      await keepAutoBackup(root, bytes, stamp(new Date()));
      base = version;
    }
    return await upload({ root, api, memory, me, mine, base });
  } catch (e) {
    return { state: 'error', message: e.message };
  }
}

// The account's saves in place of this browser's, which are kept as an automatic backup first; sync carries on from there.
// Returns like syncSaves
export async function restoreFromAccount({ root, api, memory }) {
  try {
    const me = await api.me();
    if (!me) return { state: 'signed-out' };
    if (!me.saves) throw new Error('your account has no saves');
    return await download({ root, api, memory, me, mine: await local(root) });
  } catch (e) {
    return { state: 'error', message: e.message };
  }
}

// Deletes the account's saves (the caller deletes this browser's), only the version this browser last synced: saves another device sent
// since are not deleted unseen. Other signed-in browsers that synced before ask what to do with theirs ('deleted')
export async function deleteEverywhere({ api, memory }) {
  // fetch rejects only when the service is out of reach (no connection); its answers are errors of their own
  const reach = (call) => call.catch((e) => {
    throw e instanceof TypeError
      ? new Error('Delete everywhere needs a connection to your account, and it could not be reached. Nothing was deleted.') : e;
  });
  const me = await reach(api.me());
  if (!me) throw new Error('you are signed out');
  if (!me.saves) return;
  const seen = recall(memory, me.email)?.version;
  if (seen !== me.saves.version || !(await reach(api.deleteSaves(seen)))) {
    throw new Error('your account\'s saves changed on another device just now. Nothing was deleted; try again once they synced here.');
  }
  remember(memory, me.email, null, null);
}

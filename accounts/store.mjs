// ABOUTME: The accounts' files on disk: one folder per account (named by a hash of Google's sub) with its email and its saves (newest and
// ABOUTME: previous zip, version, hash), and one file per session named by a hash of its token. Writes are atomic and serialized per account.
import { createHash, randomBytes } from 'node:crypto';
import { mkdir, readFile, readdir, rename, rm, stat, writeFile } from 'node:fs/promises';
import { join } from 'node:path';

export const SESSION_DAYS = 30;
export const MAX_SESSION_DAYS = 90;   // a session ends this long after its sign-in, however often it is used
export const MAX_SESSIONS = 10;       // sessions per account; a sign-in past it ends the oldest
const DAY = 86400_000;
const TOKEN = /^[A-Za-z0-9_-]{43}$/;
const ID = /^[0-9a-f]{64}$/;

const sha256 = (text) => createHash('sha256').update(text).digest('hex');
const missing = (e) => e?.code === 'ENOENT';

async function readJson(path) {
  try {
    return JSON.parse(await readFile(path, 'utf8'));
  } catch (e) {
    if (missing(e)) return null;
    throw e;
  }
}

// a temporary file renamed over the old one: a crash leaves the old file or the new one, never half of one
async function writeAtomic(path, data) {
  const tmp = `${path}.${randomBytes(6).toString('hex')}.tmp`;
  await writeFile(tmp, data);
  await rename(tmp, path);
}

class Gone extends Error {
  constructor() {
    super('the account was deleted');
    this.code = 'gone';
  }
}

class Conflict extends Error {
  constructor(version) {
    super(`the saves on the server are at version ${version}`);
    this.code = 'conflict';
    this.version = version;
  }
}

export class Store {
  constructor(dir, { now = () => Date.now() } = {}) {
    this.dir = dir;
    this.now = now;
    this.queues = new Map();   // account id -> the promise its last queued change settles
    this.bytes = null;         // the promise of a Map: account id -> bytes of its saves files, counted from disk once
  }

  accountDir(id) {
    if (!ID.test(id)) throw new Error('not an account id');
    return join(this.dir, 'accounts', id);
  }
  sessionFile(token) { return join(this.dir, 'sessions', sessionName(token)); }

  // runs `work` after every change already queued for this account, so two requests never interleave their reads and writes
  serial(id, work) {
    const run = (this.queues.get(id) ?? Promise.resolve()).then(work, work);
    const settled = run.catch(() => {});
    this.queues.set(id, settled);
    settled.then(() => { if (this.queues.get(id) === settled) this.queues.delete(id); });
    return run;
  }

  accountId(sub) { return sha256(`google:${sub}`); }

  // the account of Google's `sub` (made on first sign-in); returns its id
  async signIn(sub, email) {
    const id = this.accountId(sub);
    return this.serial(id, async () => {
      const dir = this.accountDir(id);
      await mkdir(dir, { recursive: true });
      const old = await readJson(join(dir, 'account.json'));
      const now = this.now();
      await writeAtomic(join(dir, 'account.json'), JSON.stringify({
        email, created: old?.created ?? now, seen: now, gen: old?.gen ?? newGen(), sessions: old?.sessions ?? [],
      }));
      return id;
    });
  }

  // {email, created, seen, gen, sessions}, or null for an account that does not exist. `gen` is random per account made (and per sign
  // out everywhere): a session counts only while it carries its account's gen, so no session outlives the account it was made for
  // even when the same sub makes it again. `sessions`: the file names of its sessions, oldest first
  account(id) { return readJson(join(this.accountDir(id), 'account.json')); }

  // a new session of the account; throws an Error with code 'gone' when the account no longer exists. Past MAX_SESSIONS the oldest end
  startSession(id) {
    return this.serial(id, async () => {
      const acct = await this.account(id);
      if (!acct) throw new Gone();
      const token = randomBytes(32).toString('base64url');
      await mkdir(join(this.dir, 'sessions'), { recursive: true });
      const now = this.now();
      const s = { account: id, gen: acct.gen, created: now, renewed: now, expires: now + SESSION_DAYS * DAY };
      await writeAtomic(this.sessionFile(token), JSON.stringify(s));
      const live = [];
      for (const name of acct.sessions) if (await exists(join(this.dir, 'sessions', name))) live.push(name);
      live.push(sessionName(token));
      for (const name of live.splice(0, Math.max(0, live.length - MAX_SESSIONS))) await this.removeSession(join(this.dir, 'sessions', name));
      await writeAtomic(join(this.accountDir(id), 'account.json'), JSON.stringify({ ...acct, sessions: live }));
      return token;
    });
  }

  // {account, renewed, maxAge} for a session token, or null (unknown, ended, expired, or its account is gone or was made again). A
  // session used a day after its last renewal is renewed for another SESSION_DAYS, never past MAX_SESSION_DAYS from its sign-in
  // (`renewed`: this call did it, so the cookie can follow; `maxAge`: the seconds the cookie has left). Serialized per token, so an end
  // never races a renewal back to life
  session(token) {
    if (!TOKEN.test(String(token))) return Promise.resolve(null);
    const file = this.sessionFile(token);
    return this.serial(file, async () => {
      const s = await readJson(file);
      const now = this.now();
      if (!s || now >= s.expires || !(await this.current(s))) return null;
      const renewed = now - s.renewed >= DAY;
      const next = renewed ? { ...s, renewed: now, expires: Math.min(now + SESSION_DAYS * DAY, s.created + MAX_SESSION_DAYS * DAY) } : s;
      if (renewed) await writeAtomic(file, JSON.stringify(next));
      return { account: s.account, renewed, maxAge: Math.floor((next.expires - now) / 1000) };
    });
  }

  // whether a session's account exists and still has the session's gen
  async current(s) {
    return typeof s.gen === 'string' && s.gen !== '' && ID.test(String(s.account)) && s.gen === (await this.account(s.account))?.gen;
  }

  async sessionAccount(token) { return (await this.session(token))?.account ?? null; }

  endSession(token) {
    if (!TOKEN.test(String(token))) return Promise.resolve();
    return this.removeSession(this.sessionFile(token));
  }

  // removes a session file in its turn, after any renewal of it already queued
  removeSession(file) { return this.serial(file, () => rm(file, { force: true })); }

  // sign out everywhere: a new gen ends every session of the account at once; their files go too. The saves stay
  endAllSessions(id) {
    return this.serial(id, async () => {
      const acct = await this.account(id);
      if (!acct) return;
      await writeAtomic(join(this.accountDir(id), 'account.json'), JSON.stringify({ ...acct, gen: newGen(), sessions: [] }));
      for (const name of acct.sessions) await this.removeSession(join(this.dir, 'sessions', name));
    });
  }

  // {version, size, hash, uploaded} of the newest saves, or null before the first upload and after the saves were deleted
  async savesMeta(id) {
    const meta = await this.versionMeta(id);
    return meta?.deleted ? null : meta;
  }
  // saves.json as it is: after a deletion {version, deleted: true}, so the versions keep counting (a browser that saw an old version can
  // never match a new one by its number)
  versionMeta(id) { return readJson(join(this.accountDir(id), 'saves.json')); }

  // the zip of a version (default: the newest; `previous`: the one before it), or null when it is not kept. Each version has its own
  // file, written before saves.json names it and removed only two versions later, so a read never sees a half-replaced file
  async readSaves(id, { previous = false, version } = {}) {
    const meta = await this.savesMeta(id);
    const v = version ?? (meta && meta.version - (previous ? 1 : 0));
    if (!meta || !(v >= 1 && v <= meta.version && v >= meta.version - 1)) return null;
    try {
      return new Uint8Array(await readFile(join(this.accountDir(id), `saves-${v}.zip`)));
    } catch (e) {
      if (missing(e)) return null;
      throw e;
    }
  }

  // {version, bytes} of the newest saves, or null when there are none. Two uploads that land between reading the meta and the file
  // remove that file: the meta is read again once
  async readNewest(id) {
    for (let tries = 0; tries < 2; tries++) {
      const meta = await this.savesMeta(id);
      if (!meta) return null;
      const bytes = await this.readSaves(id, { version: meta.version });
      if (bytes) return { version: meta.version, bytes };
    }
    return null;
  }

  // Replaces the saves when the server's version is still `ifMatch` (null: there are none yet); the one it replaces stays as the
  // previous one. saves.json is the commit point: a crash before it leaves the old version whole (and a stray zip the next upload
  // writes over; every zip but the newest two, and any temporary file, goes after the commit). Returns the new meta; throws an Error with
  // code 'conflict' (and the server's version), or 'gone' when the account was deleted before this upload's turn
  writeSaves(id, bytes, { ifMatch, hash }) {
    return this.serial(id, async () => {
      const dir = this.accountDir(id);
      if (!(await this.account(id))) throw new Gone();
      const meta = await this.savesMeta(id);
      if ((meta?.version ?? null) !== ifMatch) throw new Conflict(meta?.version ?? null);
      const next = { version: ((await this.versionMeta(id))?.version ?? 0) + 1, size: bytes.length, hash, uploaded: this.now() };
      await writeAtomic(join(dir, `saves-${next.version}.zip`), bytes);
      await writeAtomic(join(dir, 'saves.json'), JSON.stringify(next));
      await this.dropZips(id, new Set([`saves-${next.version}.zip`, `saves-${next.version - 1}.zip`]));
      return next;
    });
  }

  // Deletes the saves (newest and previous) when the server's version is still `ifMatch`; the versions keep counting. Throws like
  // writeSaves
  deleteSaves(id, { ifMatch }) {
    return this.serial(id, async () => {
      if (!(await this.account(id))) throw new Gone();
      const meta = await this.savesMeta(id);
      if (!meta || meta.version !== ifMatch) throw new Conflict(meta?.version ?? null);
      await writeAtomic(join(this.accountDir(id), 'saves.json'), JSON.stringify({ version: meta.version + 1, deleted: true }));
      await this.dropZips(id, new Set());
    });
  }

  // removes every saves zip of an account but `keep`, and any temporary file, after saves.json committed; recounts its bytes
  async dropZips(id, keep) {
    const dir = this.accountDir(id);
    for (const name of await readdir(dir)) {
      if ((/^saves-\d+\.zip$/.test(name) && !keep.has(name)) || name.endsWith('.tmp')) await rm(join(dir, name), { force: true });
    }
    (await this.counted()).set(id, await zipBytes(dir));
  }

  // delete my data: the account's folder and every session of it (a session file that survives a race is dead anyway: its gen is gone)
  deleteAccount(id) {
    return this.serial(id, async () => {
      const acct = await this.account(id);
      await rm(this.accountDir(id), { recursive: true, force: true });
      (await this.counted()).delete(id);
      for (const name of acct?.sessions ?? []) await this.removeSession(join(this.dir, 'sessions', name));
    });
  }

  // removes the session files that have expired or whose account is gone or was made again
  async sweepSessions() {
    let names;
    try {
      names = await readdir(join(this.dir, 'sessions'));
    } catch (e) {
      if (missing(e)) return;
      throw e;
    }
    for (const name of names.filter((n) => n.endsWith('.json'))) {
      const path = join(this.dir, 'sessions', name);
      const s = await readJson(path);
      if (s && (this.now() >= s.expires || !(await this.current(s)))) await this.removeSession(path);
    }
  }

  // bytes of every account's saves files (the newest and previous versions, and any stray zip a crash left), counted from disk on first
  // use and kept up to date by each upload and deletion
  async savesBytes() {
    let total = 0;
    for (const n of (await this.counted()).values()) total += n;
    return total;
  }

  counted() {
    this.bytes ??= (async () => {
      const bytes = new Map();
      let ids;
      try {
        ids = await readdir(join(this.dir, 'accounts'));
      } catch (e) {
        if (missing(e)) return bytes;
        throw e;
      }
      for (const id of ids.filter((n) => ID.test(n))) bytes.set(id, await zipBytes(join(this.dir, 'accounts', id)));
      return bytes;
    })();
    this.bytes.catch(() => { this.bytes = null; });
    return this.bytes;
  }
}

const newGen = () => randomBytes(16).toString('hex');
const sessionName = (token) => `${sha256(token)}.json`;
const exists = (path) => stat(path).then(() => true, () => false);

// bytes of the saves zips in an account's folder
async function zipBytes(dir) {
  let total = 0;
  const zips = (await readdir(dir).catch(() => [])).filter((f) => /^saves-\d+\.zip$/.test(f));
  for (const f of zips) total += await stat(join(dir, f)).then((s) => s.size, () => 0);
  return total;
}

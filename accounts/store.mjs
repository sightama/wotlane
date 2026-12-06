// ABOUTME: The accounts' files on disk: one folder per account (named by a hash of Google's sub) with its email and its saves (newest and
// ABOUTME: previous zip, version, hash), and one file per session named by a hash of its token. Writes are atomic and serialized per account.
import { createHash, randomBytes } from 'node:crypto';
import { mkdir, readFile, readdir, rename, rm, stat, writeFile } from 'node:fs/promises';
import { join } from 'node:path';

export const SESSION_DAYS = 30;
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
  }

  accountDir(id) {
    if (!ID.test(id)) throw new Error('not an account id');
    return join(this.dir, 'accounts', id);
  }
  sessionFile(token) { return join(this.dir, 'sessions', `${sha256(token)}.json`); }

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
      await writeAtomic(join(dir, 'account.json'), JSON.stringify({ email, created: old?.created ?? now, seen: now }));
      return id;
    });
  }

  // {email, created, seen}, or null for an account that does not exist
  account(id) { return readJson(join(this.accountDir(id), 'account.json')); }

  async startSession(id) {
    const token = randomBytes(32).toString('base64url');
    await mkdir(join(this.dir, 'sessions'), { recursive: true });
    const now = this.now();
    await writeAtomic(this.sessionFile(token), JSON.stringify({ account: id, renewed: now, expires: now + SESSION_DAYS * DAY }));
    return token;
  }

  // {account, renewed} for a session token, or null (unknown, ended, expired, or the account is gone). A session used a day after its
  // last renewal is renewed for another SESSION_DAYS (`renewed`: this call did it, so the cookie can follow). Serialized per token, so an
  // end never races a renewal back to life
  session(token) {
    if (!TOKEN.test(String(token))) return Promise.resolve(null);
    const file = this.sessionFile(token);
    return this.serial(file, async () => {
      const s = await readJson(file);
      const now = this.now();
      if (!s || now >= s.expires || !(await this.account(s.account))) return null;
      const renewed = now - s.renewed >= DAY;
      if (renewed) await writeAtomic(file, JSON.stringify({ ...s, renewed: now, expires: now + SESSION_DAYS * DAY }));
      return { account: s.account, renewed };
    });
  }

  async sessionAccount(token) { return (await this.session(token))?.account ?? null; }

  endSession(token) {
    if (!TOKEN.test(String(token))) return Promise.resolve();
    const file = this.sessionFile(token);
    return this.serial(file, () => rm(file, { force: true }));
  }

  // {version, size, hash, uploaded} of the newest saves, or null before the first upload
  savesMeta(id) { return readJson(join(this.accountDir(id), 'saves.json')); }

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
      const next = { version: (meta?.version ?? 0) + 1, size: bytes.length, hash, uploaded: this.now() };
      await writeAtomic(join(dir, `saves-${next.version}.zip`), bytes);
      await writeAtomic(join(dir, 'saves.json'), JSON.stringify(next));
      const keep = new Set([`saves-${next.version}.zip`, `saves-${next.version - 1}.zip`]);
      for (const name of await readdir(dir)) {
        if ((/^saves-\d+\.zip$/.test(name) && !keep.has(name)) || name.endsWith('.tmp')) await rm(join(dir, name), { force: true });
      }
      return next;
    });
  }

  // delete my data: the account's folder and every session of it
  deleteAccount(id) {
    return this.serial(id, async () => {
      await rm(this.accountDir(id), { recursive: true, force: true });
      await this.sweepSessions((s) => s.account === id);
    });
  }

  // removes the session files `drop` picks (default: the expired ones)
  async sweepSessions(drop = (s) => this.now() >= s.expires) {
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
      if (s && drop(s)) await rm(path, { force: true });
    }
  }

  // bytes of every account's saves files (the newest and previous versions, and any stray zip a crash left)
  async savesBytes() {
    let ids;
    try {
      ids = await readdir(join(this.dir, 'accounts'));
    } catch (e) {
      if (missing(e)) return 0;
      throw e;
    }
    let total = 0;
    for (const id of ids.filter((n) => ID.test(n))) {
      const dir = join(this.dir, 'accounts', id);
      const zips = (await readdir(dir).catch(() => [])).filter((f) => /^saves-\d+\.zip$/.test(f));
      for (const f of zips) total += await stat(join(dir, f)).then((s) => s.size, () => 0);
    }
    return total;
  }
}

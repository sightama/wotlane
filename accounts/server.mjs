// ABOUTME: The accounts service's HTTP routes under /api: sign in with Google (its form POST) or the dev identity, sessions in a cookie,
// ABOUTME: the account's saves with versions, sign out and delete my data. Caps, rate limits and CSRF checks are here; storage is store.mjs.
import { createServer } from 'node:http';
import { isIP } from 'node:net';
import { verifyIdToken } from './google_token.mjs';
import { signinPage } from './signin_page.mjs';

const COOKIE = 'wl_account';
const SESSION_SECONDS = 30 * 86400;
const MAX_FORM = 16 << 10;
const HASH = /^[0-9a-f]{64}$/;
const ZIP_MAGIC = [0x50, 0x4b, 0x03, 0x04];
const EMAIL = /^[^\s@]{1,64}@[^\s@]{1,190}$/;

class HttpError extends Error {
  constructor(status, message, body) {
    super(message);
    Object.assign(this, { status, body });
  }
}

// at most `limit` events per key in a sliding window of `windowMs`
class RateLimit {
  constructor(limit, windowMs, now) {
    Object.assign(this, { limit, windowMs, now });
    this.seen = new Map();
    this.pruned = now();
  }

  allow(key) {
    const now = this.now();
    const recent = (this.seen.get(key) ?? []).filter((t) => now - t < this.windowMs);
    if (recent.length >= this.limit) {
      this.seen.set(key, recent);
      return false;
    }
    recent.push(now);
    this.seen.set(key, recent);
    if (now - this.pruned >= this.windowMs) this.prune(now);
    return true;
  }

  // drops the keys with nothing left in the window, once a window, so the map holds only recent clients
  prune(now) {
    this.pruned = now;
    for (const [key, times] of this.seen) if (!times.some((t) => now - t < this.windowMs)) this.seen.delete(key);
  }
}

function cookies(req) {
  const out = {};
  for (const part of (req.headers.cookie ?? '').split(';')) {
    const i = part.indexOf('=');
    if (i > 0) out[part.slice(0, i).trim()] = part.slice(i + 1).trim();
  }
  return out;
}

const sessionCookie = (token, maxAge) => `${COOKIE}=${token}; HttpOnly; Secure; SameSite=Lax; Path=/api; Max-Age=${maxAge}`;

// the body, refused with 413 as soon as it passes `max` bytes (a huge upload is never held in memory)
async function body(req, max) {
  const declared = Number(req.headers['content-length']);
  if (declared > max) throw new HttpError(413, 'too large');
  const chunks = [];
  let n = 0;
  for await (const chunk of req) {
    n += chunk.length;
    if (n > max) throw new HttpError(413, 'too large');
    chunks.push(chunk);
  }
  return Buffer.concat(chunks);
}

// `store`: a Store; `keys`: {get()} giving Google's key set; `clientId`: the OAuth client id (null: Google sign-in off); `devIdentity`: the
// test identity provider (POST /api/auth/dev signs in as any email; only for a service on 127.0.0.1, wotlane_accounts.mjs enforces it)
export function createAccountsServer({
  store, keys, clientId, devIdentity = false, page = '/', origin = 'https://playwotm.com', now = () => Date.now(), log = () => {},
  maxSaves = 512 << 10, maxTotal = 2 * 2 ** 30, signInsPerMinute = 10, newAccountsPerDay = 20, uploadsPerHour = 30,
}) {
  const signIns = new RateLimit(signInsPerMinute, 60_000, now);
  const newAccounts = new RateLimit(newAccountsPerDay, 86400_000, now);
  const uploads = new RateLimit(uploadsPerHour, 3600_000, now);
  const on = Boolean(clientId || devIdentity);

  // the client's address: what Caddy (a peer on this machine) puts in CF-Connecting-IP, when that is an address; otherwise the peer
  const address = (req) => {
    const peer = String(req.socket.remoteAddress ?? '');
    const said = String(req.headers['cf-connecting-ip'] ?? '');
    const local = peer === '::1' || peer.startsWith('127.') || peer.startsWith('::ffff:127.');
    return local && isIP(said) ? said : peer;
  };

  function needHeader(req) {
    if (req.headers['x-wotlane'] !== '1') throw new HttpError(403, 'missing X-Wotlane header');
  }

  // the signed-in account's id; a session the store just renewed gets a fresh cookie on `res`
  async function account(req, res) {
    const token = cookies(req)[COOKIE];
    const s = await store.session(token);
    if (!s) throw new HttpError(401, 'not signed in');
    if (s.renewed) res.setHeader('set-cookie', sessionCookie(token, SESSION_SECONDS));
    return s.account;
  }

  // signs `sub` in (a new account counts against the address's daily cap) and returns the Set-Cookie of a new session
  async function signIn(req, sub, email) {
    if (!(await store.account(store.accountId(sub))) && !newAccounts.allow(address(req))) throw new HttpError(429, 'too many new accounts');
    const id = await store.signIn(sub, email);
    return sessionCookie(await store.startSession(id), SESSION_SECONDS);
  }

  async function googleForm(req, res) {
    const back = (error) => res.writeHead(303, { location: `/api/signin?error=${error}` }).end();
    let cookie;
    try {
      if (!signIns.allow(address(req))) return back('busy');
      const form = new URLSearchParams((await body(req, MAX_FORM)).toString('utf8'));
      const csrf = form.get('g_csrf_token');
      if (!csrf || csrf !== cookies(req).g_csrf_token) return back('csrf');
      const who = verifyIdToken(form.get('credential') ?? '', { clientId, keys: await keys.get(), now: now() / 1000 });
      cookie = await signIn(req, who.sub, who.email);
    } catch (e) {
      log(`google sign-in refused: ${e.message}`);
      return back(e.status === 429 ? 'busy' : 'refused');
    }
    res.writeHead(303, { location: page, 'set-cookie': cookie }).end();
  }

  async function devForm(req, res) {
    // Caddy sets CF-Connecting-IP on everything it forwards: a request that has it came from the public site, never a local test
    if (req.headers['cf-connecting-ip'] !== undefined) throw new HttpError(404, 'not found');
    needHeader(req);
    if (!signIns.allow(address(req))) throw new HttpError(429, 'too many sign-ins');
    let email;
    try { ({ email } = JSON.parse((await body(req, MAX_FORM)).toString('utf8'))); } catch { throw new HttpError(400, 'not JSON'); }
    if (typeof email !== 'string' || !EMAIL.test(email)) throw new HttpError(400, 'not an email address');
    res.writeHead(204, { 'set-cookie': await signIn(req, `dev:${email}`, email) }).end();
  }

  async function me(req, res) {
    const id = await account(req, res);
    if (req.method === 'DELETE') {
      needHeader(req);
      await store.deleteAccount(id);
      log('account deleted');
      return res.writeHead(204, { 'set-cookie': sessionCookie('', 0) }).end();
    }
    const who = await store.account(id);
    if (!who) throw new HttpError(401, 'not signed in');   // deleted since the session was read
    const { email } = who;
    const meta = await store.savesMeta(id);
    json(res, 200, { email, saves: meta && { version: meta.version, size: meta.size, hash: meta.hash, uploaded: meta.uploaded } });
  }

  async function saves(req, res) {
    const id = await account(req, res);
    if (req.method === 'GET') {
      const newest = await store.readNewest(id);
      if (!newest) throw new HttpError(404, 'no saves');
      return res.writeHead(200, { 'content-type': 'application/zip', etag: `"${newest.version}"` }).end(newest.bytes);
    }
    needHeader(req);
    const ifMatch = /^"(\d+)"$/.exec(req.headers['if-match'] ?? '')?.[1];
    const first = req.headers['if-none-match'] === '*';
    if (!ifMatch && !first) throw new HttpError(428, 'an upload names the version it replaces (If-Match) or If-None-Match: *');
    const hash = req.headers['x-saves-hash'];
    if (!HASH.test(hash ?? '')) throw new HttpError(400, 'X-Saves-Hash is not a SHA-256');
    if (!uploads.allow(id)) throw new HttpError(429, 'too many uploads');
    const bytes = await body(req, maxSaves);
    if (bytes.length < 4 || ZIP_MAGIC.some((b, i) => bytes[i] !== b)) throw new HttpError(400, 'not a zip');
    // a soft cap: uploads of different accounts that pass this check together can go over it by a few maxSaves, which is fine for a
    // limit that only keeps the disk from filling
    if ((await store.savesBytes()) + bytes.length > maxTotal) {
      log('disk cap reached: upload refused');
      throw new HttpError(507, 'the server has no room for saves now');
    }
    try {
      const meta = await store.writeSaves(id, new Uint8Array(bytes), { ifMatch: first ? null : Number(ifMatch), hash });
      json(res, 200, meta);
    } catch (e) {
      if (e.code === 'conflict') throw new HttpError(412, e.message, { version: e.version });
      if (e.code === 'gone') throw new HttpError(401, 'not signed in');
      throw e;
    }
  }

  function signin(req, res) {
    const error = new URL(req.url, 'http://x').searchParams.get('error');
    res.writeHead(200, { 'content-type': 'text/html; charset=utf-8' })
      .end(signinPage({ clientId, loginUri: `${origin}/api/auth/google`, devIdentity, error }));
  }

  async function logout(req, res) {
    needHeader(req);
    await store.endSession(cookies(req)[COOKIE]);
    res.writeHead(204, { 'set-cookie': sessionCookie('', 0) }).end();
  }

  const routes = {
    '/api/config': { GET: (req, res) => json(res, 200, { google_client_id: clientId ?? null, dev_identity: Boolean(devIdentity) }) },
    '/api/signin': { GET: signin },
    '/api/auth/google': clientId ? { POST: googleForm } : null,
    '/api/auth/dev': devIdentity ? { POST: devForm } : null,
    '/api/auth/logout': { POST: logout },
    '/api/me': { GET: me, DELETE: me },
    '/api/saves': { GET: saves, PUT: saves },
  };

  return createServer(async (req, res) => {
    res.setHeader('cache-control', 'no-store');
    let path = '';
    try {
      try { path = new URL(req.url, 'http://x').pathname; } catch { throw new HttpError(400, 'bad request'); }
      const route = on ? routes[path] : null;
      if (!route) throw new HttpError(404, 'not found');
      const handler = route[req.method];
      if (!handler) throw new HttpError(405, 'method not allowed');
      await handler(req, res);
    } catch (e) {
      if (!(e instanceof HttpError)) log(`${req.method} ${path} failed: ${e.stack ?? e}`);
      const status = e instanceof HttpError ? e.status : 500;
      if (!res.headersSent) json(res, status, { error: e instanceof HttpError ? e.message : 'server error', ...e.body });
      else res.destroy();
    }
  });
}

function json(res, status, value) {
  res.writeHead(status, { 'content-type': 'application/json' }).end(JSON.stringify(value));
}

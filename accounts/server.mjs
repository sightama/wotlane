// ABOUTME: The accounts service's HTTP routes under /api: sign in with Google (its form POST) or the dev identity, sessions in a cookie,
// ABOUTME: the account's saves with versions, sign out (here or everywhere) and delete my data. Caps, rate limits and CSRF checks are here.
import { randomBytes } from 'node:crypto';
import { createServer } from 'node:http';
import { isIP } from 'node:net';
import { verifyIdToken } from './google_token.mjs';
import { SESSION_DAYS } from './store.mjs';
import { signinPage, signinHeaders } from './signin_page.mjs';

// __Host- cookies: the browser takes them only from this host (Secure, Path=/, no Domain), so a sibling subdomain cannot set or replace them
const COOKIE = '__Host-wl_account';
const NONCE_COOKIE = '__Host-wl_nonce';
const NONCE_SECONDS = 600;
const MAX_FORM = 16 << 10;
const HASH = /^[0-9a-f]{64}$/;
const ZIP_MAGIC = [0x50, 0x4b, 0x03, 0x04];
const EMAIL = /^[^\s@]{1,64}@[^\s@]{1,190}$/;

class HttpError extends Error {
  constructor(status, message, body, headers) {
    super(message);
    Object.assign(this, { status, body, headers });
  }
}

// at most `limit` events per key in a sliding window of `windowMs`, for at most `maxKeys` keys: past that the least recently seen key is
// forgotten, so a flood of addresses costs a bounded amount of memory (and only lets the flood's own oldest addresses start over)
export class RateLimit {
  constructor(limit, windowMs, now, maxKeys) {
    Object.assign(this, { limit, windowMs, now, maxKeys });
    this.seen = new Map();
    this.pruned = now();
  }

  allow(key) {
    const now = this.now();
    const recent = (this.seen.get(key) ?? []).filter((t) => now - t < this.windowMs);
    this.seen.delete(key);   // set again below, last: the map's order is least recently seen first
    if (recent.length >= this.limit) {
      this.seen.set(key, recent);
      return false;
    }
    recent.push(now);
    this.seen.set(key, recent);
    if (now - this.pruned >= this.windowMs) this.prune(now);
    // least recently seen first, so this drops one key per new one at the cap, never walking the rest
    for (const oldest of this.seen.keys()) {
      if (this.seen.size <= this.maxKeys) break;
      this.seen.delete(oldest);
    }
    return true;
  }

  // drops the keys with nothing left in the window, once a window, so the map holds only recent clients
  prune(now) {
    this.pruned = now;
    for (const [key, times] of this.seen) if (!times.some((t) => now - t < this.windowMs)) this.seen.delete(key);
  }
}

// the request's cookies by name; of a name sent twice the first counts
function cookies(req) {
  const out = Object.create(null);
  for (const part of (req.headers.cookie ?? '').split(';')) {
    const i = part.indexOf('=');
    const name = part.slice(0, i).trim();
    if (i > 0 && !(name in out)) out[name] = part.slice(i + 1).trim();
  }
  return out;
}

const sessionCookie = (token, maxAge) => `${COOKIE}=${token}; HttpOnly; Secure; SameSite=Lax; Path=/; Max-Age=${maxAge}`;
// Google's form POST comes from accounts.google.com, a cross-site request that a Lax cookie would not come with
const nonceCookie = (nonce, maxAge) => `${NONCE_COOKIE}=${nonce}; HttpOnly; Secure; SameSite=None; Path=/; Max-Age=${maxAge}`;

// the key an address is rate limited by: an IPv4 address (also written as IPv6), or the /64 of an IPv6 one, which one client usually holds whole
function limitKey(addr) {
  const mapped = /^::ffff:(?:(\d+\.\d+\.\d+\.\d+)|([0-9a-f]{1,4}):([0-9a-f]{1,4}))$/i.exec(addr);
  if (mapped) {
    if (mapped[1]) return mapped[1];
    const [hi, lo] = [parseInt(mapped[2], 16), parseInt(mapped[3], 16)];
    return `${hi >> 8}.${hi & 255}.${lo >> 8}.${lo & 255}`;
  }
  if (isIP(addr) !== 6) return addr;
  const [head, tail = ''] = addr.toLowerCase().split('::');
  const left = head ? head.split(':') : [];
  const right = addr.includes('::') && tail ? tail.split(':') : [];
  const groups = [...left, ...Array(Math.max(0, 8 - left.length - right.length)).fill('0'), ...right];
  return `${groups.slice(0, 4).map((g) => parseInt(g, 16).toString(16)).join(':')}::/64`;
}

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
// `maxUploadsInFlight`: upload bodies read at once (each holds up to maxSaves in memory); `requestTimeoutMs`: a request whose body has not
// all come by then is cut off; `rateLimitKeys`: addresses (or accounts) each rate limit remembers
export function createAccountsServer({
  store, keys, clientId, devIdentity = false, page = '/', origin = 'https://playwotm.com', now = () => Date.now(), log = () => {},
  maxSaves = 512 << 10, maxTotal = 2 * 2 ** 30, signInsPerMinute = 10, newAccountsPerDay = 20, uploadsPerHour = 30,
  maxUploadsInFlight = 16, requestTimeoutMs = 30_000, rateLimitKeys = 20_000,
}) {
  const signIns = new RateLimit(signInsPerMinute, 60_000, now, rateLimitKeys);
  const newAccounts = new RateLimit(newAccountsPerDay, 86400_000, now, rateLimitKeys);
  const uploads = new RateLimit(uploadsPerHour, 3600_000, now, rateLimitKeys);
  const uploading = new Set();   // accounts with an upload body being read
  const on = Boolean(clientId || devIdentity);

  // the client's address: what Caddy (a peer on this machine) puts in CF-Connecting-IP, when that is an address; otherwise the peer
  const address = (req) => {
    const peer = String(req.socket.remoteAddress ?? '');
    const said = String(req.headers['cf-connecting-ip'] ?? '');
    const local = peer === '::1' || peer.startsWith('127.') || peer.startsWith('::ffff:127.');
    return limitKey(local && isIP(said) ? said : peer);
  };

  function needHeader(req) {
    if (req.headers['x-wotlane'] !== '1') throw new HttpError(403, 'missing X-Wotlane header');
  }

  // the signed-in account's id; a session the store just renewed gets a fresh cookie on `res`
  async function account(req, res) {
    const token = cookies(req)[COOKIE];
    const s = await store.session(token);
    if (!s) throw new HttpError(401, 'not signed in');
    if (s.renewed) res.setHeader('set-cookie', sessionCookie(token, s.maxAge));
    return s.account;
  }

  // signs `sub` in (a new account counts against the address's daily cap) and returns the Set-Cookie of a new session. A session this
  // browser already sent ends: a sign-in never leaves the one it replaces alive
  async function signIn(req, sub, email) {
    if (!(await store.account(store.accountId(sub))) && !newAccounts.allow(address(req))) throw new HttpError(429, 'too many new accounts');
    const id = await store.signIn(sub, email);
    await store.endSession(cookies(req)[COOKIE]);
    return sessionCookie(await store.startSession(id), SESSION_DAYS * 86400);
  }

  // the credential checked against Google's keys, fetched again once when it names a key they did not list
  async function verify(credential, nonce) {
    const check = async (fresh) => verifyIdToken(credential, { clientId, keys: await keys.get({ fresh }), now: now() / 1000, nonce });
    try {
      return await check(false);
    } catch (e) {
      if (e.code !== 'unknown-key') throw e;
      return check(true);
    }
  }

  async function googleForm(req, res) {
    const back = (error) => res.writeHead(303, { location: `/api/signin?error=${error}`, 'set-cookie': nonceCookie('', 0) }).end();
    let cookie;
    try {
      if (!signIns.allow(address(req))) return back('busy');
      const form = new URLSearchParams((await body(req, MAX_FORM)).toString('utf8'));
      const jar = cookies(req);
      const csrf = form.get('g_csrf_token');
      if (!csrf || csrf !== jar.g_csrf_token) return back('csrf');
      if (!jar[NONCE_COOKIE]) return back('csrf');
      const who = await verify(form.get('credential') ?? '', jar[NONCE_COOKIE]);
      cookie = await signIn(req, who.sub, who.email);
    } catch (e) {
      log(`google sign-in refused: ${e.message}`);
      return back(e.status === 429 ? 'busy' : 'refused');
    }
    res.writeHead(303, { location: page, 'set-cookie': [cookie, nonceCookie('', 0)] }).end();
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
    if (req.method === 'DELETE') needHeader(req);
    const id = await account(req, res);
    if (req.method === 'DELETE') {
      await store.deleteAccount(id);
      log('account deleted');
      return res.writeHead(204, { 'set-cookie': sessionCookie('', 0) }).end();
    }
    const who = await store.account(id);
    if (!who) throw new HttpError(401, 'not signed in');   // deleted since the session was read
    const { email } = who;
    const meta = await store.versionMeta(id);
    // `deleted`: the version the saves were deleted at, while no saves came since (a browser that synced an older one asks what to do)
    json(res, 200, {
      email, saves: meta && !meta.deleted ? { version: meta.version, size: meta.size, hash: meta.hash, uploaded: meta.uploaded } : null,
      deleted: meta?.deleted ? meta.version : null,
    });
  }

  async function saves(req, res) {
    if (req.method !== 'GET') needHeader(req);
    const id = await account(req, res);
    if (req.method === 'GET') {
      const newest = await store.readNewest(id);
      if (!newest) throw new HttpError(404, 'no saves');
      return res.writeHead(200, { 'content-type': 'application/zip', etag: `"${newest.version}"` }).end(newest.bytes);
    }
    const ifMatch = /^"(\d+)"$/.exec(req.headers['if-match'] ?? '')?.[1];
    if (req.method === 'DELETE') {
      if (!ifMatch) throw new HttpError(428, 'a deletion names the version it deletes (If-Match)');
      if (!uploads.allow(id)) throw new HttpError(429, 'too many changes to the saves');
      try {
        await store.deleteSaves(id, { ifMatch: Number(ifMatch) });
      } catch (e) {
        throw savesError(e);
      }
      log('saves deleted');
      return res.writeHead(204).end();
    }
    const first = req.headers['if-none-match'] === '*';
    if (!ifMatch && !first) throw new HttpError(428, 'an upload names the version it replaces (If-Match) or If-None-Match: *');
    const hash = req.headers['x-saves-hash'];
    if (!HASH.test(hash ?? '')) throw new HttpError(400, 'X-Saves-Hash is not a SHA-256');
    if (uploading.has(id)) throw new HttpError(429, 'another upload of this account is still coming in');
    if (uploading.size >= maxUploadsInFlight) throw new HttpError(503, 'the server is busy, try again shortly', undefined, { 'retry-after': '5' });
    if (!uploads.allow(id)) throw new HttpError(429, 'too many uploads');
    uploading.add(id);
    let bytes;
    try {
      bytes = await body(req, maxSaves);
    } finally {
      uploading.delete(id);
    }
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
      throw savesError(e);
    }
  }

  // a store refusal of a saves change, as the HTTP answer: the server's version for a stale one, signed out for a deleted account
  function savesError(e) {
    if (e.code === 'conflict') return new HttpError(412, e.message, { version: e.version });
    if (e.code === 'gone') return new HttpError(401, 'not signed in');
    return e;
  }

  // the page, with a new nonce in its cookie that Google puts in the token it posts back
  function signin(req, res) {
    const error = new URL(req.url, 'http://x').searchParams.get('error');
    const nonce = randomBytes(32).toString('base64url');
    res.writeHead(200, { 'content-type': 'text/html; charset=utf-8', ...signinHeaders({ devIdentity }), 'set-cookie': nonceCookie(nonce, NONCE_SECONDS) })
      .end(signinPage({ clientId, loginUri: `${origin}/api/auth/google`, devIdentity, error, nonce }));
  }

  async function logout(req, res) {
    needHeader(req);
    await store.endSession(cookies(req)[COOKIE]);
    res.writeHead(204, { 'set-cookie': sessionCookie('', 0) }).end();
  }

  // ends every session of the account, on every device (one left signed in somewhere the player no longer controls); the saves stay
  async function logoutEverywhere(req, res) {
    needHeader(req);
    await store.endAllSessions(await account(req, res));
    res.writeHead(204, { 'set-cookie': sessionCookie('', 0) }).end();
  }

  const routes = {
    '/api/config': { GET: (req, res) => json(res, 200, { google_client_id: clientId ?? null, dev_identity: Boolean(devIdentity) }) },
    '/api/signin': { GET: signin },
    '/api/auth/google': clientId ? { POST: googleForm } : null,
    '/api/auth/dev': devIdentity ? { POST: devForm } : null,
    '/api/auth/logout': { POST: logout },
    '/api/auth/logout-everywhere': { POST: logoutEverywhere },
    '/api/me': { GET: me, DELETE: me },
    '/api/saves': { GET: saves, PUT: saves, DELETE: saves },
  };

  const server = createServer({ requestTimeout: requestTimeoutMs, headersTimeout: Math.min(10_000, requestTimeoutMs),
    connectionsCheckingInterval: Math.min(1000, requestTimeoutMs) }, async (req, res) => {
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
      if (!res.headersSent) json(res, status, { error: e instanceof HttpError ? e.message : 'server error', ...e.body }, e.headers);
      else res.destroy();
    }
  });
  // how many keys the rate limits hold, for the check that a flood of addresses cannot grow them without end
  server.rateLimitKeys = () => signIns.seen.size + newAccounts.seen.size + uploads.seen.size;
  return server;
}

function json(res, status, value, headers = {}) {
  res.writeHead(status, { 'content-type': 'application/json', ...headers }).end(JSON.stringify(value));
}

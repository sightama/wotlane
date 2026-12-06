// ABOUTME: Checks a Google ID token (the JWT Sign In With Google posts) the way Google's "verify the ID token" guide lists: RS256 signature
// ABOUTME: by one of Google's published keys, audience, issuer, expiry, verified email. GoogleKeys fetches and caches those keys.
import { createPublicKey, createVerify } from 'node:crypto';

export const GOOGLE_KEYS_URL = 'https://www.googleapis.com/oauth2/v3/certs';
const ISSUERS = ['accounts.google.com', 'https://accounts.google.com'];

const fail = (reason) => { throw new Error(`ID token refused: ${reason}`); };

function part(text, what) {
  try {
    return JSON.parse(Buffer.from(text, 'base64url').toString('utf8'));
  } catch {
    return fail(`the token's ${what} is not readable`);
  }
}

// `keys`: Google's JWK set ({keys: [...]}); `now`: seconds since 1970. Returns {sub, email}; throws an Error naming the failed check
export function verifyIdToken(jwt, { clientId, keys, now }) {
  const parts = String(jwt).split('.');
  if (parts.length !== 3 || parts.some((p) => !p)) fail('not a token');
  const header = part(parts[0], 'header');
  const claims = part(parts[1], 'body');
  if (header.alg !== 'RS256') fail('the algorithm is not RS256');
  const jwk = keys?.keys?.find((k) => k.kid === header.kid);
  if (!jwk) fail('signed with a key Google does not list');
  const signed = createVerify('RSA-SHA256').update(`${parts[0]}.${parts[1]}`)
    .verify(createPublicKey({ key: jwk, format: 'jwk' }), Buffer.from(parts[2], 'base64url'));
  if (!signed) fail('the signature does not match');
  const audiences = Array.isArray(claims.aud) ? claims.aud : [claims.aud];
  if (!audiences.includes(clientId)) fail('the audience is another client');
  if (!ISSUERS.includes(claims.iss)) fail('the issuer is not Google');
  if (!(typeof claims.exp === 'number' && claims.exp > now)) fail('expired');
  if (typeof claims.sub !== 'string' || !claims.sub) fail('no sub');
  if (typeof claims.email !== 'string' || !claims.email || claims.email_verified !== true) fail('no verified email');
  return { sub: claims.sub, email: claims.email };
}

// Google's keys, fetched on first use and again once their Cache-Control max-age has passed (Google rotates them). A failed refetch keeps
// the keys it had, so a short outage at Google does not stop sign-ins with keys that are still good. After a failure the next try waits
// RETRY_S (with no keys, sign-ins fail at once meanwhile); requests at the same moment share one fetch, which gives up after FETCH_MS
const RETRY_S = 60;
const FETCH_MS = 5000;

export class GoogleKeys {
  constructor({ fetchFn = fetch, now = () => Date.now() / 1000, url = GOOGLE_KEYS_URL } = {}) {
    Object.assign(this, { fetchFn, now, url });
    this.keys = null;
    this.until = 0;
    this.failure = null;     // the error of the last fetch, while the next try waits
    this.inflight = null;
  }

  get() {
    if (this.now() < this.until) {
      if (this.keys) return Promise.resolve(this.keys);
      if (this.failure) return Promise.reject(this.failure);
    }
    this.inflight ??= this.fetchKeys().finally(() => { this.inflight = null; });
    return this.inflight;
  }

  async fetchKeys() {
    try {
      const res = await this.fetchFn(this.url, { signal: AbortSignal.timeout(FETCH_MS) });
      if (!res.ok) throw new Error(`HTTP ${res.status}`);
      const keys = await res.json();
      if (!Array.isArray(keys?.keys)) throw new Error('no key list');
      const maxAge = Number(/max-age=(\d+)/.exec(res.headers.get('cache-control') ?? '')?.[1] ?? 3600);
      this.keys = keys;
      this.failure = null;
      this.until = this.now() + maxAge;
    } catch (e) {
      this.until = this.now() + RETRY_S;
      if (!this.keys) throw (this.failure = new Error(`Google's keys could not be fetched: ${e.message}`));
    }
    return this.keys;
  }
}

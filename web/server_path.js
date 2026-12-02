// ABOUTME: Which host the lobby and match WebSockets use: the page's own (through Cloudflare) or the direct hostname that skips it.
// ABOUTME: Picks an arm per browser (an A/B), checks the direct host answers and falls back to the proxied one if it does not.

// the share of browsers given the direct hostname; the others stay on the proxied site, so the two paths can be compared
export const DIRECT_SHARE = 0.5;
const STORE_KEY = 'wotlane.path';
const DIRECT_HOSTS = { 'playwotm.com': 'ws.playwotm.com' };
const LOCAL_HOSTS = ['localhost', '127.0.0.1'];

// the direct hostname of a site's host ('' when it has none: a local page, an old address)
export function directHost(hostname) {
  return DIRECT_HOSTS[hostname] ?? '';
}

// 'direct' or 'proxied': ?path= forces it, else the arm this browser was given before, else a random share (DIRECT_SHARE) gets direct.
// Without a direct hostname everyone is proxied
export function chooseArm({ search, stored, random, direct }) {
  if (!direct) return 'proxied';
  const asked = new URLSearchParams(search).get('path');
  if (asked === 'direct' || asked === 'proxied') return asked;
  if (stored === 'direct' || stored === 'proxied') return stored;
  return random() < DIRECT_SHARE ? 'direct' : 'proxied';
}

// the visitor's country from Cloudflare's /cdn-cgi/trace text (loc=XX), '' when it does not hold a country code
export function countryFromTrace(text) {
  const m = /^loc=([A-Za-z0-9]{2})$/m.exec(text);
  return m ? m[1].toUpperCase() : '';
}

const wait = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

export class ServerPath {
  // `WebSocketCtor` and `fetchFn` are the browser's, passed in so tests can fake them; `storage` is localStorage (may throw or be missing)
  constructor({ location, WebSocketCtor, fetchFn, storage, random = Math.random, timeoutMs = 3000 }) {
    this.WebSocketCtor = WebSocketCtor;
    this.fetchFn = fetchFn;
    this.timeoutMs = timeoutMs;
    this.fellBack = false;
    this.country = '';
    const scheme = location.protocol === 'https:' ? 'wss://' : 'ws://';
    const params = new URLSearchParams(location.search);
    const local = LOCAL_HOSTS.includes(location.hostname);
    // a local page may point at servers of its own (?server= proxied, ?direct= direct); a public page's link can't move its players
    this.proxiedBase = (local && params.get('server')?.replace(/\/$/, '')) || scheme + location.host;
    const direct = local ? params.get('direct')?.replace(/\/$/, '') ?? '' : directHost(location.hostname) && scheme + directHost(location.hostname);
    this.directBase = direct || '';
    let stored = null;
    try { stored = storage?.getItem(STORE_KEY) ?? null; } catch { /* private window */ }
    this.arm = chooseArm({ search: location.search, stored, random, direct: this.directBase });
    if (this.directBase && !params.get('path') && stored !== this.arm) {
      try { storage?.setItem(STORE_KEY, this.arm); } catch { /* private window: the arm is drawn again next time */ }
    }
    this.readyPromise = null;
  }

  // resolves once the arm is settled: the direct hostname answered, or the page fell back; never rejects
  ready() {
    this.readyPromise ??= this.settle();
    return this.readyPromise;
  }

  async settle() {
    if (this.arm !== 'direct') return;
    const [answered, country] = await Promise.all([this.probe(), this.readCountry()]);
    this.country = country;
    if (!answered) this.markFailed();
  }

  // true when the direct hostname's lobby socket opens within the timeout
  probe() {
    return new Promise((resolve) => {
      let ws;
      const done = (ok) => {
        clearTimeout(timer);
        try { ws?.close(); } catch { /* already closed */ }
        resolve(ok);
      };
      const timer = setTimeout(() => done(false), this.timeoutMs);
      try {
        ws = new this.WebSocketCtor(this.directBase + '/lobby');
        ws.onopen = () => done(true);
        ws.onerror = () => done(false);
        ws.onclose = () => done(false);
      } catch {
        done(false);
      }
    });
  }

  // the page's country from Cloudflare's trace (same-origin, answered by the edge: no address is read or kept), '' when unknown
  async readCountry() {
    try {
      const reply = await Promise.race([this.fetchFn('/cdn-cgi/trace', { cache: 'no-store' }), wait(this.timeoutMs).then(() => null)]);
      return reply?.ok ? countryFromTrace(await reply.text()) : '';
    } catch {
      return '';
    }
  }

  markFailed() {
    this.arm = 'proxied';
    this.fellBack = true;
  }

  // before a match: the direct hostname must still answer, else the match goes the proxied way
  async recheck() {
    if (this.arm === 'direct' && !(await this.probe())) this.markFailed();
  }

  url(path) {
    return (this.arm === 'direct' ? this.directBase : this.proxiedBase) + path;
  }

  // what the HELLO says of this page: the path taken and, on the direct one (no Cloudflare header there), its own country
  hello() {
    return { path: this.arm, country: this.arm === 'direct' ? this.country : '' };
  }
}

// ABOUTME: Which host the lobby and match WebSockets use: the page's own (through Cloudflare) or the direct hostname that skips it.
// ABOUTME: Picks an arm per browser (an A/B), checks the direct host answers and falls back to the proxied one if it does not.

import { LOST_CONNECTION } from './lobby.js';

// the share of browsers given the direct hostname; the others stay on the proxied site, so the two paths can be compared (0: nobody, 1: everybody)
export const DIRECT_SHARE = 0.5;
const STORE_KEY = 'wotlane.path';
const DIRECT_HOSTS = { 'playwotm.com': 'ws.playwotm.com' };
const LOCAL_HOSTS = ['localhost', '127.0.0.1'];

// the direct hostname of a site's host ('' when it has none: a local page, an old address)
export function directHost(hostname) {
  return DIRECT_HOSTS[hostname] ?? '';
}

// 'direct' or 'proxied': ?path= forces it; a share of 0 or 1 settles it for everyone; else the arm this browser was given before, else a random
// share (DIRECT_SHARE) gets direct.
// Without a direct hostname everyone is proxied
export function chooseArm({ search, stored, random, direct, share = DIRECT_SHARE }) {
  if (!direct) return 'proxied';
  const asked = new URLSearchParams(search).get('path');
  if (asked === 'direct' || asked === 'proxied') return asked;
  if (share <= 0) return 'proxied';   // the ends of the share are switches: they win over an arm a browser remembers
  if (share >= 1) return 'direct';
  if (stored === 'direct' || stored === 'proxied') return stored;
  return random() < share ? 'direct' : 'proxied';
}

// the visitor's country from Cloudflare's /cdn-cgi/trace text (loc=XX), '' when it does not hold a country code
export function countryFromTrace(text) {
  const m = /^loc=([A-Za-z0-9]{2})$/m.exec(text);
  return m ? m[1].toUpperCase() : '';
}

const wait = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

// A timeout that does not count a stall of this page's own thread against the network. The game's page can keep its main thread busy for seconds as it
// loads, and a socket's open event waits in the same queue, so a plain timer would blame the hostname for it: this one ticks, adds up only the ticks
// that came on time (a late one counts as one tick) and fires `fn` after `ms` of that. Returns the cancel function
function patientTimeout(fn, ms) {
  const tick = Math.min(100, ms / 3);
  let last = Date.now();
  let waited = 0;
  const id = setInterval(() => {
    const now = Date.now();
    waited += now - last > 2 * tick ? tick : now - last;
    last = now;
    if (waited >= ms) {
      clearInterval(id);
      fn();
    }
  }, tick);
  return () => clearInterval(id);
}

export class ServerPath {
  // `WebSocketCtor` and `fetchFn` are the browser's, passed in so tests can fake them; `storage` is localStorage (may throw or be missing)
  constructor({ location, WebSocketCtor, fetchFn, storage, random = Math.random, timeoutMs = 3000, share = DIRECT_SHARE }) {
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
    this.arm = chooseArm({ search: location.search, stored, random, direct: this.directBase, share });
    if (this.directBase && !params.get('path') && share > 0 && share < 1 && stored !== this.arm) {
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
    const answered = this.probe(), country = this.readCountry();
    if (!(await answered)) return this.markFailed();   // the country is only for the direct path
    this.country = await country;
  }

  // true when the direct hostname's socket at `urlPath` opens within the timeout
  probe(urlPath = '/lobby') {
    return new Promise((resolve) => {
      let ws;
      let settled = false;
      const done = (ok) => {
        if (settled) return;
        settled = true;
        cancel();
        try { ws?.close(); } catch { /* already closed */ }
        resolve(ok);
      };
      const cancel = patientTimeout(() => done(false), this.timeoutMs);
      try {
        ws = new this.WebSocketCtor(this.directBase + urlPath);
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
    const read = async () => {
      const reply = await this.fetchFn('/cdn-cgi/trace', { cache: 'no-store' });
      return reply?.ok ? countryFromTrace(await reply.text()) : '';   // the body is part of what the timeout bounds
    };
    try {
      return await Promise.race([read(), wait(this.timeoutMs).then(() => '')]);   // only a convenience: a stall may cost it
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
    if (this.arm === 'direct' && !(await this.probe('/match'))) this.markFailed();
  }

  url(path) {
    return (this.arm === 'direct' ? this.directBase : this.proxiedBase) + path;
  }

  // what the HELLO says of this page: the path taken (fallback: the direct one failed and the proxied one took over) and, on the direct one
  // (no Cloudflare header there), its own country
  hello() {
    return { path: this.fellBack ? 'fallback' : this.arm, country: this.arm === 'direct' ? this.country : '' };
  }
}

// Opens a lobby connection on the settled path. `open(url, hello)` makes a lobby client (a socket and `ready`, the promise of its welcome). A
// direct connection that is lost before the welcome, or says nothing within the timeout, is tried again once on the proxied site; a refusal
// from the server, or a loss on the proxied path, is the caller's
export async function openLobby(path, open, urlPath) {
  await path.ready();
  const direct = path.arm === 'direct';
  try {
    return await attempt(path, open, urlPath, direct);
  } catch (e) {
    if (!direct || e.message !== LOST_CONNECTION) throw e;
    path.markFailed();
    return attempt(path, open, urlPath, false);
  }
}

async function attempt(path, open, urlPath, timed) {
  const lobby = open(path.url(urlPath), path.hello());
  // closing a silent connection makes its `ready` reject as lost
  const cancel = timed ? patientTimeout(() => lobby.socket.close(), path.timeoutMs) : () => {};
  try {
    await lobby.ready;
    return lobby;
  } finally {
    cancel();
  }
}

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

// A timeout that does not count a stall of this page's own thread against the network. The game's page can keep its main thread busy for seconds as it
// loads, and a socket's open event waits in the same queue, so a plain timer would blame the hostname for it: this one ticks, adds up only the ticks
// that came on time (a late one counts as one tick) and fires `fn` after `ms` of that, or after four times `ms` (at least 10 s) of any kind. A hidden
// tab's ticks are late because the browser throttles them, so there they count in full. Returns the cancel function
const clock = () => globalThis.performance?.now?.() ?? Date.now();
function patientTimeout(fn, ms) {
  const tick = Math.max(1, Math.min(100, ms / 3));
  const started = clock();
  let last = started;
  let waited = 0;
  const id = setInterval(() => {
    const now = clock();
    const gap = Math.max(0, now - last);
    last = now;
    waited += globalThis.document?.hidden || gap <= 2 * tick ? gap : tick;
    if (waited >= ms || now - started >= Math.max(4 * ms, 10000)) {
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
    const controller = new AbortController();
    const answered = this.probe(), country = this.readCountry(controller);
    if (!(await answered)) {   // the country is only for the direct path
      controller.abort();
      return this.markFailed();
    }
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
  async readCountry(controller) {
    const read = async () => {
      const reply = await this.fetchFn('/cdn-cgi/trace', { cache: 'no-store', signal: controller.signal });
      return reply?.ok ? countryFromTrace(await reply.text()) : '';   // the body is part of what the timeout bounds
    };
    let timer;
    const late = new Promise((resolve) => {
      timer = setTimeout(() => controller.abort(), this.timeoutMs);
      controller.signal.addEventListener('abort', () => resolve(''));   // the timeout, or settle() giving up on the country
    });
    try {
      return await Promise.race([read(), late]);
    } catch {
      return '';
    } finally {
      clearTimeout(timer);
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

  // the same address on the other path (the direct hostname for a proxied one and the reverse), or '' when the page has one host only
  alternate(url) {
    if (!this.directBase || this.directBase === this.proxiedBase) return '';
    if (url.startsWith(this.directBase + '/')) return this.proxiedBase + url.slice(this.directBase.length);
    if (url.startsWith(this.proxiedBase + '/')) return this.directBase + url.slice(this.proxiedBase.length);
    return '';
  }

  // what the HELLO says of this page: the path taken (fallback: the direct one failed and the proxied one took over) and, on the direct one
  // (no Cloudflare header there), its own country
  hello() {
    return { path: this.fellBack ? 'fallback' : this.arm, country: this.arm === 'direct' ? this.country : '' };
  }
}

// How long the game's match socket may take to open before the other path is tried (MatchSocket). An open is about three round trips
// (TCP, TLS, the upgrade): at the players' 99th percentile median round trip in the server's day summaries (1156 ms, 670 players,
// 2026-12-06 to 12-16) that is about 3.5 s, and this is three times that. A healthy open measured from a desktop is 133 to 376 ms on
// either path. The page's own thread stalls are not counted (patientTimeout), so a busy load does not blame the path.
export const MATCH_OPEN_TIMEOUT_MS = 10000;

// The game's match socket (wotm_net_transport_web.cpp asks globalThis.wotmMatchSocket for it): a WebSocket on `url` that, when it does
// not open within `timeoutMs` (or fails first), is dropped and tried once on `alternate`, the same address on the other path. The game
// sees one socket: it hears of the first path only through the page log, and it sends its Join only on the socket that opened, so a
// retry is the same member and never a second seat. With no `alternate` it is a plain WebSocket, no timeout. `onFellBack(url)` is told
// when the other path is the one that opened.
class MatchSocket {
  constructor(urls, { WebSocketCtor, timeoutMs, log, onFellBack }) {
    Object.assign(this, { urls, WebSocketCtor, timeoutMs, log, onFellBack });
    this.readyState = 0;   // CONNECTING, then 1 OPEN or 3 CLOSED, as a WebSocket's
    this.binaryTypeValue = 'blob';
    this.onopen = this.onmessage = this.onclose = this.onerror = null;
    this.cancel = () => {};
    this.attempt(0);
  }

  get binaryType() { return this.binaryTypeValue; }
  set binaryType(v) {
    this.binaryTypeValue = v;
    if (this.ws) this.ws.binaryType = v;
  }

  attempt(i) {
    const url = this.urls[i], started = performance.now();
    const several = this.urls.length > 1;
    if (several) this.log(`[net] match connection: trying ${url} (${i + 1} of ${this.urls.length})`);
    let ws;
    try {
      ws = new this.WebSocketCtor(url);
    } catch (e) {
      // the second try runs in a timer or an event, where a throw would reach nobody and the game would wait for the server's 90 s:
      // it ends here instead. A page with one path throws as a WebSocket does
      if (!several) throw e;
      return this.next(i, `could not be made (${e?.message ?? e})`);
    }
    this.ws = ws;
    ws.binaryType = this.binaryTypeValue;
    let open = false;
    const notOpen = (why) => {
      if (open || this.ws !== ws) return;
      this.drop(ws);
      this.next(i, `did not open ${why}`);
    };
    if (several) this.cancel = patientTimeout(() => notOpen(`within ${this.timeoutMs} ms`), this.timeoutMs);
    ws.onopen = (e) => {
      if (this.ws !== ws) return;
      open = true;
      this.cancel();
      this.readyState = 1;
      if (several) this.log(`[net] match connection: open on ${url} after ${Math.round(performance.now() - started)} ms`);
      if (i > 0) this.onFellBack?.(url);
      this.onopen?.(e);
    };
    ws.onmessage = (e) => { if (this.ws === ws) this.onmessage?.(e); };
    ws.onerror = (e) => {
      if (this.ws !== ws) return;
      if (!open) return notOpen('(closed)');
      this.onerror?.(e);
    };
    ws.onclose = (e) => {
      if (this.ws !== ws) return;
      if (!open) return notOpen('(closed)');
      this.readyState = 3;
      this.onclose?.(e);
    };
  }

  // the next path, or the end when none is left: one close for the game, as when its socket drops
  // `failure`: what happened to path i, as the page log says it ("did not open within 10000 ms", "could not be made (...)")
  next(i, failure) {
    const url = this.urls[i];
    if (i + 1 < this.urls.length) {
      this.log(`[net] match connection: ${url} ${failure}; trying ${this.urls[i + 1]} (${i + 2} of ${this.urls.length})`);
      return this.attempt(i + 1);
    }
    this.log(`[net] match connection: ${url} ${failure}; no path left`);
    this.ws = null;
    this.readyState = 3;
    // after the current task: when every socket failed while the game was still making this one, its handlers are not set yet
    queueMicrotask(() => {
      this.onerror?.({});
      this.onclose?.({ code: 1006, wasClean: false });
    });
  }

  drop(ws) {
    this.cancel();
    ws.onopen = ws.onmessage = ws.onerror = ws.onclose = null;
    try { ws.close(); } catch { /* never opened */ }
  }

  send(data) {
    if (this.readyState === 1) this.ws.send(data);
  }

  close() {
    const ws = this.ws;
    this.ws = null;
    this.readyState = 3;
    if (ws) this.drop(ws);
  }
}

export function openMatchSocket(url, { alternate = '', WebSocketCtor = globalThis.WebSocket, timeoutMs = MATCH_OPEN_TIMEOUT_MS, log = () => {}, onFellBack } = {}) {
  return new MatchSocket(alternate ? [url, alternate] : [url], { WebSocketCtor, timeoutMs, log, onFellBack });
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
  let lobby;
  try {
    lobby = open(path.url(urlPath), path.hello());
  } catch (e) {
    throw timed ? new Error(LOST_CONNECTION) : e;   // a socket that cannot be made on the direct path is a path that does not work
  }
  if (!timed) {
    await lobby.ready;
    return lobby;
  }
  // the page closes a connection that stays silent itself: waiting for the socket to say it closed can take minutes, and a welcome that was
  // already on its way is not read once the client is closed
  let cancel = () => {};
  const silent = new Promise((resolve, reject) => {
    cancel = patientTimeout(() => reject(new Error(LOST_CONNECTION)), path.timeoutMs);
  });
  try {
    await Promise.race([lobby.ready, silent]);
    return lobby;
  } catch (e) {
    if (e.message === LOST_CONNECTION) (lobby.close ? lobby.close() : lobby.socket.close());
    throw e;
  } finally {
    cancel();
  }
}

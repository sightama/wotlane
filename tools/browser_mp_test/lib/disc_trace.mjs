// ABOUTME: Traces a page's disc cache from outside the page code (an init script): its chunk stores and lookups and the sync helper's
// ABOUTME: gets, pings and puts with their answers and times, and sums the trace up per chunk; and the match warmer's asks. Used by join_probe.mjs.

// The init script (it runs in the page before its scripts; `g` is the page's global). Appends to g.__discTrace, times in ms on
// performance.now(). addInitScript sends only this function's text: everything it uses is inside it.
//   { k: 'put', key, t, ms }                     the page stored a chunk (the prefetches and the page's own game reads store this way)
//   { k: 'match', key, t, ms, hit }              the page looked a chunk up
//   { k: 'get', url, start, end, t, ms, status }  a game worker asked the helper for [start, end): status 1 hit, 2 miss, 0 no answer in
//                                                `answerWaitMs` (ms null), -1 answered but which answer is not known; t is when the page
//                                                heard the ask, ms when it saw the answer (an upper bound: the page may be busy)
//   { k: 'ping', t, ms, ok }                     a game worker checked that the helper listens (it gives up after 300 ms)
//   { k: 'wput', url, start, len, t }            a game worker read a range itself (a miss) and handed it to the helper to keep
export function traceDisc(g = globalThis, { answerWaitMs = 10000 } = {}) {
  const CHUNK_KEY = 'https://wotlane.invalid/disc/';   // web/disc_cache.js chunkKey
  const trace = (g.__discTrace = []);
  const now = () => g.performance.now();
  const keyOf = (k) => (typeof k === 'string' ? k : k?.url ?? String(k));
  const proto = g.Cache?.prototype;
  if (proto) {
    const match = proto.match, put = proto.put;
    proto.match = async function (k, ...rest) {
      const t = now();
      const r = await match.call(this, k, ...rest);
      const key = keyOf(k);
      if (key.startsWith(CHUNK_KEY)) trace.push({ k: 'match', key, t, ms: now() - t, hit: !!r });
      return r;
    };
    proto.put = async function (k, ...rest) {
      const t = now();
      const r = await put.call(this, k, ...rest);
      const key = keyOf(k);
      if (key.startsWith(CHUNK_KEY)) trace.push({ k: 'put', key, t, ms: now() - t });
      return r;
    };
  }
  // the answer lands in the asker's buffer: watch it flip from 0. done(status, ms): status as read when the page looked, 0 and ms null
  // when no answer came in time, -1 when one came but the buffer already holds 0 again (the asker took it and reset it)
  const answered = (ctl, t, done) => {
    const finish = (timedOut) => {
      const status = Atomics.load(ctl, 0);
      if (status) done(status, now() - t);
      else if (timedOut) done(0, null);
      else done(-1, now() - t);
    };
    if (Atomics.load(ctl, 0) !== 0) return finish(false);
    if (Atomics.waitAsync) {
      const w = Atomics.waitAsync(ctl, 0, 0, answerWaitMs);
      if (!w.async) return finish(w.value === 'timed-out');
      return w.value.then((v) => finish(v === 'timed-out'), () => finish(false));
    }
    const until = t + answerWaitMs;
    const poll = () => (Atomics.load(ctl, 0) !== 0 ? finish(false) : now() > until ? finish(true) : g.setTimeout(poll, 2));
    poll();
  };
  // A worker asks every get on one buffer: it resets the status and asks again as soon as it has an answer, so a status the page reads
  // after a newer get came may be that one's. A SharedArrayBuffer comes as a new object with each message, so the page cannot tell
  // whose buffer is whose: an answer read after any newer get is unknown (-1), never a hit or a miss. The helper is a worker of its own
  // and answers while the page is busy, so a newer get may already wait in the page's queue when an answer is read: the status and time
  // are taken at once, and whether they are known is decided one task later (setTimeout 0), once those messages have raised `gets`.
  // HTML does not order a timer against a posted message's task (separate task sources), so a get whose newer one is delivered after
  // the timer can still be recorded with the newer one's answer
  let gets = 0;
  if (typeof g.BroadcastChannel !== 'function') return;
  new g.BroadcastChannel('wotlane-disc-sync').onmessage = (e) => {
    const m = e.data, t = now();
    if (m?.op === 'ping') answered(new Int32Array(m.sab), t, (status, ms) => trace.push({ k: 'ping', t, ms, ok: status === 1 && ms <= 300 }));
    else if (m?.op === 'get') {
      const mine = ++gets;
      answered(new Int32Array(m.sab, 0, 2), t, (status, ms) => g.setTimeout(() => {
        const known = status <= 0 || gets === mine ? status : -1;
        trace.push({ k: 'get', url: m.url, start: m.start, end: m.end, t, ms, status: known });
      }, 0));
    }
    else if (m?.op === 'put') trace.push({ k: 'wput', url: m.url, start: m.start, len: m.bytes?.length ?? 0, t });
  };
}

const CHUNK_KEY = 'https://wotlane.invalid/disc/';   // web/disc_cache.js chunkKey (traceDisc keeps its own copy)
const CHUNK_BYTES = 1 << 20;
const fileOfUrl = (url) => decodeURIComponent(String(url).split(/[?#]/)[0].split('/').pop());
const STATUS = { '-1': 'unknown', 0: 'none', 1: 'hit', 2: 'miss' };

// Sums a traceDisc trace up. `file`/`chunks`: the chunks to follow, each { stored: first page store t or null, lookups: the page's
// [{t, ms, hit}], gets: the helper gets that cover it [{t, ms, status: 'hit'|'miss'|'none'|'unknown'}], workerPuts: [t] }. `helper`: all
// the visit's gets by answer (unknown apart: never a hit, a miss or unanswered), the time the hits took in all and at most, and the
// pings, with the times of those left unanswered.
export function discTraceSummary(trace, { file, chunks }) {
  const ofChunk = (i) => `${CHUNK_KEY}${encodeURIComponent(file)}/${i}`;
  const covers = (e, i) => fileOfUrl(e.url) === file && e.start < (i + 1) * CHUNK_BYTES && (e.end ?? e.start + e.len) > i * CHUNK_BYTES;
  const out = { chunks: {}, helper: null };
  for (const i of chunks) {
    const key = ofChunk(i);
    out.chunks[i] = {
      stored: trace.find((e) => e.k === 'put' && e.key === key)?.t ?? null,
      lookups: trace.filter((e) => e.k === 'match' && e.key === key).map(({ t, ms, hit }) => ({ t, ms, hit })),
      gets: trace.filter((e) => e.k === 'get' && covers(e, i)).map(({ t, ms, status }) => ({ t, ms, status: STATUS[status] })),
      workerPuts: trace.filter((e) => e.k === 'wput' && covers(e, i)).map((e) => e.t),
    };
  }
  const gets = trace.filter((e) => e.k === 'get');
  const hits = gets.filter((e) => e.status === 1);
  const pings = trace.filter((e) => e.k === 'ping');
  out.helper = {
    hits: hits.length,
    misses: gets.filter((e) => e.status === 2).length,
    unanswered: gets.filter((e) => e.status === 0).length,
    unknown: gets.filter((e) => e.status === -1).length,
    hitMs: Math.round(hits.reduce((a, e) => a + e.ms, 0)),
    slowestHitMs: Math.round(Math.max(0, ...hits.map((e) => e.ms))),
    pings: pings.length,
    pingsUnanswered: pings.filter((e) => !e.ok).map((e) => e.t),
  };
  return out;
}

// The init script for the page's match warmer (web/match_prefetch.js window.wotmMatchPrefetch.warmer): records its want(), stop() and
// cancel() calls in g.__warmerTrace as { op, t, stage, members: [{monster, skin}], waitMs (null: the lobby's default wait), opts }, and
// passes each on
export function traceWarmer(g = globalThis) {
  const trace = (g.__warmerTrace = []);
  const now = () => g.performance.now();
  let value;
  Object.defineProperty(g, 'wotmMatchPrefetch', {
    configurable: true,
    get: () => value,
    set(v) {
      value = v;
      const w = v?.warmer;
      if (!w) return;
      const want = w.want, stop = w.stop, cancel = w.cancel;
      w.want = function (stage, members, waitMs, opts) {
        trace.push({ op: 'want', t: now(), stage, members: (members ?? []).map((m) => ({ monster: m.monster, skin: m.skin ?? '' })), waitMs: waitMs ?? null, opts: { ...opts } });
        return want.apply(this, arguments);
      };
      w.stop = function () { trace.push({ op: 'stop', t: now() }); return stop.apply(this, arguments); };
      w.cancel = function () { trace.push({ op: 'cancel', t: now() }); return cancel.apply(this, arguments); };
    },
  });
}

// The lobby asks after the boot's (its want has waitMs 0) and before the next stop() or cancel() that a warmer which takes every new
// choice would start over for: each one whose choice ([stage, members, music]) differs from the ask before it. The choice leaves the
// bots out as that warmer's key does (web/match_prefetch.js before it warmed a world's bots), the one where the count matters. `bootAt`, `endAt`: the
// boot's ask and the stop or cancel that ended the count (null for none)
export function lobbyAsksAfterBoot(calls) {
  const choice = (c) => JSON.stringify([c.stage, c.members.map((m) => [m.monster, m.skin]), c.opts.music ?? true]);
  const boot = calls.findIndex((c) => c.op === 'want' && c.waitMs === 0);
  const out = { bootAt: boot >= 0 ? calls[boot].t : null, count: 0, at: [], endAt: null };
  if (boot < 0) return out;
  let last = choice(calls[boot]);
  for (const c of calls.slice(boot + 1)) {
    if (c.op !== 'want') { out.endAt = c.t; break; }
    const next = choice(c);
    if (c.waitMs !== 0 && next !== last) { out.count++; out.at.push(c.t); }
    last = next;
  }
  return out;
}

// ABOUTME: Traces a page's disc cache from outside the page code (an init script): its chunk stores and lookups and the sync helper's
// ABOUTME: gets, pings and puts with their answers and times, and sums the trace up per chunk. Used by join_probe.mjs.

const CHUNK_KEY = 'https://wotlane.invalid/disc/';   // web/disc_cache.js chunkKey

// The init script (it runs in the page before its scripts; `g` is the page's global). Appends to g.__discTrace, times in ms on
// performance.now():
//   { k: 'put', key, t, ms }                     the page stored a chunk (the prefetches and the page's own game reads store this way)
//   { k: 'match', key, t, ms, hit }              the page looked a chunk up
//   { k: 'get', url, start, end, t, ms, status }  a game worker asked the helper for [start, end): status 1 hit, 2 miss, 0 no answer in
//                                                10 s (ms null); t is when the page heard the ask
//   { k: 'ping', t, ms, ok }                     a game worker checked that the helper listens (it gives up after 300 ms)
//   { k: 'wput', url, start, len, t }            a game worker read a range itself (a miss) and handed it to the helper to keep
export function traceDisc(g = globalThis) {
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
  // the answer lands in the asker's buffer: watch it flip from 0
  const answered = (ctl, t, done) => {
    const finish = () => {
      const status = Atomics.load(ctl, 0);
      done(status, status ? now() - t : null);
    };
    if (Atomics.load(ctl, 0) !== 0) return finish();
    if (Atomics.waitAsync) return Atomics.waitAsync(ctl, 0, 0, 10000).value.then(finish, finish);
    const until = t + 10000;
    const poll = () => (Atomics.load(ctl, 0) !== 0 || now() > until ? finish() : g.setTimeout(poll, 2));
    poll();
  };
  if (typeof g.BroadcastChannel !== 'function') return;
  new g.BroadcastChannel('wotlane-disc-sync').onmessage = (e) => {
    const m = e.data, t = now();
    if (m?.op === 'ping') answered(new Int32Array(m.sab), t, (status, ms) => trace.push({ k: 'ping', t, ms, ok: status === 1 && ms <= 300 }));
    else if (m?.op === 'get') answered(new Int32Array(m.sab, 0, 2), t, (status, ms) => trace.push({ k: 'get', url: m.url, start: m.start, end: m.end, t, ms, status }));
    else if (m?.op === 'put') trace.push({ k: 'wput', url: m.url, start: m.start, len: m.bytes?.length ?? 0, t });
  };
}

const CHUNK_BYTES = 1 << 20;
const fileOfUrl = (url) => decodeURIComponent(String(url).split(/[?#]/)[0].split('/').pop());
const STATUS = { 0: 'none', 1: 'hit', 2: 'miss' };

// Sums a traceDisc trace up. `file`/`chunks`: the chunks to follow, each { stored: first page store t or null, lookups: the page's
// [{t, ms, hit}], gets: the helper gets that cover it [{t, ms, status: 'hit'|'miss'|'none'}], workerPuts: [t] }. `helper`: all the
// visit's gets by answer, the time the hits took in all and at most, and the pings, with the times of those left unanswered.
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
    hitMs: Math.round(hits.reduce((a, e) => a + e.ms, 0)),
    slowestHitMs: Math.round(Math.max(0, ...hits.map((e) => e.ms))),
    pings: pings.length,
    pingsUnanswered: pings.filter((e) => !e.ok).map((e) => e.t),
  };
  return out;
}

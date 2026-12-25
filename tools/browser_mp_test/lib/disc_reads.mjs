// ABOUTME: Counts a visit's disc reads from outside the page code: the disc cache hits the game workers report, the disc messages that
// ABOUTME: came as null or unreadable, and every chunk-file request by kind (page or helper fetch, game worker XHR), line or HTTP cache.

// The init script (it runs in the page before its scripts; addInitScript sends only this function's text, and its argument).
// g.__discHits: `heard`, every {hit: bytes} on the 'wotlane-disc' channel (web/disc_cache.js onHit), from the page and its workers;
// `posted`, the ones this page posted itself, so heard minus posted is the workers' (a worker's own posts never pass this page's
// prototype); per channel, the messages that came as null (Chromium delivers a BroadcastChannel message holding a SharedArrayBuffer as
// null) and the ones the page could not read (messageerror). `sync` also listens on 'wotlane-disc-sync', the helper's channel in builds
// without ports: there the workers put whole chunks, so the page gets a copy of each, which slows only those builds; a timed visit
// leaves it off. `g`: the page's global (tests pass their own)
export function traceDiscHits({ g = globalThis, sync = false } = {}) {
  const DISC = 'wotlane-disc', SYNC = 'wotlane-disc-sync';
  const names = sync ? [DISC, SYNC] : [DISC];
  const out = (g.__discHits = { posted: { n: 0, bytes: 0 }, heard: { n: 0, bytes: 0 }, nulls: {}, messageerror: {} });
  for (const name of names) { out.nulls[name] = 0; out.messageerror[name] = 0; }
  const Channel = g.BroadcastChannel;
  if (typeof Channel !== 'function') return;
  const post = Channel.prototype.postMessage;
  Channel.prototype.postMessage = function (m, ...rest) {
    const r = post.call(this, m, ...rest);
    if (this.name === DISC && typeof m?.hit === 'number') { out.posted.n++; out.posted.bytes += m.hit; }
    return r;
  };
  for (const name of names) {
    const c = new Channel(name);
    c.onmessage = (e) => {
      if (e.data === null) out.nulls[name]++;
      else if (name === DISC && typeof e.data?.hit === 'number') { out.heard.n++; out.heard.bytes += e.data.hit; }
    };
    c.onmessageerror = () => { out.messageerror[name]++; };
  }
}

// a chunk file: data/<digest>/<n>.bin (web/disc_chunks.js chunkUrl), with or without its retry query
export const isChunkFile = (url) => /\/data\/[^/]+\/\d+\.bin(\?|$)/.test(url);

// One chunk-file request (a Playwright Request) as a record: `seq` its number in the order requests started, `file` <digest>/<n>.bin,
// `type` its resource type (the page's and the helper's reads are 'fetch', a game worker's synchronous read 'xhr'), `start` and `end` on
// the caller's clock, `status` the HTTP status (null for a failed request), `transferred` the bytes that crossed the wire, headers and
// body (0 when the HTTP cache served it), null when the browser no longer knows or gives a sum below 0
export async function chunkRequest(request, { seq, start, end, failed = false }) {
  const file = request.url().split(/[?#]/)[0].split('/').slice(-2).join('/');
  const response = failed ? null : await request.response().catch(() => null);
  const sizes = failed ? null : await request.sizes().catch(() => null);
  const sum = sizes ? sizes.responseHeadersSize + sizes.responseBodySize : null;
  return { seq, file, type: request.resourceType(), start, end, status: response?.status() ?? null, transferred: sum === null || sum < 0 ? null : sum };
}

// Watches `context` (a Playwright BrowserContext) for chunk-file requests, numbered as they start: `requests` fills with the
// chunkRequest records of the ones that finished or failed, `settled()` stops recording and waits for the sizes still being asked for.
// `now` is the clock
export function watchChunkRequests(context, now = Date.now) {
  const requests = [], pending = [], started = new Map();
  let seq = 0, stopped = false;
  context.on('request', (r) => { if (!stopped && isChunkFile(r.url())) started.set(r, { seq: ++seq, start: now() }); });
  const finish = (r, failed) => {
    const at = started.get(r);
    if (stopped || !at) return;
    started.delete(r);
    pending.push(chunkRequest(r, { ...at, end: now(), failed }).then((x) => { requests.push(x); }));
  };
  context.on('requestfinished', (r) => finish(r, false));
  context.on('requestfailed', (r) => finish(r, true));
  return { requests, settled: () => { stopped = true; return Promise.all(pending); } };
}

// Sums a visit up. `requests`: chunkRequest records; `hits`: the page's g.__discHits (null when it could not be read). Per request kind,
// in the order the requests started: `first` reads of a file, `overlap` reads that started while an earlier read of it was still coming,
// `again` re-reads after one had finished, each as line, HTTP cache or unknown with the line's bytes; `failed` the requests with no 2xx
// answer, which do not count as a read of the file
export function discReadsSummary(requests, hits) {
  const group = () => ({ line: 0, cache: 0, unknown: 0, lineBytes: 0 });
  const kind = () => ({ first: group(), overlap: group(), again: group(), failed: 0 });
  const out = {
    workerHits: hits ? { n: hits.heard.n - hits.posted.n, bytes: hits.heard.bytes - hits.posted.bytes } : null,
    pageHits: hits ? { ...hits.posted } : null,
    nulls: hits?.nulls ?? null,
    messageerror: hits?.messageerror ?? null,
    xhr: kind(),
    fetch: kind(),
  };
  const reads = new Map();   // file -> its earlier reads with a 2xx answer
  for (const r of [...requests].sort((a, b) => a.seq - b.seq)) {
    const k = out[r.type] ?? (out[r.type] = kind());
    if (!(r.status >= 200 && r.status < 300)) { k.failed++; continue; }
    const earlier = reads.get(r.file) ?? [];
    const g = k[!earlier.length ? 'first' : earlier.some((e) => e.end <= r.start) ? 'again' : 'overlap'];
    reads.set(r.file, [...earlier, r]);
    if (r.transferred === null) g.unknown++;
    else if (r.transferred === 0) g.cache++;
    else { g.line++; g.lineBytes += r.transferred; }
  }
  return out;
}

// The summary as report lines (join_probe.mjs prints them under each visitor). `browser`: the visit's; the line or HTTP cache split
// rests on Chromium's sizes (0 bytes for a cached answer) and is marked unproven elsewhere
export function discReadsLines(s, { browser }) {
  const MiB = (b) => `${(b / (1 << 20)).toFixed(1)} MiB`;
  const counts = (o) => Object.entries(o).map(([k, v]) => `${k} ${v}`).join(', ');
  const reads = (g) => `${g.line} line (${MiB(g.lineBytes)}), ${g.cache} HTTP cache${g.unknown ? `, ${g.unknown} unknown` : ''}`;
  const kinds = { xhr: 'game worker reads', fetch: 'page and helper reads' };
  return [
    s.workerHits
      ? `cache hits: game workers ${s.workerHits.n} (${MiB(s.workerHits.bytes)}), page ${s.pageHits.n} (${MiB(s.pageHits.bytes)}); disc messages that came as null: ${counts(s.nulls)}; unreadable: ${counts(s.messageerror)}`
      : 'cache hits: not read (the page was gone)',
    ...Object.keys(s).filter((k) => s[k]?.first).map((k) => `chunk files, ${kinds[k] ?? 'other reads'} (${k}): first ${reads(s[k].first)}; `
      + `while an earlier one was still coming ${reads(s[k].overlap)}; re-reads ${reads(s[k].again)}; failed ${s[k].failed}`),
    ...(browser === 'chromium' ? [] : [`the line or HTTP cache split is checked in Chromium only: unproven in ${browser}`]),
  ];
}

// ABOUTME: Counts a visit's disc reads from outside the page code: the disc cache hits the game workers report, the disc messages that
// ABOUTME: came as null or unreadable, and every chunk-file request by kind (page or helper fetch, game worker XHR), line or HTTP cache.

// The init script (it runs in the page before its scripts; `g` is the page's global; addInitScript sends only this function's text).
// g.__discHits: `heard`, every {hit: bytes} on the 'wotlane-disc' channel (web/disc_cache.js onHit), from the page and its workers;
// `posted`, the ones this page posted itself, so heard minus posted is the workers' (a worker's own posts never pass this page's
// prototype); per channel, the messages that came as null (Chromium delivers a BroadcastChannel message holding a SharedArrayBuffer as
// null) and the ones the page could not read (messageerror)
export function traceDiscHits(g = globalThis) {
  const DISC = 'wotlane-disc', SYNC = 'wotlane-disc-sync';   // web/disc_cache.js's progress channel; the helper's channel in builds without ports
  const out = (g.__discHits = { posted: { n: 0, bytes: 0 }, heard: { n: 0, bytes: 0 }, nulls: { [DISC]: 0, [SYNC]: 0 }, messageerror: { [DISC]: 0, [SYNC]: 0 } });
  const Channel = g.BroadcastChannel;
  if (typeof Channel !== 'function') return;
  const post = Channel.prototype.postMessage;
  Channel.prototype.postMessage = function (m, ...rest) {
    if (this.name === DISC && typeof m?.hit === 'number') { out.posted.n++; out.posted.bytes += m.hit; }
    return post.call(this, m, ...rest);
  };
  for (const name of [DISC, SYNC]) {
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

// One finished chunk-file request (a Playwright Request): `file` <digest>/<n>.bin, `type` its resource type (the page's and the helper's
// reads are 'fetch', a game worker's synchronous read 'xhr'), `t` when it finished (the caller's clock), `transferred` the bytes that
// crossed the wire, headers and body (0 when the HTTP cache served it), null when the browser no longer knows
export async function chunkRequest(request, t) {
  const file = request.url().split(/[?#]/)[0].split('/').slice(-2).join('/');
  const sizes = await request.sizes().catch(() => null);
  return { file, type: request.resourceType(), t, transferred: sizes ? sizes.responseHeadersSize + sizes.responseBodySize : null };
}

// Watches `context` (a Playwright BrowserContext) for the chunk files it finishes: `requests` fills with their chunkRequest records,
// `settled()` waits for the sizes still being asked for. `now` is the clock
export function watchChunkRequests(context, now = Date.now) {
  const requests = [], pending = [];
  context.on('requestfinished', (r) => {
    if (isChunkFile(r.url())) pending.push(chunkRequest(r, now()).then((x) => { requests.push(x); }));
  });
  return { requests, settled: () => Promise.all(pending) };
}

// Sums a visit up. `requests`: chunkRequest records; `hits`: the page's g.__discHits (null when it could not be read). Per request kind,
// first reads of a file and re-reads (a file already requested in this visit), each as line, HTTP cache or unknown, and the line's bytes
export function discReadsSummary(requests, hits) {
  const group = () => ({ line: 0, cache: 0, unknown: 0, lineBytes: 0 });
  const out = {
    workerHits: hits ? { n: hits.heard.n - hits.posted.n, bytes: hits.heard.bytes - hits.posted.bytes } : null,
    pageHits: hits ? { ...hits.posted } : null,
    nulls: hits?.nulls ?? null,
    messageerror: hits?.messageerror ?? null,
    xhr: { first: group(), again: group() },
    fetch: { first: group(), again: group() },
  };
  const seen = new Set();
  for (const r of [...requests].sort((a, b) => a.t - b.t)) {
    const kind = out[r.type] ?? (out[r.type] = { first: group(), again: group() });
    const g = kind[seen.has(r.file) ? 'again' : 'first'];
    seen.add(r.file);
    if (r.transferred === null) g.unknown++;
    else if (r.transferred === 0) g.cache++;
    else { g.line++; g.lineBytes += r.transferred; }
  }
  return out;
}

// The summary as report lines (join_probe.mjs prints them under each visitor)
export function discReadsLines(s) {
  const MiB = (b) => `${(b / (1 << 20)).toFixed(1)} MiB`;
  const counts = (o) => Object.entries(o).map(([k, v]) => `${k} ${v}`).join(', ');
  const reads = (g) => `${g.line} line (${MiB(g.lineBytes)}), ${g.cache} HTTP cache${g.unknown ? `, ${g.unknown} unknown` : ''}`;
  const kinds = { xhr: 'game worker reads', fetch: 'page and helper reads' };
  return [
    s.workerHits
      ? `cache hits: game workers ${s.workerHits.n} (${MiB(s.workerHits.bytes)}), page ${s.pageHits.n} (${MiB(s.pageHits.bytes)}); disc messages that came as null: ${counts(s.nulls)}; unreadable: ${counts(s.messageerror)}`
      : 'cache hits: not read (the page was gone)',
    ...Object.keys(s).filter((k) => s[k]?.first).map((k) => `chunk files, ${kinds[k] ?? 'other reads'} (${k}): first ${reads(s[k].first)}; re-reads ${reads(s[k].again)}`),
  ];
}

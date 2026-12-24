// ABOUTME: A visitor's join, step by step (join_probe.mjs): what kind of download each site address is, and the marks on the
// ABOUTME: navigation's clock from its page log, its resource timings and the bytes sampled over its line, with the bytes by each.

// 'wasm', 'page', 'elf', 'boot', 'stage', 'monster' or 'disc other' for an address of the site. `boot` and `match` are the dist's
// boot_chunks.json and match_chunks.json, `index` the data's index.json. A chunk that boot reads counts as boot, else stage before monster.
export function chunkKind(url, { boot, match, index }) {
  const path = new URL(url).pathname;
  if (/\/wotm\.wasm$/.test(path)) return 'wasm';
  if (!path.startsWith('/data/')) return 'page';
  const m = /^\/data\/([^/]+)\/(\d+)\.bin$/.exec(path);
  const file = m && Object.keys(index.files).find((f) => index.files[f].digest === m[1]);
  if (!file) return 'disc other';
  if (file !== 'game.iso') return 'elf';
  const n = Number(m[2]);
  if ((boot['game.iso'] ?? []).includes(n)) return 'boot';
  if (Object.values(match.stages).some((list) => list.includes(n))) return 'stage';
  if (Object.values(match.monsters).some((x) => x.all.includes(n) || x.costumes.flat().includes(n))) return 'monster';
  return 'disc other';
}

const LOG_MARKS = {
  runtime: /starting the runtime/,
  bootReady: /\[boot\].*ready:/,
  firstFrame: /\[thin\] stream-first: first frame/,
  promoted: /\[dropin\] stream-first: promoted/,
  ownStart: /\[net\] start: player/,   // a member's own game starts the fight (no stream: a cold world's first fight)
};

const JOIN = /\[dropin\] on: joining on the stream first/;   // the page's game joins (again, after a page that loaded again)

// A reader of a page's log as the probe polls it: each call takes the page's `performance.timeOrigin` and its whole log so far
// (window.wotmLog) and returns the lines not read yet, each as [line, page]: `page` counts the page's loads from 0. A page that loaded
// again (it starts the game again after being taken out) has a new timeOrigin and a log that starts over, read from its first line.
export function pageLogReader() {
  let origin = null, read = 0, page = -1;
  return ({ origin: now, lines }) => {
    if (now !== origin) origin = now, read = 0, ++page;
    const fresh = lines.slice(read).map((line) => [line, page]);
    read = lines.length;
    return fresh;
  };
}

// `seen`: [ms since navigation, page log line, page] as the probe first read each line ("<s>s text", on the page's own clock, which
// starts a little after that page's load: each page's earliest sighting fixes its difference; `page` is pageLogReader's, 0 when left
// out). `samples`: [ms, bytes over the line] over the visit. `at`: marks the probe took itself ({ t, bytes }). `perf`: the page's
// navigation and resource timings. `kind`: chunkKind for one address. Returns { marks: { name: { t, bytes } }, byKind: { kind: bytes },
// tries, promotedTry }: the marks are each one's first, `tries` the game's joins (a page that loaded again joins again), `promotedTry`
// the join (from 1) that was promoted, null for none.
export function joinMarks({ seen, samples, at, perf, kind }) {
  const logged = seen.map(([t, line, page = 0]) => ({ t, line, page, s: Number(/^([\d.]+)s /.exec(line)?.[1]) })).filter((x) => Number.isFinite(x.s));
  const offsets = new Map();
  for (const x of logged) offsets.set(x.page, Math.min(offsets.get(x.page) ?? Infinity, x.t - x.s * 1000));
  const navMs = (x) => Math.round(x.s * 1000 + offsets.get(x.page));
  let tries = 0, promotedTry = null;
  for (const x of logged) {
    if (JOIN.test(x.line)) ++tries;
    else if (promotedTry === null && LOG_MARKS.promoted.test(x.line)) promotedTry = tries;
  }
  const bytesAt = (t) => {
    let last = samples[0] ?? [0, 0];
    for (const s of samples) if (s[0] <= t) last = s;
    return last[1];
  };
  const place = (t) => ({ t, bytes: bytesAt(t) });
  const marks = { ...at };
  for (const [name, re] of Object.entries(LOG_MARKS)) {
    const hit = logged.find((x) => re.test(x.line));
    if (hit) marks[name] = place(navMs(hit));
  }
  const byKind = {};
  if (perf) {
    if (perf.nav) marks.html = place(Math.round(perf.nav.responseEnd));
    const entries = perf.resources.map((e) => ({ ...e, kind: kind(e.name) }));
    const wasm = entries.find((e) => e.kind === 'wasm');
    if (wasm) marks.wasm = place(Math.round(wasm.end));
    const boot = entries.filter((e) => e.kind === 'boot');
    if (boot.length) marks.bootChunks = place(Math.round(Math.max(...boot.map((e) => e.end))));
    for (const e of entries) byKind[e.kind] = (byKind[e.kind] ?? 0) + (e.transfer ?? e.size);
  }
  return { marks, byKind, tries, promotedTry };
}

// Why a visit whose page log so far is `text` ends: 'promoted' (its own game took over from the copy's stream), 'ownStart' (`cold`: its
// game started a cold world's fight; a stream-first joiner's game also logs its start, before the stream's first frame, so only a cold
// visit ends there), 'runtime' (`untilRuntime`: the page's downloads are done), else null
export function visitEnd(text, { cold = false, untilRuntime = false } = {}) {
  if (LOG_MARKS.promoted.test(text)) return 'promoted';
  if (cold && LOG_MARKS.ownStart.test(text)) return 'ownStart';
  if (untilRuntime && LOG_MARKS.runtime.test(text)) return 'runtime';
  return null;
}

// A page's frame record (join_probe's sampler, in the page's own ms): `gaps` [start, end] of each wait of kGapMs or more between two
// presents of its game's loop, `last` its last present, `now` when the record was read, `seen` false when the game never presented
export const kGapMs = 34;
const going = (r) => [[r.last, r.now]];
// the longest of `gaps` counted from `from` at the earliest (a wait that began before is the window's only from its start), of kGapMs or more
const longest = (gaps, from = -Infinity) =>
  gaps.reduce((m, [a, b]) => (b - Math.max(a, from) >= kGapMs ? Math.max(m, Math.round(b - Math.max(a, from))) : m), 0);

// The joiner's worst waits by the phase each one ends in: on the stream (after its first stream frame, up to its promotion; a wait that
// began before the first frame counts from it) and on its own game (after the promotion: a stall right after it, from the last present
// before, is the own game's). A wait still going on at the read is in the phase it is in; null for a phase the visit never reached, or
// when the game never presented
export function phaseGaps(r, { firstFrameAt, promotedAt }) {
  if (!r.seen) return { joinerStreamMs: null, joinerOwnMs: null };
  const all = [...r.gaps, ...going(r)];
  const reached = (t) => t !== null && t !== undefined;
  return {
    joinerStreamMs: reached(firstFrameAt)
      ? longest(all.filter(([, e]) => e > firstFrameAt && (!reached(promotedAt) || e <= promotedAt)), firstFrameAt) : null,
    joinerOwnMs: reached(promotedAt) ? longest(all.filter(([, e]) => e > promotedAt)) : null,
  };
}

// a page's worst wait within [from, to] (its own ms): each wait that overlaps it, counted from `from` at the earliest and up to `to` at
// the latest, the one going on at `to` included; 0 with none of kGapMs or more, null when its game never presented
export function windowGap(r, from, to) {
  if (!r.seen) return null;
  const all = [...r.gaps, ...(r.last < to ? going({ ...r, now: Math.min(r.now, to) }) : [])];
  return longest(all.filter(([a, e]) => e > from && a < to).map(([a, e]) => [a, Math.min(e, to)]), from);
}

// A page's frame record, made in the page (join_probe adds it as an init script: it must use nothing from this module): each wait of
// `gapMs` or more between two presents of its game's loop, taken at the present itself, and the join's marks timed when the page logs
// them (boot.js's window.wotmLog), so a stall right after the promotion falls in the joiner's own game. native/wotm_webfs.cpp
// (wotm_web_wait_frame) keeps one window.wotmFrames, made if missing, and counts each present with `.frames++`, on the stream as on its
// own game: the page makes that object first, with `frames` an accessor, so each present comes to it. Its other fields are the game's
// (`last` reads as now until the game first sets it, as the game's own object starts). `g`: the page's globals (a test's stand-ins)
export function sampleFrameGaps(gapMs, g = globalThis) {
  const win = g.window, perf = g.performance;
  const fg = win.__fg = { seen: false, last: 0, gaps: [], marks: {} };
  let frames = 0, last;
  win.wotmFrames = {
    workMs: 0, waitMs: 0,
    get last() { return last ?? perf.now(); },
    set last(v) { last = v; },
    get frames() { return frames; },
    set frames(v) {
      frames = v;
      const now = perf.now();
      if (fg.seen && now - fg.last >= gapMs) fg.gaps.push([fg.last, now]);
      fg.seen = true, fg.last = now;
    },
  };
  let log;
  Object.defineProperty(win, 'wotmLog', { configurable: true, get: () => log, set: (lines) => {
    log = lines;
    if (!Array.isArray(lines) || lines.__marked) return;
    const push = lines.push.bind(lines);
    Object.defineProperty(lines, 'push', { configurable: true, writable: true, value: (...items) => {   // (not enumerated: the log stays an array)
      const t = perf.now();
      for (const l of items) {
        if (fg.marks.firstFrame === undefined && /\[thin\] stream-first: first frame/.test(l)) fg.marks.firstFrame = t;
        if (fg.marks.promoted === undefined && /\[dropin\] stream-first: promoted/.test(l)) fg.marks.promoted = t;
      }
      return push(...items);
    } });
    Object.defineProperty(lines, '__marked', { value: true });
  } });
}

// The page's resource timings ({ name, transfer }) as what it took over the network: `bytes` in all, the disc chunk files it downloaded
// (`chunkFiles`, a retry URL being the same file) and those it downloaded more than once (`refetched`, with the bytes of the extra
// downloads). A transfer of 0 came from the HTTP cache, not over the line. On a line several pages share, these are this page's own.
export function chunkFetches(resources) {
  const downloads = new Map();   // chunk file path -> bytes of each download
  let bytes = 0;
  for (const r of resources) {
    bytes += r.transfer || 0;
    const path = new URL(r.name).pathname;
    if (!(r.transfer > 0) || !/^\/data\/[^/]+\/\d+\.bin$/.test(path)) continue;
    downloads.set(path, [...(downloads.get(path) ?? []), r.transfer]);
  }
  const extra = [...downloads.values()].filter((d) => d.length > 1);
  return { bytes, chunkFiles: downloads.size, refetched: extra.length, refetchedBytes: extra.reduce((a, d) => a + d.slice(1).reduce((x, y) => x + y, 0), 0) };
}

// Why the page's match stopped (its first "[net] stopped: <why>" line: taken out, refused, a lost connection), or null
export function stoppedWhy(text) {
  return /\[net\] stopped: (.*)$/m.exec(text)?.[1] ?? null;
}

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

// `seen`: [ms since navigation, page log line] as the probe first read each line ("<s>s text", on the page's own clock, which starts
// a little after the navigation: the earliest sighting fixes the difference). `samples`: [ms, bytes over the line] over the
// visit. `at`: marks the probe took itself ({ t, bytes }). `perf`: the page's navigation and resource timings. `kind`: chunkKind
// for one address. Returns { marks: { name: { t, bytes } }, byKind: { kind: bytes } }.
export function joinMarks({ seen, samples, at, perf, kind }) {
  const logged = seen.map(([t, line]) => ({ t, line, s: Number(/^([\d.]+)s /.exec(line)?.[1]) })).filter((x) => Number.isFinite(x.s));
  const offset = Math.min(...logged.map((x) => x.t - x.s * 1000));
  const bytesAt = (t) => {
    let last = samples[0] ?? [0, 0];
    for (const s of samples) if (s[0] <= t) last = s;
    return last[1];
  };
  const place = (t) => ({ t, bytes: bytesAt(t) });
  const marks = { ...at };
  for (const [name, re] of Object.entries(LOG_MARKS)) {
    const hit = logged.find((x) => re.test(x.line));
    if (hit) marks[name] = place(Math.round(hit.s * 1000 + offset));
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
  return { marks, byKind };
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

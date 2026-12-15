// ABOUTME: Summarizes a Chrome DevTools Protocol CPU profile (Profiler.stop) by self time, for the harnesses that profile a page's main
// ABOUTME: thread (drawbench.mjs, server_copy.mjs --thin-profile).

// A sampled function's name: its own, or its script and line when it has none
const name = (f) => f.functionName || `(anonymous) ${f.url.split('/').pop()}:${f.lineNumber + 1}`;

// The profile's functions by self time: [{fn, ms, share}], the `n` largest, idle and program time included in the total
export function selfTop(profile, n = 20) {
  const self = new Map();
  const byId = new Map(profile.nodes.map((node) => [node.id, node]));
  const deltas = profile.timeDeltas ?? [];
  (profile.samples ?? []).forEach((id, i) => {
    const node = byId.get(id);
    if (!node) return;
    const key = name(node.callFrame);
    self.set(key, (self.get(key) ?? 0) + (deltas[i] ?? 0) / 1000);
  });
  const total = [...self.values()].reduce((s, x) => s + x, 0);
  return [...self].sort((x, y) => y[1] - x[1]).slice(0, n).map(([fn, ms]) => ({ fn, ms, share: total ? ms / total : 0 }));
}

// The profile's functions by total time: [{fn, ms, share}], each function counted once per sample wherever it is on the sampled stack
// (a recursion once), the `n` largest; the root left out, the total as for selfTop
export function totalTop(profile, n = 20) {
  const byId = new Map(profile.nodes.map((node) => [node.id, node]));
  const parent = new Map();
  for (const node of profile.nodes) for (const c of node.children ?? []) parent.set(c, node.id);
  const total = new Map();
  let all = 0;
  const deltas = profile.timeDeltas ?? [];
  (profile.samples ?? []).forEach((id, i) => {
    if (!byId.has(id)) return;
    const ms = (deltas[i] ?? 0) / 1000;
    all += ms;
    const seen = new Set();
    for (let at = id; at !== undefined && parent.has(at); at = parent.get(at)) seen.add(name(byId.get(at).callFrame));
    for (const fn of seen) total.set(fn, (total.get(fn) ?? 0) + ms);
  });
  return [...total].sort((x, y) => y[1] - x[1]).slice(0, n).map(([fn, ms]) => ({ fn, ms, share: all ? ms / all : 0 }));
}

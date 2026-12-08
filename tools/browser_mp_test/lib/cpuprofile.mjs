// ABOUTME: Summarizes a Chrome DevTools Protocol CPU profile (Profiler.stop) by self time, for the harnesses that profile a page's main
// ABOUTME: thread (drawbench.mjs, server_copy.mjs --thin-profile).

// The profile's functions by self time: [{fn, ms, share}], the `n` largest, idle and program time included in the total
export function selfTop(profile, n = 20) {
  const self = new Map();
  const byId = new Map(profile.nodes.map((node) => [node.id, node]));
  profile.samples.forEach((id, i) => {
    const f = byId.get(id).callFrame;
    const key = f.functionName || `(anonymous) ${f.url.split('/').pop()}:${f.lineNumber + 1}`;
    self.set(key, (self.get(key) ?? 0) + (profile.timeDeltas[i] ?? 0) / 1000);
  });
  const total = [...self.values()].reduce((s, x) => s + x, 0);
  return [...self].sort((x, y) => y[1] - x[1]).slice(0, n).map(([fn, ms]) => ({ fn, ms, share: ms / total }));
}

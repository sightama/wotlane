// ABOUTME: Counts a page's synchronous WebGL queries (getParameter, readPixels, getError and the like): calls, time in them, the
// ABOUTME: parameter names asked and a sample of their callers, for drawbench.mjs --gl-calls. glCallsInit runs in the page.

// In the page, before anything: wraps the WebGL2 methods that answer synchronously and counts them in window.wotmGlCalls
// ({calls: {method: {n, ms}}, pnames: {name: n}, callers: {frame: n}}). One call in `sampleEvery` records its caller: the first stack
// frame outside this wrapper and the browser's GL bindings (with a page built with wasm names, a game function). With `all`, every
// WebGL2 method is counted, not only those that answer synchronously: how many calls of each kind a redraw makes. Takes `sampleEvery`
// alone as a number, or {sampleEvery, all}; a `sampleEvery` of 0 records no callers
export function glCallsInit(opts = {}) {
  const { sampleEvery = 50, all = false } = typeof opts === 'number' ? { sampleEvery: opts } : opts;
  const sync = ['getParameter', 'getError', 'readPixels', 'getShaderParameter', 'getProgramParameter', 'checkFramebufferStatus',
    'getUniformLocation', 'getAttribLocation', 'getBufferSubData', 'clientWaitSync', 'getQueryParameter', 'getExtension', 'isEnabled'];
  const s = window.wotmGlCalls = { calls: {}, pnames: {}, callers: {} };
  const proto = window.WebGL2RenderingContext && window.WebGL2RenderingContext.prototype;
  if (!proto) return;
  const names = {};   // GL enum value -> name, from the constants on the prototype
  for (const k of Object.keys(window.WebGL2RenderingContext)) if (typeof window.WebGL2RenderingContext[k] === 'number') names[window.WebGL2RenderingContext[k]] ??= k;
  const methods = all ? Object.getOwnPropertyNames(proto).filter((m) => m !== 'constructor' && typeof Object.getOwnPropertyDescriptor(proto, m).value === 'function')
    : sync;
  let seen = 0;
  for (const m of methods) {
    const orig = proto[m];
    if (typeof orig !== 'function') continue;
    proto[m] = function (...args) {
      const t0 = performance.now();
      const r = orig.apply(this, args);
      const c = s.calls[m] ??= { n: 0, ms: 0 };
      c.n++;
      c.ms += performance.now() - t0;
      if (m === 'getParameter') { const p = names[args[0]] ?? String(args[0]); s.pnames[p] = (s.pnames[p] ?? 0) + 1; }
      if (sampleEvery > 0 && ++seen % sampleEvery === 0) {
        const frames = (new Error().stack || '').split('\n').slice(2).map((l) => l.trim().replace(/^at /, '').replace(/ \(.*$/, ''));
        const caller = frames.find((f) => !/^(Object\.|_?gl[A-Z]|_emscripten_gl|emscriptenWebGL|proto\.|WebGL2RenderingContext)/.test(f) && !f.startsWith('http')) ?? frames[0] ?? '?';
        const key = `${m} <- ${caller}`;
        s.callers[key] = (s.callers[key] ?? 0) + 1;
      }
      return r;
    };
  }
}

// A snapshot of window.wotmGlCalls (deep copy), to subtract a window's start from its end
export async function glCallsRead(page) {
  return page.evaluate(() => JSON.parse(JSON.stringify(window.wotmGlCalls ?? { calls: {}, pnames: {}, callers: {} })));
}

// What happened between two snapshots, per redraw: [{method, perRedraw, msPerRedraw}], the parameter names asked, the sampled callers.
// Without a redraw count (NaN or 0: a window too short to measure one) the figures are the window's totals
export function glCallsDiff(a, b, redraws) {
  const per = (x) => x / (redraws > 1 ? redraws : 1);
  const calls = Object.entries(b.calls).map(([m, c]) => ({ method: m, perRedraw: per(c.n - (a.calls[m]?.n ?? 0)), msPerRedraw: per(c.ms - (a.calls[m]?.ms ?? 0)) }))
    .filter((c) => c.perRedraw > 0).sort((x, y) => y.perRedraw - x.perRedraw);
  const diff = (bb, aa) => Object.entries(bb).map(([k, n]) => [k, n - (aa[k] ?? 0)]).filter(([, n]) => n > 0).sort((x, y) => y[1] - x[1]);
  return { calls, pnames: diff(b.pnames, a.pnames).map(([k, n]) => [k, per(n)]), callers: diff(b.callers, a.callers).slice(0, 12) };
}

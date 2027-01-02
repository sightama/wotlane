// ABOUTME: The disc helper check's page logic: stores disc chunks through the page's cache, then starts stand-in game workers (pool ones,
// ABOUTME: one later, and a second batch after the first is terminated) and collects their reads and the cache hits they report.
window.__check = (async () => {
  const q = new URLSearchParams(location.search);
  const workerUrl = q.get('worker');   // the stand-in worker, beside the disc scripts it loads
  const url = new URL(q.get('disc'), location.href).href;   // .../data/game.iso
  const chunks = q.get('chunks').split(',').map(Number);   // stored before any worker starts; the workers read them
  const hits = [];
  new BroadcastChannel('wotlane-disc').onmessage = (e) => { if (typeof e.data?.hit === 'number') hits.push(performance.now()); };
  await fetch(url, { method: 'HEAD' });
  await window.wotmDiscCache.prefetch(fetch, url, chunks, { maxRun: 1 });
  await new Promise((r) => setTimeout(r, 300));   // the helper's own start and version probe
  await fetch('/check/mark');   // the server counts the chunk downloads after this: the workers' misses
  // one worker per entry of `parts`, all started at once; each reads its own chunks. `hits`: the cache hits the run's workers reported
  const run = async (label, parts) => {
    const from = hits.length;
    const workers = parts.map(() => new Worker(workerUrl, { name: 'em-pthread', workerData: 'em-pthread' }));
    const out = await Promise.all(workers.map((w, i) => new Promise((done) => {
      w.onmessage = (e) => done({ label: `${label} ${i + 1}`, ...e.data });
      w.postMessage({ cmd: 1, url, chunks: parts[i] });   // Emscripten's load message comes right after the constructor
    })));
    await new Promise((r) => setTimeout(r, 100));   // the last hit's message
    return { workers, out, hits: hits.length - from };
  };
  const runs = [];
  const pool = await run('pool', [[chunks[0]], [chunks[1]]]);
  await new Promise((r) => setTimeout(r, 500));
  const late = await run('late', [[chunks[2], chunks[3]]]);
  for (const w of [...pool.workers, ...late.workers]) w.terminate();
  const second = await run('second match', [[chunks[4]], [chunks[5]]]);
  for (const r of [pool, late, second]) runs.push({ hits: r.hits, workers: r.out });
  return { isolated: crossOriginIsolated, runs };
})().catch((e) => ({ error: String(e?.stack ?? e) }));

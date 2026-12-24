// ABOUTME: A stand-in for one of the game's thread workers (disc_helper_check.mjs): loads data_retry.js first as the game's --pre-js
// ABOUTME: does, then sets onmessage as Emscripten does, and on its load message reads disc ranges with synchronous XHR, timed.
importScripts('data_retry.js');
const seen = [];   // every message this handler got, as Emscripten's would
self.onmessage = (e) => {
  seen.push(e.data && typeof e.data === 'object' ? Object.keys(e.data).join(',') : String(e.data));
  if (e.data?.cmd !== 1) return;
  const reads = e.data.chunks.map((n) => {
    const x = new XMLHttpRequest();
    x.open('GET', e.data.url, false);
    x.responseType = 'arraybuffer';
    x.setRequestHeader('Range', `bytes=${n * 1048576}-${(n + 1) * 1048576 - 1}`);
    const t = performance.now();
    x.send();
    return { chunk: n, ms: performance.now() - t, status: x.status, bytes: x.response?.byteLength ?? 0 };
  });
  postMessage({ seen, reads });
};

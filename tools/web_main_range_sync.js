// ABOUTME: Main-thread range read with a synchronous XHR, for an ASYNCIFY wasm that does not unwind the disc read chain (appended to wotm.js by
// ABOUTME: tools/web_dist_variant.sh --sync-main-reads). A window's synchronous XHR can't set responseType, so the bytes come as text.
function wotmMainRangeSync(url, start, end, dst) {
  const u = UTF8ToString(url);
  for (let attempt = 1; attempt <= 5; attempt++) {
    try {
      const x = new XMLHttpRequest();
      x.open('GET', u, false);
      x.overrideMimeType('text/plain; charset=x-user-defined');
      x.setRequestHeader('Range', `bytes=${start}-${end - 1}`);
      x.send();
      if (x.status === 206 || x.status === 200) {
        const t = x.responseText, from = x.status === 200 ? start : 0;
        const n = Math.min(t.length - from, end - start);
        const heap = (growMemViews(), HEAPU8);
        for (let i = 0; i < n; i++) heap[dst + i] = t.charCodeAt(from + i) % 256;
        if (!x.wotmReported) {
          globalThis.wotmDiscChannel = globalThis.wotmDiscChannel || new BroadcastChannel('wotlane-disc');
          globalThis.wotmDiscChannel.postMessage(n);
        }
        return n;
      }
      if (x.status < 500 && x.status !== 429) return -1;
    } catch (e) {
    }
  }
  return -1;
}

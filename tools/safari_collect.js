// ABOUTME: Page-side half of tools/safari_run.py: sets the game's environment from the address's __env (JSON) before the game loads, mutes the page, and
// ABOUTME: posts the page's game log, frame counters and GPU and memory facts to the local server's /__collect (read without WebDriver).
'use strict';
(function () {
  try { localStorage.setItem('wotlane.volume', '0'); } catch (e) { /* no storage: WOTM_MUTE still mutes the game */ }   // web/volume.js
  const params = new URLSearchParams(location.search);
  let env = {};
  try { env = JSON.parse(params.get('__env') || '{}'); } catch (e) { /* no environment */ }
  let module;
  Object.defineProperty(window, 'Module', {
    configurable: true,
    get() { return module; },
    set(v) {
      module = v;
      if (v && Array.isArray(v.preRun)) v.preRun.push(() => Object.assign(v.ENV, env));
    },
  });
  const post = (text) => fetch('/__collect', { method: 'POST', body: text, keepalive: true }).catch(() => {});
  post(`[safari] ${navigator.userAgent} isolated=${globalThis.crossOriginIsolated} jspi=${typeof WebAssembly.Suspending} ` +
    `sab=${typeof SharedArrayBuffer} env=${JSON.stringify(env)}`);
  let seen = 0;
  setInterval(() => {
    const log = window.wotmLog || [];
    if (log.length > seen) { post(log.slice(seen).join('\n')); seen = log.length; }
    if (globalThis.wotmFrames) post(`[frames] ${JSON.stringify(globalThis.wotmFrames)} t=${performance.now().toFixed(0)}`);
    const heap = window.Module && window.Module.HEAPF32;
    post(`[device] gl_sw=${window.wotmSoftwareGl} gpu=${window.wotmGpu} wasm_mb=${heap ? heap.buffer.byteLength / 1048576 : '?'} ` +
      `gpumesh=${window.Module && window.Module.ENV ? window.Module.ENV.WOTM_GPUMESH : '?'}`);
  }, 2000);
  window.addEventListener('error', (e) => post(`[page error] ${e.message}`));
  window.addEventListener('unhandledrejection', (e) => post(`[page rejection] ${e.reason}`));
})();

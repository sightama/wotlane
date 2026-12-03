// ABOUTME: Page-side half of tools/safari_run.py: sets the game's environment from the address's __env (JSON) before the game loads, and
// ABOUTME: posts the page's game log and frame counters to the local server's /__collect, so a real Safari tab can be read without WebDriver.
'use strict';
(function () {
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
  }, 2000);
  window.addEventListener('error', (e) => post(`[page error] ${e.message}`));
  window.addEventListener('unhandledrejection', (e) => post(`[page rejection] ${e.reason}`));
})();

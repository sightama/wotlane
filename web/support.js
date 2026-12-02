// ABOUTME: Whether this browser can run the game, as a plain message for the front panel (or null when it can), and whether it reads
// ABOUTME: the disc and saves on the main thread. Chromium-based browsers (Chrome, Edge, Brave) and Firefox and Safari (with JSPI) can run it, on a computer or an Android phone; iPhones and iPads can't.
'use strict';

// what the page can see: chromium (Chrome, Edge, Opera...), firefox, safari (WebKit on a computer), jspi (WebAssembly.Suspending), isolated (crossOriginIsolated),
// ios (every iPhone and iPad browser is WebKit underneath, whatever its name)
function supportProblem({ chromium, firefox, safari, jspi, isolated, ios }) {
  if (ios) return 'This game can\'t run on an iPhone or iPad yet: Apple\'s browsers lack what it needs. Open this page in Chrome, Firefox or Edge on a computer or an Android phone.';
  if (!chromium && !firefox && !safari) return 'This game runs in Chrome, Firefox or Edge on a computer or an Android phone. Open this page in one of those.';
  if (!jspi) return firefox ? 'Your Firefox is too old for this game: update Firefox, then reload the page.'
    : safari ? 'This game needs Safari 27 or newer: update macOS, then reload the page.'
    : 'Your browser is too old for this game: update Chrome or Edge, then reload the page.';
  if (!isolated) return 'The page loaded without the settings the game needs. Reload the page; if it keeps happening, tell Lane.';
  return null;
}

// the disc and the save folder read without blocking the main thread (native/wotm_webdisc.cpp, wotm_websave.cpp) everywhere but
// Chromium, whose workers' fetches and OPFS calls go on while the main thread waits (WASMFS's fetch and OPFS backends, the proven path)
function mainThreadFiles({ chromium }) {
  return !chromium;
}

// a disc file's size (for mainThreadFiles reads) from a HEAD reply's content-length, or else from the total in a range probe's
// content-range ("bytes 0-0/<total>"); null when neither says
function fileSize(contentLength, contentRange) {
  const n = Number(contentLength);
  if (contentLength && Number.isInteger(n) && n > 0) return n;
  const total = /\/(\d+)$/.exec(contentRange ?? '');
  return total ? Number(total[1]) : null;
}

// A tab that isn't focused can't take the pointer: Firefox throws from requestPointerLock and Chrome rejects its promise. The game asks
// again later, so the refusal is dropped instead of surfacing as an uncaught error
function guardPointerLock(el) {
  const request = el.requestPointerLock;
  if (typeof request !== 'function') return;
  el.requestPointerLock = function (...args) {
    try {
      const result = request.apply(this, args);
      return typeof result?.catch === 'function' ? result.catch(() => {}) : result;
    } catch (e) {
      return undefined;
    }
  };
}

// the facts above, read from this browser
function browserFacts() {
  const brands = navigator.userAgentData?.brands ?? [];
  return {
    chromium: brands.some((b) => b.brand === 'Chromium'),
    firefox: /Firefox\//.test(navigator.userAgent),
    safari: /Version\/[\d.]+ .*Safari\//.test(navigator.userAgent) && !brands.some((b) => b.brand === 'Chromium'),
    jspi: typeof WebAssembly.Suspending === 'function',
    isolated: globalThis.crossOriginIsolated === true,
    // an iPad asks for the desktop site (a Macintosh user agent), so touch points tell it from a Mac
    ios: /iPhone|iPad|iPod/.test(navigator.userAgent) || (navigator.platform === 'MacIntel' && navigator.maxTouchPoints > 1),
  };
}

if (typeof module !== 'undefined' && module.exports) module.exports = { supportProblem, mainThreadFiles, fileSize, guardPointerLock };
else {
  globalThis.wotmSupportProblem = () => supportProblem(browserFacts());
  globalThis.wotmMainThreadFiles = () => mainThreadFiles(browserFacts());
  globalThis.wotmFileSize = fileSize;
  globalThis.wotmGuardPointerLock = guardPointerLock;
}

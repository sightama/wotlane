// ABOUTME: Whether this browser can run the game, as a plain message for the front panel (or null when it can), and whether it reads
// ABOUTME: the disc and saves on the main thread. Chromium-based browsers (Chrome, Edge, Brave), Firefox and Safari (with JSPI: Safari 27
// ABOUTME: and iOS 27) can run it, on a computer, an Android phone, an iPhone or an iPad.
'use strict';

// what the page can see: chromium (Chrome, Edge, Opera...), firefox, safari (Safari on a Mac), jspi (WebAssembly.Suspending), isolated
// (crossOriginIsolated), ios (every iPhone and iPad browser is WebKit underneath, whatever its name: iOS 27 brings JSPI to all of them)
function supportProblem({ chromium, firefox, safari, jspi, isolated, ios }) {
  if (ios && !jspi) return 'This game needs iOS 27 or newer on an iPhone or iPad: update in Settings, General, Software Update, then reload the page.';
  if (!ios && !chromium && !firefox && !safari) return 'This game runs in Chrome, Firefox, Edge or Safari. Open this page in one of those.';
  if (!jspi) return firefox ? 'Your Firefox is too old for this game: update Firefox, then reload the page.'
    : safari ? 'This game needs Safari 27 or newer: update macOS, then reload the page.'
    : 'Your browser is too old for this game: update Chrome or Edge, then reload the page.';
  if (!isolated) return 'The page loaded without the settings the game needs. Reload the page; if it keeps happening, tell Lane.';
  return null;
}

// the save folder kept without blocking the main thread (native/wotm_websave.cpp) and the whole-game prefetch one chunk at a time,
// everywhere but Chromium, whose workers' OPFS calls go on while the main thread waits (WASMFS's OPFS backend). The disc reads in
// ranges in every browser (boot.js)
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

// an iPhone or iPad, from a navigator: an iPad asks for the desktop site (a Macintosh user agent), so touch points tell it from a Mac
function isIos(nav) {
  return /iPhone|iPad|iPod/.test(nav.userAgent ?? '') || (nav.platform === 'MacIntel' && nav.maxTouchPoints > 1);
}

// Safari on a Mac, from a navigator: its user agent has Version/<n> ... Safari/. Android WebView's has them too, next to Chrome/ (and
// its brands can be missing), so a Chromium token or brand rules it out
function isSafari(nav) {
  const ua = nav.userAgent ?? '';
  return /Version\/[\d.]+ .*Safari\//.test(ua) && !/Chrom(e|ium)\/|Android/.test(ua)
    && !(nav.userAgentData?.brands ?? []).some((b) => b.brand === 'Chromium');
}

// the facts above, read from this browser
function browserFacts() {
  const brands = navigator.userAgentData?.brands ?? [];
  return {
    chromium: brands.some((b) => b.brand === 'Chromium'),
    firefox: /Firefox\//.test(navigator.userAgent),
    safari: isSafari(navigator),
    jspi: typeof WebAssembly.Suspending === 'function',
    isolated: globalThis.crossOriginIsolated === true,
    ios: isIos(navigator),
  };
}

if (typeof module !== 'undefined' && module.exports) module.exports = { supportProblem, mainThreadFiles, fileSize, guardPointerLock, isIos, isSafari };
else {
  globalThis.wotmSupportProblem = () => supportProblem(browserFacts());
  globalThis.wotmMainThreadFiles = () => mainThreadFiles(browserFacts());
  globalThis.wotmFileSize = fileSize;
  globalThis.wotmGuardPointerLock = guardPointerLock;
  globalThis.wotmIsIos = isIos;
}

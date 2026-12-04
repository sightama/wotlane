// ABOUTME: A short on-screen hint about the mouse capture while the game runs: when the game takes the pointer (Esc releases it) and when
// ABOUTME: it lost or could not take the pointer (click the game to capture it). It reads the browser's pointer lock; it changes no input.
'use strict';

(function () {
const SHOW_MS = 4000;
// how long the browser may take to grant a request before it counts as refused (a request without a gesture, after Esc, or in a
// tab that is not focused is refused with no event in some browsers)
const TAKE_MS = 400;
const TEXT = {
  locked: 'Esc releases the mouse',
  unlocked: 'Click the game to capture the mouse. Esc releases it.',
};

// The game (raylib over GLFW) calls canvas.requestPointerLock when its mouse camera wants the pointer and document.exitPointerLock
// when it lets go (in-game menu). Between the two the pointer is wanted: a lock that goes away then (Esc) or never comes gets the
// click hint. The Esc hint shows on the first capture only; the click hint every time
class MouseHint {
  constructor({ doc, canvas, el, setTimer, clearTimer }) {
    Object.assign(this, { doc, canvas, el, setTimer, clearTimer });
    this.wanted = false;
    this.wasLocked = false;
    this.taughtEsc = false;
    this.hideTimer = null;
    this.takeTimer = null;
  }

  install() {
    const { canvas, doc } = this;
    const request = canvas.requestPointerLock;
    canvas.requestPointerLock = (...args) => {
      this.onRequest();
      // a refused request (no gesture, tab not focused): the browser says so with pointerlockerror, or with a rejection in some
      // browsers, which counts the same; the caller still gets the rejection (web/support.js drops it for the game)
      const result = request?.apply(canvas, args);
      return typeof result?.catch === 'function' ? result.catch((e) => { this.onRefused(); throw e; }) : result;
    };
    const exit = doc.exitPointerLock;
    doc.exitPointerLock = (...args) => {
      this.onExit();
      return exit?.apply(doc, args);
    };
    doc.addEventListener('pointerlockchange', () => this.onChange());
    doc.addEventListener('pointerlockerror', () => this.onRefused());
  }

  get locked() { return this.doc.pointerLockElement === this.canvas; }

  onRequest() {
    this.wanted = true;
    this.clearTimer(this.takeTimer);
    this.takeTimer = this.setTimer(() => { if (!this.locked) this.onRefused(); }, TAKE_MS);
  }

  onExit() {
    this.wanted = false;
    this.clearTimer(this.takeTimer);
    this.hide();
  }

  onChange() {
    this.clearTimer(this.takeTimer);
    const locked = this.locked;
    if (locked === this.wasLocked) return;   // a repeated request fires a change event with nothing changed
    this.wasLocked = locked;
    if (locked) {
      if (this.taughtEsc) return this.hide();
      this.taughtEsc = true;
      return this.show(TEXT.locked);
    }
    if (this.wanted) this.show(TEXT.unlocked);
  }

  onRefused() {
    this.clearTimer(this.takeTimer);
    if (this.wanted && !this.locked) this.show(TEXT.unlocked);
  }

  show(text) {
    this.el.textContent = text;
    this.el.hidden = false;
    this.clearTimer(this.hideTimer);
    this.hideTimer = this.setTimer(() => this.hide(), SHOW_MS);
  }

  hide() {
    this.clearTimer(this.hideTimer);
    this.el.hidden = true;
  }
}

// The page's hint (index.html #mouseHint) over `canvas`; null on a touch screen (no mouse to capture) or without the element
function installMouseHint({ win, canvas }) {
  const el = win.document.getElementById('mouseHint');
  if (!el || win.matchMedia?.('(pointer: coarse)').matches) return null;
  const hint = new MouseHint({
    doc: win.document, canvas, el,
    setTimer: (fn, ms) => win.setTimeout(fn, ms), clearTimer: (id) => win.clearTimeout(id),
  });
  hint.install();
  return hint;
}

if (typeof module !== 'undefined' && module.exports) module.exports = { SHOW_MS, TAKE_MS, TEXT, MouseHint, installMouseHint };
else Object.assign(globalThis, { wotmInstallMouseHint: installMouseHint });
})();

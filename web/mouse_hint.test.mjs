// ABOUTME: Tests for web/mouse_hint.js: a short on-screen hint tells the player how the mouse capture works, when the game takes the
// ABOUTME: pointer (Esc releases it) and when it lost or could not take the pointer (click the game to capture it).
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';

const { MouseHint, installMouseHint, SHOW_MS, TAKE_MS, TEXT } = createRequire(import.meta.url)('./mouse_hint.js');

// a document, a canvas and timers the test drives by hand: requestPointerLock and exitPointerLock are what the game's GLFW calls
function fixture() {
  const listeners = {};
  const timers = [];
  let now = 0;
  const canvas = {
    requestPointerLock() { canvas.requests++; return undefined; },
    requests: 0,
  };
  const doc = {
    pointerLockElement: null,
    exitPointerLock() { doc.exits++; },
    exits: 0,
    addEventListener(type, fn) { (listeners[type] ??= []).push(fn); },
  };
  const el = { hidden: true, textContent: '' };
  const fire = (type) => (listeners[type] ?? []).forEach((fn) => fn({ type }));
  const lock = (on) => { doc.pointerLockElement = on ? canvas : null; fire('pointerlockchange'); };
  const advance = (ms) => {
    now += ms;
    for (const t of timers.splice(0)) {
      if (t.at <= now) t.fn(); else timers.push(t);
    }
  };
  const hint = new MouseHint({
    doc, canvas, el,
    setTimer: (fn, ms) => { const t = { fn, at: now + ms }; timers.push(t); return t; },
    clearTimer: (t) => { const i = timers.indexOf(t); if (i >= 0) timers.splice(i, 1); },
  });
  hint.install();
  return { canvas, doc, el, hint, fire, lock, advance };
}

test('the game takes the pointer: the hint says Esc releases it, then goes away', () => {
  const f = fixture();
  f.canvas.requestPointerLock();
  assert.equal(f.canvas.requests, 1, 'the request still reaches the browser');
  f.lock(true);
  assert.equal(f.el.hidden, false);
  assert.equal(f.el.textContent, TEXT.locked);
  f.advance(SHOW_MS - 1);
  assert.equal(f.el.hidden, false);
  f.advance(1);
  assert.equal(f.el.hidden, true);
});

test('the pointer is lost while the game still wants it (Esc): the hint says to click the game', () => {
  const f = fixture();
  f.canvas.requestPointerLock();
  f.lock(true);
  f.advance(SHOW_MS);
  f.lock(false);
  assert.equal(f.el.hidden, false);
  assert.equal(f.el.textContent, TEXT.unlocked);
  f.advance(SHOW_MS);
  assert.equal(f.el.hidden, true);
});

test('a request the browser does not grant (no gesture, tab not focused) shows the click hint after TAKE_MS', () => {
  const f = fixture();
  f.canvas.requestPointerLock();
  assert.equal(f.el.hidden, true, 'nothing yet: the lock may still come');
  f.advance(TAKE_MS);
  assert.equal(f.el.hidden, false);
  assert.equal(f.el.textContent, TEXT.unlocked);
});

test('a refused request clears the take timer: no second click hint from it, and the browser\'s rejection is caught', async () => {
  const f = fixture();
  f.canvas.requestPointerLock = () => Promise.reject(new Error('not focused'));
  const hint = new MouseHint({ doc: f.doc, canvas: f.canvas, el: f.el, setTimer: f.hint.setTimer, clearTimer: f.hint.clearTimer });
  hint.install();
  const result = f.canvas.requestPointerLock();
  await result;   // the wrapper hands back a promise that does not reject
  f.fire('pointerlockerror');
  assert.equal(f.el.textContent, TEXT.unlocked);
  f.el.textContent = '';
  f.advance(TAKE_MS);
  assert.equal(f.el.textContent, '', 'the take timer was cleared by the refusal');
});

test('a request that is granted in time shows no click hint', () => {
  const f = fixture();
  f.canvas.requestPointerLock();
  f.advance(TAKE_MS - 50);
  f.lock(true);
  assert.equal(f.el.textContent, TEXT.locked);
  f.advance(SHOW_MS);
  assert.equal(f.el.hidden, true);
  f.advance(TAKE_MS);
  assert.equal(f.el.hidden, true, 'the take timer was cleared by the lock');
});

test('a pointerlockerror counts as a refused request', () => {
  const f = fixture();
  f.canvas.requestPointerLock();
  f.fire('pointerlockerror');
  assert.equal(f.el.hidden, false);
  assert.equal(f.el.textContent, TEXT.unlocked);
});

test('the game lets the pointer go itself (menu): no hint, and the release that follows is not a loss', () => {
  const f = fixture();
  f.canvas.requestPointerLock();
  f.lock(true);
  f.advance(SHOW_MS);
  f.doc.exitPointerLock();
  assert.equal(f.doc.exits, 1, 'the exit still reaches the browser');
  f.lock(false);
  assert.equal(f.el.hidden, true);
  f.advance(TAKE_MS + SHOW_MS);
  assert.equal(f.el.hidden, true);
});

test('the Esc hint shows on the first capture only; the click hint every time the pointer is lost', () => {
  const f = fixture();
  f.canvas.requestPointerLock();
  f.lock(true);
  assert.equal(f.el.textContent, TEXT.locked);
  f.advance(SHOW_MS);
  f.lock(false);
  assert.equal(f.el.textContent, TEXT.unlocked);
  f.advance(SHOW_MS);
  f.canvas.requestPointerLock();
  f.lock(true);
  assert.equal(f.el.hidden, true, 'the player has seen how Esc works');
  f.lock(false);
  assert.equal(f.el.hidden, false);
  assert.equal(f.el.textContent, TEXT.unlocked);
});

test('a second change event while still locked (a repeated request) changes nothing', () => {
  const f = fixture();
  f.canvas.requestPointerLock();
  f.lock(true);
  f.canvas.requestPointerLock();
  f.lock(true);
  assert.equal(f.el.hidden, false);
  assert.equal(f.el.textContent, TEXT.locked);
});

test('a lock the page did not ask for (nothing requested) shows nothing', () => {
  const f = fixture();
  f.lock(false);
  f.advance(SHOW_MS);
  assert.equal(f.el.hidden, true);
});

test('installMouseHint: nothing on a touch screen (no mouse to capture) or without the hint element', () => {
  const win = { document: { getElementById: () => null, addEventListener() {} }, matchMedia: () => ({ matches: false }), setTimeout() {}, clearTimeout() {} };
  assert.equal(installMouseHint({ win, canvas: {} }), null);
  const el = { hidden: true };
  const coarse = { ...win, document: { getElementById: () => el, addEventListener() {} }, matchMedia: () => ({ matches: true }) };
  assert.equal(installMouseHint({ win: coarse, canvas: {} }), null);
  const fine = { ...win, document: { getElementById: () => el, addEventListener() {} } };
  assert.ok(installMouseHint({ win: fine, canvas: { requestPointerLock() {} } }) instanceof MouseHint);
});

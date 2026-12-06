// ABOUTME: Tests for web/support.js: the plain message a player gets when their browser can't run the game (Chromium-based browsers,
// ABOUTME: Firefox, Safari and iPhones and iPads with JSPI can), or none. Run: node --test web/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';

const { supportProblem, mainThreadFiles, fileSize, guardPointerLock, isIos, isSafari } = createRequire(import.meta.url)('./support.js');
const chrome = { chromium: true, firefox: false, jspi: true, isolated: true, ios: false };
const firefox = { ...chrome, chromium: false, firefox: true };
const safari = { ...chrome, chromium: false, firefox: false, safari: true };
const other = { ...chrome, chromium: false, firefox: false };
const iphone = { ...other, ios: true };

test('desktop Chrome or Edge with everything: no message', () => {
  assert.equal(supportProblem(chrome), null);
});

test('Firefox with JSPI runs it (on range reads); without JSPI it asks to update', () => {
  assert.equal(supportProblem(firefox), null);
  assert.match(supportProblem({ ...firefox, jspi: false }), /update Firefox/);
});

test('a browser that is not Chromium, Firefox or Safari: says which browsers work', () => {
  assert.match(supportProblem(other), /Chrome, Firefox, Edge or Safari/);
});

test('Safari on a computer with JSPI (Safari 27) runs it on range reads; without JSPI it asks for Safari 27', () => {
  assert.equal(supportProblem(safari), null);
  assert.equal(mainThreadFiles(safari), true);
  assert.match(supportProblem({ ...safari, jspi: false }), /Safari 27/);
});

test('the disc and saves read on the main thread everywhere but Chromium (which keeps its proven worker backends)', () => {
  assert.equal(mainThreadFiles(chrome), false);
  assert.equal(mainThreadFiles(firefox), true);
});

test('an iPhone or iPad with JSPI (iOS 27, any browser there is WebKit) runs it on range reads', () => {
  assert.equal(supportProblem(iphone), null);
  assert.equal(supportProblem({ ...iphone, safari: true }), null);
  assert.equal(mainThreadFiles(iphone), true);
});

test('an iPhone or iPad without JSPI: asks for iOS 27, whatever the browser calls itself', () => {
  for (const facts of [iphone, { ...iphone, safari: true }, { ...iphone, chromium: true }, { ...iphone, firefox: true }])
    assert.match(supportProblem({ ...facts, jspi: false }), /iOS 27/);
});

test('an iPhone or iPad loaded without isolation: says to reload', () => {
  assert.match(supportProblem({ ...iphone, isolated: false }), /reload/i);
});

test('an old Chrome without JSPI: asks to update', () => {
  assert.match(supportProblem({ ...chrome, jspi: false }), /update/);
});

test('the page not isolated (a proxy dropped its headers): says to reload', () => {
  assert.match(supportProblem({ ...chrome, isolated: false }), /reload/i);
});

test('a disc file size from a HEAD content-length, else from a range probe content-range total', () => {
  assert.equal(fileSize('7414808', null), 7414808);
  assert.equal(fileSize(null, 'bytes 0-0/1258815488'), 1258815488);
  assert.equal(fileSize('0', 'bytes 0-0/12'), 12);   // a HEAD with no body length says 0
  assert.equal(fileSize(null, 'bytes 0-0/*'), null);
  assert.equal(fileSize(null, null), null);
  assert.equal(fileSize('abc', null), null);
});

test('a pointer lock request on a tab that is not focused neither throws (Firefox) nor leaves a rejected promise (Chrome)', async () => {
  const calls = [];
  const throwing = { requestPointerLock(...a) { calls.push(a); throw new Error('WrongDocumentError'); } };
  guardPointerLock(throwing);
  assert.equal(throwing.requestPointerLock({ unadjustedMovement: true }), undefined);
  assert.deepEqual(calls, [[{ unadjustedMovement: true }]]);

  const rejecting = { requestPointerLock() { return Promise.reject(new Error('NotAllowedError')); } };
  guardPointerLock(rejecting);
  await rejecting.requestPointerLock();   // would be an unhandled rejection without the guard
});

test('a pointer lock request that works keeps its result and its this', () => {
  const el = { requestPointerLock() { return this === el ? 'locked' : 'wrong this'; } };
  guardPointerLock(el);
  assert.equal(el.requestPointerLock(), 'locked');
});

test('an element without pointer lock is left alone', () => {
  const el = {};
  guardPointerLock(el);
  assert.equal('requestPointerLock' in el, false);
});

test('an iPhone or iPad from its user agent, and an iPad asking for the desktop site (a Mac user agent) from its touch points', () => {
  assert.equal(isIos({ userAgent: 'Mozilla/5.0 (iPhone; CPU iPhone OS 27_0 like Mac OS X) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/27.0 Mobile/15E148 Safari/604.1' }), true);
  assert.equal(isIos({ userAgent: 'Mozilla/5.0 (iPhone; CPU iPhone OS 27_0 like Mac OS X) AppleWebKit/605.1.15 (KHTML, like Gecko) CriOS/140.0 Mobile/15E148 Safari/604.1' }), true);
  const mac = 'Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/27.2 Safari/605.1.15';
  assert.equal(isIos({ userAgent: mac, platform: 'MacIntel', maxTouchPoints: 5 }), true);
  assert.equal(isIos({ userAgent: mac, platform: 'MacIntel', maxTouchPoints: 0 }), false);
  assert.equal(isIos({}), false);
});

test('Safari on a Mac from its user agent; Chromium-based browsers and Android WebView are not Safari, with or without their brands', () => {
  assert.equal(isSafari({ userAgent: 'Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/27.2 Safari/605.1.15' }), true);
  assert.equal(isSafari({ userAgent: 'Mozilla/5.0 (Linux; Android 14; wv) AppleWebKit/537.36 (KHTML, like Gecko) Version/4.0 Chrome/140.0.0.0 Mobile Safari/537.36' }), false);
  assert.equal(isSafari({ userAgent: 'Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/140.0.0.0 Safari/537.36' }), false);
  assert.equal(isSafari({ userAgent: 'Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/27.2 Safari/605.1.15', userAgentData: { brands: [{ brand: 'Chromium' }] } }), false);
  assert.equal(isSafari({}), false);
});

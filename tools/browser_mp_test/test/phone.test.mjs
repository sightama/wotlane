// ABOUTME: Tests for lib/phone.mjs: the browser context a check opens for a phone (what web/lobby.js phoneDevice reads), a phone's
// ABOUTME: screen alone, or a computer, in Chromium (an Android phone) and in WebKit (an iPhone). Run: node --test tools/browser_mp_test/test/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { contextOptions, ANDROID_UA } from '../lib/phone.mjs';

const iphone = { viewport: { width: 664, height: 302 }, userAgent: 'Mozilla/5.0 (iPhone; CPU iPhone OS 15_0 like Mac OS X)', deviceScaleFactor: 3, isMobile: true, hasTouch: true, defaultBrowserType: 'webkit' };
const devices = { 'iPhone 13 landscape': iphone };

test('a phone in Chromium is an Android phone: mobile flag, touch and an Android user agent', () => {
  assert.deepEqual(contextOptions(devices, 'chromium', 'phone'),
    { viewport: { width: 412, height: 915 }, deviceScaleFactor: 2.625, isMobile: true, hasTouch: true, userAgent: ANDROID_UA });
  assert.match(ANDROID_UA, /Android/);
  assert.deepEqual(contextOptions(devices, 'chrome', 'phone'), contextOptions(devices, 'chromium', 'phone'));
});

test('a phone in WebKit is Playwright\'s iPhone 13 held sideways, without its browser type (not a context option)', () => {
  const { defaultBrowserType, ...rest } = iphone;
  assert.deepEqual(contextOptions(devices, 'webkit', 'phone'), rest);
});

test('a phone\'s screen alone has the size and density but no mobile flag, touch or phone user agent', () => {
  assert.deepEqual(contextOptions(devices, 'chromium', 'phone-size'), { viewport: { width: 412, height: 915 }, deviceScaleFactor: 2.625 });
  assert.deepEqual(contextOptions(devices, 'webkit', 'phone-size'), { viewport: { width: 664, height: 302 }, deviceScaleFactor: 3 });
});

test('a computer is a 960x540 window in every browser; Firefox has no phone', () => {
  for (const b of ['chromium', 'chrome', 'webkit', 'firefox']) assert.deepEqual(contextOptions(devices, b, 'desktop'), { viewport: { width: 960, height: 540 } });
  assert.throws(() => contextOptions(devices, 'firefox', 'phone'), /firefox/);
});

// ABOUTME: The browser context a check opens for a device: a phone (what web/lobby.js phoneDevice reads: the mobile flag, touch, a phone
// ABOUTME: user agent), a phone's screen alone (a phone-class device the page's gates let through), or a computer's window.

export const ANDROID_UA = 'Mozilla/5.0 (Linux; Android 14; Pixel 8) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Mobile Safari/537.36';

// `devices`: Playwright's device list; `browser`: chromium, chrome, webkit or firefox; `view`: phone, phone-size or desktop. Chromium's
// phone is an Android phone (412x915 at 2.625x), WebKit's Playwright's iPhone 13 held sideways; Firefox has no mobile emulation
export function contextOptions(devices, browser, view) {
  if (view === 'desktop') return { viewport: { width: 960, height: 540 } };
  if (browser === 'firefox') throw new Error(`firefox has no ${view} view`);
  const phone = browser === 'webkit'
    ? (({ defaultBrowserType, ...d }) => d)(devices['iPhone 13 landscape'])
    : { viewport: { width: 412, height: 915 }, deviceScaleFactor: 2.625, isMobile: true, hasTouch: true, userAgent: ANDROID_UA };
  return view === 'phone' ? phone : { viewport: phone.viewport, deviceScaleFactor: phone.deviceScaleFactor };
}

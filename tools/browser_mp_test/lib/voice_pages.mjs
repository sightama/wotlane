// ABOUTME: Pages for the voice checks without the game: a muted headless browser with a fake microphone, pages that count their
// ABOUTME: microphone requests, hosting and joining a private lobby from the front panel, and reads of the page's voice state.
import { chromiumOptions, launchFirefox } from './infra.mjs';

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

// Chromium (fake microphone and no prompt) or Firefox (its fake microphone, no prompt; the local relay is on 127.0.0.1, which Firefox
// leaves out of ICE unless told)
export async function launchVoiceBrowser(pw, kind = 'chromium') {
  if (kind === 'firefox')
    return launchFirefox(pw, { prefs: { 'media.navigator.streams.fake': true, 'media.navigator.permission.disabled': true, 'media.peerconnection.ice.loopback': true } });
  const opts = chromiumOptions({ browser: 'chromium' });
  opts.args.push('--use-fake-device-for-media-stream', '--use-fake-ui-for-media-stream');
  return pw.chromium.launch(opts);
}

// A page of its own (its own storage) on the front panel as `name`; `errors` gets its page errors. window.micAsks counts its
// microphone requests: a page must hold one session (and one live mic) at most
export async function openVoicePage(browser, kind, url, name, errors) {
  const ctx = await browser.newContext({ viewport: { width: 480, height: 900 }, ...(kind === 'firefox' ? {} : { permissions: ['microphone'] }) });
  // window.micDelayMs holds the answer back (a permission prompt left open); window.micTracks keeps every track handed out
  await ctx.addInitScript(() => {
    window.micAsks = 0;
    window.micDelayMs = 0;
    window.micTracks = [];
    const md = navigator.mediaDevices;
    const ask = md.getUserMedia.bind(md);
    md.getUserMedia = async (c) => {
      ++window.micAsks;
      await new Promise((r) => setTimeout(r, window.micDelayMs));
      const s = await ask(c);
      window.micTracks.push(...s.getAudioTracks());
      return s;
    };
  });
  const page = await ctx.newPage();
  page.on('pageerror', (e) => errors.push(`${name}: ${e.message}`));
  await page.goto(url);
  await page.fill('#name', name);
  return page;
}

// hosts a private lobby; resolves with its code
export async function host(page) {
  await page.locator('#host:not([disabled])').waitFor({ timeout: 20000 });
  await page.click('#host');
  await page.locator('#inLobby:not([hidden])').waitFor({ timeout: 10000 });
  return (await page.locator('#code').textContent()).trim();
}

export async function join(page, code) {
  await page.locator('#join:not([disabled])').waitFor({ timeout: 20000 });
  await page.fill('#joinCode', code);
  await page.click('#join');
  await page.locator('#inLobby:not([hidden])').waitFor({ timeout: 10000 });
}

export const voiceState = (page) => page.evaluate(() => window.wotmVoice?.state());
export const voiceStats = (page) => page.evaluate(() => window.wotmVoice.stats());

// every page has `links` links, all connected, relay on both ends
export async function allLinked(pages, links) {
  const stats = await Promise.all(pages.map(voiceStats));
  return stats.every((s) => s.length === links && s.every((l) => l.state === 'connected' && l.local === 'relay' && l.remote === 'relay'));
}

// voice on: a page turns it on by itself as it joins (web/voice_ui.js autoStart); one where it did not within `ms` (a site from before
// that, a browser that said no earlier) is turned on with its button, clicked through the DOM (a page in the fight has the panel hidden)
export async function voiceOn(page, ms = 5000) {
  if (await until(async () => (await voiceState(page))?.on, ms)) return true;
  await page.evaluate(() => document.getElementById('voiceToggle').click());
  return until(async () => (await voiceState(page)).on, 5000);
}

export async function until(fn, ms = 15000) {
  const end = Date.now() + ms;
  while (Date.now() < end) { if (await fn()) return true; await sleep(250); }
  return false;
}

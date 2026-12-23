// ABOUTME: The Chromium-family browser binary the level editor's page tests drive headless over DevTools: Edge or Chrome on Windows
// ABOUTME: and Linux, and on macOS Playwright's own Chromium (the installed Chrome is refused there, see refuseUnsafeLaunch).
import fs from 'node:fs';
import { loadPlaywright } from '../browser_mp_test/lib/infra.mjs';

const INSTALLED = ['C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe', 'C:/Program Files/Microsoft/Edge/Application/msedge.exe',
  'C:/Program Files/Google/Chrome/Application/chrome.exe', '/usr/bin/microsoft-edge', '/usr/bin/google-chrome', '/usr/bin/chromium'];

// the binary's path, or null when there is none; on macOS a headless installed Chrome took Lane's focus while Lane was at the Mac
export async function testBrowser() {
  if (process.platform !== 'darwin') return INSTALLED.find((p) => fs.existsSync(p)) ?? null;
  try {
    const path = (await loadPlaywright()).chromium.executablePath();
    return fs.existsSync(path) ? path : null;
  } catch { return null; }
}

// ABOUTME: Starts the headless Chromium-family browser the level editor's page tests drive over DevTools: Edge or Chrome on Windows
// ABOUTME: and Linux, and on macOS Playwright's headless Chromium through the guarded launch (the installed Chrome is refused there).
import { spawn, spawnSync } from 'node:child_process';
import fs from 'node:fs';
import { loadPlaywright, muted } from '../browser_mp_test/lib/infra.mjs';

const INSTALLED = ['C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe', 'C:/Program Files/Microsoft/Edge/Application/msedge.exe',
  'C:/Program Files/Google/Chrome/Application/chrome.exe', '/usr/bin/microsoft-edge', '/usr/bin/google-chrome', '/usr/bin/chromium'];

// kill a program and what it started (on Windows kill() only reaches the launcher, and Edge has helper processes)
export const killTree = (c) => {
  if (!c || !c.pid) return;
  try { if (process.platform === 'win32') spawnSync('taskkill', ['/PID', String(c.pid), '/T', '/F'], { stdio: 'ignore' }); else c.kill(); } catch { /* gone */ }
};

// a headless browser with its DevTools on `port`, its profile in `profile` and `args` added, open on about:blank: { stop() }, or null
// when there is none. On macOS a headless installed Chrome took Lane's focus while Lane was at the Mac, so there Playwright starts its
// own headless shell (refuseUnsafeLaunch checks the options)
export async function startTestBrowser(port, profile, args) {
  if (process.platform !== 'darwin') {
    const exe = INSTALLED.find((p) => fs.existsSync(p));
    if (!exe) return null;
    const child = spawn(exe, ['--headless=new', '--mute-audio', `--remote-debugging-port=${port}`, ...args, `--user-data-dir=${profile}`, 'about:blank'], { stdio: 'ignore' });
    return { stop: () => killTree(child) };
  }
  try {
    const pw = await loadPlaywright();
    const context = await pw.chromium.launchPersistentContext(profile, muted('chromium', { headless: true, viewport: null, args: [`--remote-debugging-port=${port}`, ...args] }));
    return { stop: () => context.close().catch(() => {}) };
  } catch (e) {
    console.error(`Playwright's Chromium did not start: ${e.message.split('\n')[0]}`);
    return null;
  }
}

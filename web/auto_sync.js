// ABOUTME: When the signed-in account's saves sync by themselves (web/account_ui.js): after a quiet moment following each reason to sync,
// ABOUTME: at once when the page is hidden or closed, one sync at a time, a longer wait after each failure; and the "Saves synced" line.

export const QUIET_MS = 2000;
// the account service allows 30 uploads an hour (accounts/server.mjs), so a failing sync backs off to half an hour between tries
export const FIRST_RETRY_MS = 30_000;
export const MAX_RETRY_MS = 30 * 60_000;

const realTimers = { setTimeout: (fn, ms) => setTimeout(fn, ms), clearTimeout: (id) => clearTimeout(id), now: () => Date.now() };

// `run()`: one sync, resolving to true when it worked; `timers`: {setTimeout, clearTimeout, now} (or a test's clock).
// request(): a reason to sync (the saves changed), synced after `quietMs` without another. flush(): sync now (the page is going away).
// Neither syncs sooner than the wait after a failure
export function autoSync({ run, quietMs = QUIET_MS, timers = realTimers }) {
  let timer = null;
  let running = false;
  let again = false;      // a reason came while a sync ran
  let failures = 0;
  let notBefore = 0;      // no sync before this time (after a failure)

  function at(time) {
    if (timer !== null) timers.clearTimeout(timer);
    timer = timers.setTimeout(start, Math.max(0, time - timers.now()));
  }

  async function start() {
    timer = null;
    running = true;
    let ok = false;
    try {
      ok = await run();
    } catch {
      ok = false;
    }
    running = false;
    if (ok) {
      failures = 0;
      notBefore = 0;
      if (again) request();
    } else {
      failures++;
      notBefore = timers.now() + Math.min(FIRST_RETRY_MS * 2 ** (failures - 1), MAX_RETRY_MS);
      at(notBefore);
    }
    again = false;
  }

  function request() {
    if (running) {
      again = true;
      return;
    }
    at(Math.max(timers.now() + quietMs, notBefore));
  }

  function flush() {
    if (running) {
      again = true;
      return;
    }
    if (timers.now() < notBefore) return;
    if (timer !== null) timers.clearTimeout(timer);
    start();
  }

  return { request, flush };
}

// the status line after the saves last synced at `at` (ms; null: not yet)
export function syncedText(at, now) {
  if (at === null) return '';
  const min = Math.floor((now - at) / 60_000);
  if (min < 1) return 'Saves synced just now.';
  if (min < 60) return `Saves synced ${min} min ago.`;
  const hours = Math.floor(min / 60);
  if (hours < 24) return `Saves synced ${hours} ${hours === 1 ? 'hour' : 'hours'} ago.`;
  return `Saves synced ${new Date(at).toLocaleString()}.`;
}

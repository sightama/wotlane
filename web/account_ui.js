// ABOUTME: The Saves tab's Account section: sign in (the accounts service's /api/signin page), saves that sync with the account by themselves
// ABOUTME: (web/auto_sync.js), the choice when both sides have new progress, Restore from account, sign out, and delete my account.
import { accountsApi, syncSaves, settleConflict, forgetAccount, startFresh, restoreFromAccount, deleteEverywhere } from './cloud_saves.js';
import { gameRunningElsewhere } from './gamelock.js';
import { autoSync, syncedText } from './auto_sync.js';

const $ = (id) => document.getElementById(id);
const root = () => navigator.storage.getDirectory();
const plural = (n, one, many) => `${n} ${n === 1 ? one : many}`;
const brief = (s) => (s.files ? `${plural(s.slots.length, 'adventure slot', 'adventure slots')}, ${s.tokens ?? 0} battle tokens` : 'no saves');

// `confirm({text, ok, run})`: the Saves tab's own yes/no; `refreshSaves()`: redraws the tab after the saves changed. Returns
// {savesChanged()}: the Saves tab changed this browser's saves (a restore, a delete), so they sync after a quiet moment; {state()}: 'in',
// 'out' or 'checking' (the service has not answered yet); {startFresh()} and {deleteEverywhere()}: Delete all's two choices signed in, for
// the account's side (the Saves tab deletes this browser's saves)
export function initAccount({ confirm, refreshSaves, api = accountsApi(), memory = globalThis.localStorage }) {
  const say = (text) => { $('accountMsg').textContent = text; };
  let email = null;
  let unreached = false;   // the service could not be reached at page load: signed in or not is still unknown
  let pending = null;   // the conflict the choice on screen answers
  let synced = null;    // when the last sync finished (ms), for the status line
  let downloaded = false;   // the last sync brought the account's saves in (what was here is kept as an automatic backup)
  let later = false;    // a hidden page's sync left a download or a choice for when the page shows again

  // the status line: how long ago the saves synced, kept current while it shows that
  const status = () => syncedText(synced, Date.now()) + (downloaded ? ' Your account\'s saves were brought in; what was here is kept as an ' +
    'automatic backup.' : '');
  setInterval(() => { if (synced !== null && $('accountMsg').textContent.startsWith('Saves synced')) say(status()); }, 30_000);

  function show(me) {
    email = me?.email ?? null;
    const checking = !me && unreached;
    $('accountText').textContent = me
      ? `Signed in as ${me.email}. Your saves sync with your account by themselves; a game's progress goes up when you quit it to the menu, ` +
        'so quit before you play on another device.'
      : checking ? 'Checking your account...'
        : 'Sign in to keep your saves on the server and carry on with your campaign from any browser. Optional: everything works without it.';
    $('signIn').hidden = Boolean(me) || checking;
    for (const id of ['signOut', 'signOutEverywhere', 'deleteAccount']) $(id).hidden = !me;
    $('restoreFromAccount').hidden = !me?.saves;
  }

  function ask(conflict) {
    pending = conflict;
    $('accountConflictText').textContent = `This browser and your account both have progress the other lacks. This browser: ` +
      `${brief(conflict.local)}. Your account: ${brief(conflict.server)}. Which one do you keep? The other is kept as a backup.`;
    $('accountConflict').hidden = false;
    $('cloudNote').hidden = false;
  }

  async function report(result) {
    pending = null;
    $('accountConflict').hidden = true;
    $('cloudNote').hidden = true;
    if (result.state === 'conflict') {
      say('');
      ask(result);
    } else if (result.state === 'error') {
      say(`Could not sync: ${result.message}`);
    } else if (result.state === 'later') {
      later = true;
      say(status());
    } else if (result.state === 'fresh') {
      say('This browser started fresh. Your account keeps its saves: Restore from account brings them here.');
    } else if (result.state !== 'signed-out') {
      synced = Date.now();
      downloaded = result.state === 'downloaded';
      say(status());
    }
    if (result.state === 'downloaded') await refreshSaves();
    let me;
    try {
      me = await api.me();
    } catch {
      return;   // out of reach for now: the last known account stays, and the next sync tries again
    }
    unreached = false;
    show(me);
  }

  // the saves change only on the front panel, never while a game runs in this browser, one sync at a time across its tabs. A game
  // started meanwhile waits for `wotlane-saves` before it reads its saves (web/boot.js). Returns the result it shows
  const BUSY = { state: 'error', message: 'a game is running in a tab of this browser. Close it to sync your saves.' };
  async function exclusive(work) {
    const guarded = async () => ((await gameRunningElsewhere(navigator.locks)) ? BUSY : work());
    let result;
    try {
      result = await (navigator.locks ? navigator.locks.request('wotlane-saves', guarded) : guarded());
    } catch (e) {
      result = { state: 'error', message: e.message };
    }
    await report(result);
    return result;
  }

  // a sync the page starts by itself: only signed in, with no choice waiting on the player, and never under a running game (it reads
  // and writes its saves itself; a game that ends reloads its page, and the load syncs). True unless it failed (auto_sync.js waits longer)
  // A hidden page only sends its progress up: it may be killed at any moment, which would tear a download
  async function syncByItself() {
    const uploadOnly = document.hidden;
    if ((!email && !unreached) || pending) return true;
    if (await gameRunningElsewhere(navigator.locks)) return true;
    say('Syncing...');
    return (await exclusive(async () => syncSaves({ root: await root(), api, memory, uploadOnly }))).state !== 'error';
  }
  const auto = autoSync({ run: syncByItself });
  // best effort: a hidden page may be closed or frozen next, and a closing one may not finish the sync
  document.addEventListener('visibilitychange', () => {
    if (document.hidden) auto.flush();
    else if (later) {
      later = false;
      auto.request();
    }
  });
  window.addEventListener('pagehide', () => auto.flush());

  $('signIn').addEventListener('click', () => { location.href = '/api/signin'; });
  // the choice answers the conflict on screen once: a second click while it applies does nothing
  const settle = (keep) => {
    const conflict = pending;
    if (!conflict) return;
    pending = null;
    say('Syncing...');
    exclusive(async () => settleConflict({ root: await root(), api, memory, keep, conflict }));
  };
  $('keepLocal').addEventListener('click', () => settle('local'));
  $('keepServer').addEventListener('click', () => settle('server'));
  // the section after the account left this browser: no choice on screen, and nothing of the account kept here
  function signedOut(message) {
    say(message);
    pending = null;
    $('accountConflict').hidden = true;
    $('cloudNote').hidden = true;
    forgetAccount(memory);
    show(null);
  }
  const signOut = (logout, message) => async () => {
    try {
      await logout();
    } catch (e) {
      return say(`Could not sign out: ${e.message}`);
    }
    signedOut(message);
  };
  $('signOut').addEventListener('click', signOut(() => api.logout(), 'Signed out. Your saves stay in this browser.'));
  $('signOutEverywhere').addEventListener('click', signOut(() => api.logoutEverywhere(),
    'Signed out on every device. Your saves stay in this browser and in your account.'));
  $('restoreFromAccount').addEventListener('click', () => confirm({
    text: 'Bring your account\'s saves into this browser? What is here now is kept as an automatic backup first.',
    ok: 'Restore from account',
    // the Saves tab holds `wotlane-saves` while this runs
    run: async () => {
      say('Syncing...');
      await report((await gameRunningElsewhere(navigator.locks)) ? BUSY : await restoreFromAccount({ root: await root(), api, memory }));
    },
  }));
  $('deleteAccount').addEventListener('click', () => confirm({
    text: `Delete your account (${email}) and every save kept on the server? This browser's saves stay here. Server backups that still ` +
      'hold them are gone within 14 days.',
    ok: 'Delete my account',
    run: async () => {
      await api.deleteAccount();
      signedOut('Your account and its saves were deleted.');
    },
  }));

  // at page load: no /api on this site means no section at all
  (async () => {
    if (!(await api.config())) return;
    $('account').hidden = false;
    let me = null;
    try {
      me = await api.me();
    } catch (e) {
      say(`Your account could not be reached: ${e.message}`);
      unreached = true;
    }
    show(me);
    if (me || unreached) auto.flush();   // the return from sign-in, and the end of a game, land here too
  })();

  return {
    savesChanged: () => auto.request(),
    state: () => (email ? 'in' : unreached ? 'checking' : 'out'),
    startFresh: () => startFresh({ api, memory }),
    deleteEverywhere: () => deleteEverywhere({ api, memory }),
  };
}

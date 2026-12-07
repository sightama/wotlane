// ABOUTME: The Saves tab's Account section: sign in (the accounts service's /api/signin page), sync this browser's saves with the account
// ABOUTME: at page load and on Sync now, the choice when both sides have new progress, sign out (here or everywhere), and delete my account.
import { accountsApi, syncSaves, settleConflict, forgetAccount } from './cloud_saves.js';
import { gameRunningElsewhere } from './gamelock.js';

const $ = (id) => document.getElementById(id);
const root = () => navigator.storage.getDirectory();
const when = (ms) => new Date(ms).toLocaleString();
const plural = (n, one, many) => `${n} ${n === 1 ? one : many}`;
const brief = (s) => (s.files ? `${plural(s.slots.length, 'adventure slot', 'adventure slots')}, ${s.tokens ?? 0} battle tokens` : 'no saves');

// `confirm({text, ok, run})`: the Saves tab's own yes/no; `refreshSaves()`: redraws the tab after the saves changed
export function initAccount({ confirm, refreshSaves, api = accountsApi(), memory = globalThis.localStorage }) {
  const say = (text) => { $('accountMsg').textContent = text; };
  let email = null;
  let pending = null;   // the conflict the choice on screen answers

  const RESULT = {
    'in-sync': 'Your saves match your account.',
    uploaded: 'This browser\'s saves were sent to your account.',
    downloaded: 'Your account\'s saves were brought into this browser (what was here is kept as an automatic backup).',
  };

  function show(me) {
    email = me?.email ?? null;
    $('accountText').textContent = me
      ? `Signed in as ${me.email}.${me.saves ? ` Your account's saves were last sent ${when(me.saves.uploaded)}.` : ' Your account has no saves yet.'}`
      : 'Sign in to keep your saves on the server and carry on with your campaign from any browser. Optional: everything works without it.';
    $('signIn').hidden = Boolean(me);
    for (const id of ['syncNow', 'signOut', 'signOutEverywhere', 'deleteAccount']) $(id).hidden = !me;
  }

  function ask(conflict) {
    pending = conflict;
    $('accountConflictText').textContent = `This browser and your account both have progress the other lacks. This browser: ` +
      `${brief(conflict.local)}. Your account: ${brief(conflict.server)}. Which one do you keep? The other is kept as a backup.`;
    $('accountConflict').hidden = false;
    $('cloudNote').hidden = false;
  }

  async function report(result) {
    $('accountConflict').hidden = true;
    $('cloudNote').hidden = true;
    if (result.state === 'conflict') ask(result);
    else if (result.state === 'error') say(`Could not sync: ${result.message}`);
    else if (result.state !== 'signed-out') say(RESULT[result.state]);
    if (result.state === 'downloaded') await refreshSaves();
    show(await api.me().catch(() => null));
  }

  // the saves change only on the front panel, never while a game runs in this browser, one sync at a time across its tabs. A game
  // started meanwhile waits for `wotlane-saves` before it reads its saves (web/boot.js)
  const BUSY = { state: 'error', message: 'a game is running in a tab of this browser. Close it to sync your saves.' };
  async function exclusive(work) {
    const guarded = async () => ((await gameRunningElsewhere(navigator.locks)) ? BUSY : work());
    try {
      await report(await (navigator.locks ? navigator.locks.request('wotlane-saves', guarded) : guarded()));
    } catch (e) {
      say(`Could not sync: ${e.message}`);
    }
  }

  const syncNow = async () => syncSaves({ root: await root(), api, memory });

  $('signIn').addEventListener('click', () => { location.href = '/api/signin'; });
  $('syncNow').addEventListener('click', () => { say('Syncing...'); exclusive(syncNow); });
  const settle = (keep) => {
    say('Syncing...');
    exclusive(async () => settleConflict({ root: await root(), api, memory, keep, conflict: pending }));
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
    }
    show(me);
    if (me) await exclusive(syncNow);
  })();

  return { sync: () => exclusive(syncNow) };
}

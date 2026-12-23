// ABOUTME: Optional sign-in check in real browsers, without the game: the accounts service with its dev identity, web/ served as the site
// ABOUTME: through serve_web.py --api, two muted browser profiles of one account. Sign in, saves sync by themselves, a conflict, sign out, delete.
// Usage: node tools/browser_mp_test/account_saves.mjs [--browser chromium|chrome|firefox] [--headed] [--keep-shots <dir>]
//   headless and muted by default; chrome is the installed Google Chrome (WOTM_ALLOW_INSTALLED_CHROME=1 only), firefox Playwright's Firefox (media.volume_scale 0)
import { spawn } from 'node:child_process';
import { mkdtempSync, mkdirSync, openSync, readFileSync } from 'node:fs';
import { join } from 'node:path';
import os from 'node:os';
import { parseArgs } from 'node:util';
import { REPO, freePort, loadPlaywright, muted } from './lib/infra.mjs';

const { values: args } = parseArgs({ options: { browser: { type: 'string', default: 'chromium' }, headed: { type: 'boolean', default: false }, 'keep-shots': { type: 'string' } } });
if (!['chromium', 'chrome', 'firefox'].includes(args.browser)) { console.error('--browser is chromium, chrome or firefox'); process.exit(2); }
const shots = args['keep-shots'];
if (shots) mkdirSync(shots, { recursive: true });
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const results = [];
const pageErrors = [];
const check = (name, ok, detail = '') => { results.push([name, ok]); console.log(`${ok ? 'ok     ' : 'FAILED '} ${name}${ok ? '' : ': ' + detail}`); };

const work = mkdtempSync(join(os.tmpdir(), 'account-saves-'));
const [api, web] = [await freePort(), await freePort()];
const log = openSync(join(work, 'servers.log'), 'w');
const children = [
  spawn(process.execPath, [join(REPO, 'accounts/wotlane_accounts.mjs'), '--data', join(work, 'accounts'), '--port', String(api), '--dev-identity',
    '--origin', `http://127.0.0.1:${web}`], { stdio: ['ignore', log, log] }),
  spawn('python3', [join(REPO, 'tools/serve_web.py'), '--port', String(web), '--site', join(REPO, 'web'), '--data', work, '--api', `http://127.0.0.1:${api}`],
    { stdio: ['ignore', log, log] }),
];
const stop = () => children.forEach((c) => c.kill());
process.on('exit', stop);
const base = `http://127.0.0.1:${web}`;

// the page's own private file system, written and read from the page
const putSave = (page, tokens) => page.evaluate(async (tokens) => {
  const root = await navigator.storage.getDirectory();
  const write = async (dir, name, text) => { const w = await (await dir.getFileHandle(name, { create: true })).createWritable(); await w.write(text); await w.close(); };
  await write(root, 'save.json', JSON.stringify({ battleTokens: tokens, saves: [{ level: 'ufo', monster: 'congar', lives: 3, score: tokens }] }));
  await write(await (await root.getDirectoryHandle('mc0', { create: true })).getDirectoryHandle('BASCUS-97197', { create: true }), 'savegame.dat', `card ${tokens}`);
}, tokens);
const tokensOf = (page) => page.evaluate(async () => {
  try {
    const f = await (await (await navigator.storage.getDirectory()).getFileHandle('save.json')).getFile();
    return JSON.parse(await f.text()).battleTokens;
  } catch { return null; }
});

try {
  for (let i = 0; i < 50; i++) { try { if ((await fetch(`${base}/api/config`)).ok) break; } catch { /* not up yet */ } await sleep(200); }
  const pw = await loadPlaywright();
  const browser = args.browser === 'firefox'
    ? await pw.firefox.launch({ headless: !args.headed, firefoxUserPrefs: { 'media.volume_scale': '0.0' } })
    : await pw.chromium.launch(muted('chromium', { headless: !args.headed, ...(args.browser === 'chrome' ? { channel: 'chrome' } : {}) }));
  const open = async (name) => {
    const page = await (await browser.newContext({ viewport: { width: 520, height: 900 } })).newPage();
    page.on('pageerror', (e) => pageErrors.push(`${name}: ${e.message}`));
    await page.goto(base + '/');
    return page;
  };
  const text = (page, sel) => page.locator(sel).innerText();
  const shot = (page, name) => shots && page.screenshot({ path: join(shots, name + '.png'), fullPage: true });
  const openSaves = async (page) => {
    if (await page.locator('#settings').isHidden()) await page.click('#openSettings');
    await page.click('#tab-saves');
  };
  // the account section settles on its status line after its load-time sync
  const settled = async (page) => {
    await page.waitForFunction(() => !['', 'Syncing...'].includes(document.getElementById('accountMsg')?.textContent ?? '') ||
      !document.getElementById('accountConflict').hidden, null, { timeout: 15000 });
  };
  // the account's saves version, as the service has it
  const accountVersion = (page) => page.evaluate(async () => (await (await fetch('/api/me', { headers: { 'x-wotlane': '1' } })).json()).saves?.version ?? 0);
  const uploadedSince = async (page, version, ms = 15000) => {
    for (let i = 0; i < ms / 250; i++) {
      if ((await accountVersion(page)) > version) return true;
      await sleep(250);
    }
    return false;
  };
  // the page as the browser hides it (another tab, the app switcher) and shows it again
  const setHidden = (page, hidden) => page.evaluate((hidden) => {
    Object.defineProperty(document, 'hidden', { value: hidden, configurable: true });
    document.dispatchEvent(new Event('visibilitychange'));
    if (!hidden) delete document.hidden;
  }, hidden);
  const hideAndShow = async (page) => { await setHidden(page, true); await setHidden(page, false); };
  const until = async (fn, ms = 10000) => {
    for (let i = 0; i < ms / 250; i++) {
      if (await fn()) return true;
      await sleep(250);
    }
    return false;
  };
  const deleteAll = async (page) => {
    await page.click('#deleteSaves');
    await page.waitForFunction(() => /^Delete all/.test(document.getElementById('savesConfirmText').textContent), null, { timeout: 10000 });
  };
  const signIn = async (page, email) => {
    await openSaves(page);
    await page.locator('#account').waitFor({ state: 'visible', timeout: 10000 });
    await page.click('#signIn');
    await page.waitForURL(/\/api\/signin/);
    await page.fill('#devEmail', email);
    await page.click('#devForm button');
    await page.waitForURL(base + '/');
    await openSaves(page);
    await settled(page);
  };
  const reload = async (page) => { await page.reload(); await openSaves(page); await settled(page); };

  const laptop = await open('laptop');
  const phone = await open('phone');

  await openSaves(laptop);
  check('the account section shows when the site has /api', await laptop.locator('#account').isVisible());
  check('signed out, it offers sign-in', /Sign in to keep your saves/.test(await text(laptop, '#accountText')));
  await putSave(laptop, 120);
  await signIn(laptop, 'ana@example.com');
  check('signing in sends this browser\'s saves up', (await accountVersion(laptop)) === 1, String(await accountVersion(laptop)));
  check('the status line says they synced', /^Saves synced just now\.$/.test(await text(laptop, '#accountMsg')), await text(laptop, '#accountMsg'));
  check('the section names the account', /Signed in as ana@example\.com/.test(await text(laptop, '#accountText')), await text(laptop, '#accountText'));
  check('and says progress goes up when you quit a game', /quit .*to the menu/.test(await text(laptop, '#accountText')), await text(laptop, '#accountText'));
  check('there is no Sync now button', (await laptop.locator('#syncNow').count()) === 0);
  await shot(laptop, 'laptop-signed-in');
  // `sel` at phone and desktop width, kept as <name>-phone.png and <name>-desktop.png
  const widths = async (page, sel, name) => {
    if (!shots) return;
    for (const [suffix, width] of [['phone', 390], ['desktop', 1280]]) {
      await page.setViewportSize({ width, height: 900 });
      await page.locator(sel).screenshot({ path: join(shots, `${name}-${suffix}.png`) });
    }
    await page.setViewportSize({ width: 520, height: 900 });
  };
  await widths(laptop, '#account', 'account');

  await signIn(phone, 'ana@example.com');
  check('a fresh browser brings the account\'s saves in', (await tokensOf(phone)) === 120, String(await tokensOf(phone)));
  check('and the Saves tab shows them', /120 battle tokens/.test(await text(phone, '#savesSummary')), await text(phone, '#savesSummary'));

  await putSave(phone, 300);
  let version = await accountVersion(phone);
  await hideAndShow(phone);
  check('progress on the phone goes up when its page is hidden', await uploadedSince(phone, version));
  await reload(laptop);
  check('and reaches the laptop on its next load', (await tokensOf(laptop)) === 300, String(await tokensOf(laptop)));

  await putSave(laptop, 320);
  version = await accountVersion(laptop);
  await laptop.evaluate(() => window.dispatchEvent(new Event('pagehide')));
  check('progress goes up when the page is closed', await uploadedSince(laptop, version));
  await setHidden(phone, true);
  await sleep(3000);
  check('a hidden page brings nothing down', (await tokensOf(phone)) === 300, String(await tokensOf(phone)));
  await setHidden(phone, false);
  check('and brings it once the page shows again', await until(async () => (await tokensOf(phone)) === 320), String(await tokensOf(phone)));

  // a restore on the Saves tab: a backup zip made from other saves
  const zip = await laptop.evaluate(async () => {
    const { backupZip } = await import('/saves.js');
    const enc = (s) => new TextEncoder().encode(s);
    const json = JSON.stringify({ battleTokens: 350, saves: [{ level: 'ufo', monster: 'congar', lives: 3, score: 350 }] });
    return [...await backupZip([{ name: 'save.json', data: enc(json) }, { name: 'mc0/BASCUS-97197/savegame.dat', data: enc('card 350') }])];
  });
  version = await accountVersion(laptop);
  await laptop.setInputFiles('#restoreFile', { name: 'restore.zip', mimeType: 'application/zip', buffer: Buffer.from(zip) });
  await laptop.click('#savesConfirmOk');
  check('a restore on the Saves tab goes up by itself', await uploadedSince(laptop, version));
  await reload(phone);
  check('and reaches the phone on its next load', (await tokensOf(phone)) === 350, String(await tokensOf(phone)));

  // the account service out of reach for a moment: the section stays signed in and the sync tries again after its wait
  await putSave(laptop, 360);
  version = await accountVersion(laptop);
  await laptop.route('**/api/me', (route) => route.abort());
  await hideAndShow(laptop);
  await laptop.waitForFunction(() => /^Could not sync/.test(document.getElementById('accountMsg').textContent), null, { timeout: 10000 });
  check('an unreachable service leaves the section signed in', /Signed in as/.test(await text(laptop, '#accountText')), await text(laptop, '#accountText'));
  await laptop.unroute('**/api/me');
  check('and the sync tries again by itself', await uploadedSince(laptop, version, 45000));
  await reload(phone);
  check('and the phone catches up on its next load', (await tokensOf(phone)) === 360, String(await tokensOf(phone)));

  // the account service out of reach at page load: neither signed in nor out until it answers
  await phone.route('**/api/me', (route) => route.abort());
  await phone.reload();
  await openSaves(phone);
  await phone.waitForFunction(() => /Checking your account/.test(document.getElementById('accountText').textContent), null, { timeout: 10000 });
  check('an unreachable service at load shows neither Sign in nor the account', (await phone.locator('#signIn').isHidden()) &&
    (await phone.locator('#signOut').isHidden()));
  await deleteAll(phone);
  check('and Delete all says the account could not be checked', /could not be checked/.test(await text(phone, '#savesConfirmText')),
    await text(phone, '#savesConfirmText'));
  await phone.click('#savesConfirmCancel');
  await phone.unroute('**/api/me');
  check('once it answers, the section is signed in', await until(async () => /Signed in as/.test(await text(phone, '#accountText')), 45000),
    await text(phone, '#accountText'));

  await putSave(laptop, 400);
  await putSave(phone, 500);
  await reload(phone);
  await reload(laptop);
  check('progress on both sides asks which to keep', await laptop.locator('#accountConflict').isVisible());
  check('the front panel says so too', !(await laptop.locator('#cloudNote').evaluate((n) => n.hidden)));
  check('nothing changes before the choice', (await tokensOf(laptop)) === 400);
  await shot(laptop, 'laptop-conflict');
  await laptop.click('#keepServer');
  await laptop.locator('#accountConflict').waitFor({ state: 'hidden', timeout: 15000 });
  check("keeping the account's brings its saves in", (await tokensOf(laptop)) === 500, String(await tokensOf(laptop)));
  check('the choice goes away', await laptop.locator('#accountConflict').isHidden());
  await putSave(laptop, 600);
  version = await accountVersion(laptop);
  await hideAndShow(laptop);
  check('after the choice, saves sync by themselves again', await uploadedSince(laptop, version));

  await phone.click('#signOutEverywhere');
  await phone.waitForFunction(() => /every device/.test(document.getElementById('accountMsg').textContent), null, { timeout: 10000 });
  check('sign out everywhere signs this browser out', /Sign in to keep your saves/.test(await text(phone, '#accountText')));
  check('and forgets the account here', (await phone.evaluate(() => localStorage.getItem('wotlane.cloudSaves'))) === null);
  await reload(laptop).catch(() => {});
  check('and the other browser too', /Sign in to keep your saves/.test(await text(laptop, '#accountText')), await text(laptop, '#accountText'));
  await signIn(laptop, 'ana@example.com');
  await signIn(phone, 'ana@example.com');

  await laptop.click('#deleteAccount');
  await laptop.click('#savesConfirmOk');
  await laptop.waitForFunction(() => /deleted/.test(document.getElementById('accountMsg').textContent), null, { timeout: 10000 });
  check('delete my account signs out', /Sign in to keep your saves/.test(await text(laptop, '#accountText')));
  check("and leaves this browser's saves", (await tokensOf(laptop)) === 600, String(await tokensOf(laptop)));
  check('and forgets the account here', (await laptop.evaluate(() => localStorage.getItem('wotlane.cloudSaves'))) === null);
  await reload(phone).catch(() => {});
  check('the other browser is signed out too', /Sign in to keep your saves/.test(await text(phone, '#accountText')), await text(phone, '#accountText'));

  // Delete all while signed in: start fresh here, or delete here and in the account
  await deleteAll(laptop);
  check('signed out, Delete all starts fresh with no choice', /The game starts fresh/.test(await text(laptop, '#savesConfirmText')) &&
    (await laptop.locator('#savesConfirmAlt').isHidden()), await text(laptop, '#savesConfirmText'));
  await laptop.click('#savesConfirmCancel');
  await signIn(laptop, 'ana@example.com');
  check('a new account takes this browser\'s saves', (await accountVersion(laptop)) === 1);
  check('Restore from account shows when the account has saves', await laptop.locator('#restoreFromAccount').isVisible());
  await deleteAll(laptop);
  check('signed in, Delete all offers to start fresh here', /Start fresh on this device/.test(await text(laptop, '#savesConfirmOk')),
    await text(laptop, '#savesConfirmOk'));
  check('or to delete everywhere', /Delete everywhere/.test(await text(laptop, '#savesConfirmAlt')), await text(laptop, '#savesConfirmAlt'));
  await widths(laptop, '#savesConfirm', 'delete-all-signed-in');
  // with no connection: starting fresh needs none, deleting everywhere says it needs one
  await laptop.context().setOffline(true);
  await laptop.click('#savesConfirmCancel');
  await deleteAll(laptop);
  check('offline, Delete all says Delete everywhere needs a connection', await until(async () =>
    /You are offline: Delete everywhere needs a connection/.test(await text(laptop, '#savesConfirmText'))), await text(laptop, '#savesConfirmText'));
  await laptop.click('#savesConfirmAlt');
  check('offline, Delete everywhere says it needs a connection',
    await until(async () => /needs a connection.*Nothing was deleted/.test(await text(laptop, '#savesMsg'))), await text(laptop, '#savesMsg'));
  check('and deletes nothing here', (await tokensOf(laptop)) === 600, String(await tokensOf(laptop)));
  await deleteAll(laptop);
  await laptop.click('#savesConfirmOk');
  check('offline, starting fresh deletes the saves here', await until(async () => (await tokensOf(laptop)) === null), String(await tokensOf(laptop)));
  check('and says so', /^Deleted\./.test(await text(laptop, '#savesMsg')), await text(laptop, '#savesMsg'));
  await laptop.context().setOffline(false);
  await reload(laptop);
  check('back online it brings nothing down', (await tokensOf(laptop)) === null, String(await tokensOf(laptop)));
  check('the account keeps its saves', (await accountVersion(laptop)) === 1);
  check('the status line says so', /started fresh/.test(await text(laptop, '#accountMsg')), await text(laptop, '#accountMsg'));
  check('started fresh, it offers this device\'s saves for the account', await laptop.locator('#useForAccount').isVisible());
  await laptop.click('#restoreFromAccount');
  await laptop.click('#savesConfirmOk');
  check('Restore from account brings the account\'s saves back', await until(async () => (await tokensOf(laptop)) === 600), String(await tokensOf(laptop)));
  check('the offer to use this device\'s saves hides once it syncs again', await until(() => laptop.locator('#useForAccount').isHidden()));
  // start fresh again, play on, and make this device's saves the account's
  await deleteAll(laptop);
  await laptop.click('#savesConfirmOk');
  check('starting fresh online deletes the saves here', await until(async () => (await tokensOf(laptop)) === null), String(await tokensOf(laptop)));
  check('and offers this device\'s saves for the account', await until(() => laptop.locator('#useForAccount').isVisible()));
  await putSave(laptop, 650);
  await laptop.click('#useForAccount');
  check('it asks first', await until(async () => /Send this browser's saves .*650 battle tokens/.test(await text(laptop, '#savesConfirmText'))),
    await text(laptop, '#savesConfirmText'));
  await widths(laptop, '#account', 'use-for-account');
  await laptop.click('#savesConfirmOk');
  check('this device\'s saves become the account\'s', await uploadedSince(laptop, 1));
  check('and sync carries on', await until(() => laptop.locator('#useForAccount').isHidden()) &&
    /^Saves synced/.test(await text(laptop, '#accountMsg')), await text(laptop, '#accountMsg'));
  // a third browser signed in to the account, synced before the deletion
  const tablet = await open('tablet');
  await signIn(tablet, 'ana@example.com');
  check('another browser brings the account\'s saves in', (await tokensOf(tablet)) === 650, String(await tokensOf(tablet)));
  await deleteAll(laptop);
  await laptop.click('#savesConfirmAlt');
  check('delete everywhere deletes the account\'s saves', await until(async () => (await accountVersion(laptop)) === 0));
  check('and this browser\'s', await until(async () => (await tokensOf(laptop)) === null), String(await tokensOf(laptop)));
  await sleep(3000);
  check('and nothing comes back', (await tokensOf(laptop)) === null && (await accountVersion(laptop)) === 0);
  check('Restore from account hides with no saves in the account', await laptop.locator('#restoreFromAccount').isHidden());

  await hideAndShow(tablet);
  check('the other browser asks instead of sending its saves back up', await until(() => tablet.locator('#accountDeleted').isVisible()));
  check('it says the saves were deleted on another device', /deleted on another device/.test(await text(tablet, '#accountDeletedText')),
    await text(tablet, '#accountDeletedText'));
  check('and nothing went up meanwhile', (await accountVersion(tablet)) === 0);
  check('Clear this device has the focus', (await tablet.evaluate(() => document.activeElement?.id)) === 'clearHere');
  await widths(tablet, '#accountDeleted', 'deleted-elsewhere');
  await tablet.click('#clearHere');
  check('clearing deletes this browser\'s saves too', await until(async () => (await tokensOf(tablet)) === null), String(await tokensOf(tablet)));
  await reload(tablet);
  check('and it does not ask again', (await tablet.locator('#accountDeleted').isHidden()) && (await accountVersion(tablet)) === 0);
  await browser.close();
} catch (e) {
  check('run', false, e.stack);
}
const unexpected = pageErrors.filter(Boolean);
check('no page errors', !unexpected.length, unexpected.join(' | '));
const failed = results.filter(([, ok]) => !ok).length;
if (failed) console.log(`servers' log: ${join(work, 'servers.log')}\n${readFileSync(join(work, 'servers.log'), 'utf8').split('\n').slice(-15).join('\n')}`);
console.log(failed ? `${failed} check(s) failed` : 'all checks passed');
process.exit(failed ? 1 : 0);

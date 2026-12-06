// ABOUTME: Real world rotation check: a local wotm_server --world that rotates (cities 9, 4, 1) and a built site, two headless muted pages in the
// ABOUTME: world vote for a city by its key, both are moved there and rejoin by themselves, and a fight with no votes goes by the list's order.
// Usage: node tools/browser_mp_test/world_rotation.mjs --site <built web_dist> --data <folder with game.iso and SCUS_971.97> [--keep-shots <dir>]
import { spawn } from 'node:child_process';
import { mkdirSync, mkdtempSync, openSync, readFileSync } from 'node:fs';
import { join } from 'node:path';
import os from 'node:os';
import { REPO, freePort, launchBrowsers, loadPlaywright } from './lib/infra.mjs';

const arg = (name) => (process.argv.includes(name) ? process.argv[process.argv.indexOf(name) + 1] : null);
const site = arg('--site'), data = arg('--data'), shots = arg('--keep-shots');
if (!site || !data) {
  console.log('usage: node tools/browser_mp_test/world_rotation.mjs --site <built web_dist> --data <folder with game.iso and SCUS_971.97> [--keep-shots <dir>]');
  process.exit(2);
}
if (shots) mkdirSync(shots, { recursive: true });
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const results = [];
const check = (name, ok, detail = '') => { results.push([name, ok]); console.log(`${ok ? 'ok     ' : 'FAILED '} ${name}${ok ? '' : ': ' + detail}`); };

// a fight lasts ROTATE_S seconds from its match being made; the game takes a while to load in software GL, so the vote is open for most of it
const ROTATE_S = 150, VOTE_S = 110;
const work = mkdtempSync(join(os.tmpdir(), 'world-rotation-'));
const [tcp, ws, web] = [await freePort(), await freePort(), await freePort()];
const log = openSync(join(work, 'servers.log'), 'w');
const children = [
  spawn(join(REPO, 'native/net/build/wotm_server'), ['--port', String(tcp), '--ws-port', String(ws), '--world', '--world-wait', '5', '--world-stages', '9,4,1',
    '--world-rotate', String(ROTATE_S), '--world-vote', String(VOTE_S)], { stdio: ['ignore', log, log] }),
  spawn('python3', [join(REPO, 'tools/serve_web.py'), '--port', String(web), '--site', site, '--data', data], { stdio: ['ignore', log, log] }),
];
const stop = () => children.forEach((c) => c.kill());
process.on('exit', stop);
const readServerLog = () => readFileSync(join(work, 'servers.log'), 'utf8');
// the stages of the matches the server made, in order
const matchStages = () => [...readServerLog().matchAll(/lobby WRLD: match with \d+ player\(s\) \((?:Ana,Bia|Bia,Ana)(?:,CPU\d+)*\), stage (\d+),/g)].map((m) => m[1]);
const waitFor = async (what, fn, ms) => {
  const until = Date.now() + ms;
  while (Date.now() < until) { if (await fn()) return true; await sleep(1000); }
  return false;
};

try {
  for (let i = 0; i < 50; i++) { try { if ((await fetch(`http://127.0.0.1:${web}/`)).ok) break; } catch { /* not up yet */ } await sleep(200); }
  const pw = await loadPlaywright();
  const [browser] = await launchBrowsers(pw, { n: 2, unlockFrames: true });
  const players = [];
  for (const [name, monster] of [['Ana', '3'], ['Bia', '5']]) {
    const page = await (await browser.newContext({ viewport: { width: 640, height: 400 } })).newPage();
    const errors = [];
    page.on('pageerror', (e) => errors.push(e.message));
    await page.goto(`http://127.0.0.1:${web}/?world=1&server=ws://127.0.0.1:${ws}`);
    await page.fill('#name', name);
    await page.locator('#joinWorld:not([hidden])').waitFor({ timeout: 20000 });
    await page.selectOption('#monster', monster);
    await page.click('#joinWorld');
    await page.locator('#inLobby:not([hidden])').waitFor({ timeout: 10000 });
    players.push({ name, page, errors });
  }
  check('both players sit in the world card', true);
  check('the first fight is on Tsunopolis (9)', await waitFor('first match', () => matchStages().length >= 1, 60000) && matchStages()[0] === '9', matchStages().join(','));

  // the vote opens late in the fight: the panel shows over the game and a press on a city moves the vote for both pages
  const voteOpen = await waitFor('vote panel', async () => (await Promise.all(players.map((p) => p.page.locator('#vote:not([hidden])').count()))).every((n) => n === 1), 240000);
  check('the vote panel shows on both pages', voteOpen);
  if (voteOpen) {
    const choices = await players[0].page.locator('#voteChoices button').allTextContents();
    check('the choices are the other two cities, not the one being fought in', choices.length === 2 && choices.some((c) => c.startsWith('Midtown Park')) && choices.some((c) => c.startsWith('Metro City')), JSON.stringify(choices));
    // the vote goes by the key the button shows (the game holds the mouse in a fight; web/front.js installVoteKeys); the rotation's next
    // city would be Metro City (4)
    const midtown = players[0].page.locator('#voteChoices button', { hasText: 'Midtown Park' });
    const key = await midtown.getAttribute('data-key');
    // the choices come in the world's list order (4, then 1), so Metro City takes the first key and Midtown Park the second
    const keys = await players[0].page.locator('#voteChoices button').evaluateAll((bs) => bs.map((b) => b.dataset.key ?? null));
    check('each city button shows the key that votes for it (V is voice chat\'s talk key)', JSON.stringify(keys) === '["X","B"]' && key === 'B', JSON.stringify(keys));
    await players[0].page.keyboard.press(key ? 'Key' + key : 'KeyX');
    const line = await players[0].page.locator('#voteLine').textContent();
    check('the line says the keys vote and Esc frees the mouse', /Press a city's key to vote \(Esc frees the mouse\)/.test(line), line);
    const seen = await waitFor('tally', async () => (await players[1].page.locator('#voteChoices button', { hasText: 'Midtown Park' }).textContent()).trim() === 'Midtown Park 1', 15000);
    check('the other page sees the vote in the tally', seen);
    if (shots) await players[1].page.screenshot({ path: join(shots, 'vote.png') });
  }

  // the fight ends: both pages are moved and rejoin by themselves, and the next fight is on the voted city
  check('the next fight is on the voted city (Midtown Park, 1), not the rotation\'s next (4)', await waitFor('second match', () => matchStages().length >= 2, (ROTATE_S + 60) * 1000) && matchStages()[1] === '1', matchStages().join(','));
  check('both pages rejoined with no one touching them', /lobby WRLD: match with \d+ player\(s\) \((?:Ana,Bia|Bia,Ana)(?:,CPU\d+)*\), stage 1,/.test(readServerLog()));
  // and with no vote the list's order goes on: after 1 it wraps to 9
  check('with no vote the next fight is the rotation\'s next (9)', await waitFor('third match', () => matchStages().length >= 3, (ROTATE_S + 90) * 1000) && matchStages()[2] === '9', matchStages().join(','));
  const serverLog = readServerLog();
  check('the server saw no desync', !/DESYNC/i.test(serverLog), serverLog.split('\n').filter((l) => /DESYNC/i.test(l)).slice(0, 2).join(' | '));
  check('no page threw', players.every((p) => p.errors.length === 0), players.flatMap((p) => p.errors).join('; '));
  await browser.close();
} catch (e) {
  check('the run', false, e.message);
} finally {
  stop();
}
const failed = results.filter(([, ok]) => !ok).length;
console.log(`${results.length - failed} of ${results.length} checks passed (logs: ${work})`);
process.exit(failed ? 1 : 0);

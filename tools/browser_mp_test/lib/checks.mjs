// ABOUTME: The checks, grouped in sessions that each form a lobby of N browser players: match (lobby, picks, start, inputs, sync, frame
// ABOUTME: rate, late join, leaving), round (round end, win screen, rematch, quit, quick rematch), stall (frozen player, Away note), creations, single, saves, movies.
import { Player, sleep } from './player.mjs';
import { Run, formLobby, startMatch, waitAll, hasStart, stopped, backInLobbyScript, MONSTER_IDS } from './session.mjs';
import { CpuMeter } from './infra.mjs';
import { hashes, compareHashes, gameFps, lastWaits, desyncs, padButtons, hasLine, roundsEnded, netStart, sinceReload } from './logs.mjs';
import { makeCreations } from './creations.mjs';
import { audioProbe, listen } from './audio.mjs';
import { readFileSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { zip, unzip } from '../../../web/zip.js';

// Per player, a key held for the input check and the pad buttons it must show (default keyboard layout, native/wotm_settings.hpp: Space is
// X, E circle, 1 triangle+circle, 2 X+square, G select, the arrows the d-pad)
const INPUT_KEYS = [['Space', 0x4000], ['e', 0x2000], ['1', 0x3000], ['2', 0xc000], ['g', 0x0001], ['ArrowUp', 0x0010], ['ArrowLeft', 0x0080],
  ['ArrowRight', 0x0020]];
const CRASH = /\[CRASH\]|\[watchdog\] FROZE/;
const POINTER_LOCK = /pointer lock/;   // headless browsers refuse the game's pointer lock request: not a game problem

const count = (text, re) => [...text.matchAll(re)].length;

// every tab: no crash lines, no unexpected stop, no page errors; returns the problems
function health(players, { allowStop = false } = {}) {
  const problems = [];
  for (const p of players) {
    if (CRASH.test(p.logText)) problems.push(`${p.name}: ${CRASH.exec(p.logText)[0]}`);
    const why = stopped(p);
    if (why && !allowStop) problems.push(`${p.name}: match stopped: ${why}`);
    const errors = p.errors.filter((e) => !POINTER_LOCK.test(e));
    if (errors.length) problems.push(`${p.name}: page error: ${errors[0]}`);
  }
  return problems;
}

// state hashes equal on every frame the tabs share (and the server saw no DESYNC)
function syncVerdict(run, players, code, { minCommon = 2 } = {}) {
  const maps = players.map((p) => hashes(p.logText));
  const r = compareHashes(maps);
  const serverDesync = run.target.kind === 'local' ? desyncs(run.target.serverLog()).filter((l) => l.includes(`lobby ${code}:`)) : [];
  const fails = [];
  if (r.mismatches.length) fails.push(`hashes differ on frame ${r.mismatches[0].frame}`);
  if (serverDesync.length) fails.push(serverDesync[0]);
  if (r.common < minCommon) fails.push(`only ${r.common} frames compared (the match ran too short or too slowly)`);
  return { ok: !fails.length, detail: fails.length ? fails.join('; ') : `${r.common} frames compared, all equal on ${players.length} tabs` };
}

// A refused join: the server's reason reaches the page (`first`), and it is still what the player reads a moment later (`msg`)
function noteRefusal(run, what, r) {
  run.refusals.push({ what, first: r.first, final: r.msg });
}

function flushRefusals(run, n) {
  const all = run.refusals.splice(0);
  if (!all.length) return;
  const gone = all.filter((r) => r.first && r.first !== r.final);
  run.report.add(n, 'refusal_message_stays', gone.length ? 'fail' : 'pass',
    gone.length ? gone.map((r) => `${r.what}: the server said ${JSON.stringify(r.first)}, the panel then showed ${JSON.stringify(r.final)}`).join('; ')
      : 'every refusal stayed on screen');
}

async function lobbyErrors(run, n, spare, code) {
  const R = run.report;
  const dup = await spare.join(code);   // the spare types the host's name
  // a full lobby (N=8) refuses for being full before it looks at the name
  const dupOk = !dup.joined && (n === run.opts.maxPlayers ? /full/ : /already has that name/).test(dup.first);
  const wrong = await spare.join(code === 'ZZZZ' ? 'YYYY' : 'ZZZZ');
  const wrongOk = !wrong.joined && /No lobby has that code/.test(wrong.first);
  noteRefusal(run, 'duplicate name', dup);
  noteRefusal(run, 'wrong code', wrong);
  await spare.page.fill('#joinCode', 'AB');
  await spare.page.click('#join');
  const short = await spare.frontMsg();
  const shortOk = /4 characters/.test(short);
  R.add(n, 'lobby_errors', dupOk && wrongOk && shortOk ? 'pass' : 'fail',
    `duplicate name: ${JSON.stringify(dup.msg)}; wrong code: ${JSON.stringify(wrong.msg)}; short code: ${JSON.stringify(short)}`);
}

// Leave takes a guest out of the lobby without a reload: the Host/Join choice is back, the others see the member go
async function lobbyLeave(run, n, spare, players, code) {
  const count = (k) => players[0].page.waitForFunction((want) => document.querySelectorAll('#members li').length === want, k, { timeout: 10000 }).then(() => true, () => false);
  await spare.page.fill('#name', 'Spare');
  const joined = await spare.join(code);
  const inOk = joined.joined && await count(n + 1);
  await spare.page.evaluate(() => { window.__sameDocument = true; });
  await spare.page.click('#leave');
  const back = await spare.page.waitForSelector('#choose', { state: 'visible', timeout: 10000 }).then(() => true, () => false);
  const sameDocument = await spare.page.evaluate(() => window.__sameDocument === true);
  const outOk = await count(n);
  const reset = await spare.page.evaluate(() => document.getElementById('inLobby').hidden && ['single', 'host', 'join'].every((id) => !document.getElementById(id).disabled));
  run.report.add(n, 'lobby_leave', inOk && back && sameDocument && outOk && reset ? 'pass' : 'fail',
    `joined: ${inOk}; the choice is back: ${back}; no reload: ${sameDocument}; the others saw it go: ${outOk}; buttons usable again: ${reset}`);
}

// a line typed in one tab appears in every tab's chat log with its sender's name (markup stays text); six more in a burst are
// refused with a plain message
async function lobbyChat(run, n, players) {
  const sender = players[n > 1 ? 1 : 0];
  const text = 'hello <b>all</b> from ' + sender.name;
  await sender.page.fill('#chatText', text);
  await sender.page.click('#chatSend');
  const shown = (p) => p.page.waitForFunction((want) => [...document.querySelectorAll('#chatLog li')].some((li) => li.textContent === want), `${sender.name}: ${text}`, { timeout: 10000 }).then(() => true, () => false);
  const seen = await Promise.all(players.map(shown));
  const plain = await sender.page.evaluate(() => document.querySelector('#chatLog li b') === null);
  for (let i = 0; i < 6; i++) {
    await sender.page.fill('#chatText', 'burst ' + i);
    await sender.page.press('#chatText', 'Enter');
  }
  const refused = await sender.page.waitForFunction(() => /chatting too fast/.test(document.getElementById('frontMsg').textContent), null, { timeout: 5000 }).then(() => true, () => false);
  run.report.add(n, 'lobby_chat', seen.every(Boolean) && plain && refused ? 'pass' : 'fail',
    `every tab shows the line: ${seen.join(',')}; markup stayed text: ${plain}; a burst is refused with a message: ${refused}`);
}

// every tab shows a round trip in ms next to every member while the lobby waits (the server measures each browser with WebSocket pings)
async function lobbyPing(run, n, players) {
  const shows = (p) => p.page.waitForFunction((k) => [...document.querySelectorAll('#members .ping')].filter((c) => /^\d+ ms$/.test(c.textContent)).length === k, n, { timeout: 15000 }).then(() => true, () => false);
  const seen = await Promise.all(players.map(shows));
  const lines = await players[0].members();
  run.report.add(n, 'lobby_ping', seen.every(Boolean) ? 'pass' : 'fail', `every tab shows a ping for all ${n} members: ${seen.join(',')}; ${JSON.stringify(lines)}`);
}

// a player on the Host/Join choice sees the lobby in the open-lobby list (host, n/8, waiting) and Join on its row works, unless it is full
async function lobbyList(run, n, spare, players, code) {
  const full = n === run.opts.maxPlayers;
  const row = () => spare.page.evaluate(() => [...document.querySelectorAll('#lobbies li')].map((li) => ({ text: li.querySelector('span')?.textContent ?? li.textContent, join: li.querySelector('button')?.disabled === false })));
  let rows = [];
  const deadline = Date.now() + 15000;
  while (Date.now() < deadline) {
    rows = await row();
    if (rows.some((r) => r.text.startsWith(`${players[0].name}: ${n}/`))) break;
    await sleep(500);
  }
  const mine = rows.find((r) => r.text.startsWith(`${players[0].name}: ${n}/`));
  const listed = Boolean(mine) && mine.join === !full;
  let joinedFromList = true;
  if (!full && mine) {
    await spare.page.fill('#name', 'Lister');
    await spare.page.evaluate(() => { window.__frontMsgs = []; });
    await spare.page.click('#lobbies li button:not([disabled])');
    joinedFromList = (await spare.settle()).joined && await players[0].page.waitForFunction((k) => document.querySelectorAll('#members li').length === k, n + 1, { timeout: 10000 }).then(() => true, () => false);
    await spare.page.click('#leave').catch(() => {});
    await spare.page.waitForSelector('#choose', { state: 'visible', timeout: 10000 }).catch(() => {});
  }
  await spare.page.fill('#name', players[0].name);
  run.report.add(n, 'lobby_list', listed && joinedFromList ? 'pass' : 'fail',
    `rows: ${JSON.stringify(rows)}; listed with the right Join state: ${listed}; Join from the list worked: ${joinedFromList}`);
}

// "Copy invite link" gives this page's address with the lobby's code; a friend who opens it finds the code filled in and joins (a new
// browser profile types a name first, one that remembers a name joins by itself), and the address no longer carries the code
async function inviteLink(run, n, players, code) {
  const host = players[0];
  const count = (k) => host.page.waitForFunction((want) => document.querySelectorAll('#members li').length === want, k, { timeout: 15000 }).then(() => true, () => false);
  const guests = [];
  try {
    await host.context.grantPermissions(['clipboard-read', 'clipboard-write']).catch(() => {});
    await host.page.click('#copyInvite');
    const link = await host.page.evaluate(async () => {
      const box = document.getElementById('inviteLink');
      return box.hidden ? navigator.clipboard.readText() : box.value;
    }).catch(() => '');
    const base = new URL(run.target.pageUrl);
    const linkOk = link === `${base.origin}/?join=${code}`;

    const fresh = await run.openPlayer(n, n + 1, { name: 'Invitee', monster: 5, check: 'match', invite: code });
    guests.push(fresh);
    const prefilled = (await fresh.page.inputValue('#joinCode')) === code && /invited/.test(await fresh.frontMsg());
    const urlClean = await fresh.page.evaluate(() => !location.search.includes('join='));
    await fresh.page.fill('#name', 'Invitee');
    await fresh.page.click('#join');
    const freshJoin = await fresh.settle();
    const freshIn = freshJoin.joined && await count(n + 1);

    const known = await run.openPlayer(n, n + 2, { name: 'Remember', monster: 5, check: 'match', invite: code, remembered: true });
    guests.push(known);
    const knownIn = await known.page.waitForFunction(() => !document.getElementById('inLobby').hidden, null, { timeout: 15000 }).then(() => true, () => false) && await count(n + 2);

    run.report.add(n, 'invite_link', linkOk && prefilled && urlClean && freshIn && knownIn ? 'pass' : 'fail',
      `link ${JSON.stringify(link)} right: ${linkOk}; code filled in with a message: ${prefilled}; address cleaned: ${urlClean}; new profile joined after typing a name: ${freshIn} (${JSON.stringify(freshJoin.msg)}); profile with a name joined by itself: ${knownIn}`);
  } finally {
    for (const g of guests) await g.page.click('#leave').catch(() => {});
    await run.closeAll(guests);
    await count(n);
  }
}

// a ninth player at a full lobby: the front panel says so and the others are untouched
async function capCheck(run, n, spare, code, players) {
  await spare.page.fill('#name', 'P9');
  const r = await spare.join(code);
  const ok = !r.joined && /full/.test(r.first);
  noteRefusal(run, 'ninth player', r);
  const intact = (await Promise.all(players.map((p) => p.members()))).every((m) => m.length === n);
  run.report.add(n, 'cap_refused', ok && intact ? 'pass' : 'fail',
    `9th join: ${JSON.stringify(r.msg)}; other tabs still list ${n} members: ${intact}`);
  await spare.page.fill('#name', players[0].name);
}

async function picks(run, n, players) {
  const R = run.report;
  if (n < 2) return R.add(n, 'picks', 'skip', 'needs a guest');
  const [host, guest] = players;
  await guest.pickMonster(10);   // Agamo: not one of the default picks
  await host.setSettings({ stage: 2, wins: 3 });
  await sleep(1200);
  const lists = await Promise.all(players.map((p) => p.members()));
  const monsterSeen = lists.every((l) => l.some((m) => m.startsWith(`${guest.name} (Agamo`)));
  const settings = await Promise.all(players.slice(1).map((p) => p.guestSettings()));
  const settingsSeen = settings.every((s) => /Gamblers Gulch/.test(s) && /wins: 3/.test(s));
  await host.setSettings({ stage: 1, wins: 2 });
  await sleep(500);
  R.add(n, 'picks', monsterSeen && settingsSeen ? 'pass' : 'fail',
    `monster change on all tabs: ${monsterSeen}; guests see stage and wins: ${settingsSeen} (${settings[0] ?? ''})`);
}

// every tab shows the player's pad read with a button held: input from each player reaches every tab
async function inputsCheck(run, n, players, evidence) {
  const plan = players.map((p, i) => INPUT_KEYS[i % INPUT_KEYS.length]);
  await Promise.all(players.map((p, i) => p.hold(plan[i][0], 10000)));
  await sleep(3000);
  await Promise.all(players.map((p) => p.pollLog()));
  const missing = [];
  for (const p of players) {
    const seen = padButtons(p.logText);
    const lack = plan.flatMap(([, mask], i) => (((seen.get(i) ?? 0) & mask) === mask ? [] : [i + 1]));
    if (lack.length) missing.push(`${p.name} lacks the held button of players ${lack.join(',')}`);
  }
  const applied = players.filter((p) => hasLine(p.logText, /\[sync\] first non-neutral input applied/)).length;
  run.report.add(n, 'inputs', !missing.length && applied === n ? 'pass' : 'fail',
    missing.length ? missing.join('; ') : `every tab saw each of the ${n} players' own held button (first input applied on ${applied}/${n} tabs)`, evidence);
}

function perfRow(run, n, players, cpu, evidence) {
  const fps = players.map((p) => gameFps(p.logText)).filter((f) => f !== null);
  const waits = players.map((p) => lastWaits(p.logText)?.ms ?? 0);
  const min = Math.min(...fps), avg = fps.reduce((a, b) => a + b, 0) / (fps.length || 1);
  const cores = cpu.hostCores;
  const busy = cpu.totalCores / cores;
  const expected = n >= 3 ? 30 : 60;   // 3 or more players: the game's own 30 Hz mode (the server's step 2)
  const bound = fps.length && min < expected * 0.85 && busy > 0.75;
  const per = cpu.perRenderer.map((c) => c.toFixed(2)).join(',');
  const others = Object.entries(cpu.byType).filter(([t]) => t !== 'renderer').map(([t, c]) => `${t} ${c.toFixed(2)}`).join(', ');
  run.report.add(n, 'perf', 'info',
    `game fps (full speed ${expected}) min ${fps.length ? min.toFixed(1) : '?'} avg ${fps.length ? avg.toFixed(1) : '?'} (lockstep: all tabs run at the slowest pace); ` +
    `browser CPU ${cpu.totalCores.toFixed(2)} of ${cores} cores (renderers ${per}; other processes ${others}); host load ${cpu.loadAvg[0].toFixed(1)}; ` +
    `network waits ${Math.max(...waits)} ms max per tab${bound ? '; LIKELY CPU-BOUND on this machine, not a game bug' : ''}`, evidence);
}

// ---------------------------------------------------------------------------------------------------------------------------------

// Lobby, picks, start, inputs, sync, frame rate, late join, a player leaving and another refreshing
export async function matchSession(run, n) {
  const R = run.report;
  const check = 'match';
  const players = [];
  let spare = null, code = '', evidence = [];
  try {
    players.push(...await run.openPlayers(n, check, { env: { WOTM_PADLOG: String(run.opts.padlogFrames) } }));
    const lobby = await formLobby(players);
    code = lobby.code;
    R.add(n, 'lobby', lobby.ok ? 'pass' : 'fail', lobby.detail);
    if (!lobby.ok) return;
    spare = await run.openPlayer(n, n, { name: players[0].name, monster: 5, check });
    spare.name = 'Spare';   // it types the host's name (a duplicate) but its logs and screenshots must not overwrite the host's
    await lobbyErrors(run, n, spare, code);
    await lobbyPing(run, n, players);
    await lobbyChat(run, n, players);
    await lobbyList(run, n, spare, players, code);
    if (n === run.opts.maxPlayers) await capCheck(run, n, spare, code, players);
    else await lobbyLeave(run, n, spare, players, code);
    if (n + 2 <= run.opts.maxPlayers) await inviteLink(run, n, players, code);
    await picks(run, n, players);

    const started = await startMatch(players);
    const bad = players.filter((p, i) => netStart(p.logText)?.player !== i + 1 || netStart(p.logText)?.of !== n);
    R.add(n, 'match_start', started.ok && !bad.length ? 'pass' : 'fail',
      started.ok ? (bad.length ? `wrong player numbers on ${bad.map((p) => p.name)}` : `all ${n} tabs started (delay ${netStart(players[0].logText).delay} frames)`)
        : `no start on ${started.missing.join(',')} (${stopped(players.find((p) => started.missing.includes(p.name))) ?? 'timeout'})`);
    if (!started.ok) return;
    for (const p of players) await p.focusGame();

    await inputsCheck(run, n, players, []);
    await sleep(run.opts.warmupSecs * 1000);
    const cpu = new CpuMeter(run.browsers);
    await cpu.start();
    await Promise.all(players.map((p) => p.play(run.opts.playSecs * 1000)));
    const usage = await cpu.stop();
    await Promise.all(players.map((p) => p.pollLog()));
    evidence = await run.saveEvidence(n, check, players, code);
    const sync = syncVerdict(run, players, code);
    R.add(n, 'sync', sync.ok ? 'pass' : 'fail', sync.detail, evidence);
    const problems = health(players);
    R.add(n, 'health', problems.length ? 'fail' : 'pass', problems.join('; ') || 'no crash, stop or page error on any tab');
    perfRow(run, n, players, usage, evidence);

    // late join: the lobby is in a match
    await spare.page.fill('#name', 'Late');
    const late = await spare.join(code);
    noteRefusal(run, 'late join', late);
    R.add(n, 'late_join', !late.joined && /in a match/.test(late.first) ? 'pass' : 'fail', `late join: joined=${late.joined} message ${JSON.stringify(late.msg)}`);

    await leaving(run, n, players, code);
  } catch (e) {
    R.add(n, 'match_error', 'fail', e.stack?.split('\n').slice(0, 2).join(' ') ?? String(e), evidence);
  } finally {
    flushRefusals(run, n);
    await run.saveEvidence(n, check, [...players, ...(spare ? [spare] : [])], code).catch(() => {});
    await run.closeAll([...players, ...(spare ? [spare] : [])]);
  }
}

// the last player closes the tab, the one before refreshes: the others keep playing, the refresher sees the front panel and cannot join
// a lobby that is in a match
async function leaving(run, n, players, code) {
  const R = run.report;
  if (n < 2) return;
  const leaver = players[n - 1];
  const others = players.slice(0, n - 1);
  const before = Math.min(...others.map((p) => hashes(p.logText).size));
  await leaver.close();
  const refresher = n >= 3 ? players[n - 2] : null;
  const stayers = others.filter((p) => p !== refresher);
  if (refresher) await refresher.reload();
  await sleep(20000);
  await Promise.all(stayers.map((p) => p.pollLog()));
  const moved = Math.min(...stayers.map((p) => hashes(p.logText).size)) > before;
  const stops = stayers.filter((p) => stopped(p)).map((p) => `${p.name}: ${stopped(p)}`);
  const stalls = await Promise.all(stayers.map((p) => p.stall()));
  const stuck = stalls.filter((s) => s.ms !== 0);
  const serverSaw = run.target.kind !== 'local' || new RegExp(`lobby ${code}: ${leaver.name} left the match`).test(run.target.serverLog());
  R.add(n, 'leave', moved && !stops.length && !stuck.length && serverSaw ? 'pass' : 'fail',
    `after ${leaver.name} closed its tab: others advanced=${moved}, stopped=[${stops}], waiting=${stuck.map((s) => s.text)}, server logged the leave=${serverSaw}`);
  if (refresher) {
    const front = await refresher.frontVisible();
    const msg = await refresher.frontMsg();
    const again = front ? await refresher.join(code) : { joined: false, msg: '' };
    noteRefusal(run, 'rejoin after refresh', again);
    R.add(n, 'refresh', front && !again.joined && /in a match/.test(again.first) ? 'pass' : 'fail',
      `after reload: front panel ${front}, message ${JSON.stringify(msg)}; rejoin mid-match: joined=${again.joined} ${JSON.stringify(again.first)} (shown after: ${JSON.stringify(again.msg)})`);
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------

// wins=1 and the vencer cheat: round end, the win dialog, PLAY AGAIN (round 2), then QUIT
export async function roundSession(run, n) {
  const R = run.report;
  const check = 'round';
  if (n < 2) return R.add(n, 'round', 'skip', 'the cheat that ends a round knocks out the other players: needs another one');
  const players = [];
  let code = '';
  try {
    players.push(...await run.openPlayers(n, check, { env: { WOTM_CHEATS: 'vencer=8' } }));
    const lobby = await formLobby(players);
    code = lobby.code;
    if (!lobby.ok) return R.add(n, 'round_lobby', 'fail', lobby.detail);
    await players[0].setSettings({ wins: 1 });
    await sleep(800);
    const started = await startMatch(players);
    if (!started.ok) return R.add(n, 'round_start', 'fail', `no start on ${started.missing.join(',')}`);
    await Promise.all(players.map((p) => p.focusGame()));

    const dialogs = (p) => count(p.logText, /\[dialog\] 5 opened/g);
    const first = await waitAll(players, (p) => dialogs(p) >= 1, { timeoutMs: 240000 });
    const ended = players.filter((p) => roundsEnded(p.logText) >= 1).length;
    R.add(n, 'round_end', ended === n ? 'pass' : 'fail', `round 1 ended on ${ended}/${n} tabs`);
    R.add(n, 'win_screen', first.ok ? 'pass' : 'fail', first.ok ? `the win dialog opened on all ${n} tabs` : `no win dialog on ${first.missing.join(',')}`);
    if (!first.ok) return;

    await sleep(1500);
    // PLAY AGAIN is the dialog's first choice: cross once, and again only while the round has not restarted (each fight start logs
    // playerInit for player 1); a press after the restart would reach round 2's own dialog and start round 3. Round 2 may take longer
    // than a 30 s wait on a slow link, so the wait goes on without pressing once the round is under way
    const fightStarts = (p) => count(p.logText, /\[pause\] playerInit for player 1:/g);
    await players[0].pollLog();
    const startsBefore = fightStarts(players[0]);
    let second = { ok: false, missing: [] };
    for (let i = 0; i < 5 && !second.ok; i++) {
      await players[0].pollLog();
      if (fightStarts(players[0]) === startsBefore) await players[0].hold('cross', 300);
      second = await waitAll(players, (p) => dialogs(p) >= 2, { timeoutMs: 30000 });
    }
    const sync = syncVerdict(run, players, code, { minCommon: 1 });
    R.add(n, 'rematch', second.ok && sync.ok ? 'pass' : 'fail',
      second.ok ? `round 2 ended and its win dialog opened on all tabs; ${sync.detail}` : `no second win dialog on ${second.missing.join(',')}; ${sync.detail}`);
    if (!second.ok) return;

    await sleep(1500);
    for (const k of ['down', 'down', 'cross']) await players[0].tap(k);   // QUIT, then confirm
    await sleep(1200);
    for (const k of ['up', 'cross']) await players[0].tap(k);
    const gone = await waitAll(players, () => false, { timeoutMs: 1 });
    const end = Date.now() + 60000;
    let front = [];
    while (Date.now() < end) {
      front = await Promise.all(players.map((p) => p.frontVisible().catch(() => false)));
      if (front.every(Boolean)) break;
      await sleep(1500);
    }
    R.add(n, 'quit', front.every(Boolean) ? 'pass' : 'fail',
      front.every(Boolean) ? 'QUIT took every tab back to the front panel' : `still in the game: ${players.filter((_, i) => !front[i]).map((p) => p.name)}`);
    await quickRematch(run, n, players, code);
    void gone;
  } catch (e) {
    R.add(n, 'round_error', 'fail', e.stack?.split('\n').slice(0, 2).join(' ') ?? String(e));
  } finally {
    await run.saveEvidence(n, check, players, code).catch(() => {});
    await run.closeAll(players);
  }
}

// The personal pause in a network match, with the keyboard: Enter (Start) opens this player's own menu, down moves to RECOMPILED
// OPTIONS, and Enter there opens the options panel (as Enter confirms in every other menu) instead of closing the menu; Esc goes back
// to the list
export async function personalSession(run, n) {
  const R = run.report;
  const check = 'personal';
  if (n < 2) return R.add(n, 'personal', 'skip', 'the personal pause is a network match thing: needs another player');
  const players = [];
  let code = '';
  try {
    players.push(...await run.openPlayers(n, check));
    const lobby = await formLobby(players);
    code = lobby.code;
    if (!lobby.ok) return R.add(n, 'personal_lobby', 'fail', lobby.detail);
    const started = await startMatch(players);
    if (!started.ok) return R.add(n, 'personal_start', 'fail', `no start on ${started.missing.join(',')}`);
    await Promise.all(players.map((p) => p.focusGame()));
    await sleep(8000);   // the fight is under way
    const p = players[0];
    const lines = async () => { await p.pollLog(); return p.logText; };
    const opened = (t) => count(t, /\[pause\] personal menu opened/g), closed = (t) => count(t, /\[pause\] personal menu closed/g);
    const optsOpen = (t) => count(t, /\[pause\] personal menu: RECOMPILED OPTIONS opened/g);
    const before = await lines();
    await p.tap('start');   // Enter: the personal menu
    await sleep(1500);
    const menu = await lines();
    R.add(n, 'personal_open', opened(menu) > opened(before) ? 'pass' : 'fail', 'Enter opens the personal menu');
    await p.tap('down');    // RECOMPILED OPTIONS
    await p.tap('start');   // Enter on it
    await sleep(2000);
    const after = await lines();
    const panel = optsOpen(after) > optsOpen(menu), shut = closed(after) > closed(menu);
    R.add(n, 'personal_options', panel && !shut ? 'pass' : 'fail',
      panel && !shut ? 'Enter on RECOMPILED OPTIONS opens the options panel and the menu stays' :
        `Enter on RECOMPILED OPTIONS: panel ${panel ? 'opened' : 'not opened'}, menu ${shut ? 'closed' : 'still open'}`);
  } catch (e) {
    R.add(n, 'personal_error', 'fail', e.stack?.split('\n').slice(0, 2).join(' ') ?? String(e));
  } finally {
    await run.saveEvidence(n, check, players, code).catch(() => {});
    await run.closeAll(players);
  }
}

// quick rematch: after QUIT every page loads again and takes its place in the lobby back by itself (web/rematch.js), the owner's
// button reads Rematch, and it starts the next match on every tab
async function quickRematch(run, n, players, code) {
  const R = run.report;
  const backIn = (p) => p.page.waitForFunction(backInLobbyScript,
    code, { timeout: 30000 }).then(() => true, () => false);
  const back = await Promise.all(players.map(backIn));
  const listed = await Promise.all(players.map((p) => p.waitMembers(n, 15000).then(() => true, () => false)));
  const label = (await players[0].page.textContent('#start').catch(() => '')).trim();
  const msgs = await Promise.all(players.map((p) => p.frontMsg().catch(() => '')));
  const owner = (await players[0].members().catch(() => [])).filter((m) => m.endsWith(', owner'));
  const lobbyOk = back.every(Boolean) && listed.every(Boolean) && label === 'Rematch' && owner.length === 1 && owner[0].startsWith(`${players[0].name} `);
  R.add(n, 'rematch_lobby', lobbyOk ? 'pass' : 'fail',
    `back in lobby ${code}: ${players.filter((_, i) => back[i]).length}/${n} tabs, ${listed.filter(Boolean).length}/${n} list ${n} members; owner ${JSON.stringify(owner)}; ` +
    `button ${JSON.stringify(label)}; panels say ${JSON.stringify([...new Set(msgs)])}`);
  if (!lobbyOk) return;
  const again = await startMatch(players, { afterReload: true });
  const sides = players.map((p) => netStart(sinceReload(p.logText)));
  // the seats follow the order the players came back in: each tab has its own, 1 to n
  const seats = sides.every((s) => s && s.of === n) && new Set(sides.map((s) => s?.player)).size === n;
  R.add(n, 'rematch_match', again.ok && seats ? 'pass' : 'fail',
    again.ok ? `Rematch started the next match on all ${n} tabs: ${sides.map((s) => s && `${s.player} of ${s.of}`).join(', ')}` : `no start on ${again.missing.join(',')}`);
}

// ---------------------------------------------------------------------------------------------------------------------------------

// A frozen player (its network held, its tab hidden): the others wait and say why, after 60 s the page offers to leave; the player
// comes back and the match goes on in sync; then its connection drops and it gets the way back
export async function stallSession(run, n) {
  const R = run.report;
  const check = 'stall';
  if (n < 2) return R.add(n, 'stall', 'skip', 'needs another player');
  const players = [];
  let code = '';
  try {
    players.push(...await run.openPlayers(n, check));
    const lobby = await formLobby(players);
    code = lobby.code;
    if (!lobby.ok) return R.add(n, 'stall_lobby', 'fail', lobby.detail);
    const started = await startMatch(players);
    if (!started.ok) return R.add(n, 'stall_start', 'fail', `no start on ${started.missing.join(',')}`);
    await Promise.all(players.map((p) => p.focusGame()));
    await sleep(15000);
    const victim = players[n - 1];
    const others = players.slice(0, n - 1);
    const hidden = await victim.hide();
    await sleep(2000);
    await victim.freezeNetwork();

    let waiting = null;
    const end = Date.now() + 40000;
    while (Date.now() < end && !waiting) {
      for (const p of others) {
        const s = await p.stall();
        // other waits are ordinary on a machine that cannot keep up: only a wait for the frozen player counts
        if (s.ms > 0 && s.text.includes(victim.name)) { waiting = { p, ...s }; break; }
      }
      if (!waiting) await sleep(1000);
    }
    R.add(n, 'stall_detected', waiting && waiting.text.includes(victim.name) ? 'pass' : 'fail',
      waiting ? `${waiting.p.name} says ${JSON.stringify(waiting.text)} after ${Math.round(waiting.ms)} ms` : 'no other tab noticed the missing player');
    R.add(n, 'away_note', waiting && /background/.test(waiting.text) ? 'pass' : 'fail',
      waiting ? `wait text ${JSON.stringify(waiting.text)} (tab hidden: ${hidden})` : 'no wait text');

    const promptEnd = Date.now() + 90000;
    let prompt = null;
    while (Date.now() < promptEnd) {
      prompt = await others[0].prompt();
      if (prompt.visible) break;
      await sleep(2000);
    }
    const promptOk = prompt?.visible && prompt.keepWaiting && /Leave the match/.test(prompt.leave);
    R.add(n, 'stall_prompt', promptOk ? 'pass' : 'fail',
      prompt?.visible ? `${JSON.stringify(prompt.text)} with Keep waiting and ${JSON.stringify(prompt.leave)}` : 'no prompt after 90 s of waiting');
    if (promptOk) {
      await others[0].page.click('#keepWaiting');
      await sleep(4000);
      const hidden = !(await others[0].prompt()).visible;
      R.add(n, 'keep_waiting', hidden ? 'pass' : 'fail', hidden ? 'the prompt went away and stayed away' : 'the prompt came back at once');
    }

    await victim.unfreezeNetwork();
    await victim.show();
    // recovered: every tab has printed two new state hashes since (the match is moving on and agreeing), none is in a long wait. A
    // wait of a moment is normal on a machine that cannot keep up, so only a wait over 5 s counts as still stuck.
    const seen = players.map((p) => hashes(p.logText).size);
    const recoveryEnd = Date.now() + 150000;
    let moved = false;
    while (Date.now() < recoveryEnd && !moved) {
      await sleep(3000);
      await Promise.all(players.map((p) => p.pollLog()));
      moved = players.every((p, i) => hashes(p.logText).size >= seen[i] + 2);
    }
    const after = await Promise.all(players.map((p) => p.stall()));
    const stuckTabs = players.filter((p, i) => hashes(p.logText).size < seen[i] + 2).map((p) => p.name);
    const resumed = moved && after.every((s) => s.ms < 5000);
    const sync = syncVerdict(run, players, code);
    R.add(n, 'stall_recovery', resumed && sync.ok ? 'pass' : 'fail',
      `every tab moved on by two hashes: ${moved}${stuckTabs.length ? ' (silent: ' + stuckTabs.join(',') + ')' : ''}; longest wait now ${Math.max(...after.map((s) => s.ms))} ms; ${sync.detail}`);

    await victim.dropConnection();
    let p2 = { visible: false, text: '', leave: '' };
    for (let i = 0; i < 20 && !(p2.visible && /stopped/.test(p2.text)); i++) {
      await sleep(2000);
      p2 = await victim.prompt();
    }
    await victim.pollLog();
    R.add(n, 'connection_lost', p2.visible && /stopped/.test(p2.text) && /Back to the front/.test(p2.leave) ? 'pass' : 'fail',
      `after the socket dropped: prompt ${JSON.stringify(p2.text)}, button ${JSON.stringify(p2.leave)}`);
    await victim.page.click('#leaveMatch');
    await victim.page.waitForFunction(() => !document.getElementById('front').hidden, null, { timeout: 15000 });
    // the last-lobby note comes from a LIST to the server after the panel shows: Join before it lands would take the note for the
    // server's answer to the Join
    await victim.page.waitForFunction(() => document.getElementById('frontMsg').textContent !== '', null, { timeout: 10000 }).catch(() => {});
    const msg = await victim.frontMsg();
    const rejoin = await victim.join(code);
    noteRefusal(run, 'rejoin after dropped connection', rejoin);
    R.add(n, 'reconnect', !rejoin.joined && /in a match/.test(rejoin.first) ? 'pass' : 'fail',
      `way back: front panel says ${JSON.stringify(msg)}; Join mid-match: joined=${rejoin.joined} ${JSON.stringify(rejoin.msg)}`);
  } catch (e) {
    R.add(n, 'stall_error', 'fail', e.stack?.split('\n').slice(0, 2).join(' ') ?? String(e));
  } finally {
    flushRefusals(run, n);
    await run.saveEvidence(n, check, players, code).catch(() => {});
    await run.closeAll(players);
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------

// A created map and skin imported in every tab, picked in the lobby and played; then one tab without them is refused
export async function creationsSession(run, n) {
  const R = run.report;
  const check = 'creations';
  if (!run.opts.disc) return R.add(n, 'creations', 'skip', 'no --disc folder to make a map from (stage_map.py needs it)');
  const files = await makeCreations(run.dir(n, check), run.opts.disc);
  const players = [];
  let code = '';
  try {
    players.push(...await run.openPlayers(n, check, { env: {} }));
    for (const p of players) {
      await p.importZip(files.zip);
      await sleep(800);
      await p.reload();
      await p.page.fill('#name', p.name);
    }
    const skinPick = '3:green';
    const options = await players[0].page.$$eval('#monster option', (o) => o.map((x) => x.value));
    const maps = await players[0].page.$$eval('#lobbyStage option', (o) => o.map((x) => x.value));
    if (!options.includes(skinPick) || !maps.includes(files.mapId)) {
      return R.add(n, 'creations', 'fail', `imported creations are not offered in the lobby pickers (skin ${options.includes(skinPick)}, map ${maps.includes(files.mapId)})`);
    }
    for (const [i, p] of players.entries()) await p.page.selectOption('#monster', i === 0 ? skinPick : String(MONSTER_IDS[i % MONSTER_IDS.length]));
    const lobby = await formLobby(players);
    code = lobby.code;
    if (!lobby.ok) return R.add(n, 'creations', 'fail', lobby.detail);
    const listed = (await players[1 % n].members()).some((m) => /skin green/.test(m));
    await players[0].setSettings({ stage: files.mapId });
    await sleep(1000);
    const started = await startMatch(players);
    if (!started.ok) return R.add(n, 'creations', 'fail', `no start on ${started.missing.join(',')}: ${stopped(players.find((p) => started.missing.includes(p.name))) ?? 'timeout'}`);
    await Promise.all(players.map((p) => p.focusGame()));
    await sleep(45000);
    await Promise.all(players.map((p) => p.pollLog()));
    const lines = players.map((p) => hasLine(p.logText, /\[mods\] skin togera\/green \(costume \d+\) in the fight/) && hasLine(p.logText, /\[stages\] t1: applied \d+ edits/));
    const sync = syncVerdict(run, players, code);
    R.add(n, 'creations', lines.every(Boolean) && sync.ok && listed ? 'pass' : 'fail',
      `skin shown in the member list: ${listed}; skin and map applied on ${lines.filter(Boolean).length}/${n} tabs; ${sync.detail}`);
  } catch (e) {
    R.add(n, 'creations_error', 'fail', e.stack?.split('\n').slice(0, 2).join(' ') ?? String(e));
  } finally {
    await run.saveEvidence(n, check, players, code).catch(() => {});
    await run.closeAll(players);
  }
  if (n === 2) await creationsMissing(run, files);
}

// two players, the second without the creations: the server compares the mods and refuses the match with a reason the page explains
async function creationsMissing(run, files) {
  const R = run.report;
  const check = 'creations_missing';
  const players = [];
  let code = '';
  try {
    players.push(...await run.openPlayers(2, check, { env: {} }));
    await players[0].importZip(files.zip);
    await sleep(800);
    await players[0].reload();
    await players[0].page.fill('#name', players[0].name);
    const lobby = await formLobby(players);
    code = lobby.code;
    if (!lobby.ok) return R.add(2, 'creations_missing', 'fail', lobby.detail);
    await players[0].setSettings({ stage: files.mapId });
    await sleep(1000);
    await players[0].start();
    const done = await waitAll(players, () => false, { timeoutMs: 1 });
    for (let i = 0; i < 80 && !players.some((p) => stopped(p) || hasStart(p)); i++) {
      await sleep(1500);
      await Promise.all(players.map((p) => p.pollLog()));
    }
    done.ok = players.some((p) => stopped(p));
    const reasons = players.map((p) => stopped(p) ?? '');
    const refused = reasons.some((r) => /game configuration differs/.test(r)) && !players.some(hasStart);
    const text = await Promise.all(players.map((p) => p.status()));
    const explained = text.some((s) => /setup differs/.test(s));
    R.add(2, 'creations_missing', done.ok && refused ? (explained ? 'pass' : 'fail') : 'fail',
      `reasons ${JSON.stringify(reasons)}; the page says ${JSON.stringify(text.find((s) => /setup differs/.test(s)) ?? text[1])}`);
  } catch (e) {
    R.add(2, 'creations_missing_error', 'fail', e.stack?.split('\n').slice(0, 2).join(' ') ?? String(e));
  } finally {
    await run.saveEvidence(2, check, players, code).catch(() => {});
    await run.closeAll(players);
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------

// the front panel's single player button: the game boots and runs without a crash
export async function singleSession(run) {
  const R = run.report;
  const check = 'single';
  const players = [];
  try {
    players.push(...await run.openPlayers(1, check));
    const p = players[0];
    // two options chosen on the Settings page reach the game through the settings.ini it reads at boot
    await p.page.click('#openSettings');
    await p.page.click('#tab-display');
    await p.page.selectOption('#opt_WOTM_RES', '448');
    await p.page.selectOption('#opt_WOTM_MSAA', '2');
    await p.page.click('#closeSettings');
    await p.page.click('#single');
    await sleep(45000);
    await p.pollLog();
    const status = await p.status();
    const problems = health(players);
    const booted = hasLine(p.logText, /\[boot\]/) && /Running/.test(status);
    R.add(1, 'single_player', booted && !problems.length ? 'pass' : 'fail', `status ${JSON.stringify(status)}; ${problems.join('; ') || 'no crash or page error'}`);
    const applied = hasLine(p.logText, /\[settings\] .*: [2-9] from file/) && hasLine(p.logText, /\[msaa\] frame \d+x448 with 2 samples/);
    R.add(1, 'settings_page', applied ? 'pass' : 'fail', applied ? 'Resolution and Anti-aliasing from the Settings page reached the game' : 'the game did not report the settings the page saved');
  } catch (e) {
    R.add(1, 'single_error', 'fail', e.stack?.split('\n').slice(0, 2).join(' ') ?? String(e));
  } finally {
    await run.saveEvidence(1, check, players, '').catch(() => {});
    await run.closeAll(players);
  }
}

// Keys remapped on the Settings page's Controls tab: the card changes and cancels as asked, the keys are in settings.ini, and the game
// reads them: a key no default uses (J) held in a match is the button it was given to (circle)
export async function remapSession(run) {
  const R = run.report;
  const check = 'remap';
  const players = [];
  const row = (name, ok, detail) => R.add(1, name, ok ? 'pass' : 'fail', detail);
  try {
    players.push(...await run.openPlayers(1, check, { env: { WOTM_PADLOG: String(run.opts.padlogFrames) } }));
    const p = players[0];
    const keyButton = (bind, slot) => p.page.locator(`#controlsTable [data-bind="${bind}"][data-slot="${slot}"]`);
    await p.page.click('#openSettings');
    await p.page.click('#tab-controls');
    const settled = (bind, slot, label) => p.page.waitForFunction(([b, sl, l]) => document.querySelector(`#controlsTable .key[data-bind="${b}"][data-slot="${sl}"]`)?.textContent.trim() === l, [bind, slot, label], { timeout: 10000 });
    await keyButton('CIRCLE', 0).click();
    await p.page.keyboard.press('KeyJ');
    await settled('CIRCLE', 0, 'J');
    await keyButton('SQUARE', 0).click();
    await p.page.keyboard.press('Escape');
    await sleep(300);
    const shown = { circle: (await keyButton('CIRCLE', 0).textContent()).trim(), square: (await keyButton('SQUARE', 0).textContent()).trim() };
    row('remap_card', shown.circle === 'J' && shown.square === 'Left mouse button' && await p.page.isVisible('#settings'),
      `Grab shows ${shown.circle}, Light attack after Esc ${shown.square}, the card ${await p.page.isVisible('#settings') ? 'still open' : 'closed'}`);
    await keyButton('TRIANGLE', 1).click();
    await p.page.mouse.click(300, 300, { button: 'middle' });
    await settled('TRIANGLE', 1, 'Middle mouse button');
    await sleep(600);   // past the moment the page drops the clicks a mouse press goes on to make
    await keyButton('CIRCLE', 0).click();
    const waiting = (await keyButton('CIRCLE', 0).textContent()).trim();
    await p.page.keyboard.press('Escape');
    row('remap_mouse', waiting === 'Press a key…', `a middle click was taken as a key, and the next click on a key button waited for a key: ${JSON.stringify(waiting)}`);
    await keyButton('CROSS', 0).click();
    await p.page.keyboard.press('KeyJ');
    await p.page.waitForFunction(() => /Grab got Space/.test(document.getElementById('settingsMsg').textContent), null, { timeout: 10000 }).catch(() => {});
    const moved = { cross: (await keyButton('CROSS', 0).textContent()).trim(), circle: (await keyButton('CIRCLE', 0).textContent()).trim(), msg: (await p.page.textContent('#settingsMsg')).trim() };
    row('remap_conflict', moved.cross === 'J' && moved.circle === 'Space' && /Grab got Space/.test(moved.msg), `Jump shows ${moved.cross}, Grab swapped to ${moved.circle}; the card says ${JSON.stringify(moved.msg)}`);
    await keyButton('CROSS', 0).click();   // Space goes back to Jump and Grab gets J again (a swap)
    await p.page.keyboard.press('Space');
    await settled('CROSS', 0, 'Space');
    const readIni = () => p.page.evaluate(async () => (await (await (await navigator.storage.getDirectory()).getFileHandle('settings.ini')).getFile()).text());
    let ini = await readIni();
    for (let i = 0; i < 20 && !/^KB_CIRCLE=J$/m.test(ini); i++) { await sleep(250); ini = await readIni(); }   // the page saves after it shows
    row('remap_file', /^KB_LAYOUT=5$/m.test(ini) && /^KB_CIRCLE=J$/m.test(ini) && /^KB_CROSS=SPACE$/m.test(ini), `settings.ini: ${ini.split('\n').filter((l) => /^KB_(LAYOUT|CIRCLE|CROSS)=/.test(l)).join(' ')}`);
    await p.page.click('#closeSettings');
    const lobby = await formLobby(players);
    const started = lobby.ok && (await startMatch(players)).ok;
    if (!started) return row('remap_game', false, 'the match did not start');
    await p.focusGame();
    await p.hold('j', 10000);
    await sleep(3000);
    await p.pollLog();
    const seen = padButtons(p.logText).get(0) ?? 0;
    row('remap_game', (seen & 0x2000) === 0x2000, `with J on Grab the game read pad 1 buttons 0x${seen.toString(16)} (circle is 0x2000)`);
  } catch (e) {
    R.add(1, 'remap_error', 'fail', e.stack?.split('\n').slice(0, 2).join(' ') ?? String(e));
  } finally {
    await run.saveEvidence(1, check, players, '').catch(() => {});
    await run.closeAll(players);
  }
}

// The Settings card's Saves tab on seeded memory-card saves: the list, a backup download, delete with its automatic backup, restore from the
// backup and a zip that is refused. No game boots, so it takes seconds.
export async function savesSession(run) {
  const R = run.report;
  const check = 'saves';
  const players = [];
  const row = (name, ok, detail) => R.add(1, name, ok ? 'pass' : 'fail', detail);
  try {
    players.push(...await run.openPlayers(1, check));
    const { page } = players[0];
    const dir = run.dir(1, check);
    const SAVE = '{"options":{"difficulty":1},"battleTokens":120,"saves":[{"level":"ufo","monster":"congar","variant":0,"lives":3,"score":4500,"costume":"default"}]}';
    await page.evaluate(async (save) => {
      const root = await navigator.storage.getDirectory();
      const write = async (dir, name, data) => { const w = await (await dir.getFileHandle(name, { create: true })).createWritable(); await w.write(data); await w.close(); };
      await write(root, 'save.json', save);
      const card = await (await root.getDirectoryHandle('mc0', { create: true })).getDirectoryHandle('BASCUS-97197', { create: true });
      await write(card, 'savegame.dat', new Uint8Array(640).fill(7));
    }, SAVE);
    const opfsText = (path) => page.evaluate(async (p) => {
      let d = await navigator.storage.getDirectory();
      const parts = p.split('/');
      try {
        for (const part of parts.slice(0, -1)) d = await d.getDirectoryHandle(part);
        return await (await (await d.getFileHandle(parts.at(-1))).getFile()).text();
      } catch { return null; }
    }, path);
    const text = (sel) => page.textContent(sel).then((t) => t.trim());

    await page.click('#openSettings');
    await page.waitForFunction(() => /battle tokens/.test(document.getElementById('savesSummary').textContent));
    const summary = await text('#savesSummary');
    const slot = await text('#savesSlots');
    row('saves_list', /2 files, 1 adventure slot, 120 battle tokens/.test(summary) && slot === 'Slot 1: Congar, Ufo, 3 lives, score 4500', `${summary} | ${slot}`);

    const [download] = await Promise.all([page.waitForEvent('download'), page.click('#backupSaves')]);
    const backup = join(dir, 'backup.zip');
    await download.saveAs(backup);
    const inside = (await unzip(new Uint8Array(readFileSync(backup)))).map((e) => e.name).sort();
    row('saves_backup', JSON.stringify(inside) === JSON.stringify(['mc0/BASCUS-97197/savegame.dat', 'save.json']), `zip holds ${inside.join(', ')}`);

    await page.click('#deleteSaves');
    await page.waitForSelector('#savesConfirm:not([hidden])');
    const ask = await text('#savesConfirmText');
    await page.click('#savesConfirmOk');
    await page.waitForFunction(() => /Deleted/.test(document.getElementById('savesMsg').textContent));
    const gone = (await opfsText('save.json')) === null && (await opfsText('mc0/BASCUS-97197/savegame.dat')) === null;
    const kept = await page.$$eval('#savesBackups button', (b) => b.length);
    row('saves_delete', /^Delete all saves/.test(ask) && gone && kept === 1, `asked "${ask.slice(0, 60)}...", gone ${gone}, automatic backups ${kept}`);

    await page.setInputFiles('#restoreFile', backup);
    await page.waitForSelector('#savesConfirm:not([hidden])');
    await page.click('#savesConfirmOk');
    await page.waitForFunction(() => /Restored/.test(document.getElementById('savesMsg').textContent));
    const back = (await opfsText('save.json')) === SAVE && (await opfsText('mc0/BASCUS-97197/savegame.dat'))?.length === 640;
    row('saves_restore', back, back ? 'the backup restored save.json and the card file' : 'the restored files differ');

    const bad = join(dir, 'bad.zip');
    writeFileSync(bad, await zip([{ name: 'save.json', data: new TextEncoder().encode('{"hello":1}') }]));
    await page.setInputFiles('#restoreFile', bad);
    await page.waitForFunction(() => /not a War of the Monsters save/.test(document.getElementById('savesMsg').textContent));
    const untouched = (await opfsText('save.json')) === SAVE && await page.$eval('#savesConfirm', (e) => e.hidden);
    row('saves_refused', untouched, untouched ? 'a zip that is not a save was refused and nothing changed' : 'the refused zip changed the saves or asked to restore');
  } catch (e) {
    row('saves_error', false, e.stack?.split('\n').slice(0, 2).join(' ') ?? String(e));
  } finally {
    await run.saveEvidence(1, check, players, '').catch(() => {});
    await run.closeAll(players);
  }
}

// The startup movies (web/movies.js) on Single player, three browsers: skippable (default: the movie shows while the game boots behind
// it, Esc skips each of the two), original (Esc does nothing, the movie ends by itself) and off (no movie file is requested). Skipped
// without the movie files in the data folder (python3 tools/web_movies.py).
export async function moviesSession(run) {
  const R = run.report;
  const check = 'movies';
  const row = (name, ok, detail) => R.add(1, name, ok ? 'pass' : 'fail', detail);
  const players = [];
  const state = (page) => page.evaluate(() => {
    const v = document.getElementById('movieVideo');
    return { shown: !document.getElementById('movie').hidden, src: v.getAttribute('src'), time: v.currentTime, paused: v.paused, duration: v.duration };
  });
  const choose = async (page, mode) => {
    await page.click('#openSettings');
    await page.click('#tab-game');
    await page.selectOption('#opt_MOVIES', mode);
    await page.click('#closeSettings');
  };
  try {
    const probe = await fetch(new URL('/data/movies/movies.json', run.target.pageUrl));
    if (!probe.ok) return R.add(1, 'movies', 'skip', 'no data/movies/movies.json (python3 tools/web_movies.py --iso <game.iso> --out <data>/movies)');

    // skippable, the default
    const [a] = await run.openPlayers(1, check);
    players.push(a);
    await a.page.click('#single');
    await a.page.waitForFunction(() => !document.getElementById('movie').hidden && document.getElementById('movieVideo').currentTime > 0.5, null, { timeout: 30000 });
    await sleep(8000);
    await a.pollLog();
    const first = await state(a.page);
    const booting = hasLine(a.logText, /\[boot\]/);
    row('movie_plays_during_boot', first.shown && /intro_m\.webm$/.test(first.src) && !first.paused && booting,
      `the first movie shows (${first.src}, ${first.time.toFixed(1)} s) while the game's boot log is running: ${booting}`);
    await a.page.keyboard.press('Escape');
    await sleep(800);
    const second = await state(a.page);
    await a.page.keyboard.press('Escape');
    await sleep(800);
    const done = await state(a.page);
    row('movie_skippable', /int_main\.webm$/.test(second.src) && !done.shown, `Esc moved to ${second.src}; the second Esc ${done.shown ? 'did not' : 'did'} close it`);
    await sleep(3000);
    await a.pollLog();
    row('movie_game_runs', /Running/.test(await a.status()) && !health(players).length, `status ${JSON.stringify(await a.status())}`);

    // original: the keys do nothing; the movie ends when it ends
    const [b] = await run.openPlayers(1, check + '-original');
    players.push(b);
    await choose(b.page, 'original');
    await b.page.click('#single');
    await b.page.waitForFunction(() => !document.getElementById('movie').hidden && document.getElementById('movieVideo').currentTime > 0.5, null, { timeout: 30000 });
    const hint = await b.page.evaluate(() => document.getElementById('movieHint').hidden);
    // the keys go in at once from inside the page: a game booting behind the movie keeps the page so busy that real key presses can take
    // longer than the movie
    const keys = await b.page.evaluate(async () => {
      const video = document.getElementById('movieVideo');
      const before = video.getAttribute('src');
      const prevented = ['Escape', ' ', 'Enter'].map((key) => {
        const e = new KeyboardEvent('keydown', { key, cancelable: true, bubbles: true });
        window.dispatchEvent(e);
        return e.defaultPrevented;
      });
      document.getElementById('movie').dispatchEvent(new Event('pointerdown'));
      await new Promise((r) => setTimeout(r, 300));
      return { before, after: video.getAttribute('src'), prevented };
    });
    await b.page.evaluate(() => { const v = document.getElementById('movieVideo'); v.currentTime = v.duration - 0.3; });
    // seeking waits on the network and a loaded machine: give the next movie time to start
    await b.page.waitForFunction(() => /int_main/.test(document.getElementById('movieVideo').getAttribute('src') ?? ''), null, { timeout: 60000 }).catch(() => {});
    const next = await state(b.page);
    row('movie_original', hint && keys.prevented.every(Boolean) && keys.before === keys.after && /intro_m\.webm$/.test(keys.after) && /int_main\.webm$/.test(next.src),
      `Esc, Space, Enter and a tap left ${keys.after} playing (keys swallowed: ${keys.prevented.join(',')}); at its end ${next.src}; hint hidden ${hint}`);

    // off: no movie file is requested
    const [c] = await run.openPlayers(1, check + '-off');
    players.push(c);
    const requested = [];
    c.page.on('request', (r) => { if (/\/movies\//.test(r.url())) requested.push(r.url()); });
    await choose(c.page, 'off');
    await c.page.click('#single');
    await sleep(6000);
    const shown = await c.page.evaluate(() => !document.getElementById('movie').hidden);
    row('movie_off', !requested.length && !shown, requested.length ? `requested ${requested.join(', ')}` : 'no movie file requested and no overlay');
  } catch (e) {
    row('movies_error', false, e.stack?.split('\n').slice(0, 2).join(' ') ?? String(e));
  } finally {
    await run.saveEvidence(1, check, players, '').catch(() => {});
    await run.closeAll(players);
  }
}

export { Run, Player };

// ---------------------------------------------------------------------------------------------------------------------------------

// Volumes set on the Settings page before a match: the last player turns effects and music off, the first keeps the defaults (effects
// 75%, music 25%). Once the fight runs, the game of each must report its volumes and still run, the first must be heard and the last
// must be silent (the output of the game's audio, lib/audio.mjs)
export async function audioSession(run, n) {
  const R = run.report;
  const check = 'audio';
  const players = [];
  let code = '';
  try {
    for (let i = 0; i < n; i++) players.push(await run.openPlayer(n, i, { env: { WOTM_AIVSAI: '1' }, check, initScripts: [audioProbe] }));
    const quiet = players[n - 1];
    await quiet.page.click('#openSettings');
    await quiet.page.click('#tab-game');
    await quiet.page.selectOption('#opt_WOTM_VOL_SFX', '0');
    await quiet.page.selectOption('#opt_WOTM_VOL_MUSIC', '0');
    await quiet.page.click('#closeSettings');
    const lobby = await formLobby(players);
    code = lobby.code;
    if (!lobby.ok) return R.add(n, 'audio_lobby', 'fail', lobby.detail);
    const started = await startMatch(players);
    if (!started.ok) return R.add(n, 'audio_start', 'fail', `no start on ${started.missing.join(',')}`);
    await sleep(run.opts.warmupSecs * 1000);
    const windows = [];
    for (let w = 0; w < 6; w++) windows.push(await Promise.all([listen(players[0].page, 5000), listen(quiet.page, 5000)]));
    await Promise.all(players.map((p) => p.pollLog()));
    const evidence = await run.saveEvidence(n, check, players, code);
    const loud = windows.map(([a]) => a), muted = windows.map(([, b]) => b);
    const fmt = (list) => list.map((m) => `${m.rms.toFixed(4)}/${m.peak.toFixed(3)}`).join(' ');
    const reported = (p, sfx, music) => hasLine(p.logText, new RegExp(`\\[audio\\] this PC: effects ${sfx}%, music ${music}%`));
    // a slow start is the watchdog's business (the match session's health row); here only a game that died or a match that stopped counts
    const problems = players.filter((p) => /\[CRASH\]/.test(p.logText) || stopped(p) || p.errors.length).map((p) => `${p.name} crashed, stopped or had a page error`);
    R.add(n, 'audio_settings_reach_the_game', reported(players[0], 75, 25) && reported(quiet, 0, 0) && !problems.length ? 'pass' : 'fail',
      `${players[0].name} reports the defaults, effects 75% and music 25%: ${reported(players[0], 75, 25)}; ${quiet.name} reports 0%: ${reported(quiet, 0, 0)}; ${problems.join('; ') || 'no crash, stop or page error on any tab'}`, evidence);
    const audible = loud.filter((m) => m.rms > 0.02).length;
    R.add(n, 'audio_loud_is_heard', audible >= loud.length / 2 ? 'pass' : 'fail',
      `${players[0].name} at the defaults: ${audible} of ${loud.length} windows audible, rms/peak per 5 s ${fmt(loud)}`, evidence);
    const heard = muted.filter((m) => m.rms > 0.001 || m.peak > 0.01).length;
    R.add(n, 'audio_off_is_silent', muted.every((m) => m.buffers > 0) && !heard ? 'pass' : 'fail',
      `${quiet.name} with effects and music at 0%: rms/peak per 5 s ${fmt(muted)}; ${heard} window(s) with sound`, evidence);
  } catch (e) {
    R.add(n, 'audio_error', 'fail', e.stack?.split('\n').slice(0, 2).join(' ') ?? String(e));
  } finally {
    await run.closeAll(players);
  }
}

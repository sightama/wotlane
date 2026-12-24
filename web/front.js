// ABOUTME: The browser version's front panel: single player, or an online lobby on the game server (Host shows a 4-letter code,
// ABOUTME: Join takes one). When the owner starts, every member's game loads with the match environment (boot.js wotmStart).
import { isSubmitEnter } from './enter_key.js';
import { askForName, cleanName, watchName } from './name_field.js';
import { LobbyClient, WIRE_WATCH, WORLD_CODE, halfRateDevice, deviceRollback, inviteLink, lastLobbyNotice, lobbyRow, matchEnv, thinSpectator, streamFirst, repairCapable, helloRam, bigMapWording, phoneOwnGameOnBigMap } from './lobby.js';
import { ServerPath, openLobby, openMatchSocket } from './server_path.js';
import { bindWorldBots, bindWorldStartNow, worldOnBigMap, cityName, fellBehind, retryWorldJoin, storeWorldRejoin, takeWorldRejoin, updateNote, takenSpecies, boundKeys, voteKeyChoice, voteLine, voteView, withVote, withoutWorld, worldEnabled, worldStatusLine, worldSummary } from './world.js';
import { initCreations, addLobbyChoices } from './creations_ui.js';
import { initSettings } from './settings_ui.js';
import { DEFAULT_LEVEL, KEY as VOLUME_KEY, installMasterVolume } from './volume.js';
import { lightMatchDrawing, readSettings, settingsSaved } from './settings.js';
import { playStartupMovies } from './movies.js';
import { DiagReporter, DiscWatch, FrameWatch, LongTaskWatch, PressureWatch, TaskLagWatch, deviceFields, diagLine, flushSocket, installAudioWatch, joinFields, latencySource, readGame, readSoftwareGl, reportFields } from './diag.js';
import { deliverReport, initReport } from './report_ui.js';
import { RateMemory, healthLine, rememberedHealth } from './rate.js';
import { lobbyWarnings, memberStatus } from './lobby_status.js';
import { frontNotice } from './device_notice.js';
import { dismissFirefoxTip, firefoxTip } from './firefox_tip.js';
import { currentPageUrl, lobbyBuildUrl, newerPageUrl, settleWorldBuildReload, siteRoot, worldBuildReload } from './builds.js';
import { mountHold } from './hold_note.js';
import { clearRejoin, isInMatchError, isRejoinTokenError, leavingPage, peekRejoin, retryRejoin, storeRejoin } from './rematch.js';
import { mountVoice, mountVoiceSettings, talkVoteKeys } from './voice_ui.js';
import { drawVotePanel } from './vote_panel.js';

const MONSTERS = [[1, 'Congar'], [2, 'Robo-47'], [3, 'Togera'], [4, 'Ultra V'], [5, 'Preytor'], [7, 'Kineticlops'], [8, 'Magmo'],
  [9, 'Raptros'], [10, 'Agamo'], [11, 'Zorgulon']];
const STAGES = [[1, 'Midtown Park'], [2, 'Gamblers Gulch'], [3, 'Rosdale Canyon'], [4, 'Metro City'], [5, 'Century Airfield'],
  [6, 'Atomic Island'], [7, 'Baytown'], [8, 'Club Caldera'], [9, 'Tsunopolis'], [10, 'UFO'], [11, 'Capitol'], [13, 'Lake Powell'],
  [14, 'Mini Baytown'], [15, 'Volcano'], [16, 'Tokyo Deathmatch']];
const MODIFIERS = ['jump', 'fast', 'turbo'];

const $ = (id) => document.getElementById(id);
const front = $('front');

// The panel covers the game stage until a game starts; the stage (status bar buttons, canvas) is inert meanwhile, so Tab starts in the panel
function leaveFront(status) {
  front.hidden = true;
  $('stage').inert = false;
  if (status) $('status').textContent = status;
}
const say = (text) => { $('frontMsg').textContent = text; $('frontMsg').className = ''; };

function remember(key, value) { try { localStorage.setItem('wotlane.' + key, value); } catch { /* private window: not kept */ } }
function recall(key, fallback) { try { return localStorage.getItem('wotlane.' + key) ?? fallback; } catch { return fallback; } }

function fill(select, items, chosen) {
  for (const [id, label] of items) select.add(new Option(label, String(id), false, String(id) === String(chosen)));
}

// the game server's WebSocket: through the page's own host (Cloudflare) or the direct hostname that skips it (web/server_path.js picks
// one per browser and falls back when the direct one does not answer); a page served from this computer can point elsewhere with
// ?server= and ?direct= (local tests)
const serverPath = new ServerPath({ location, WebSocketCtor: WebSocket, fetchFn: (url, init) => fetch(url, init), storage: safeLocalStorage() });
serverPath.ready();
const serverUrl = (path) => serverPath.url(path);
// the game's match socket (wotm_net_transport_web.cpp): its own open timeout and one retry on the other path, each try in the page log;
// a match that only opened on the proxied site leaves the direct hostname for the session, as a failed recheck does
window.wotmMatchSocket = (url) => openMatchSocket(url, { alternate: serverPath.alternate(url), log: (t) => window.wotmOut?.(t),
  onFellBack: (to) => { if (!to.startsWith(serverPath.directBase + '/')) serverPath.markFailed(); } });

function safeLocalStorage() {
  try { return localStorage; } catch { return null; }   // blocked site data
}

// the full id of this page's build (version.json's build), which diagnostics carry next to the simulation id; set by buildId()
let fullBuild;
const note = updateNote();   // this page reloaded for a game update (rejoinWorld): its join and the first screen after it say so
let pageSim = '';   // this page's simulation id (version.json's sim); set by buildId()
// the RAM the HELLO says (lobby.js helloRam): 128 when the page has the 128 MB build for big-map stages and the device may load it;
// set by buildId()
let pageRam = 0;

async function buildId() {
  try {
    const r = await fetch('version.json', { cache: 'no-store' });
    // the simulation id: builds that compute alike share a lobby (tools/build_id.py); a version.json without one (an older page's,
    // from a cache) gives its full id, which no other build shares
    const v = await r.json();
    fullBuild = v.build || undefined;
    pageSim = v.sim || '';
    settleWorldBuildReload(tabStorage(), pageSim);   // a reload for an update that took ends its guard
    pageRam = helloRam(v, window);
    window.wotmBigMapBlock = bigMapWording(v, window);   // why it can't play a big map, for the big-map refusal's wording (messages.js)
    return v.sim || v.build || 'sem-buildid';
  } catch {
    return 'sem-buildid';   // the sentinel netBuildId uses when it has none (wotm_sync.inc)
  }
}


let lobby = null;
let voiceUi = null;   // the voice chat controls of the lobby this page is in (web/voice_ui.js)
let entering = false;   // a connection to a lobby is being made: Single player, Host and Join stay off until it ends
let owner = false;
let myName = '';
let members = { owner: '', members: [] };
let pings = {};
let healths = {};   // each member's device health (HEALTH), by name
let myMonster = 0;   // the monster the server last accepted
let inWorld = false;   // the lobby this page is in is the global world: no code, owner or settings, a countdown instead
let lastWorld = null;   // the newest WORLD line, which can arrive before the card is up
let spectating = false;   // this page watches the world's fight rather than fighting (WATCH; docs/ONLINE.md "Watching a fight")

// the owner picks the stage, wins and modifiers and starts; a guest sees them. The server hands the lobby on when the owner leaves
function setOwner(isOwner) {
  owner = isOwner;
  $('ownerOnly').hidden = !isOwner;
  $('start').hidden = !isOwner;
  $('guestSettings').hidden = isOwner;
  showMemberList();   // the owner's buttons come and go with the role
}

// `rematch`: this player came back to the lobby after its match (quick rematch); Start reads Rematch
function showLobby(code, isOwner, rematch = false) {
  setOwner(isOwner);
  $('choose').hidden = true;
  $('inLobby').hidden = false;
  $('chat').hidden = false;
  $('code').textContent = code;
  $('start').textContent = rematch ? 'Rematch' : 'Start';
  if (rematch) say(isOwner ? 'Back in the lobby. Press Rematch when everyone is back.' : 'Back in the lobby. Waiting for the owner to start the rematch.');
  else say(isOwner ? 'Send the code to your friends. Start when everyone is in.' : 'Waiting for the owner to start.');
}

// the world's Enable bots / Disable bots and Start now buttons: shown only to the first waiting fighter during an unlocked countdown
let worldBotsUi = null, worldStartUi = null;
function syncWorldBots(w = lastWorld) {
  const state = { myName, firstFighter: members.members[0]?.name ?? '', watching: spectating };
  worldBotsUi?.sync(w, state);
  worldStartUi?.sync(w, state);
}

// The waiting card of the global world: the lobby's members and Leave, with the countdown in the message line instead of a code,
// owner controls, settings, invite and chat (the world has none of them)
function showWorldCard() {
  inWorld = true;
  setOwner(false);
  $('choose').hidden = true;
  $('inLobby').hidden = false;
  $('chat').hidden = true;
  $('codeLabel').textContent = 'Global world';
  $('code').textContent = cityName(lobby?.settings?.stage ?? lastWorld?.stage ?? '9');
  $('copyInvite').hidden = true;
  $('guestSettings').hidden = true;
  $('start').hidden = true;
  $('playInstead').hidden = !spectating;   // a watcher of a waiting world can take a seat before the fight starts
  syncWorldBots(lastWorld);
  showFreeSpecies();
  say(note.card(lastWorld ? worldStatusLine(lastWorld, { watching: spectating }) : spectating ? 'Waiting for the fight to start. You are watching.' : 'Waiting for the fight to start.'));
}

// The vote on the next city, over the game while the server says it is open: one button per city with its votes and the key that votes
// for it, the one this player picked marked; a press or its key sends the vote (the server takes it again to move it). The game holds
// the mouse during the fight, so the keys are the usual way: they are taken before the game's own key handlers see them (the game
// never gets the press, so it is no input and no desync), and the line says that Esc frees the mouse for a click
let myVote = null;
let newestWorld = null;   // the newest WORLD line: a press shows its vote on this, not on the line the buttons were built from
let shownVote = null;   // the view the panel shows (the keys listen to it)
let voteUsedKeys = null;   // the keys the player's buttons take (settings.ini, read once; the defaults until then and if the read fails) and voice chat's talk key: the vote keys avoid them
let voteKeysRead = null;
let voteClient = null;   // the lobby connection whose vote is shown (the keys vote on it)
function showVote(w, client) {
  newestWorld = w;
  voteClient = client;
  if (w?.vote && !voteKeysRead) {
    voteKeysRead = navigator.storage?.getDirectory?.().then(readSettings).then((text) => {
      voteUsedKeys = [...boundKeys(text, globalThis.CONTROLS), ...talkVoteKeys(safeLocalStorage())];
      if (newestWorld) drawVote(voteView(newestWorld, myVote, voteUsedKeys), client);
    }).catch(() => {}) ?? Promise.resolve();
    voteUsedKeys ??= [...boundKeys('', globalThis.CONTROLS), ...talkVoteKeys(safeLocalStorage())];
  }
  drawVote(spectating ? null : voteView(w, myVote, voteUsedKeys), client);   // watchers don't vote
}

function castVote(c, client) {
  const before = myVote;
  myVote = c.stage;
  client.vote(c.stage);
  drawVote(voteView(withVote(newestWorld, before, c.stage), myVote, voteUsedKeys), client);
}

// a vote key going down or up never reaches the game; the press (not a held key's repeat) votes
function installVoteKeys() {
  const swallow = (e) => {
    const c = $('vote').hidden || !voteClient ? null : voteKeyChoice(shownVote, e);
    if (!c) return;
    e.preventDefault();
    e.stopImmediatePropagation();
    if (e.type === 'keydown' && !e.repeat) castVote(c, voteClient);
  };
  window.addEventListener('keydown', swallow, true);
  window.addEventListener('keyup', swallow, true);
}
installVoteKeys();

function drawVote(view, client) {
  shownVote = view;
  if (!view) myVote = null;   // the next fight's vote starts empty
  drawVotePanel(document, view, (c, e) => {
    castVote(c, client);
    if (e.detail > 0) document.getElementById('canvas')?.focus();
  });
}

// the fight is over and the world moves to the next city: this page keeps who it is and reloads, and the reloaded page joins the world
// again by itself (rejoinWorld)
let leavingForNextCity = false;   // the lobby's line and the match's refusal both say it: the page leaves once
function leaveForNextCity(w) {
  if (leavingForNextCity) return;
  leavingForNextCity = true;
  storeWorldRejoin(tabStorage(), { name: myName, monster: myMonster, watch: spectating }, Date.now());
  say(worldStatusLine(w));
  const reload = window.wotmReloadWhenDone ?? ((work, o) => Promise.resolve(work).then(() => location.reload()));
  reload(new Promise((r) => setTimeout(r, 1200)), { ms: 3000 });
}

// the match connection's refusal ("world-rotating next=<city>") reaches the page through boot.js, sometimes before the lobby's WORLD line
window.wotmCityName = cityName;
window.wotmWorldRotated = (next, joiner = null) => leaveForNextCity({ rotating: true, next, stage: null, joiner });

// the server took this member out of a world fight for falling behind its clock, or the drop-in could not catch up: the page rejoins the
// running fight once a minute (it reloads, and the reloaded page joins by itself as after a rotation). The status line, or null when the
// match stopped for another reason
window.wotmWorldFellBehind = (text) => {
  if (!inWorld) return null;
  const r = fellBehind(tabStorage(), text, Date.now());
  if (r?.rejoin && !leavingForNextCity) {
    leavingForNextCity = true;
    storeWorldRejoin(tabStorage(), { name: myName, monster: myMonster, watch: spectating }, Date.now());
    const reload = window.wotmReloadWhenDone ?? ((work, o) => Promise.resolve(work).then(() => location.reload()));
    reload(new Promise((res) => setTimeout(res, 1200)), { ms: 3000 });
  }
  return r?.line ?? null;
};

// a world fight refused this page because its mods differ, and the site has a newer page of the same simulation id (a deploy that
// changed only the mods, like the big-map trial's rollback): the page remembers its seat and moves there, where it rejoins by itself
// as after a rotation (builds.js newerPageUrl). The stall keeps the refusal's own text unless the move happens: then it says so
window.wotmWorldNewerPage = (text) => {
  if (!inWorld || leavingForNextCity || !pageSim || !/the mods \(creations\) differ/.test(text)) return null;
  leavingForNextCity = true;
  fetch(`${siteRoot(location.pathname)}b/index.json`, { cache: 'no-store' }).then((r) => (r.ok ? r.json() : null)).then((index) => {
    const url = newerPageUrl(text, pageSim, index, location);
    if (!url) { leavingForNextCity = false; return; }
    storeWorldRejoin(tabStorage(), { name: myName, monster: myMonster, watch: spectating }, Date.now());
    const line = document.getElementById('stallText');
    if (line) line.textContent = 'The game was updated: opening the new version. Rejoining the world.';
    location.replace(url);
  }).catch(() => { leavingForNextCity = false; });
  return null;
};

// the reloaded page of a player the rotation moved: the same name and monster in the world again (a watcher as a watcher); the world is
// still emptying for a moment, so a refusal is tried again a few times
let rejoinAttempt = 0;   // a click of the player's own (byHand) moves it on: the automatic rejoin of an earlier number stops
// a choice of the player's own (a Join or Watch click, a typed WRLD code, a private lobby): the automatic rejoin tries no more, even
// when the choice fails, and the choice's lines carry no update note
function endRejoin() { rejoinAttempt++; note.end(); }
const byHand = (choose) => () => { endRejoin(); return choose(); };
async function rejoinWorld(who) {
  const attempt = ++rejoinAttempt;
  for (let tries = 1; ; tries++) {
    if (attempt !== rejoinAttempt || front.hidden || lobby || entering) return note.end();   // the player has chosen something else
    if (tries === 1) {
      $('name').value = who.name;
      $('monster').value = who.monster;
      if (who.updated) note.begin();
    }
    if (await (who.watch ? watchWorld() : joinWorld())) return;   // the waiting card (note.card) or the fight's start shows the note
    if (!retryWorldJoin({ frontHidden: front.hidden, inLobby: !!lobby, entering, tries, error: lastEnterError })) return note.end();   // no retry
    await new Promise((r) => setTimeout(r, 1500));   // a choice made meanwhile ends it at the loop's top
  }
}

// the world is one lobby that every page shares: leaving the card puts the Host and Join panel back as it was
function resetWorldCard() {
  note.cardGone();   // the card's update note goes with the card
  inWorld = false;
  lastWorld = null;
  spectating = false;
  $('playInstead').hidden = true;
  $('worldBots').hidden = true;
  $('worldStartNow').hidden = true;
  $('watchers').hidden = true;
  $('codeLabel').textContent = 'Lobby code';
  $('copyInvite').hidden = false;
  for (const o of $('monster').options) o.disabled = false;
}

// up to four players may play the same species in the world (one per stock costume): full ones are greyed out in the picker
function showFreeSpecies() {
  const taken = takenSpecies(members, myName);
  for (const o of $('monster').options) o.disabled = taken.has(Number(o.value));
}

// the owner's stage, wins and modifier controls show the lobby's settings
function showLobbySettings(s) {
  if (s.stage !== undefined) $('lobbyStage').value = s.stage;
  if (s.wins !== undefined) $('wins').value = s.wins;
  for (const mod of MODIFIERS) $('mod_' + mod).checked = (s.mods || '').split(',').includes(mod);
  $('lobbyVoice').checked = !s.voiceOff;
}
function showMembers(m) {
  if (lobby && !$('inLobby').hidden && m.owner !== myName && owner) {
    setOwner(false);
    say(`${m.owner} is the owner now.`);
  }
  if (lobby && !$('inLobby').hidden && m.owner === myName && !owner) {
    showLobbySettings(lobby.settings);   // the controls start from what the lobby has
    setOwner(true);
    say('You are the owner now. Start when everyone is in.');
  }
  members = m;
  showMemberList();
  $('watchers').hidden = !m.watching?.length;   // the lobby's watchers (members with no seat), listed apart
  $('watchers').textContent = m.watching?.length ? `Watching: ${m.watching.join(', ')}` : '';
  if (inWorld) {
    showFreeSpecies();
    syncWorldBots();
  }
  warmLobbyMatch(lobby?.settings?.stage);
}

// the disc chunks of the match this lobby would start (web/match_prefetch.js) come down while everyone waits, so no player's fight
// load waits on the network at the start; a world countdown with bots on (and not locked off) warms the bot seats' monsters too, up to
// the world's seats (a wrong guess costs only chunks: the MATCH line's list is what the game loads)
function warmLobbyMatch(stage) {
  const w = inWorld ? lastWorld : null;
  const bots = w && !w.fighting && !w.rotating && w.bots && !w.botsLocked ? w.max : 0;
  if (stage !== undefined) window.wotmMatchPrefetch?.warmer.want(stage, members.members, undefined, { bots });
}

// the lobby's chat: the last CHAT_LINES lines, the newest in view
const CHAT_LINES = 50;
function showChat({ name, text }) {
  const log = $('chatLog');
  const li = document.createElement('li');
  li.textContent = `${name}: ${text}`;
  log.append(li);
  while (log.children.length > CHAT_LINES) log.firstChild.remove();
  log.scrollTop = log.scrollHeight;
}

function sendChat() {
  const text = $('chatText').value.trim();
  if (!text || !lobby) return;
  lobby.chat(text);
  $('chatText').value = '';
}

// A button that asks once more before it acts: the first click turns it into "Sure?" for a few seconds
// (the member rows are rebuilt when the list changes, so the armed button is kept by `key`, not by the element)
let armed = { key: '', timer: 0 };
function confirmButton(key, label, act) {
  const button = document.createElement('button');
  const show = () => { button.textContent = armed.key === key ? 'Sure?' : label; };
  show();
  button.addEventListener('click', () => {
    clearTimeout(armed.timer);
    if (armed.key === key) {
      armed = { key: '', timer: 0 };
      show();
      return act();
    }
    armed = { key, timer: setTimeout(() => { armed = { key: '', timer: 0 }; for (const b of document.querySelectorAll('#members button')) b.dispatchEvent(new Event('disarm')); }, 3000) };
    show();
  });
  button.addEventListener('disarm', show);
  return button;
}

// the owner's controls on another member's row: hand the lobby over, or remove them (they can't join it again for a minute)
function ownerControls(name) {
  const handOver = confirmButton('owner ' + name, 'Make owner', () => lobby?.handOver(name).catch((e) => say(friendlyError(e.message))));
  const remove = confirmButton('kick ' + name, 'Remove', () => lobby?.kick(name).catch((e) => say(friendlyError(e.message))));
  return [handOver, remove];
}

// The member rows are built when the members change; each member's ping (PINGS, every second while the lobby waits) and device health
// (HEALTH) then change the chips in place, so a button is never replaced under a click
function showMemberList() {
  $('members').replaceChildren(...members.members.map((p) => {
    const li = document.createElement('li');
    li.dataset.name = p.name;
    const monster = MONSTERS.find(([id]) => id === p.monster);
    const skin = p.skin ? `, skin ${p.skin}` : '';
    const who = Object.assign(document.createElement('span'), { className: 'who' });
    who.textContent = `${p.name} (${monster ? monster[1] : 'monster ' + p.monster}${skin})${p.name === members.owner ? ', owner' : ''}`;
    const chips = ['ping', 'device'].map((kind) => Object.assign(document.createElement('span'), { className: `chip ${kind}` }));
    li.append(who, ...chips, ...(voiceUi?.memberControls(p.name) ?? []), ...(owner && p.name !== myName ? ownerControls(p.name) : []));
    return li;
  }));
  showMemberStatus();
}

function showMemberStatus() {
  const names = members.members.map((p) => p.name);
  for (const li of $('members').children) {
    const status = memberStatus(li.dataset.name, pings, healths);
    for (const kind of ['ping', 'device']) {
      const chip = li.querySelector('.' + kind);
      chip.textContent = status[kind].text;
      chip.className = `chip ${kind} ${status[kind].level}`;
    }
  }
  $('lobbyWarnings').replaceChildren(...lobbyWarnings(names, pings, healths, { world: inWorld, canDisableBots: inWorld && !$('worldBots').hidden && lastWorld?.bots !== false }).map((text) => Object.assign(document.createElement('li'), { textContent: text })));
}

// Diagnostics: while a match runs, the lobby connection (which stays open) carries a DIAG report every 5 s and a last one when the match
// ends (web/diag.js). It reads counters; it never touches the game. The audio watch is installed at load, before the game makes its
// audio context
const audioWatch = installAudioWatch(window);
// the page's master volume (web/volume.js): on every audio context the page makes, and the boot movies; remembered in this browser
const volume = installMasterVolume(window, { level: recall(VOLUME_KEY, DEFAULT_LEVEL), media: [$('movieVideo')] });
volume.onChange((level) => {   // the slider that was not moved follows (the Settings slider saves its own value, settings_ui.js)
  for (const input of [$('volume'), $('opt_VOLUME')]) if (input && Number(input.value) !== level) input.value = String(level);
  const out = $('opt_VOLUME')?.nextElementSibling;
  if (out) out.textContent = level + '%';
});
window.wotmVolume = volume;   // read by tools/browser_mp_test/page_ux.mjs
$('volume').value = String(volume.level);
$('volume').addEventListener('input', () => { volume.set($('volume').value); remember(VOLUME_KEY, String(volume.level)); });
const LAST_DIAG = 'wotlane.lastdiag';
let diagReporter = null;

// runs fn as a new task on this thread (a MessageChannel message: no timer clamping), for the diag's task lag
const taskChannel = new MessageChannel();
const taskQueue = [];
taskChannel.port1.onmessage = () => taskQueue.shift()?.();
function postTask(fn) {
  taskQueue.push(fn);
  taskChannel.port2.postMessage(0);
}

function startDiag(client, socket, match, build) {
  // each window also tells this browser whether its device holds 60 game frames a second (web/rate.js: if not, its next matches ask
  // for 30 Hz)
  const rate = new RateMemory({ get: (k) => localStorage.getItem(k), set: (k, v) => localStorage.setItem(k, v) });
  diagReporter = new DiagReporter({
    send: (line) => { try { client.diag(line); } catch { /* the connection is gone: the report is lost, the match goes on */ } },
    base: [['build', build], ...(fullBuild ? [['full', fullBuild]] : []), ['lobby', match.lobby], ['name', myName], ['hz', 60 / Number(match.step)], ['players', match.players], ['path', serverPath.hello().path]],
    now: () => performance.now(),
    setTimer: (fn, ms) => setInterval(fn, ms),
    clearTimer: (id) => clearInterval(id),
    store: { set: (v) => {
      rate.add(v.fields);
      try { sessionStorage.setItem(LAST_DIAG, JSON.stringify(v)); } catch { /* private window: not kept */ }
    } },
    frames: new FrameWatch({ raf: (cb) => requestAnimationFrame(cb), doc: document }),
    longTasks: new LongTaskWatch(window.PerformanceObserver),
    audio: audioWatch,
    game: () => readGame(window),
    device: () => deviceFields(window),
    isHidden: () => document.hidden,
    hasFocus: () => document.hasFocus(),
    lag: new TaskLagWatch({ now: () => performance.now(), post: postTask }),
    timerLag: new TaskLagWatch({ now: () => performance.now(), post: (fn) => setTimeout(fn, 0) }),
    latency: latencySource(window),
    disc: new DiscWatch(typeof BroadcastChannel === 'function' ? new BroadcastChannel('wotlane-disc') : null),
    pressure: new PressureWatch(window.PressureObserver),
  });
  diagReporter.begin();
  // the last report goes out as the match ends: boot.js calls this before it reloads the page (the game quit, or Leave the match)
  window.wotmDiagFinish = async () => {
    try {
      diagReporter?.finish();
      await flushSocket(socket);
    } catch { /* a report that can't be sent is not worth holding the page */ }
  };
  window.addEventListener('pagehide', () => diagReporter?.finish());
}

function lastDiag() {
  try { return JSON.parse(sessionStorage.getItem(LAST_DIAG)); } catch { return null; }
}

// the hand-sent report: the last match's numbers, this device, the lobby and the name, and the player's note
async function sendReport(note) {
  const build = await buildId();
  const line = diagLine(reportFields({ saved: lastDiag(), device: deviceFields(window), lobby: lobby?.code ?? '', name: cleanName($('name').value), build, full: fullBuild }), note);
  return deliverReport({
    line, lobby,
    connect: () => openLobbyClient(build),
  });
}

// the light drawing settings for an online match (settings.js lightMatchDrawing) on a phone or a device measured too slow for its
// matches (lobby.js halfRateDevice); nothing on another computer, or when the file can't be read
async function lightDrawing() {
  if (!halfRateDevice(window)) return {};
  try {
    return lightMatchDrawing(await readSettings(await navigator.storage.getDirectory()));
  } catch {
    return {};
  }
}

// a lobby connection on the settled path (web/server_path.js openLobby: a direct one that is lost or silent before the welcome is tried again once on
// the proxied site); `setup` gets the client before it is welcomed, so its handlers are in place for the first line
function openLobbyClient(build, options = {}, setup = () => {}) {
  return openLobby(serverPath, (url, hello) => {
    const client = new LobbyClient(new WebSocket(url), build, { ram: pageRam, ...options, ...hello });
    setup(client);
    return client;
  }, '/lobby');
}

async function connect(build) {
  const state = { welcomed: false };   // a connection lost before the welcome is the caller's to retry or report
  const client = await openLobbyClient(build, { halfRate: halfRateDevice(window), thin: thinSpectator(location.search), promote: streamFirst(location.search), repair: repairCapable(location.search) }, (c) => wireLobby(c, build, state));
  state.welcomed = true;
  return client;
}

function wireLobby(client, build, state) {
  client.onMembers = showMembers;
  client.onChat = showChat;
  client.onPings = (p) => { pings = p; showMemberStatus(); };
  client.onHealth = (h) => { healths = h; showMemberStatus(); };
  client.onWorld = (w) => {
    lastWorld = w;
    if (inWorld) {
      say(note.card(worldStatusLine(w, { watching: spectating })));
      if (w.stage) $('code').textContent = cityName(w.stage);
      syncWorldBots(w);
      warmLobbyMatch(lobby?.settings?.stage);   // bots turned on or off
    }
    showVote(w, client);
    if (w.rotating) leaveForNextCity(w);
  };
  client.onToken = ({ code, token }) => { if (code !== WORLD_CODE) storeRejoin(tabStorage(), code, token, Date.now(), { name: myName, monster: myMonster }); };
  client.onKicked = ({ seconds }) => backToChoice(`The owner removed you from the lobby. You can join it again in ${seconds} seconds.`);
  client.onIdle = ({ minutes }) => backToChoice(`You were away for ${minutes} minutes, so you left the world. Join or watch again any time.`);
  client.onSettings = (s) => {
    // a saved map shows by its name when this browser has it (Your creations), else by its id
    const stage = [...$('lobbyStage').options].find((o) => o.value === s.stage);
    $('guestSettings').textContent = `Stage: ${stage ? stage.text : s.stage}, wins: ${s.wins === '0' ? 'endless' : s.wins}` +
      (s.mods ? `, modifiers: ${s.mods}` : '') + (s.voiceOff ? ', voice chat off' : '');
    voiceUi?.setLobbyVoice(!s.voiceOff);
    warmLobbyMatch(s.stage);
  };
  client.onError = (text) => {
    if (/^(no vote is open|that city is not a choice)/.test(text)) myVote = null;   // the vote was not taken: the next WORLD line shows it as it stands
    say(friendlyError(text));
  };
  client.onClose = ({ code, clean }) => {
    window.wotmOut?.(`[lobby] the lobby connection closed: code ${code}${clean ? '' : ', not clean'}`);
    if (state.welcomed && !front.hidden) say('Lost the connection to the game server. Reload the page to try again.');
  };
  client.onMatch = async (match) => {
    if (lobby !== client) return;   // this page left that lobby (Play instead) as its fight began: it plays the world it joined instead
    if (phoneOwnGameOnBigMap(match, window))   // a phone let onto a big map (WOTM_BIGMAP_PHONE) only draws the stream, never its own game
      return backToChoice(friendlyError(`bigmap-ram ${match.lobby === WORLD_CODE ? `this world's city, stage ${match.stage}, is` : `stage ${match.stage} is`} a big map`));
    if (client.code !== WORLD_CODE) try { sessionStorage.setItem('wotlane.lobby', client.code); } catch { /* private window: not kept */ }
    const watch = match.watch === '1';   // this page watches: the game gets WOTM_NETWATCH (matchEnv) and follows seat `you` first
    leaveFront(note.shown(watch ? 'Watching the fight...' : 'Starting match...'));
    await settingsSaved();   // a change made a moment ago is in the file before the game reads it
    await serverPath.recheck();   // the direct hostname still answers on /match, or the match goes the proxied way (and its diagnostics say so)
    startDiag(client, client.socket, match, build);
    const you = Number(match.you);
    const otherNames = (match.names ?? '').split(',').filter((n, i) => n && i !== you);
    const names = (match.names ?? '').split(',');
    const hold = mountHold({ doc: document, names, you });
    voiceUi?.setMatch(names, you);   // proximity from the fight's positions (seat i is monster slot i)
    client.onHold = (h) => hold.show(h);
    const closedBefore = client.onClose;
    client.onClose = (closed) => { hold.show(null); closedBefore?.(closed); };
    window.wotmStart({ ...matchEnv(match, serverUrl('/match'), { demote: streamFirst(location.search), repair: repairCapable(location.search) }), ...(await lightDrawing()), ...deviceRollback(window, match) }, build,
      { otherNames, world: match.lobby === WORLD_CODE, names, you, watch });
  };
}

// the open lobbies on the front panel: one connection that asks the server's LIST every few seconds while the panel is showing the
// Host/Join choice (not in a lobby, not while the tab is hidden)
const LIST_EVERY_MS = 5000;
let watcher = null;
let watchTimer = 0;
let watching = 0;
let refreshingFor = 0;

// the Join global world and Watch buttons and the line under them, from the world's entry in the list (hidden where the server has no
// world; Watch only where the server knows watching, WIRE_WATCH)
const worldOn = worldEnabled(location.search, localStorage);   // on for everyone; ?world=0 hides the button (kept), ?world=1 shows it again
function showWorldButton(lobbies) {
  const world = worldSummary(lobbies, { canWatch: (watcher?.serverWire ?? 0) >= WIRE_WATCH });
  $('joinWorld').hidden = !worldOn || !world.available;
  $('watchWorld').hidden = !worldOn || !world.watchable;
  $('worldStatus').hidden = !worldOn || !world.available;
  $('worldStatus').textContent = world.text;   // a click stays possible while the world is full: the server's answer says why it can't take you
}

function showLobbyList(lobbies) {
  $('lobbyList').inert = false;
  showWorldButton(lobbies);
  if (worldOnBigMap(lobbies)) window.wotmWarmBigMap?.();   // the world plays a big map this page can: its 128 MB wasm comes down now (boot.js)
  const rows = withoutWorld(lobbies).map((l) => {
    const { text, joinable } = lobbyRow(l);
    const li = document.createElement('li');
    const label = document.createElement('span');
    label.textContent = text;
    const button = document.createElement('button');
    button.textContent = 'Join';
    button.disabled = !joinable || $('host').disabled;
    button.addEventListener('click', () => { $('joinCode').value = l.code; hostOrJoin(true); });
    li.append(label, button);
    return li;
  });
  if (!rows.length) rows.push(Object.assign(document.createElement('li'), { textContent: 'No open lobbies. Host one and send the invite link.' }));
  $('lobbies').replaceChildren(...rows);
}

// `watching` counts the starts and stops of the watching: a refresh that began before the latest stop or start does nothing with its answer
async function refreshLobbies() {
  const mine = watching;
  if (refreshingFor === mine) return;   // one LIST at a time
  refreshingFor = mine;
  let client = null;
  try {
    if (!watcher) {
      const build = await buildId();   // before the socket exists: one that opens meanwhile would be missed by the client's onopen
      client = await openLobbyClient(build, {}, (c) => { c.onClose = () => { if (watcher === c) watcher = null; }; });
      if (mine !== watching) return client.close();   // the panel moved on while it connected
      watcher = client;
    }
    const lobbies = await watcher.list();
    if (mine === watching) showLobbyList(lobbies);
  } catch {   // the server is out of reach or refused this build: the list says so in the room it had, Host and Join still show why
    if (mine !== watching) return;
    (client ?? watcher)?.close();
    watcher = null;
    $('lobbies').replaceChildren(Object.assign(document.createElement('li'), { textContent: 'The list of open lobbies is not available right now.' }));
    $('lobbyList').inert = false;   // Refresh works again
  } finally {
    if (refreshingFor === mine) refreshingFor = 0;
  }
}

function startWatchingLobbies() {
  cancelWatching();
  $('lobbyList').inert = false;
  watching++;
  const tick = () => { if (!document.hidden) refreshLobbies(); };
  tick();
  watchTimer = setInterval(tick, LIST_EVERY_MS);
}

function cancelWatching() {
  watching++;
  clearInterval(watchTimer);
  watchTimer = 0;
  watcher?.close();
  watcher = null;
}

function stopWatchingLobbies() {
  cancelWatching();
  $('lobbyList').inert = true;   // no Join while a join is under way; the list keeps its room
}

async function hostOrJoin(join) {
  if (entering) return;
  endRejoin();   // a choice of the player's own, even one refused below (a bad code, no name): the automatic world rejoin stops
  const name = cleanName($('name').value);
  if (!name) return askForName($('name'), say);
  const monster = $('monster').value;   // "<monster>" or "<monster>:<skin id>"
  remember('name', name);
  myName = name;
  myMonster = monster;
  remember('monster', monster);
  const code = $('joinCode').value.trim().toUpperCase();
  if (join && code === WORLD_CODE) return byHand(joinWorld)();
  if (join && !/^[A-Z2-9]{4}$/.test(code)) return say('The code has 4 characters (letters and digits).');
  say(join ? 'Joining' : 'Creating a lobby');
  const saved = join ? peekRejoin(tabStorage(), Date.now()) : null;
  const useSaved = !!(saved && saved.code === code && saved.name === name);
  let rejoined = false;
  const entered = await enterLobby(async (l) => {
    if (!join) return { code: await l.create(name, monster), isOwner: true };
    if (useSaved) {
      myMonster = saved.monster;   // server restores the ghost's pick; onToken records it until a change succeeds
      try {
        const backCode = await l.rejoin(saved.code, saved.token);
        rejoined = true;
        if (monster !== saved.monster) {
          await l.monster(monster).then(() => { myMonster = monster; }, () => { $('monster').value = String(saved.monster); });
        }
        return { code: backCode, isOwner: members.owner === myName };
      } catch (e) {
        if (!isRejoinTokenError(e?.message)) {
          if (/the lobby is gone/i.test(e?.message ?? '')) clearRejoin(tabStorage());
          throw e;
        }
        clearRejoin(tabStorage());   // expired, kicked, or already used: fall back to a plain JOIN
        myMonster = monster;
      }
    }
    return { code: await l.join(code, name, monster), isOwner: false };
  }, false, join ? code : '');
  if (entered && !join) await sendSettings();
  if (entered && rejoined && owner) showLobbySettings(lobby.settings);
}

// Join global world: the world is a lobby with a fixed code that nobody owns; the card replaces the lobby view until the fight starts
async function joinWorld() {
  if (entering) return;
  const name = cleanName($('name').value);
  if (!name) return askForName($('name'), say);
  const monster = $('monster').value;
  if (monster.includes(':')) return say('The world has the stock monsters only. Pick one of the ten.');
  remember('name', name);
  myName = name;
  myMonster = monster;
  remember('monster', monster);
  clearRejoin(tabStorage());   // the world keeps no place for a page that goes away
  say(note.joining('Joining the world'));
  return enterLobby(async (l) => ({ code: await l.joinWorld(name, monster), isOwner: false }), false, '', true);
}

// Watch: the world's fight from a seat's point of view, with no seat of its own (a fight in progress is watched from its current
// state, a waiting world from its first frame); the card shows the countdown as for a player, with Play instead
async function watchWorld() {
  if (entering) return;
  const name = cleanName($('name').value);
  if (!name) return askForName($('name'), say);
  remember('name', name);
  myName = name;
  myMonster = $('monster').value;   // kept for Play instead and the rejoin after a rotation
  clearRejoin(tabStorage());
  say(note.joining('Joining the world as a watcher'));
  return enterLobby(async (l) => {
    spectating = true;
    return { code: await l.watchWorld(name), isOwner: false };
  }, false, '', true);
}

// a watcher of the waiting world takes a seat instead: out of the world, then in as a player with the picked monster
async function playInstead() {
  const leaving = lobby;
  lobby = null;
  try { await Promise.race([leaving?.leave(), new Promise((r) => setTimeout(r, 1000))]); } catch { /* the connection is closed next either way */ }
  leaving?.close();
  backToChoice('');
  return joinWorld();
}

// a lobby on another build (the server's "build differs from the lobby's (<simulation id>)"): when the site keeps that build
// (/b/index.json, web/builds.js), the page opens it with the lobby code, so a deploy mid-session doesn't turn its players away;
// `code`: the joined lobby's (none for a host or a rejoin: nothing to follow)
async function followLobbyBuild(message, code) {
  if (!code) return false;
  try {
    const r = await fetch(`${siteRoot(location.pathname)}b/index.json`, { cache: 'no-store' });
    if (!r.ok) return false;
    const url = lobbyBuildUrl(message, code, await r.json(), location);
    if (!url) return false;
    say('That lobby runs another version of the game: opening it...');
    location.replace(url);   // Back skips this page, whose panel stays disabled while it moves
    return true;
  } catch {
    return false;   // no index (a local server, an older site): the refusal stays on screen
  }
}

// the world refused this page's build (a tab left open across a deploy): it reloads once onto the site's current page, which joins
// or watches again by itself with the same name and monster (rejoinWorld). A second refusal for the same pair of builds (the server
// moved, the page not yet) stays on screen as the refusal's own sentence (builds.js worldBuildReload); settings and saves are untouched
function reloadForWorldBuild(message, watch) {
  if (!worldBuildReload(tabStorage(), message, pageSim)) return false;
  storeWorldRejoin(tabStorage(), { name: myName, monster: myMonster, watch, updated: true }, Date.now());
  say('The game was updated: loading the new version...');
  location.replace(currentPageUrl(location));   // Back skips this page, whose panel stays disabled while it moves
  return true;
}

// connects and runs `enter` (create, join or rejoin, resolving with the lobby's code and whether this player owns it), then shows
// the lobby; `rematch` as in showLobby; `joinCode`: the code a join asks for (a refusal for another build follows it there). False,
// with the Host/Join choice back and the server's reason on the panel, when it fails
let lastEnterError = '';   // the server's reason the last enterLobby failed (rejoinWorld decides on a retry from it)
async function enterLobby(enter, rematch = false, joinCode = '', world = false) {
  if (!world) endRejoin();   // a private lobby chosen during a world rejoin's wait
  pings = {};
  healths = {};
  $('chatLog').replaceChildren();
  stopWatchingLobbies();
  const buttons = ['joinWorld', 'watchWorld', 'single', 'host', 'join'].map($);
  lastEnterError = '';   // a refusal of an earlier try says nothing about this one
  for (const b of buttons) b.disabled = true;   // one connection per click
  entering = true;
  try {
    const build = await buildId();
    lobby = await connect(build);
    const { code, isOwner } = await enter(lobby);
    if (world) showWorldCard();
    else showLobby(code, isOwner, rematch);
    voiceUi = spectating ? null : mountVoice({ doc: document, win: window, client: lobby, me: myName, storage: safeLocalStorage(), onMembers: showMemberList });
    voiceUi?.setLobbyVoice(!lobby.settings.voiceOff);   // the SETTINGS that came with the join (a watcher has no voice)
    voiceUi?.autoStart();   // voice on by itself, asking for the microphone, unless this browser said no before (web/voice_ui.js)
    if (rematch && isOwner) showLobbySettings(lobby.settings);   // what the lobby still has, not what this page remembers
    // what the last match showed of this device, and whether it draws in software, for the other members
    const health = healthLine(rememberedHealth(localStorage), readSoftwareGl(window) === 1);
    if (health) lobby.health(health);
    lastEnterError = '';
    lobby.diag(diagLine(joinFields([['build', build], ...(fullBuild ? [['full', fullBuild]] : []), ['lobby', lobby.code], ['name', myName]],
      deviceFields(window))));
    return true;
  } catch (e) {
    const watching = spectating;   // the world's watch sets it before the server answers
    lobby?.close();
    lobby = null;
    spectating = false;
    lastEnterError = e.message;
    if (await followLobbyBuild(e.message, joinCode)) return false;   // the page leaves for the lobby's build
    if (world && !front.hidden && reloadForWorldBuild(e.message, watching)) return false;   // the page reloads for the world's build
    say(friendlyError(e.message));
    for (const b of buttons) b.disabled = false;
    startWatchingLobbies();
    return false;
  } finally {
    entering = false;
  }
}

// this tab's sessionStorage, or null where the browser refuses it
function tabStorage() {
  try { return window.sessionStorage; } catch { return null; }
}

// back from a match (the page reloads after it): this tab takes its `place` in the lobby back while the server keeps it (quick
// rematch, web/rematch.js, peekRejoin); without a place, or when the server no longer has it, the lobby's code is offered as before
async function rejoinLastLobby(place) {
  if (!place) return offerLastLobby();
  myName = place.name;   // the server gives back the name and monster this player had; this tab kept both with its token
  myMonster = place.monster;
  say('Going back to your lobby');
  let errMsg = '';
  const entered = await enterLobby(async (l) => {
    try {
      const code = await retryRejoin(() => l.rejoin(place.code, place.token), {
        onWait: () => say('Waiting for the match to finish'),
      });
      return { code, isOwner: members.owner === myName };
    } catch (e) {
      errMsg = e?.message ?? '';
      throw e;
    }
  }, true);
  if (entered) return;
  if (isInMatchError(errMsg)) {
    if (!$('joinCode').value.trim()) $('joinCode').value = place.code;
  } else if (errMsg && !/lost the connection/i.test(errMsg)) {
    clearRejoin(tabStorage());   // terminal refusal (gone, expired, kicked, full, build mismatch): do not retry this token
  }
}

async function sendSettings() {
  const mods = MODIFIERS.filter((m) => $('mod_' + m).checked).join(',');
  remember('stage', $('lobbyStage').value);
  remember('wins', $('wins').value);
  try {
    await lobby.set({ stage: $('lobbyStage').value, wins: $('wins').value, mods });
  } catch (e) {
    say(friendlyError(e.message));
  }
}

// the Host/Join choice again, with `text` on the panel: after Leave, or when the owner removed this player (the server has taken them
// out of the lobby already)
function backToChoice(text) {
  voiceUi?.destroy();
  voiceUi = null;
  lobby?.close();
  lobby = null;
  clearRejoin(tabStorage());   // a player who left has no place to come back to
  $('start').textContent = 'Start';
  members = { owner: '', members: [] };   // the next lobby's settings must not warm this one's monsters
  window.wotmMatchPrefetch?.warmer.cancel();
  $('inLobby').hidden = true;
  $('chat').hidden = true;
  $('inviteLink').hidden = true;
  $('choose').hidden = false;
  resetWorldCard();
  for (const id of ['joinWorld', 'watchWorld', 'single', 'host', 'join']) $(id).disabled = false;
  say(text);
  startWatchingLobbies();
}

// back from a match (Leave the match reloads the page): the code is offered again only while the server still holds that lobby
// (a finished match empties it and the server closes it)
async function offerLastLobby() {
  let code = null;
  try { code = sessionStorage.getItem('wotlane.lobby'); } catch { /* private window */ }
  if (!code) return;
  let probe;
  try {
    const build = await buildId();
    probe = await openLobbyClient(build);
    const notice = lastLobbyNotice(code, await probe.list());
    // the player may have started typing or clicked meanwhile: their message and code stay
    if (notice && !$('frontMsg').textContent && !$('joinCode').value) {
      $('joinCode').value = code;
      say(notice);
    }
  } catch { /* server out of reach: nothing to offer */ }
  probe?.close();
}

// an invite link (/?join=CODE): the code is filled in and, for a player whose name this browser remembers, joined at once
function acceptInvite(code) {
  if (front.hidden || lobby || $('host').disabled) return;   // the player already chose something else
  $('joinCode').value = code;
  if ($('name').value) return hostOrJoin(true);
  say(`You are invited to lobby ${code}. Type a name, then press Join.`);
  $('name').focus();
}

// the link goes to the clipboard; a page that may not use it (or a refusal) shows the link selected to copy by hand
async function copyInvite() {
  const link = inviteLink(location, $('code').textContent);
  try {
    await navigator.clipboard.writeText(link);
    say('Invite link copied. Send it to your friends.');
  } catch {
    const box = $('inviteLink');
    box.value = link;
    box.hidden = false;
    box.select();
    say('Copy the invite link below.');
  }
}

// Firefox's performance tip (web/firefox_tip.js): on the front panel only, never during a match, until this browser dismisses it
function showFirefoxTip() {
  let storage = null;
  try { storage = window.localStorage; } catch { /* storage blocked: the tip shows each visit */ }
  const ua = navigator.userAgent;
  const tip = firefoxTip({ firefox: /Firefox\//.test(ua), android: /Android/.test(ua), storage });
  $('firefoxTip').hidden = !tip;
  $('firefoxTipText').textContent = tip;
  $('firefoxTipOk').onclick = () => {
    dismissFirefoxTip(storage);
    $('firefoxTip').hidden = true;
    $('name').focus();   // the button just went away with the tip: keyboard focus goes on to the panel's first field
  };
}

function init() {
  $('frontMsg').removeAttribute('data-pending');
  say('');   // the page said Loading until now
  // a browser that can't run the game gets a plain message instead of a page that freezes
  const problem = window.wotmSupportProblem();
  if (problem) {
    say(problem);
    $('frontMsg').className = 'problem';
    $('profile').hidden = true;   // nothing here can start a game: the reason is all the panel shows
    $('choose').hidden = true;
    $('openSettings').hidden = true;
    return;
  }
  initCreations(STAGES);
  initSettings({ remember, recall, onPage: (key, value) => { if (key === VOLUME_KEY) volume.set(value); } });
  mountVoiceSettings({ doc: document, win: window, storage: safeLocalStorage(), readText: () => navigator.storage.getDirectory().then(readSettings) });
  initReport({ send: sendReport }).available(!!lastDiag());   // after a match the page has reloaded: its numbers are what the report holds
  readSoftwareGl(window);   // before any game starts: the GPU drawing defaults read it (pageenv.js, boot.js wotmStart)
  if (window.wotmDirect) {
    leaveFront('Starting...');
    buildId().then((b) => window.wotmStart(null, b));
    return;
  }
  $('name').value = recall('name', '');
  watchName($('name'));
  const note = frontNotice({ softwareGl: readSoftwareGl(window) });   // this player's own screen: the front panel carries it until they leave it
  $('deviceNote').hidden = !note;
  $('deviceNote').textContent = note;
  showFirefoxTip();
  const invited = window.inviteCode(new URLSearchParams(location.search));
  // the server keeps a place from the moment this page's lobby connection drops: that is when the rejoin's clock starts too
  window.addEventListener('pagehide', () => { if (lobby && !entering) leavingPage(tabStorage(), Date.now(), { name: myName, monster: myMonster }); });
  const place = invited ? null : peekRejoin(tabStorage(), Date.now());
  const movedWorld = invited ? null : takeWorldRejoin(tabStorage(), Date.now());
  if (invited) {   // a reload doesn't join again; the address keeps its other parts
    const rest = new URLSearchParams(location.search);
    rest.delete('join');
    history.replaceState(null, '', location.pathname + (rest.size ? '?' + rest : '') + location.hash);
    clearRejoin(tabStorage());   // the invite is the lobby this player chose
  }
  else rejoinLastLobby(place);
  fill($('monster'), MONSTERS, recall('monster', 5));
  fill($('lobbyStage'), STAGES, recall('stage', 1));
  fill($('wins'), [[0, 'Endless'], ...[1, 2, 3, 4, 5].map((n) => [n, String(n)])], recall('wins', 2));
  addLobbyChoices($('monster'), $('lobbyStage')).then(() => {   // a remembered skin or map is picked again once it is listed
    $('monster').value = myMonster || recall('monster', 5);   // a rejoined player's pick is this tab's, not the browser's last
    if (!$('monster').value) $('monster').value = '5';
    $('lobbyStage').value = recall('stage', 1);
    if (!$('lobbyStage').value) $('lobbyStage').value = '1';
    if (lobby && owner) showLobbySettings(lobby.settings);   // a rejoined owner's lobby may play a saved map, listed only now
  }).catch(() => {}).then(() => { if (invited) acceptInvite(invited); else if (movedWorld) rejoinWorld(movedWorld); });
  $('single').addEventListener('click', async () => {
    clearRejoin(tabStorage());   // leaving the online flow: do not auto-rejoin an old lobby after Single player
    stopWatchingLobbies();
    leaveFront('Starting...');
    await settingsSaved();
    // the boot movies play over the game while it loads (not awaited); in a match they never play
    playStartupMovies({ mode: recall('movies', 'skippable'), overlay: $('movie'), video: $('movieVideo'), hint: $('movieHint'), log: (t) => window.wotmLog?.push(t) });
    window.wotmStart(null, await buildId());
  });
  $('joinWorld').addEventListener('click', byHand(joinWorld));
  $('watchWorld').addEventListener('click', byHand(watchWorld));
  $('playInstead').addEventListener('click', playInstead);
  worldBotsUi = bindWorldBots({
    button: $('worldBots'),
    isActive: () => !!lobby && inWorld,
    getWorld: () => lastWorld,
    setBots: (bots) => lobby.set({ bots }),
    onError: (e) => say(friendlyError(e.message)),
  });
  worldStartUi = bindWorldStartNow({
    button: $('worldStartNow'),
    isActive: () => !!lobby && inWorld,
    getWorld: () => lastWorld,
    startNow: () => lobby.set({ start: true }),
    onError: (e) => say(friendlyError(e.message)),
  });
  $('host').addEventListener('click', () => hostOrJoin(false));
  $('join').addEventListener('click', () => hostOrJoin(true));
  $('joinCode').addEventListener('keydown', (e) => { if (isSubmitEnter(e) && !$('join').disabled) hostOrJoin(true); });
  for (const id of ['lobbyStage', 'wins', ...MODIFIERS.map((m) => 'mod_' + m)])
    $(id).addEventListener('change', () => lobby && owner && sendSettings());
  $('monster').addEventListener('change', () => {
    const picked = $('monster').value;
    remember('monster', picked);
    if (!lobby) return;
    lobby.monster(picked).then(() => { myMonster = picked; }, (e) => {
      say(friendlyError(e.message));
      $('monster').value = String(myMonster);   // the server kept the previous one
    });
  });
  $('lobbyVoice').addEventListener('change', () => lobby?.set({ voice: $('lobbyVoice').checked }).catch((e) => say(friendlyError(e.message))));
  $('copyInvite').addEventListener('click', copyInvite);
  $('chatSend').addEventListener('click', sendChat);
  $('chatText').addEventListener('keydown', (e) => { if (isSubmitEnter(e)) sendChat(); });
  $('refreshLobbies').addEventListener('click', refreshLobbies);
  if (!place) startWatchingLobbies();   // a rejoin has its own lobby; a refused one starts the watching itself
  $('start').addEventListener('click', () => lobby?.start().catch((e) => say(friendlyError(e.message))));
  $('leave').addEventListener('click', async () => {
    const leaving = lobby;
    lobby = null;   // a second click has nothing to leave
    // LEFT only comes when the server still has the player in a lobby: a second of waiting is enough
    try { await Promise.race([leaving?.leave(), new Promise((r) => setTimeout(r, 1000))]); } catch { /* the connection is closed next either way */ }
    leaving?.close();
    backToChoice('');
  });
  // the buttons work now: their handlers are attached (a rejoin under way has switched them off for itself)
  if (!entering) for (const id of ['joinWorld', 'watchWorld', 'single', 'host', 'join']) $(id).disabled = false;
  $('refreshLobbies').disabled = false;
}

try {
  init();
} catch (e) {
  say('The page did not start properly. Reload it to try again.');
  $('frontMsg').className = 'problem';
  throw e;
}

// ABOUTME: Readers of the game's page log (window.wotmLog: "<seconds>s <line>") and of wotm_server's log, for the browser multiplayer
// ABOUTME: checks: match start and stop, per-frame state hashes, frame rate, waits, round ends, pad input and DESYNC lines.

const NUMBER = (s) => Number(s);

// the line Player.pollLog puts in a player's log where its page loaded again (a reload, or the page's own after a match)
export const RELOADED = '--- page reloaded ---';

// the log since the page last loaded: the readers below then see this page's match, not an earlier one
export function sinceReload(log) {
  const at = log.lastIndexOf(RELOADED + '\n');
  return at < 0 ? log : log.slice(at + RELOADED.length + 1);
}

// whether the page has loaded again since its log began (a QUIT or Leave the match reloads it; no marker means it never did)
export const reloaded = (log) => log.includes(RELOADED + '\n');

// {player, of, delay} from "[net] start: player 2 of 4, delay 2 frames", or null before the match starts
export function netStart(log) {
  const m = /\[net\] start: player (\d+) of (\d+), delay (\d+) frames/.exec(log);
  return m ? { player: NUMBER(m[1]), of: NUMBER(m[2]), delay: NUMBER(m[3]) } : null;
}

// the reason from "[net] stopped: <reason>", or null while the match runs
export function netStopped(log) {
  const m = /\[net\] stopped: ([^\r\n]*)/.exec(log);
  return m ? m[1] : null;
}

// Map frame -> hash from the "[net] hash of frame N: <hex>" lines (the game prints one in 16 of its state hashes)
export function hashes(log) {
  const out = new Map();
  for (const m of log.matchAll(/\[net\] hash of frame (\d+): ([0-9a-f]+)/g)) out.set(NUMBER(m[1]), m[2]);
  return out;
}

// {common, mismatches}: how many frames every map has, and for each of them where the hashes differ
export function compareHashes(maps) {
  const common = [...maps[0].keys()].filter((f) => maps.every((m) => m.has(f))).sort((a, b) => a - b);
  const mismatches = [];
  for (const frame of common) {
    const all = maps.map((m) => m.get(frame));
    if (new Set(all).size > 1) mismatches.push({ frame, hashes: all });
  }
  return { common: common.length, mismatches };
}

// the game's frames per second: the slope of the hash lines' frame index against their time stamps, null with fewer than two lines
export function gameFps(log) {
  const points = [...log.matchAll(/(\d+(?:\.\d+)?)s \[net\] hash of frame (\d+):/g)].map((m) => [NUMBER(m[1]), NUMBER(m[2])]);
  if (points.length < 2) return null;
  const [t0, f0] = points[0];
  const [t1, f1] = points[points.length - 1];
  return t1 > t0 ? (f1 - f0) / (t1 - t0) : null;
}

// {frame, waits, ms} from the last "[net] frame N: W waits for the network, M ms in total", or null
export function lastWaits(log) {
  const all = [...log.matchAll(/\[net\] frame (\d+): (\d+) waits for the network, (\d+) ms in total/g)];
  if (!all.length) return null;
  const m = all[all.length - 1];
  return { frame: NUMBER(m[1]), waits: NUMBER(m[2]), ms: NUMBER(m[3]) };
}

// A drop-in joiner's page log: `restored` is the "[dropin] restored the state of frame N" line (it loaded a donor's state), `seat` the
// line that says it plays its seat with its own game, and `how` which way it got there: 'classic' (caught up hidden, then the server
// seated it: "[dropin] seat N is this player's from frame F") or 'stream-first' (drew the copy's stream first, then promoted:
// "[dropin] stream-first: promoted at frame F"). Lines without their "<seconds>s " prefix; null where the log has none
export function dropInSeat(log) {
  const line = (re) => re.exec(log)?.[0] ?? null;
  const restored = line(/\[dropin\] restored the state of frame \d+[^\n]*/);
  const classic = line(/\[dropin\] seat \d+ is this player's from frame \d+[^\n]*/);
  const stream = line(/\[dropin\] stream-first: promoted at frame \d+[^\n]*/);
  const seat = restored && (classic ?? stream);
  return { restored, seat: seat || null, how: seat ? (classic ? 'classic' : 'stream-first') : null };
}

// What took a seated drop-in joiner out of its seat afterwards, as its page log says: the match stopped for it ("[net] stopped: ..."),
// it stayed on (or went back to) the copy's stream ("staying on the stream", "server demoted seat"); null while none of that happened
export function dropInLost(log) {
  return /\[net\] stopped:[^\n]*|\[dropin\][^\n]*staying on the stream[^\n]*|\[dropin\] demotion: server demoted seat[^\n]*/.exec(log)?.[0] ?? null;
}

// whether a drop-in joiner kept its seat to the end: nothing in its log took it out (`lost`, dropInLost) and its page never loaded again
// since its join (`loadsAtJoin` and `loadsNow`, counted in the tab's sessionStorage; -1: not read). The log starts over on a reload,
// so the reload is what shows a joiner taken out before its takeover was seen
export function seatKept({ lost, loadsAtJoin, loadsNow }) {
  if (lost) return { kept: false, why: `lost its seat: ${lost}` };
  if (loadsNow < 0 || loadsAtJoin < 0) return { kept: false, why: 'its page loads could not be read' };
  if (loadsNow !== loadsAtJoin) return { kept: false, why: 'its page loaded again after its join' };
  return { kept: true, why: 'kept its seat' };
}

// whether the members of a drop-in run stayed in the fight to the end: [{name, log, loadsAtJoin, loadsNow}], the times the member's page
// had loaded when it joined and at the end (-1: not read), counted from its join as seatKept does for the joiner: the live site's entry
// page moves to b/<page id>/ before the join, which is a load too. {ok, lines}: one line per member; a member that left names the line
// of its log that says why (a stop, or its seat sent back to the copy's stream, as dropInLost reads for the joiner)
export function membersStayed(members) {
  const verdicts = members.map(({ name, log, loadsAtJoin, loadsNow }) => {
    if (!netStart(log)) return { ok: false, line: `${name} never started the fight` };
    const lost = dropInLost(log);
    if (lost !== null) return { ok: false, line: `${name} left the fight: ${lost}` };
    const { kept, why } = seatKept({ lost: null, loadsAtJoin, loadsNow });
    if (!kept) return { ok: false, line: `${name}'s ${why.replace(/^its /, '')}` };
    return { ok: true, line: `${name} stayed in the fight` };
  });
  return { ok: verdicts.every((v) => v.ok), lines: verdicts.map((v) => v.line) };
}

// whether wotm_server's log says it checked `name`'s state after its takeover ("<name>'s state matches the fight's"): the proof a
// joiner plays its seat with the room's state, which only the server can give
export function joinerChecked(serverLog, name) {
  return serverLog.includes(` ${name}'s state matches the fight's`);
}

// wotm_server's line that says the server's copy referees the world's fight: one that began with no host holds a member's state
// ("holds the fight's state: it referees from frame N"), one that began with its copy started on the host; null before either
export function copyReferees(serverLog) {
  return /^.*lobby WRLD: the server's copy (holds the fight's state: it referees from frame \d+|of the fight starts on the copy host)$/m
    .exec(serverLog)?.[0] ?? null;
}

// whether the state wotm_server sent `name` after it joined the world's fight came from the server's copy alone ("(server) sends the
// fight's state at frame N for ..."), the path a real joiner takes once the copy referees; {ok, why}
export function copyServedJoin(serverLog, name) {
  const lines = serverLog.split('\n');
  const at = lines.findIndex((l) => l.includes(`lobby WRLD: ${name} joins the fight in seat `));
  if (at < 0) return { ok: false, why: `${name} never joined the fight in the server's log` };
  // the join ends when the joiner takes its seat (classic) or runs the game itself (stream-first); the server asks other senders
  // in between when one fails, so every state sent in that span counts, and a sender that failed there fails the check
  const end = lines.findIndex((l, i) => i > at &&
    (l.includes(`lobby WRLD: ${name} takes seat `) || new RegExp(`lobby WRLD: ${name} in seat \\d+ runs the game from frame`).test(l)));
  const span = lines.slice(at + 1, end < 0 ? lines.length : end);
  const sent = span.filter((l) => /lobby WRLD: .+ sends? the fight's state at frame \d+ for \d+ joiner/.test(l));
  if (!sent.length) return { ok: false, why: `no state was sent after ${name} joined` };
  if (end < 0) return { ok: false, why: `${name} never took its seat over in the server's log` };
  for (const l of sent) {
    const donors = /lobby WRLD: (.+) sends? the fight's state/.exec(l)[1];
    if (donors !== '(server)') return { ok: false, why: `${name}'s state came from ${donors}, not the copy: ${l}` };
  }
  const failed = span.find((l) => /lobby WRLD: .+ did not send the fight's state/.test(l));
  if (failed) return { ok: false, why: `a sender failed during ${name}'s join: ${failed}` };
  return { ok: true, why: `the copy sent ${name} its state: ${sent.join(' | ')}` };
}

// the server's log from the line that lets `name` (this run's first member) into the world on; '' before that line is there
export function fromRunStart(serverLog, name) {
  const lines = serverLog.split('\n');
  const at = lines.findIndex((l) => l.includes(`lobby WRLD: ${name} joined (`));
  return at < 0 ? '' : lines.slice(at).join('\n');
}

// wotm_server's line that lets `name` into the global world (lobby WRLD) with a monster, a fighter and not a watcher; null if none
export function worldJoinLine(serverLog, name) {
  return serverLog.split('\n').find((l) => l.includes(`lobby WRLD: ${name} joined (monster `)) ?? null;
}

// The page's console errors ({text, url}, as Playwright reports them) less the one a signed-out player always gets: /api/me answers
// 401 (web/cloud_saves.js reads that as "signed out"), and every browser logs a failed resource load as a console error.
// `localSite`: the address of a dist served by tools/serve_web.py, which also lacks what the live site adds: the deploy's
// manifest.webmanifest (docs/passos/WEB.md), the accounts service (/api/config 404 reads as "no sign-in here") and a lobby on its own
// port (a page with no ?server= tries ws://<site>/lobby)
export function unexpectedConsoleErrors(entries, { localSite = '' } = {}) {
  const path = (e) => new URL(e.url, 'http://x/').pathname;
  const host = localSite ? new URL(localSite).host : null;
  const localMiss = (e) => (/status of 404\b/.test(e.text) && new URL(e.url, 'http://x/').host === host &&
    ['/manifest.webmanifest', '/api/config'].includes(path(e))) ||
    e.text.startsWith(`WebSocket connection to 'ws://${host}/lobby' failed`);
  return entries.filter((e) => !(path(e) === '/api/me' && /status of 401\b/.test(e.text)) && !(host && localMiss(e)));
}

// every "[match] round N ended" line counts one round
export function roundsEnded(log) {
  return [...log.matchAll(/\[match\] round \d+ ended/g)].length;
}

export function hasLine(log, re) {
  return re.test(log);
}

// the server's DESYNC lines
export function desyncs(serverLog) {
  return serverLog.split('\n').filter((l) => l.includes('DESYNC'));
}

// the server's lines about one lobby code
export function serverLobbyLines(serverLog, code) {
  return serverLog.split('\n').filter((l) => l.includes(`lobby ${code}:`));
}

// Map player (port + 2 * slot, from 0) -> the buttons (a scePadRead bit mask, 1 = held) it showed held at any time in a WOTM_PADLOG.
// The first data word is little endian: status and pad mode in its low half, the buttons (0 = held) in its high half, so
// "ffff7300" is no button held. Players that never held one are left out.
export function padButtons(log) {
  const held = new Map();
  for (const m of log.matchAll(/scePadRead\(port (\d+), slot (\d+),[^\n]*-> -?\d+ data ([0-9a-f]{8})/g)) {
    const buttons = ~(parseInt(m[3], 16) >>> 16) & 0xffff;
    if (!buttons) continue;
    const player = NUMBER(m[1]) + 2 * NUMBER(m[2]);
    held.set(player, (held.get(player) ?? 0) | buttons);
  }
  return held;
}

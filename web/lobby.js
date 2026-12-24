// ABOUTME: The browser version's lobby client: wotm_server's lobby lines over a WebSocket (/lobby), and the game environment for a
// ABOUTME: MATCH line (the same mapping as tools/net_lobby.py's match_env, with the match WebSocket as WOTM_NET).

import { rememberedSlow } from './rate.js';
import { siteRoot } from './builds.js';
import { parseHold } from './hold_note.js';
import { readSoftwareGl } from './diag.js';

export const PROTOCOL = 5;   // native/net/wotm_net_proto.hpp kProtocol (5: map ids as the stage, <monster>:<skin> members)
// the additive wire level this page knows (kWire, docs/ONLINE.md "Wire versions"): the server sends it nothing newer
export const WIRE = 16;
export const WIRE_WATCH = 5;   // the level that added watching (WATCH; kWireWatch): a server below it has no Watch button
export const WORLD_CODE = 'WRLD';   // kWorldCode in wotm_net_proto.hpp

// one lobby line: the command, its words, and its key=value words as fields (MATCH, SETTINGS); `rest` is everything after the command
export function parseLine(line) {
  const text = String(line).replace(/\r?\n?$/, '');
  const space = text.indexOf(' ');
  const cmd = space < 0 ? text : text.slice(0, space);
  const rest = space < 0 ? '' : text.slice(space + 1);
  const words = rest ? rest.split(' ') : [];
  const fields = {};
  for (const w of words) {
    const eq = w.indexOf('=');
    if (eq > 0) fields[w.slice(0, eq)] = w.slice(eq + 1);
  }
  return { cmd, rest, words, fields };
}

// MEMBERS <code> <owner or -> <name:monster[:skin],... or -> [watching=<names>] (names have no ':'); the watchers (wire level 5) are
// members with no seat, listed apart
export function parseMembers(parsed) {
  const [code = '', owner = '-', list = '-'] = parsed.words;
  const members = list === '-' ? [] : list.split(',').map((m) => {
    const [name, monster, skin = ''] = m.split(':');
    return { name, monster: Number(monster), skin };
  });
  const watching = (parsed.fields.watching ?? '').split(',').filter(Boolean);
  return { code, owner: owner === '-' ? '' : owner, members, watching };
}

// the game's environment for a MATCH line's fields; `matchUrl` is the match WebSocket (wss://<host>/match)
export function matchEnv(match, matchUrl, { demote = false, repair = false } = {}) {
  const you = Number(match.you);
  return {
    WOTM_NET: matchUrl,
    WOTM_NETTOKEN: match.token,
    WOTM_NETNAME: match.names.split(',')[you],
    WOTM_MATCH: `${match.monsters},${match.stage}`,
    WOTM_PLAYERS: String(Number(match.players)),
    WOTM_FIXEDSTEP: match.step,
    WOTM_SEED: match.seed,
    WOTM_KILLTARGET: match.wins ?? '0',
    WOTM_MODIFIERS: match.mods ?? '',
    WOTM_LOCALPLAYER: String(you + 1),
    // a world fight: the seats the AI holds from the start, and a join of the fight in progress (docs/ONLINE.md "The global world")
    ...(match.bots !== undefined ? { WOTM_NETBOTS: match.bots } : {}),   // empty in a fight of 8 humans: drop-in all the same
    ...(match.join === '1' ? { WOTM_NETJOIN: '1' } : {}),
    // a bots-off world fight that parks its free seats until a player takes one, and how many players its game has (the starters, from
    // seat 1; docs/ONLINE.md "The global world")
    ...(/^[1-4]$/.test(match.park ?? '') ? { WOTM_NETPARK: match.park } : {}),
    // a spectator (docs/ONLINE.md "Watching a fight"): no seat, every input the room's; `you` is the seat it follows first
    ...(match.watch === '1' ? { WOTM_NETWATCH: '1' } : {}),
    // a fight on the server clock (docs/ONLINE.md "The server clock"): the game proposes its inputs and takes its own seat's from the server
    ...(match.clock === '1' ? { WOTM_NETCLOCK: '1' } : {}),
    // how many frames rollback may wait to correct a wrong stick or mouse (docs/ONLINE.md "Rollback"; the server's --rollback-defer)
    ...(match.rbk !== undefined ? { WOTM_ROLLBACK_DEFER: match.rbk } : {}),
    // a thin spectator (docs/ONLINE.md "Thin spectators"): the game loads the fight's level, then only draws the server's frames
    ...(match.thin === '1' ? { WOTM_THIN: '1' } : {}),
    // a big-map stage (docs/ONLINE.md "Big maps"): the game arms the big-map gate, and the page loads its 128 MB build (boot.js)
    ...(match.bigmap === '1' ? { WOTM_BIGMAP: '1' } : {}),
    // a fight past 16 monsters (wotm_server --world-bigmap-monsters, only for games that draw): the game forms it on the past-16 tables
    ...(match.past16 === '1' ? { WOTM_PAST16: '1' } : {}),
    // a stream-first joiner (MATCH join=1 thin=1 promote=1) or a clock member that asked for demote=1: draws the copy's stream
    // while catching up hidden, then promotes (and demotes back if it falls behind the server clock)
    ...(match.promote === '1' || (demote && match.clock === '1' && match.thin !== '1' && match.watch !== '1') ? { WOTM_STREAMFIRST: '1' } : {}),
    // mid-fight repair from the server copy's state on a desync (tier 1 step 7; on unless ?WOTM_REPAIR=0): never for plain thin or spectators
    ...(repair && match.watch !== '1' && (match.thin !== '1' || match.promote === '1') ? { WOTM_REPAIR: '1' } : {}),
  };
}

// the server's WebSocket on the page's own host (the web server in front passes /lobby and /match to wotm_server)
export function lobbySocketUrl(location, path) {
  return (location.protocol === 'https:' ? 'wss://' : 'ws://') + location.host + path;
}

// LOBBY <code> <waiting|playing> <n>/<max> <open|locked> <lobby> <owner> <names,... or -> [bots=0] [watching=<n>] (the watchers, wire level 5)
// [bigmap=1] (the world on a big-map city, to a page that said ram=128)
export function parseLobby(parsed) {
  const [code, state, fill, lock, name, host, names = '-'] = parsed.words;
  const [count, max] = fill.split('/').map(Number);
  return { code, playing: state === 'playing', count, max, locked: lock === 'locked', name, host: host === '-' ? '' : host,
    names: names === '-' ? [] : names.split(','), watching: parsed.fields.watching === undefined ? null : Number(parsed.fields.watching),
    ...(parsed.fields.bots === '0' ? { botsOff: true } : {}), ...(parsed.fields.bigmap === '1' ? { bigMap: true } : {}) };
}

// one line of the open-lobby list: what to show, and whether Join can work (this page can't send a password)
export function lobbyRow(l) {
  const state = l.playing ? 'in a match' : l.count >= l.max ? 'full' : 'waiting';
  const text = `${l.host || l.name}: ${l.count}/${l.max} (${l.names.join(', ')}), ${state}${l.locked ? ', needs a password' : ''}`;
  return { text, joinable: !l.playing && l.count < l.max && !l.locked };
}

// PINGS <code> <name:ms|name:->,...: each member's round trip to the server in ms (null: not measured)
export function parsePings(parsed) {
  const pings = {};
  for (const entry of (parsed.words[1] ?? '').split(',')) {
    const [name, ms] = entry.split(':');
    if (name) pings[name] = ms === undefined || ms === '-' ? null : Number(ms);
  }
  return pings;
}

// HEALTH <code> <name:fps:work_ms:hz[:sw],...>: how each member's device ran its last match ("-" for numbers not measured yet), and "sw"
// for a member whose browser draws in software (a member with neither is not listed)
export function parseHealth(parsed) {
  const out = {};
  for (const entry of (parsed.words[1] ?? '').split(',').filter(Boolean)) {
    const [name, fps, workMs, hz, sw] = entry.split(':');
    if (!name) continue;
    out[name] = fps === '-' ? {} : { fps: Number(fps), workMs: Number(workMs), hz: Number(hz) };
    if (sw === 'sw') out[name].softwareGl = true;
  }
  return out;
}

// WORLD <code> <waiting|fighting> seats=<n>/<max> [stage=<city>] [start_in=<seconds>] [bots=0] [locked=1] [restart_in=<seconds>] [ends_in=<seconds> [vote=1 tally=<city>:<votes>,... next=<city>]]:
// the global world's state, to its members (wire level 2); `stage` is the city of the fight (or of the coming one), `ends_in` the time the
// fight has left, `vote` says the members can vote for the next city (`tally`, and `next`: the city that would follow now), `bots=0` says
// bots are off (`locked=1` after a restart, when the joiner cannot flip bots back on), and `restart_in` counts down for joiners waiting out
// the restart cooldown, and `wait=bigmap` tells a member with no seat in a fight on the city's big map (which its game can't load) that it
// waits for the next fight. WORLD <code> rotating stage=<city> next=<city> [joiner=<name>] says the fight is over and the world moves to `next`
export function parseWorld(parsed) {
  const [seats, max] = (parsed.fields.seats ?? '0/0').split('/').map(Number);
  const num = (v) => (v === undefined ? null : Number(v));
  const tally = (parsed.fields.tally ?? '').split(',').filter(Boolean).map((t) => { const [stage, votes] = t.split(':'); return { stage, votes: Number(votes) }; });
  return { code: parsed.words[0], fighting: parsed.words[1] === 'fighting', rotating: parsed.words[1] === 'rotating', seats, max,
    startIn: num(parsed.fields.start_in), stage: parsed.fields.stage ?? null, endsIn: num(parsed.fields.ends_in),
    vote: parsed.fields.vote === '1', tally, next: parsed.fields.next ?? null, watching: num(parsed.fields.watching),
    bots: parsed.fields.bots !== '0', botsLocked: parsed.fields.locked === '1', restartIn: num(parsed.fields.restart_in),
    joiner: parsed.fields.joiner ?? null, waitBigMap: parsed.fields.wait === 'bigmap' };
}

// the server's reason for refusing a JOIN of the world: 'full' (every place taken), 'busy' (a fight is on and takes no one in yet), or
// null for any other error
export function worldRefusal(message) {
  const m = /^world-(full|busy)\b/.exec(String(message));
  return m ? m[1] : null;
}

// the server's reason for refusing a WATCH: 'full' (the cap), 'off' (the owner turned it off), 'unsupported' (a fight in progress that
// can't send its state), 'behind' (dropped from a fight: the acks fell too far behind), or null for any other error
export function watchRefusal(message) {
  const m = /^watch-(full|off|unsupported|behind)\b/.exec(String(message));
  return m ? m[1] : null;
}

// CHAT <code> <name> <text...>: the text keeps its spaces
export function parseChat(parsed) {
  const [, name] = parsed.words;
  const text = parsed.words.slice(2).join(' ');
  return { name, text };
}

// VOICE <code> turn <ttl> <user> <password> <url,...> (the relay credential for this member) | VOICE <code> on|off <name> (who is in
// voice) | VOICE <code> from <name> <signal> <payload> (a signal from that member, base64); null for anything else
export function parseVoice(parsed) {
  const [code, kind, ...w] = parsed.words;
  if (kind === 'turn' && w.length === 4)
    return { code, kind, ttl: Number(w[0]), user: w[1], password: w[2], urls: w[3].split(',').filter(Boolean) };
  if ((kind === 'on' || kind === 'off') && w.length === 1) return { code, kind, name: w[0] };
  if (kind === 'from' && w.length === 3) return { code, kind: 'signal', name: w[0], signal: w[1], payload: w[2] };
  return null;
}

// the address a friend opens to land in the lobby `code`: this page with only the code
// a build's own address (/b/<build id>/) gives the site's entry page instead, which loads the newest build (web/builds.js)
export function inviteLink(location, code) {
  return `${location.origin}${siteRoot(location.pathname)}?join=${code}`;
}

// A phone or tablet can't compute 60 game frames a second, and an online match counts every frame as 1/60 s of game time, so at 60 Hz
// it would play everyone's match in slow motion: it asks for the game's 30 Hz mode (HELLO hz=30). The device decides, not what it
// plays with (a pad on a phone is still a phone): the browser's own mobile flag, an Android or mobile User-Agent, or a touch screen
// as the primary pointer. The server also checks the User-Agent itself. A computer asks for it too once this browser measured it
// unable to hold 60 in a 60 Hz match (web/rate.js). `win`: the page's window
export function halfRateDevice(win) {
  if (phoneDevice(win)) return true;
  let storage;
  try { storage = win.localStorage; } catch { /* storage may be off */ }
  return rememberedSlow(storage);
}

// Rollback (docs/ONLINE.md "Rollback") is on by default for a member of a fight on the server clock, up to 6 frames, and off elsewhere.
// A device that plays at 30 Hz because it is a phone or was measured slow (halfRateDevice) has no room for a redone frame, nor memory to
// spare for the states: its page turns it off. A clock member whose computer says it has under 8 GB (navigator.deviceMemory), or does
// not say (Firefox, Safari), keeps 3 frames: a frame of window holds a state of about 47 MB, 57 at 16 monsters. Nothing here turns
// rollback on where it is off (a lockstep match, a spectator, a thin player). The address's own WOTM_ROLLBACK wins (web/pageenv.js).
// `win`: the page's window; `match`: the MATCH line's fields
export function deviceRollback(win, match) {
  if (new URLSearchParams(win.location?.search ?? '').has('WOTM_ROLLBACK'))
    return {};
  if (halfRateDevice(win))
    return { WOTM_ROLLBACK: '0' };
  if (match.clock !== '1' || match.watch === '1' || (match.thin === '1' && match.promote !== '1'))
    return {};
  const memory = win.navigator?.deviceMemory;
  return typeof memory === 'number' && memory >= 8 ? {} : { WOTM_ROLLBACK: '3' };
}

// a phone or tablet: the browser's own mobile flag, an Android or mobile User-Agent, or a touch screen as the primary pointer
export function phoneDevice(win) {
  const nav = win.navigator ?? {};
  if (nav.userAgentData?.mobile) return true;
  if (/Android|Mobi|iPhone|iPad/.test(nav.userAgent ?? '')) return true;
  return !!win.matchMedia?.('(pointer: coarse)').matches;
}

// The page was opened as a thin spectator (?thin=1): watching, it draws the server's frames and runs no game (wotm_server --thin-stream)
export function thinSpectator(search) {
  return new URLSearchParams(search).get('thin') === '1';
}

// Stream-first joins, on unless the page was opened with ?WOTM_STREAMFIRST=0: joining a clock fight in progress starts on the copy's
// stream and switches to the game once it catches up and holds pace (tier 1 step 6)
export function streamFirst(search) {
  return new URLSearchParams(search).get('WOTM_STREAMFIRST') !== '0';
}

// Mid-fight desync repair, on unless the page was opened with ?WOTM_REPAIR=0: on a desync against the server's copy, the member loads
// the copy's state at a frame boundary and plays on instead of being taken out (tier 1 step 7)
export function repairCapable(search) {
  return new URLSearchParams(search).get('WOTM_REPAIR') !== '0';
}

// One lobby connection. Requests wait for their reply (or the ERROR that refuses them), in order; MEMBERS, SETTINGS and MATCH can
// arrive at any time and go to onMembers, onSettings and onMatch. `socket` is a WebSocket (or anything with send, close and the
// on* handlers). `halfRate`: this device's matches run at 30 Hz (halfRateDevice). `thin`: as a spectator it only draws the server's
// frames (thinSpectator).
// The guest RAM in MB the HELLO says (ram=), from the page's version.json: its 128 MB build's (`big`, tools/build_web.sh --big), which
// it loads for a big-map stage, or 0 (unsaid: the server takes it as the 64 MB every page has) when bigMapBlock gives a reason: big maps
// are then refused to it. `win`: the page's window
export function helloRam(version, win) {
  return bigMapBlock(version, win) ? 0 : Number(version.big.ram);
}

// Why this page keeps to its 64 MB build ('' when it can play big maps): 'none' (the site has no 128 MB build), 'phone', 'memory' (a
// computer that says it has under 4 GB: navigator.deviceMemory; Firefox and Safari do not say) or 'gl' (the browser draws without the
// graphics card, readSoftwareGl: it can't keep a big map's pace, and the server takes such a page out of the fight). web/messages.js
// words the big-map refusal by it (window.wotmBigMapBlock). A phone opened with WOTM_BIGMAP_PHONE=1 (off by default, until a real
// phone shows it can) may load big maps, only to draw the copy's stream: the server lets a 30 Hz device in only on the stream, and
// phoneOwnGameOnBigMap leaves a fight that would run the phone's own game
export function bigMapBlock(version, win) {
  if (!(Number(version?.big?.ram) > 0)) return 'none';
  if (phoneDevice(win) && new URLSearchParams(win.location?.search ?? '').get('WOTM_BIGMAP_PHONE') !== '1') return 'phone';
  const gb = win.navigator?.deviceMemory;
  if (gb !== undefined && gb < 4) return 'memory';
  return readSoftwareGl(win) === 1 ? 'gl' : '';
}

// the reason a big-map refusal is worded by (window.wotmBigMapBlock, messages.js): bigMapBlock's, and 'phone' for a phone that may load
// big maps (WOTM_BIGMAP_PHONE=1) but is refused one where the server's stream can't carry it
export function bigMapWording(version, win) {
  return bigMapBlock(version, win) || (phoneDevice(win) ? 'phone' : '');
}

// whether a MATCH (its fields) would have this phone run its own game on a big map (bigmap=1) instead of only drawing the copy's stream
// (thin=1 with no promote=1): a phone can't keep a big map's pace, so its page leaves with the big-map refusal instead (WOTM_BIGMAP_PHONE)
export function phoneOwnGameOnBigMap(match, win) {
  return match.bigmap === '1' && phoneDevice(win) && !(match.thin === '1' && match.promote !== '1');
}

// what a request is refused with when the socket closes under it
export const LOST_CONNECTION = 'lost the connection to the game server';
// and when the page closes the client itself (the panel moved on): not a sign that the path is bad
export const CLOSED_BY_PAGE = 'the page closed the connection';

export class LobbyClient {
  constructor(socket, build, { halfRate = false, path = '', country = '', thin = false, promote = false, repair = false, ram = 0 } = {}) {
    this.socket = socket;
    this.settings = {};
    this.code = '';
    this.onMembers = null;
    this.onSettings = null;
    this.onMatch = null;
    this.onPings = null;
    this.onHealth = null;
    this.onWorld = null;    // the global world's state: { code, fighting, seats, max, startIn }
    this.onHold = null;     // who holds the match back: { code, slot, cause } (slot null: nobody)
    this.onKicked = null;   // the owner removed this member: { code, seconds (before it can join that lobby again) }
    this.onToken = null;    // the rejoin token for this lobby: { code, token } (quick rematch, web/rematch.js keeps it)
    this.onChat = null;
    this.onVoice = null;        // a VOICE line (parseVoice)
    this.onVoiceError = null;   // the server refused a voice line (or does not know voice)
    this.onClose = null;
    this.onError = null;   // an ERROR no request waits for
    this.serverWire = 0;   // the server's wire level (WELCOME wire=): what it knows how to send, the Watch button among it (WIRE_WATCH)
    // requests waiting for their replies, oldest first: {replies (commands still expected, in order), got (the first reply),
    // resolve, reject}. An ERROR refuses the oldest one
    this.waiting = [];
    this.isClosed = false;
    socket.onmessage = (e) => this.receive(String(e.data));
    socket.onclose = (e) => this.closed(e);
    socket.onerror = () => {};
    this.ready = this.expect(['WELCOME']);
    this.ready.catch(() => this.close());   // a refused HELLO leaves nothing to keep open
    // rejoin=1: a token after the join, so the page that reloads after a match can come back to the same lobby (REJOIN, quick rematch)
    socket.onopen = () => socket.send(`HELLO ${PROTOCOL} ${build}${halfRate ? ' hz=30' : ''} rejoin=1 wire=${WIRE}${path ? ` path=${path}` : ''}${country ? ` country=${country}` : ''}${thin ? ' thin=1' : ''}${promote && !thin ? ' promote=1 demote=1' : ''}${repair && !thin ? ' repair=1' : ''}${ram ? ` ram=${ram}` : ''}`);
  }

  expect(replies) {
    return new Promise((resolve, reject) => this.waiting.push({ replies: [...replies], got: null, resolve, reject }));
  }

  receive(line) {
    const p = parseLine(line);
    if (p.cmd === 'ERROR' && /^(no vote is open|that city is not a choice|join the world first)/.test(p.rest)) {
      this.onError?.(p.rest);   // the refusal of a VOTE, which nothing waits for: not the answer to a request that does
      return;
    }
    if (p.cmd === 'ERROR' && /^unknown command: DIAG$/.test(p.rest)) {
      this.diagUnsupported = true;   // a server from before diagnostics: not an answer to any request that waits
      return;
    }
    if (p.cmd === 'ERROR' && /^unknown command: HEALTH$/.test(p.rest)) {
      this.healthUnsupported = true;   // likewise for a server from before the device health
      return;
    }
    if (p.cmd === 'ERROR' && /^HEALTH /.test(p.rest)) return;   // a HEALTH this server refused (one from before "sw"): no request waits on it
    if (p.cmd === 'ERROR' && /^(voice[ :]|VOICE |unknown command: VOICE$)/.test(p.rest)) {
      this.onVoiceError?.(p.rest);   // voice lines wait for no reply, so their refusals answer no request
      return;
    }
    if (p.cmd === 'ERROR') {
      const w = this.waiting.shift();
      if (w) w.reject(new Error(p.rest));
      else this.onError?.(p.rest);
      return;
    }
    if (p.cmd === 'WELCOME') {
      this.serverWire = Number(p.fields.wire ?? 0);
    } else if (p.cmd === 'SETTINGS') {
      this.settings = { stage: p.fields.stage, wins: p.fields.wins, mods: p.fields.mods ?? '',
        ...(p.fields.voice === '0' ? { voiceOff: true } : {}), ...(p.fields.bots === '0' ? { botsOff: true } : {}) };
      this.onSettings?.(this.settings);
    } else if (p.cmd === 'MEMBERS') {
      this.onMembers?.(parseMembers(p));
    } else if (p.cmd === 'PINGS') {
      this.onPings?.(parsePings(p));
    } else if (p.cmd === 'HEALTH') {
      this.onHealth?.(parseHealth(p));
    } else if (p.cmd === 'HOLD') {
      this.onHold?.(parseHold(p));
    } else if (p.cmd === 'WORLD') {
      this.onWorld?.(parseWorld(p));
    } else if (p.cmd === 'KICKED') {
      this.code = '';
      this.onKicked?.({ code: p.words[0], seconds: Number(p.words[1]) });
    } else if (p.cmd === 'IDLE') {   // the server took this page out of the world: it did nothing for that many minutes
      this.code = '';
      this.onIdle?.({ code: p.words[0], minutes: Number(p.words[1]) });
    } else if (p.cmd === 'CHAT') {
      this.onChat?.(parseChat(p));
    } else if (p.cmd === 'VOICE') {
      const v = parseVoice(p);
      if (v) this.onVoice?.(v);
    } else if (p.cmd === 'MATCH') {
      this.onMatch?.(p.fields);
    } else if (p.cmd === 'LOBBY') {
      this.lobbies?.push(parseLobby(p));
    } else if (p.cmd === 'TOKEN') {
      this.onToken?.({ code: this.code, token: p.words[0] });
    } else if (p.cmd === 'JOINED') {
      this.code = p.words[0];
    }
    const w = this.waiting[0];
    if (w && p.cmd === w.replies[0]) {
      w.replies.shift();
      w.got ??= p;
      if (!w.replies.length) {
        this.waiting.shift();
        w.resolve(w.got);
      }
    }
  }

  // `e`: the socket's close event; onClose gets its code (1006: dropped with no close frame) and whether the close was clean
  closed(e) {
    this.isClosed = true;
    for (const w of this.waiting.splice(0)) w.reject(new Error(this.closedByPage ? CLOSED_BY_PAGE : LOST_CONNECTION));
    this.onClose?.({ code: e?.code, clean: e?.wasClean });
  }

  // sends a line and resolves with the first of `replies` once all of them arrived, in order
  request(line, replies) {
    if (this.isClosed || this.socket.readyState > 1) return Promise.reject(new Error(this.closedByPage ? CLOSED_BY_PAGE : LOST_CONNECTION));
    const done = this.expect(replies);
    this.socket.send(line);
    return done;
  }

  // a new lobby named after its owner; resolves with its 4-letter code
  async create(name, monster) {
    const created = await this.request(`CREATE ${name} ${name} ${monster}`, ['CREATED', 'JOINED', 'SETTINGS']);
    return created.words[0];
  }

  // resolves with the lobby code
  async join(code, name, monster) {
    const joined = await this.request(`JOIN ${code} ${name} ${monster}`, ['JOINED', 'SETTINGS']);
    return joined.words[0];
  }

  // the global world is the lobby with a fixed code that nobody owns; resolves with its code, or rejects with the server's reason
  // (worldRefusal tells a full world from a fight in progress)
  joinWorld(name, monster) { return this.join(WORLD_CODE, name, monster); }

  // watches lobby `code` (docs/ONLINE.md "Watching a fight"): a member with no seat; the fight's MATCH line comes with watch=1 (at once
  // for a fight in progress, else when the match starts). Resolves with the code, or rejects with the server's reason (watchRefusal)
  async watch(code, name) {
    const joined = await this.request(`WATCH ${code} ${name}`, ['JOINED', 'SETTINGS']);
    return joined.words[0];
  }

  watchWorld(name) { return this.watch(WORLD_CODE, name); }

  // back into lobby `code` after this page reloaded, with the token the server gave (TOKEN); resolves with the code once onMembers has
  // had the members list, which says whether this player owns the lobby again
  async rejoin(code, token) {
    const joined = await this.request(`REJOIN ${code} ${token}`, ['JOINED', 'SETTINGS', 'MEMBERS']);
    return joined.words[0];
  }

  // owner only (or the world's countdown starter for `bots` and `start`): stage, wins, modifiers, voice chat, world bots or Start now; resolves with what the
  // server stored (`voiceOff` while voice is off, `botsOff` while bots are off)
  async set({ stage, wins, mods, voice, bots, start }) {
    const parts = [];
    if (stage !== undefined) parts.push(`stage=${stage}`);
    if (wins !== undefined) parts.push(`wins=${wins}`);
    if (mods !== undefined) parts.push(`mods=${mods}`);
    if (voice !== undefined) parts.push(`voice=${voice ? 1 : 0}`);
    if (bots !== undefined) parts.push(`bots=${bots ? 1 : 0}`);
    if (start) parts.push('start=1');   // the world: its countdown starter starts the fight now
    await this.request('SET ' + parts.join(' '), ['SETTINGS']);
    return this.settings;
  }

  // the server answers a monster change with the members list, and START with the match (or an ERROR that refuses either)
  monster(id) { return this.request(`MONSTER ${id}`, ['MEMBERS']); }

  start() { return this.request('START', ['MATCH']); }

  // a world member's vote for the next city (the server only takes it in the last part of a fight; its refusal comes to onError)
  vote(stage) { this.socket.send(`VOTE ${stage}`); }

  // a line of lobby chat, before the match; the server sends it back to everyone, this member included (or an ERROR: too fast)
  chat(text) { this.socket.send(`CHAT ${text}`); }

  // voice chat signaling (web/voice.js), before and during the match; nothing waits for a reply: the relay credential, who is in voice
  // and the others' signals come to onVoice, a refusal to onVoiceError
  voiceOn() { this.socket.send('VOICE on'); }

  voiceOff() { this.socket.send('VOICE off'); }

  voiceSignal(name, kind, payload) { this.socket.send(`VOICE to ${name} ${kind} ${payload}`); }

  // this device's health (rate.js healthLine), for the other members; the server never answers it. False, and nothing sent, once the server
  // has said it doesn't know it
  health(line) {
    if (this.healthUnsupported) return false;
    this.socket.send(line);
    return true;
  }

  // owner only: removes a member (they can't join this lobby again for a while), or hands the lobby to one; the server answers with the members
  kick(name) { return this.request(`KICK ${name}`, ['MEMBERS']); }

  handOver(name) { return this.request(`OWNER ${name}`, ['MEMBERS']); }

  // a diagnostics report (web/diag.js); the server never answers it. False, and nothing sent, once the server has said it doesn't know it
  diag(line) {
    if (this.diagUnsupported) return false;
    this.socket.send(line);
    return true;
  }

  // a diagnostics report that is known to have reached the server: the LIST sent after it is answered once the server has read the report.
  // Resolves false when the server has no diagnostics (an older one)
  async sendDiag(line) {
    if (!this.diag(line)) return false;
    await this.list();
    return !this.diagUnsupported;
  }

  // leaves the lobby and keeps the connection; resolves with the code of the lobby that was left
  async leave() {
    const left = await this.request('LEAVE', ['LEFT']);
    this.code = '';
    return left.words[0];
  }

  // the lobbies the server holds: [{code, playing}]
  async list() {
    this.lobbies = [];
    await this.request('LIST', ['END']);
    return this.lobbies;
  }

  // the page's own close: it is not a lost connection, so onClose stays quiet
  // the page ends the connection: what waits is refused at once, and a line already on its way is not read
  close() {
    if (!this.isClosed) this.closedByPage = true;   // one the network already dropped stays lost
    this.isClosed = true;
    this.onClose = null;
    this.socket.onmessage = null;
    for (const w of this.waiting.splice(0)) w.reject(new Error(CLOSED_BY_PAGE));
    this.socket.close();
  }
}

// what the front panel says about the lobby of the last match; a finished match empties the lobby, so it may be gone
export function lastLobbyNotice(code, lobbies) {
  const found = lobbies.find((l) => l.code === code);
  if (!found) return '';
  return found.playing ? `Your last lobby ${code} is in a match: Join works once it ends.`
    : `Your last lobby was ${code}: Join puts you back in it.`;
}

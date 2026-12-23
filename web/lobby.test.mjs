// ABOUTME: Tests for web/lobby.js: lobby lines from wotm_server, the game environment for a MATCH line (the same mapping as
// ABOUTME: tools/net_lobby.py's match_env) and the lobby client's requests and replies over a fake WebSocket. Run: node --test web/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { PROTOCOL, WIRE, WIRE_WATCH, WORLD_CODE, parseLine, parseLobby, parseMembers, matchEnv, lobbySocketUrl, lastLobbyNotice, inviteLink, lobbyRow, parsePings, parseHealth, parseChat, parseVoice, parseWorld, worldRefusal, watchRefusal, LobbyClient, halfRateDevice, deviceRollback, phoneDevice, thinSpectator, streamFirst, repairCapable, LOST_CONNECTION, CLOSED_BY_PAGE } from './lobby.js';

const MATCH_LINE = 'MATCH lobby=QZXW players=2 stage=9 wins=2 mods=jump,turbo monsters=5,1 names=Ana,Bia ' +
  'seed=12345 step=1 you=1 token=00aa11bb22cc33dd port=7777';

test('parseLine splits the command, its words and its key=value pairs', () => {
  const m = parseLine(MATCH_LINE);
  assert.equal(m.cmd, 'MATCH');
  assert.equal(m.fields.token, '00aa11bb22cc33dd');
  assert.equal(m.fields.mods, 'jump,turbo');
  const e = parseLine('ERROR no such lobby (check the code)');
  assert.equal(e.cmd, 'ERROR');
  assert.equal(e.rest, 'no such lobby (check the code)');
  assert.deepEqual(parseLine('CREATED ABCD\r').words, ['ABCD']);
});

test('parseMembers reads the owner and each member with their monster and skin', () => {
  assert.deepEqual(parseMembers(parseLine('MEMBERS QZXW Ana Ana:5,Bia:1')),
    { code: 'QZXW', owner: 'Ana', members: [{ name: 'Ana', monster: 5, skin: '' }, { name: 'Bia', monster: 1, skin: '' }], watching: [] });
  assert.deepEqual(parseMembers(parseLine('MEMBERS QZXW Ana Ana:3:green,Bia:1')).members,
    [{ name: 'Ana', monster: 3, skin: 'green' }, { name: 'Bia', monster: 1, skin: '' }]);
  assert.deepEqual(parseMembers(parseLine('MEMBERS QZXW - -')), { code: 'QZXW', owner: '', members: [], watching: [] });
  // the watchers (wire level 5): members with no seat, listed apart
  assert.deepEqual(parseMembers(parseLine('MEMBERS WRLD - Ana:3 watching=Wes,Vic')), { code: 'WRLD', owner: '', members: [{ name: 'Ana', monster: 3, skin: '' }], watching: ['Wes', 'Vic'] });
});

test('matchEnv equals the Python mapping, with the match WebSocket as WOTM_NET', () => {
  // expected values: tools/net_lobby.py match_env on the same line (host replaced by the WebSocket URL)
  assert.deepEqual(matchEnv(parseLine(MATCH_LINE).fields, 'wss://example.org/match'), {
    WOTM_FIXEDSTEP: '1',
    WOTM_KILLTARGET: '2',
    WOTM_LOCALPLAYER: '2',
    WOTM_MATCH: '5,1,9',
    WOTM_MODIFIERS: 'jump,turbo',
    WOTM_NET: 'wss://example.org/match',
    WOTM_NETNAME: 'Bia',
    WOTM_NETTOKEN: '00aa11bb22cc33dd',
    WOTM_PLAYERS: '2',
    WOTM_SEED: '12345',
  });
});

test('matchEnv passes a spectator\'s watch to the game, with the seat it follows first as its view', () => {
  const line = 'MATCH lobby=WRLD players=8 stage=9 wins=0 mods= monsters=3,1,2,4,5,7,8,9 names=Ana,CPU2,CPU3,CPU4,Bia,CPU6,CPU7,CPU8 '
    + 'seed=5 step=2 bots=1,2,3,5,6,7 you=0 token=t port=7777 watch=1 join=1';
  const env = matchEnv(parseLine(line).fields, 'wss://example.org/match');
  assert.equal(env.WOTM_NETWATCH, '1');
  assert.equal(env.WOTM_NETJOIN, '1');   // a fight in progress: the room's state comes first, as for a joiner
  assert.equal(env.WOTM_LOCALPLAYER, '1');
  assert.equal(env.WOTM_NETNAME, 'Ana');
  const fromStart = matchEnv(parseLine(line.replace(' join=1', '')).fields, 'wss://example.org/match');
  assert.equal(fromStart.WOTM_NETWATCH, '1');
  assert.equal('WOTM_NETJOIN' in fromStart, false);
  assert.equal('WOTM_NETWATCH' in matchEnv(parseLine(MATCH_LINE).fields, 'wss://example.org/match'), false);
});

test('matchEnv puts a fight on the server clock (clock=1) into the game, and says the wire level that added it', () => {
  const line = 'MATCH lobby=WRLD players=8 stage=9 wins=0 mods= monsters=3,1,2,4,5,7,8,9 names=Ana,CPU2,CPU3,CPU4,Bia,CPU6,CPU7,CPU8 '
    + 'seed=5 step=2 bots=1,2,3,5,6,7 clock=1 you=0 token=t port=7777';
  assert.equal(matchEnv(parseLine(line).fields, 'wss://example.org/match').WOTM_NETCLOCK, '1');
  assert.equal('WOTM_NETCLOCK' in matchEnv(parseLine(MATCH_LINE).fields, 'wss://example.org/match'), false);
  assert.ok(WIRE >= 6);   // the server clock is wire level 6 (proto::kWireClock): the page knows it
  // how many frames rollback may wait to correct a wrong stick or mouse (rbk, the server's --rollback-defer)
  assert.equal(matchEnv(parseLine(line.replace(' clock=1', ' clock=1 rbk=3')).fields, 'wss://example.org/match').WOTM_ROLLBACK_DEFER, '3');
  assert.equal('WOTM_ROLLBACK_DEFER' in matchEnv(parseLine(line).fields, 'wss://example.org/match'), false);
});

test('a thin spectator (?thin=1) says so in its HELLO, and its MATCH thin=1 puts the game in thin mode (WOTM_THIN)', () => {
  assert.equal(thinSpectator('?thin=1'), true);
  assert.equal(thinSpectator('?thin=0'), false);
  assert.equal(thinSpectator(''), false);
  const ws = new FakeSocket();
  new LobbyClient(ws, 'wl-1', { thin: true });
  ws.open();
  assert.equal(ws.sent[0], `HELLO ${PROTOCOL} wl-1 rejoin=1 wire=${WIRE} thin=1`);
  const line = 'MATCH lobby=WRLD players=8 stage=9 wins=0 mods= monsters=3,1,2,4,5,7,8,9 names=Ana,CPU2,CPU3,CPU4,Bia,CPU6,CPU7,CPU8 '
    + 'seed=5 step=2 bots=1,2,3,5,6,7 you=0 token=t port=7777 watch=1 thin=1';
  const env = matchEnv(parseLine(line).fields, 'wss://example.org/match');
  assert.equal(env.WOTM_THIN, '1');
  assert.equal(env.WOTM_NETWATCH, '1');
  assert.equal('WOTM_THIN' in matchEnv(parseLine(MATCH_LINE).fields, 'wss://example.org/match'), false);
  assert.ok(WIRE >= 7);   // thin spectators are wire level 7 (proto::kWireThin)
});

test('a stream-first joiner (the default; ?WOTM_STREAMFIRST=0 turns it off) says promote=1 demote=1 in its HELLO, and matchEnv sets WOTM_STREAMFIRST=1 for joins and clock members', () => {
  assert.equal(streamFirst('?WOTM_STREAMFIRST=1'), true);
  assert.equal(streamFirst('?WOTM_STREAMFIRST=0'), false);
  assert.equal(streamFirst(''), true);
  assert.equal(streamFirst('?world=1'), true);
  const ws = new FakeSocket();
  new LobbyClient(ws, 'wl-1', { promote: true });
  ws.open();
  assert.equal(ws.sent[0], `HELLO ${PROTOCOL} wl-1 rejoin=1 wire=${WIRE} promote=1 demote=1`);
  // a thin spectator does not also ask to promote or demote
  const thinWs = new FakeSocket();
  new LobbyClient(thinWs, 'wl-1', { thin: true, promote: true });
  thinWs.open();
  assert.equal(thinWs.sent[0], `HELLO ${PROTOCOL} wl-1 rejoin=1 wire=${WIRE} thin=1`);
  const line = 'MATCH lobby=WRLD players=8 stage=9 wins=0 mods= monsters=3,1,2,4,5,7,8,9 names=Ana,CPU2,CPU3,CPU4,Bia,CPU6,CPU7,CPU8 '
    + 'seed=5 step=2 bots=1,2,3,5,6,7 clock=1 you=4 token=t port=7777 join=1 thin=1 promote=1';
  const env = matchEnv(parseLine(line).fields, 'wss://example.org/match');
  assert.equal(env.WOTM_NETJOIN, '1');
  assert.equal(env.WOTM_THIN, '1');
  assert.equal(env.WOTM_STREAMFIRST, '1');
  assert.equal('WOTM_STREAMFIRST' in matchEnv(parseLine(MATCH_LINE).fields, 'wss://example.org/match'), false);
  // a clock member from fight start gets WOTM_STREAMFIRST=1 when demote is requested, never for thin/watch/lockstep
  const clockMember = 'MATCH lobby=WRLD players=8 stage=9 wins=0 mods= monsters=3,1,2,4,5,7,8,9 names=Ana,CPU2,CPU3,CPU4,Bia,CPU6,CPU7,CPU8 '
    + 'seed=5 step=2 bots=1,2,3,5,6,7 clock=1 you=0 token=t port=7777';
  assert.equal(matchEnv(parseLine(clockMember).fields, 'wss://example.org/match', { demote: true }).WOTM_STREAMFIRST, '1');
  assert.equal('WOTM_STREAMFIRST' in matchEnv(parseLine(clockMember).fields, 'wss://example.org/match'), false);
  assert.equal('WOTM_STREAMFIRST' in matchEnv(parseLine(MATCH_LINE).fields, 'wss://example.org/match', { demote: true }), false);
  const plainThin = clockMember + ' join=1 thin=1';
  assert.equal('WOTM_STREAMFIRST' in matchEnv(parseLine(plainThin).fields, 'wss://example.org/match', { demote: true }), false);
  assert.ok(WIRE >= 12);   // stream-first joins and demotion are wire level 12 (proto::kWireStreamFirst)
});

test('on a big map the server keeps a stream-first page thin (MATCH bigmap=1 thin=1, no promote): the game only draws, no catch-up, no repair', () => {
  const line = 'MATCH lobby=WRLD players=8 stage=1 wins=0 mods= monsters=3,1,2,4,5,7,8,9 names=Ana,CPU2,CPU3,CPU4,Bia,CPU6,CPU7,CPU8 '
    + 'seed=5 step=2 bots=1,2,3,5,6,7 clock=1 you=4 token=t port=7777 bigmap=1 join=1 thin=1';
  const env = matchEnv(parseLine(line).fields, 'wss://example.org/match', { demote: true, repair: true });
  assert.equal(env.WOTM_BIGMAP, '1');
  assert.equal(env.WOTM_THIN, '1');
  assert.equal('WOTM_STREAMFIRST' in env, false);
  assert.equal('WOTM_REPAIR' in env, false);
});

test('a repair-capable member (the default; ?WOTM_REPAIR=0 turns it off) says repair=1 in its HELLO, and matchEnv sets WOTM_REPAIR=1 for non-thin non-watch members only', () => {
  assert.equal(repairCapable('?WOTM_REPAIR=1'), true);
  assert.equal(repairCapable('?WOTM_REPAIR=0'), false);
  assert.equal(repairCapable(''), true);
  assert.equal(repairCapable('?world=1'), true);
  const ws = new FakeSocket();
  new LobbyClient(ws, 'wl-1', { repair: true });
  ws.open();
  assert.equal(ws.sent[0], `HELLO ${PROTOCOL} wl-1 rejoin=1 wire=${WIRE} repair=1`);
  const bothWs = new FakeSocket();
  new LobbyClient(bothWs, 'wl-1', { promote: true, repair: true });
  bothWs.open();
  assert.equal(bothWs.sent[0], `HELLO ${PROTOCOL} wl-1 rejoin=1 wire=${WIRE} promote=1 demote=1 repair=1`);
  // a plain thin client never asks for repair=1
  const thinWs = new FakeSocket();
  new LobbyClient(thinWs, 'wl-1', { thin: true, repair: true });
  thinWs.open();
  assert.equal(thinWs.sent[0], `HELLO ${PROTOCOL} wl-1 rejoin=1 wire=${WIRE} thin=1`);
  const clockMember = 'MATCH lobby=WRLD players=8 stage=9 wins=0 mods= monsters=3,1,2,4,5,7,8,9 names=Ana,CPU2,CPU3,CPU4,Bia,CPU6,CPU7,CPU8 '
    + 'seed=5 step=2 bots=1,2,3,5,6,7 clock=1 you=0 token=t port=7777';
  assert.equal(matchEnv(parseLine(clockMember).fields, 'wss://example.org/match', { repair: true }).WOTM_REPAIR, '1');
  assert.equal('WOTM_REPAIR' in matchEnv(parseLine(clockMember).fields, 'wss://example.org/match'), false);
  const plainThin = clockMember + ' join=1 thin=1';
  assert.equal('WOTM_REPAIR' in matchEnv(parseLine(plainThin).fields, 'wss://example.org/match', { repair: true }), false);
  const watchLine = clockMember + ' watch=1';
  assert.equal('WOTM_REPAIR' in matchEnv(parseLine(watchLine).fields, 'wss://example.org/match', { repair: true }), false);
  const sfJoin = clockMember + ' join=1 thin=1 promote=1';
  assert.equal(matchEnv(parseLine(sfJoin).fields, 'wss://example.org/match', { repair: true }).WOTM_REPAIR, '1');
});

test('LobbyClient.watch sends WATCH and resolves with the code; the server\'s wire level is read from WELCOME', async () => {
  const { ws, client } = await connected();
  assert.equal(client.serverWire, 0);   // a WELCOME with no wire= (a server from before levels)
  ws.reply('WELCOME 3 wire=' + WIRE);
  assert.equal(client.serverWire, WIRE);
  const watched = client.watchWorld('Wes');
  assert.equal(ws.sent.at(-1), 'WATCH WRLD Wes');
  ws.reply('JOINED WRLD');
  ws.reply('SETTINGS WRLD stage=9 wins=0 mods=glass,grow,kills');
  assert.equal(await watched, 'WRLD');
  const refused = client.watch('ABCD', 'Wes');
  ws.reply('ERROR watch-full 8 people are watching already; try again in a minute');
  await assert.rejects(refused, /watch-full/);
});

test('watchRefusal tells the cap, a lobby with watching off, a fight that can\'t be watched and a dropped watcher apart', () => {
  assert.equal(watchRefusal('watch-full 8 people are watching already; try again in a minute'), 'full');
  assert.equal(watchRefusal('watch-off the lobby\'s owner turned watching off'), 'off');
  assert.equal(watchRefusal('watch-unsupported this fight can\'t send its state to a watcher'), 'unsupported');
  assert.equal(watchRefusal('watch-behind your connection fell 15 s behind the fight; watch again'), 'behind');
  assert.equal(watchRefusal('world-full all 8 places in the world are taken'), null);
});

test('matchEnv passes a world fight\'s bot seats and a mid-fight join to the game', () => {
  const line = 'MATCH lobby=WRLD players=8 stage=9 wins=0 mods= monsters=3,1,2,4,5,7,8,9 names=Ana,CPU2,CPU3,CPU4,Bia,CPU6,CPU7,CPU8 '
    + 'seed=5 step=2 bots=1,2,3,5,6,7 you=4 token=t port=7777 join=1';
  const env = matchEnv(parseLine(line).fields, 'wss://example.org/match');
  assert.equal(env.WOTM_NETBOTS, '1,2,3,5,6,7');
  assert.equal(env.WOTM_NETJOIN, '1');
  assert.equal(env.WOTM_LOCALPLAYER, '5');
  const plain = matchEnv(parseLine(MATCH_LINE).fields, 'wss://example.org/match');
  assert.equal('WOTM_NETBOTS' in plain || 'WOTM_NETJOIN' in plain, false);
  // a world fight of 8 humans: no bot seat, still a fight with drop-in (an empty bots=)
  const humans = matchEnv(parseLine(line.replace('bots=1,2,3,5,6,7', 'bots=')).fields, 'wss://example.org/match');
  assert.equal(humans.WOTM_NETBOTS, '');
});

test('matchEnv passes a bots-off world fight\'s parked seats (park=<the game\'s players>) to the game, and the page knows wire 13', () => {
  const line = 'MATCH lobby=WRLD players=8 stage=9 wins=0 mods= monsters=3,1,2,4,5,7,8,9 names=Ana,CPU2,CPU3,CPU4,CPU5,CPU6,CPU7,CPU8 '
    + 'seed=5 step=2 bots=1,2,3,4,5,6,7 park=1 you=0 token=t port=7777';
  assert.equal(matchEnv(parseLine(line).fields, 'wss://example.org/match').WOTM_NETPARK, '1');
  assert.equal(matchEnv(parseLine(line.replace(' park=1', ' park=2')).fields, 'wss://example.org/match').WOTM_NETPARK, '2');
  assert.equal('WOTM_NETPARK' in matchEnv(parseLine(line.replace(' park=1', '')).fields, 'wss://example.org/match'), false);
  assert.ok(WIRE >= 13);
});

test('lobbySocketUrl follows the page: wss on https, ws on http, same host', () => {
  assert.equal(lobbySocketUrl({ protocol: 'https:', host: 'example.org' }, '/lobby'), 'wss://example.org/lobby');
  assert.equal(lobbySocketUrl({ protocol: 'http:', host: '127.0.0.1:8080' }, '/match'), 'ws://127.0.0.1:8080/match');
});

// a WebSocket stand-in: records what the client sends; the test plays the server with reply()
class FakeSocket {
  constructor() { this.sent = []; this.readyState = 0; }
  send(text) { this.sent.push(text); }
  close() { this.readyState = 3; this.onclose?.({}); }
  open() { this.readyState = 1; this.onopen?.({}); }
  reply(line) { this.onmessage?.({ data: line }); }
}

async function connected(build = 'wl-1') {
  const ws = new FakeSocket();
  const client = new LobbyClient(ws, build);
  const ready = client.ready;
  ws.open();
  // the page asks for a rejoin token (quick rematch) and says its wire level (what the server may send it)
  assert.equal(ws.sent[0], `HELLO ${PROTOCOL} wl-1 rejoin=1 wire=${WIRE}`);
  ws.reply('WELCOME 3');
  await ready;
  return { ws, client };
}

test('LobbyClient says HELLO with the protocol and build, then creates a lobby and gets its code', async () => {
  const { ws, client } = await connected();
  const code = client.create('Ana', 5);
  assert.equal(ws.sent[1], 'CREATE Ana Ana 5');
  ws.reply('CREATED QZXW');
  ws.reply('JOINED QZXW');
  ws.reply('SETTINGS QZXW stage=1 wins=0 mods=');
  assert.equal(await code, 'QZXW');
  assert.deepEqual(client.settings, { stage: '1', wins: '0', mods: '' });
});

test('LobbyClient join is refused with the server reason', async () => {
  const { ws, client } = await connected();
  const join = client.join('ZZZZ', 'Bia', 1);
  assert.equal(ws.sent[1], 'JOIN ZZZZ Bia 1');
  ws.reply('ERROR no such lobby (check the code)');
  await assert.rejects(join, /no such lobby/);
});

test('a MATCH with a skin and a saved map goes into WOTM_MATCH as the game reads it', () => {
  const env = matchEnv({ you: '0', token: 't', names: 'Ana,Bia', monsters: '3:green,1', stage: 't1', players: '2', step: '1', seed: '7' },
    'ws://h/match');
  assert.equal(env.WOTM_MATCH, '3:green,1,t1');
});

test('the lobby speaks protocol 5 (map ids and skins)', () => {
  assert.equal(PROTOCOL, 5);
});

test('LobbyClient reports members, settings and the match as they arrive', async () => {
  const { ws, client } = await connected();
  const seen = [];
  client.onMembers = (m) => seen.push(['members', m.members.length]);
  client.onSettings = (s) => seen.push(['settings', s.stage]);
  client.onMatch = (m) => seen.push(['match', m.you]);
  ws.reply('MEMBERS QZXW Ana Ana:5,Bia:1');
  ws.reply('SETTINGS QZXW stage=9 wins=2 mods=');
  ws.reply(MATCH_LINE);
  assert.deepEqual(seen, [['members', 2], ['settings', '9'], ['match', '1']]);
});

test('LobbyClient set, monster and start send the owner commands', async () => {
  const { ws, client } = await connected();
  const set = client.set({ stage: 9, wins: 2, mods: 'jump' });
  assert.equal(ws.sent[1], 'SET stage=9 wins=2 mods=jump');
  ws.reply('SETTINGS QZXW stage=9 wins=2 mods=jump');
  assert.deepEqual(await set, { stage: '9', wins: '2', mods: 'jump' });
  const monster = client.monster(7);
  ws.reply('MEMBERS QZXW Ana Ana:7');
  await monster;
  const start = client.start();
  assert.deepEqual(ws.sent.slice(2), ['MONSTER 7', 'START']);
  ws.reply(MATCH_LINE);
  await start;
});

test('LobbyClient fails pending requests when the connection closes', async () => {
  const { ws, client } = await connected();
  let closed = false;
  client.onClose = () => { closed = true; };
  const join = client.join('QZXW', 'Bia', 1);
  ws.close();
  await assert.rejects(join, /connection/);
  assert.ok(closed);
});

test('LobbyClient passes the close code and whether the close was clean to onClose', async () => {
  const { ws, client } = await connected();
  let got = null;
  client.onClose = (why) => { got = why; };
  ws.readyState = 3;
  ws.onclose({ code: 1006, wasClean: false });
  assert.deepEqual(got, { code: 1006, clean: false });
});

test('LobbyClient: a refused START rejects the start itself', async () => {
  const { ws, client } = await connected();
  const start = client.start();
  ws.reply('ERROR only the lobby owner can start the match');
  await assert.rejects(start, /only the lobby owner/);
});

test('LobbyClient: a refused MONSTER is charged to the monster, not to a SET sent after it', async () => {
  const { ws, client } = await connected();
  const monster = client.monster(7);
  const set = client.set({ mods: 'fast' });
  ws.reply('ERROR monster has no free costume in the lobby (all its costumes are taken)');
  ws.reply('SETTINGS QZXW stage=1 wins=0 mods=fast');
  await assert.rejects(monster, /no free costume/);
  assert.deepEqual(await set, { stage: '1', wins: '0', mods: 'fast' });
});

test('LobbyClient reports an ERROR no request waits for to onError', async () => {
  const { ws, client } = await connected();
  const errors = [];
  client.onError = (text) => errors.push(text);
  ws.reply('ERROR the server is restarting');
  assert.deepEqual(errors, ['the server is restarting']);
});

test('LobbyClient: closing it on purpose does not report a lost connection', async () => {
  const { ws, client } = await connected();
  let closed = false;
  client.onClose = () => { closed = true; };
  client.close();
  assert.equal(closed, false);
  assert.equal(ws.readyState, 3);
});

test('lastLobbyNotice speaks only of a lobby the server still lists', () => {
  const lobbies = [{ code: 'ABCD', playing: false }, { code: 'WXYZ', playing: true }];
  assert.match(lastLobbyNotice('ABCD', lobbies), /ABCD.*Join/);
  assert.match(lastLobbyNotice('WXYZ', lobbies), /in a match/);
  assert.equal(lastLobbyNotice('QQQQ', lobbies), '');
});

test('LobbyClient.list reads the LOBBY lines up to END', async () => {
  const { ws, client } = await connected();
  const list = client.list();
  assert.equal(ws.sent.at(-1), 'LIST');
  ws.reply('LOBBY ABCD waiting 1/8 open Ana Ana Ana');
  ws.reply('LOBBY WXYZ playing 2/8 locked Bob Bob Bob,Cy watching=3');
  ws.reply('END');
  assert.deepEqual(await list, [
    { code: 'ABCD', playing: false, count: 1, max: 8, locked: false, name: 'Ana', host: 'Ana', names: ['Ana'], watching: null },
    { code: 'WXYZ', playing: true, count: 2, max: 8, locked: true, name: 'Bob', host: 'Bob', names: ['Bob', 'Cy'], watching: 3 },
  ]);
});

test('LobbyClient on a device that cannot compute 60 game frames a second says so in its HELLO (hz=30)', async () => {
  const ws = new FakeSocket();
  const client = new LobbyClient(ws, 'wl-1', { halfRate: true });
  const ready = client.ready;
  ws.open();
  assert.equal(ws.sent[0], `HELLO ${PROTOCOL} wl-1 hz=30 rejoin=1 wire=${WIRE}`);
  ws.reply('WELCOME 0');
  await ready;
});

test('halfRateDevice: a phone or tablet plays online at 30 Hz whatever it plays with, a desktop at 60', () => {
  const coarse = (q) => ({ matches: q === '(pointer: coarse)' });
  const none = () => ({ matches: false });
  const desktopUa = 'Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36';
  const pixelUa = 'Mozilla/5.0 (Linux; Android 15; Pixel 9 Pro XL) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Mobile Safari/537.36';
  // the browser says it is a mobile device (User-Agent Client Hints), even with a pad connected and no touch reported
  assert.equal(halfRateDevice({ matchMedia: none, navigator: { userAgentData: { mobile: true }, userAgent: desktopUa } }), true);
  // an Android or mobile User-Agent
  assert.equal(halfRateDevice({ matchMedia: none, navigator: { userAgent: pixelUa, maxTouchPoints: 0 } }), true);
  // a touch screen that is the primary pointer
  assert.equal(halfRateDevice({ matchMedia: coarse, navigator: { userAgent: desktopUa, maxTouchPoints: 5 } }), true);
  // a desktop, with or without a touch screen next to its mouse
  assert.equal(halfRateDevice({ matchMedia: none, navigator: { userAgentData: { mobile: false }, userAgent: desktopUa, maxTouchPoints: 10 } }), false);
  assert.equal(halfRateDevice({ matchMedia: none, navigator: { userAgent: desktopUa } }), false);
  assert.equal(halfRateDevice({}), false);
  // a desktop this browser measured unable to hold 60 game frames a second in its last 60 Hz match (web/rate.js)
  assert.equal(halfRateDevice({ matchMedia: none, navigator: { userAgent: desktopUa }, localStorage: { getItem: (k) => (k === 'wotlane.slowDevice' ? '1' : null) } }), true);
  assert.equal(halfRateDevice({ matchMedia: none, navigator: { userAgent: desktopUa }, localStorage: { getItem: () => '0' } }), false);
  // that desktop is still not a phone: it keeps its own drawing settings (settings.js lightMatchDrawing)
  assert.equal(phoneDevice({ matchMedia: none, navigator: { userAgent: desktopUa }, localStorage: { getItem: () => '1' } }), false);
  assert.equal(phoneDevice({ matchMedia: none, navigator: { userAgent: pixelUa } }), true);
});

test('deviceRollback: a phone or a computer measured slow turns rollback off; a clock member under 8 GB or of unknown memory keeps 3 frames; nothing turns it on', () => {
  const none = () => ({ matches: false });
  const desktopUa = 'Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36';
  const pixelUa = 'Mozilla/5.0 (Linux; Android 15; Pixel 9 Pro XL) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Mobile Safari/537.36';
  const member = { clock: '1' }, lockstep = {}, spectator = { clock: '1', watch: '1' }, thin = { clock: '1', thin: '1' };
  const desktop = (memory) => ({ matchMedia: none, navigator: { userAgent: desktopUa, ...(memory ? { deviceMemory: memory } : {}) } });
  assert.deepEqual(deviceRollback({ matchMedia: none, navigator: { userAgent: pixelUa } }, member), { WOTM_ROLLBACK: '0' });
  assert.deepEqual(deviceRollback({ matchMedia: none, navigator: { userAgent: desktopUa }, localStorage: { getItem: (k) => (k === 'wotlane.slowDevice' ? '1' : null) } }, member), { WOTM_ROLLBACK: '0' });
  // a member of a fight on the server clock, where rollback is on by default up to 6 frames: the browser says how much memory the
  // computer has (navigator.deviceMemory, GB); under 8, or unknown (Firefox, Safari), its states (about 47 MB each, 57 at 16 monsters)
  // are held to 3 frames
  assert.deepEqual(deviceRollback(desktop(4), member), { WOTM_ROLLBACK: '3' });
  assert.deepEqual(deviceRollback(desktop(undefined), member), { WOTM_ROLLBACK: '3' });
  assert.deepEqual(deviceRollback(desktop(8), member), {});
  // where rollback is off by default (a lockstep match, a spectator, a thin player), a value would turn it on: none is sent
  assert.deepEqual(deviceRollback(desktop(4), lockstep), {});
  assert.deepEqual(deviceRollback(desktop(undefined), spectator), {});
  assert.deepEqual(deviceRollback(desktop(4), thin), {});
  // a stream-first joiner promotes into the game, so it keeps the clock member's rollback memory cap
  const streamFirstMatch = { clock: '1', join: '1', thin: '1', promote: '1' };
  assert.deepEqual(deviceRollback(desktop(4), streamFirstMatch), { WOTM_ROLLBACK: '3' });
  assert.deepEqual(deviceRollback(desktop(8), streamFirstMatch), {});
  // the address's ?WOTM_ROLLBACK= (a test on a phone) is the page's own choice: it wins (web/pageenv.js)
  assert.deepEqual(deviceRollback({ matchMedia: none, navigator: { userAgent: pixelUa }, location: { search: '?WOTM_ROLLBACK=3' } }, member), {});
});

test('LobbyClient: a refused HELLO closes the socket quietly, so the refusal stays on screen', async () => {
  const ws = new FakeSocket();
  const client = new LobbyClient(ws, 'wl-1');
  let closed = false;
  client.onClose = () => { closed = true; };
  ws.open();
  ws.reply('ERROR build differs');
  await assert.rejects(client.ready, /build differs/);
  assert.equal(ws.readyState, 3);
  assert.equal(closed, false);
});

test('leave() sends LEAVE and resolves with the code on LEFT', async () => {
  const { ws, client } = await connected();
  const left = client.leave();
  assert.equal(ws.sent[1], 'LEAVE');
  ws.reply('LEFT QZXW');
  assert.equal(await left, 'QZXW');
});

test('leave() is refused with the server reason', async () => {
  const { ws, client } = await connected();
  const left = client.leave();
  ws.reply('ERROR join a lobby first');
  await assert.rejects(left, /join a lobby first/);
});

test('inviteLink gives the page address with only the lobby code', () => {
  assert.equal(inviteLink({ origin: 'https://x.example', pathname: '/' }, 'ABCD'), 'https://x.example/?join=ABCD');
  assert.equal(inviteLink({ origin: 'https://x.example', pathname: '/play/' }, 'QZ2W'), 'https://x.example/play/?join=QZ2W');
  // from a build's own address (/b/<build id>/), the link names the site's entry page, which loads the newest build
  assert.equal(inviteLink({ origin: 'https://x.example', pathname: '/b/wl-0123abcd4567ef89/' }, 'QZ2W'), 'https://x.example/?join=QZ2W');
  assert.equal(inviteLink({ origin: 'https://x.example', pathname: '/play/b/wl-0123abcd4567ef89/' }, 'QZ2W'), 'https://x.example/play/?join=QZ2W');
});

test('LobbyClient.list reads a lobby with no owner and no names', async () => {
  const { ws, client } = await connected();
  const list = client.list();
  ws.reply('LOBBY ABCD waiting 0/8 open Ana - -');
  ws.reply('END');
  assert.deepEqual(await list, [{ code: 'ABCD', playing: false, count: 0, max: 8, locked: false, name: 'Ana', host: '', names: [], watching: null }]);
});

test('lobbyRow names the lobby after its name when it has no owner', () => {
  assert.equal(lobbyRow({ code: 'ABCD', playing: false, count: 0, max: 8, locked: false, name: 'Ana', host: '', names: [] }).text, 'Ana: 0/8 (), waiting');
});

test('lobbyRow says who hosts, how full it is and whether Join works', () => {
  const open = { code: 'ABCD', playing: false, count: 2, max: 8, locked: false, name: 'Ana', host: 'Ana', names: ['Ana', 'Bo'] };
  assert.deepEqual(lobbyRow(open), { text: 'Ana: 2/8 (Ana, Bo), waiting', joinable: true });
  assert.deepEqual(lobbyRow({ ...open, playing: true }), { text: 'Ana: 2/8 (Ana, Bo), in a match', joinable: false });
  assert.deepEqual(lobbyRow({ ...open, count: 8 }), { text: 'Ana: 8/8 (Ana, Bo), full', joinable: false });
  assert.deepEqual(lobbyRow({ ...open, locked: true }), { text: 'Ana: 2/8 (Ana, Bo), waiting, needs a password', joinable: false });
});

test('parsePings reads each member\'s round trip, null where the server has none', () => {
  assert.deepEqual(parsePings(parseLine('PINGS QZXW Ana:-,Bia:23,Cy:0')), { Ana: null, Bia: 23, Cy: 0 });
});

const noRotation = { rotating: false, stage: null, endsIn: null, vote: false, tally: [], next: null, watching: null, bots: true, botsLocked: false, restartIn: null, joiner: null, waitBigMap: false };

test('parseWorld reads that this member waits out a fight on the big map it cannot play (wait=bigmap)', () => {
  assert.equal(parseWorld(parseLine('WORLD WRLD fighting seats=2/8 stage=9 wait=bigmap')).waitBigMap, true);
  assert.equal(parseWorld(parseLine('WORLD WRLD fighting seats=2/8 stage=9')).waitBigMap, false);
});

test('parseWorld reads the world line: state, seats and the countdown', () => {
  assert.deepEqual(parseWorld(parseLine('WORLD WRLD waiting seats=2/8 start_in=11')), { code: 'WRLD', fighting: false, seats: 2, max: 8, startIn: 11, ...noRotation });
  assert.deepEqual(parseWorld(parseLine('WORLD WRLD fighting seats=8/8')), { code: 'WRLD', fighting: true, seats: 8, max: 8, startIn: null, ...noRotation });
});

test('parseWorld reads the rotation: the city, the time left, the open vote with its tally and the city it points at, and the move to the next', () => {
  assert.deepEqual(parseWorld(parseLine('WORLD WRLD waiting seats=1/8 stage=4 start_in=9')),
    { code: 'WRLD', fighting: false, seats: 1, max: 8, startIn: 9, ...noRotation, stage: '4' });
  assert.deepEqual(parseWorld(parseLine('WORLD WRLD fighting seats=3/8 stage=9 ends_in=120')),
    { code: 'WRLD', fighting: true, seats: 3, max: 8, startIn: null, ...noRotation, stage: '9', endsIn: 120 });
  assert.deepEqual(parseWorld(parseLine('WORLD WRLD fighting seats=3/8 stage=9 ends_in=40 vote=1 tally=1:0,4:2,11:1 next=4')),
    { code: 'WRLD', fighting: true, seats: 3, max: 8, startIn: null, rotating: false, stage: '9', endsIn: 40, vote: true, watching: null,
      bots: true, botsLocked: false, restartIn: null, joiner: null, waitBigMap: false,
      tally: [{ stage: '1', votes: 0 }, { stage: '4', votes: 2 }, { stage: '11', votes: 1 }], next: '4' });
  const moving = parseWorld(parseLine('WORLD WRLD rotating stage=9 next=4'));
  assert.equal(moving.rotating, true);
  assert.equal(moving.fighting, false);
  assert.equal(moving.next, '4');
});

test('parseWorld and parseLobby read bots=0, locked=1, restart_in and joiner, and an older-style parser ignores them', () => {
  const waiting = parseWorld(parseLine('WORLD WRLD waiting seats=1/8 stage=9 start_in=14 bots=0 locked=1 watching=0'));
  assert.equal(waiting.bots, false);
  assert.equal(waiting.botsLocked, true);
  assert.equal(waiting.stage, '9');
  assert.equal(waiting.startIn, 14);
  assert.equal(waiting.watching, 0);

  const queued = parseWorld(parseLine('WORLD WRLD fighting seats=1/8 stage=9 ends_in=500 bots=0 restart_in=18 watching=0'));
  assert.equal(queued.fighting, true);
  assert.equal(queued.bots, false);
  assert.equal(queued.restartIn, 18);

  const restarting = parseWorld(parseLine('WORLD WRLD rotating stage=9 next=9 joiner=Bia'));
  assert.equal(restarting.rotating, true);
  assert.equal(restarting.stage, '9');
  assert.equal(restarting.next, '9');
  assert.equal(restarting.joiner, 'Bia');

  const listed = parseLobby(parseLine('LOBBY WRLD playing 1/8 open World - Ana bots=0 watching=0'));
  assert.equal(listed.botsOff, true);
  assert.equal('botsOff' in parseLobby(parseLine('LOBBY WRLD playing 5/8 open World - A,B,C,D,E')), false);

  // an older page (before bots=, locked=, restart_in=, joiner= were added) parses WORLD and LOBBY by reading only the fields it knew
  const oldParseWorld = (parsed) => {
    const [seats, max] = (parsed.fields.seats ?? '0/0').split('/').map(Number);
    const num = (v) => (v === undefined ? null : Number(v));
    const tally = (parsed.fields.tally ?? '').split(',').filter(Boolean).map((t) => { const [stage, votes] = t.split(':'); return { stage, votes: Number(votes) }; });
    return { code: parsed.words[0], fighting: parsed.words[1] === 'fighting', rotating: parsed.words[1] === 'rotating', seats, max,
      startIn: num(parsed.fields.start_in), stage: parsed.fields.stage ?? null, endsIn: num(parsed.fields.ends_in),
      vote: parsed.fields.vote === '1', tally, next: parsed.fields.next ?? null, watching: num(parsed.fields.watching) };
  };
  assert.deepEqual(
    oldParseWorld(parseLine('WORLD WRLD waiting seats=1/8 stage=9 start_in=14 starter=Ana bots=0 locked=1 watching=0')),
    oldParseWorld(parseLine('WORLD WRLD waiting seats=1/8 stage=9 start_in=14 watching=0')),
  );
  assert.deepEqual(
    oldParseWorld(parseLine('WORLD WRLD fighting seats=1/8 stage=9 ends_in=500 bots=0 restart_in=18 watching=0')),
    oldParseWorld(parseLine('WORLD WRLD fighting seats=1/8 stage=9 ends_in=500 watching=0')),
  );
  assert.deepEqual(
    oldParseWorld(parseLine('WORLD WRLD rotating stage=9 next=9 joiner=Bia')),
    oldParseWorld(parseLine('WORLD WRLD rotating stage=9 next=9')),
  );
});

test('LobbyClient.set sends bots=0 or 1 and SETTINGS keeps botsOff while bots are off', async () => {
  const { ws, client } = await connected();
  const off = client.set({ bots: false });
  assert.equal(ws.sent.at(-1), 'SET bots=0');
  ws.reply('SETTINGS WRLD stage=9 wins=0 mods=jump bots=0');
  assert.equal((await off).botsOff, true);
  const on = client.set({ bots: true });
  assert.equal(ws.sent.at(-1), 'SET bots=1');
  ws.reply('SETTINGS WRLD stage=9 wins=0 mods=jump');
  assert.equal('botsOff' in (await on), false);
});

test('LobbyClient.set sends start=1: the world\'s countdown starter starts the fight now', async () => {
  const { ws, client } = await connected();
  const now = client.set({ start: true });
  assert.equal(ws.sent.at(-1), 'SET start=1');
  ws.reply('SETTINGS WRLD stage=9 wins=0 mods=jump');
  await now;
});

test('worldRefusal tells a full world from a fight that takes no one in yet, and passes other errors', () => {
  assert.equal(worldRefusal('world-full all 8 places in the world are taken'), 'full');
  assert.equal(worldRefusal('world-busy a fight is on (3/8); joining mid-fight is not possible yet'), 'busy');
  assert.equal(worldRefusal('build differs from the world\'s (b1)'), null);
});

test('LobbyClient.vote sends the vote and the server\'s refusal reaches onError', async () => {
  const { ws, client } = await connected();
  const errors = [];
  client.onError = (t) => errors.push(t);
  client.vote('4');
  assert.equal(ws.sent.at(-1), 'VOTE 4');
  ws.reply('ERROR no vote is open (it opens for the last 60 s of a fight)');
  assert.deepEqual(errors, ['no vote is open (it opens for the last 60 s of a fight)']);
});

test('a vote\'s refusal is not the answer to a request that waits at the same time', async () => {
  const { ws, client } = await connected();
  const errors = [];
  client.onError = (t) => errors.push(t);
  let rejected = null;
  const monster = client.monster(7);
  monster.catch((e) => { rejected = e; });
  client.vote('4');
  ws.reply('ERROR no vote is open (it opens for the last 60 s of a fight)');
  await new Promise((r) => setTimeout(r, 0));
  assert.equal(rejected, null);   // the MONSTER request still waits for its MEMBERS
  assert.deepEqual(errors, ['no vote is open (it opens for the last 60 s of a fight)']);
  ws.reply('MEMBERS QZXW Ana Ana:7');
  await monster;
  client.vote('4');
  ws.reply('ERROR that city is not a choice (the cities are 9,4,1)');
  ws.reply('ERROR join the world first: the vote is its');
  assert.equal(errors.length, 3);
});

test('LobbyClient hands WORLD lines to onWorld and joinWorld joins the world lobby', async () => {
  const { ws, client } = await connected();
  const seen = [];
  client.onWorld = (w) => seen.push(w);
  ws.reply('WORLD WRLD waiting seats=1/8 start_in=15');
  assert.equal(seen.length, 1);
  assert.equal(seen[0].startIn, 15);
  const joined = client.joinWorld('Ana', 3);
  assert.equal(ws.sent.at(-1), 'JOIN WRLD Ana 3');
  ws.reply('JOINED WRLD');
  ws.reply('SETTINGS WRLD stage=9 wins=0 mods=');
  assert.equal(await joined, 'WRLD');
});

test('LobbyClient hands PINGS lines to onPings', async () => {
  const { ws, client } = await connected();
  const seen = [];
  client.onPings = (p) => seen.push(p);
  ws.reply('PINGS QZXW Ana:-,Bia:23');
  assert.deepEqual(seen, [{ Ana: null, Bia: 23 }]);
});

test('parseChat splits the sender from the text, which keeps its spaces', () => {
  assert.deepEqual(parseChat(parseLine('CHAT QZXW Ana hello  there, all')), { name: 'Ana', text: 'hello  there, all' });
});

test('LobbyClient hands CHAT lines to onChat and sends chat without waiting for a reply', async () => {
  const { ws, client } = await connected();
  const seen = [];
  client.onChat = (m) => seen.push(m);
  client.chat('hi all');
  assert.equal(ws.sent.at(-1), 'CHAT hi all');
  ws.reply('CHAT QZXW Ana hi all');
  assert.deepEqual(seen, [{ name: 'Ana', text: 'hi all' }]);
  assert.equal(client.waiting.length, 0);
});

test('LobbyClient sends a diagnostics line without waiting for a reply', async () => {
  const { ws, client } = await connected();
  assert.equal(client.diag('DIAG v=1 why=join'), true);
  assert.equal(ws.sent.at(-1), 'DIAG v=1 why=join');
  assert.equal(client.waiting.length, 0);
});

test('a server that does not know DIAG answers ERROR: that refuses no request, and nothing more is sent to it', async () => {
  const { ws, client } = await connected();
  const errors = [];
  client.onError = (text) => errors.push(text);
  const created = client.create('Ana', 5);
  client.diag('DIAG v=1 why=join');
  ws.reply('ERROR unknown command: DIAG');   // the old server's answer to the line, which arrives while CREATE waits
  assert.equal(client.waiting.length, 1);    // CREATE still waits for its own reply
  ws.reply('CREATED QZXW');
  ws.reply('JOINED QZXW');
  ws.reply('SETTINGS QZXW stage=1 wins=0 mods=');
  assert.equal(await created, 'QZXW');
  assert.deepEqual(errors, []);
  assert.equal(client.diagUnsupported, true);
  const before = ws.sent.length;
  assert.equal(client.diag('DIAG v=1 why=periodic'), false);
  assert.equal(ws.sent.length, before);
});

test('a diagnostics line is delivered once the server has answered a LIST sent after it', async () => {
  const { ws, client } = await connected();
  const done = client.sendDiag('DIAG v=1 why=report note=laggy');
  assert.equal(ws.sent.at(-2), 'DIAG v=1 why=report note=laggy');
  assert.equal(ws.sent.at(-1), 'LIST');
  ws.reply('END');
  assert.equal(await done, true);
  const old = await connected();
  old.client.diagUnsupported = true;
  assert.equal(await old.client.sendDiag('DIAG v=1'), false);   // nothing sent, nothing to wait for
});

test('parseHealth reads each member\'s own frames a second, work per frame and game Hz', () => {
  assert.deepEqual(parseHealth(parseLine('HEALTH QZXW Ana:60.0:4.5:30,Bia:28.5:13.2:60')),
    { Ana: { fps: 60, workMs: 4.5, hz: 30 }, Bia: { fps: 28.5, workMs: 13.2, hz: 60 } });
  assert.deepEqual(parseHealth(parseLine('HEALTH QZXW')), {});
});

test('parseHealth reads a member drawing in software, measured or not yet', () => {
  assert.deepEqual(parseHealth(parseLine('HEALTH QZXW Ana:5.3:40.0:60:sw,Bia:-:-:-:sw')),
    { Ana: { fps: 5.3, workMs: 40, hz: 60, softwareGl: true }, Bia: { softwareGl: true } });
});

test('LobbyClient hands HEALTH lines to onHealth and sends its own without waiting for a reply', async () => {
  const { ws, client } = await connected();
  const seen = [];
  client.onHealth = (h) => seen.push(h);
  client.health('HEALTH 27.4 13.2 60');
  assert.equal(ws.sent.at(-1), 'HEALTH 27.4 13.2 60');
  assert.equal(client.waiting.length, 0);
  ws.reply('HEALTH QZXW Bia:27.4:13.2:60');
  assert.deepEqual(seen, [{ Bia: { fps: 27.4, workMs: 13.2, hz: 60 } }]);
});

test('a server that does not know HEALTH answers ERROR: that refuses no request, and nothing more is sent to it', async () => {
  const { ws, client } = await connected();
  const pending = client.list();
  client.health('HEALTH 27.4 13.2 60');
  ws.reply('ERROR unknown command: HEALTH');
  ws.reply('END');
  assert.deepEqual(await pending, []);
  const sent = ws.sent.length;
  client.health('HEALTH 27.4 13.2 60');
  assert.equal(ws.sent.length, sent);
});

test('a server from before "sw" refuses that HEALTH with an ERROR: that refuses no request', async () => {
  const { ws, client } = await connected();
  const pending = client.list();
  client.health('HEALTH sw');
  ws.reply('ERROR HEALTH <own fps> <work ms> <hz>: numbers in range');
  ws.reply('END');
  assert.deepEqual(await pending, []);
});

test('LobbyClient kick and handOver send the owner commands and wait for the new member list', async () => {
  const { ws, client } = await connected();
  const kicked = client.kick('Bia');
  assert.equal(ws.sent.at(-1), 'KICK Bia');
  ws.reply('MEMBERS QZXW Ana Ana:5');
  await kicked;
  const handed = client.handOver('Cy');
  assert.equal(ws.sent.at(-1), 'OWNER Cy');
  ws.reply('MEMBERS QZXW Cy Ana:5,Cy:1');
  await handed;
});

test('LobbyClient: a refused KICK is rejected with the server reason', async () => {
  const { ws, client } = await connected();
  const kicked = client.kick('Zed');
  ws.reply('ERROR Zed is not in this lobby');
  await assert.rejects(kicked, /Zed is not in this lobby/);
});

test('LobbyClient hands KICKED to onKicked with the ban in seconds, and forgets the lobby', async () => {
  const { ws, client } = await connected();
  const seen = [];
  client.onKicked = (k) => seen.push(k);
  client.code = 'QZXW';
  ws.reply('KICKED QZXW 60');
  assert.deepEqual(seen, [{ code: 'QZXW', seconds: 60 }]);
  assert.equal(client.code, '');
});

test('LobbyClient hands IDLE (taken out of the world for doing nothing) to onIdle with the minutes, and forgets the lobby', async () => {
  const { ws, client } = await connected();
  const seen = [];
  client.onIdle = (k) => seen.push(k);
  client.code = WORLD_CODE;
  ws.reply(`IDLE ${WORLD_CODE} 30`);
  assert.deepEqual(seen, [{ code: WORLD_CODE, minutes: 30 }]);
  assert.equal(client.code, '');
});

// quick rematch: the server gives a token after a join; after the page reloads, REJOIN with it lands in the same lobby
test('LobbyClient hands the TOKEN line to onToken with the lobby code', async () => {
  const { ws, client } = await connected();
  const tokens = [];
  client.onToken = (t) => tokens.push(t);
  const code = client.join('QZXW', 'Bia', 1);
  ws.reply('JOINED QZXW');
  ws.reply('SETTINGS QZXW stage=1 wins=0 mods=');
  await code;
  ws.reply('TOKEN 0123456789abcdef0123456789abcdef');
  assert.deepEqual(tokens, [{ code: 'QZXW', token: '0123456789abcdef0123456789abcdef' }]);
});

test('LobbyClient rejoin sends REJOIN and resolves with the code once the members are in, or rejects with the server reason', async () => {
  const { ws, client } = await connected();
  let members = null;
  client.onMembers = (m) => { members = m; };
  const back = client.rejoin('QZXW', 'aa'.repeat(16));
  assert.equal(ws.sent[1], `REJOIN QZXW ${'aa'.repeat(16)}`);
  ws.reply('JOINED QZXW');
  ws.reply('SETTINGS QZXW stage=9 wins=2 mods=');
  let resolved = false;
  back.then(() => { resolved = true; });
  await new Promise((r) => setImmediate(r));
  assert.equal(resolved, false);   // the page needs the members (who owns the lobby) before it shows the lobby again
  ws.reply('MEMBERS QZXW Ana Ana:5,Bia:1');
  assert.equal(await back, 'QZXW');
  assert.equal(members.owner, 'Ana');
  const refused = client.rejoin('QZXW', 'bb'.repeat(16));
  ws.reply("ERROR can't rejoin (that place is gone or was already used); join again with the code");
  await assert.rejects(refused, /can't rejoin/);
});

test('LobbyClient request rejects immediately once the socket has closed instead of hanging', async () => {
  const { ws, client } = await connected();
  ws.onclose();
  await assert.rejects(client.rejoin('QZXW', 'aa'.repeat(16)), /lost the connection/);
});

test('the page speaks the protocol and wire level of native/net/wotm_net_proto.hpp', () => {
  const header = readFileSync(new URL('../native/net/wotm_net_proto.hpp', import.meta.url), 'utf8');
  assert.equal(PROTOCOL, Number(header.match(/constexpr uint16_t kProtocol = (\d+);/)[1]));
  assert.equal(WIRE, Number(header.match(/constexpr int kWire = (\d+);/)[1]));
  assert.equal(WORLD_CODE, header.match(/kWorldCode = "(\w+)";/)[1]);
});

test('LobbyClient hands HOLD lines to onHold', async () => {
  const { ws, client } = await connected();
  const seen = [];
  client.onHold = (h) => seen.push(h);
  ws.reply('HOLD QZXW 1 device');
  ws.reply('HOLD QZXW -');
  assert.deepEqual(seen, [{ code: 'QZXW', slot: 1, cause: 'device' }, { code: 'QZXW', slot: null, cause: null }]);
});

test('LobbyClient starts with no onHold handler and ignores a HOLD line until one is set', async () => {
  const { ws, client } = await connected();
  assert.equal(client.onHold, null);
  ws.reply('HOLD QZXW 1 device');
});

test('LobbyClient names the path it took and its own country in its HELLO, when it knows them', async () => {
  const ws = new FakeSocket();
  const client = new LobbyClient(ws, 'wl-1', { path: 'direct', country: 'DE' });
  const ready = client.ready;
  ws.open();
  assert.equal(ws.sent[0], `HELLO ${PROTOCOL} wl-1 rejoin=1 wire=${WIRE} path=direct country=DE`);
  ws.reply('WELCOME 0');
  await ready;
  const proxied = new FakeSocket();
  new LobbyClient(proxied, 'wl-1', { path: 'proxied' });
  proxied.open();
  assert.equal(proxied.sent[0], `HELLO ${PROTOCOL} wl-1 rejoin=1 wire=${WIRE} path=proxied`);
});

test('LobbyClient: a request the page itself closes under is refused as closed by the page, not as a lost connection', async () => {
  const ws = new FakeSocket();
  const client = new LobbyClient(ws, 'wl-1');
  const ready = client.ready;
  ws.open();
  client.close();
  await assert.rejects(ready, new RegExp(CLOSED_BY_PAGE));
  const lost = new FakeSocket();
  const other = new LobbyClient(lost, 'wl-1');
  lost.open();
  lost.close();
  await assert.rejects(other.ready, new RegExp(LOST_CONNECTION));
});

test('LobbyClient: close() refuses what is waiting at once and nothing more is taken in, even when the socket takes its time to close', async () => {
  const ws = new FakeSocket();
  ws.close = () => {};   // a socket in CLOSING: onclose comes later
  const client = new LobbyClient(ws, 'wl-1');
  const ready = client.ready;
  ws.open();
  client.close();
  await assert.rejects(ready, new RegExp(CLOSED_BY_PAGE));
  ws.reply('WELCOME 0');   // a welcome already on its way changes nothing
  assert.equal(ws.onmessage, null);
  await assert.rejects(client.list(), new RegExp(CLOSED_BY_PAGE));
});

test('parseVoice reads the relay credential, who is in voice, and a signal from a member', () => {
  assert.deepEqual(parseVoice(parseLine('VOICE QZXW turn 600 1700000600:ab12cd34ef56 SNN6KL4eTlBZEfLBXG8tb1kQ9Wc= turn:h:3478?transport=udp,turn:h:3478?transport=tcp')),
    { code: 'QZXW', kind: 'turn', ttl: 600, user: '1700000600:ab12cd34ef56', password: 'SNN6KL4eTlBZEfLBXG8tb1kQ9Wc=',
      urls: ['turn:h:3478?transport=udp', 'turn:h:3478?transport=tcp'] });
  assert.deepEqual(parseVoice(parseLine('VOICE QZXW on Bia')), { code: 'QZXW', kind: 'on', name: 'Bia' });
  assert.deepEqual(parseVoice(parseLine('VOICE QZXW off Bia')), { code: 'QZXW', kind: 'off', name: 'Bia' });
  assert.deepEqual(parseVoice(parseLine('VOICE QZXW from Bia offer eyJ9')), { code: 'QZXW', kind: 'signal', name: 'Bia', signal: 'offer', payload: 'eyJ9' });
  assert.equal(parseVoice(parseLine('VOICE QZXW mystery')), null);
});

test('LobbyClient sends voice lines without waiting and hands VOICE lines to onVoice', async () => {
  const { ws, client } = await connected();
  const seen = [];
  client.onVoice = (v) => seen.push(v);
  client.voiceOn();
  assert.equal(ws.sent.at(-1), 'VOICE on');
  client.voiceSignal('Bia', 'ice', 'eyJ9');
  assert.equal(ws.sent.at(-1), 'VOICE to Bia ice eyJ9');
  client.voiceOff();
  assert.equal(ws.sent.at(-1), 'VOICE off');
  ws.reply('VOICE QZXW on Bia');
  assert.deepEqual(seen, [{ code: 'QZXW', kind: 'on', name: 'Bia' }]);
  assert.equal(client.waiting.length, 0);
});

test('voice refusals go to onVoiceError and never refuse a request that waits', async () => {
  const { ws, client } = await connected();
  const voiceErrors = [], errors = [];
  client.onVoiceError = (t) => voiceErrors.push(t);
  client.onError = (t) => errors.push(t);
  const created = client.create('Ana', 5);
  client.voiceOn();
  ws.reply('ERROR voice is not available on this server');
  ws.reply('ERROR voice: signaling too fast');
  ws.reply('ERROR unknown command: VOICE');   // a server from before voice
  assert.equal(client.waiting.length, 1);
  ws.reply('CREATED QZXW');
  ws.reply('JOINED QZXW');
  ws.reply('SETTINGS QZXW stage=1 wins=0 mods=');
  assert.equal(await created, 'QZXW');
  assert.deepEqual(voiceErrors, ['voice is not available on this server', 'voice: signaling too fast', 'unknown command: VOICE']);
  assert.deepEqual(errors, []);
});

test('SETTINGS says when the owner turned voice off; set() sends voice=0 or 1', async () => {
  const { ws, client } = await connected();
  const seen = [];
  client.onSettings = (s) => seen.push(s);
  ws.reply('SETTINGS QZXW stage=1 wins=0 mods= voice=0');
  assert.deepEqual(seen.at(-1), { stage: '1', wins: '0', mods: '', voiceOff: true });
  ws.reply('SETTINGS QZXW stage=1 wins=0 mods=');
  assert.deepEqual(seen.at(-1), { stage: '1', wins: '0', mods: '' });
  const done = client.set({ voice: false });
  assert.equal(ws.sent.at(-1), 'SET voice=0');
  ws.reply('SETTINGS QZXW stage=1 wins=0 mods= voice=0');
  assert.equal((await done).voiceOff, true);
  client.set({ voice: true });
  assert.equal(ws.sent.at(-1), 'SET voice=1');
});

test('a refused SET voice= answers the SET, not the voice errors', async () => {
  const { ws, client } = await connected();
  const voiceErrors = [];
  client.onVoiceError = (t) => voiceErrors.push(t);
  const done = client.set({ voice: true });
  ws.reply('ERROR voice= takes 0 (off for the lobby) or 1 (on)');
  await assert.rejects(done, /voice= takes/);
  ws.reply('ERROR voice is off in this lobby');
  assert.deepEqual(voiceErrors, ['voice is off in this lobby']);
});

test('bigMapBlock says why a page keeps to its 64 MB build: no 128 MB build, a phone, under 4 GB, or software rendering', async () => {
  const { bigMapBlock } = await import('./lobby.js');
  const desktop = { navigator: { userAgent: 'Mozilla/5.0 (Macintosh)' }, matchMedia: () => ({ matches: false }), wotmSoftwareGl: 0 };
  const v = { wasm: 'aa', big: { wasm: 'bb', ram: 128 } };
  assert.equal(bigMapBlock(v, desktop), '');
  assert.equal(bigMapBlock({ wasm: 'aa' }, desktop), 'none');
  assert.equal(bigMapBlock(v, { ...desktop, navigator: { userAgent: 'Mozilla/5.0 (iPhone)' } }), 'phone');
  assert.equal(bigMapBlock(v, { ...desktop, navigator: { ...desktop.navigator, deviceMemory: 2 } }), 'memory');
  assert.equal(bigMapBlock(v, { ...desktop, wotmSoftwareGl: 1 }), 'gl');
  assert.equal(bigMapBlock(v, { ...desktop, wotmSoftwareGl: undefined, document: undefined }), '');   // no WebGL to ask: not refused for it
});

test('a phone opened with WOTM_BIGMAP_PHONE=1 may load big maps (on the stream only); off by default, and the other reasons still hold', async () => {
  const { bigMapBlock, helloRam } = await import('./lobby.js');
  const v = { wasm: 'aa', big: { wasm: 'bb', ram: 128 } };
  const phone = (search, extra = {}) => ({ navigator: { userAgent: 'Mozilla/5.0 (iPhone)', ...extra }, matchMedia: () => ({ matches: true }), location: { search }, wotmSoftwareGl: 0 });
  assert.equal(bigMapBlock(v, phone('')), 'phone');
  assert.equal(bigMapBlock(v, phone('?WOTM_BIGMAP_PHONE=0')), 'phone');
  assert.equal(bigMapBlock(v, phone('?world=1&WOTM_BIGMAP_PHONE=1')), '');
  assert.equal(helloRam(v, phone('?WOTM_BIGMAP_PHONE=1')), 128);
  assert.equal(bigMapBlock(v, phone('?WOTM_BIGMAP_PHONE=1', { deviceMemory: 2 })), 'memory');
  assert.equal(bigMapBlock({ wasm: 'aa' }, phone('?WOTM_BIGMAP_PHONE=1')), 'none');
});

test('phoneOwnGameOnBigMap: a phone must not run its own game on a big map, only draw the stream (MATCH thin=1)', async () => {
  const { phoneOwnGameOnBigMap } = await import('./lobby.js');
  const iphone = { navigator: { userAgent: 'Mozilla/5.0 (iPhone)' }, matchMedia: () => ({ matches: true }) };
  const mac = { navigator: { userAgent: 'Mozilla/5.0 (Macintosh)' }, matchMedia: () => ({ matches: false }) };
  assert.equal(phoneOwnGameOnBigMap({ bigmap: '1' }, iphone), true);
  assert.equal(phoneOwnGameOnBigMap({ bigmap: '1', thin: '1', join: '1' }, iphone), false);
  assert.equal(phoneOwnGameOnBigMap({ bigmap: '1', thin: '1', promote: '1' }, iphone), true);   // a stream-first seat that would switch to its game
  assert.equal(phoneOwnGameOnBigMap({ thin: '0' }, iphone), false);   // not a big map
  assert.equal(phoneOwnGameOnBigMap({ bigmap: '1' }, mac), false);
});

test('a page with the 128 MB build says ram=128 in its HELLO, and a MATCH on a big map (bigmap=1) asks the game for it (WOTM_BIGMAP)', async () => {
  const { helloRam } = await import('./lobby.js');
  const desktop = { navigator: { userAgent: 'Mozilla/5.0 (Macintosh)' }, matchMedia: () => ({ matches: false }) };
  const v = { wasm: 'aa', big: { wasm: 'bb', ram: 128 } };
  assert.equal(helloRam(v, desktop), 128);
  assert.equal(helloRam(v, { ...desktop, navigator: { ...desktop.navigator, deviceMemory: 8 } }), 128);
  assert.equal(helloRam({ wasm: 'aa' }, desktop), 0);   // only the 64 MB build: unsaid, which the server takes as 64
  assert.equal(helloRam(undefined, desktop), 0);
  // a phone, or a computer that says it has under 4 GB (navigator.deviceMemory), keeps to the 64 MB build: it says nothing
  assert.equal(helloRam(v, { navigator: { userAgent: 'Mozilla/5.0 (iPhone)' }, matchMedia: () => ({ matches: true }) }), 0);
  assert.equal(helloRam(v, { ...desktop, navigator: { ...desktop.navigator, deviceMemory: 2 } }), 0);
  // a browser that draws without the graphics card (software rendering, readSoftwareGl) cannot keep a big map's pace: 64 MB too
  assert.equal(helloRam(v, { ...desktop, wotmSoftwareGl: 1 }), 0);
  assert.equal(helloRam(v, { ...desktop, wotmSoftwareGl: 0 }), 128);
  const ws = new FakeSocket();
  new LobbyClient(ws, 'wl-1', { thin: true, ram: 128 });
  ws.open();
  assert.equal(ws.sent[0], `HELLO ${PROTOCOL} wl-1 rejoin=1 wire=${WIRE} thin=1 ram=128`);
  const plain = new FakeSocket();
  new LobbyClient(plain, 'wl-1', { ram: 0 });
  plain.open();
  assert.equal(plain.sent[0], `HELLO ${PROTOCOL} wl-1 rejoin=1 wire=${WIRE}`);
  assert.equal(matchEnv(parseLine(MATCH_LINE + ' bigmap=1').fields, 'wss://example.org/match').WOTM_BIGMAP, '1');
  assert.equal('WOTM_BIGMAP' in matchEnv(parseLine(MATCH_LINE).fields, 'wss://example.org/match'), false);
  // a fight past 16 monsters (MATCH past16=1, wotm_server --world-bigmap-monsters): the game forms it on the past-16 tables to draw it
  assert.equal(matchEnv(parseLine(MATCH_LINE + ' bigmap=1 thin=1 past16=1').fields, 'wss://example.org/match').WOTM_PAST16, '1');
  assert.equal('WOTM_PAST16' in matchEnv(parseLine(MATCH_LINE + ' bigmap=1').fields, 'wss://example.org/match'), false);
});

test('LobbyClient: a connection lost before the welcome is still reported as lost afterwards, not as closed by the page', async () => {
  const ws = new FakeSocket();
  const client = new LobbyClient(ws, 'wl-1');
  const ready = client.ready;
  ws.open();
  ws.close();   // the network dropped it
  await assert.rejects(ready, new RegExp(LOST_CONNECTION));
  await new Promise((r) => setTimeout(r, 0));   // the constructor's own close() after a refused ready has run
  await assert.rejects(client.list(), new RegExp(LOST_CONNECTION));
});

test('bigMapWording: a phone gets the phone wording for a big-map refusal with WOTM_BIGMAP_PHONE=1 too; another reason keeps its own', async () => {
  const { bigMapWording } = await import('./lobby.js');
  const v = { wasm: 'aa', big: { wasm: 'bb', ram: 128 } };
  const phone = (search) => ({ navigator: { userAgent: 'Mozilla/5.0 (iPhone)' }, matchMedia: () => ({ matches: true }), location: { search }, wotmSoftwareGl: 0 });
  const desktop = { navigator: { userAgent: 'Mozilla/5.0 (Macintosh)' }, matchMedia: () => ({ matches: false }), wotmSoftwareGl: 0 };
  assert.equal(bigMapWording(v, phone('')), 'phone');
  assert.equal(bigMapWording(v, phone('?WOTM_BIGMAP_PHONE=1')), 'phone');
  assert.equal(bigMapWording(v, desktop), '');
  assert.equal(bigMapWording(v, { ...desktop, wotmSoftwareGl: 1 }), 'gl');
});

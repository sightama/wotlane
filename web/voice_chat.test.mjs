// ABOUTME: Tests for web/voice_chat.js with stand-ins for the lobby, the transport, the mixer and the microphone: turning voice on and
// ABOUTME: off, the relay credential and its renewal, push to talk, proximity each frame, mutes, and receive-only. Run: node --test web/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { VoiceChat, RENEW_AT } from './voice_chat.js';

function stands({ mic = true, getMic = null } = {}) {
  const calls = [];
  const lobby = { voiceOn: () => calls.push('on'), voiceOff: () => calls.push('off'), voiceSignal: (...a) => calls.push(['signal', ...a]) };
  const transport = {
    peersSet: new Set(), hear: new Map(), sent: undefined,
    join(ice) { this.ice = ice; calls.push(['join', ice]); },
    updateIce(ice) { this.ice = ice; calls.push(['updateIce', ice]); },
    addPeer(n) { this.peersSet.add(n); }, removePeer(n) { this.peersSet.delete(n); this.onGone?.(n); },
    receive(...a) { calls.push(['receive', ...a]); },
    send(track) { this.sent = track; }, setHear(n, h) { this.hear.set(n, h); }, leave() { calls.push('leave'); this.peersSet.clear(); },
    peers() { return [...this.peersSet]; },
  };
  const mixer = {
    added: new Map(), muted: new Map(), sets: new Map(),
    add(n, s) { this.added.set(n, s); }, remove(n) { this.added.delete(n); }, names() { return [...this.added.keys()]; },
    set(n, v) { this.sets.set(n, v); }, setMuted(n, m) { this.muted.set(n, m); }, setVolume() {}, setMaster() {}, level: () => 0,
  };
  const track = { kind: 'audio', stopped: false, stop() { this.stopped = true; } };
  const timers = [];
  const chat = new VoiceChat({
    lobby, me: 'Ana', makeTransport: (opts) => { transport.opts = opts; return transport; }, mixer,
    getMic: getMic ? () => getMic(track) : mic ? async () => track : async () => { throw Object.assign(new Error('denied'), { name: 'NotAllowedError' }); },
    setTimer: (fn, ms) => { timers.push({ fn, ms }); return timers.length; }, clearTimer: (id) => { if (timers[id - 1]) timers[id - 1].cleared = true; },
  });
  return { chat, calls, lobby, transport, mixer, track, timers };
}

test('turning voice on asks for the microphone, then tells the lobby; the relay credential joins the transport', async () => {
  const { chat, calls, transport, timers } = stands();
  const state = await chat.start();
  assert.deepEqual(state, { on: true, mic: true, reason: '' });
  assert.equal(calls[0], 'on');
  chat.voice({ kind: 'turn', ttl: 600, user: 'u', password: 'p', urls: ['turn:h:3478?transport=udp'] });
  assert.deepEqual(transport.ice, [{ urls: ['turn:h:3478?transport=udp'], username: 'u', credential: 'p' }]);
  assert.equal(timers.at(-1).ms, 600 * 1000 * RENEW_AT);   // asks again before it runs out
  timers.at(-1).fn();
  assert.equal(calls.at(-1), 'on');
  chat.voice({ kind: 'turn', ttl: 600, user: 'u2', password: 'p2', urls: ['turn:h:3478?transport=udp'] });
  assert.deepEqual(calls.at(-1), ['updateIce', [{ urls: ['turn:h:3478?transport=udp'], username: 'u2', credential: 'p2' }]]);
  assert.equal(transport.opts.me, 'Ana');
  transport.opts.signal('Bia', 'ice', 'eyJ9');
  assert.deepEqual(calls.at(-1), ['signal', 'Bia', 'ice', 'eyJ9']);
});

test('no microphone: voice still turns on, receive only, with the reason', async () => {
  const { chat, calls } = stands({ mic: false });
  const state = await chat.start();
  assert.deepEqual(state, { on: true, mic: false, reason: 'blocked' });
  assert.equal(calls[0], 'on');
  chat.talk(true);   // nothing to send
});

test('members in voice become links; their audio goes to the mixer; signals reach the transport', async () => {
  const { chat, calls, transport, mixer } = stands();
  await chat.start();
  chat.voice({ kind: 'on', name: 'Bia' });
  assert.deepEqual(transport.peers(), ['Bia']);
  chat.voice({ kind: 'signal', name: 'Bia', signal: 'offer', payload: 'eyJ9' });
  assert.deepEqual(calls.at(-1), ['receive', 'Bia', 'offer', 'eyJ9']);
  transport.onRemote('Bia', { id: 'sb' });
  assert.equal(mixer.added.get('Bia').id, 'sb');
  chat.voice({ kind: 'off', name: 'Bia' });
  assert.deepEqual(transport.peers(), []);
  assert.equal(mixer.added.has('Bia'), false);
  chat.voice({ kind: 'on', name: 'Ana' });   // never a link to yourself
  assert.deepEqual(transport.peers(), []);
});

test('push to talk sends the microphone only while held', async () => {
  const { chat, transport, track } = stands();
  await chat.start();
  assert.equal(transport.sent, null);   // on, but nothing sent until the key is held
  chat.talk(true);
  assert.equal(transport.sent, track);
  assert.equal(chat.talking, true);
  chat.talk(false);
  assert.equal(transport.sent, null);
  chat.setOpenMic(true);   // open mic sends all the time
  assert.equal(transport.sent, track);
  chat.talk(false);
  assert.equal(transport.sent, track);
});

test('the microphone track is enabled only while it sends, so the browser\'s recording mark follows push to talk and mute', async () => {
  const { chat, track } = stands();
  await chat.start();
  assert.equal(track.enabled, false);
  chat.talk(true);
  assert.equal(track.enabled, true);
  chat.talk(false);
  assert.equal(track.enabled, false);
  chat.setOpenMic(true);
  assert.equal(track.enabled, true);
  chat.setMicMuted(true);
  assert.equal(track.enabled, false);
  chat.setMicMuted(false);
  assert.equal(track.enabled, true);
});

test('a muted microphone sends nothing, open mic or push to talk held, until it is unmuted', async () => {
  const { chat, transport, track } = stands();
  await chat.start();
  chat.setOpenMic(true);
  chat.setMicMuted(true);
  assert.equal(chat.micMuted, true);
  assert.equal(transport.sent, null);
  chat.setOpenMic(false);
  chat.talk(true);
  assert.equal(transport.sent, null);
  chat.setMicMuted(false);
  assert.equal(transport.sent, track);   // the key is still held
});

test('each frame sets every voice\'s gain and side, and tells a member when this page stops or starts hearing them', async () => {
  const { chat, transport, mixer } = stands();
  await chat.start();
  for (const n of ['Bia', 'Caio']) { chat.voice({ kind: 'on', name: n }); transport.onRemote(n, {}); }
  chat.setMatch({ names: ['Ana', 'Bia', 'Caio'], you: 0 });
  const space = { near: 100, far: 1000, hysteresis: 100, proximity: true };
  const positions = { slots: [[0, 0, 0], [0, 200, 0], [5000, 0, 0]], cam: { ok: true, pos: [0, -100, 0], fwd: [0, 1, 0], up: [0, 0, 1], right: [1, 0, 0] } };
  chat.tick(positions, space);
  assert.deepEqual(mixer.sets.get('Bia'), { gain: 0.5, pan: 0 });
  assert.equal(mixer.sets.get('Caio').gain, 0);
  assert.equal(transport.hear.get('Caio'), false);
  assert.equal(transport.hear.get('Bia'), true);
  chat.clearMatch();   // back in the lobby: flat, everyone heard
  chat.tick(null, space);
  assert.deepEqual(mixer.sets.get('Caio'), { gain: 1, pan: 0 });
  assert.equal(transport.hear.get('Caio'), true);
});

test('a muted member is not heard and is told so; unmuting follows proximity again', async () => {
  const { chat, transport, mixer } = stands();
  await chat.start();
  chat.voice({ kind: 'on', name: 'Bia' });
  transport.onRemote('Bia', {});
  chat.mute('Bia', true);
  assert.equal(mixer.muted.get('Bia'), true);
  assert.equal(transport.hear.get('Bia'), false);
  chat.tick(null, { near: 1, far: 2, hysteresis: 0, proximity: true });
  assert.equal(transport.hear.get('Bia'), false);   // the frame does not undo the mute
  chat.mute('Bia', false);
  assert.equal(transport.hear.get('Bia'), true);
  assert.equal(chat.isMuted('Bia'), false);
  chat.mute('Caio', true);   // a mute set before the member is in voice holds when they come
  chat.voice({ kind: 'on', name: 'Caio' });
  transport.onRemote('Caio', {});
  assert.equal(mixer.muted.get('Caio'), true);
});

test('turning voice off tells the lobby, closes every link and releases the microphone', async () => {
  const { chat, calls, track, timers, mixer, transport } = stands();
  await chat.start();
  chat.voice({ kind: 'turn', ttl: 600, user: 'u', password: 'p', urls: ['turn:h'] });
  chat.voice({ kind: 'on', name: 'Bia' });
  transport.onRemote('Bia', {});
  chat.stop();
  assert.ok(calls.includes('off') && calls.includes('leave'));
  assert.equal(track.stopped, true);
  assert.equal(timers.at(-1).cleared, true);
  assert.deepEqual(mixer.names(), []);
  assert.equal(chat.on, false);
  chat.voice({ kind: 'on', name: 'Caio' });   // lines that arrive after: ignored
  assert.deepEqual(transport.peers(), []);
});

test('turned off while the microphone prompt is open: the mic it gets afterwards is stopped at once and nothing is sent', async () => {
  let allow;
  const { chat, calls, transport, track } = stands({ getMic: (tr) => new Promise((resolve) => { allow = () => resolve(tr); }) });
  const started = chat.start();
  chat.stop();   // the player changed their mind (or left the lobby) before answering the prompt
  allow();       // then allowed the microphone
  assert.deepEqual(await started, { on: false, mic: false, reason: 'stopped' });
  assert.equal(track.stopped, true);   // the browser's mic indicator goes off
  assert.equal(chat.on, false);
  assert.ok(!calls.includes('on'));    // the server never hears of it
  assert.equal(transport.sent, undefined);
});

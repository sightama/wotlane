// ABOUTME: Tests for web/voice_ui.js's pure parts: this browser's voice preferences (mode, talk key, controller button), the keys the
// ABOUTME: world vote leaves to voice chat, and the mutes kept by player name. Run: node --test web/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { DEFAULT_SPACE } from './voice_space.js';
import { autoVoiceStart, loadMuted, saveMuted, saveVoicePref, talkVoteKeys, voicePrefs, voiceToast } from './voice_ui.js';
import { voteKeys } from './world.js';

const store = (o = {}) => ({ m: new Map(Object.entries(o)), getItem(k) { return this.m.get(k) ?? null; }, setItem(k, v) { this.m.set(k, String(v)); } });

const BASE = { openMic: false, hidden: false, declined: false, talkCode: 'KeyV', padButton: null };

test('voicePrefs: push to talk on V, no controller button and proximity by default, the radii this browser chose when they make sense', () => {
  assert.deepEqual(voicePrefs(store()), { ...BASE, space: { ...DEFAULT_SPACE } });
  assert.deepEqual(voicePrefs(null), { ...BASE, space: { ...DEFAULT_SPACE } });   // storage blocked
  const p = voicePrefs(store({ 'wotlane.voiceOpenMic': '1', 'wotlane.voiceProximity': '0', 'wotlane.voiceNear': '20', 'wotlane.voiceFar': '300' }));
  assert.deepEqual(p, { ...BASE, openMic: true, space: { ...DEFAULT_SPACE, proximity: false, near: 20, far: 300 } });
  const bad = voicePrefs(store({ 'wotlane.voiceNear': '500', 'wotlane.voiceFar': '300' }));   // near past far: both default
  assert.deepEqual(bad.space, { ...DEFAULT_SPACE });
  assert.deepEqual(voicePrefs(store({ 'wotlane.voiceFar': 'x' })).space, { ...DEFAULT_SPACE });
  const throwing = { getItem() { throw new Error('blocked'); } };
  assert.deepEqual(voicePrefs(throwing), { ...BASE, space: { ...DEFAULT_SPACE } });
});

test('voicePrefs: the talk key and the controller button this browser kept', () => {
  const p = voicePrefs(store({ 'wotlane.voiceTalkKey': 'KeyB', 'wotlane.voicePadButton': '16' }));
  assert.equal(p.talkCode, 'KeyB');
  assert.equal(p.padButton, 16);
  assert.equal(voicePrefs(store({ 'wotlane.voiceTalkKey': 'Escape', 'wotlane.voicePadButton': 'x' })).talkCode, 'KeyV');
});

test('saveVoicePref keeps a choice in this browser and tells this page\'s other voice controls', () => {
  const s = store();
  const told = [];
  const win = { dispatchEvent: (e) => told.push(e.type) , CustomEvent: class { constructor(type) { this.type = type; } } };
  saveVoicePref(s, win, 'TalkKey', 'KeyB');
  saveVoicePref(s, win, 'OpenMic', '1');
  assert.equal(voicePrefs(s).talkCode, 'KeyB');
  assert.equal(voicePrefs(s).openMic, true);
  assert.deepEqual(told, ['wotlane-voice', 'wotlane-voice']);
  saveVoicePref({ setItem() { throw new Error('blocked'); } }, win, 'OpenMic', '1');   // not kept, still told
  assert.equal(told.length, 3);
});

test('mutes are kept in this browser by player name, a convenience and not a guarantee', () => {
  const s = store();
  assert.deepEqual(loadMuted(s), new Set());
  saveMuted(s, new Set(['Bia', 'Caio']));
  assert.deepEqual(loadMuted(s), new Set(['Bia', 'Caio']));
  assert.deepEqual(loadMuted(store({ 'wotlane.voiceMuted': 'not json' })), new Set());
  assert.deepEqual(loadMuted(store({ 'wotlane.voiceMuted': '{"a":1}' })), new Set());
  saveMuted(s, new Set(Array.from({ length: 500 }, (_, i) => 'p' + i)));   // bounded
  assert.equal(loadMuted(s).size, 200);
  saveMuted(null, new Set(['x']));   // storage blocked: nothing kept, no error
});

test('the world vote never takes the talk key this browser chose (front.js adds it to the keys the vote skips)', () => {
  assert.deepEqual(talkVoteKeys(store()), ['V']);
  assert.deepEqual(voteKeys(2, talkVoteKeys(store())), ['X', 'B']);
  assert.deepEqual(talkVoteKeys(store({ 'wotlane.voiceTalkKey': 'KeyX' })), ['X']);
  assert.deepEqual(voteKeys(2, talkVoteKeys(store({ 'wotlane.voiceTalkKey': 'KeyX' }))), ['V', 'B']);
  assert.deepEqual(talkVoteKeys(store({ 'wotlane.voiceTalkKey': 'IntlBackslash' })), []);   // no game name: no vote key either
  const front = readFileSync(new URL('./front.js', import.meta.url), 'utf8');
  assert.match(front, /voteUsedKeys = \[\.\.\.boundKeys\([^)]*\), \.\.\.talkVoteKeys\(safeLocalStorage\(\)\)\]/);
  assert.match(front, /voteUsedKeys \?\?= \[\.\.\.boundKeys\([^)]*\), \.\.\.talkVoteKeys\(safeLocalStorage\(\)\)\]/);
});

test('safe mode: voice chat hidden in this browser until the player shows it again', () => {
  assert.equal(voicePrefs(store()).hidden, false);
  assert.equal(voicePrefs(store({ 'wotlane.voiceHidden': '1' })).hidden, true);
});

test('the page offers push to talk or open mic in the voice line and in a Voice tab of Settings, with the talk key and controller button', async () => {
  const html = readFileSync(new URL('./index.html', import.meta.url), 'utf8');
  const { TABS } = await import('./settings.js');
  assert.ok(TABS.some((t) => t.id === 'voice' && t.label === 'Voice'));
  for (const name of ['voiceMode', 'voiceModeSettings']) {
    assert.match(html, new RegExp(`<input type="radio" name="${name}" value="ptt"> Push to talk</label>`));
    assert.match(html, new RegExp(`<input type="radio" name="${name}" value="open"> Open mic \\(always on\\)</label>`));
  }
  assert.doesNotMatch(html, /id="voiceOpenMic"/);
  assert.match(html, /<section id="panel-voice" role="tabpanel" aria-labelledby="tab-voice" hidden>/);
  for (const id of ['voiceTalkKey', 'voiceTalkKeyReset', 'voicePadButton', 'voicePadClear', 'voiceHold', 'voiceTable']) assert.match(html, new RegExp(`id="${id}"`));
  assert.match(html, /<link rel="modulepreload" href="voice_keys.js">/);
});

test('joining asks for the microphone by itself, unless this browser said no or turned voice off, the browser blocks it, or voice is hidden', () => {
  const go = { hidden: false, declined: false, lobbyOff: false, supported: true, permission: 'prompt' };
  assert.equal(autoVoiceStart(go), true);
  assert.equal(autoVoiceStart({ ...go, permission: 'granted' }), true);
  assert.equal(autoVoiceStart({ ...go, permission: 'denied' }), false);   // the browser would refuse without asking: nothing to gain
  assert.equal(autoVoiceStart({ ...go, declined: true }), false);
  assert.equal(autoVoiceStart({ ...go, declined: true, permission: 'granted' }), false);   // the player turned it off: their choice stands
  assert.equal(autoVoiceStart({ ...go, hidden: true }), false);   // safe mode
  assert.equal(autoVoiceStart({ ...go, lobbyOff: true }), false);
  assert.equal(autoVoiceStart({ ...go, supported: false }), false);
});

test('voicePrefs: a refusal or a player turning voice off is kept', () => {
  assert.equal(voicePrefs(store()).declined, false);
  assert.equal(voicePrefs(store({ 'wotlane.voiceDeclined': '1' })).declined, true);
});

test('the toast after voice starts by itself says how to talk, or that the player can still hear', () => {
  assert.equal(voiceToast({ mic: true }, { openMic: false, talkCode: 'KeyV' }, false), 'Voice on: hold V to talk');
  assert.equal(voiceToast({ mic: true }, { openMic: false, talkCode: 'KeyB' }, false), 'Voice on: hold B to talk');
  assert.equal(voiceToast({ mic: true }, { openMic: false, talkCode: 'KeyV' }, true), 'Voice on: hold TALK to talk');
  // open mic never sends on its own: voice turned on by itself starts that player muted
  assert.equal(voiceToast({ mic: true }, { openMic: true, talkCode: 'KeyV' }, false), 'Voice on, mic muted (open mic): press Mute mic to unmute');
  assert.equal(voiceToast({ mic: true }, { openMic: true, talkCode: 'KeyV' }, true), 'Voice on, mic muted (open mic): press MIC to unmute');
  assert.equal(voiceToast({ mic: false, reason: 'blocked' }, { openMic: false, talkCode: 'KeyV' }, false), 'Mic blocked: you can still hear others');
  for (const reason of ['no mic', 'mic error']) assert.equal(voiceToast({ mic: false, reason }, { openMic: false, talkCode: 'KeyV' }, false), 'No microphone found: you can still hear others');
});

test('the game\'s stage has a voice menu: on or off, push to talk or open mic, mute, hide', () => {
  const html = readFileSync(new URL('./index.html', import.meta.url), 'utf8');
  const hud = html.slice(html.indexOf('<div id="voiceHud"'), html.indexOf('<button id="voiceTalk"'));
  assert.match(hud, /<div id="voiceHud" hidden>/);
  assert.match(hud, /<button id="voiceMenu" type="button" aria-expanded="false" aria-controls="voiceSheet">Voice<\/button>/);
  assert.match(hud, /<div id="voiceSheet" hidden role="group" aria-label="Voice chat">/);
  for (const id of ['voiceSheetToggle', 'voiceSheetHide', 'voiceSheetClose', 'voiceMic', 'voiceBadge']) assert.match(hud, new RegExp(`id="${id}"`));
  assert.match(hud, /<input type="radio" name="voiceModeHud" value="ptt"> Push to talk<\/label>/);
  assert.match(hud, /<input type="radio" name="voiceModeHud" value="open"> Open mic \(always on\)<\/label>/);
});

test('voice turned on with no tap behind it (the reload at each world city) starts its audio on the first press of any kind: a touch\'s pointerdown is no user activation on a phone, its touchend and click are', async () => {
  const { WAKE_EVENTS } = await import('./voice_ui.js');
  for (const type of ['pointerdown', 'keydown', 'touchend', 'click']) assert.ok(WAKE_EVENTS.includes(type), type);
  const src = readFileSync(new URL('./voice_ui.js', import.meta.url), 'utf8');
  assert.match(src, /for \(const type of WAKE_EVENTS\) on\(win, type, wake, true\);/);
});

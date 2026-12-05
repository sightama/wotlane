// ABOUTME: Tests for web/voice_ui.js's pure parts: this browser's voice preferences, the push-to-talk key, and the mutes kept by
// ABOUTME: player name. Run: node --test web/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { DEFAULT_SPACE } from './voice_space.js';
import { isTalkKey, loadMuted, saveMuted, voicePrefs } from './voice_ui.js';

const store = (o = {}) => ({ m: new Map(Object.entries(o)), getItem(k) { return this.m.get(k) ?? null; }, setItem(k, v) { this.m.set(k, String(v)); } });

test('voicePrefs: push to talk and proximity by default, the radii this browser chose when they make sense', () => {
  assert.deepEqual(voicePrefs(store()), { openMic: false, space: { ...DEFAULT_SPACE } });
  assert.deepEqual(voicePrefs(null), { openMic: false, space: { ...DEFAULT_SPACE } });   // storage blocked
  const p = voicePrefs(store({ 'wotlane.voiceOpenMic': '1', 'wotlane.voiceProximity': '0', 'wotlane.voiceNear': '20', 'wotlane.voiceFar': '300' }));
  assert.deepEqual(p, { openMic: true, space: { ...DEFAULT_SPACE, proximity: false, near: 20, far: 300 } });
  const bad = voicePrefs(store({ 'wotlane.voiceNear': '500', 'wotlane.voiceFar': '300' }));   // near past far: both default
  assert.deepEqual(bad.space, { ...DEFAULT_SPACE });
  assert.deepEqual(voicePrefs(store({ 'wotlane.voiceFar': 'x' })).space, { ...DEFAULT_SPACE });
  const throwing = { getItem() { throw new Error('blocked'); } };
  assert.deepEqual(voicePrefs(throwing), { openMic: false, space: { ...DEFAULT_SPACE } });
});

test('isTalkKey: V, not while typing in a field, not with a modifier', () => {
  const field = { tagName: 'INPUT' };
  assert.equal(isTalkKey({ code: 'KeyV', target: { tagName: 'CANVAS' } }), true);
  assert.equal(isTalkKey({ code: 'KeyV', target: field }), false);
  assert.equal(isTalkKey({ code: 'KeyV', target: { tagName: 'TEXTAREA' } }), false);
  assert.equal(isTalkKey({ code: 'KeyV', target: { tagName: 'DIV', isContentEditable: true } }), false);
  assert.equal(isTalkKey({ code: 'KeyV', ctrlKey: true, target: {} }), false);
  assert.equal(isTalkKey({ code: 'KeyV', metaKey: true, target: {} }), false);
  assert.equal(isTalkKey({ code: 'KeyB', target: {} }), false);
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

// ABOUTME: Tests for web/volume.js: the page's master volume sits on every AudioContext's output as a GainNode, so the game's sound
// ABOUTME: (raylib's script processor, the sound worklet, the narrator) and the boot movies all follow one slider, remembered per browser.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { DEFAULT_LEVEL, clampLevel, installMasterVolume } from './volume.js';

// a stand-in for the browser's AudioContext: a real destination on the prototype, createGain() makes gain nodes that record connections
function fakeWindow() {
  class FakeContext {
    constructor(options) { this.options = options; this.made = []; }
    get destination() { return FakeContext.realDestination; }
    createGain() {
      const g = { gain: { value: 1 }, connected: null, connect(to) { this.connected = to; } };
      this.made.push(g);
      return g;
    }
  }
  FakeContext.realDestination = { real: true };
  return { AudioContext: FakeContext, FakeContext };
}

test('clampLevel: whole numbers 0 to 100, the default for anything else', () => {
  assert.equal(clampLevel('50'), 50);
  assert.equal(clampLevel(0), 0);
  assert.equal(clampLevel(100), 100);
  assert.equal(clampLevel(150), 100);
  assert.equal(clampLevel(-5), 0);
  assert.equal(clampLevel(33.7), 34);
  assert.equal(clampLevel('loud'), DEFAULT_LEVEL);
  assert.equal(clampLevel(null), DEFAULT_LEVEL);
  assert.equal(clampLevel(undefined), DEFAULT_LEVEL);
  assert.equal(DEFAULT_LEVEL, 100);
});

test('a context made after install sends its output through a gain at the level, and keeps the constructor options', () => {
  const win = fakeWindow();
  const volume = installMasterVolume(win, { level: 70 });
  const ctx = new win.AudioContext({ sampleRate: 48000 });
  assert.deepEqual(ctx.options, { sampleRate: 48000 });
  assert.equal(ctx.made.length, 1);
  const gain = ctx.made[0];
  assert.equal(ctx.destination, gain, 'what nodes connect to is the master gain');
  assert.equal(gain.connected, win.FakeContext.realDestination, 'the gain plays into the real output');
  assert.equal(gain.gain.value, 0.7);
  assert.equal(volume.level, 70);
});

test('set() moves every open context and the ones made later; 0 is silence, 100 is unity', () => {
  const win = fakeWindow();
  const volume = installMasterVolume(win);
  assert.equal(volume.level, DEFAULT_LEVEL);
  const a = new win.AudioContext();
  assert.equal(a.made[0].gain.value, 1);
  volume.set(0);
  assert.equal(a.made[0].gain.value, 0);
  const b = new win.AudioContext();
  assert.equal(b.made[0].gain.value, 0);
  volume.set('45');
  assert.equal(a.made[0].gain.value, 0.45);
  assert.equal(b.made[0].gain.value, 0.45);
  assert.equal(volume.level, 45);
  volume.set(999);
  assert.equal(volume.level, 100);
  assert.equal(b.made[0].gain.value, 1);
});

test('media elements given to set follow the level too (the boot movies play in a video element)', () => {
  const win = fakeWindow();
  const video = { volume: 1 };
  const volume = installMasterVolume(win, { level: 30, media: [video] });
  assert.equal(video.volume, 0.3);
  volume.set(0);
  assert.equal(video.volume, 0);
});

test('a listener hears each change once, with the new level', () => {
  const win = fakeWindow();
  const volume = installMasterVolume(win, { level: 80 });
  const heard = [];
  volume.onChange((level) => heard.push(level));
  volume.set(50);
  volume.set(50);   // the same level again is no change
  volume.set(10);
  assert.deepEqual(heard, [50, 10]);
});

test('composes with another wrapper of AudioContext installed before or after (movies.js holds contexts the same way)', () => {
  const win = fakeWindow();
  const seen = [];
  const Before = win.AudioContext;
  win.AudioContext = class extends Before { constructor(...a) { super(...a); seen.push('before'); } };
  const volume = installMasterVolume(win, { level: 50 });
  const After = win.AudioContext;
  win.AudioContext = class extends After { constructor(...a) { super(...a); seen.push('after'); } };
  const ctx = new win.AudioContext();
  assert.deepEqual(seen, ['before', 'after']);
  assert.equal(ctx.destination.gain.value, 0.5);
  volume.set(20);
  assert.equal(ctx.destination.gain.value, 0.2);
});

test('a window without AudioContext gets a volume that only remembers the level', () => {
  const volume = installMasterVolume({}, { level: 60 });
  assert.equal(volume.level, 60);
  volume.set(10);
  assert.equal(volume.level, 10);
});

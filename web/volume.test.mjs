// ABOUTME: Tests for web/volume.js: the page's master volume is a GainNode between every node that connects to an AudioContext's
// ABOUTME: destination and the destination itself, so the game's sound (raylib's script processor, the sound worklet, the narrator) and
// ABOUTME: the boot movies all follow one slider, remembered per browser. The destination itself stays the browser's.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { DEFAULT_LEVEL, clampLevel, installMasterVolume } from './volume.js';

// a stand-in for the browser's Web Audio: contexts own a real destination node, nodes record what they connect to
function fakeWindow() {
  class AudioNode {
    constructor(context) { this.context = context; this.connections = []; this.inputs = []; }
    connect(to, ...rest) {
      if (to.context !== this.context) throw new Error('InvalidAccessError: another context');
      this.connections.push(to); to.inputs.push(this); this.lastArgs = rest; return to;
    }
    disconnect(...args) {
      this.disconnectArgs = args;   // what the browser was asked: disconnect() and disconnect(undefined) are not the same call
      const from = args[0];
      for (const c of this.connections) if (from === undefined || c === from) c.inputs = c.inputs.filter((n) => n !== this);
      this.connections = from === undefined ? [] : this.connections.filter((c) => c !== from);
    }
  }
  class AudioDestinationNode extends AudioNode {
    constructor(context) { super(context); this.maxChannelCount = 2; }
  }
  class GainNode extends AudioNode {
    constructor(context) { super(context); this.gain = { value: 1 }; }
  }
  class AudioContext {
    constructor(options) { this.options = options; this.destination = new AudioDestinationNode(this); this.state = 'running'; }
    createGain() { return new GainNode(this); }
    close() { this.state = 'closed'; }
  }
  class OfflineAudioContext extends AudioContext {}
  return { AudioNode, AudioDestinationNode, GainNode, AudioContext, OfflineAudioContext };
}

const gainBefore = (ctx) => ctx.destination.inputs;   // nothing connects to the destination but the master gain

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

test('a node that connects to the destination lands on a gain at the level, which plays into the real destination', () => {
  const win = fakeWindow();
  const volume = installMasterVolume(win, { level: 70 });
  const ctx = new win.AudioContext({ sampleRate: 48000 });
  assert.ok(ctx.destination instanceof win.AudioDestinationNode, 'the destination is still the browser\'s');
  assert.equal(ctx.destination.maxChannelCount, 2);
  const source = new win.AudioNode(ctx);
  assert.equal(source.connect(ctx.destination, 0, 0), ctx.destination, 'connect gives back what the caller passed, as the spec says');
  const [gain] = source.connections;
  assert.ok(gain instanceof win.GainNode);
  assert.deepEqual(source.lastArgs, [0, 0], 'the other arguments pass through');
  assert.equal(gain.gain.value, 0.7);
  assert.deepEqual(gain.connections, [ctx.destination]);
  assert.equal(volume.level, 70);
});

test('one gain per context, shared by every node of that context; another context has its own', () => {
  const win = fakeWindow();
  installMasterVolume(win, { level: 50 });
  const a = new win.AudioContext(), b = new win.AudioContext();
  const n1 = new win.AudioNode(a), n2 = new win.AudioNode(a), n3 = new win.AudioNode(b);
  n1.connect(a.destination); n2.connect(a.destination); n3.connect(b.destination);
  assert.equal(n1.connections[0], n2.connections[0]);
  assert.notEqual(n1.connections[0], n3.connections[0]);
  assert.equal(gainBefore(a).length, 1);
  assert.equal(gainBefore(b).length, 1);
});

test('a connection to any other node is untouched; disconnect(destination) undoes the redirected connection', () => {
  const win = fakeWindow();
  installMasterVolume(win);
  const ctx = new win.AudioContext();
  const filter = new win.AudioNode(ctx), source = new win.AudioNode(ctx);
  source.connect(filter);
  assert.deepEqual(source.connections, [filter]);
  source.connect(ctx.destination);
  source.disconnect(ctx.destination);
  assert.deepEqual(source.connections, [filter]);
  source.disconnect();
  assert.deepEqual(source.connections, []);
  assert.deepEqual(source.disconnectArgs, [], 'disconnect() reaches the browser with no argument (undefined would mean output 0)');
  source.connect(ctx.destination);
  source.disconnect(ctx.destination, 0, 0);
  assert.deepEqual(source.disconnectArgs, [gainBefore(ctx)[0], 0, 0]);
  source.connect(filter);
  source.disconnect(1);
  assert.deepEqual(source.disconnectArgs, [1]);
});

test('an offline context renders without the volume, and a node of another context is handed to the browser as it is', () => {
  const win = fakeWindow();
  installMasterVolume(win, { level: 20 });
  const offline = new win.OfflineAudioContext();
  const source = new win.AudioNode(offline);
  source.connect(offline.destination);
  assert.deepEqual(source.connections, [offline.destination]);
  assert.equal(gainBefore(offline).length, 1);
  const live = new win.AudioContext();
  assert.throws(() => new win.AudioNode(live).connect(offline.destination), /another context/);
  assert.equal(gainBefore(offline).length, 1, 'no master gain was made for the refused connection');
});

test('set() moves every open context and the ones made later; 0 is silence, 100 is unity', () => {
  const win = fakeWindow();
  const volume = installMasterVolume(win);
  assert.equal(volume.level, DEFAULT_LEVEL);
  const a = new win.AudioContext();
  new win.AudioNode(a).connect(a.destination);
  const gainA = gainBefore(a)[0];
  assert.equal(gainA.gain.value, 1);
  volume.set(0);
  assert.equal(gainA.gain.value, 0);
  const b = new win.AudioContext();
  new win.AudioNode(b).connect(b.destination);
  const gainB = gainBefore(b)[0];
  assert.equal(gainB.gain.value, 0);
  volume.set('45');
  assert.equal(gainA.gain.value, 0.45);
  assert.equal(gainB.gain.value, 0.45);
  assert.equal(volume.level, 45);
  volume.set(999);
  assert.equal(volume.level, 100);
  assert.equal(gainB.gain.value, 1);
});

test('a closed context is forgotten on the next change (the page makes a context per movie and per game)', () => {
  const win = fakeWindow();
  const volume = installMasterVolume(win);
  const a = new win.AudioContext(), b = new win.AudioContext();
  new win.AudioNode(a).connect(a.destination);
  new win.AudioNode(b).connect(b.destination);
  assert.equal(volume.gains.length, 2);
  a.close();
  volume.set(30);
  assert.equal(volume.gains.length, 1);
  assert.equal(gainBefore(b)[0].gain.value, 0.3);
});

test('media elements given to set follow the level too (the boot movies play in a video element); a missing one is skipped', () => {
  const win = fakeWindow();
  const video = { volume: 1 };
  const volume = installMasterVolume(win, { level: 30, media: [video, null, undefined] });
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

test('leaves AudioContext itself alone (movies.js wraps it to hold contexts; Safari has only webkitAudioContext)', () => {
  const win = fakeWindow();
  const Before = win.AudioContext;
  installMasterVolume(win);
  assert.equal(win.AudioContext, Before);
  const ctx = new Before();
  new win.AudioNode(ctx).connect(ctx.destination);
  assert.equal(gainBefore(ctx).length, 1);
});

test('a window without Web Audio gets a volume that only remembers the level', () => {
  const volume = installMasterVolume({}, { level: 60 });
  assert.equal(volume.level, 60);
  volume.set(10);
  assert.equal(volume.level, 10);
});

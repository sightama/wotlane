// ABOUTME: Tests for web/voice_mixer.js with a stand-in AudioContext: each voice's chain (volume, proximity, side, master), ramps,
// ABOUTME: mutes, the speaking level and teardown. Run: node --test web/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { RAMP_S, VoiceMixer } from './voice_mixer.js';

class Param {
  constructor(v) { this.value = v; this.targets = []; }
  setTargetAtTime(v, t, tc) { this.targets.push([v, t, tc]); this.value = v; }
}
class Node {
  constructor(kind, ctx) { this.kind = kind; this.ctx = ctx; this.outs = []; this.disconnected = false; }
  connect(n) { this.outs.push(n); return n; }
  disconnect() { this.disconnected = true; this.outs = []; }
}
class FakeCtx {
  constructor() { this.currentTime = 5; this.destination = new Node('destination', this); this.nodes = []; this.state = 'running'; }
  track(n) { this.nodes.push(n); return n; }
  createGain() { const n = new Node('gain', this); n.gain = new Param(1); return this.track(n); }
  createStereoPanner() { const n = new Node('panner', this); n.pan = new Param(0); return this.track(n); }
  createAnalyser() { const n = new Node('analyser', this); n.fftSize = 4; n.getFloatTimeDomainData = (a) => { const s = n.samples ?? [0]; for (let i = 0; i < a.length; ++i) a[i] = s[i % s.length]; }; return this.track(n); }
  createMediaStreamSource(stream) { const n = new Node('source', this); n.stream = stream; return this.track(n); }
}

function chainFrom(node) {
  const kinds = [];
  for (let n = node; n; n = n.outs.find((o) => o.kind !== 'analyser')) kinds.push(n.kind);
  return kinds;
}

test('a voice goes source, volume, proximity, side, master, speakers; a muted element keeps Chrome feeding it', () => {
  const ctx = new FakeCtx();
  const elements = [];
  const m = new VoiceMixer(ctx, { attach: (stream) => { const el = { stream, muted: true, removed: false, remove() { this.removed = true; } }; elements.push(el); return el; } });
  m.add('Bia', { id: 's1' });
  const src = ctx.nodes.find((n) => n.kind === 'source');
  assert.deepEqual(chainFrom(src), ['source', 'gain', 'gain', 'panner', 'gain', 'destination']);
  assert.ok(src.outs.some((n) => n.kind === 'analyser'));
  assert.equal(elements[0].stream.id, 's1');
  assert.deepEqual(m.names(), ['Bia']);
  m.add('Bia', { id: 's2' });   // a new stream for the same member replaces the old chain
  assert.equal(elements[0].removed, true);
  assert.equal(src.disconnected, true);
  m.remove('Bia');
  assert.equal(elements[1].removed, true);
  assert.deepEqual(m.names(), []);
});

test('proximity and side ramp to their new values; mute and volume are the member\'s own', () => {
  const ctx = new FakeCtx();
  const m = new VoiceMixer(ctx, { attach: () => ({ remove() {} }) });
  m.add('Bia', {});
  const [, volume, prox] = ctx.nodes.filter((n) => n.kind === 'gain');   // the master comes first
  const pan = ctx.nodes.find((n) => n.kind === 'panner');
  m.set('Bia', { gain: 0.25, pan: -0.5 });
  assert.deepEqual(prox.gain.targets.at(-1), [0.25, 5, RAMP_S]);
  assert.deepEqual(pan.pan.targets.at(-1), [-0.5, 5, RAMP_S]);
  m.setVolume('Bia', 1.5);
  assert.equal(volume.gain.targets.at(-1)[0], 1.5);
  m.setMuted('Bia', true);
  assert.equal(volume.gain.targets.at(-1)[0], 0);
  m.setVolume('Bia', 0.5);   // still muted
  assert.equal(volume.gain.targets.at(-1)[0], 0);
  m.setMuted('Bia', false);
  assert.equal(volume.gain.targets.at(-1)[0], 0.5);
  m.set('Nobody', { gain: 1, pan: 0 });   // unknown: nothing happens
});

test('the master volume and the speaking level', () => {
  const ctx = new FakeCtx();
  const m = new VoiceMixer(ctx, { attach: () => ({ remove() {} }) });
  m.add('Bia', {});
  const master = ctx.nodes.filter((n) => n.kind === 'gain')[0];
  m.setMaster(0.3);
  assert.equal(master.gain.targets.at(-1)[0], 0.3);
  const an = ctx.nodes.find((n) => n.kind === 'analyser');
  an.samples = [0.5, -0.5, 0.5, -0.5];
  assert.equal(m.level('Bia'), 0.5);
  assert.equal(m.level('Nobody'), 0);
});

test('heard is the level after volume, proximity and side: what reaches the master', () => {
  const ctx = new FakeCtx();
  const m = new VoiceMixer(ctx, { attach: () => ({ remove() {} }) });
  m.add('Bia', {});
  const side = ctx.nodes.find((n) => n.kind === 'panner');
  const out = side.outs.find((n) => n.kind === 'analyser');
  assert.ok(out, 'an analyser taps the side node');
  out.samples = [0.25, -0.25];
  assert.equal(m.heard('Bia'), 0.25);
  assert.equal(m.heard('Nobody'), 0);
});

test('gainOf is the proximity gain the chain is set to (what the page applied this frame)', () => {
  const ctx = new FakeCtx();
  const m = new VoiceMixer(ctx, { attach: () => ({ remove() {} }) });
  m.add('Bia', {});
  m.set('Bia', { gain: 0.3, pan: 0 });
  assert.equal(m.gainOf('Bia'), 0.3);
  assert.equal(m.gainOf('Nobody'), null);
});

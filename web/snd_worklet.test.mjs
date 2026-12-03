// ABOUTME: Tests for web/snd_worklet.js, the AudioWorklet that plays the sound the game thread mixes: it reads frames from a ring in the
// ABOUTME: wasm memory, waits for a small head start, counts underruns and overruns, and reports the loudness it played. Run: node --test web/
import { test } from 'node:test';
import assert from 'node:assert/strict';

let registered = null;
globalThis.AudioWorkletProcessor = class { constructor() { this.port = { posted: [], postMessage(m) { this.posted.push(m); }, onmessage: null }; } };
globalThis.registerProcessor = (name, cls) => { registered = { name, cls }; };
const { WotmSoundProcessor, RING_HEADER } = await import('./snd_worklet.js');

const FRAMES = 1024;   // ring capacity in frames
const PREBUFFER = 256;
// A ring in a plain buffer, laid out as the game's: the counters (written, read) then the frames
function makeRing(start = 0) {
  const buffer = new ArrayBuffer(RING_HEADER + FRAMES * 4);
  const ctl = new Uint32Array(buffer, 0, 2);
  const pcm = new Int16Array(buffer, RING_HEADER, FRAMES * 2);
  ctl[0] = ctl[1] = start;   // both counters, as the game leaves them
  const push = (frames) => {   // what the game thread does: write the frames, then publish the counter
    let w = Atomics.load(ctl, 0);
    for (const [l, r] of frames) {
      const at = (w % FRAMES) * 2;
      pcm[at] = l;
      pcm[at + 1] = r;
      w = (w + 1) >>> 0;
    }
    Atomics.store(ctl, 0, w);
  };
  const processor = new WotmSoundProcessor({ processorOptions: { buffer, ringPtr: 0, frames: FRAMES, prebuffer: PREBUFFER } });
  const quantum = () => {
    const out = [new Float32Array(128), new Float32Array(128)];
    processor.process([], [out]);
    return out;
  };
  return { buffer, ctl, push, processor, quantum };
}
const ramp = (n, from = 0) => Array.from({ length: n }, (_, i) => [from + i, -(from + i)]);

test('the processor registers itself under the name the page asks for', () => {
  assert.equal(registered.name, 'wotm-sound');
  assert.equal(registered.cls, WotmSoundProcessor);
});

test('it plays silence until the game thread is a small head start ahead, then plays the frames in order, left and right', () => {
  const r = makeRing();
  r.push(ramp(100));
  let out = r.quantum();
  assert.ok(out[0].every((s) => s === 0), 'under the head start: silence');
  assert.equal(r.processor.stats.underruns, 0, 'before the first sound is not an underrun');
  r.push(ramp(400, 100));
  out = r.quantum();
  assert.equal(out[0][0], 0);
  assert.equal(out[0][127], 127 / 32768);
  assert.equal(out[1][127], -127 / 32768);
  out = r.quantum();
  assert.equal(out[0][0], 128 / 32768);
});

test('when the ring runs dry it plays what is left, counts one underrun and waits for the head start again', () => {
  const r = makeRing();
  r.push(ramp(PREBUFFER + 100));
  r.quantum();
  r.quantum();   // 256 played, 100 left
  const out = r.quantum();
  assert.equal(out[0][99], (PREBUFFER + 99) / 32768);
  assert.equal(out[0][100], 0);
  assert.equal(r.processor.stats.underruns, 1);
  r.push(ramp(50, 1000));
  assert.ok(r.quantum()[0].every((s) => s === 0), 'waiting for the head start');
  assert.equal(r.processor.stats.underruns, 1, 'waiting is not another underrun');
});

test('a game thread that got more than the ring ahead is caught up to: the newest frames play, one overrun is counted', () => {
  const r = makeRing();
  r.push(ramp(FRAMES + 300));   // 300 frames past the capacity
  const out = r.quantum();
  assert.equal(r.processor.stats.overruns, 1);
  const first = Math.round(out[0][0] * 32768);
  assert.ok(first >= 300 && first <= FRAMES + 300 - PREBUFFER, `played from frame ${first}, a recent one`);
  assert.equal(Math.round(out[0][1] * 32768), first + 1, 'in order from there');
});

test('the counters wrap at 2^32 without a glitch', () => {
  const r = makeRing(0xFFFFFF00);
  r.push(ramp(PREBUFFER + 256));   // crosses the wrap
  const a = r.quantum();
  const b = r.quantum();
  const c = r.quantum();
  assert.equal(r.processor.stats.underruns, 0);
  assert.equal(Math.round(a[0][127] * 32768), 127);
  assert.equal(Math.round(b[0][0] * 32768), 128);
  assert.equal(Math.round(c[0][0] * 32768), 256);
});

test('about every 250 ms of sound it posts its counters to the page and starts counting again', () => {
  const r = makeRing();
  r.push(ramp(PREBUFFER));
  let quanta = 0;
  while (r.processor.port.posted.length === 0 && quanta < 400) {
    r.push(ramp(128, quanta * 128));
    r.quantum();
    ++quanta;
  }
  const m = r.processor.port.posted[0];
  assert.ok(quanta >= 90 && quanta <= 100, `posted after ${quanta} quanta (about 250 ms at 48 kHz)`);
  assert.deepEqual(Object.keys(m).sort(), ['buffers', 'frames', 'maxQueued', 'overruns', 'peak', 'sumSquares', 'underruns']);
  assert.equal(m.buffers, quanta);
  assert.equal(m.underruns, 0);
  assert.equal(r.processor.stats.buffers, 0, 'the next report starts from zero');
});

test('a game thread that laps the ring while a quantum is being read: that quantum is silence, the ring is caught up to, one overrun', () => {
  const r = makeRing();
  r.push(ramp(PREBUFFER + 128));
  const real = r.processor.loadWritten.bind(r.processor);
  let calls = 0;
  r.processor.loadWritten = () => (++calls === 1 ? real() : (real() + FRAMES + 10) >>> 0);   // the counter jumped past the ring after the copy
  const out = r.quantum();
  assert.ok(out[0].every((s) => s === 0) && out[1].every((s) => s === 0), 'what was copied may be torn: not played');
  assert.equal(r.processor.stats.overruns, 1);
});

test('a mono output gets the two channels mixed, not the right channel written over the left', () => {
  const r = makeRing();
  r.push(ramp(PREBUFFER + 128, 1000));   // left 1000.., right -1000..
  const out = [new Float32Array(128)];
  r.processor.process([], [out]);
  assert.ok(out[0].every((s) => s === 0), 'left and right cancel');
  const r2 = makeRing();
  r2.push(Array.from({ length: PREBUFFER + 128 }, () => [4000, 2000]));
  const out2 = [new Float32Array(128)];
  r2.processor.process([], [out2]);
  assert.equal(Math.round(out2[0][0] * 32768), 3000);
});

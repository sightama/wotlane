// ABOUTME: Tests for web/snd_worklet.js, the AudioWorklet that plays the sound the game thread mixes: it reads frames from a ring in the
// ABOUTME: wasm memory, waits for a small head start, counts underruns and overruns, and reports the loudness it played. Run: node --test web/
import { test } from 'node:test';
import assert from 'node:assert/strict';

let registered = null;
globalThis.AudioWorkletProcessor = class { constructor() { this.port = { posted: [], postMessage(m) { this.posted.push(m); }, onmessage: null }; } };
globalThis.registerProcessor = (name, cls) => { registered = { name, cls }; };
globalThis.currentFrame = 0;   // the audio thread's frame count (AudioWorkletGlobalScope): the tests move it as the audio thread would
const { WotmSoundProcessor, RING_HEADER } = await import('./snd_worklet.js');

const FRAMES = 1024;   // ring capacity in frames (the tests of a small ring)
const PREBUFFER = 256;
// A ring in a plain buffer, laid out as the game's: the counters (written, read) then the frames
function makeRing(start = 0, { frames: FRAMES = 1024, prebuffer: PREBUFFER = 256, maxPrebuffer, ahead } = {}) {
  const buffer = new ArrayBuffer(RING_HEADER + FRAMES * 4);
  const ctl = new Uint32Array(buffer, 0, 2);
  const pcm = new Int16Array(buffer, RING_HEADER, FRAMES * 2);
  ctl[0] = ctl[1] = start;   // both counters, as the game leaves them
  const push = (frames) => {   // what the game thread does: write the frames (as many as fit: it never writes over unread ones), then publish the counter
    let w = Atomics.load(ctl, 0);
    const room = FRAMES - ((w - Atomics.load(ctl, 1)) >>> 0);
    for (const [l, r] of frames.slice(0, Math.max(room, 0))) {
      const at = (w % FRAMES) * 2;
      pcm[at] = l;
      pcm[at + 1] = r;
      w = (w + 1) >>> 0;
    }
    Atomics.store(ctl, 0, w);
  };
  const processor = new WotmSoundProcessor({ processorOptions: { buffer, ringPtr: 0, frames: FRAMES, prebuffer: PREBUFFER, maxPrebuffer, ahead } });
  const quantum = () => {
    const out = [new Float32Array(128), new Float32Array(128)];
    processor.process([], [out]);
    globalThis.currentFrame += 128;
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

test('a ring that filled up while nothing read it (a hidden tab) holds stale sound: the worklet skips to the newest, one overrun', () => {
  const r = makeRing();
  r.quantum();
  globalThis.currentFrame += 96000;   // the audio thread did not run for two seconds
  r.push(ramp(900));   // 900 of 1024: the writer stops there (it never writes over unread frames), more than a quarter is stale
  const out = r.quantum();
  assert.equal(r.processor.stats.overruns, 1);
  const first = Math.round(out[0][0] * 32768);
  assert.ok(first >= 900 - PREBUFFER * 2 - 1 && first <= 900 - PREBUFFER, `played from frame ${first}, a recent one`);
  assert.equal(Math.round(out[0][1] * 32768), first + 1, 'in order from there');
});

test('a burst that fills the ring while the worklet is running is played, not skipped (the game catching up after a long frame)', () => {
  const r = makeRing();
  r.push(ramp(PREBUFFER));
  r.quantum();
  r.push(ramp(800));   // 900 queued: more than the stale limit, but the worklet has been reading all along
  const out = r.quantum();
  assert.equal(r.processor.stats.overruns, 0);
  assert.equal(Math.round(out[0][0] * 32768), 128, 'the next frames in order, nothing dropped');
});

// A game thread that makes one 800-frame frame per 16.7 ms and now and then takes `stallMs` over one (an online match: the sound is mixed
// one game frame at a time, so a long frame is a gap in what the ring receives, and the frames after it come unpaced until the game has caught up). Returns the underruns after each stall.
function stalledRun(r, { seconds, stallEverySec, stallMs, firstStallSec = stallEverySec }) {
  const total = () => r.processor.port.posted.reduce((n, m) => n + m.underruns, 0) + r.processor.stats.underruns;
  const perQuantumMs = 128 / 48;
  const afterStall = [];
  let owed = 800;
  let stalled = false;
  for (let q = 0, t = 0; t < seconds * 1000; ++q, t = q * perQuantumMs) {
    const phase = t - firstStallSec * 1000;
    const inStall = phase >= 0 && phase % (stallEverySec * 1000) < stallMs;
    if (stalled && !inStall) afterStall.push(total());
    stalled = inStall;
    owed += 128;   // the game's time goes on during a stall, and it catches up unpaced after (wotm_sync.inc clockBehind)
    if (!inStall) while (owed >= 800) { r.push(ramp(800)); owed -= 800; }
    r.quantum();
  }
  return afterStall;
}
const ONLINE = { frames: 16384, prebuffer: 1024 };   // as the page starts the worklet online: no limit given, 7 times the head start

test('a stall that ran the ring dry makes the head start longer, so the same stall does not run it dry again', () => {
  const r = makeRing(0, ONLINE);
  const afterStall = stalledRun(r, { seconds: 16, stallEverySec: 2, stallMs: 90 });
  assert.ok(afterStall.length >= 6);
  assert.ok(afterStall[0] >= 1, 'the first stall of 90 ms found 21 ms of head start');
  assert.equal(afterStall.at(-1), afterStall[3], 'from the fourth stall on none runs it dry');
  assert.ok(afterStall.at(-1) <= 3, 'it took at most three to learn');
  assert.ok(r.processor.prebuffer > 1024 && r.processor.prebuffer <= 7168);
});

test('the head start never grows past the limit the page gave, however long the stalls', () => {
  const r = makeRing(0, ONLINE);
  stalledRun(r, { seconds: 20, stallEverySec: 2, stallMs: 600 });
  assert.equal(r.processor.prebuffer, 7168);
});

test('after a quiet stretch the head start goes back down to the one it began with', () => {
  const r = makeRing(0, ONLINE);
  stalledRun(r, { seconds: 8, stallEverySec: 2, stallMs: 90 });
  assert.ok(r.processor.prebuffer > 1024);
  stalledRun(r, { seconds: 60, stallEverySec: 1000, stallMs: 0 });   // no stalls at all
  assert.equal(r.processor.prebuffer, 1024);
});

test('sound queued far beyond the head start for a whole second (the game caught up after a long frame) is trimmed back, so the sound is not late for good', () => {
  const r = makeRing(0, ONLINE);
  const queued = () => (Atomics.load(r.ctl, 0) - Atomics.load(r.ctl, 1)) >>> 0;
  let owed = 800;
  const run = (seconds, burstAtSec = -1) => {
    for (let q = 0; q < (seconds * 48000) / 128; ++q) {
      owed += 128;
      if (q === Math.round(((burstAtSec * 48000) / 128))) owed += 4800;   // a long frame's worth, all at once
      while (owed >= 800) { r.push(ramp(800)); owed -= 800; }
      r.quantum();
    }
  };
  run(2);
  const steady = queued();
  run(0.2, 0);   // the burst
  assert.ok(queued() > steady + 3000, `the burst is queued: ${steady} then ${queued()}`);
  run(3);
  assert.ok(queued() <= steady + 3 * 800, `a few seconds later the queue is back near ${steady}: ${queued()}`);
  assert.ok(r.processor.stats.overruns + r.processor.port.posted.reduce((n, m) => n + m.overruns, 0) >= 1, 'the trim is counted');
});

test('offline, where the engine keeps 100 ms queued on purpose, the steady queue is not trimmed', () => {
  const r = makeRing(0, { frames: 16384, prebuffer: 2400, ahead: 4800 });   // as the page starts the worklet offline
  const queued = () => (Atomics.load(r.ctl, 0) - Atomics.load(r.ctl, 1)) >>> 0;
  for (let q = 0; q < (10 * 48000) / 128; ++q) {   // the engine's output thread: tops the queue up to 4800 whenever it is lower
    const room = 4800 - queued();
    if (room > 0) r.push(ramp(room));
    r.quantum();
  }
  const overruns = r.processor.stats.overruns + r.processor.port.posted.reduce((n, m) => n + m.overruns, 0);
  assert.equal(overruns, 0, 'nothing skipped in 10 s');
});

test('a context that was suspended and resumed (its frame count did not move) holds stale sound: the page says it resumed, the worklet skips to the newest', () => {
  const r = makeRing();
  r.quantum();
  r.push(ramp(900));   // filled while the context was suspended: the ring is over the stale limit, and currentFrame did not jump
  r.processor.port.onmessage({ data: 'resumed' });
  const out = r.quantum();
  assert.equal(r.processor.stats.overruns, 1);
  const first = Math.round(out[0][0] * 32768);
  assert.ok(first >= 900 - PREBUFFER * 2 - 1 && first <= 900 - PREBUFFER, `played from frame ${first}, a recent one`);
  r.push(ramp(800, 900));
  r.quantum();
  assert.equal(r.processor.stats.overruns, 1, 'the signal is used once');
});

// ABOUTME: AudioWorklet that plays the game's sound: the game thread mixes it (native/wotm_snd.hpp) and writes the frames into a ring in the
// ABOUTME: wasm memory; this reads them on the audio thread, so the browser's main thread never has to make a buffer in time.
// The ring (native/wotm_snd_web.hpp has the same layout): at `ringPtr` two u32 counters, frames written (by the game thread) and frames
// read (by this), both counting up and wrapping at 2^32, then `frames` stereo s16 frames (a power of two) from RING_HEADER on.

export const RING_HEADER = 64;
const REPORT_FRAMES = 12000;   // a report to the page about every 250 ms of sound
const ASLEEP_FRAMES = 24000;   // the audio thread did not run for this long (0.5 s): what queued meanwhile is old
const TRIM_WINDOW = 48000;   // a stretch of this many frames in which the queue never came down near the head start is trimmed back to it
const TRIM_SLACK = 1600;   // two game frames over the head start are not excess
const QUIET_FRAMES = 5 * 48000;   // this long without running dry and the head start goes down a step

export class WotmSoundProcessor extends AudioWorkletProcessor {
  constructor(options) {
    super();
    const o = options.processorOptions;
    this.ctl = new Uint32Array(o.buffer, o.ringPtr, 2);
    this.pcm = new Int16Array(o.buffer, o.ringPtr + RING_HEADER, o.frames * 2);
    this.cap = o.frames;
    // The head start (frames queued before it plays, and about what stays queued) grows when the ring runs dry and goes back down after a
    // quiet stretch: a game thread that sometimes takes a long frame (an online match mixes the sound one game frame at a time, so the
    // sound can only be as far ahead as the game is) gets a longer cushion after the first one it ran dry on, and the latency comes back.
    this.basePrebuffer = o.prebuffer;
    this.prebuffer = o.prebuffer;
    this.maxPrebuffer = o.maxPrebuffer || Math.min(o.prebuffer * 7, o.frames / 2);   // 150 ms from the 21 ms online; the ring's half at most
    this.ahead = o.ahead || 0;   // what the writer keeps queued on purpose (offline, the engine's output thread): not excess
    this.resumed = false;   // the page says the context came back from a suspension: its frame count stood still, so the gap test cannot see it
    this.port.onmessage = (e) => { if (e.data === 'resumed') this.resumed = true; };
    this.quiet = 0;
    this.windowMin = Infinity;   // the least queued in this stretch
    this.windowFrames = 0;
    this.lastFrame = null;   // the audio thread's frame count at the last process: a long gap means it was not running (a hidden tab, a suspended context)
    this.stale = (o.frames * 3) / 4;   // more than this queued: nothing was reading it (a hidden tab); the game thread never writes over unread frames
    this.read = Atomics.load(this.ctl, 1);
    this.playing = false;
    this.sinceReport = 0;
    this.stats = { buffers: 0, frames: 0, underruns: 0, overruns: 0, peak: 0, sumSquares: 0, maxQueued: 0 };
  }

  loadWritten() { return Atomics.load(this.ctl, 0); }

  get resync() { return Math.min(this.prebuffer * 2, this.stale / 2); }   // where a ring of stale sound is caught up to: this many frames behind the newest

  process(inputs, outputs) {
    const out = outputs[0];
    const left = out[0];
    const right = out[1];   // none on a mono output: the two channels are mixed into the one
    const n = left.length;
    const s = this.stats;
    const written = this.loadWritten();
    let read = this.read;
    let avail = (written - read) >>> 0;
    const now = typeof currentFrame === 'number' ? currentFrame : 0;
    const asleep = this.resumed || (this.lastFrame !== null && now - this.lastFrame > ASLEEP_FRAMES);
    this.resumed = false;
    this.lastFrame = now;
    if (asleep && avail > this.stale) {   // old sound that nothing played while it was not running: skip to the newest (a burst while it ran is played)
      read = (written - this.resync) >>> 0;
      avail = this.resync;
      ++s.overruns;
    }
    s.maxQueued = Math.max(s.maxQueued, avail);
    // The game catching up after a long frame leaves the queue longer than the head start for good (the sound stays that much behind the
    // picture): when the queue stayed over the head start by more than a couple of frames for a whole second, the excess is skipped.
    if (this.playing) {
      this.windowMin = Math.min(this.windowMin, avail);
      this.windowFrames += n;
      if (this.windowFrames >= TRIM_WINDOW) {
        const excess = this.windowMin - Math.max(this.prebuffer, this.ahead) - TRIM_SLACK;
        if (excess > 0) {
          read = (read + excess) >>> 0;
          avail -= excess;
          ++s.overruns;
        }
        this.windowMin = Infinity;
        this.windowFrames = 0;
      }
    } else {
      this.windowMin = Infinity;
      this.windowFrames = 0;
    }
    if (!this.playing && avail >= this.prebuffer) this.playing = true;
    let take = 0;
    if (this.playing) {
      take = Math.min(n, avail);
      for (let i = 0; i < take; ++i) {
        const at = (((read + i) >>> 0) % this.cap) * 2;
        const l = this.pcm[at] / 32768;
        const r = this.pcm[at + 1] / 32768;
        if (right) { left[i] = l; right[i] = r; } else left[i] = (l + r) / 2;
        s.sumSquares += l * l + r * r;
        s.peak = Math.max(s.peak, Math.abs(l), Math.abs(r));
      }
      s.frames += take;
      if (take < n) {   // ran dry: wait for a head start again, a longer one
        ++s.underruns;
        this.playing = false;
        this.prebuffer = Math.min(this.maxPrebuffer, this.prebuffer * 2);
        this.quiet = 0;
        read = (read + take) >>> 0;
      } else {
        read = (read + take) >>> 0;
      }
    }
    for (let i = take; i < n; ++i) { left[i] = 0; if (right) right[i] = 0; }
    this.read = read;
    Atomics.store(this.ctl, 1, read);
    ++s.buffers;
    this.quiet += n;
    if (this.quiet >= QUIET_FRAMES && this.prebuffer > this.basePrebuffer) {
      this.prebuffer = Math.max(this.basePrebuffer, Math.floor((this.prebuffer * 3) / 4));
      this.quiet = 0;
    }
    this.sinceReport += n;
    if (this.sinceReport >= REPORT_FRAMES) {
      this.port.postMessage(s);
      this.stats = { buffers: 0, frames: 0, underruns: 0, overruns: 0, peak: 0, sumSquares: 0, maxQueued: 0 };
      this.sinceReport = 0;
    }
    return true;
  }
}

registerProcessor('wotm-sound', WotmSoundProcessor);

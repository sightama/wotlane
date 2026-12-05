// ABOUTME: Voice chat's audio graph, in its own AudioContext (apart from the game's sound): per member volume and mute, the proximity
// ABOUTME: gain and side set each frame (web/voice_space.js), a master volume, and a level tap for the speaking indicator.

export const RAMP_S = 0.03;   // time constant of every change: no zipper noise when a gain or a side moves each frame

// an analyser's level right now (RMS, 0 to 1); 0 without one
function rms(analyser) {
  if (!analyser) return 0;
  analyser.samples ??= new Float32Array(analyser.fftSize);
  analyser.getFloatTimeDomainData(analyser.samples);
  let sum = 0;
  for (const s of analyser.samples) sum += s * s;
  return Math.sqrt(sum / analyser.samples.length);
}

// One chain per member: stream -> volume (mute, slider) -> proximity -> side (stereo pan) -> master -> speakers, an analyser on the
// stream (level) and one after the side (heard). `attach(stream)` returns an element that holds the stream (Chrome feeds a remote
// WebRTC stream to Web Audio only while a media element has it; the element is muted and never heard) with a remove()
export class VoiceMixer {
  constructor(ctx, { attach }) {
    this.ctx = ctx;
    this.attach = attach;
    this.master = ctx.createGain();
    this.master.connect(ctx.destination);
    this.voices = new Map();
  }

  ramp(param, value) { param.setTargetAtTime(value, this.ctx.currentTime, RAMP_S); }

  add(name, stream) {
    this.remove(name);
    const ctx = this.ctx;
    const element = this.attach(stream);
    const source = ctx.createMediaStreamSource(stream);
    const volume = ctx.createGain(), proximity = ctx.createGain(), side = ctx.createStereoPanner();
    const analyser = ctx.createAnalyser(), out = ctx.createAnalyser();
    analyser.fftSize = out.fftSize = 512;
    source.connect(volume).connect(proximity).connect(side).connect(this.master);
    source.connect(analyser);
    side.connect(out);
    this.voices.set(name, { element, source, volume, proximity, side, analyser, out, level: 1, muted: false, gain: 1 });
  }

  remove(name) {
    const v = this.voices.get(name);
    if (!v) return;
    this.voices.delete(name);
    for (const n of [v.source, v.volume, v.proximity, v.side, v.analyser, v.out]) n.disconnect();
    v.element.remove();
  }

  names() { return [...this.voices.keys()]; }

  // this frame's proximity gain and side (-1 left to 1 right)
  set(name, { gain, pan }) {
    const v = this.voices.get(name);
    if (!v) return;
    v.gain = gain;
    this.ramp(v.proximity.gain, gain);
    this.ramp(v.side.pan, pan);
  }

  setVolume(name, level) {
    const v = this.voices.get(name);
    if (!v) return;
    v.level = level;
    this.ramp(v.volume.gain, v.muted ? 0 : level);
  }

  setMuted(name, muted) {
    const v = this.voices.get(name);
    if (!v) return;
    v.muted = muted;
    this.ramp(v.volume.gain, muted ? 0 : v.level);
  }

  setMaster(level) { this.ramp(this.master.gain, level); }

  // the member's received level right now (RMS, 0 to 1), before volume and proximity: whether they are talking
  level(name) { return rms(this.voices.get(name)?.analyser); }

  // the proximity gain last set (the target the chain ramps to), null for no such member
  gainOf(name) { return this.voices.get(name)?.gain ?? null; }

  // the level after volume, proximity and side: what this player hears of them (before the master volume)
  heard(name) { return rms(this.voices.get(name)?.out); }
}

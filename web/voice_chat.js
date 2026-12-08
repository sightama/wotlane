// ABOUTME: One player's voice chat session: the microphone, the lobby's VOICE lines, the transport's links (web/voice.js), the audio
// ABOUTME: graph (web/voice_mixer.js) and proximity each frame (web/voice_space.js). Voice never touches the game's simulation.
import { voiceMix } from './voice_space.js';

export const RENEW_AT = 0.8;   // a relay credential is asked for again at this share of its life

const FLAT = Object.freeze({ gain: 1, pan: 0, hear: true });

// why the microphone could not be had: 'blocked' (refused, now or in the browser's settings), 'no mic', or 'mic error'
function micReason(e) {
  if (e?.name === 'NotAllowedError' || e?.name === 'SecurityError') return 'blocked';
  if (e?.name === 'NotFoundError' || e?.name === 'OverconstrainedError') return 'no mic';
  return 'mic error';
}

export class VoiceChat {
  // `lobby`: the LobbyClient (voiceOn, voiceOff, voiceSignal); `me`: this member's name; `makeTransport({ me, signal })`: a
  // VoiceTransport; `mixer`: a VoiceMixer; `getMic()`: resolves with the microphone's audio track; `setTimer`/`clearTimer`: setTimeout
  // and clearTimeout (wrapped: the browser's refuse to be called on another `this`)
  constructor({ lobby, me, makeTransport, mixer, getMic, setTimer = (fn, ms) => setTimeout(fn, ms), clearTimer = (id) => clearTimeout(id) }) {
    Object.assign(this, { lobby, me, mixer, getMic, setTimer, clearTimer });
    this.transport = makeTransport({ me, signal: (name, kind, payload) => lobby.voiceSignal(name, kind, payload) });
    this.transport.onRemote = (name, stream) => {
      this.mixer.add(name, stream);
      if (this.muted.has(name)) this.mixer.setMuted(name, true);
    };
    this.transport.onGone = (name) => this.mixer.remove(name);
    this.on = false;
    this.joined = false;
    this.track = null;
    this.talking = false;
    this.openMic = false;
    this.micMuted = false;   // the player muted their own microphone: nothing is sent, held key or open mic
    this.muted = new Set();
    this.match = null;      // { names (seats in order), you }
    this.gates = new Map();
    this.stopped = false;   // stop() came (start() checks it once the browser answers about the microphone)
    this.renewTimer = 0;
  }

  // turns voice on: asks for the microphone (a refusal leaves voice on, receive only) and joins the lobby's voice.
  // Resolves with { on, mic, reason }; a stop() while the browser still asks about the microphone wins: the microphone it then gets is
  // stopped at once and the lobby hears nothing ({ on: false, reason: 'stopped' })
  async start() {
    this.stopped = false;
    let reason = '', track = null;
    try {
      track = await this.getMic();
    } catch (e) {
      reason = micReason(e);
    }
    if (this.stopped) {
      track?.stop();
      return { on: false, mic: false, reason: 'stopped' };
    }
    this.track = track;
    this.on = true;
    this.lobby.voiceOn();
    this.applyTalk();
    return { on: true, mic: !!this.track, reason };
  }

  stop() {
    this.stopped = true;
    if (!this.on) return;
    this.on = false;
    this.joined = false;
    this.clearTimer(this.renewTimer);
    this.lobby.voiceOff();
    this.transport.leave();
    for (const name of this.mixer.names()) this.mixer.remove(name);
    this.track?.stop();
    this.track = null;
  }

  // a VOICE line from the lobby (web/lobby.js parseVoice)
  voice(v) {
    if (!this.on) return;
    if (v.kind === 'turn') {
      const ice = [{ urls: v.urls, username: v.user, credential: v.password }];
      if (this.joined) this.transport.updateIce(ice);   // each renewal is a fresh credential: the links restart with it
      else this.transport.join(ice);
      this.joined = true;
      this.clearTimer(this.renewTimer);
      this.renewTimer = this.setTimer(() => { if (this.on) this.lobby.voiceOn(); }, v.ttl * 1000 * RENEW_AT);
    } else if (v.kind === 'on' && v.name !== this.me) {
      this.transport.addPeer(v.name);
    } else if (v.kind === 'off') {
      this.transport.removePeer(v.name);
    } else if (v.kind === 'signal') {
      this.transport.receive(v.name, v.signal, v.payload);
    }
  }

  // push to talk: held or released (open mic sends regardless)
  talk(down) {
    this.talking = down;
    this.applyTalk();
  }

  setOpenMic(open) {
    this.openMic = open;
    this.applyTalk();
  }

  setMicMuted(muted) {
    this.micMuted = muted;
    this.applyTalk();
  }

  // the track is disabled while nothing is sent, so the browser's recording mark shows only while the player can be heard
  applyTalk() {
    const sending = !!(this.on && this.track && !this.micMuted && (this.talking || this.openMic));
    if (this.track) this.track.enabled = sending;
    this.transport.send(sending ? this.track : null);
  }

  // the match's seats (names in seat order, this player's seat): proximity applies to them from the next frame
  setMatch({ names, you }) {
    this.match = { names, you };
    this.gates.clear();
  }

  clearMatch() {
    this.match = null;
    this.gates.clear();
  }

  // once per animation frame: `positions` from voice_space.readPositions (null outside a fight), `space` the radii
  tick(positions, space) {
    const mix = this.match ? voiceMix({ positions, names: this.match.names, you: this.match.you, space, gates: this.gates }) : new Map();
    for (const name of this.mixer.names()) {
      const m = mix.get(name) ?? FLAT;
      this.mixer.set(name, { gain: m.gain, pan: m.pan });
      this.transport.setHear(name, m.hear && !this.muted.has(name));
    }
  }

  mute(name, muted) {
    if (muted) this.muted.add(name);
    else this.muted.delete(name);
    this.mixer.setMuted(name, muted);
    this.transport.setHear(name, !muted);
  }

  isMuted(name) { return this.muted.has(name); }
}

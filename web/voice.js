// ABOUTME: Voice chat transport: one WebRTC link per other member of the lobby (a mesh), signaled over the lobby's VOICE lines. Relay
// ABOUTME: only: every link goes through the TURN relay and no other kind of address ever leaves or enters the page.

// A VoiceTransport (the mesh here; an SFU later, with nothing above it changing): join(iceServers), updateIce(iceServers), addPeer(name),
// removePeer(name), receive(name, kind, payload), send(track | null), setHear(name, hear), leave(), peers(); it calls onRemote(name,
// stream) when a member's audio arrives, onGone(name) when its link is torn down, onState(name, state) as a link connects or fails, and
// onError(name, error) for a signal it could not apply.

// a signal (a session description or a candidate) as one word of base64, so the server relays it without looking inside
export function encodeSignal(obj) {
  const bytes = new TextEncoder().encode(JSON.stringify(obj));
  let s = '';
  for (let i = 0; i < bytes.length; i += 0x8000) s += String.fromCharCode(...bytes.subarray(i, i + 0x8000));
  return btoa(s);
}

export function decodeSignal(payload) {
  try {
    const bin = atob(payload);
    return JSON.parse(new TextDecoder().decode(Uint8Array.from(bin, (c) => c.charCodeAt(0))));
  } catch {
    return null;
  }
}

// a relay (TURN) candidate: the only kind this page sends or takes, so no player's own address ever reaches another
export function isRelayCandidate(candidate) {
  return /\styp\s+relay(\s|$)/.test(String(candidate ?? ''));
}

// a relay candidate without its related address: that is the player's own public address as the relay saw it (a browser may leave
// it in), and ICE does not use it
export function scrubCandidate(candidate) {
  return String(candidate ?? '').replace(/\sraddr\s+\S+\s+rport\s+\d+/, ' raddr 0.0.0.0 rport 0');
}

// a session description without its candidate lines other than relay ones, and those without their related address
export function relayOnlySdp(sdp) {
  return String(sdp).split('\r\n').filter((line) => !line.startsWith('a=candidate:') || isRelayCandidate(line.slice(2)))
    .map((line) => (line.startsWith('a=candidate:') ? 'a=' + scrubCandidate(line.slice(2)) : line)).join('\r\n');
}

// how long a description waits for its relay candidates before it goes with what it has
export const GATHER_MS = 3000;

// each sender's ceiling (bits a second): Opus voice at the design's planning figure, so a voice costs the relay about the same whatever
// the browser would pick on its own (Firefox sends more than twice Chrome's default)
export const MAX_BITRATE = 32000;

export class MeshTransport {
  // `me`: this member's name; `signal(name, kind, payload)`: sends a VOICE to line; `RTCPeerConnection`: the browser's (a stand-in in tests)
  constructor({ me, signal, RTCPeerConnection }) {
    this.me = me;
    this.signal = signal;
    this.Pc = RTCPeerConnection;
    this.iceServers = [];
    this.track = null;
    this.links = new Map();   // name -> { pc, transceiver, offerer, pending (candidates before the remote description), wantsMe, iHear }
    this.onRemote = null;
    this.onGone = null;
    this.onState = null;
    this.onError = null;   // (name, error): a signal that could not be applied; the link stays as it was
  }

  config() { return { iceServers: this.iceServers, iceTransportPolicy: 'relay' }; }

  join(iceServers) { this.iceServers = iceServers; }

  // a fresh relay credential: every link takes it, and each link's offerer restarts ICE so new relay allocations use it
  updateIce(iceServers) {
    this.iceServers = iceServers;
    for (const [name, link] of this.links) {
      link.pc.setConfiguration(this.config());
      if (link.offerer) this.enqueue(name, link, () => this.offer(name, link, { iceRestart: true }));
    }
  }

  peers() { return [...this.links.keys()]; }

  // a member that is in voice: of each pair, the name that sorts first offers, so the two never offer at once
  addPeer(name) {
    if (name === this.me || this.links.has(name)) return;
    const pc = new this.Pc(this.config());
    const link = { pc, transceiver: null, offerer: this.me < name, pending: [], wantsMe: true, iHear: true, gathered: null, restarted: false, asked: null };
    this.links.set(name, link);
    // a description goes out whole, its relay candidates in it (gathering over, or GATHER_MS): one signal per link, never one per
    // candidate, so a mesh's join and its restarts stay inside the server's rate limit
    const gatheringDone = () => { if (pc.iceGatheringState === 'complete') link.gathered?.(); };
    pc.onicegatheringstatechange = gatheringDone;
    pc.onicecandidate = (e) => { if (!e.candidate) link.gathered?.(); };
    pc.ontrack = (e) => this.onRemote?.(name, e.streams?.[0] ?? new MediaStream([e.track]));
    pc.onconnectionstatechange = () => {
      this.onState?.(name, pc.connectionState);
      if (pc.connectionState === 'connected') link.restarted = false;
      // the offerer restarts ICE once per failure (a relay allocation lost, a network change)
      if (pc.connectionState === 'failed' && link.offerer && !link.restarted && this.links.get(name) === link) {
        link.restarted = true;
        this.enqueue(name, link, () => this.offer(name, link, { iceRestart: true }));
      }
    };
    if (link.offerer) {
      link.transceiver = pc.addTransceiver('audio', { direction: 'sendrecv' });
      this.applyTrack(name, link);
      this.enqueue(name, link, () => this.offer(name, link));
    }
  }

  // runs `job` after everything already queued for the link, in order; a failure goes to onError
  enqueue(name, link, job) {
    link.queue = (link.queue ?? Promise.resolve()).then(() => (this.links.get(name) === link ? job() : undefined)).catch((e) => this.onError?.(name, e));
    return link.queue;
  }

  // sets the local description and sends it once its candidates are gathered (or GATHER_MS passed). It waits for the gathering this
  // description starts even when the state still says 'complete': on an ICE restart that is the last round's, and a description sent
  // then would carry none of the new round's candidates
  async describe(name, link, description) {
    const gathered = new Promise((resolve) => {
      const timer = setTimeout(resolve, GATHER_MS);
      link.gathered = () => { clearTimeout(timer); resolve(); };
    });
    await link.pc.setLocalDescription(description);
    await gathered;
    link.gathered = null;
    if (this.links.get(name) !== link) return;
    this.signal(name, description.type, encodeSignal({ type: description.type, sdp: relayOnlySdp(link.pc.localDescription.sdp) }));
  }

  async offer(name, link, options) {
    const offer = options ? await link.pc.createOffer(options) : await link.pc.createOffer();
    await this.describe(name, link, offer);
  }

  removePeer(name) {
    const link = this.links.get(name);
    if (!link) return;
    this.links.delete(name);
    link.pc.close();
    this.onGone?.(name);
  }

  // a signal from `name` (VOICE <code> from <name> <kind> <payload>); one link's signals are handled one after the other, in the order
  // they came. Resolves once this one is handled
  receive(name, kind, payload) {
    if (kind === 'bye') return Promise.resolve(this.removePeer(name));
    if (!this.links.has(name)) this.addPeer(name);
    const link = this.links.get(name);
    if (!link) return Promise.resolve();
    return this.enqueue(name, link, () => this.handle(name, link, kind, payload));
  }

  async handle(name, link, kind, payload) {
    if (kind === 'hear') {
      link.wantsMe = payload !== '0';
      return this.applyTrack(name, link);
    }
    const msg = decodeSignal(payload);
    if (!msg) return;
    if (kind === 'ice') {
      if (!isRelayCandidate(msg.candidate)) return;
      const clean = { ...msg, candidate: scrubCandidate(msg.candidate) };
      if (link.pc.remoteDescription) await link.pc.addIceCandidate(clean).catch(() => {});   // a stale one (from before a restart)
      else link.pending.push(clean);
      return;
    }
    if (kind !== 'offer' && kind !== 'answer') return;
    await link.pc.setRemoteDescription({ type: kind, sdp: relayOnlySdp(msg.sdp) });
    if (kind === 'offer') {
      link.transceiver ??= link.pc.getTransceivers()[0];
      if (link.transceiver) link.transceiver.direction = 'sendrecv';
      this.applyTrack(name, link);
      await this.describe(name, link, await link.pc.createAnswer());
    }
    await this.capBitrate(name, link);
    for (const c of link.pending.splice(0)) await link.pc.addIceCandidate(c).catch(() => {});
  }

  // once the link is negotiated (the sender has its encoding)
  async capBitrate(name, link) {
    const sender = link.transceiver?.sender;
    if (!sender?.getParameters) return;
    const params = sender.getParameters();
    params.encodings = (params.encodings?.length ? params.encodings : [{}]).map((e) => ({ ...e, maxBitrate: MAX_BITRATE }));
    await sender.setParameters(params).catch((e) => this.onError?.(name, e));
  }

  // the microphone's track (push to talk held, or open mic), or null: nothing is sent
  send(track) {
    this.track = track;
    for (const [name, link] of this.links) this.applyTrack(name, link);
  }

  // compares with the track last asked for, not sender.track: that changes only once replaceTrack lands, and a press right after a
  // release (or a hear 1 right after a hear 0) would see the old track there and ask for nothing, leaving the sender silent (#331).
  // A refused replaceTrack goes to onError and forgets what was asked, so the next press or hear asks again
  applyTrack(name, link) {
    const want = link.wantsMe ? this.track : null;
    if (!link.transceiver || link.asked === want) return;
    link.asked = want;
    link.transceiver.sender.replaceTrack(want).catch((e) => {
      if (link.asked === want) link.asked = undefined;
      this.onError?.(name, e);
    });
  }

  // whether this page wants `name`'s audio (range gating, or a mute): the other end stops or starts sending, which saves its upload
  // and the relay's traffic
  setHear(name, hear) {
    const link = this.links.get(name);
    if (!link || link.iHear === hear) return;
    link.iHear = hear;
    this.signal(name, 'hear', hear ? '1' : '0');
  }

  // each link: its state, the kind of candidate on both ends of the pair in use ('relay' when relay only holds) and the bytes and packets it moved.
  // No address: this goes into diagnostics
  async stats() {
    const out = [];
    for (const [name, link] of this.links) {
      const report = await link.pc.getStats();
      const byId = new Map();
      report.forEach((s) => byId.set(s.id, s));
      let pair = null;
      report.forEach((s) => { if (s.type === 'transport' && s.selectedCandidatePairId) pair = byId.get(s.selectedCandidatePairId); });
      out.push({ name, state: link.pc.connectionState, local: byId.get(pair?.localCandidateId)?.candidateType ?? null,
        remote: byId.get(pair?.remoteCandidateId)?.candidateType ?? null, bytesReceived: pair?.bytesReceived ?? 0, bytesSent: pair?.bytesSent ?? 0,
        packetsReceived: pair?.packetsReceived ?? 0, packetsSent: pair?.packetsSent ?? 0 });
    }
    return out;
  }

  // every link closed; nothing is sent: the server tells the others this member left voice (VOICE <code> off <name>)
  leave() {
    for (const name of this.peers()) this.removePeer(name);
  }
}

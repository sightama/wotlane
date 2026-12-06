// ABOUTME: Tests for web/voice.js's mesh transport with a stand-in RTCPeerConnection: who offers, relay-only candidates both ways with no
// ABOUTME: related address, whole descriptions, range gating (hear), the track sent, teardown, restarts and a mesh of 8. Run: node --test web/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { MAX_BITRATE, MeshTransport, decodeSignal, encodeSignal, isRelayCandidate, relayOnlySdp, scrubCandidate } from './voice.js';

const RELAY = 'candidate:1 1 udp 41885439 203.0.113.9 50001 typ relay raddr 0.0.0.0 rport 0';
// a relay candidate as a browser may give it: its related address is the player's own public one, as the relay saw it
const RELAY_RADDR = 'candidate:4 1 udp 41885438 203.0.113.9 50002 typ relay raddr 198.51.100.44 rport 61000';
const HOST = 'candidate:2 1 udp 2122260223 192.168.1.20 54400 typ host';
const SRFLX = 'candidate:3 1 udp 1686052607 198.51.100.7 54400 typ srflx raddr 192.168.1.20 rport 54400';
const BARE = (what) => `v=0\r\no=- 1 2 IN IP4 127.0.0.1\r\ns=${what}\r\nm=audio 9 UDP/TLS/RTP/SAVPF 111\r\n`;   // a description before gathering
const CANDIDATES = `a=${HOST}\r\na=${RELAY}\r\na=${SRFLX}\r\na=${RELAY_RADDR}\r\n`;
const SDP = (what) => BARE(what) + CANDIDATES;   // after it

// a stand-in peer connection: records what the transport does, and plays out offers, answers, candidates and the remote track
class FakePc {
  constructor(config) {
    this.config = config;
    this.transceivers = [];
    this.added = [];
    this.local = null;
    this.remoteDescription = null;
    this.closed = false;
    this.offers = [];
    FakePc.all.push(this);
  }
  addTransceiver(kind, init) {
    // as a browser does: the sender's track changes only when replaceTrack resolves, a little later, in the order the calls came;
    // failNext makes the next call reject and leave the track as it was
    const t = { kind, direction: init.direction, sender: { track: null, params: null, failNext: false,
      replaceTrack(tr) {
        const fail = this.failNext;
        this.failNext = false;
        return new Promise((r, j) => setTimeout(() => { if (fail) return j(new Error('replaceTrack refused')); this.track = tr; r(); }, 5));
      },
      getParameters() { return { encodings: [{}] }; }, setParameters(p) { this.params = p; return Promise.resolve(); } } };
    this.transceivers.push(t);
    return t;
  }
  getTransceivers() { return this.transceivers; }
  async createOffer(opts = {}) { this.offers.push(opts); return { type: 'offer', sdp: BARE(`offer ${this.offers.length}`) }; }
  async createAnswer() { return { type: 'answer', sdp: BARE('answer') }; }
  async setLocalDescription(d) {
    this.local = d;
    this.localDescription = { ...d };
    // as a browser does: a first gathering is under way when this resolves, but a restart's starts a moment later, while the state
    // still says the last round's 'complete'; the candidates enter the description as they are gathered
    if (this.iceGatheringState !== 'complete') this.iceGatheringState = 'gathering';
    setTimeout(() => {
      this.iceGatheringState = 'gathering';
      this.onicegatheringstatechange?.();
      this.localDescription = { ...d, sdp: d.sdp + CANDIDATES };
      for (const c of [HOST, SRFLX, RELAY, RELAY_RADDR]) this.onicecandidate?.({ candidate: { candidate: c, sdpMid: '0', sdpMLineIndex: 0, toJSON() { return { candidate: c, sdpMid: '0', sdpMLineIndex: 0 }; } } });
      this.iceGatheringState = 'complete';
      this.onicegatheringstatechange?.();
      this.onicecandidate?.({ candidate: null });
    });
  }
  fail() { this.connectionState = 'failed'; this.onconnectionstatechange?.(); }
  async setRemoteDescription(d) {
    this.remoteDescription = d;
    if (d.type === 'offer' && !this.transceivers.length) this.addTransceiver('audio', { direction: 'recvonly' });
    queueMicrotask(() => this.ontrack?.({ track: { kind: 'audio' }, streams: [{ id: 'remote' }] }));
  }
  async addIceCandidate(c) { (this.candidates ??= []).push(c); }
  setConfiguration(c) { this.config = c; }
  restartIce() { this.restarted = true; }
  close() { this.closed = true; }
}
FakePc.all = [];

const ICE = [{ urls: ['turn:relay.example:3478?transport=udp'], username: '1700000600:ab', credential: 'pw' }];
const tick = () => new Promise((r) => setTimeout(r, 0));
const landed = () => new Promise((r) => setTimeout(r, 20));   // long enough for the stand-in's replaceTrack to land

// two transports wired to each other through a stand-in of the lobby server (signals delivered in order, as the server does)
function pair(a = 'Ana', b = 'Bia') {
  FakePc.all = [];
  const sent = [];
  const t = {};
  const make = (me) => new MeshTransport({
    me, RTCPeerConnection: FakePc,
    signal: (to, kind, payload) => { sent.push({ from: me, to, kind, payload }); queueMicrotask(() => t[to]?.receive(me, kind, payload)); },
  });
  t[a] = make(a);
  t[b] = make(b);
  return { t, sent };
}

test('signals travel as one word of base64 and come back as they went', () => {
  const p = encodeSignal({ type: 'offer', sdp: 'v=0\r\ns=é ü\r\n' });
  assert.match(p, /^[A-Za-z0-9+/=]+$/);
  assert.deepEqual(decodeSignal(p), { type: 'offer', sdp: 'v=0\r\ns=é ü\r\n' });
  assert.equal(decodeSignal('!!!'), null);
});

test('only relay candidates count: candidate lines and session descriptions lose every other kind', () => {
  assert.equal(isRelayCandidate(RELAY), true);
  assert.equal(isRelayCandidate(HOST), false);
  assert.equal(isRelayCandidate(SRFLX), false);
  assert.equal(isRelayCandidate(''), false);
  const clean = relayOnlySdp(SDP('x'));
  assert.ok(clean.includes(RELAY));
  assert.ok(!clean.includes('192.168.1.20') && !clean.includes('198.51.100.7'));
  assert.ok(clean.endsWith('\r\n'));
  // a relay candidate's related address is the player's own public address as the relay saw it: never passed on
  assert.equal(scrubCandidate(RELAY_RADDR), 'candidate:4 1 udp 41885438 203.0.113.9 50002 typ relay raddr 0.0.0.0 rport 0');
  assert.equal(scrubCandidate(RELAY), RELAY);
  assert.ok(!clean.includes('198.51.100.44') && clean.includes(`a=${scrubCandidate(RELAY_RADDR)}\r\n`));
  assert.equal(clean.split('\r\n').filter((l) => l.startsWith('a=candidate:')).length, 2);
});

test('the peer connection is relay only, with the servers the lobby handed out', async () => {
  const { t } = pair();
  t.Ana.join(ICE);
  t.Ana.addPeer('Bia');
  await tick();
  assert.equal(FakePc.all[0].config.iceTransportPolicy, 'relay');
  assert.deepEqual(FakePc.all[0].config.iceServers, ICE);
});

test('the name that sorts first offers, the other answers, both get the remote stream, and no address but the relay leaves', async () => {
  const { t, sent } = pair();
  const remotes = [];
  for (const n of ['Ana', 'Bia']) {
    t[n].join(ICE);
    t[n].onRemote = (name, stream) => remotes.push([n, name, stream.id]);
  }
  t.Bia.addPeer('Ana');   // Bia hears of Ana first: still Ana offers
  t.Ana.addPeer('Bia');
  for (let i = 0; i < 10; ++i) await tick();
  const kinds = sent.map((s) => `${s.from}>${s.to}:${s.kind}`);
  assert.equal(kinds[0], 'Ana>Bia:offer');
  assert.ok(kinds.includes('Bia>Ana:answer'));
  assert.deepEqual(remotes.sort(), [['Ana', 'Bia', 'remote'], ['Bia', 'Ana', 'remote']]);
  for (const s of sent) {
    const body = JSON.stringify(decodeSignal(s.payload));
    assert.ok(!body.includes('192.168.1.20') && !body.includes('198.51.100.7') && !body.includes('198.51.100.44'), `${s.kind} carried an address: ${body}`);
  }
  // one whole description each way, its relay candidates inside: no trickled candidate, so a mesh's join is one line per link
  assert.deepEqual(sent.map((s) => s.kind), ['offer', 'answer']);
  assert.ok(decodeSignal(sent[0].payload).sdp.includes(`a=${RELAY}`));
  // what arrived was cleaned too: the answerer's remote description and the candidates it added
  const [anaPc, biaPc] = FakePc.all;
  assert.ok(!biaPc.remoteDescription.sdp.includes('192.168.1.20'));
  assert.ok((biaPc.candidates ?? []).every((c) => isRelayCandidate(c.candidate)));
  assert.equal(anaPc.transceivers.length, 1);
  assert.equal(biaPc.transceivers.length, 1);   // the answer reuses the offer's transceiver
  assert.equal(biaPc.transceivers[0].direction, 'sendrecv');
});

test('a candidate that arrives before the session description waits for it', async () => {
  FakePc.all = [];
  const out = [];
  const bia = new MeshTransport({ me: 'Bia', RTCPeerConnection: FakePc, signal: (to, kind, payload) => out.push(kind) });
  bia.join(ICE);
  bia.addPeer('Ana');
  bia.receive('Ana', 'ice', encodeSignal({ candidate: RELAY, sdpMid: '0', sdpMLineIndex: 0 }));
  await tick();
  assert.equal(FakePc.all[0].candidates, undefined);
  bia.receive('Ana', 'offer', encodeSignal({ type: 'offer', sdp: SDP('offer') }));
  for (let i = 0; i < 5; ++i) await tick();
  assert.deepEqual(FakePc.all[0].candidates.map((c) => c.candidate), [RELAY]);
  bia.receive('Ana', 'ice', encodeSignal({ candidate: HOST, sdpMid: '0', sdpMLineIndex: 0 }));   // never added
  await tick();
  assert.equal(FakePc.all[0].candidates.length, 1);
  bia.receive('Ana', 'ice', encodeSignal({ candidate: RELAY_RADDR, sdpMid: '0', sdpMLineIndex: 0 }));   // added without its related address
  await tick();
  assert.equal(FakePc.all[0].candidates[1].candidate, scrubCandidate(RELAY_RADDR));
  assert.ok(!FakePc.all[0].remoteDescription.sdp.includes('198.51.100.44'));
});

test('the microphone track goes to every peer that wants it; hear 0 stops sending to that peer and hear 1 starts again', async () => {
  const { t, sent } = pair();
  for (const n of ['Ana', 'Bia']) t[n].join(ICE);
  t.Ana.addPeer('Bia');
  t.Bia.addPeer('Ana');
  for (let i = 0; i < 10; ++i) await tick();
  const mic = { kind: 'audio', id: 'mic' };
  t.Ana.send(mic);
  const anaSender = FakePc.all[0].transceivers[0].sender;
  await landed();
  assert.equal(anaSender.track, mic);
  t.Bia.setHear('Ana', false);   // Ana's monster is out of Bia's range
  await landed();
  assert.equal(sent.at(-1).kind, 'hear');
  assert.equal(anaSender.track, null);
  t.Bia.setHear('Ana', false);   // no change: nothing sent
  assert.equal(sent.at(-1).kind, 'hear');
  const before = sent.length;
  t.Bia.setHear('Ana', false);
  assert.equal(sent.length, before);
  t.Bia.setHear('Ana', true);
  await landed();
  assert.equal(anaSender.track, mic);
  t.Ana.send(null);   // push to talk released or the mic off
  await landed();
  assert.equal(anaSender.track, null);
});

test('a peer that leaves voice is torn down; leaving closes every link and sends nothing (the server tells the others)', async () => {
  const { t, sent } = pair();
  const gone = [];
  for (const n of ['Ana', 'Bia']) { t[n].join(ICE); t[n].onGone = (name) => gone.push([n, name]); }
  t.Ana.addPeer('Bia');
  t.Bia.addPeer('Ana');
  for (let i = 0; i < 10; ++i) await tick();
  t.Ana.removePeer('Bia');
  assert.equal(FakePc.all[0].closed, true);
  assert.deepEqual(gone, [['Ana', 'Bia']]);
  t.Ana.addPeer('Bia');
  for (let i = 0; i < 10; ++i) await tick();
  const before = sent.length;
  t.Ana.leave();
  assert.equal(sent.length, before);   // after VOICE off the server would refuse a signal: none is sent
  assert.deepEqual(t.Ana.peers(), []);
  t.Bia.removePeer('Ana');   // the server's VOICE <code> off Ana
  assert.deepEqual(t.Bia.peers(), []);
  t.Bia.receive('Ana', 'bye', 'MA==');   // a page from before still says bye: taken, nothing to do
});

test('a link that fails is restarted once by the one that offered', async () => {
  const { t, sent } = pair();
  for (const n of ['Ana', 'Bia']) t[n].join(ICE);
  t.Ana.addPeer('Bia');
  t.Bia.addPeer('Ana');
  for (let i = 0; i < 10; ++i) await tick();
  const [anaPc, biaPc] = FakePc.all;
  biaPc.fail();
  anaPc.fail();
  for (let i = 0; i < 10; ++i) await tick();
  assert.deepEqual(anaPc.offers.at(-1), { iceRestart: true });
  assert.equal(biaPc.offers.length, 0);
  const offers = sent.filter((s) => s.kind === 'offer').length;
  anaPc.fail();   // failed again before it ever connected: no second restart
  for (let i = 0; i < 10; ++i) await tick();
  assert.equal(sent.filter((s) => s.kind === 'offer').length, offers);
  anaPc.connectionState = 'connected';
  anaPc.onconnectionstatechange();
  anaPc.fail();   // a new failure after it connected: restarted again
  for (let i = 0; i < 10; ++i) await tick();
  assert.equal(sent.filter((s) => s.kind === 'offer').length, offers + 1);
});

// The server's bucket allows kBurst (40) VOICE lines at once, VOICE on included (native/net/wotm_net_voice.hpp): in a mesh of 8 every
// page's join, and every page's restart on a renewed credential, stays under it, so the server never refuses a signal
test('in a mesh of 8 no page sends more signals at once than the server takes', async () => {
  const BURST = 40;
  FakePc.all = [];
  const names = ['Ana', 'Bia', 'Caio', 'Duda', 'Eva', 'Fabi', 'Gil', 'Hugo'];
  const t = {}, count = Object.fromEntries(names.map((n) => [n, 0]));
  for (const me of names) {
    t[me] = new MeshTransport({ me, RTCPeerConnection: FakePc,
      signal: (to, kind, payload) => { ++count[me]; queueMicrotask(() => t[to]?.receive(me, kind, payload)); } });
    t[me].join(ICE);
  }
  for (const me of names) for (const other of names) t[me].addPeer(other);
  for (let i = 0; i < 40; ++i) await tick();
  for (const n of names) {
    assert.equal(t[n].peers().length, 7);
    assert.ok(1 + count[n] <= BURST, `${n} sent ${count[n]} at its join`);
  }
  assert.equal(count.Ana, 7);   // the name that sorts first offers to all 7: one line each
  for (const n of names) count[n] = 0;
  const fresh = [{ ...ICE[0], username: 'next', credential: 'pw2' }];
  for (const n of names) t[n].updateIce(fresh);
  for (let i = 0; i < 40; ++i) await tick();
  for (const n of names) assert.ok(1 + count[n] <= BURST, `${n} sent ${count[n]} at its restart`);
  assert.equal(count.Ana, 7);
});

test('a renewed relay credential reaches every link, and the one that offered restarts ICE with it', async () => {
  const { t, sent } = pair();
  for (const n of ['Ana', 'Bia']) t[n].join(ICE);
  t.Ana.addPeer('Bia');
  t.Bia.addPeer('Ana');
  for (let i = 0; i < 10; ++i) await tick();
  const fresh = [{ ...ICE[0], username: '1700001200:cd', credential: 'pw2' }];
  t.Ana.updateIce(fresh);
  t.Bia.updateIce(fresh);
  for (let i = 0; i < 10; ++i) await tick();
  assert.deepEqual(FakePc.all[0].config.iceServers, fresh);
  assert.equal(FakePc.all[0].config.iceTransportPolicy, 'relay');
  assert.deepEqual(FakePc.all[0].offers.at(-1), { iceRestart: true });
  assert.equal(FakePc.all[1].offers.length, 0);   // the answerer never offers
  assert.ok(sent.filter((s) => s.kind === 'offer').length === 2);
  // each side's description of the restart carries the new round's relay candidates (no trickle: they would never come otherwise)
  const restart = sent.filter((s) => s.kind === 'offer').at(-1), answer = sent.filter((s) => s.kind === 'answer').at(-1);
  assert.ok(decodeSignal(restart.payload).sdp.includes('s=offer 2') && decodeSignal(restart.payload).sdp.includes(`a=${RELAY}`));
  assert.ok(decodeSignal(answer.payload).sdp.includes(`a=${RELAY}`));
});

test('stats tell each link\'s state and the kind of candidate on both ends of the pair in use, never an address', async () => {
  const { t } = pair();
  for (const n of ['Ana', 'Bia']) t[n].join(ICE);
  t.Ana.addPeer('Bia');
  for (let i = 0; i < 5; ++i) await tick();
  const pc = FakePc.all[0];
  pc.connectionState = 'connected';
  pc.getStats = async () => new Map([
    ['T1', { id: 'T1', type: 'transport', selectedCandidatePairId: 'P1' }],
    ['P1', { id: 'P1', type: 'candidate-pair', localCandidateId: 'L1', remoteCandidateId: 'R1', bytesReceived: 1200, bytesSent: 3400, packetsReceived: 12, packetsSent: 34 }],
    ['L1', { id: 'L1', type: 'local-candidate', candidateType: 'relay', address: '203.0.113.9' }],
    ['R1', { id: 'R1', type: 'remote-candidate', candidateType: 'relay', address: '203.0.113.9' }],
  ]);
  assert.deepEqual(await t.Ana.stats(), [{ name: 'Bia', state: 'connected', local: 'relay', remote: 'relay', bytesReceived: 1200, bytesSent: 3400, packetsReceived: 12, packetsSent: 34 }]);
});

test('every sender is capped at MAX_BITRATE, so a voice costs the relay the same in every browser', async () => {
  const { t } = pair();
  for (const n of ['Ana', 'Bia']) t[n].join(ICE);
  t.Ana.addPeer('Bia');
  t.Bia.addPeer('Ana');
  for (let i = 0; i < 10; ++i) await tick();
  for (const pc of FakePc.all) assert.deepEqual(pc.transceivers[0].sender.params?.encodings, [{ maxBitrate: MAX_BITRATE }]);
  assert.equal(MAX_BITRATE, 32000);
});

// issue #331: push to talk released and pressed again before the release's replaceTrack(null) has landed (the sender still shows the
// mic): the press must still put the mic back, or the sender stays silent until something else applies the track
test('released and pressed again at once, the sender ends with the mic (replaceTrack lands later)', async () => {
  const { t } = pair();
  for (const n of ['Ana', 'Bia']) t[n].join(ICE);
  t.Ana.addPeer('Bia');
  t.Bia.addPeer('Ana');
  for (let i = 0; i < 10; ++i) await tick();
  const mic = { kind: 'audio', id: 'mic' };
  const sender = FakePc.all[0].transceivers[0].sender;
  t.Ana.send(mic);
  await new Promise((r) => setTimeout(r, 20));
  assert.equal(sender.track, mic);
  t.Ana.send(null);   // V up
  t.Ana.send(mic);    // V down, before the null has landed
  await new Promise((r) => setTimeout(r, 20));
  assert.equal(sender.track, mic);
  t.Bia.setHear('Ana', false);   // and the same for a hear 0 then 1 at once
  t.Bia.setHear('Ana', true);
  await new Promise((r) => setTimeout(r, 40));
  assert.equal(sender.track, mic);
});

// a replaceTrack the browser rejects (a transceiver being stopped, a negotiation race) goes to onError, and the next press asks again
// rather than taking the sender for already holding the mic
test('a rejected replaceTrack is reported and the next send asks again', async () => {
  const { t } = pair();
  for (const n of ['Ana', 'Bia']) t[n].join(ICE);
  t.Ana.addPeer('Bia');
  t.Bia.addPeer('Ana');
  for (let i = 0; i < 10; ++i) await tick();
  const errors = [];
  t.Ana.onError = (name, e) => errors.push([name, e.message]);
  const mic = { kind: 'audio', id: 'mic' };
  const sender = FakePc.all[0].transceivers[0].sender;
  sender.failNext = true;
  t.Ana.send(mic);
  await landed();
  assert.equal(sender.track, null);
  assert.deepEqual(errors, [['Bia', 'replaceTrack refused']]);
  t.Ana.send(mic);
  await landed();
  assert.equal(sender.track, mic);
});

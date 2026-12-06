// ABOUTME: A timeline of what voice chat does inside a page, for voice.mjs --trace: every peer connection's RTP counters and sender track,
// ABOUTME: the audio contexts' states, the heard level and gain, the main thread's lag, and each VOICE line and replaceTrack, every 250 ms.

// The init script (runs before the page's own scripts). `other`: the name whose voice this page hears. Writes window.voiceTrace =
// { events: [[ms, kind, ...]], samples: [{ t, lag, raf, ... }] }; window.voiceMark(text) adds a harness step to the events
export const TRACE = (other) => {
  const T = (window.voiceTrace = { events: [], samples: [] });
  const pcs = [], ctxs = [];
  const now = () => Math.round(performance.now());
  window.voiceMark = (what) => T.events.push([now(), 'mark', what]);
  const Pc = window.RTCPeerConnection;
  if (Pc) {
    window.RTCPeerConnection = function (...args) {
      const pc = new Pc(...args);
      pcs.push(pc);
      pc.addEventListener('connectionstatechange', () => T.events.push([now(), 'pc', pcs.indexOf(pc), pc.connectionState]));
      return pc;
    };
    window.RTCPeerConnection.prototype = Pc.prototype;
    const replace = RTCRtpSender.prototype.replaceTrack;
    RTCRtpSender.prototype.replaceTrack = function (track) {
      T.events.push([now(), 'replaceTrack', track ? `${track.kind}:${track.readyState}` : null]);
      return replace.call(this, track);
    };
  }
  const Ac = window.AudioContext;
  if (Ac) {
    window.AudioContext = class extends Ac {
      constructor(...args) {
        super(...args);
        ctxs.push(this);
        T.events.push([now(), 'ctx', ctxs.length - 1, this.state, this.sampleRate]);
        this.addEventListener('statechange', () => T.events.push([now(), 'ctx', ctxs.indexOf(this), this.state]));
      }
    };
  }
  // every key as the page first sees it (registered before the page's own listeners): where it went, and whether something took it
  const where = (el) => (el ? `${el.tagName}${el.id ? '#' + el.id : ''}` : '-');
  for (const type of ['keydown', 'keyup']) {
    window.addEventListener(type, (e) => {
      T.events.push([now(), type, e.code, `target ${where(e.target)} active ${where(document.activeElement)}${e.repeat ? ' repeat' : ''}`]);
      setTimeout(() => { if (e.defaultPrevented) T.events.push([now(), `${type}-prevented`, e.code]); });
    }, true);
  }
  // VOICE lines both ways (the harness's own WebSocket hooks call these)
  window.voiceTraceLine = (dir, line) => T.events.push([now(), dir, line.split(' ').slice(0, 5).join(' ').slice(0, 60)]);
  let raf = 0;
  const tick = () => { ++raf; requestAnimationFrame(tick); };
  requestAnimationFrame(tick);
  let last = now(), busy = false;
  setInterval(async () => {
    const t = now(), lag = t - last - 250;
    last = t;
    if (busy) return;   // a getStats still out: the main thread is that slow; the lag says it
    busy = true;
    try {
      const v = window.wotmVoice;
      const s = { t, lag, raf, hidden: document.hidden, talking: v?.state?.().talking ?? null, ctx: ctxs.map((c) => c.state), heard: v?.heard?.(other) ?? null,
        level: v?.level?.(other) ?? null, gain: v?.gain?.(other) ?? null, pcs: [] };
      for (const [i, pc] of pcs.entries()) {
        if (pc.connectionState === 'closed') continue;
        const r = { i, state: pc.connectionState, sender: pc.getSenders().map((x) => (x.track ? `${x.track.readyState}${x.track.enabled ? '' : ':off'}` : 'null')).join(',') };
        (await pc.getStats()).forEach((x) => {
          if (x.type === 'inbound-rtp' && x.kind === 'audio')
            Object.assign(r, { inPk: x.packetsReceived, inBytes: x.bytesReceived, inLevel: x.audioLevel, samples: x.totalSamplesReceived,
              concealed: x.concealedSamples, jbDelay: x.jitterBufferDelay, jbEmitted: x.jitterBufferEmittedCount, inLost: x.packetsLost });
          if (x.type === 'outbound-rtp' && x.kind === 'audio') Object.assign(r, { outPk: x.packetsSent });
        });
        s.pcs.push(r);
      }
      T.samples.push(s);
    } finally {
      busy = false;
    }
  }, 250);
};

// a harness step in the page's timeline (nothing without --trace)
export const mark = (page, what) => page.evaluate((w) => window.voiceMark?.(w), what).catch(() => {});

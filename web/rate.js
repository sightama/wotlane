// ABOUTME: Whether this device keeps up with an online match, measured from its own diag windows (web/diag.js) and remembered in this
// ABOUTME: browser: a device that can't asks for the game's 30 Hz mode (HELLO hz=30) and draws lighter in its next matches.

// An online match counts every game frame as 1/60 s of game time and runs at the pace of its slowest device, so a device that computes
// fewer than 60 frames a second slows the whole match. Its own rate is the frames it ran over the time it did not spend waiting for
// the network: a slow device waits little and computes ~30; a fast one held back by it waits half the time and computes ~60.
export const HOLD_SHARE = 55 / 60;   // keeping up: at least this share of the match's rate (55 of 60, 27.5 of 30)
// A device remembered as slow goes back to 60 only clearly above the line, so one near it does not flip between 30 and 60 Hz from one
// session to the next: 58 of its own frames a second in a 60 Hz match, or room for 75 on its game thread (13.3 ms a frame) in a 30 Hz one
export const CLEAR_SHARE = 58 / 60;
export const CLEAR_ROOM = 75;
export const SLOW_KEY = 'wotlane.slowDevice';   // '1': it fell short; '0': it held 60 in its last 60 Hz match, or had room for 60 in a 30 Hz one
export const HEALTH_KEY = 'wotlane.deviceHealth';   // JSON { fps, workMs, hz }: how this device ran its last match (shown to the lobby)
const SKIP_SECONDS = 20;   // the match's first seconds (loading the stage, the intro) don't count
const MIN_WINDOWS = 6;     // 30 s of play before a verdict
const MIN_HEALTH_WINDOWS = 4;   // 20 s of play before the health
const HEALTH_WINDOWS = 12;      // the health is the median of the last minute

// frames per second of this device's own time; undefined with under a second of its own in the window
export function ownRate({ frames, seconds, waitMs }) {
  const own = seconds - waitMs / 1000;
  return own >= 1 ? frames / own : undefined;
}

const median = (xs) => {
  const s = [...xs].sort((a, b) => a - b);
  return s[s.length >> 1];
};

// Fed every diag window of a match (add(fields), the [key, value] pairs of windowFields plus hz); once enough windows count, writes the
// device's health and the verdict after each one. `store`: { get(key), set(key, value) } (localStorage)
export class RateMemory {
  constructor(store) {
    this.store = store;
    this.rates = [];
    this.works = [];   // ms of work per frame, one per rate
    this.rooms = [];   // the frames a second its game thread had room for (1000 / its busy ms per frame), one per rate that has it
    this.prevUp = undefined;
  }

  add(fields) {
    const f = Object.fromEntries(fields);
    const up = Number(f.up_s);
    const dt = this.prevUp === undefined ? undefined : up - this.prevUp;
    this.prevUp = up;
    const hz = Number(f.hz);
    if ((hz !== 60 && hz !== 30) || f.hid_s !== undefined || !(up - (dt ?? 0) >= SKIP_SECONDS) || !(dt > 0)) return;
    if (!(Number(f.gfps) > 0)) return;   // the game ran no frames (loading a drop-in state, stopped): it says nothing about the device
    const rate = ownRate({ frames: Number(f.gfps) * dt, seconds: dt, waitMs: Number(f.wait_ms) || 0 });
    if (rate === undefined) return;
    this.rates.push(rate);
    this.works.push(Number(f.work_ms));
    const busy = Number(f.ee_busy_ms);
    if (busy > 0) this.rooms.push(1000 / busy);
    this.rememberHealth(hz);
    if (this.rates.length < MIN_WINDOWS) return;
    // a 30 Hz match that it kept up with says nothing about 60 by its rate, so there falling short is written, and holding 60 only when
    // its game thread had clear room for it (a device once measured slow on a busy day is measured again)
    const own = median(this.rates);
    const slow = own < hz * HOLD_SHARE;
    let wasSlow = false;
    try { wasSlow = this.store.get(SLOW_KEY) === '1'; } catch { /* storage may be off */ }
    const clear = hz === 60 ? own >= 60 * CLEAR_SHARE : this.rooms.length >= MIN_WINDOWS && median(this.rooms) >= CLEAR_ROOM;
    if (slow || (clear && wasSlow) || (hz === 60 && !wasSlow)) {
      try { this.store.set(SLOW_KEY, slow ? '1' : '0'); } catch { /* storage may be off */ }
    }
  }

  // the median of the last minute's windows: how this device runs a match, for the lobby's member list
  rememberHealth(hz) {
    const rates = this.rates.slice(-HEALTH_WINDOWS);
    const works = this.works.slice(-HEALTH_WINDOWS).filter(Number.isFinite);
    if (rates.length < MIN_HEALTH_WINDOWS || !works.length) return;
    try { this.store.set(HEALTH_KEY, JSON.stringify({ fps: median(rates), workMs: median(works), hz })); } catch { /* storage may be off */ }
  }
}

// `storage`: localStorage (or undefined); how this device ran its last match, or null
export function rememberedHealth(storage) {
  try {
    const h = JSON.parse(storage?.getItem(HEALTH_KEY));
    const inRange = (n, max) => typeof n === 'number' && n >= 0 && n <= max;   // what the server's HEALTH accepts
    return inRange(h?.fps, 1000) && inRange(h?.workMs, 1000) && Number.isInteger(h?.hz) && h.hz >= 1 && h.hz <= 240 ? { fps: h.fps, workMs: h.workMs, hz: h.hz } : null;
  } catch { return null; }
}

// the HEALTH command that tells a lobby how this device runs a match (`health`: rememberedHealth, or null before any match) and whether it
// draws in software (`softwareGl`); null when there is nothing to say
export function healthLine(health, softwareGl = false) {
  const sw = softwareGl ? ' sw' : '';
  if (health) return `HEALTH ${health.fps.toFixed(1)} ${health.workMs.toFixed(1)} ${health.hz}${sw}`;
  return softwareGl ? 'HEALTH sw' : null;
}

// `storage`: localStorage (or undefined); true when this device was measured unable to hold 60
export function rememberedSlow(storage) {
  try { return storage?.getItem(SLOW_KEY) === '1'; } catch { return false; }
}

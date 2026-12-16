// ABOUTME: What the lobby shows beside each member: the colour level of their ping and of their device's health (how it ran its
// ABOUTME: last match), the words for them, and the warnings about a member who would spoil the next match.

import { HOLD_SHARE } from './rate.js';

export const PING_GOOD_MS = 80;    // under this a ping is green
export const PING_BAD_MS = 150;    // from this it is red: the input delay grows by several frames
const DEVICE_GOOD = HOLD_SHARE;        // a device holding at least this share of the match's rate is green (the share rate.js calls keeping up)
const DEVICE_BAD = 0.75;           // under this share it is red (45 of 60)
const WORK_WARN = 0.72;            // work per frame over this share of the frame time is a warning (12 ms of 16.7)
const WORK_BAD = 0.95;             // ... and red when it fills the frame (16 ms of 16.7)

const ORDER = ['good', 'warn', 'bad'];
// a member's entry (a name such as "constructor" is not an entry of the object's prototype)
const own = (map, name) => (Object.hasOwn(map, name) ? map[name] : undefined);
const worst = (a, b) => (ORDER.indexOf(a) >= ORDER.indexOf(b) ? a : b);

export function pingLevel(ms) {
  if (typeof ms !== 'number') return 'none';
  return ms < PING_GOOD_MS ? 'good' : ms < PING_BAD_MS ? 'warn' : 'bad';
}

// `health`: { fps (frames a second of the device's own time), workMs (per frame), hz (the match's rate), softwareGl (its browser draws
// in software) }, without the numbers before the device ran a match, or undefined
export function deviceLevel(health) {
  if (health?.softwareGl) return 'bad';
  if (!(health?.fps > 0)) return 'none';   // not measured, or a figure from a game that ran no frames
  const share = health.fps / health.hz;
  const frameMs = 1000 / health.hz;
  const byRate = share >= DEVICE_GOOD ? 'good' : share >= DEVICE_BAD ? 'warn' : 'bad';
  const byWork = health.workMs >= WORK_BAD * frameMs ? 'bad' : health.workMs >= WORK_WARN * frameMs ? 'warn' : 'good';
  return worst(byRate, byWork);
}

const rate = (h) => `${Math.round(h.fps)} fps of ${h.hz}`;

const SOFTWARE_GL = 'software graphics (hardware acceleration off)';

// `pings`: name to ms (null: not measured); `healths`: name to health
export function memberStatus(name, pings, healths) {
  const ms = own(pings, name);
  const ping = pingLevel(ms);
  const h = own(healths, name);
  const level = deviceLevel(h);
  const text = h?.softwareGl ? SOFTWARE_GL
    : { none: 'device not measured yet', good: 'device ok', warn: `device borderline: ${h && rate(h)}`, bad: `device too slow: ${h && rate(h)}` }[level];
  return { ping: { level: ping, text: ping === 'none' ? '' : `${ms} ms` }, device: { level, text } };
}

// `world`: the lobby is the global world, where the server's clock gives each member a delay of its own (docs/ONLINE.md "The server clock"):
// a slow device or a far ping lags that member only
// `canDisableBots`: bots are on and this page's player is the one who can turn them off (world.js canToggleWorldBots), the only one the
// hint helps
export function lobbyWarnings(names, pings, healths, { world = false, canDisableBots = false } = {}) {
  const out = [];
  const alone = (name) => `${name} (the others are not slowed)`;
  for (const name of names) {
    if (pingLevel(own(pings, name)) === 'bad')
      out.push(world ? `${name}: ping ${pings[name]} ms is high, so ${name}'s own input will feel laggy (the others are not slowed).`
        : `${name}: ping ${pings[name]} ms is high, so everyone's input will feel laggy.`);
    const h = own(healths, name);
    const helps = canDisableBots ? 'Closing other apps and tabs or disabling bots helps.' : 'Closing other apps and tabs helps.';
    if (h?.softwareGl)
      out.push(world ? `${name}: this browser draws without the graphics card (hardware acceleration off), so the fight will lag for ${alone(name)}.`
        : `${name}: this browser draws without the graphics card (hardware acceleration off) and would slow the match for everyone.`);
    else if (deviceLevel(h) === 'bad')
      out.push(world ? `${name}: this device runs ${rate(h)}, so the fight will lag for ${alone(name)}. ${helps}`
        : `${name}: this device runs ${rate(h)} and would slow the match for everyone.`);
  }
  return out;
}

// ABOUTME: Proximity for voice chat: how loud and from which side each player is heard, from the monsters' and the camera's positions
// ABOUTME: the game publishes (wotm_web_voice, native/wotm_voicepos.hpp). Reads game state, never writes it; no audio code here.

// the cells of wotm_web_voice: a sequence number (odd while the game writes a frame), the slot count, per slot whether it has a
// position, then each slot's x, y, z, then the camera (ok, position, forward, up), the screen's right as a world direction, and each
// slot's monster height (world units; 0 when unknown)
export const CELLS = Object.freeze({ seq: 0, slots: 1, has: 2, pos: 32, camOk: 122, camPos: 123, camFwd: 126, camUp: 129, camRight: 132, height: 135, total: 165 });
const SLOTS = 30;   // native/wotm_voicepos.hpp kSlots: every seat of a world, past 16 on a big map

// Radii in game units. `near`: full volume up to here (punching distance); `far`: cut beyond it (about a city block), and the sender is
// told to stop sending; `hysteresis`: how far inside `far` a voice that was cut must come before it is heard again. `proximity` false
// is a party line: everyone at full volume wherever they are. The two first spawns of a Tsunopolis world fight are about 14 heights apart
export const MONSTER_HEIGHT = 96;   // Monster::getHeight of a stock monster, in world units (wotm_web_voice's heights)
export const DEFAULT_SPACE = Object.freeze({ near: 2 * MONSTER_HEIGHT, far: 15 * MONSTER_HEIGHT, hysteresis: MONSTER_HEIGHT, proximity: true });

export function distance(a, b) {
  return Math.hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]);
}

// 1 up to `near`, then near/d (inverse distance, the natural law), 0 from `far` on
export function proximityGain(d, space) {
  if (!space.proximity) return 1;
  if (d >= space.far) return 0;
  return d <= space.near ? 1 : space.near / d;
}

// whether a voice is heard (and so sent): it stops past `far` and comes back only inside `far - hysteresis`, so a monster at the edge
// does not flap the stream
export class HearGate {
  constructor() { this.hearing = true; }

  update(d, space) {
    if (!space.proximity) return (this.hearing = true);
    if (this.hearing && d > space.far) this.hearing = false;
    else if (!this.hearing && d < space.far - space.hysteresis) this.hearing = true;
    return this.hearing;
  }
}

// -1 (left) to 1 (right): the direction from the camera to the voice, along the screen's right. Centered when the right is unknown
export function panFor(pos, cam) {
  const v = [pos[0] - cam.pos[0], pos[1] - cam.pos[1], pos[2] - cam.pos[2]];
  const len = Math.hypot(...v), rlen = Math.hypot(...cam.right);
  if (!(len > 0) || !(rlen > 0)) return 0;
  const p = (v[0] * cam.right[0] + v[1] * cam.right[1] + v[2] * cam.right[2]) / (len * rlen);
  return Math.max(-1, Math.min(1, p));
}

// One frame's positions from `cell(i)` (wotm_web_voice), or null when there is no game, no fight, or no consistent read in `tries`:
// the sequence number must be even (not being written) and the same before and after. { slots: [[x, y, z] | null], cam, heights }
export function readPositions(cell, tries = 4) {
  for (let t = 0; t < tries; ++t) {
    const seq = cell(CELLS.seq);
    if (seq === undefined || seq % 2 !== 0) continue;
    const count = Math.min(SLOTS, cell(CELLS.slots));
    const slots = [];
    for (let i = 0; i < count; ++i)
      slots.push(cell(CELLS.has + i) ? [0, 1, 2].map((k) => cell(CELLS.pos + 3 * i + k)) : null);
    const heights = Array.from({ length: count }, (_, i) => cell(CELLS.height + i));
    const vec = (at) => [0, 1, 2].map((k) => cell(at + k));
    const cam = { ok: cell(CELLS.camOk) === 1, pos: vec(CELLS.camPos), fwd: vec(CELLS.camFwd), up: vec(CELLS.camUp), right: vec(CELLS.camRight) };
    if (cell(CELLS.seq) !== seq) continue;
    return count > 0 ? { slots, cam, heights } : null;
  }
  return null;
}

const FLAT = Object.freeze({ gain: 1, pan: 0, hear: true });

// Each other player's { gain, pan, hear }, by name. `names`: the match's seats in order (seat i is monster slot i); `you`: this
// player's seat; `gates`: a Map of HearGate by name, kept between frames. Flat (as in the lobby) when there are no positions, or
// when this player's or the other's monster has none (not in the fight yet). The listener is your monster; the camera only decides
// left and right
export function voiceMix({ positions, names, you, space, gates }) {
  const out = new Map();
  const mine = positions?.slots[you] ?? null;
  names.forEach((name, seat) => {
    if (seat === you || !name) return;
    const theirs = positions?.slots[seat] ?? null;
    if (!mine || !theirs) return out.set(name, { ...FLAT });
    const d = distance(mine, theirs);
    if (!gates.has(name)) gates.set(name, new HearGate());
    const hear = gates.get(name).update(d, space);
    out.set(name, { gain: hear ? proximityGain(d, space) : 0, pan: positions.cam.ok ? panFor(theirs, positions.cam) : 0, hear });
  });
  return out;
}

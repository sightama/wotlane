// ABOUTME: The global world on the front panel: what the Join global world button says from the lobby list, the waiting card's status
// ABOUTME: line from the server's WORLD line, and which species others already play. Pure functions; front.js draws them.
import { WORLD_CODE } from './lobby.js';

// The world's line in the lobby list (LOBBY WRLD ...) as the button's state: `available` false when the server has no world (the
// button stays hidden), `joinable` whether a click can get in now (a fight in progress takes no one until it empties)
export function worldSummary(lobbies) {
  const w = lobbies.find((l) => l.code === WORLD_CODE);
  if (!w) return { available: false, joinable: false, text: '' };
  if (w.playing && w.count >= w.max) return { available: true, joinable: false, text: `Full: ${w.count} of ${w.max} fighting.` };
  if (w.playing) return { available: true, joinable: false, text: `${w.count} of ${w.max} fighting. A fight is on; joining mid-fight is coming.` };
  if (w.count === 0) return { available: true, joinable: true, text: 'Empty. Be the first in.' };
  return { available: true, joinable: true, text: `${w.count} of ${w.max} waiting for the fight to start` };
}

// the open lobbies a player can join by code: the world has its own button
export function withoutWorld(lobbies) {
  return lobbies.filter((l) => l.code !== WORLD_CODE);
}

// the waiting card's line, from a WORLD line (parseWorld)
export function worldStatusLine(w) {
  if (w.fighting) return `The fight is on: ${w.seats} of ${w.max}.`;
  if (w.startIn === null) return `All ${w.max} places are taken. Starting.`;
  return `The fight starts in ${w.startIn} s. ${w.seats} of ${w.max} seated.`;
}

// the monster ids other members play: the world takes each species once
export function takenSpecies(members, myName) {
  return new Set(members.members.filter((m) => m.name !== myName).map((m) => m.monster));
}

// The world is a beta: visitors do not see its button. ?world=1 turns it on for this browser (kept), ?world=0 turns it off again.
// `storage` is localStorage (or anything that throws where the browser refuses it)
export function worldEnabled(search, storage) {
  const asked = new URLSearchParams(search).get('world');
  try {
    if (asked === '1') storage.setItem('wotlane.world', '1');
    else if (asked === '0') storage.removeItem('wotlane.world');
    return asked === '1' || (asked !== '0' && storage.getItem('wotlane.world') === '1');
  } catch {
    return asked === '1';
  }
}

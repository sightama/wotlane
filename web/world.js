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

// the stock cities the world rotates through (native/net/wotm_world_stages.hpp kDefaultCities)
const CITY_NAMES = { 1: 'Midtown Park', 2: 'Gamblers Gulch', 4: 'Metro City', 7: 'Baytown', 9: 'Tsunopolis', 11: 'Capitol' };
export function cityName(stage) {
  return CITY_NAMES[stage] ?? `Stage ${stage}`;
}

// the waiting card's line, from a WORLD line (parseWorld)
export function worldStatusLine(w) {
  if (w.rotating) return `The fight is over. Next city: ${cityName(w.next)}.`;
  if (w.fighting) return `The fight is on: ${w.seats} of ${w.max}.`;
  const city = w.stage ? `in ${cityName(w.stage)}` : '';
  if (w.startIn === null) return `All ${w.max} places are taken. Starting${city ? ', ' + city : ''}.`;
  return `The fight starts in ${w.startIn} s${city ? ', ' + city : ''}. ${w.seats} of ${w.max} seated.`;
}

// The vote on the next city, from a WORLD line while it is open (parseWorld; `mine` is the stage this player voted for), or null when it is not
export function voteView(w, mine) {
  if (!w?.fighting || !w.vote) return null;
  const top = Math.max(0, ...w.tally.map((t) => t.votes));
  return {
    endsIn: w.endsIn,
    nextName: cityName(w.next),
    choices: w.tally.map((t) => ({ stage: t.stage, name: cityName(t.stage), votes: t.votes, mine: t.stage === mine, leading: top > 0 && t.votes === top })),
  };
}

// The line as a press on `to` shows it before the server answers: the pick `from` (null: none) loses a vote and `to` gains one; the rest is the line's
export function withVote(w, from, to) {
  if (from === to) return w;
  return { ...w, tally: w.tally.map((t) => ({ ...t, votes: t.votes + (t.stage === to ? 1 : 0) - (t.stage === from ? 1 : 0) })) };
}

export function voteLine(view) {
  const top = Math.max(0, ...view.choices.map((c) => c.votes));
  return top > 0 ? `Next city in ${view.endsIn} s: ${view.nextName} leads.` : `Next city in ${view.endsIn} s. Vote below; with no votes it is ${view.nextName}.`;
}

// The rotation takes everyone out of the fight and the page reloads: it keeps who it was for a minute, so the reloaded page joins the world
// again by itself (the world keeps no place for a page that goes away)
export const REJOIN_TRIES = 10;
// After a failed try to join the world again: whether to try once more. Only while the world is still emptying (world-busy), up to REJOIN_TRIES,
// and only while the player has done nothing else (the front panel is showing, no lobby, no join under way)
export function retryWorldJoin({ frontHidden, inLobby, entering, tries, error }) {
  if (frontHidden || inLobby || entering || tries >= REJOIN_TRIES) return false;
  return /^world-busy\b/.test(String(error));
}

const REJOIN_KEY = 'wotlane.worldRejoin';
const REJOIN_MS = 60000;
export function storeWorldRejoin(storage, who, now) {
  try { storage?.setItem(REJOIN_KEY, JSON.stringify({ name: who.name, monster: who.monster, at: now })); } catch { /* storage refused: the player joins by hand */ }
}

// { name, monster } once, or null: none kept, older than a minute, or not in the forms the server takes
export function takeWorldRejoin(storage, now) {
  let kept = null;
  try {
    kept = JSON.parse(storage?.getItem(REJOIN_KEY) ?? 'null');
    storage?.removeItem(REJOIN_KEY);
  } catch {
    return null;
  }
  const ok = kept && now - kept.at < REJOIN_MS && /^[A-Za-z0-9_-]{1,16}$/.test(kept.name) && typeof kept.monster === 'string' && /^[0-9]+$/.test(kept.monster);
  return ok ? { name: kept.name, monster: kept.monster } : null;
}

// the monster ids four other members already play (all four stock costumes taken): the picker greys those out
export const MAX_PER_SPECIES = 4;
export function takenSpecies(members, myName) {
  const counts = new Map();
  for (const m of members.members) {
    if (m.name !== myName) counts.set(m.monster, (counts.get(m.monster) ?? 0) + 1);
  }
  return new Set([...counts].filter(([, n]) => n >= MAX_PER_SPECIES).map(([id]) => id));
}

// Every visitor sees the world's button. ?world=0 turns it off for this browser (kept), ?world=1 turns it on again.
// `storage` is localStorage (or anything that throws where the browser refuses it)
export function worldEnabled(search, storage) {
  const asked = new URLSearchParams(search).get('world');
  try {
    if (asked === '0') storage.setItem('wotlane.world', '0');
    else if (asked === '1') storage.removeItem('wotlane.world');
    return asked !== '0' && (asked === '1' || storage.getItem('wotlane.world') !== '0');
  } catch {
    return asked !== '0';
  }
}

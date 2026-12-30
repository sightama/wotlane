// ABOUTME: The global world on the front panel: what the Join global world button says from the lobby list, the waiting card's status
// ABOUTME: line from the server's WORLD line, and which species others already play. Pure functions; front.js draws them.
import { WORLD_CODE } from './lobby.js';
import { codeOfKeyName, readBinds } from './keybinds.js';

// The world's line in the lobby list (LOBBY WRLD ...) as the buttons' state: `available` false when the server has no world (the
// buttons stay hidden), `joinable` whether a click can get a seat now (a fight in progress takes a joiner in a free bot seat; a full
// one takes nobody), `watchable` whether Watch shows (a server that knows watching, `canWatch`: its wire level is WIRE_WATCH or more)
export function worldSummary(lobbies, { canWatch = false } = {}) {
  const w = lobbies.find((l) => l.code === WORLD_CODE);
  if (!w) return { available: false, joinable: false, watchable: false, text: '' };
  const watching = w.watching ? ` ${w.watching} watching.` : '';
  const out = (joinable, text) => ({ available: true, joinable, watchable: canWatch, text: text + watching });
  if (w.playing && w.count >= w.max) return out(false, `Full: ${w.count} of ${w.max} fighting.`);
  if (w.playing && w.botsOff) return out(true, `${w.count} of ${w.max} fighting (bots off). Joining restarts the fight with you.`);
  if (w.playing) return out(true, `${w.count} of ${w.max} fighting. A fight is on: join takes a free seat.`);
  if (w.count === 0) return out(true, 'Empty. Be the first in.');
  return out(true, `${w.count} of ${w.max} waiting for the fight to start.`);
}

// whether the listed world plays a big-map city (its LOBBY row says bigmap=1, which the server sends only to a page that can play one):
// the page then warms its 128 MB build before the player joins
export function worldOnBigMap(lobbies) {
  return !!lobbies.find((l) => l.code === WORLD_CODE)?.bigMap;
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

// whether this page can toggle bots on or off in the global world: only the first waiting fighter during an unlocked countdown, never a watcher
export function canToggleWorldBots(w, { myName = '', firstFighter = '', watching = false } = {}) {
  return !!(w && !w.fighting && !w.rotating && !watching && w.startIn !== null && !w.botsLocked && firstFighter && firstFighter === myName);
}

// a waiting card button only the countdown's starter sees (canToggleWorldBots): `act(world)` on click, disabled while it runs, its
// error to onError; `label(world)` its text
function bindStarterButton({ button, isActive, getWorld, act, label, onError }) {
  button.addEventListener('click', async () => {
    if (!isActive()) return;
    button.disabled = true;
    try {
      await act(getWorld());
    } catch (e) {
      onError?.(e);
    } finally {
      button.disabled = false;
    }
  });
  return {
    sync(w, state) {
      button.hidden = !isActive() || !canToggleWorldBots(w, state);
      button.textContent = label(w);
    },
  };
}

// wires the world waiting card's bots button to `setBots(nextBots)` and updates its visibility and label: Enable bots while the world
// has none (its default), Disable bots once the starter turned them on
export function bindWorldBots({ button, isActive, getWorld, setBots, onError }) {
  return bindStarterButton({ button, isActive, getWorld, onError, act: (w) => setBots(w?.bots === false),
    label: (w) => (w?.bots === false ? 'Enable bots' : 'Disable bots') });
}

// wires the waiting card's Start now button to `startNow()`: the starter ends the countdown at once instead of waiting it out (later
// players drop in to the fight)
export function bindWorldStartNow({ button, isActive, getWorld, startNow, onError }) {
  return bindStarterButton({ button, isActive, getWorld, onError, act: () => startNow(), label: () => 'Start now' });
}

// the waiting card's line, from a WORLD line (parseWorld); `watching`: this page watches rather than fights
export function worldStatusLine(w, { watching = false } = {}) {
  const you = watching ? ' You are watching.' : '';
  const bots = w.bots === false ? ' Bots off.' : '';
  if (w.rotating && w.joiner) return `${w.joiner} joined. Restarting the fight in ${cityName(w.next)}.`;
  if (w.rotating) return `The fight is over. Next city: ${cityName(w.next)}.`;
  if (w.fighting && w.waitBigMap) {   // a world that does not rotate names no city
    const map = w.stage ? `the big map of ${cityName(w.stage)}` : 'a big map';
    return `The fight on now plays ${map}, which this game can't load. You'll join the next fight.`;
  }
  if (w.fighting) {
    const restart = w.restartIn !== null && w.restartIn !== undefined ? ` Restarting in ${w.restartIn} s.` : '';
    return `The fight is on: ${w.seats} of ${w.max}.${bots}${restart}${you}`;
  }
  const city = w.stage ? `in ${cityName(w.stage)}` : '';
  if (w.startIn === null) return `All ${w.max} places are taken. Starting${city ? ', ' + city : ''}.${bots}${you}`;
  return `The fight starts in ${w.startIn} s${city ? ', ' + city : ''}. ${w.seats} of ${w.max} seated.${bots}${you}`;
}

// Keys that vote, in the order the cities show: the bottom row next to the WASD hand (C walks, the digits are the debug menu), then the
// right-hand letters; a key the player gave to a button (`used`, native key names) is skipped
const VOTE_KEY_ROW = ['X', 'V', 'B', 'N', 'M', 'Y', 'U', 'I', 'O', 'P', 'H', 'J', 'K', 'L'];
export function voteKeys(count, used) {
  return VOTE_KEY_ROW.filter((k) => !used.includes(k)).slice(0, count);
}

// The vote on the next city, from a WORLD line while it is open (parseWorld; `mine` is the stage this player voted for), or null when it is not.
// Each choice gets the key that votes for it (voteKeys; `used`: the keys the player's buttons take)
export function voteView(w, mine, used = []) {
  if (!w?.fighting || !w.vote) return null;
  const top = Math.max(0, ...w.tally.map((t) => t.votes));
  const keys = voteKeys(w.tally.length, used);
  return {
    endsIn: w.endsIn,
    nextName: cityName(w.next),
    choices: w.tally.map((t, i) => ({ stage: t.stage, name: cityName(t.stage), votes: t.votes, mine: t.stage === mine, leading: top > 0 && t.votes === top, key: keys[i] ?? null })),
  };
}

// The keys the player's buttons take (native key names), from settings.ini text (`controls`: web/controls.js CONTROLS); the defaults
// without a file
export function boundKeys(text, controls) {
  return [...readBinds(text ?? '', controls).values()].flat();
}

// The choice a key event votes for (its KeyboardEvent.code against the choices' keys), or null: a key with a modifier is a browser or
// system shortcut and stays one, and a key typed into a text field (the name box, a chat line) is that field's
const TEXT_FIELDS = ['INPUT', 'TEXTAREA', 'SELECT'];
export function voteKeyChoice(view, e) {
  if (!view || e.ctrlKey || e.altKey || e.metaKey) return null;
  if (e.target && (TEXT_FIELDS.includes(e.target.tagName) || e.target.isContentEditable)) return null;
  return view.choices.find((c) => c.key && codeOfKeyName(c.key) === e.code) ?? null;
}

// The line as a press on `to` shows it before the server answers: the pick `from` (null: none) loses a vote and `to` gains one; the rest is the line's
export function withVote(w, from, to) {
  if (from === to) return w;
  return { ...w, tally: w.tally.map((t) => ({ ...t, votes: t.votes + (t.stage === to ? 1 : 0) - (t.stage === from ? 1 : 0) })) };
}

// The line over the buttons: the game holds the mouse during the fight, so it says the keys vote and that Esc gives the mouse back. On the
// touch controls (`touch`) a tap votes and the panel is small, so it says only the time left
export function voteLine(view, { touch = false } = {}) {
  if (touch) return `Next city in ${view.endsIn} s`;
  const top = Math.max(0, ...view.choices.map((c) => c.votes));
  const how = 'Press a city\'s key to vote (Esc frees the mouse).';
  return top > 0 ? `Next city in ${view.endsIn} s: ${view.nextName} leads. ${how}` : `Next city in ${view.endsIn} s. ${how} With no votes it is ${view.nextName}.`;
}

// The rotation takes everyone out of the fight and the page reloads: it keeps who it was for a minute, so the reloaded page joins the world
// again by itself (the world keeps no place for a page that goes away)
export const REJOIN_TRIES = 10;
// After a failed try to join the world again: whether to try once more. Only while the world is still emptying (world-busy), up to REJOIN_TRIES,
// and only while the player has done nothing else (the front panel is showing, no lobby, no join under way)
// `text` led by the line that tells a page reloaded for a game update (front.js reloadForWorldBuild) why it reloaded: on its join, its
// waiting card and its fight's start, so the player sees it whether the world waits or a fight takes it at once
export function withUpdateNote(text, updated) {
  return updated ? `The game was updated.${text ? ` ${text}` : ''}` : text;
}

// The update note of a page reloaded for a game update, with one clear end: it leads the join's own lines (a world-busy retry keeps it)
// and the first screen past the join. A fight that takes the player at once shows it once (shown); the waiting card leads every status
// line with it (card: the countdown rewrites that line every second) until the card goes (cardGone, or the fight's start). The rejoin
// giving up or a choice of the player's own ends it (end). Past its end every line is plain, a later fight's and a private lobby's included
export function updateNote() {
  let on = false, onCard = false;
  return {
    get on() { return on; },
    begin() { on = true; },
    joining(text) { return withUpdateNote(text, on); },
    card(text) {
      onCard = onCard || on;
      on = false;
      return withUpdateNote(text, onCard);
    },
    cardGone() { onCard = false; },
    shown(text) { const line = withUpdateNote(text, on); on = false, onCard = false; return line; },
    end() { on = false, onCard = false; },
  };
}

export function retryWorldJoin({ frontHidden, inLobby, entering, tries, error }) {
  if (frontHidden || inLobby || entering || tries >= REJOIN_TRIES) return false;
  return /^world-busy\b/.test(String(error));
}

const REJOIN_KEY = 'wotlane.worldRejoin';
const REJOIN_MS = 60000;
// `who.watch`: the page was watching, and comes back as a watcher; `who.updated`: it reloaded for a game update (front.js says so)
export function storeWorldRejoin(storage, who, now) {
  try { storage?.setItem(REJOIN_KEY, JSON.stringify({ name: who.name, monster: who.monster, watch: !!who.watch, updated: !!who.updated, at: now })); } catch { /* storage refused: the player joins by hand */ }
}

// { name, monster, watch } once (with updated: true after a reload for a game update), or null: none kept, older than a minute, or not in the forms the server takes
export function takeWorldRejoin(storage, now) {
  let kept = null;
  try {
    kept = JSON.parse(storage?.getItem(REJOIN_KEY) ?? 'null');
    storage?.removeItem(REJOIN_KEY);
  } catch {
    return null;
  }
  // a player's monster is a stock one (the world takes no skins); a watcher's is only the picker's, skin and all (Play instead)
  const monster = kept?.watch === true ? /^[0-9]+(:[a-z_][a-z0-9_]*)?$/ : /^[0-9]+$/;
  const ok = kept && now - kept.at < REJOIN_MS && /^[A-Za-z0-9_-]{1,16}$/.test(kept.name) && typeof kept.monster === 'string' && monster.test(kept.monster);
  if (!ok) return null;
  return kept.updated === true ? { name: kept.name, monster: kept.monster, watch: kept.watch === true, updated: true }
                               : { name: kept.name, monster: kept.monster, watch: kept.watch === true };
}

// The server takes a member out of a world fight when its game falls 5 s behind the server's clock, and a joiner that can't catch up
// gives up. The page then rejoins the running fight once (a fresh state from the server's copy), at most once a minute per tab, and
// otherwise says what helps. `text`: the reason the match stopped. { rejoin, line }, or null when it stopped for another reason
const BEHIND_KEY = 'wotlane.worldFellBehind';
const BEHIND_RETRY_MS = 60000;
export function fellBehind(storage, text, now) {
  if (!/could not keep up|can't catch up with the fight/.test(String(text))) return null;
  let last = NaN;
  try { last = Number(storage?.getItem(BEHIND_KEY)); } catch { /* storage refused */ }
  if (Number.isFinite(last) && last > 0 && now - last < BEHIND_RETRY_MS)
    return { rejoin: false, line: 'Your device fell behind the fight again. Close other apps and tabs, then join again (an empty world starts with bots off).' };
  try { storage?.setItem(BEHIND_KEY, String(now)); } catch { /* storage refused: no cap, a minute's rejoins at most */ }
  return { rejoin: true, line: 'Your device fell behind the fight. Rejoining.' };
}

// The server lets a seat go when its game does not connect in time (a first visit on a slow line still downloading the game), and the
// game then finds its match gone ("unknown token"). By then its files are cached, so the page joins the world again by itself, at most
// SEAT_TRIES times in SEAT_TRIES_MS per tab, and otherwise says what happened. `text`: the reason the match stopped. { rejoin, line },
// or null when it stopped for another reason
const SEAT_KEY = 'wotlane.worldSeatLetGo';
const SEAT_TRIES = 3;
const SEAT_TRIES_MS = 600000;
export function seatLetGo(storage, text, now) {
  if (!/unknown token/.test(String(text))) return null;
  let tries = [];
  try { tries = JSON.parse(storage?.getItem(SEAT_KEY) ?? '[]'); } catch { /* storage refused or garbled: no tries kept */ }
  tries = (Array.isArray(tries) ? tries : []).filter((t) => Number.isFinite(t) && now - t < SEAT_TRIES_MS);
  if (tries.length >= SEAT_TRIES)
    return { rejoin: false, line: 'The game took too long to load again, so the server let your seat go. Join the world again when you are ready.' };
  try { storage?.setItem(SEAT_KEY, JSON.stringify([...tries, now])); } catch { /* storage refused: no cap */ }
  return { rejoin: true, line: 'The game took too long to load, so the server let your seat go. It is loaded now: joining the world again.' };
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

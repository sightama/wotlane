// ABOUTME: Prefetches the disc chunks an online match will load (its stage, each member's monster and costume: web/match_chunks.json) into
// ABOUTME: the disc cache while the lobby waits and as the game boots, so no player's fight load waits on the network. Page script.

// The costume each member gets, as the game hands them out (native/net/wotm_monsters.hpp fits): costumes asked for first (the first to ask
// gets it), then each automatic one takes the lowest free costume of the same monster from its first one (Goliath's 0 is a prototype),
// repeating past four. A creation's skin (not a number) has no disc costume: null
function costumesFor(members) {
  const asked = members.map((m) => (/^\d+$/.test(m.skin ?? '') ? Number(m.skin) : -1));
  const given = members.map(() => -1);
  const taken = (i, c) => members.some((m, j) => j !== i && given[j] === c && m.monster === members[i].monster);
  members.forEach((m, i) => { if (asked[i] >= 0 && !taken(i, asked[i])) given[i] = asked[i]; });
  members.forEach((m, i) => {
    for (let c = m.monster === 13 ? 1 : 0; given[i] < 0; ++c)
      if (c > 3 || !taken(i, c)) given[i] = c & 3;
  });
  return members.map((m, i) => (asked[i] < 0 && m.skin ? null : given[i]));
}

// The chunks of game.iso a match on `stage` (a stage number, or a map id: no stage list) with `members` ({monster, skin}) loads, sorted.
// `music: false` leaves out the stage chunks only its music covers (table.music), which the game reads once the stage is on screen
// A fight of 3 fighters or more loads the low resolution sound banks (table.many) in place of the 2-fighter ones (of exactly 3, but the
// first fighter's: SoundManager::loadRTSoundBanks): a monster's chunks that only its 2-fighter bank covers (its `few`) are left out
// then, unless another list of the match has them
function matchChunkList(table, stage, members, { music = true } = {}) {
  const late = new Set(music ? [] : table.music?.[stage] ?? []);
  const out = new Set((table.stages?.[stage] ?? []).filter((c) => !late.has(c)));
  const many = members.length >= 3;
  if (many) for (const c of table.many ?? []) out.add(c);
  costumesFor(members).forEach((costume, i) => {
    const m = table.monsters?.[members[i].monster];
    if (!m) return;
    const full = !many || (members.length === 3 && i === 0);
    const few = new Set(full ? [] : m.few ?? []);
    for (const c of m.all) if (!few.has(c)) out.add(c);
    for (const c of (costume === null ? [] : m.costumes[costume] ?? [])) out.add(c);
  });
  return [...out].sort((a, b) => a - b);
}

// The species a player can pick (4 costumes on the disc: wotm_monsters.hpp playable), ascending, from match_chunks.json's monsters
function playableOf(table) {
  return Object.entries(table.monsters ?? {}).filter(([, m]) => (m.costumes ?? []).length === 4).map(([n]) => Number(n)).sort((a, b) => a - b);
}

// The bot seats of a world fight with bots, as wotm_server's startMatch fills them after the humans' seats up to `seats`: each takes
// the lowest playable species no seat holds yet (a held pick compared as its text, monster[:skin], as the server does), and past those
// the one fewest seats hold (leastUsedSpecies; 0, none, when every one is at 4). The cases in native/net/world_bot_species.txt pin it
// to the server's own MATCH lines. Only a guess for the prefetch: the MATCH line's list is what the game loads
const MAX_OF_ONE = 4;
function worldBotMembers(humans, seats, playable) {
  const held = humans.map((m) => (m.skin ? `${m.monster}:${m.skin}` : String(m.monster)));
  const bots = [];
  for (let k = humans.length; k < seats; ++k) {
    let species = playable.find((s) => !held.includes(String(s)));
    if (species === undefined) {
      species = 0;
      let fewest = MAX_OF_ONE;
      for (const s of playable) {
        const n = held.filter((x) => parseInt(x, 10) === s).length;
        if (n < fewest) species = s, fewest = n;
      }
    }
    held.push(String(species));
    bots.push({ monster: species, skin: '' });
  }
  return bots;
}

// WOTM_MATCH ("<monster>[:<skin>],...,<stage>", web/lobby.js matchEnv) as {stage, members}; null when there is none
function matchOfEnv(value) {
  const parts = String(value ?? '').split(',').filter(Boolean);
  if (parts.length < 2) return null;
  const stage = parts.pop();
  return { stage, members: parts.map((p) => { const [monster, skin = ''] = p.split(':'); return { monster: Number(monster), skin }; }) };
}

// Fetches a lobby's match chunks once its choices have held still for `delayMs` (or the `waitMs` a call gives), `CONCURRENCY` chunks
// at a time (the lobby's WebSocket is never starved); a new choice stops the fetch of the one it replaces (chunks already in stay
// cached), cancel() drops the current one (a lobby left), stop() ends it all. `music` as in matchChunkList, fetched after the rest
// (the load never reads it): the game's boot asks without it (boot.js); a choice asked the same way twice is one fetch. `bots`: a world
// fight with bots on and that many seats, whose bot seats' monsters (worldBotMembers) are warmed too. A lobby's fetch starts once
// `ready()` settles (the page's wasm and boot chunks: they share the line and the game needs them first); the game's boot (`booting`)
// does not wait for it, and from its ask until cancel() the lobby's asks are ignored (the lobby still tells its changes while the game
// loads the match it booted); a later boot ask still replaces it.
// `prefetch(chunks, opts)` is disc_cache.js prefetch on game.iso; `table()` gives match_chunks.json (or throws: nothing is fetched)
const CONCURRENCY = 4;
function createMatchWarmer({ prefetch, table, ready = () => Promise.resolve(), delayMs = 1000, setTimer = setTimeout, clearTimer = clearTimeout }) {
  let gen = 0, timer = 0, key = '', stopped = false, booted = false;
  return {
    want(stage, members, waitMs = delayMs, { music = true, bots = 0, booting = false } = {}) {
      const next = JSON.stringify([stage, members.map((m) => [m.monster, m.skin ?? '']), music, bots, booting]);
      if (stopped || next === key || (booted && !booting)) return;
      key = next;
      booted ||= booting;
      const mine = ++gen;
      const gone = () => stopped || mine !== gen;
      clearTimer(timer);
      timer = setTimer(async () => {
        let load, late;
        try {
          const t = await table();
          const all = bots > members.length ? [...members, ...worldBotMembers(members, bots, playableOf(t))] : members;
          load = matchChunkList(t, stage, all, { music: false });
          late = music ? matchChunkList(t, stage, all).filter((c) => !load.includes(c)) : [];
        } catch { if (mine === gen) key = ''; return; }   // asked again next time
        if (!booting) await Promise.resolve().then(ready).catch(() => {});   // a failed wasm or boot list: the lobby still warms
        const opts = { maxRun: 1, concurrency: CONCURRENCY, stop: gone };
        if (!gone() && load.length) await prefetch(load, opts);
        if (!gone() && late.length) await prefetch(late, opts);
      }, waitMs);
    },
    // the lobby was left: its fetch stops, and the next lobby's choices warm again (the boot's ask no longer holds them back)
    cancel() {
      ++gen;
      key = '';
      booted = false;
      clearTimer(timer);
    },
    stop() {
      stopped = true;
      clearTimer(timer);
    },
  };
}

// Whether `chunks` 1 MiB chunks fetched now would be kept: a Cache API that works (a private window's can throw) and room under 90% of
// the storage quota (disc_cache.js stores nothing past it). Otherwise a prefetch would only download what the game then downloads again
async function canKeepChunks({ caches, estimate }, chunks) {
  try {
    if (!caches) return false;
    await caches.keys();
    if (!estimate) return true;
    const { usage = 0, quota = 0 } = await estimate();
    return quota > 0 && usage + chunks * (1 << 20) <= quota * 0.9;
  } catch {
    return false;
  }
}

if (typeof module !== 'undefined' && module.exports) module.exports = { costumesFor, matchChunkList, matchOfEnv, createMatchWarmer, canKeepChunks, worldBotMembers, playableOf };
if (typeof window !== 'undefined') {
  // the page's one warmer: the lobby (front.js) tells it each choice, the game's boot (boot.js wotmStart) the match it starts
  let table = null;
  const warmer = createMatchWarmer({
    ready: () => window.wotmBootWarm,   // boot.js: the wasm and the boot chunks, settled (never rejects)
    table: () => (table ??= fetch('match_chunks.json').then((r) => { if (!r.ok) throw new Error(`HTTP ${r.status}`); return r.json(); }).catch((e) => { table = null; throw e; })),
    prefetch: async (chunks, opts) => {
      const storage = navigator.storage;
      if (await canKeepChunks({ caches: window.caches, estimate: storage?.estimate ? () => storage.estimate() : null }, chunks.length))
        await window.wotmDiscCache?.prefetch(fetch, '/data/game.iso', chunks, opts);
    },
  });
  window.wotmMatchPrefetch = { warmer, matchOfEnv };
}

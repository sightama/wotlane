// ABOUTME: The kills and deaths counter drawn over the game in the global world: reads each fighter's kills (rounds won) and deaths from the
// ABOUTME: cells the game publishes (wotm_web_result) and shows "K 3  D 1" for you plus the standings. Reads game state, never writes it.
'use strict';

// a classic script shares the page's global scope with the other scripts (result_card_ui.js has its own POLL_MS): everything stays in here
(function () {
const Score = typeof module !== 'undefined' && module.exports ? require('./match_result.js') : globalThis.wotmResult;
// cells after the score's own (native/wotm_matchresult.hpp): TRACKED is the number of fighters once the game counts kills and deaths, and each
// fighter's deaths follow from DEATHS and its kills from KILLS. The game keeps rounds won for players 1 and 2 only, so before TRACKED the
// kills shown are those (a game that publishes fewer cells reads 0 for these cells: kills alone, without deaths).
const TRACKED = 21;
const DEATHS = 22;
const KILLS = 52;   // DEATHS + 30: every seat of a world, past 16 on a big map (wotm_matchresult.hpp kMaxSeats)
const POLL_MS = 250;
const NBSP = ' ';

// `cell(i)`: wotm_web_result (undefined where the game has not started). Deaths are null while the game does not count them
function readKd(cell) {
  const score = Score.readResult(cell);
  const n = (i) => { const v = Number(cell?.(i)); return Number.isFinite(v) ? v : 0; };
  const counted = score.session ? Math.max(0, Math.min(KILLS - DEATHS, n(TRACKED))) : 0;
  const tracked = counted >= 1;
  // the score lists the monsters the game calls players (at most 4); the other seats of a bigger match are counted too, with no type
  const fighters = Array.from({ length: tracked ? Math.max(counted, score.fighters.length) : score.fighters.length }, (_, i) => score.fighters[i] ?? { type: -1, wins: 0 });
  return {
    session: score.session,
    tracked,
    fighters: fighters.map((f, i) => ({ type: f.type, kills: tracked ? n(KILLS + i) : f.wins, deaths: tracked ? n(DEATHS + i) : null })),
  };
}

// The game publishes its cells one by one, so a read can land between two of them: read until two reads in a row agree
function readKdStable(cell, tries = 4) {
  let last = readKd(cell);
  for (let i = 1; i < tries; i++) {
    const next = readKd(cell);
    if (JSON.stringify(next) === JSON.stringify(last)) return next;
    last = next;
  }
  return last;
}

// "K 3  D 1" (two no-break spaces between, so the line never wraps); kills alone while deaths are not counted
function kdText(kills, deaths) {
  return deaths === null ? `K ${kills}` : `K ${kills}${NBSP}${NBSP}D ${deaths}`;
}

// Every fighter by kills, then fewer deaths, then slot; fighters with the same kills and deaths share a rank. `names`: the match's
// names in slot order; `you`: this player's slot
function standings(kd, names, you) {
  const rows = kd.fighters.map((f, slot) => ({ slot, name: names[slot] || (f.type < 0 ? `Player ${slot + 1}` : Score.monsterName(f.type)), kills: f.kills, deaths: f.deaths, you: slot === you }));
  rows.sort((a, b) => b.kills - a.kills || (a.deaths ?? 0) - (b.deaths ?? 0) || a.slot - b.slot);
  let rank = 0;
  rows.forEach((r, i) => {
    const prev = rows[i - 1];
    if (!prev || prev.kills !== r.kills || prev.deaths !== r.deaths) rank = i + 1;
    r.rank = rank;
  });
  return rows;
}

// The standings rows the list shows: the top 8, and your own row after them when you rank lower (a world of 16 seats would run the
// list off a phone's screen)
const SHOWN = 8;
function shownRows(rows) {
  const top = rows.slice(0, SHOWN);
  const mine = rows.findIndex((r) => r.you);
  return mine >= SHOWN ? [...top, rows[mine]] : top;
}

// Keeps `main` (your K/D text) and `list` (the standings) current from the cells; `root` shows while a session runs. `makeItem` turns a
// standings row into a list element. Returns a function that stops it.
function watchKd({ root, main, list, cell, names, you, setTimer, clearTimer, makeItem }) {
  let shown = '';
  const id = setTimer(() => {
    const kd = readKdStable(cell);
    root.hidden = !kd.session || kd.fighters.length === 0;
    if (root.hidden) return;
    const rows = standings(kd, names, you);
    const key = JSON.stringify(rows);
    if (key === shown) return;   // nothing changed: no DOM work four times a second
    shown = key;
    const mine = rows.find((r) => r.you) ?? { kills: 0, deaths: kd.tracked ? 0 : null };
    main.textContent = kdText(mine.kills, mine.deaths);
    list.replaceChildren(...shownRows(rows).map(makeItem));
  }, POLL_MS);
  return () => clearTimer(id);
}

// The page's counter (index.html #kd, #kdMain, #kdList): watchKd on its elements, a press on the counter opens and closes the standings,
// and `focus` gives the keyboard back to the game after it. `cell` is wotm_web_result; returns the function that stops it
function mountKd({ doc, cell, names, you, setTimer, clearTimer, focus }) {
  const root = doc.getElementById('kd'), main = doc.getElementById('kdMain'), list = doc.getElementById('kdList');
  main.addEventListener('click', (e) => {
    list.hidden = !list.hidden;
    main.setAttribute('aria-expanded', String(!list.hidden));
    if (e.detail > 0) focus?.();   // a press gives the keyboard back to the game; a keyboard activation keeps it on the counter
  });
  const makeItem = (s) => {
    const li = doc.createElement('li');
    if (s.you) li.className = 'you';
    li.textContent = `${s.rank}. ${s.name}  ${kdText(s.kills, s.deaths)}`;
    return li;
  };
  return watchKd({ root, main, list, cell, names, you, setTimer, clearTimer, makeItem });
}

if (typeof module !== 'undefined' && module.exports) module.exports = { TRACKED, DEATHS, KILLS, readKd, readKdStable, kdText, standings, shownRows, watchKd, mountKd };
else Object.assign(globalThis, { wotmKd: { TRACKED, DEATHS, KILLS, readKd, readKdStable, kdText, standings, shownRows, watchKd, mountKd } });
})();

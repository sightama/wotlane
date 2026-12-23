// ABOUTME: Tests for web/kd_overlay.js: reading each fighter's kills and deaths from the cells the game publishes, the K/D text, the
// ABOUTME: standings, and the overlay element that follows the cells. Read-only: nothing is written to the game. Run: node --test web/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';

const K = createRequire(import.meta.url)('./kd_overlay.js');
const { TRACKED, DEATHS, KILLS, readKd, kdText, standings, shownRows, watchKd } = K;

// cells as the game publishes them: 0 session, 1 fighters, 2 target, 3 rounds, 4 winner, then type and wins per fighter (5 + 2 i), and
// for kills and deaths: TRACKED = 1 when the game counts deaths, DEATHS + i each fighter's
const cells = ({ session = 1, fighters, tracked = 0, deaths = [] }) => {
  const c = new Array(KILLS + 16).fill(0);
  c[0] = session;
  c[1] = fighters.length;
  fighters.forEach(([type, wins], i) => { c[5 + 2 * i] = type; c[6 + 2 * i] = wins; });
  c[TRACKED] = tracked;
  if (tracked) fighters.forEach(([, kills], i) => { c[KILLS + i] = kills; });   // the game's own kill cells carry the same numbers
  deaths.forEach((d, i) => { c[DEATHS + i] = d; });
  return c;
};
const read = (c) => readKd((i) => c[i]);

test('kills are the wins; deaths are null until the game counts them', () => {
  const r = read(cells({ fighters: [[3, 4], [1, 2]] }));
  assert.deepEqual(r, { session: true, tracked: false, fighters: [{ type: 3, kills: 4, deaths: null }, { type: 1, kills: 2, deaths: null }] });
});

test('deaths are read once the game says it counts them', () => {
  const r = read(cells({ fighters: [[3, 4], [1, 2]], tracked: 1, deaths: [1, 5] }));
  assert.equal(r.tracked, true);
  assert.deepEqual(r.fighters.map((f) => f.deaths), [1, 5]);
});

test('once the game counts K/D, kills come from its own cells (the game keeps rounds won for players 1 and 2 only)', () => {
  const c = cells({ fighters: [[3, 0], [1, 0], [5, 0]], tracked: 1, deaths: [0, 0, 2] });
  c[KILLS + 2] = 4;   // player 3 has kills although its rounds won stay 0
  assert.deepEqual(read(c).fighters.map((f) => f.kills), [0, 0, 4]);
});

test('the standings show the top 8 and, ranked lower, your own row: 16 rows would run off a phone screen', () => {
  const rows = Array.from({ length: 16 }, (_, slot) => ({ slot, rank: slot + 1, you: slot === 12 }));
  assert.deepEqual(shownRows(rows).map((r) => r.slot), [0, 1, 2, 3, 4, 5, 6, 7, 12]);
  rows[12].you = false; rows[3].you = true;
  assert.deepEqual(shownRows(rows).map((r) => r.slot), [0, 1, 2, 3, 4, 5, 6, 7]);
  assert.equal(shownRows(rows.slice(0, 6)).length, 6);
});

test('the seats counted stop at the 30 published', () => {
  const c = new Array(KILLS + 30).fill(0);
  c[0] = 1; c[TRACKED] = 34;
  assert.equal(read(c).fighters.length, 30);
});

test('a world of 16 seats: every seat\'s kills and deaths are read, in the cells after the score\'s 8 fighters', () => {
  assert.deepEqual([TRACKED, DEATHS, KILLS], [21, 22, 52]);   // native/wotm_matchresult.hpp kKdTracked, kKdDeaths, kKdKills
  const c = new Array(KILLS + 16).fill(0);
  c[0] = 1; c[1] = 4;
  c[TRACKED] = 16;
  c[DEATHS + 15] = 2; c[KILLS + 15] = 5; c[KILLS + 8] = 1;
  const r = read(c);
  assert.equal(r.fighters.length, 16);
  assert.deepEqual(r.fighters[15], { type: -1, kills: 5, deaths: 2 });
  assert.equal(r.fighters[8].kills, 1);
  assert.equal(standings(r, [], 15).find((s) => s.you).kills, 5);
});

test('a big-map world of 30 seats: seats past 16 have their kills and deaths too (wotm_matchresult.hpp kMaxSeats 30)', () => {
  const c = new Array(KILLS + 30).fill(0);
  c[0] = 1; c[1] = 4;
  c[TRACKED] = 30;
  c[DEATHS + 29] = 3; c[KILLS + 29] = 8; c[KILLS + 20] = 2;
  const r = read(c);
  assert.equal(r.fighters.length, 30);
  assert.deepEqual(r.fighters[29], { type: -1, kills: 8, deaths: 3 });
  assert.equal(r.fighters[20].kills, 2);
});

test('TRACKED carries the slots counted, so fighters past the score\'s own (players 5 and up) are read too', () => {
  const c = cells({ fighters: [[3, 0], [1, 0], [5, 0], [2, 0]], tracked: 6, deaths: [0, 0, 0, 0, 2, 3] });
  c[KILLS + 4] = 1; c[KILLS + 5] = 7;
  const r = read(c);
  assert.equal(r.tracked, true);
  assert.equal(r.fighters.length, 6);
  assert.deepEqual(r.fighters[5], { type: -1, kills: 7, deaths: 3 });
  assert.equal(standings(r, ['A', 'B', 'C', 'D', 'E', 'F'], 5).find((s) => s.you).kills, 7);
  // a seat with no name and no type is "Player n", not a made-up monster
  assert.equal(standings(r, [], 5).find((s) => s.slot === 5).name, 'Player 6');
});

test('menus and a missing export read as no session', () => {
  assert.equal(readKd(undefined).session, false);
  assert.equal(read(cells({ session: 0, fighters: [] })).session, false);
  assert.deepEqual(readKd(() => NaN).fighters, []);
});

test('kdText reads K 3  D 1, and just K while deaths are not counted', () => {
  assert.equal(kdText(3, 1), 'K 3  D 1');
  assert.equal(kdText(0, 0), 'K 0  D 0');
  assert.equal(kdText(7, null), 'K 7');
});

test('standings order by kills, then fewer deaths, then slot, and mark you with a shared rank for ties', () => {
  const r = read(cells({ fighters: [[3, 2], [1, 5], [5, 5], [2, 0]], tracked: 1, deaths: [0, 3, 1, 0] }));
  const s = standings(r, ['Ana', 'Bia', 'Cy', 'Dee'], 3);
  assert.deepEqual(s.map((x) => [x.name, x.kills, x.deaths, x.rank, x.you]), [
    ['Cy', 5, 1, 1, false], ['Bia', 5, 3, 2, false], ['Ana', 2, 0, 3, false], ['Dee', 0, 0, 4, true]]);
});

test('standings name a fighter without a name by its monster', () => {
  const r = read(cells({ fighters: [[3, 1]] }));
  assert.equal(standings(r, [], 0)[0].name, 'Togera');
});

// a stand-in for the overlay's two elements
const fakeRoot = () => {
  const make = () => ({ hidden: true, textContent: '', children: [], attrs: {}, replaceChildren(...c) { this.children = c; }, setAttribute(k, v) { this.attrs[k] = v; } });
  return { root: make(), main: make(), list: make() };
};

test('watchKd shows your numbers while a session runs and hides in menus', () => {
  const el = fakeRoot();
  let c = cells({ fighters: [[3, 2], [1, 1]], tracked: 1, deaths: [0, 1] });
  let tick;
  const stop = watchKd({ ...el, cell: (i) => c[i], names: ['Ana', 'Bia'], you: 1, setTimer: (fn) => { tick = fn; return 7; }, clearTimer: (id) => assert.equal(id, 7), makeItem: (s) => s });
  tick();
  assert.equal(el.root.hidden, false);
  assert.equal(el.main.textContent, 'K 1  D 1');
  c = cells({ fighters: [[3, 3], [1, 1]], tracked: 1, deaths: [0, 2] });
  tick();
  assert.equal(el.main.textContent, 'K 1  D 2');
  c = cells({ session: 0, fighters: [] });
  tick();
  assert.equal(el.root.hidden, true);
  stop();
});

test('a read torn by a publish in progress is repeated until two reads agree', () => {
  const good = cells({ fighters: [[3, 4], [1, 2]], tracked: 1, deaths: [1, 0] });
  const torn = cells({ fighters: [[3, 4], [1, 2]], tracked: 1, deaths: [1, 0] });
  torn[KILLS] = 9;   // kills of the next frame, deaths of this one
  let reads = 0;
  const cell = (i) => { if (i === 0) reads++; return (reads === 1 ? torn : good)[i]; };
  assert.equal(K.readKdStable(cell).fighters[0].kills, 4);
});

test('watchKd rebuilds the standings only when they change', () => {
  const el = fakeRoot();
  let builds = 0;
  el.list.replaceChildren = (...c) => { builds++; el.list.children = c; };
  const c = cells({ fighters: [[3, 2], [1, 1]], tracked: 1, deaths: [0, 1] });
  let tick;
  watchKd({ ...el, cell: (i) => c[i], names: ['Ana', 'Bia'], you: 0, setTimer: (fn) => { tick = fn; return 1; }, clearTimer() {}, makeItem: (s) => s });
  tick(); tick(); tick();
  assert.equal(builds, 1);
  c[KILLS] = 3;
  tick();
  assert.equal(builds, 2);
});

test('watchKd lists every fighter for the expanded view', () => {
  const el = fakeRoot();
  const c = cells({ fighters: [[3, 2], [1, 1]], tracked: 1, deaths: [0, 1] });
  let tick;
  watchKd({ ...el, cell: (i) => c[i], names: ['Ana', 'Bia'], you: 0, setTimer: (fn) => { tick = fn; return 1; }, clearTimer() {}, makeItem: (s) => s });
  tick();
  assert.deepEqual(el.list.children.map((s) => `${s.rank} ${s.name} ${kdText(s.kills, s.deaths)}`), ['1 Ana K 2  D 0', '2 Bia K 1  D 1']);
});

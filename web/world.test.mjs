// ABOUTME: Tests for web/world.js: what the Join global world button says from the lobby list, the waiting card's status line from the
// ABOUTME: server's WORLD line, and which species are free to pick. Run: node --test web/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { worldSummary, worldStatusLine, takenSpecies, withoutWorld, worldEnabled } from './world.js';
import { parseLine, parseLobby } from './lobby.js';

const lobby = (line) => parseLobby(parseLine(line));

test('no world in the list: the button stays away (a server without --world)', () => {
  assert.deepEqual(worldSummary([lobby('LOBBY ABCD waiting 1/8 open Fun Ana Ana')]), { available: false, joinable: false, text: '' });
});

test('an empty world invites the first player', () => {
  const s = worldSummary([lobby('LOBBY WRLD waiting 0/8 open World - -')]);
  assert.deepEqual(s, { available: true, joinable: true, text: 'Empty. Be the first in.' });
});

test('players waiting for the start, a fight with seats free, and a full world', () => {
  assert.equal(worldSummary([lobby('LOBBY WRLD waiting 3/8 open World - A,B,C')]).text, '3 of 8 waiting for the fight to start');
  const fight = worldSummary([lobby('LOBBY WRLD playing 5/8 open World - A,B,C,D,E')]);
  assert.equal(fight.text, '5 of 8 fighting. A fight is on; joining mid-fight is coming.');
  assert.equal(fight.joinable, false);
  const full = worldSummary([lobby('LOBBY WRLD playing 8/8 open World - A,B,C,D,E,F,G,H')]);
  assert.equal(full.text, 'Full: 8 of 8 fighting.');
  assert.equal(full.joinable, false);
});

test('withoutWorld leaves the world out of the open lobbies list', () => {
  const list = [lobby('LOBBY WRLD waiting 0/8 open World - -'), lobby('LOBBY ABCD waiting 1/8 open Fun Ana Ana')];
  assert.deepEqual(withoutWorld(list).map((l) => l.code), ['ABCD']);
});

test('the waiting card counts down and then says the fight is on', () => {
  assert.equal(worldStatusLine({ fighting: false, seats: 2, max: 8, startIn: 11 }), 'The fight starts in 11 s. 2 of 8 seated.');
  assert.equal(worldStatusLine({ fighting: false, seats: 1, max: 8, startIn: 1 }), 'The fight starts in 1 s. 1 of 8 seated.');
  assert.equal(worldStatusLine({ fighting: false, seats: 8, max: 8, startIn: null }), 'All 8 places are taken. Starting.');
  assert.equal(worldStatusLine({ fighting: true, seats: 3, max: 8, startIn: null }), 'The fight is on: 3 of 8.');
});

// front.js is a module with a DOM; these read its source, as the page's other structure tests do
const front = readFileSync(new URL('./front.js', import.meta.url), 'utf8');

test('the world is never remembered as a lobby to come back to', () => {
  assert.match(front, /client\.onToken = \(\{ code, token \}\) => \{ if \(code !== WORLD_CODE\) storeRejoin\(/);
  assert.match(front, /if \(client\.code !== WORLD_CODE\) try \{ sessionStorage\.setItem\('wotlane\.lobby'/);
});

test('a typed or listed WRLD code takes the world path, not the plain lobby view', () => {
  assert.match(front, /if \(join && code === WORLD_CODE\) return joinWorld\(\);/);
});

test('the first WORLD line after the join is kept for the card, which shows it as soon as it opens', () => {
  assert.match(front, /client\.onWorld = \(w\) => \{ lastWorld = w; if \(inWorld\) say\(worldStatusLine\(w\)\); \};/);
  assert.match(front, /say\(lastWorld \? worldStatusLine\(lastWorld\) : 'Waiting for the fight to start\.'\);/);
});

test('takenSpecies lists what others play, never your own pick', () => {
  const members = { owner: '', members: [{ name: 'Ana', monster: 3 }, { name: 'Bia', monster: 5 }, { name: 'Cy', monster: 1 }] };
  assert.deepEqual([...takenSpecies(members, 'Bia')].sort(), [1, 3]);
});

const memory = (init = {}) => { const m = { ...init }; return { getItem: (k) => m[k] ?? null, setItem: (k, v) => { m[k] = String(v); }, removeItem: (k) => { delete m[k]; }, m }; };

test('the world is off for visitors, on with ?world=1 (and then remembered), off again with ?world=0', () => {
  const s = memory();
  assert.equal(worldEnabled('', s), false);
  assert.equal(worldEnabled('?world=1', s), true);
  assert.equal(worldEnabled('', s), true);   // remembered in this browser
  assert.equal(worldEnabled('?world=0', s), false);
  assert.equal(worldEnabled('', s), false);
  assert.equal(worldEnabled('?world=yes', memory()), false);   // only 1 turns it on
});

test('a browser that refuses storage still gets the world for the page that asked', () => {
  const broken = { getItem() { throw new Error('off'); }, setItem() { throw new Error('off'); }, removeItem() { throw new Error('off'); } };
  assert.equal(worldEnabled('?world=1', broken), true);
  assert.equal(worldEnabled('', broken), false);
});

test('the front panel shows the world button only behind the flag', () => {
  assert.match(front, /const worldOn = worldEnabled\(location\.search, localStorage\)/);
  assert.match(front, /\$\('joinWorld'\)\.hidden = !worldOn \|\| !world\.available;/);
});

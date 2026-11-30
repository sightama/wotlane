// ABOUTME: Tests for web/world.js: what the Join global world button says from the lobby list, the waiting card's status line from the
// ABOUTME: server's WORLD line, and which species are free to pick. Run: node --test web/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { worldSummary, worldStatusLine, takenSpecies, withoutWorld } from './world.js';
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

test('takenSpecies lists what others play, never your own pick', () => {
  const members = { owner: '', members: [{ name: 'Ana', monster: 3 }, { name: 'Bia', monster: 5 }, { name: 'Cy', monster: 1 }] };
  assert.deepEqual([...takenSpecies(members, 'Bia')].sort(), [1, 3]);
});

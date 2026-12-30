// ABOUTME: Tests for web/world.js: what the Join global world button says from the lobby list, the waiting card's status line from the
// ABOUTME: server's WORLD line, and which species are free to pick. Run: node --test web/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { worldSummary, worldOnBigMap, worldStatusLine, canToggleWorldBots, bindWorldBots, bindWorldStartNow, takenSpecies, withoutWorld, worldEnabled, cityName, voteView, voteLine, voteKeys, voteKeyChoice, boundKeys, storeWorldRejoin, takeWorldRejoin, retryWorldJoin, withVote, fellBehind, seatLetGo, withUpdateNote, updateNote } from './world.js';
import { parseLine, parseLobby } from './lobby.js';

const lobby = (line) => parseLobby(parseLine(line));

test('no world in the list: the button stays away (a server without --world)', () => {
  assert.deepEqual(worldSummary([lobby('LOBBY ABCD waiting 1/8 open Fun Ana Ana')]), { available: false, joinable: false, watchable: false, text: '' });
});

test('an empty world invites the first player', () => {
  const s = worldSummary([lobby('LOBBY WRLD waiting 0/8 open World - -')]);
  assert.deepEqual(s, { available: true, joinable: true, watchable: false, text: 'Empty. Be the first in.' });
});

test('players waiting for the start, a fight with seats free, and a full world', () => {
  assert.equal(worldSummary([lobby('LOBBY WRLD waiting 3/8 open World - A,B,C')]).text, '3 of 8 waiting for the fight to start.');
  const fight = worldSummary([lobby('LOBBY WRLD playing 5/8 open World - A,B,C,D,E')]);
  assert.equal(fight.text, '5 of 8 fighting. A fight is on: join takes a free seat.');
  assert.equal(fight.joinable, true);   // a free bot seat takes a joiner (drop-in)
  // a bots-on fight of one: the server lists its people only, so the seven bot seats read as free
  const alone = worldSummary([lobby('LOBBY WRLD playing 1/8 open World - Ana')]);
  assert.equal(alone.text, '1 of 8 fighting. A fight is on: join takes a free seat.');
  assert.equal(alone.joinable, true);
  const full = worldSummary([lobby('LOBBY WRLD playing 8/8 open World - A,B,C,D,E,F,G,H')]);
  assert.equal(full.text, 'Full: 8 of 8 fighting.');
  assert.equal(full.joinable, false);
});

test('the Watch button shows when the server knows watching, and the line counts the watchers', () => {
  const fight = worldSummary([lobby('LOBBY WRLD playing 5/8 open World - A,B,C,D,E watching=2')], { canWatch: true });
  assert.equal(fight.text, '5 of 8 fighting. A fight is on: join takes a free seat. 2 watching.');
  assert.equal(fight.watchable, true);
  assert.equal(worldSummary([lobby('LOBBY WRLD waiting 0/8 open World - -')], { canWatch: true }).watchable, true);   // a watcher waits for the fight
  assert.equal(worldSummary([lobby('LOBBY WRLD playing 5/8 open World - A,B,C,D,E watching=2')]).watchable, false);   // an older server
  assert.equal(worldSummary([lobby('LOBBY WRLD playing 8/8 open World - A,B,C,D,E,F,G,H watching=0')], { canWatch: true }).text, 'Full: 8 of 8 fighting.');
});

test('the waiting card tells a watcher it is watching', () => {
  assert.equal(worldStatusLine({ fighting: false, seats: 2, max: 8, startIn: 11 }, { watching: true }), 'The fight starts in 11 s. 2 of 8 seated. You are watching.');
  assert.equal(worldStatusLine({ fighting: true, seats: 3, max: 8, startIn: null }, { watching: true }), 'The fight is on: 3 of 8. You are watching.');
  // a member that waits out a fight on the big map it cannot play: it joins the next one
  assert.equal(worldStatusLine({ fighting: true, seats: 3, max: 8, startIn: null, stage: '9', waitBigMap: true }),
    `The fight on now plays the big map of ${cityName('9')}, which this game can't load. You'll join the next fight.`);
  // a world that does not rotate names no city: the card says a big map
  assert.equal(worldStatusLine({ fighting: true, seats: 3, max: 8, startIn: null, stage: null, waitBigMap: true }),
    "The fight on now plays a big map, which this game can't load. You'll join the next fight.");
  assert.equal(worldStatusLine({ rotating: true, fighting: false, seats: 0, max: 8, next: '7', stage: '9' }, { watching: true }), 'The fight is over. Next city: Baytown.');
});

test('a page sent away by a rotation while watching comes back as a watcher', () => {
  const kept = new Map();
  const storage = { setItem: (k, v) => kept.set(k, v), getItem: (k) => kept.get(k) ?? null, removeItem: (k) => kept.delete(k) };
  storeWorldRejoin(storage, { name: 'Wes', monster: '3', watch: true }, 1000);
  assert.deepEqual(takeWorldRejoin(storage, 5000), { name: 'Wes', monster: '3', watch: true });
  storeWorldRejoin(storage, { name: 'Ana', monster: '3' }, 1000);
  assert.deepEqual(takeWorldRejoin(storage, 5000), { name: 'Ana', monster: '3', watch: false });
});

test('a page reloaded for a game update comes back as it was, and knows it was updated', () => {
  const kept = new Map();
  const storage = { setItem: (k, v) => kept.set(k, v), getItem: (k) => kept.get(k) ?? null, removeItem: (k) => kept.delete(k) };
  storeWorldRejoin(storage, { name: 'Wes', monster: '3', watch: true, updated: true }, 1000);
  assert.deepEqual(takeWorldRejoin(storage, 5000), { name: 'Wes', monster: '3', watch: true, updated: true });
  storeWorldRejoin(storage, { name: 'Ana', monster: '3' }, 1000);
  assert.deepEqual(takeWorldRejoin(storage, 5000), { name: 'Ana', monster: '3', watch: false });
});

test('a watcher with a skin picked comes back as a watcher with it; a player only with a stock monster, as the world takes', () => {
  const kept = new Map();
  const storage = { setItem: (k, v) => kept.set(k, v), getItem: (k) => kept.get(k) ?? null, removeItem: (k) => kept.delete(k) };
  storeWorldRejoin(storage, { name: 'Wes', monster: '3:gold_2', watch: true, updated: true }, 1000);
  assert.deepEqual(takeWorldRejoin(storage, 5000), { name: 'Wes', monster: '3:gold_2', watch: true, updated: true });
  storeWorldRejoin(storage, { name: 'Ana', monster: '3:gold_2' }, 1000);
  assert.equal(takeWorldRejoin(storage, 5000), null);
  storeWorldRejoin(storage, { name: 'Wes', monster: '3:Gold<b>', watch: true }, 1000);
  assert.equal(takeWorldRejoin(storage, 5000), null);
});

test('the update line leads what the player sees while joining and when the fight starts, and only after a reload for an update', () => {
  assert.equal(withUpdateNote('Joining the world', true), 'The game was updated. Joining the world');
  assert.equal(withUpdateNote('Starting match...', true), 'The game was updated. Starting match...');
  assert.equal(withUpdateNote('Joining the world', false), 'Joining the world');
  assert.equal(withUpdateNote('', true), 'The game was updated.');
});

test('the update note leads the join, then ends at the first screen that shows it, or when the rejoin gives up', () => {
  const note = updateNote();
  assert.equal(note.joining('Joining the world'), 'Joining the world');   // no update: nothing added
  assert.equal(note.shown('Starting match...'), 'Starting match...');
  note.begin();
  assert.equal(note.on, true);
  assert.equal(note.joining('Joining the world'), 'The game was updated. Joining the world');
  assert.equal(note.joining('Joining the world'), 'The game was updated. Joining the world');   // a world-busy retry: still on
  assert.equal(note.shown(''), 'The game was updated.');   // the waiting card shows it: done
  assert.equal(note.on, false);
  assert.equal(note.shown('Starting match...'), 'Starting match...');   // the fight after it, or a private lobby's: plain
  note.begin();
  assert.equal(note.shown('Watching the fight...'), 'The game was updated. Watching the fight...');   // a fight took the player first
  assert.equal(note.on, false);
  note.begin();
  note.end();   // the rejoin gave up (refused again, or the player chose something else)
  assert.equal(note.on, false);
  assert.equal(note.joining('Joining the world'), 'Joining the world');
});

test('the waiting card leads every status line with the update note until the card goes, and no later screen does', () => {
  const note = updateNote();
  assert.equal(note.card('The fight starts in 9 s. 1 of 8 seated.'), 'The fight starts in 9 s. 1 of 8 seated.');   // no reload: plain
  note.begin();
  assert.equal(note.card('The fight starts in 9 s. 1 of 8 seated.'), 'The game was updated. The fight starts in 9 s. 1 of 8 seated.');
  assert.equal(note.card('The fight starts in 8 s. 1 of 8 seated.'), 'The game was updated. The fight starts in 8 s. 1 of 8 seated.');   // a tick
  assert.equal(note.shown('Starting match...'), 'Starting match...');   // the fight after the card: plain, and the card is gone
  assert.equal(note.card('The fight starts in 30 s. 1 of 8 seated.'), 'The fight starts in 30 s. 1 of 8 seated.');   // the next card
  note.begin();
  note.card('The fight starts in 9 s.');
  note.cardGone();   // the player left the card
  assert.equal(note.card('The fight starts in 5 s.'), 'The fight starts in 5 s.');
  assert.equal(note.shown('Starting match...'), 'Starting match...');
  note.begin();
  note.card('The fight starts in 9 s.');
  note.end();   // a choice of the player's own
  assert.equal(note.card('The fight starts in 5 s.'), 'The fight starts in 5 s.');
});

test('a reloaded page leads its join, its waiting card and its fight start with the update note, which rejoinWorld ends on giving up', () => {
  assert.match(front, /say\(note\.joining\('Joining the world'\)\);/);
  assert.match(front, /say\(note\.joining\('Joining the world as a watcher'\)\);/);
  // the card's status line, written on the card's arrival and on every WORLD line, goes through the note; leaving the card ends it
  assert.match(front, /say\(note\.card\(lastWorld \? worldStatusLine\(lastWorld, \{ watching: spectating \}\)/);
  assert.match(front, /say\(note\.card\(worldStatusLine\(w, \{ watching: spectating \}\)\)\);/);
  assert.match(front.slice(front.indexOf('function resetWorldCard('), front.indexOf('function showFreeSpecies(')), /note\.cardGone\(\);/);
  assert.match(front, /leaveFront\(note\.shown\(watch \? 'Watching the fight\.\.\.' : 'Starting match\.\.\.'\)\);/);
  assert.equal((front.match(/note\.end\(\);/g) ?? []).length, 3);   // both of rejoinWorld's ways out without the world, and endRejoin
  // a private lobby chosen during a retry's wait (host, join, its rejoin) ends the note before it connects: its lines are plain
  const enterLobbyText = front.slice(front.indexOf('async function enterLobby('), front.indexOf('function tabStorage('));
  assert.ok(enterLobbyText.indexOf('if (!world) endRejoin();') >= 0 &&
    enterLobbyText.indexOf('if (!world) endRejoin();') < enterLobbyText.indexOf('await enter(lobby)'));
  // ...and so does a typed WRLD code: every choice of the player's own stops the automatic rejoin (no try after a failed choice)
  assert.match(front, /if \(join && code === WORLD_CODE\) return byHand\(joinWorld\)\(\);/);
  // ...and so does Host or Join before any refusal of its own (a code of the wrong form, no name): the rejoin's retry never writes over it
  assert.match(front, /async function hostOrJoin\(join\) \{\n  if \(entering\) return;\n  endRejoin\(\);/);
  assert.match(front, /function endRejoin\(\) \{ rejoinAttempt\+\+; note\.end\(\); \}/);
  // a Join or Watch click of the player's own during a retry's wait ends the automatic rejoin: no further try writes over its
  // result, and its lines carry no update note
  assert.match(front, /\$\('joinWorld'\)\.addEventListener\('click', byHand\(joinWorld\)\);/);
  assert.match(front, /const byHand = \(choose\) => \(\) => \{ endRejoin\(\); return choose\(\); \};/);
  assert.match(front, /const attempt = \+\+rejoinAttempt;/);
  assert.match(front, /if \(attempt !== rejoinAttempt \|\| front\.hidden \|\| lobby \|\| entering\) return note\.end\(\);/);
  // a refusal with no retry ends the note at once, not after the retry's wait (a click meanwhile would show it again)
  const rejoin = front.slice(front.indexOf('async function rejoinWorld('), front.indexOf('function resetWorldCard('));
  assert.ok(rejoin.indexOf('return note.end();   // no retry') >= 0 &&
    rejoin.indexOf('return note.end();   // no retry') < rejoin.indexOf('setTimeout(r, 1500)'));
  assert.match(front, /settleWorldBuildReload\(tabStorage\(\), pageSim\);/);
});

test('the world refusing this page\'s build reloads it once onto the current page, from the world\'s join and watch only', () => {
  // enterLobby's refusal: only for the world (not a private lobby), with the front panel shown (no fight running), the choice kept
  assert.match(front, /if \(world && !front\.hidden && reloadForWorldBuild\(e\.message, watching\)\) return false;/);
  assert.match(front, /const watching = spectating;/);
  assert.match(front, /if \(!worldBuildReload\(tabStorage\(\), message, pageSim\)\) return false;/);
  assert.match(front, /storeWorldRejoin\(tabStorage\(\), \{ name: myName, monster: myMonster, watch, updated: true \}, Date\.now\(\)\);/);
  assert.match(front, /location\.replace\(currentPageUrl\(location\)\);/);
});

test('the front panel has a Watch button that watches the world, and a watcher comes back as one after the rotation', () => {
  assert.match(front, /\$\('watchWorld'\)\.hidden = !worldOn \|\| !world\.watchable;/);
  assert.match(front, /\$\('watchWorld'\)\.addEventListener\('click', byHand\(watchWorld\)\);/);
  assert.match(front, /code: await l\.watchWorld\(name\)/);
  assert.match(front, /storeWorldRejoin\(tabStorage\(\), \{ name: myName, monster: myMonster, watch: spectating \}, Date\.now\(\)\);/);
  assert.match(front, /if \(await \(who\.watch \? watchWorld\(\) : joinWorld\(\)\)\)/);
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
  assert.match(front, /if \(join && code === WORLD_CODE\) return byHand\(joinWorld\)\(\);/);
});

test('the first WORLD line after the join is kept for the card, which shows it as soon as it opens', () => {
  assert.match(front, /client\.onWorld = \(w\) => \{\n    lastWorld = w;\n    if \(inWorld\) \{\n      say\(note\.card\(worldStatusLine\(w, \{ watching: spectating \}\)\)\);/);
  assert.match(front, /say\(note\.card\(lastWorld \? worldStatusLine\(lastWorld, \{ watching: spectating \}\) : /);
});

test('takenSpecies lists only species four other players already have, never counting your own pick', () => {
  const three = { owner: '', members: [{ name: 'Ana', monster: 5 }, { name: 'Bia', monster: 5 }, { name: 'Cy', monster: 5 }, { name: 'Dan', monster: 1 }] };
  assert.deepEqual([...takenSpecies(three, 'Dan')], []);
  const four = { owner: '', members: [...three.members, { name: 'Eva', monster: 5 }] };
  assert.deepEqual([...takenSpecies(four, 'Dan')], [5]);
  assert.deepEqual([...takenSpecies(four, 'Ana')], []);   // only three others play 5, so Ana's own pick stays enabled
});

const memory = (init = {}) => { const m = { ...init }; return { getItem: (k) => m[k] ?? null, setItem: (k, v) => { m[k] = String(v); }, removeItem: (k) => { delete m[k]; }, m }; };

test('the world is on for everyone, off with ?world=0 (and then remembered), on again with ?world=1', () => {
  const s = memory();
  assert.equal(worldEnabled('', s), true);
  assert.equal(worldEnabled('?world=0', s), false);
  assert.equal(worldEnabled('', s), false);   // remembered in this browser
  assert.equal(worldEnabled('?world=1', s), true);
  assert.equal(worldEnabled('', s), true);
  assert.equal(worldEnabled('?world=no', memory()), true);   // only 0 turns it off
  assert.equal(worldEnabled('', memory({ 'wotlane.world': '1' })), true);   // a beta tester's kept '1' stays on
});

test('a browser that refuses storage gets the world, or not for the page that turned it off', () => {
  const broken = { getItem() { throw new Error('off'); }, setItem() { throw new Error('off'); }, removeItem() { throw new Error('off'); } };
  assert.equal(worldEnabled('?world=0', broken), false);
  assert.equal(worldEnabled('?world=1', broken), true);
  assert.equal(worldEnabled('', broken), true);
});

test('the front panel shows the world button unless this browser turned it off', () => {
  assert.match(front, /const worldOn = worldEnabled\(location\.search, localStorage\)/);
  assert.match(front, /\$\('joinWorld'\)\.hidden = !worldOn \|\| !world\.available;/);
});

test('cities have their names; a stage the page does not know shows as its number', () => {
  assert.equal(cityName('9'), 'Tsunopolis');
  assert.equal(cityName('1'), 'Midtown Park');
  assert.equal(cityName('99'), 'Stage 99');
});

test('the waiting card names the city of the coming fight, and says where the world moves after a rotation', () => {
  assert.equal(worldStatusLine({ fighting: false, seats: 2, max: 8, startIn: 11, stage: '4' }), 'The fight starts in 11 s, in Metro City. 2 of 8 seated.');
  assert.equal(worldStatusLine({ fighting: false, seats: 8, max: 8, startIn: null, stage: '4' }), 'All 8 places are taken. Starting, in Metro City.');
  assert.equal(worldStatusLine({ rotating: true, fighting: false, seats: 0, max: 8, next: '7', stage: '9' }), 'The fight is over. Next city: Baytown.');
});

test('the vote shows while it is open: the choices with their votes, yours marked, and the city that leads', () => {
  const w = { fighting: true, vote: true, stage: '9', endsIn: 40, next: '4', tally: [{ stage: '1', votes: 0 }, { stage: '4', votes: 2 }, { stage: '11', votes: 1 }] };
  assert.deepEqual(voteView(w, '11'), {
    endsIn: 40, nextName: 'Metro City',
    choices: [{ stage: '1', name: 'Midtown Park', votes: 0, mine: false, leading: false, key: 'X' },
      { stage: '4', name: 'Metro City', votes: 2, mine: false, leading: true, key: 'V' },
      { stage: '11', name: 'Capitol', votes: 1, mine: true, leading: false, key: 'B' }],
  });
  assert.equal(voteView({ ...w, vote: false }, null), null);   // not open yet
  assert.equal(voteView({ ...w, fighting: false }, null), null);   // no fight
  assert.equal(voteView(null, null), null);
});

test('the vote line says the time left and which city leads', () => {
  const w = { fighting: true, vote: true, stage: '9', endsIn: 40, next: '4', tally: [{ stage: '4', votes: 0 }] };
  assert.equal(voteLine(voteView(w, null)), 'Next city in 40 s. Press a city\'s key to vote (Esc frees the mouse). With no votes it is Metro City.');
  assert.equal(voteLine(voteView({ ...w, tally: [{ stage: '4', votes: 2 }] }, null)), 'Next city in 40 s: Metro City leads. Press a city\'s key to vote (Esc frees the mouse).');
});

test('on the touch controls the vote line is short: the time left only, since a tap votes and the leader has its own border', () => {
  const w = { fighting: true, vote: true, stage: '9', endsIn: 40, next: '4', tally: [{ stage: '4', votes: 2 }] };
  assert.equal(voteLine(voteView(w, null), { touch: true }), 'Next city in 40 s');
});

test('a page sent away by a rotation rejoins the world once, for a minute, with the same name and monster', () => {
  const kept = new Map();
  const storage = { setItem: (k, v) => kept.set(k, v), getItem: (k) => kept.get(k) ?? null, removeItem: (k) => kept.delete(k) };
  storeWorldRejoin(storage, { name: 'Ana', monster: '3' }, 1000);
  assert.deepEqual(takeWorldRejoin(storage, 5000), { name: 'Ana', monster: '3', watch: false });
  assert.equal(takeWorldRejoin(storage, 5000), null);   // once
  storeWorldRejoin(storage, { name: 'Ana', monster: '3' }, 1000);
  assert.equal(takeWorldRejoin(storage, 1000 + 61000), null);   // too old: the player went away
  storeWorldRejoin(storage, { name: 'Ana<script>', monster: '3' }, 1000);
  assert.equal(takeWorldRejoin(storage, 2000), null);   // not a name the server takes
  assert.equal(takeWorldRejoin({ getItem() { throw new Error('private window'); }, removeItem() {} }, 2000), null);
});

test('a page moved by the rotation tries the world again only while the world is still emptying and the player has done nothing else', () => {
  const idle = { frontHidden: false, inLobby: false, entering: false, tries: 1, error: 'world-busy a fight is on (1/8); joining mid-fight is not possible yet' };
  assert.equal(retryWorldJoin(idle), true);
  assert.equal(retryWorldJoin({ ...idle, error: 'world-full all 8 places in the world are taken' }), false);
  assert.equal(retryWorldJoin({ ...idle, error: 'that monster is full in the world (4 max), pick another' }), false);
  assert.equal(retryWorldJoin({ ...idle, error: 'build differs from the world\'s (b1); reload the page for the current wotlane' }), false);
  assert.equal(retryWorldJoin({ ...idle, error: '' }), false);
  assert.equal(retryWorldJoin({ ...idle, frontHidden: true }), false);   // Single player started meanwhile
  assert.equal(retryWorldJoin({ ...idle, inLobby: true }), false);      // another lobby joined meanwhile
  assert.equal(retryWorldJoin({ ...idle, entering: true }), false);     // a join is under way
  assert.equal(retryWorldJoin({ ...idle, tries: 10 }), false);          // enough
});

test('a press shows its vote at once: the old pick loses one, the new one gains one, and the rest of the line is the server\'s', () => {
  const w = { fighting: true, vote: true, stage: '9', endsIn: 40, next: '4', tally: [{ stage: '1', votes: 0 }, { stage: '4', votes: 2 }, { stage: '11', votes: 1 }] };
  assert.deepEqual(withVote(w, null, '1').tally, [{ stage: '1', votes: 1 }, { stage: '4', votes: 2 }, { stage: '11', votes: 1 }]);
  assert.deepEqual(withVote(w, '4', '11').tally, [{ stage: '1', votes: 0 }, { stage: '4', votes: 1 }, { stage: '11', votes: 2 }]);
  assert.equal(withVote(w, '4', '11').endsIn, 40);   // the time left is whatever the newest line said
  assert.deepEqual(withVote(w, '11', '11').tally, w.tally);   // the same city again changes nothing
  assert.deepEqual(w.tally[0], { stage: '1', votes: 0 });   // the line itself is not touched
});

test('the vote keys are letters a WASD player reaches that no button uses, one per city in the order shown', () => {
  assert.deepEqual(voteKeys(5, []), ['X', 'V', 'B', 'N', 'M']);
  assert.deepEqual(voteKeys(3, ['V', 'N']), ['X', 'B', 'M']);   // a key the player gave to a button is skipped
  assert.deepEqual(voteKeys(0, []), []);
});

test('the vote view carries each choice\'s key and the line says how to vote and how to free the mouse', () => {
  const w = { fighting: true, vote: true, stage: '9', endsIn: 24, next: '9', tally: [{ stage: '1', votes: 0 }, { stage: '9', votes: 0 }] };
  const view = voteView(w, null, ['X']);
  assert.deepEqual(view.choices.map((c) => c.key), ['V', 'B']);
  assert.equal(voteLine(view), 'Next city in 24 s. Press a city\'s key to vote (Esc frees the mouse). With no votes it is Tsunopolis.');
  assert.equal(voteLine(voteView({ ...w, tally: [{ stage: '9', votes: 2 }] }, null)), 'Next city in 24 s: Tsunopolis leads. Press a city\'s key to vote (Esc frees the mouse).');
});

test('a vote key press names its choice; a key with a modifier, a repeat or another key is nobody\'s', () => {
  const w = { fighting: true, vote: true, stage: '9', endsIn: 24, next: '9', tally: [{ stage: '1', votes: 0 }, { stage: '9', votes: 0 }] };
  const view = voteView(w, null, []);
  assert.equal(voteKeyChoice(view, { code: 'KeyV' }).stage, '9');
  assert.equal(voteKeyChoice(view, { code: 'KeyX' }).stage, '1');
  assert.equal(voteKeyChoice(view, { code: 'KeyV', ctrlKey: true }), null);
  assert.equal(voteKeyChoice(view, { code: 'KeyV', metaKey: true }), null);
  assert.equal(voteKeyChoice(view, { code: 'KeyW' }), null);
  assert.equal(voteKeyChoice(null, { code: 'KeyV' }), null);
  // typing in a text field (the name box, a chat line) keeps its letters: the key is nobody's there
  assert.equal(voteKeyChoice(view, { code: 'KeyV', target: { tagName: 'INPUT' } }), null);
  assert.equal(voteKeyChoice(view, { code: 'KeyV', target: { tagName: 'TEXTAREA' } }), null);
  assert.equal(voteKeyChoice(view, { code: 'KeyV', target: { tagName: 'SELECT' } }), null);
  assert.equal(voteKeyChoice(view, { code: 'KeyV', target: { tagName: 'DIV', isContentEditable: true } }), null);
  assert.equal(voteKeyChoice(view, { code: 'KeyV', target: { tagName: 'CANVAS' } }).stage, '9');
});

test('the keys the player\'s buttons take come from settings.ini, the defaults without it or with a file that says nothing', () => {
  const controls = [{ bind: 'STRAFE_LEFT', keys: ['Z'] }, { bind: 'BLOCK', keys: ['E', 'F'] }, { does: 'no bind' }];
  assert.deepEqual(boundKeys('', controls), ['Z', 'E', 'F']);
  assert.deepEqual(boundKeys(undefined, controls), ['Z', 'E', 'F']);
  assert.deepEqual(boundKeys('KB_LAYOUT=4\nKB_STRAFE_LEFT=V\n', controls), ['V', 'E', 'F']);
});

test('only the first waiting fighter can toggle bots during an unlocked countdown, and status/summary describe bots-off restarts', () => {
  const w = { fighting: false, rotating: false, seats: 2, max: 8, startIn: 11, stage: '9', bots: false, botsLocked: false };
  assert.equal(canToggleWorldBots(w, { myName: 'Ana', firstFighter: 'Ana', watching: false }), true);
  assert.equal(canToggleWorldBots(w, { myName: 'Bia', firstFighter: 'Ana', watching: false }), false);
  assert.equal(canToggleWorldBots(w, { myName: 'Ana', firstFighter: 'Ana', watching: true }), false);
  assert.equal(canToggleWorldBots({ ...w, botsLocked: true }, { myName: 'Ana', firstFighter: 'Ana', watching: false }), false);
  assert.equal(canToggleWorldBots({ ...w, startIn: null }, { myName: 'Ana', firstFighter: 'Ana', watching: false }), false);
  assert.equal(canToggleWorldBots({ ...w, fighting: true }, { myName: 'Ana', firstFighter: 'Ana', watching: false }), false);
  assert.equal(canToggleWorldBots({ ...w, rotating: true }, { myName: 'Ana', firstFighter: 'Ana', watching: false }), false);
  assert.equal(canToggleWorldBots(null, { myName: 'Ana', firstFighter: 'Ana', watching: false }), false);

  assert.equal(worldStatusLine(w), 'The fight starts in 11 s, in Tsunopolis. 2 of 8 seated. Bots off.');
  assert.equal(worldStatusLine(w, { watching: true }), 'The fight starts in 11 s, in Tsunopolis. 2 of 8 seated. Bots off. You are watching.');
  assert.equal(worldStatusLine({ fighting: true, seats: 2, max: 8, bots: false }), 'The fight is on: 2 of 8. Bots off.');
  assert.equal(worldStatusLine({ fighting: true, seats: 1, max: 8, bots: false, restartIn: 18 }), 'The fight is on: 1 of 8. Bots off. Restarting in 18 s.');
  assert.equal(worldStatusLine({ rotating: true, next: '9', stage: '9', joiner: 'Bia' }), 'Bia joined. Restarting the fight in Tsunopolis.');

  // front panel warns joiners that joining a running bots-off fight restarts it
  const botsOffFight = worldSummary([lobby('LOBBY WRLD playing 1/8 open World - Ana bots=0')]);
  assert.equal(botsOffFight.joinable, true);
  assert.equal(botsOffFight.text, '1 of 8 fighting (bots off). Joining restarts the fight with you.');
});

test('bindWorldBots enables or disables bots on click, disables during the request, reports errors and hides when locked or not starter', async () => {
  let onClick = null;
  const button = {
    hidden: true,
    disabled: false,
    textContent: 'Enable bots',
    addEventListener: (ev, fn) => { if (ev === 'click') onClick = fn; },
  };
  let world = { fighting: false, rotating: false, startIn: 10, bots: false, botsLocked: false };
  const sent = [];
  const errors = [];
  let resolveReq = null;
  const ctl = bindWorldBots({
    button,
    isActive: () => true,
    getWorld: () => world,
    setBots: (v) => { sent.push(v); return new Promise((r, j) => { resolveReq = { r, j }; }); },
    onError: (e) => errors.push(e.message),
  });

  // the world starts with bots off: the starter is offered Enable bots
  ctl.sync(world, { myName: 'Ana', firstFighter: 'Ana', watching: false });
  assert.equal(button.hidden, false);
  assert.equal(button.textContent, 'Enable bots');

  // click asks for bots on, disables button while waiting for server reply
  const click1 = onClick();
  assert.equal(button.disabled, true);
  assert.deepEqual(sent, [true]);
  resolveReq.r();
  await click1;
  assert.equal(button.disabled, false);

  // server sends WORLD without bots=0 -> button offers Disable bots, next click turns them back off
  world = { ...world, bots: true };
  ctl.sync(world, { myName: 'Ana', firstFighter: 'Ana', watching: false });
  assert.equal(button.textContent, 'Disable bots');

  const click2 = onClick();
  assert.deepEqual(sent, [true, false]);
  resolveReq.j(new Error('only the player who started the countdown can turn bots on or off'));
  await click2;
  assert.equal(button.disabled, false);
  assert.deepEqual(errors, ['only the player who started the countdown can turn bots on or off']);

  // locked after a restart -> button hides even for the first fighter
  ctl.sync({ ...world, botsLocked: true }, { myName: 'Ana', firstFighter: 'Ana', watching: false });
  assert.equal(button.hidden, true);
});

test('a fight that took this member out for falling behind rejoins it once a minute, then says what to do', () => {
  const store = new Map();
  const storage = { getItem: (k) => store.get(k) ?? null, setItem: (k, v) => store.set(k, v), removeItem: (k) => store.delete(k) };
  const server = 'rejected by the server: you were taken out of the match: your device or connection could not keep up (your game was 7.1 s behind the fight; the others play on)';
  const dropin = "this device can't catch up with the fight (it falls further behind); try again later";
  assert.deepEqual(fellBehind(storage, server, 1000), { rejoin: true, line: 'Your device fell behind the fight. Rejoining.' });
  assert.deepEqual(fellBehind(storage, dropin, 30000), { rejoin: false,
    line: 'Your device fell behind the fight again. Close other apps and tabs, then join again (an empty world starts with bots off).' });
  assert.equal(fellBehind(storage, server, 62000).rejoin, true);   // a minute later it may try again
  assert.equal(fellBehind(storage, 'rejected by the server: world-rotating next=4 the world moves to the next city', 200000), null);
  assert.equal(fellBehind(undefined, server, 1000).rejoin, true);   // no storage: it still rejoins (the cap is per tab)
});

test('a seat the server let go while the game still loaded: the page says so and joins again by itself, three times in ten minutes', () => {
  const store = new Map();
  const storage = { getItem: (k) => store.get(k) ?? null, setItem: (k, v) => store.set(k, v), removeItem: (k) => store.delete(k) };
  const gone = 'rejected by the server: unknown token (the match ended or it belongs to another server)';
  const again = { rejoin: true, line: 'The game took too long to load, so the server let your seat go. It is loaded now: joining the world again.' };
  assert.deepEqual(seatLetGo(storage, gone, 1000), again);
  assert.deepEqual(seatLetGo(storage, gone, 100000), again);
  assert.deepEqual(seatLetGo(storage, gone, 200000), again);
  assert.deepEqual(seatLetGo(storage, gone, 300000), { rejoin: false,
    line: 'The game took too long to load again, so the server let your seat go. Join the world again when you are ready.' });
  assert.deepEqual(seatLetGo(storage, gone, 1000 + 600000), again);   // ten minutes after the first try, one more
  assert.equal(seatLetGo(storage, 'rejected by the server: world-rotating next=4 the world moves to the next city', 2000000), null);
  assert.equal(seatLetGo(storage, 'rejected by the server: you were taken out of the match: your device or connection could not keep up', 2000000), null);
  assert.equal(seatLetGo(undefined, gone, 1000).rejoin, true);   // no storage: it still joins again (the cap is per tab)
});

test('the listed world is on a big map only when its LOBBY row says so (the server tells 128 MB pages alone)', () => {
  const row = (line) => [parseLobby(parseLine(line))];
  assert.equal(worldOnBigMap(row('LOBBY WRLD playing 1/8 open World - Ana watching=0 bigmap=1')), true);
  assert.equal(worldOnBigMap(row('LOBBY WRLD playing 1/8 open World - Ana watching=0')), false);
  assert.equal(worldOnBigMap(row('LOBBY ABCD waiting 1/8 open Fun Bo Bo bigmap=1')), false);   // only the world's row counts
  assert.equal(worldOnBigMap([]), false);
});

test('bindWorldStartNow starts the world fight on click, shown only to the countdown starter, and reports errors', async () => {
  let onClick = null;
  const button = { hidden: true, disabled: false, textContent: '', addEventListener: (ev, fn) => { if (ev === 'click') onClick = fn; } };
  const world = { fighting: false, rotating: false, startIn: 12, bots: true, botsLocked: false };
  let calls = 0;
  const errors = [];
  let fail = false;
  const ctl = bindWorldStartNow({
    button, isActive: () => true, getWorld: () => world,
    startNow: async () => { ++calls; if (fail) throw new Error('the world fight has already started'); },
    onError: (e) => errors.push(e.message),
  });
  ctl.sync(world, { myName: 'Ana', firstFighter: 'Ana', watching: false });
  assert.equal(button.hidden, false);
  assert.equal(button.textContent, 'Start now');
  await onClick();
  assert.equal(calls, 1);
  assert.equal(button.disabled, false);
  ctl.sync(world, { myName: 'Bia', firstFighter: 'Ana', watching: false });   // not the starter
  assert.equal(button.hidden, true);
  ctl.sync({ ...world, botsLocked: true }, { myName: 'Ana', firstFighter: 'Ana', watching: false });   // a restarted countdown
  assert.equal(button.hidden, true);
  ctl.sync({ ...world, fighting: true }, { myName: 'Ana', firstFighter: 'Ana', watching: false });
  assert.equal(button.hidden, true);
  fail = true;
  ctl.sync(world, { myName: 'Ana', firstFighter: 'Ana', watching: false });
  await onClick();
  assert.deepEqual(errors, ['the world fight has already started']);
});

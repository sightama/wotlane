// ABOUTME: Tests for web/messages.js: every ERROR the lobby server can send is shown as a plain sentence, a text the page doesn't know
// ABOUTME: passes through unchanged. The server's ERROR texts are read from native/net/wotm_net_server.cpp. Run: node --test web/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';
import { readFileSync } from 'node:fs';

const { friendlyError } = createRequire(import.meta.url)('./messages.js');
const server = readFileSync(new URL('../native/net/wotm_net_server.cpp', import.meta.url), 'utf8');

test('the lobby\'s ERROR texts are found in the server source', () => {
  const sent = [...server.matchAll(/"ERROR ([^"]*)"/g)].map((m) => m[1]);
  assert.ok(sent.length >= 20, `found ${sent.length}`);
});

test('every ERROR the server sends has a plain sentence', () => {
  // the literal part of each text; the pieces the server appends (a number, a name, a reason) don't matter to the match
  const sent = [...server.matchAll(/"ERROR ([^"]*)"/g)].map((m) => m[1]);
  // the reasons that follow a bare "ERROR " + err
  const reasons = ['invalid monster (no files on the disc)', 'that skin is already taken in the lobby (pick another skin or costume)',
    'monster has no free costume in the lobby (all its costumes are taken)',
    'that monster is full in the world (4 max), pick another',
    'that monster is full in the lobby (4 max), pick another'];
  // the texts whose literal ends before their number
  const whole = (s) => (s === 'the server already has ' ? `${s}4 lobbies open; join one of them` : s.endsWith('try again in ') ? `${s}42 s` : s);
  for (const text of [...sent.filter((s) => s.trim()).map(whole), ...reasons]) {
    const shown = friendlyError(text);
    assert.notEqual(shown, text, `no sentence for: ${text}`);
    assert.doesNotMatch(shown, /;/, `still reads like a server message: ${shown}`);
  }
});

test('the server\'s lobby limit says how many lobbies are busy', () => {
  assert.equal(friendlyError('the server already has 4 lobbies open; join one of them'), 'All 4 lobbies are busy. Try again soon.');
});

test('the refusals a friend meets most read as plain sentences', () => {
  assert.equal(friendlyError('no such lobby (check the code)'), 'No lobby has that code. Check the code and try again.');
  assert.equal(friendlyError('lobby is in a match; wait for it to end'), 'That lobby is in a match. Wait for it to end, then join.');
  assert.equal(friendlyError('lobby is full'), 'That lobby is full.');
  assert.equal(friendlyError('name already taken in the lobby'), 'Someone in that lobby already has that name. Pick another.');
  assert.equal(friendlyError('monster has no free costume in the lobby (all its costumes are taken)'),
    'Every costume of that monster is taken in this lobby. Pick another monster.');
});

test('"lobby is in a match; change monster" and "wait for it to end" are told apart', () => {
  assert.match(friendlyError('lobby is in a match; change monster after it ends'), /another monster/);
  assert.match(friendlyError('lobby is in a match; wait for it to end'), /Wait for it to end/);
});

test('a big-map stage this game can\'t load reads as a plain sentence, in the world and in a lobby', () => {
  // native/net/wotm_world_stages.hpp bigMapRefusal
  const world = 'bigmap-ram this world\'s city, stage 9, is a big map, which only a game with 128 MB of RAM can load (this one has 64); ' +
    'its next fight plays the stock version of the city, which a game like this one loads: try again when this fight ends';
  const lobby = 'bigmap-ram stage 4 is a big map, which only a game with 128 MB of RAM can load (this one has 64); pick another stage';
  assert.match(friendlyError(world), /big map/i);
  assert.match(friendlyError(world), /try again/i);
  assert.match(friendlyError(world), /stock/);   // the world's next fight plays the city's stock version; it no longer moves away
  assert.doesNotMatch(friendlyError(world), /another city/);
  assert.match(friendlyError(lobby), /big map/i);
  assert.match(friendlyError(lobby), /another stage/i);
  assert.doesNotMatch(friendlyError(lobby), /bigmap-ram/);
});

test('a page kept off big maps for software rendering says so, not that it needs the 128 MB version', () => {
  const world = 'bigmap-ram this world\'s city, stage 9, is a big map, which only a game with 128 MB of RAM can load (this one has 64); ' +
    'its next fight plays the stock version of the city, which a game like this one loads: try again when this fight ends';
  const lobby = 'bigmap-ram stage 4 is a big map, which only a game with 128 MB of RAM can load (this one has 64); pick another stage';
  globalThis.wotmBigMapBlock = 'gl';
  try {
    for (const text of [world, lobby]) {
      assert.match(friendlyError(text), /graphics card/);
      assert.doesNotMatch(friendlyError(text), /128 MB/);
    }
    assert.match(friendlyError(world), /try again/i);
    assert.match(friendlyError(lobby), /Stage 4 .*another stage/);
  } finally {
    delete globalThis.wotmBigMapBlock;
  }
  assert.match(friendlyError(lobby), /128 MB version/);   // any other reason: as before
});

test('the global world\'s refusals read as plain sentences', () => {
  assert.match(friendlyError('world-full all 8 places in the world are taken'), /world is full/i);
  assert.match(friendlyError('world-busy a fight is on (3/8); joining mid-fight is not possible yet'), /fight is on/i);
  assert.match(friendlyError('that monster is full in the world (4 max), pick another'), /another monster/i);
  assert.match(friendlyError('that monster is full in the world (4 max), pick another'), /4|four/i);
  assert.match(friendlyError('the world has the stock monsters only'), /stock monsters/i);
  assert.match(friendlyError('that monster is not playable in the world'), /isn't available/i);
  assert.match(friendlyError('build differs from the world\'s (b1); reload the page for the current wotlane'), /Reload the page/);
  assert.match(friendlyError('the world\'s stage, wins and modifiers are fixed'), /world/i);
  assert.match(friendlyError('the world fight has already started'), /countdown/i);
  assert.match(friendlyError('only the player who started the countdown can turn bots on or off'), /countdown/i);
  assert.match(friendlyError('bots= takes 0 (off) or 1 (on)'), /bots/i);
});

test('an unknown text passes through unchanged', () => {
  assert.equal(friendlyError('something new the server says'), 'something new the server says');
  assert.equal(friendlyError(''), '');
});

test('the owner controls read as plain sentences', () => {
  assert.equal(friendlyError('only the lobby owner can remove a member'), 'Only the owner of the lobby can remove someone.');
  assert.equal(friendlyError('only the lobby owner can hand the lobby to someone else'), 'Only the owner of the lobby can hand it to someone else.');
  assert.equal(friendlyError('you can\'t remove yourself; leave instead'), 'To go, press Leave.');
  assert.equal(friendlyError('you are the owner already'), 'You are the owner already.');
  assert.equal(friendlyError('the match has started'), 'The match has started. That works again once it ends.');
  assert.equal(friendlyError('you were removed from this lobby; try again in 42 s'), 'The owner removed you, or someone on your connection, from that lobby. You can join it again in 42 seconds.');
});

test('the watch refusals read as plain sentences', () => {
  assert.match(friendlyError('watch-full 8 people are watching already; try again in a minute'), /watching/i);
  assert.match(friendlyError('watch-off the lobby\'s owner turned watching off'), /turned watching off/i);
  assert.match(friendlyError('watch-unsupported this fight can\'t send its state to a watcher (it has no drop-in); watch the next one from its start'), /next one/i);
  assert.match(friendlyError('watch-behind your connection fell 15 s behind the fight; watch again'), /behind/i);
  assert.match(friendlyError('watchers don\'t vote: the vote is the fighters\''), /don't vote/i);
  assert.match(friendlyError('a watcher plays no monster; join to play'), /watching/i);
  assert.match(friendlyError('Wes only watches; the owner must play'), /own the lobby/i);
  assert.match(friendlyError('build differs from the lobby\'s (b1); reload the page for the current wotlane'), /Reload the page/);
});

test('a fight past 16 monsters that this game would have to run reads as a plain sentence, to join and to watch', () => {
  // native/net/wotm_net_server.cpp kPast16Refusal and kPast16WatchRefusal (wotm_server --world-bigmap-monsters)
  const join = friendlyError('past16 this fight has more monsters than a game that runs it can hold; join it as a thin player, or join the next fight');
  const watch = friendlyError('watch-unsupported this fight has more monsters than a game that runs it can hold; watch it as a thin spectator');
  assert.equal(join, 'This fight has more monsters than this game can run. Join the next fight.');
  assert.equal(watch, 'This fight has more monsters than this game can run. Watch the next one.');
  assert.equal(friendlyError('watch-unsupported this fight can\'t send its state to a watcher (it has no drop-in); watch the next one from its start'),
    'This fight can\'t be watched while it runs. Watch the next one from its start.');   // the other watch-unsupported keeps its words
});

test('a fight past 16 monsters that no copy draws right now tells a page that draws it so, not to join as a thin player', () => {
  // native/net/wotm_net_server.cpp kPast16NoDrawingRefusal
  assert.equal(friendlyError('past16 the server is not drawing this fight right now; join the next fight'),
    'The server isn\'t drawing this fight right now. Join the next fight.');
});

test('a phone refused a big map hears that a phone can\'t play it, not that it needs the 128 MB version', () => {
  const world = 'bigmap-ram this world\'s city, stage 9, is a big map, which only a game with 128 MB of RAM can load (this one has 128); ' +
    'its next fight plays the stock version of the city, which a game like this one loads: try again when this fight ends';
  const lobby = 'bigmap-ram stage 4 is a big map, which only a game with 128 MB of RAM can load (this one has 128); pick another stage';
  globalThis.wotmBigMapBlock = 'phone';
  try {
    for (const text of [world, lobby]) {
      assert.match(friendlyError(text), /phone/);
      assert.doesNotMatch(friendlyError(text), /128 MB/);
    }
    assert.match(friendlyError(world), /try again/i);
    assert.match(friendlyError(lobby), /Stage 4 .*another stage/);
  } finally {
    delete globalThis.wotmBigMapBlock;
  }
});

test('a 30 Hz device with the 128 MB game refused a big map hears that it can\'t play it here now, not that it needs the 128 MB version', () => {
  // native/net/wotm_world_stages.hpp bigMapRefusal with BigMapPlay::noStream
  const world = 'bigmap-ram this world\'s city, stage 9, is a big map, which a 30 Hz device plays only on the server\'s stream, which can\'t ' +
    'carry this one there now; its next fight plays the stock version of the city, which a game like this one loads: try again when this fight ends';
  const lobby = 'bigmap-ram stage 4 is a big map, which a 30 Hz device plays only on the server\'s stream, which can\'t carry this one there now; ' +
    'pick another stage';
  for (const text of [world, lobby]) {
    assert.match(friendlyError(text), /this device/);
    assert.doesNotMatch(friendlyError(text), /128 MB/);
  }
  assert.match(friendlyError(world), /try again/i);
  assert.match(friendlyError(lobby), /Stage 4 .*another stage/);
});

test('a fight past 16 monsters that no copy draws right now tells a spectator that draws it so', () => {
  // native/net/wotm_net_server.cpp kPast16NoDrawingWatchRefusal
  assert.equal(friendlyError('watch-unsupported the server is not drawing this fight right now; watch the next one'),
    'The server isn\'t drawing this fight right now. Watch the next one.');
});

test('a fight past 16 monsters that needs a newer page says to reload, to join and to watch', () => {
  // native/net/wotm_net_server.cpp kPast16WireRefusal and kPast16WireWatchRefusal: a page below the fight's wire level
  assert.equal(friendlyError('past16 this fight needs a newer page; reload the page to join it, or join the next fight'),
    'This fight needs a newer version of the game. Reload the page to join it.');
  assert.equal(friendlyError('watch-unsupported this fight needs a newer page; reload the page to watch it'),
    'This fight needs a newer version of the game. Reload the page to watch it.');
});

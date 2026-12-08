// ABOUTME: Tests for web/players.js: how many players a lobby and the global world fight hold, said the same way everywhere the page
// ABOUTME: states it (the head's descriptions, the tagline, the loading tip). Changing a count fails here at each place to update. Run: node --test web/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';
import { readFileSync } from 'node:fs';

const require = createRequire(import.meta.url);
const { PLAYERS, playersLine } = require('./players.js');
const html = readFileSync(new URL('./index.html', import.meta.url), 'utf8');

// the server's cap on a lobby's seats (native/net/wotm_net_server.hpp Server::kMaxLobbyPlayers)
const lobbyCap = Number(readFileSync(new URL('../native/net/wotm_net_server.hpp', import.meta.url), 'utf8').match(/kMaxLobbyPlayers = (\d+);/)[1]);

test('a lobby holds as many players as the server seats in one; the world count is a positive number up to 16 seats', () => {
  assert.equal(PLAYERS.lobby, lobbyCap);
  assert.ok(Number.isInteger(PLAYERS.world) && PLAYERS.world >= 1 && PLAYERS.world <= 16, String(PLAYERS.world));
});

test('the line names one count when both are the same, and each when they differ', () => {
  assert.equal(playersLine({ lobby: 8, world: 8 }), 'Online lobbies and the global world fight hold up to 8 players.');
  assert.equal(playersLine({ lobby: 8, world: 16 }), 'Online lobbies hold up to 8 players and the global world fight up to 16.');
  assert.equal(playersLine(), playersLine(PLAYERS));
});

test('every description in the head and the tagline say the current counts', () => {
  const line = playersLine();
  const places = {
    description: /<meta name="description" content="([^"]*)">/,
    'og:description': /<meta property="og:description" content="([^"]*)">/,
    'twitter:description': /<meta name="twitter:description" content="([^"]*)">/,
    'JSON-LD description': /"description": "([^"]*)"/,
    tagline: /<p class="tagline">([^<]*)<\/p>/,
  };
  for (const [name, re] of Object.entries(places)) {
    const text = html.match(re)?.[1];
    assert.ok(text, `no ${name}`);
    assert.ok(text.includes(line), `${name} should include "${line}": ${text}`);
  }
  assert.ok(html.match(places.description)[1].length <= 155, 'the description fits a search snippet (about 155 characters)');
  assert.doesNotMatch(html.split(line).join(''), /\b(\d+|one|two|three|four|five|six|seven|eight|nine|ten|eleven|twelve|sixteen) (players|fighters|monsters)\b/i, 'no other player count on the page');
});

test('the page loads the counts before the loading tips', () => {
  assert.ok(html.indexOf('<script src="players.js"></script>') >= 0);
  assert.ok(html.indexOf('<script src="players.js"></script>') < html.indexOf('<script src="loading.js"></script>'));
});

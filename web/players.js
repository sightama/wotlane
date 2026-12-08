// ABOUTME: How many players an online lobby and the global world fight hold, and the one sentence the page uses to say so.
// ABOUTME: web/players.test.mjs checks that every place on the page that states the counts says this sentence.
'use strict';

// `lobby`: the seats the server gives a lobby (native/net/wotm_net_server.hpp Server::kMaxLobbyPlayers, checked by the test); `world`: the
// seats the live world fight runs with (wotm_server --players, 8 without it)
const PLAYERS = { lobby: 8, world: 8 };

function playersLine({ lobby, world } = PLAYERS) {
  if (lobby === world) return `Online lobbies and the global world fight hold up to ${lobby} players.`;
  return `Online lobbies hold up to ${lobby} players and the global world fight up to ${world}.`;
}

if (typeof module !== 'undefined' && module.exports) module.exports = { PLAYERS, playersLine };
else Object.assign(globalThis, { wotmPlayersLine: playersLine });

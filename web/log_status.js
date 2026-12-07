// ABOUTME: The status line a game log line calls for: a disc read that failed for good, or a match the server refused because a
// ABOUTME: player's setup (creations or settings) differs. A classic script, like boot.js, which asks it for every log line.
'use strict';

// the server compares one hash of the match settings and the mods (creations included), so it can't say which part differs. The
// refused player hears it directly; the players already in hear that the match did not start and who could not join. Null: no change
// The server ends a world fight (the rotation to the next city) by refusing the match connection: "world-rotating next=<city> ...". The city
// the world moves to, or null for any other text
window.wotmRotationNext = function (text) {
  const m = /world-rotating next=(\d+)/.exec(text);
  return m ? m[1] : null;
};

// When a friend joins a bots-off world fight, the refusal names the joiner ("world-rotating next=<city> joiner=<name> ...")
window.wotmRotationJoiner = function (text) {
  const m = /world-rotating next=\d+ joiner=([A-Za-z0-9_-]+)/.exec(text);
  return m ? m[1] : null;
};

window.wotmLogStatus = function (text) {
  const next = window.wotmRotationNext(text);
  if (next) {   // front.js gives the city's name (window.wotmCityName); before it has loaded the line stays general
    const city = window.wotmCityName ? window.wotmCityName(next) : 'the next city';
    const joiner = window.wotmRotationJoiner ? window.wotmRotationJoiner(text) : null;
    return joiner ? `${joiner} joined: restarting in ${city}. Rejoining the world.`
      : `Fight over: moving to ${city}. Rejoining the world.`;
  }
  if (/\(ISO\).* FAILED/.test(text))   // the game waits for that read (data_retry.js already tried again)
    return 'Lost the connection to the game server. Check your connection and reload the page.';
  if (/rejected by the server: game configuration differs/.test(text))
    return "Your game setup differs from the other players' (creations or settings). Make sure everyone has the same " +
      'creations imported (Your creations, on the front panel), then join again.';
  const other = /rejected by the server: the match did not start: (\S+) could not join \(game configuration differs/.exec(text);
  if (other)
    return `${other[1]}'s game setup differs from yours (creations or settings), so the match did not start. Make sure everyone has ` +
      'the same creations imported (Your creations, on the front panel), then join again.';
  return null;
};

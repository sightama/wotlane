// ABOUTME: Turns the game server's ERROR text into the sentence the front panel shows; a text it doesn't know is shown as it is.
// ABOUTME: Every ERROR the lobby sends (native/net/wotm_net_server.cpp, search sendLine("ERROR) has its line here.
'use strict';

// [pattern of the server's text, the sentence]; a function gets the match. The first pattern that matches wins
const MESSAGES = [
  [/^different protocol/, 'This page is out of date for the game server. Reload the page and try again.'],
  [/^(send HELLO first|join a lobby first|unknown command|copy-host-)/, 'Something went wrong talking to the game server. Reload the page and try again.'],
  [/^world-full/, 'The world is full: all 8 places are taken. Watch the fight, or try again in a minute.'],
  [/^world-busy(?: a fight is on \((\d+)\/(\d+)\))?/, (m) => `A fight is on in the world${m[1] ? ` (${m[1]} of ${m[2]} fighting)` : ''}. ` +
    'It can\'t take new players right now. Watch it, or try again in a minute.'],
  // the page says why it can't play a big map (lobby.js bigMapWording, window.wotmBigMapBlock): a phone (with WOTM_BIGMAP_PHONE or
  // without), a 30 Hz device the server's stream can't carry (the server says so) and software rendering get their own words
  [/^bigmap-ram this world's city/, (m) => (phone()
    ? 'The world is on a big map, which this phone can\'t play right now. ' +
      'The next fight plays the city\'s stock version, which this game loads: try again when this fight ends.'
    : streamOnly(m)
    ? 'The world is on a big map, which this device can\'t play right now. ' +
      'The next fight plays the city\'s stock version, which this game loads: try again when this fight ends.'
    : softwareGl()
    ? 'The world is on a big map, and this browser draws without the graphics card, which can\'t keep up with it. Turn on hardware ' +
      'acceleration in the browser\'s settings, or try again when this fight ends: the next one plays the city\'s stock version.'
    : 'The world is on a big map that this game can\'t load yet (it needs the 128 MB version). ' +
      'The next fight plays the city\'s stock version, which this game loads: try again when this fight ends.')],
  [/^bigmap-ram stage (\S+)/, (m) => (phone()
    ? `Stage ${m[1]} is a big map, which a phone can't play in a lobby. Pick another stage.`
    : streamOnly(m)
    ? `Stage ${m[1]} is a big map, which this device can't play here. Pick another stage.`
    : softwareGl()
    ? `Stage ${m[1]} is a big map, and this browser draws without the graphics card, which can't keep up with it. Pick another stage.`
    : `Stage ${m[1]} is a big map that this game can't load yet (it needs the 128 MB version). Pick another stage.`)],
  [/^watch-full/, 'Too many people are watching that fight already. Try again in a minute.'],
  [/^watch-off/, 'The lobby\'s owner turned watching off.'],
  // a fight past 16 monsters (wotm_server --world-bigmap-monsters): only a game that draws the server's stream joins or watches it
  [/^past16 this fight needs a newer page/, 'This fight needs a newer version of the game. Reload the page to join it.'],
  [/^watch-unsupported this fight needs a newer page/, 'This fight needs a newer version of the game. Reload the page to watch it.'],
  [/^watch-unsupported the server is not drawing/, 'The server isn\'t drawing this fight right now. Watch the next one.'],
  [/^past16 the server is not drawing/, 'The server isn\'t drawing this fight right now. Join the next fight.'],
  [/^past16 /, 'This fight has more monsters than this game can run. Join the next fight.'],
  [/^step-switch /, 'This match slowed to 30 frames a second, and this version of the game can\'t follow it. Reload the page to get the current version, then join again.'],
  [/^watch-unsupported this fight has more monsters/, 'This fight has more monsters than this game can run. Watch the next one.'],
  [/^watch-unsupported/, 'This fight can\'t be watched while it runs. Watch the next one from its start.'],
  [/^watch-behind/, 'Your connection fell too far behind the fight. Watch again.'],
  [/^watchers don't vote/, 'Watchers don\'t vote: the fighters pick the next city.'],
  [/^a watcher plays no monster/, 'You are watching. Join the fight to play a monster.'],
  [/ only watches; the owner must play$/, 'A watcher can\'t own the lobby. Pick a player.'],
  [/^that monster is full in the world/, 'Four players in the world already play that monster. Pick another monster.'],
  [/^the world has the stock monsters only/, 'The world has the stock monsters only. Pick one of the ten.'],
  [/^that monster is not playable in the world/, 'That monster isn\'t available in the world.'],
  [/^build differs from the world's/, 'The world runs a different version of the game. Reload the page and try again.'],
  [/^the world's stage, wins and modifiers are fixed|^the world starts its own fights/, 'The world sets its own rules and starts its own fights.'],
  [/^the world fight has already started/, 'The fight has already started. Bots can only be changed during the countdown.'],
  [/^only the player who started the countdown/, 'Only the player who started the countdown can turn bots on or off or start the fight now.'],
  [/^bots= takes/, 'Bots could not be changed. Try again.'],
  [/^start= takes/, 'The fight could not be started. Try again.'],
  [/^no vote is open/, 'The vote on the next city opens in the last minute of a fight.'],
  [/^that city is not a choice/, 'Pick one of the other cities: the one you are in can\'t be next.'],
  [/^join the world first/, 'Join the world first: the vote is its.'],
  [/^only the lobby owner can start/, 'Only the person who made the lobby can start the match.'],
  [/^the server already has (\d+) lobbies open/, (m) => `All ${m[1]} lobbies are busy. Try again soon.`],
  [/^empty name/, 'Type a name first (letters, digits, - and _).'],
  [/^no such lobby/, 'No lobby has that code. Check the code and try again.'],
  [/^you are already in this lobby/, 'You are already in this lobby.'],
  [/^wrong password/, 'That lobby needs a password, and this page can\'t send one.'],
  [/^lobby is in a match; wait/, 'That lobby is in a match. Wait for it to end, then join.'],
  [/^lobby is full/, 'That lobby is full.'],
  [/^build differs from the lobby's/, 'That lobby runs a different version of the game. Reload the page. If that doesn\'t help, ask the host to reload too.'],
  [/^build differs from the /, 'That fight runs a different version of the game. Reload the page and try again.'],
  [/^name already taken/, 'Someone in that lobby already has that name. Pick another.'],
  [/^only the lobby owner can change/, 'Only the person who made the lobby can change the stage, wins and modifiers.'],
  [/^unknown modifier/, 'That modifier isn\'t available.'],
  [/^bad stage/, 'That stage isn\'t available.'],
  [/^lobby is in a match; change monster/, 'You can pick another monster once the match is over.'],
  [/^bad monster|^invalid monster/, 'That monster isn\'t available.'],
  [/^that skin is already taken/, 'Someone in the lobby already has that skin. Pick another skin or costume.'],
  [/^chat is only open before the match/, 'Chat closes when the match starts.'],
  [/^chat text is not valid text/, 'That message could not be sent.'],
  [/^chat too fast/, 'You are chatting too fast. Wait a few seconds.'],
  [/^voice is not available on this server/, 'Voice chat is not available on this server.'],
  [/^voice is off in this lobby/, 'The lobby owner turned voice chat off.'],
  [/^voice= takes/, 'Voice chat could not be changed. Try again.'],
  [/^voice: signaling too fast/, 'Voice chat is changing too fast. Wait a moment.'],
  [/^voice: join a lobby first/, 'Join a lobby to use voice chat.'],
  [/^voice: a watcher does not talk/, 'Watchers have no voice chat. Join the fight to talk to the players.'],
  [/^voice: too many voice credentials/, 'Voice chat was turned on too often. Try again in a few minutes.'],
  [/^(voice: turn voice on first|voice: unknown signal|voice: signal too long or not base64|VOICE on \| off)/, 'Voice chat had a hiccup. Turn it off and on again.'],
  [/^only the lobby owner can remove/, 'Only the owner of the lobby can remove someone.'],
  [/^only the lobby owner can hand/, 'Only the owner of the lobby can hand it to someone else.'],
  [/^you can't remove yourself/, 'To go, press Leave.'],
  [/^you are the owner already/, 'You are the owner already.'],
  [/^the match has started/, 'The match has started. That works again once it ends.'],
  [/^you were removed from this lobby; try again in (\d+) s/, (m) => `The owner removed you, or someone on your connection, from that lobby. You can join it again in ${m[1]} seconds.`],
  [/^HEALTH /, 'Something went wrong talking to the game server. Reload the page and try again.'],
  [/ is not in this lobby$/, 'That player is not in the lobby any more.'],
  [/^that monster is full in the lobby/, 'Four players in this lobby already play that monster. Pick another monster.'],
  [/^monster has no free costume/, 'Every costume of that monster is taken in this lobby. Pick another monster.'],
  [/^this lobby's players are coming back/, 'That lobby\'s players are about to play a rematch. Host a lobby or join another one.'],
  [/^can't rejoin/, 'Your place in the last lobby is gone. Join it again with its code if it is still open.'],
  [/^the lobby is gone/, 'Your last lobby has closed. Host a new one or join another.'],
];

function softwareGl() {
  return globalThis.wotmBigMapBlock === 'gl';
}
function phone() {
  return globalThis.wotmBigMapBlock === 'phone';
}
// the server refused a 30 Hz device that has the 128 MB game: only the server's stream carries one on a big map
function streamOnly(m) {
  return /server's stream/.test(m.input);
}

function friendlyError(text) {
  for (const [pattern, sentence] of MESSAGES) {
    const m = pattern.exec(text);
    if (m) return typeof sentence === 'function' ? sentence(m) : sentence;
  }
  return text;
}

if (typeof module !== 'undefined' && module.exports) module.exports = { friendlyError };
else globalThis.friendlyError = friendlyError;

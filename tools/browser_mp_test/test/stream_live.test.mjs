// ABOUTME: Tests for lib/stream_live.mjs: where stream_live.mjs may send its lobby-only joiners, a page log that outlives reloads,
// ABOUTME: and whether the server's logs were read at all. Run: node --test tools/browser_mp_test/test/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { lastJoinerRefused, lobbyRefusal, PageLog, serverLogsRead, shotRefusal } from '../lib/stream_live.mjs';

test('seats-full on the live site may use net_lobby.py\'s default lobby', () => {
  assert.equal(lobbyRefusal({ scenario: 'seats-full', url: 'https://playwotm.com/' }), '');
});

test('seats-full against a server of its own needs --lobby', () => {
  assert.match(lobbyRefusal({ scenario: 'seats-full', url: 'http://127.0.0.1:8080/?server=ws://127.0.0.1:7780', serverLog: 'server.log' }),
    /--lobby/);
  assert.match(lobbyRefusal({ scenario: 'seats-full', url: 'https://staging.example/' }), /--lobby/);
  assert.equal(lobbyRefusal({ scenario: 'seats-full', url: 'http://127.0.0.1:8080/', serverLog: 'server.log', lobby: '127.0.0.1:17777' }), '');
});

test('park-fill sends lobby-only joiners too: --lobby against a server of its own, none on the live site', () => {
  assert.match(lobbyRefusal({ scenario: 'park-fill', url: 'http://127.0.0.1:8080/', serverLog: 'server.log' }), /--lobby/);
  assert.equal(lobbyRefusal({ scenario: 'park-fill', url: 'https://playwotm.com/' }), '');
});

test('the other scenarios send no lobby-only joiners and need no --lobby', () => {
  assert.equal(lobbyRefusal({ scenario: 'join', url: 'http://127.0.0.1:8080/', serverLog: 'server.log' }), '');
});

test('a page log keeps what a reload wiped and counts the reloads', () => {
  const log = new PageLog();
  log.update('1.0s [net] start: player 1 of 8\n9.0s [net] stopped: taken out');
  log.loaded();   // the page went back to the choice and rejoined: wotmLog starts over
  log.update('0.5s [net] start: player 1 of 8');
  assert.match(log.text(), /\[net\] stopped: taken out/);
  assert.match(log.text(), /0\.5s \[net\] start/);
  assert.equal(log.reloads, 1);
});

test('a page log read that failed keeps the last text instead of an empty one', () => {
  const log = new PageLog();
  log.update('1.0s [net] stopped: taken out');
  log.update(null);   // page.evaluate threw
  assert.match(log.text(), /\[net\] stopped/);
});

test('the first load is not a reload', () => {
  const log = new PageLog();
  log.loaded();
  log.update('1.0s boot');
  assert.equal(log.reloads, 0);
  assert.equal(log.text(), '1.0s boot');
});

test('the server\'s logs were read only when a line names the run', () => {
  assert.equal(serverLogsRead('[server] lobby WRLD: M1-ab12 joined (monster 3)', 'ab12'), true);
  assert.equal(serverLogsRead('', 'ab12'), false);
  assert.equal(serverLogsRead("(the server's logs could not be read: Command failed: gcloud)", 'ab12'), false);
  assert.equal(serverLogsRead('[server] lobby WRLD: M1-cd34 joined', 'ab12'), false);
});

test('--shot is taken from the thin spectator, so only the join scenario takes one, and only into a .png', () => {
  assert.equal(shotRefusal({ scenario: 'join' }), '');
  assert.equal(shotRefusal({ scenario: 'join', shot: 'out/stock.png' }), '');
  assert.match(shotRefusal({ scenario: 'demote', shot: 'out/stock.png' }), /join/);
  assert.match(shotRefusal({ scenario: 'join', shot: 'out/stock.jpg' }), /\.png/);
});

test('--shot given with no path, or an empty one, is refused (it would end with no picture and pass)', () => {
  assert.match(shotRefusal({ scenario: 'join', shot: '' }), /path/);
  assert.match(shotRefusal({ scenario: 'join', shot: '--vm' }), /\.png/);
});

// park-fill's last lobby joiner: the server answers world-full once every place is held (wotm_net_server.cpp admitError counts the
// held places first), so with M1, the browser joiner and six lobby joiners in the 8 places that is the right refusal (2026-12-26:
// "J7-1e0c: lobby: world-full all 8 places in the world are taken" failed a check that wanted world-busy)
test('park-fill: world-full is the refusal when all 8 places are this run\'s players, and only then', () => {
  const full = 'lobby: world-full all 8 places in the world are taken';
  const busy = 'lobby: world-busy a fight is on (7/8) and the seats a joiner can take are all held; try again soon';
  assert.equal(lastJoinerRefused({ refusal: full, players: 8 }), true);
  assert.equal(lastJoinerRefused({ refusal: full, players: 7 }), false);
  assert.equal(lastJoinerRefused({ refusal: busy, players: 7 }), true);
  assert.equal(lastJoinerRefused({ refusal: busy, players: 8 }), false);
  assert.equal(lastJoinerRefused({ refusal: '', players: 8 }), false);
});

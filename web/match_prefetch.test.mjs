// ABOUTME: Tests for web/match_prefetch.js: the disc chunks a lobby's match loads (stage, each member's monster and costume) and the
// ABOUTME: warmer that fetches them once the lobby's choices hold still, dropping a superseded choice. Run: node --test web/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';
import { readFileSync } from 'node:fs';

const require = createRequire(import.meta.url);
const { costumesFor, matchChunkList, matchOfEnv, createMatchWarmer, canKeepChunks, worldBotMembers, playableOf } = require('./match_prefetch.js');

const TABLE = {
  stages: { 1: [10, 11], 4: [12, 13] },
  monsters: {
    1: { all: [20], costumes: [[21], [22], [23], [24]] },
    13: { all: [30], costumes: [[31], [32]] },
  },
};

test('costumes go as the game hands them out: asked ones first, then the lowest free one of the same monster', () => {
  const m = (monster, skin = '') => ({ monster, skin });
  assert.deepEqual(costumesFor([m(1), m(1, '0'), m(1)]), [1, 0, 2]);
  assert.deepEqual(costumesFor([m(1, '2'), m(1, '2')]), [2, 0]);   // a costume someone already asked for: automatic
  assert.deepEqual(costumesFor([m(13), m(13)]), [1, 2]);   // Goliath starts at costume 1
  assert.deepEqual(costumesFor([m(1), m(1), m(1), m(1), m(1)]), [0, 1, 2, 3, 0]);   // past four, the costumes repeat
  assert.deepEqual(costumesFor([m(1, 'myskin')]), [null]);   // a creation's skin: no disc costume
});

test('a match needs its stage, each monster\'s shared files and each member\'s costume', () => {
  assert.deepEqual(matchChunkList(TABLE, '1', [{ monster: 1, skin: '' }, { monster: 1, skin: '3' }]), [10, 11, 20, 21, 24]);
  assert.deepEqual(matchChunkList(TABLE, 'mymap', [{ monster: 13, skin: '' }]), [30, 32]);   // a map of the player's own: monsters only
  assert.deepEqual(matchChunkList(TABLE, '4', [{ monster: 99, skin: '' }]), [12, 13]);   // a monster the table lacks: nothing for it
});

test('a match environment\'s WOTM_MATCH names the members and the stage', () => {
  assert.deepEqual(matchOfEnv('3:1,1,5,9'), { stage: '9', members: [{ monster: 3, skin: '1' }, { monster: 1, skin: '' }, { monster: 5, skin: '' }] });
  assert.equal(matchOfEnv(''), null);
});

function harness() {
  const timers = [];   // every timer ever set; a cleared or fired one has no fn
  const calls = [];
  const warmer = createMatchWarmer({
    table: async () => TABLE,
    prefetch: (chunks, opts) => { calls.push({ chunks, opts }); return new Promise(() => {}); },
    delayMs: 1000,
    setTimer: (fn, ms) => { timers.push({ fn, ms }); return timers.length; },
    clearTimer: (id) => { if (id) timers[id - 1].fn = null; },
  });
  const fire = async () => { for (const t of timers) { const fn = t.fn; t.fn = null; fn?.(); } await new Promise((r) => setImmediate(r)); };
  return { warmer, calls, fire, timers };
}

test('the warmer waits for the choices to hold still, then fetches a few chunks at a time', async () => {
  const { warmer, calls, fire, timers } = harness();
  warmer.want('1', [{ monster: 1, skin: '' }]);
  warmer.want('4', [{ monster: 1, skin: '' }]);   // the owner changed the stage at once: only the last choice is fetched
  assert.equal(timers.filter((t) => t.fn).length, 1);
  assert.equal(timers.at(-1).ms, 1000);
  await fire();
  assert.equal(calls.length, 1);
  assert.deepEqual(calls[0].chunks, [12, 13, 20, 21]);
  assert.deepEqual([calls[0].opts.concurrency, calls[0].opts.maxRun], [4, 1]);
});

test('a new choice stops the fetch of the one it replaces, and stop() ends it all', async () => {
  const { warmer, calls, fire } = harness();
  warmer.want('1', []);
  await fire();
  const first = calls[0].opts.stop;
  assert.equal(first(), false);
  warmer.want('4', []);
  assert.equal(first(), true);
  await fire();
  assert.equal(calls[1].opts.stop(), false);
  warmer.stop();
  assert.equal(calls[1].opts.stop(), true);
  warmer.want('1', []);   // after stop() nothing more is fetched
  await fire();
  assert.equal(calls.length, 2);
});

test('the game\'s boot asks with no wait', async () => {
  const { warmer, timers } = harness();
  warmer.want('1', [], 0);
  assert.equal(timers.at(-1).ms, 0);
});

test('the same choice again does not start over', async () => {
  const { warmer, calls, fire } = harness();
  warmer.want('1', [{ monster: 1, skin: '' }]);
  await fire();
  warmer.want('1', [{ monster: 1, skin: '' }]);
  await fire();
  assert.equal(calls.length, 1);
  assert.equal(calls[0].opts.stop(), false);
});

test('nothing is prefetched where the chunks could not be kept: no Cache API, one that throws, or storage that would pass 90%', async () => {
  const caches = { keys: async () => [] };
  const roomy = async () => ({ usage: 0, quota: 1 << 30 });
  assert.equal(await canKeepChunks({ caches, estimate: roomy }, 40), true);
  assert.equal(await canKeepChunks({ caches: undefined, estimate: roomy }, 40), false);
  assert.equal(await canKeepChunks({ caches: { keys: async () => { throw new Error('private window'); } }, estimate: roomy }, 40), false);
  assert.equal(await canKeepChunks({ caches, estimate: async () => ({ usage: 900 << 20, quota: 1 << 30 }) }, 40), false);
  assert.equal(await canKeepChunks({ caches, estimate: null }, 40), true);   // no estimate: the cache's own check decides
});

test('leaving the lobby cancels its fetch, and a later lobby still warms', async () => {
  const { warmer, calls, fire } = harness();
  warmer.want('1', []);
  await fire();
  warmer.cancel();
  assert.equal(calls[0].opts.stop(), true);
  warmer.want('1', []);   // the same choice in the next lobby starts again
  await fire();
  assert.equal(calls.length, 2);
  assert.equal(calls[1].opts.stop(), false);
});

test('a choice whose table could not be read is asked again', async () => {
  let fail = true;
  const calls = [];
  const timers = [];
  const warmer = createMatchWarmer({
    table: async () => { if (fail) throw new Error('offline'); return TABLE; },
    prefetch: (chunks) => { calls.push(chunks); return new Promise(() => {}); },
    setTimer: (fn) => { timers.push(fn); return timers.length; },
    clearTimer: () => {},
  });
  warmer.want('1', []);
  timers.shift()();
  await new Promise((r) => setImmediate(r));
  fail = false;
  warmer.want('1', [], 0);   // the boot asks for the same match
  timers.shift()();
  await new Promise((r) => setImmediate(r));
  assert.deepEqual(calls, [[10, 11]]);
});

const MUSIC_TABLE = { stages: { 1: [10, 11, 50, 51] }, music: { 1: [50, 51] }, monsters: { 1: { all: [20], costumes: [[21]] } } };

test('a match without its music leaves out the stage chunks only music covers', () => {
  const members = [{ monster: 1, skin: '' }];
  assert.deepEqual(matchChunkList(MUSIC_TABLE, '1', members), [10, 11, 20, 21, 50, 51]);
  assert.deepEqual(matchChunkList(MUSIC_TABLE, '1', members, { music: false }), [10, 11, 20, 21]);
  assert.deepEqual(matchChunkList(TABLE, '1', members, { music: false }), [10, 11, 20, 21]);   // a table without music lists
});

// a warmer over `table` whose prefetches resolve when the test says (`calls[i].done()`) and whose `ready` is the test's
function stepped(table, ready) {
  const calls = [], timers = [];
  const warmer = createMatchWarmer({
    table: async () => table,
    prefetch: (chunks, opts) => new Promise((done) => calls.push({ chunks, opts, done })),
    setTimer: (fn, ms) => { timers.push({ fn, ms }); return timers.length; },
    clearTimer: (id) => { if (id) timers[id - 1].fn = null; },
    ...(ready ? { ready } : {}),
  });
  const settle = () => new Promise((r) => setImmediate(r));
  const fire = async () => { for (const t of timers) { const fn = t.fn; t.fn = null; fn?.(); } await settle(); };
  return { warmer, calls, fire, settle };
}

test('a lobby fetches what the load reads first and the stage\'s music only after it', async () => {
  const { warmer, calls, fire, settle } = stepped(MUSIC_TABLE);
  warmer.want('1', [{ monster: 1, skin: '' }]);   // the lobby waits: music included, last
  await fire();
  assert.deepEqual(calls.map((c) => c.chunks), [[10, 11, 20, 21]]);
  calls[0].done();
  await settle();
  assert.deepEqual(calls.map((c) => c.chunks), [[10, 11, 20, 21], [50, 51]]);
});

test('the game\'s boot asking for the lobby\'s match without music stops the fetch that had it', async () => {
  const { warmer, calls, fire, settle } = stepped(MUSIC_TABLE);
  const members = [{ monster: 1, skin: '' }];
  warmer.want('1', members);   // the lobby waits: music included
  await fire();
  warmer.want('1', members, 0, { music: false, booting: true });   // the game boots: its load first, the music once the stage is on screen
  assert.equal(calls[0].opts.stop(), true);
  calls[0].done();   // the lobby's load ends: its music is not asked for any more
  await fire();
  assert.deepEqual(calls.map((c) => c.chunks), [[10, 11, 20, 21], [10, 11, 20, 21]]);
});

test('once the game boots, lobby asks leave its fetch running and start none, until cancel(); a later boot ask still replaces it', async () => {
  const { warmer, calls, fire } = stepped(MUSIC_TABLE);
  const members = [{ monster: 1, skin: '' }];
  warmer.want('1', [...members, { monster: 2, skin: '' }], 0, { music: false, booting: true });
  await fire();
  assert.equal(calls.length, 1);
  warmer.want('1', members);   // the lobby's WORLD, MEMBERS or SETTINGS while the game loads
  warmer.want('2', members, undefined, { bots: 8 });
  await fire();
  assert.equal(calls[0].opts.stop(), false);
  assert.equal(calls.length, 1);
  warmer.want('2', members, 0, { music: false, booting: true });   // the game boots another match
  assert.equal(calls[0].opts.stop(), true);
  await fire();
  assert.equal(calls.length, 2);
  warmer.cancel();   // the game is in its fight: the lobby warms its next match again
  warmer.want('1', members);
  await fire();
  assert.equal(calls.length, 3);
});

test('a boot ask the same as the lobby\'s waiting one starts at once, without the timer or ready()', async () => {
  const calls = [];
  const members = [{ monster: 1, skin: '' }];
  const warmer = createMatchWarmer({ table: async () => TABLE, prefetch: async (chunks) => { calls.push(chunks); }, ready: () => new Promise(() => {}) });
  warmer.want('1', members, undefined, { music: false });   // waits 1 s on its timer, then on ready(), which never settles here
  warmer.want('1', members, 0, { music: false, booting: true });
  await new Promise((r) => setTimeout(r, 20));
  assert.deepEqual(calls, [[10, 11, 20, 21]]);
  warmer.stop();
});

test('a lobby\'s fetch starts once the page\'s wasm and boot chunks are in (or failed); the game\'s boot does not wait for them', async () => {
  let bootIn;
  const { warmer, calls, fire, settle } = stepped(TABLE, () => new Promise((r) => { bootIn = r; }));
  warmer.want('1', [{ monster: 1, skin: '' }]);
  await fire();
  assert.equal(calls.length, 0);
  bootIn();
  await settle();
  assert.deepEqual(calls.map((c) => c.chunks), [[10, 11, 20, 21]]);
  const failed = stepped(TABLE, () => Promise.reject(new Error('no wasm')));
  failed.warmer.want('1', []);
  await failed.fire();
  assert.deepEqual(failed.calls.map((c) => c.chunks), [[10, 11]]);
  const booting = stepped(TABLE, () => new Promise(() => {}));   // the boot list still coming
  booting.warmer.want('1', [], 0, { music: false, booting: true });
  await booting.fire();
  assert.deepEqual(booting.calls.map((c) => c.chunks), [[10, 11]]);
});

test('a fight of 3 fighters or more also needs the low resolution sound banks, which 2 fighters never load', () => {
  const table = { ...TABLE, many: [5, 6] };
  const two = [{ monster: 1, skin: '' }, { monster: 1, skin: '' }];
  assert.deepEqual(matchChunkList(table, '4', two), [12, 13, 20, 21, 22]);
  assert.deepEqual(matchChunkList(table, '4', [...two, { monster: 13, skin: '' }]), [5, 6, 12, 13, 20, 21, 22, 30, 32]);   // (Goliath gets his costume 1)
});


test('a fight of 4 fighters or more leaves out the chunks only a monster\'s sound bank of fights of 2 covers, unless another list has them', () => {
  const table = { ...TABLE, many: [5, 6], monsters: { ...TABLE.monsters, 1: { all: [20, 25, 26], few: [25, 26], costumes: TABLE.monsters[1].costumes } } };
  const two = [{ monster: 1, skin: '' }, { monster: 1, skin: '' }];
  const goliaths = [{ monster: 13, skin: '' }, { monster: 13, skin: '' }];   // costumes 1 and 2 (no list for 2)
  assert.deepEqual(matchChunkList(table, '4', two), [12, 13, 20, 21, 22, 25, 26]);
  assert.deepEqual(matchChunkList(table, '4', [...two, ...goliaths]), [5, 6, 12, 13, 20, 21, 22, 30, 32]);
  const sharing = { ...table, stages: { ...table.stages, 4: [12, 13, 26] } };   // the stage reads a file in chunk 26 too
  assert.deepEqual(matchChunkList(sharing, '4', [...two, ...goliaths]), [5, 6, 12, 13, 20, 21, 22, 26, 30, 32]);
});

test('in a fight of exactly 3 the first fighter keeps its monster\'s 2-fighter bank (SoundManager::loadRTSoundBanks), the others do not', () => {
  const table = { ...TABLE, many: [5], monsters: { 1: { all: [20, 25], few: [25], costumes: [[21], [22]] }, 13: { all: [30, 35], few: [35], costumes: [[31], [32]] } } };
  const ape = { monster: 1, skin: '' }, goliath = { monster: 13, skin: '' };
  assert.deepEqual(matchChunkList(table, '4', [ape, goliath, goliath]), [5, 12, 13, 20, 21, 25, 30, 32]);   // Goliath 1 and 2: costumes 1, 2
  assert.deepEqual(matchChunkList(table, '4', [goliath, ape, ape]), [5, 12, 13, 20, 21, 22, 30, 32, 35]);
  assert.deepEqual(matchChunkList(table, '4', [ape, goliath, goliath, ape]), [5, 12, 13, 20, 21, 22, 30, 32]);   // 4: every bank low resolution
});

// native/net/world_bot_species.txt: what the server's MATCH line gave each case (wotm_net_test world_bot_species_are_the_ones_the_page_expects)
test('a world fight\'s bot seats get the monsters the server gives them, by the cases the server is checked against', () => {
  const table = require('./match_chunks.json');
  const file = readFileSync(new URL('../native/net/world_bot_species.txt', import.meta.url), 'utf8');
  const cases = file.split('\n').filter((l) => l && !l.startsWith('#')).map((l) => l.split(' '));
  assert.ok(cases.length >= 5);
  for (const [picks, seats, monsters] of cases) {
    const humans = picks.split(',').map((p) => { const [monster, skin = ''] = p.split(':'); return { monster: Number(monster), skin }; });
    const bots = worldBotMembers(humans, Number(seats), playableOf(table)).map((b) => String(b.monster));
    assert.equal([...picks.split(','), ...bots].join(','), monsters, `${picks} with ${seats} seats`);
  }
});

test('a world lobby with bots on warms the bots\' monsters too, and a wrong seat count costs only chunks', async () => {
  const table = { ...TABLE, monsters: { 1: TABLE.monsters[1], 2: { all: [40], costumes: [[41], [42], [43], [44]] } } };
  const { warmer, calls, fire } = stepped(table);
  warmer.want('1', [{ monster: 1, skin: '' }], undefined, { bots: 3 });   // seats 2 and 3: monster 2, then the least held (1)
  await fire();
  assert.deepEqual(calls[0].chunks, [10, 11, 20, 21, 22, 40, 41]);
  warmer.want('1', [{ monster: 1, skin: '' }]);   // bots off: only the humans
  await fire();
  assert.deepEqual(calls[1].chunks, [10, 11, 20, 21]);
});

test('the page wires it: the boot\'s ask does not wait, a lobby\'s waits for the wasm and boot chunks, a world with bots warms its bots', () => {
  const boot = readFileSync(new URL('./boot.js', import.meta.url), 'utf8');
  const front = readFileSync(new URL('./front.js', import.meta.url), 'utf8');
  const prefetchJs = readFileSync(new URL('./match_prefetch.js', import.meta.url), 'utf8');
  assert.match(boot, /window\.wotmBootWarm = Promise\.all\(\[discWarm, wasmWarm\]\);/);
  assert.match(boot, /warmer\.want\(match\.stage, match\.members, 0, \{ music: false, booting: true \}\)/);
  assert.match(prefetchJs, /ready: \(\) => window\.wotmBootWarm,/);
  assert.match(front, /const bots = w && !w\.fighting && !w\.rotating && w\.bots && !w\.botsLocked \? w\.max : 0;/);
  assert.match(front, /syncWorldBots\(w\);\n      warmLobbyMatch\(lobby\?\.settings\?\.stage\);/);
});

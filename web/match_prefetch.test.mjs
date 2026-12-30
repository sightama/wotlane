// ABOUTME: Tests for web/match_prefetch.js: the disc chunks a lobby's match loads (stage, each member's monster and costume) and the
// ABOUTME: warmer that fetches them once the lobby's choices hold still, dropping a superseded choice. Run: node --test web/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';
import { readFileSync } from 'node:fs';

const { costumesFor, matchChunkList, matchOfEnv, createMatchWarmer, canKeepChunks } = createRequire(import.meta.url)('./match_prefetch.js');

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

test('a match\'s chunks come by kind (own files, sound banks, music), then by their first read in their list\'s log, untimed ones last', () => {
  const timed = { ...TABLE, kind: { 11: 2, 20: 1 }, at: { stages: { 1: { 10: 50, 11: 1700 } }, monsters: { 1: { 21: 5, 20: 1500 } } } };
  assert.deepEqual(matchChunkList(timed, '1', [{ monster: 1, skin: '' }, { monster: 1, skin: '3' }]), [21, 10, 24, 20, 11]);
});

// the page's own table: every stage, every monster in every costume, in fights of 2, 3 and 4, with and without the music
const REAL = JSON.parse(readFileSync(new URL('./match_chunks.json', import.meta.url), 'utf8'));
function* realMatches() {
  const monsters = Object.keys(REAL.monsters).map(Number);
  for (const stage of Object.keys(REAL.stages))
    for (const [i, monster] of monsters.entries())
      for (const [costume] of REAL.monsters[monster].costumes.entries())
        for (const size of [2, 3, 4])
          for (const music of [true, false]) {
            const others = Array.from({ length: size - 1 }, (_, j) => ({ monster: monsters[(i + j + 1) % monsters.length], skin: '' }));
            yield { stage, members: [{ monster, skin: String(costume) }, ...others], music };
          }
}

test('on the real table no music chunk comes before a chunk that is not music, for any stage, monster, costume or size', () => {
  for (const { stage, members, music } of realMatches()) {
    const list = matchChunkList(REAL, stage, members, { music });
    const late = new Set(REAL.music[stage] ?? []);
    const firstMusic = list.findIndex((c) => late.has(c));
    const lastOther = list.findLastIndex((c) => !late.has(c));
    assert.ok(firstMusic < 0 || lastOther < firstMusic, `stage ${stage} ${JSON.stringify(members)} music ${music}: ${list.join(' ')}`);
  }
});

test('on the real table the ordered list holds every chunk of the match once', () => {
  for (const { stage, members, music } of realMatches()) {
    const late = new Set(music ? [] : REAL.music[stage] ?? []);
    const want = new Set(REAL.stages[stage].filter((c) => !late.has(c)));
    const many = members.length >= 3;
    if (many) REAL.many.forEach((c) => want.add(c));
    costumesFor(members).forEach((costume, i) => {
      const m = REAL.monsters[members[i].monster];
      const few = new Set(!many || (members.length === 3 && i === 0) ? [] : m.few);
      m.all.filter((c) => !few.has(c)).forEach((c) => want.add(c));
      m.costumes[costume].forEach((c) => want.add(c));
    });
    const list = matchChunkList(REAL, stage, members, { music });
    assert.equal(new Set(list).size, list.length);
    assert.deepEqual([...list].sort((a, b) => a - b), [...want].sort((a, b) => a - b));
  }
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
  await timers.shift()();
  fail = false;
  warmer.want('1', [], 0);   // the boot asks for the same match
  await timers.shift()();
  assert.deepEqual(calls, [[10, 11]]);
});

const MUSIC_TABLE = { stages: { 1: [10, 11, 50, 51] }, music: { 1: [50, 51] }, monsters: { 1: { all: [20], costumes: [[21]] } } };

test('a match without its music leaves out the stage chunks only music covers', () => {
  const members = [{ monster: 1, skin: '' }];
  assert.deepEqual(matchChunkList(MUSIC_TABLE, '1', members), [10, 11, 20, 21, 50, 51]);
  assert.deepEqual(matchChunkList(MUSIC_TABLE, '1', members, { music: false }), [10, 11, 20, 21]);
  assert.deepEqual(matchChunkList(TABLE, '1', members, { music: false }), [10, 11, 20, 21]);   // a table without music lists
});

test('the game\'s boot asking for the lobby\'s match without music stops the fetch that had it', async () => {
  const calls = [], timers = [];
  const warmer = createMatchWarmer({
    table: async () => MUSIC_TABLE,
    prefetch: (chunks, opts) => { calls.push({ chunks, opts }); return new Promise(() => {}); },
    setTimer: (fn, ms) => { timers.push({ fn, ms }); return timers.length; },
    clearTimer: (id) => { if (id) timers[id - 1].fn = null; },
  });
  const fire = async () => { for (const t of timers) { const fn = t.fn; t.fn = null; fn?.(); } await new Promise((r) => setImmediate(r)); };
  const members = [{ monster: 1, skin: '' }];
  warmer.want('1', members);   // the lobby waits: music included
  await fire();
  assert.deepEqual(calls[0].chunks, [10, 11, 20, 21, 50, 51]);
  warmer.want('1', members, 0, { music: false });   // the game boots: its load first, the music once the stage is on screen
  assert.equal(calls[0].opts.stop(), true);
  await fire();
  assert.deepEqual(calls[1].chunks, [10, 11, 20, 21]);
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

// ABOUTME: Tests for web/pageenv.js: the page address can set only a short allowlist of switches, the fixed values win over the address
// ABOUTME: and over the match environment, and WOTM_BUILDID comes only from the build id. Run: node --test web/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';
import { readFileSync } from 'node:fs';

const { pageEnv, FROM_ADDRESS, inviteCode } = createRequire(import.meta.url)('./pageenv.js');
const fixed = { PS2X_CD_IMAGE: '/disc/game.iso', WOTM_SAVEDIR: '/save', PS2X_SKIP_MOVIES: '1' };
const params = (q) => new URLSearchParams(q);

test('the allowed test switches pass from the address', () => {
  const env = pageEnv(params('WOTM_MATCH=5,1,9&WOTM_AIVSAI=1&PS2X_STATS=1&WOTM_MAPEDIT=1&WOTM_VBLANK_SPIN=0'), fixed, null, null);
  assert.equal(env.WOTM_MATCH, '5,1,9');
  assert.equal(env.WOTM_AIVSAI, '1');
  assert.equal(env.PS2X_STATS, '1');
  assert.equal(env.WOTM_MAPEDIT, '1');
  assert.equal(env.WOTM_VBLANK_SPIN, '0');
});

test('WOTM_VBLANK_SPIN from the address reaches an online match too (the match environment does not set it)', () => {
  const env = pageEnv(params('WOTM_VBLANK_SPIN=0'), fixed, { WOTM_NET: 'wss://x/match', WOTM_FIXEDSTEP: '1' }, 'wl-x');
  assert.equal(env.WOTM_VBLANK_SPIN, '0');
  assert.equal(env.WOTM_FIXEDSTEP, '1');
});

test('WOTM_PRESENT_PHASE from the address reaches an online match too (presentation only: the players may differ)', () => {
  const env = pageEnv(params('WOTM_PRESENT_PHASE=0'), fixed, { WOTM_NET: 'wss://x/match', WOTM_FIXEDSTEP: '1' }, 'wl-x');
  assert.equal(env.WOTM_PRESENT_PHASE, '0');
});

test('WOTM_GPUDUST and WOTM_DUSTCHECK from the address reach an online match too (drawing only: the players may differ)', () => {
  const env = pageEnv(params('WOTM_GPUDUST=1&WOTM_DUSTCHECK=1'), fixed, { WOTM_NET: 'wss://x/match', WOTM_FIXEDSTEP: '1' }, 'wl-x');
  assert.equal(env.WOTM_GPUDUST, '1');
  assert.equal(env.WOTM_DUSTCHECK, '1');
});

test('WOTM_SILCHECK from the address reaches an online match too (a drawing check: the players may differ)', () => {
  const env = pageEnv(params('WOTM_SILCHECK=1'), fixed, { WOTM_NET: 'wss://x/match', WOTM_FIXEDSTEP: '1' }, 'wl-x');
  assert.equal(env.WOTM_SILCHECK, '1');
});

test('WOTM_GPUMESH from the address reaches an online match too (drawing only: the players may differ)', () => {
  const env = pageEnv(params('WOTM_GPUMESH=1'), fixed, { WOTM_NET: 'wss://x/match', WOTM_FIXEDSTEP: '1' }, 'wl-x');
  assert.equal(env.WOTM_GPUMESH, '1');
});

test('the page draws on the GPU by default: vertex math, the dust texture and the shadow silhouettes', () => {
  const env = pageEnv(params(''), fixed, { WOTM_NET: 'wss://x/match', WOTM_FIXEDSTEP: '1' }, 'wl-x');
  assert.equal(env.WOTM_GPUMESH, '1');
  assert.equal(env.WOTM_GPUDUST, '1');
  assert.equal(env.WOTM_GPUSIL, '1');
});

test('a browser that draws WebGL in software (diag.js readSoftwareGl 1) keeps the GPU drawing off', () => {
  const env = pageEnv(params(''), fixed, { WOTM_NET: 'wss://x/match', WOTM_FIXEDSTEP: '1' }, 'wl-x', { softwareGl: 1 });
  assert.equal(env.WOTM_GPUMESH, '0');
  assert.equal(env.WOTM_GPUDUST, '0');
  assert.equal(env.WOTM_GPUSIL, '0');
});

test('with software WebGL the address can still turn GPU drawing on, one switch at a time', () => {
  const env = pageEnv(params('WOTM_GPUMESH=1'), fixed, null, null, { softwareGl: 1 });
  assert.equal(env.WOTM_GPUMESH, '1');
  assert.equal(env.WOTM_GPUDUST, '0');
});

test('a hardware or unknown WebGL keeps the GPU drawing defaults on', () => {
  for (const softwareGl of [0, undefined]) {
    const env = pageEnv(params(''), fixed, null, null, { softwareGl });
    assert.equal(env.WOTM_GPUMESH, '1');
    assert.equal(env.WOTM_GPUSIL, '1');
  }
});

test('boot.js passes the WebGL check to pageEnv, and front.js makes it before any game can start', () => {
  const boot = readFileSync(new URL('./boot.js', import.meta.url), 'utf8');
  const front = readFileSync(new URL('./front.js', import.meta.url), 'utf8');
  assert.match(boot, /pageEnv\(params, fixed, matchEnv, build, \{ softwareGl: window\.wotmSoftwareGl \}\)/);
  assert.ok(front.indexOf('readSoftwareGl(window);') !== -1 && front.indexOf('readSoftwareGl(window);') < front.indexOf('if (window.wotmDirect)'));
});

test('the address turns each GPU drawing default off', () => {
  const env = pageEnv(params('WOTM_GPUMESH=0&WOTM_GPUDUST=0&WOTM_GPUSIL=0'), fixed, null, null);
  assert.equal(env.WOTM_GPUMESH, '0');
  assert.equal(env.WOTM_GPUDUST, '0');
  assert.equal(env.WOTM_GPUSIL, '0');
});

test('any other WOTM_ or PS2X_ key in the address is ignored', () => {
  const env = pageEnv(params('WOTM_NETSERVER=evil:1&PS2X_ELF=/x&WOTM_CHEATS=1&WOTM_PADLOG=1&WOTM_BUILDID=wl-x&other=1'), fixed, null, null);
  assert.deepEqual(env, { WOTM_GPUMESH: '1', WOTM_GPUDUST: '1', WOTM_GPUSIL: '1', ...fixed });
});

test('the fixed values win over the address', () => {
  const env = pageEnv(params('PS2X_CD_IMAGE=/etc/passwd&WOTM_SAVEDIR=/x'), fixed, null, null);
  assert.equal(env.PS2X_CD_IMAGE, '/disc/game.iso');
  assert.equal(env.WOTM_SAVEDIR, '/save');
});

test('the fixed values win over the match environment, which adds its own keys', () => {
  const env = pageEnv(params(''), fixed, { WOTM_SAVEDIR: '/elsewhere', WOTM_NETTOKEN: 't' }, null);
  assert.equal(env.WOTM_SAVEDIR, '/save');
  assert.equal(env.WOTM_NETTOKEN, 't');
});

test('the match environment wins over the address for the keys they share', () => {
  const env = pageEnv(params('WOTM_MATCH=9,9,9'), fixed, { WOTM_MATCH: '1,2,3' }, null);
  assert.equal(env.WOTM_MATCH, '1,2,3');
});

test('WOTM_BUILDID comes only from the build id', () => {
  assert.equal(pageEnv(params('WOTM_BUILDID=wl-address'), fixed, null, 'wl-build').WOTM_BUILDID, 'wl-build');
  assert.equal(pageEnv(params(''), fixed, { WOTM_BUILDID: 'wl-match' }, 'wl-build').WOTM_BUILDID, 'wl-build');
  assert.equal('WOTM_BUILDID' in pageEnv(params('WOTM_BUILDID=wl-address'), fixed, { WOTM_BUILDID: 'wl-match' }, null), false);
});

test('WOTM_ROLLBACK from the address reaches an online match (timing only: PCs with and without it play together)', () => {
  const env = pageEnv(params('WOTM_ROLLBACK=2&WOTM_ROLLBACK_WINDOW=1'), fixed, { WOTM_NET: 'wss://x/match', WOTM_FIXEDSTEP: '1' }, 'wl-x');
  assert.equal(env.WOTM_ROLLBACK, '2');
  assert.equal(env.WOTM_ROLLBACK_WINDOW, '1');
});

test('WOTM_GPUFLARE and WOTM_INSTPART from the address reach an online match too (drawing only: the players may differ)', () => {
  const env = pageEnv(params('WOTM_GPUFLARE=1&WOTM_INSTPART=0'), fixed, { WOTM_NET: 'wss://x/match', WOTM_FIXEDSTEP: '1' }, 'wl-x');
  assert.equal(env.WOTM_GPUFLARE, '1');
  assert.equal(env.WOTM_INSTPART, '0');
});

test('the allowlist is the fifteen test switches', () => {
  assert.deepEqual([...FROM_ADDRESS].sort(), ['PS2X_STATS', 'WOTM_AIVSAI', 'WOTM_DUSTCHECK', 'WOTM_GPUDUST', 'WOTM_GPUFLARE', 'WOTM_GPUMESH',
                                              'WOTM_GPUSIL', 'WOTM_INSTPART', 'WOTM_MAPEDIT', 'WOTM_MATCH', 'WOTM_PRESENT_PHASE', 'WOTM_ROLLBACK',
                                              'WOTM_ROLLBACK_WINDOW', 'WOTM_SILCHECK', 'WOTM_VBLANK_SPIN']);
});

test('an invite link names a lobby by its 4-character code, in any case', () => {
  assert.equal(inviteCode(params('join=abcd')), 'ABCD');
  assert.equal(inviteCode(params('join=QZ2W')), 'QZ2W');
});

test('an invite code that is not a lobby code is ignored', () => {
  for (const bad of ['', 'ABC', 'ABCDE', 'AB1D', 'AB0D', 'ABOD', 'AB D', '<b>x'])
    assert.equal(inviteCode(params('join=' + encodeURIComponent(bad))), '', bad);
  assert.equal(inviteCode(params('')), '');
});

test('an invite link adds no game switch', () => {
  assert.deepEqual(pageEnv(params('join=ABCD'), fixed, null, null), pageEnv(params(''), fixed, null, null));
});

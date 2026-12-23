// ABOUTME: Tests for web/builds.js: the newest retained build of a simulation id from /b/index.json, and where a page goes when a
// ABOUTME: lobby runs another build (its retained copy, with the lobby code), or that it stays when none is kept. Run: node --test web/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { buildForSim, currentPageUrl, lobbyBuildUrl, newerPageUrl, settleWorldBuildReload, siteRoot, worldBuildReload } from './builds.js';

const index = { builds: [
  { page: 'wl-aaaa000000000001', sim: 'wl-5111111111111111', time: '2026-11-24T10:00:00Z' },
  { page: 'wl-aaaa000000000002', sim: 'wl-5111111111111111', time: '2026-11-25T10:00:00Z' },
  { page: 'wl-bbbb000000000001', sim: 'wl-5222222222222222', time: '2026-11-25T11:00:00Z' },
] };

test('the newest retained build with a simulation id', () => {
  assert.equal(buildForSim(index, 'wl-5111111111111111'), 'wl-aaaa000000000002');
  assert.equal(buildForSim(index, 'wl-5222222222222222'), 'wl-bbbb000000000001');
  assert.equal(buildForSim(index, 'wl-5333333333333333'), null);
  assert.equal(buildForSim({}, 'wl-5111111111111111'), null);
  assert.equal(buildForSim(null, 'wl-5111111111111111'), null);
});

test('the site root above a build address', () => {
  assert.equal(siteRoot('/b/wl-aaaa000000000002/'), '/');
  assert.equal(siteRoot('/play/b/wl-aaaa000000000002/'), '/play/');
  assert.equal(siteRoot('/b/wl-aaaa000000000002/index.html'), '/');
  assert.equal(siteRoot('/'), '/');
  assert.equal(siteRoot('/play/'), '/play/');
  assert.equal(siteRoot('/web/foo/'), '/web/foo/');   // only a whole b/<id>/ segment
  assert.equal(siteRoot('/b/x/y/'), '/b/x/y/');
});

test('a lobby on another build sends the page to that build with the code', () => {
  const err = "build differs from the lobby's (wl-5111111111111111); everyone needs the same wotlane";
  const at = { pathname: '/b/wl-bbbb000000000001/', origin: 'https://x.example' };
  assert.equal(lobbyBuildUrl(err, 'QZ2W', index, at), 'https://x.example/b/wl-aaaa000000000002/?join=QZ2W');
});

test('the move keeps the page address\'s other parameters (a local test\'s ?server=)', () => {
  const err = "build differs from the lobby's (wl-5111111111111111); everyone needs the same wotlane";
  const at = { pathname: '/b/wl-bbbb000000000001/', origin: 'http://127.0.0.1:8000', search: '?server=ws://127.0.0.1:9000&join=OLD1' };
  assert.equal(lobbyBuildUrl(err, 'QZ2W', index, at), 'http://127.0.0.1:8000/b/wl-aaaa000000000002/?server=ws%3A%2F%2F127.0.0.1%3A9000&join=QZ2W');
});

test('no move: another error, a build not kept, the page already there, or no code', () => {
  const at = { pathname: '/b/wl-bbbb000000000001/', origin: 'https://x.example' };
  assert.equal(lobbyBuildUrl('lobby is full', 'QZ2W', index, at), null);
  assert.equal(lobbyBuildUrl("build differs from the lobby's (wl-5333333333333333); everyone", 'QZ2W', index, at), null);
  const there = { pathname: '/b/wl-aaaa000000000002/', origin: 'https://x.example' };
  assert.equal(lobbyBuildUrl("build differs from the lobby's (wl-5111111111111111); everyone", 'QZ2W', index, there), null);
  const thereByName = { pathname: '/b/wl-aaaa000000000002/index.html', origin: 'https://x.example' };
  assert.equal(lobbyBuildUrl("build differs from the lobby's (wl-5111111111111111); everyone", 'QZ2W', index, thereByName), null);
  assert.equal(lobbyBuildUrl("build differs from the lobby's (wl-5111111111111111); everyone", '', index, at), null);
  // a build id is only letters, digits and dashes: anything else in the message is not followed
  assert.equal(lobbyBuildUrl("build differs from the lobby's (../x); everyone", 'QZ2W', index, at), null);
});

// A tab left on an older page of the same simulation id (a rollback commit R after a trial C: one id, other mods) is refused by the
// fight for its mods; it moves to the newest page of its id, which the site serves now
const loc = (pathname, search = '') => ({ origin: 'https://playwotm.com', pathname, search });
const modsRefusal = '[net] stopped: rejected by the server: game configuration differs from the fight\'s: the mods (creations) differ (a:1 vs a:2)';

test('a tab refused for its mods moves to the newest page of its simulation id', () => {
  assert.equal(newerPageUrl(modsRefusal, 'wl-5111111111111111', index, loc('/b/wl-aaaa000000000001/', '?world=1')),
    'https://playwotm.com/b/wl-aaaa000000000002/?world=1');
  const both = modsRefusal.replace('the mods (creations) differ', 'the game settings and the mods (creations) differ');
  assert.equal(newerPageUrl(both, 'wl-5111111111111111', index, loc('/play/b/wl-aaaa000000000001/index.html')),
    'https://playwotm.com/play/b/wl-aaaa000000000002/');
});

test('no move: settings alone, another error, already the newest page, an unknown id, or no index', () => {
  const settings = modsRefusal.replace('the mods (creations) differ', 'the game settings differ');
  const here = loc('/b/wl-aaaa000000000001/');
  assert.equal(newerPageUrl(settings, 'wl-5111111111111111', index, here), null);
  assert.equal(newerPageUrl('[net] stopped: connection lost', 'wl-5111111111111111', index, here), null);
  assert.equal(newerPageUrl(modsRefusal, 'wl-5111111111111111', index, loc('/b/wl-aaaa000000000002/')), null);
  assert.equal(newerPageUrl(modsRefusal, 'wl-5333333333333333', index, here), null);
  assert.equal(newerPageUrl(modsRefusal, 'wl-5111111111111111', null, here), null);
  assert.equal(newerPageUrl(modsRefusal, 'wl-5111111111111111', index, loc('/')), null);   // not a build page (a local site)
});

const memory = () => {
  const kept = new Map();
  return { setItem: (k, v) => kept.set(k, String(v)), getItem: (k) => kept.get(k) ?? null, removeItem: (k) => kept.delete(k) };
};
const worldRefusal = (sim) => `build differs from the world's (${sim}); reload the page for the current wotlane`;

test('the world on another build reloads the page once for that pair of builds, then shows the refusal', () => {
  const tab = memory();
  assert.equal(worldBuildReload(tab, worldRefusal('wl-5222222222222222'), 'wl-5111111111111111'), true);
  // the reloaded page is still the old one (the server moved, the site not yet): no second reload
  assert.equal(worldBuildReload(tab, worldRefusal('wl-5222222222222222'), 'wl-5111111111111111'), false);
  // a later deploy is another pair: one reload for it
  assert.equal(worldBuildReload(tab, worldRefusal('wl-5333333333333333'), 'wl-5111111111111111'), true);
  assert.equal(worldBuildReload(tab, worldRefusal('wl-5333333333333333'), 'wl-5222222222222222'), true);
});

test('only the world\'s build refusal reloads: not a lobby\'s, not another error, not without the page\'s own id or storage', () => {
  const lobby = "build differs from the lobby's (wl-5222222222222222); everyone needs the same wotlane";
  assert.equal(worldBuildReload(memory(), lobby, 'wl-5111111111111111'), false);
  assert.equal(worldBuildReload(memory(), 'world-busy a fight is on (8/8)', 'wl-5111111111111111'), false);
  assert.equal(worldBuildReload(memory(), worldRefusal('wl-5222222222222222'), ''), false);   // no version.json: nothing to compare
  assert.equal(worldBuildReload(memory(), worldRefusal('wl-5111111111111111'), 'wl-5111111111111111'), false);   // same id: no update
  assert.equal(worldBuildReload(null, worldRefusal('wl-5222222222222222'), 'wl-5111111111111111'), false);   // no guard: no reload
  const refusing = { setItem: () => { throw new Error('quota'); }, getItem: () => null, removeItem: () => {} };
  assert.equal(worldBuildReload(refusing, worldRefusal('wl-5222222222222222'), 'wl-5111111111111111'), false);
});

test('the current page is the site root above a build folder, with the page\'s parameters', () => {
  const at = (pathname, search = '') => ({ origin: 'https://playwotm.com', pathname, search });
  assert.equal(currentPageUrl(at('/b/wl-aaaa000000000001/', '?world=1')), 'https://playwotm.com/?world=1');
  assert.equal(currentPageUrl(at('/play/b/wl-aaaa000000000001/index.html')), 'https://playwotm.com/play/');
  assert.equal(currentPageUrl(at('/', '?thin=1')), 'https://playwotm.com/?thin=1');
});

test('the reload guard ends once the page runs another build than the one it reloaded from', () => {
  const tab = memory();
  assert.equal(worldBuildReload(tab, worldRefusal('wl-5222222222222222'), 'wl-5111111111111111'), true);
  settleWorldBuildReload(tab, 'wl-5111111111111111');   // the reload brought the same page back (server first): the guard holds
  assert.equal(worldBuildReload(tab, worldRefusal('wl-5222222222222222'), 'wl-5111111111111111'), false);
  settleWorldBuildReload(tab, 'wl-5222222222222222');   // the update took: this tab runs the new build
  // later in the tab, a page of the old build again (a private lobby's kept build), refused by the world: it reloads once more
  assert.equal(worldBuildReload(tab, worldRefusal('wl-5222222222222222'), 'wl-5111111111111111'), true);
  settleWorldBuildReload(null, 'wl-5222222222222222');   // no storage: nothing to settle, no error
  settleWorldBuildReload(memory(), '');                  // no id of its own: nothing to compare
});

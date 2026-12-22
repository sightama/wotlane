// ABOUTME: Versioned builds (/b/<page id>/, #187): the newest retained build of a simulation id from /b/index.json, and the address a
// ABOUTME: page moves to when a lobby runs another build, so a deploy mid-session doesn't turn its players away. Page module.

const BUILD_ID = /^wl-[0-9a-f]{16}$/;

// the page id (version.json's `page`: its folder under b/) of the newest build in the index (`{builds: [{page, sim, time}]}`, written by
// the deploy) whose simulation id is `sim`, or null
export function buildForSim(index, sim) {
  const builds = Array.isArray(index?.builds) ? index.builds : [];
  const same = builds.filter((b) => b && b.sim === sim && BUILD_ID.test(b.page ?? ''));
  same.sort((a, b) => String(b.time).localeCompare(String(a.time)));
  return same[0]?.page ?? null;
}

// the site's own root above a build's address: /b/<id>/ (or /b/<id>/index.html) is /, /play/b/<id>/ is /play/
export function siteRoot(pathname) {
  return pathname.replace(/\/b\/[^/]+\/(index\.html)?$/, '/');
}

// The server refuses a member of another build with "build differs from the lobby's (<simulation id>)". When the index keeps a build
// with that id, the address of it with the lobby code (`?join=`) and the page's other parameters; null when there is nothing to
// follow, or the page is already there.
export function lobbyBuildUrl(error, code, index, location) {
  const m = /^build differs from the lobby's \((wl-[0-9a-f]{16})\)/.exec(error ?? '');
  if (!m || !code) return null;
  const page = buildForSim(index, m[1]);
  if (!page) return null;
  const root = siteRoot(location.pathname);
  const path = `${root}b/${page}/`;
  if (location.pathname === path || location.pathname === `${path}index.html`) return null;
  const params = new URLSearchParams(location.search ?? '');
  params.set('join', code);
  return `${location.origin}${path}?${params}`;
}

// A page refused by a fight because its mods differ ("game configuration differs ...: the mods (creations) differ"), while the site has
// a newer page of the same simulation id: a tab left open across a deploy that changed only the mods (the big-map trial's rollback
// commit R after C: one id, other mods). The newest page of the id is the one the site serves now, so the tab moves there; null when
// the refusal is for another reason, the page is not a build page, or it is already the newest
export function newerPageUrl(error, sim, index, location) {
  if (!/game configuration differs[^\n]*the mods \(creations\) differ/.test(error ?? '')) return null;
  const here = /\/b\/([^/]+)\/(index\.html)?$/.exec(location.pathname);
  const page = buildForSim(index, sim);
  if (!here || !page || here[1] === page) return null;
  return `${location.origin}${siteRoot(location.pathname)}b/${page}/${location.search ?? ''}`;
}

// The world refuses a page of another build with "build differs from the world's (<simulation id>)": a tab left open across a
// deploy. The page reloads onto the site's current page once for that pair of builds (this page's id, the world's), so a deploy
// whose page is not out yet (the server moved first) shows the refusal on the second try instead of reloading again. `storage`: the
// tab's (sessionStorage); without one that keeps the pair there is no guard, so no reload. True when the page should reload now
const WORLD_RELOAD_KEY = 'wotlane.worldBuildReload';
export function worldBuildReload(storage, error, pageSim) {
  const m = /^build differs from the world's \((wl-[0-9a-f]{16})\)/.exec(error ?? '');
  if (!m || !BUILD_ID.test(pageSim ?? '') || m[1] === pageSim || !storage) return false;
  const pair = `${pageSim}>${m[1]}`;
  try {
    if (storage.getItem(WORLD_RELOAD_KEY) === pair) return false;
    storage.setItem(WORLD_RELOAD_KEY, pair);
    return storage.getItem(WORLD_RELOAD_KEY) === pair;
  } catch {
    return false;
  }
}

// the address of the page the site serves now: its root above a build folder (/b/<id>/), with this page's parameters
export function currentPageUrl(location) {
  return `${location.origin}${siteRoot(location.pathname)}${location.search ?? ''}`;
}

// The reload guard ends once the page runs another build than the one it reloaded from (the update took): a later refusal in this tab,
// from a page of the old build again (a private lobby's kept build), reloads once more. A page of the same build (the server moved, the
// site not yet) keeps it, so the refusal stays on screen. Called whenever the page reads its own id (front.js buildId)
export function settleWorldBuildReload(storage, pageSim) {
  if (!storage || !BUILD_ID.test(pageSim ?? '')) return;
  try {
    const pair = storage.getItem(WORLD_RELOAD_KEY);
    if (pair && pair.split('>')[0] !== pageSim) storage.removeItem(WORLD_RELOAD_KEY);
  } catch { /* storage refused: no guard was kept either */ }
}

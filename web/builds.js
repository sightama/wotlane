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

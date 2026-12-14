// ABOUTME: The game's environment as the page builds it: fixed values, a short allowlist of test switches from the page address, the
// ABOUTME: match's environment and the build id. The fixed values always win, so a link someone sends can't repoint the game.
'use strict';

// harmless switches for tests and direct matches (?WOTM_MATCH=5,1,9&WOTM_AIVSAI=1); nothing that names a file, a server or a cheat.
// WOTM_VBLANK_SPIN=0 and WOTM_PRESENT_PHASE=0 are pacing and presentation only (the vblank timer thread sleeps instead of spinning; the
// grid keeps its phase against the display), so they can differ between the players of a match; so are WOTM_GPUDUST=1,
// WOTM_DUSTCHECK=1 (the composite dust texture drawn on the GPU, and checked against the CPU raster), WOTM_GPUMESH (skinning and
// vertex lighting in a vertex shader), WOTM_GPUSIL and WOTM_SILCHECK=1 (shadow silhouettes on the GPU, and checked against the CPU
// raster), WOTM_GPUFLARE=1 and WOTM_INSTPART=0 (GPU depth-texture lens flares opt-in, and instanced particle draws), drawing only.
// WOTM_ROLLBACK and WOTM_ROLLBACK_WINDOW turn on the rollback netcode for this player (docs/ONLINE.md "Rollback"): timing only, so PCs
// with and without it play together
const FROM_ADDRESS = ['WOTM_MATCH', 'WOTM_AIVSAI', 'PS2X_STATS', 'WOTM_MAPEDIT', 'WOTM_VBLANK_SPIN', 'WOTM_PRESENT_PHASE', 'WOTM_GPUDUST',
                      'WOTM_DUSTCHECK', 'WOTM_GPUMESH', 'WOTM_GPUSIL', 'WOTM_SILCHECK', 'WOTM_GPUFLARE', 'WOTM_INSTPART',
                      'WOTM_ROLLBACK', 'WOTM_ROLLBACK_WINDOW'];

// The page draws on the GPU what the native renderer otherwise computes on the page's main thread: the vertex math (WOTM_GPUMESH),
// the composite dust texture (WOTM_GPUDUST) and the shadow silhouettes (WOTM_GPUSIL). Drawing only; each one can be turned off from
// the address with =0 (docs/investigacoes/2026-12-02/gpu-render/README.md has the measurements). A browser that draws WebGL in software
// (no GPU acceleration: diag.js readSoftwareGl) would run these shaders on the CPU, slower than the native path: they stay off there,
// unless the address turns one on (=1)
const DRAWING_DEFAULTS = { WOTM_GPUMESH: '1', WOTM_GPUDUST: '1', WOTM_GPUSIL: '1' };
const SOFTWARE_GL_DRAWING = { WOTM_GPUMESH: '0', WOTM_GPUDUST: '0', WOTM_GPUSIL: '0' };

// `searchParams`: the address's URLSearchParams; `fixed`: values nothing may override; `matchEnv`: what an online match adds (or
// null); `build`: the build id, the only source of WOTM_BUILDID; `softwareGl`: diag.js readSoftwareGl (1: WebGL in software)
function pageEnv(searchParams, fixed, matchEnv, build, { softwareGl } = {}) {
  const env = { ...(softwareGl === 1 ? SOFTWARE_GL_DRAWING : DRAWING_DEFAULTS) };
  for (const key of FROM_ADDRESS)
    if (searchParams.has(key)) env[key] = searchParams.get(key);
  Object.assign(env, matchEnv || {});
  delete env.WOTM_BUILDID;
  if (build) env.WOTM_BUILDID = build;
  return { ...env, ...fixed };
}

// the lobby an invite link (/?join=CODE) names: the server's 4-character code (native/net/wotm_net_proto.hpp kCodeLetters), or '' when
// the address has none or something else; it only prefills the front panel, never the game's environment
function inviteCode(searchParams) {
  const code = (searchParams.get('join') || '').toUpperCase();
  return /^[A-HJ-NP-Z2-9]{4}$/.test(code) ? code : '';
}

if (typeof module !== 'undefined' && module.exports) module.exports = { pageEnv, FROM_ADDRESS, inviteCode };
else Object.assign(globalThis, { pageEnv, inviteCode });

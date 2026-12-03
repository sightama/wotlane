# Graphics gaps: browser lens flares and instanced particles (Limitation 4.3)

## Problem

1. **Lens flares disabled in the browser:** `web/boot.js` pinned `WOTM_NOFLARE=1` because `Particles::drawFlares` tested 4x4 / 2x2 occlusion by reading the depth buffer back to the CPU (`glReadPixels` / `AsyncDepth` PBOs), which WebGL2 does not support and which stalls GPU pipelines.
2. **Particles on rlgl immediate mode:** `Particles::draw` (`drawSystem`, `drawSynth`) and `Scene::drawSprites` emitted every particle vertex via `rlBegin`/`rlColor4ub`/`rlTexCoord2f`/`rlVertex3f`/`rlEnd`, re-running per-particle VU helpers twice (`dustTrailVu`, `wakeVu`, `striteTriangle`), flushing on every system and every alternating `FX_TEXSPRITE` texture frame.

Both changes are strictly presentation-only (added to `PRESENTATION` in `tools/build_id.py`).

## Design

### (a) GPU depth-texture lens flares (`native/wotm_flare_gpu.hpp`)

- Blits the active view's depth attachment on the GPU (`glBlitFramebuffer(..., GL_DEPTH_BUFFER_BIT, GL_NEAREST)`) into a single-sample depth texture whose internal format matches the source FBO (`GL_DEPTH_COMPONENT16`, `GL_DEPTH_COMPONENT24`, `GL_DEPTH_COMPONENT32F`, `GL_DEPTH24_STENCIL8`, or `GL_DEPTH32F_STENCIL8`). The source renderbuffer format is queried once per FBO and cached, and the known draw FBO (`fullDepthFbo` / `depthFbo`) is passed directly so the hot path issues zero `glGet*` calls per frame (avoiding synchronous GPU-process IPC stalls in Firefox and Chrome WebGL2).
- **Pass 1 (occlusion, `128x1` RGBA8):** one fragment per active flare samples the depth texture at the exact 16 (infinity light) or 4 (local light) GS pixel taps using `texelFetch`, compares against the CPU double-precision converted depth threshold `dThr`, reads any previous frame count for debounced IDs (`0 < id < 0x7FF`), and packs `(cnt, sumC, sumR, debouncedNum)` into exact bytes `0..255`.
- **Pass 2 (debounce update, `2048x1` RGBA8):** runs only when at least one flare has `0 < id < 0x7FF`, copying `cnt` from `occTex` into `debTex` at texel `(id, 0)`.
- **Pass 3 (instanced flare sprites):** one instanced draw per active sprite layer (`k = 0..17`), reading `(cnt, sumC, sumR, num)` from `occTex` in the vertex shader, computing the exact centroid shift, `ftoi4` quad bounds, and GS truncated additive modulation (`as * 128 > alphaRef`).
- Enabled by default in WebGL2 (`__EMSCRIPTEN__`, removing `WOTM_NOFLARE: '1'` from `web/boot.js`) and selectable on desktop via `WOTM_GPUFLARE=1`.

### (b) Instanced and batched particles (`native/wotm_part_gpu.hpp`)

- Replaces rlgl immediate mode in `Particles::draw` and `Scene::drawSprites` with two GPU paths sharing one GS-accurate fragment shader:
  - **Instanced quads (`PartInst`, 40 bytes/instance):** covers `FX_SPRITE`, `FX_TEXSPRITE`, `FX_DUSTTRAIL`, `FX_KITE`, `FX_PEDS`, `FX_SPRINE`, `SynthSystem`, and rotated debris (`Scene::drawSprites`), expanding unit quad corners and rotation on the GPU.
  - **Batched VBO (`PartVert`, 24 bytes/vertex):** covers non-billboard geometry (`FX_STRITE`, `FX_WAKE`, `FX_STRIPE`, `FX_SWEEPTRAIL`, `FX_ARC`, `FX_ARC2`, `FX_CHAIN`, `FX_LINE`).
- Eliminates duplicate per-particle `dustTrailVu`, `wakeVu`, and `striteTriangle` evaluations, uploads all instances and vertices in at most two orphaned stream uploads per flush, coalesces matching consecutive draw states, and groups commutative additive `FX_TEXSPRITE` frames by texture.
- Enabled by default on both browser and desktop (`WOTM_INSTPART=0` restores rlgl immediate mode for A/B checks).

## Verification

### Determinism and unit tests

- Simulation ID before and after: `wl-b112dc8b18087d1a` on `origin/wip/browser` `99b81f73` (unchanged, verified by `python3 tools/build_id.py` and `python3 tools/test_build_id.py`, 17/17 tests pass).
- State hash comparison (`WOTM_STATEHASH`, `WOTM_FIXEDSTEP=1 WOTM_SEED=7 WOTM_MATCH=3,1,1 WOTM_AIVSAI=1`): `WOTM_NOFLARE=1 WOTM_INSTPART=0` vs `WOTM_GPUFLARE=1 WOTM_INSTPART=1` matched byte-for-byte across all **3,053 frames** (0 differences).
- Native unit tests (`native/tests/wotm_native_test`): **39,941 checks, 0 failures** (covers `depthThreshold` vs CPU `refGsZ` sweep, all WebGL2/GL3 depth texture formats, `prepareEntry` bounds/direction/layer cutoffs, `PartInst` billboard and rotated debris expansion, `Batch` coalescing/ordering, and GLSL 330 to ES 3.00 conversion).
- Web unit tests (`node --test web/pageenv.test.mjs`): **15/15 pass**.
- Doc and env checks (`python3 tools/wotm_env.py`, `python3 tools/doclint.py`): **244/244 env vars documented, 0 lint errors**.

### Pixel comparison against native

Measured hidden and muted on macOS (`WOTM_BACKGROUND=2 WOTM_MUTE=1 WOTM_MSAA=0`, 1280x720) comparing CPU vs GPU in the exact same view:

| Check | Scene | Views checked | Exact / <= 2 levels | Worst outlier |
|---|---|---:|---:|---|
| `WOTM_FLARECHECK=15` (GPU depth texture vs CPU `glReadPixels`) | 8-monster METRO (`3,1,2,4,5,7,8,9,1`) | 84 | **83 / 84** views at 0 levels diff | 1 view at single float32 depth-threshold boundary (155 levels on a 41 px flare) |
| `WOTM_FLARECHECK=10` | 1v1 CENTRAL (`1,1,9`) | 65 | **65 / 65** views at 0 levels diff (incl. 58,509 px sun flare) | 0 |
| `WOTM_PARTCHECK=15` (instanced/batched vs rlgl immediate mode, frozen tex cache) | 8-monster METRO (`3,1,2,4,5,7,8,9,1`) | 151 | **81 / 151** views with 0 px > 2 | Max **13 px > 2** out of 921,600 (0.0014%, subpixel quad-edge rounding) |

Visual verification in headless Chrome and Firefox confirmed lens flares (building sign glows, green/red flares, eye lights) and all instanced particle types (pedestrians, smoke, explosions, trails, debris) render cleanly with **0 WebGL or console errors**.

## Performance: interleaved A/B before vs after

All timing runs executed under `heavy-run --exclusive` on an 8-monster METRO fight (`WOTM_MATCH=3,1,2,4,5,7,8,9,1`, `WOTM_FIXEDSTEP=1`, `WOTM_SEED=7`, `WOTM_AIVSAI=1`, 1280x720, muted, 3 interleaved rounds per browser/native).

Variants:
- `before`: previous browser state (`WOTM_NOFLARE=1, WOTM_INSTPART=0`; on native: `WOTM_GPUFLARE=0, WOTM_INSTPART=0`).
- `instpart`: instanced particles only (`WOTM_NOFLARE=1, WOTM_INSTPART=1`; on native: `WOTM_GPUFLARE=0, WOTM_INSTPART=1`).
- `after`: new default (`WOTM_NOFLARE=0, WOTM_INSTPART=1`; on native: `WOTM_GPUFLARE=1, WOTM_INSTPART=1`).

### Headless Chrome (real GPU, 1280x720, 3 interleaved rounds)

| Variant | Median ms/present | Median ms/redraw | Median FPS | Rounds (ms/present) | Console errors |
|---|---:|---:|---:|---|---:|
| `before` | 7.69 ms | 8.95 ms | 58.6 | 7.73, 7.69, 7.59 | 0 |
| `instpart` | 7.14 ms (-7.2%) | 8.53 ms (-4.7%) | 59.4 | 7.18, 7.11, 7.14 | 0 |
| `after` | **7.13 ms (-7.3%)** | **8.53 ms (-4.7%)** | **59.2** | 7.12, 7.14, 7.13 | 0 |

GPU lens flares added ~0.00 ms CPU time per frame in Chrome while instanced particles saved 0.56 ms/present (-0.42 ms/redraw).

### Headless Firefox (1280x720, 3 interleaved rounds)

| Variant | Median ms/present | Median ms/redraw | Median FPS | Rounds (ms/present) | Console errors |
|---|---:|---:|---:|---|---:|
| `before` | 5.07 ms | 9.90 ms | 91.1 | 5.10, 5.06, 5.07 | 0 |
| `instpart` | 4.04 ms (-20.3%) | 7.76 ms (-21.6%) | 119.9 | 4.04, 4.04, 4.04 | 0 |
| `after` | **4.28 ms (-15.6%)** | **8.21 ms (-17.1%)** | **119.9 (+31.6%)** | 4.34, 4.27, 4.28 | 0 |

Note: an initial prototype that queried `glGetIntegerv` / `glGetFramebufferAttachmentParameteriv` / `glGetRenderbufferParameteriv` per frame stalled Firefox at 25.44 ms/redraw due to synchronous GPU-process IPC. Passing the known FBO and caching the depth format once per FBO reduced GPU lens flare overhead in Firefox to +0.24 ms/present while holding locked 120 FPS.

### Native macOS (`WOTM_DRAWSTATS=1`, `WOTM_BACKGROUND=2 WOTM_MUTE=1`, 3 interleaved rounds)

| Variant | `sprites` (debris) ms/view | `particles` (`Fx` + flares) ms/view (median / range) |
|---|---:|---|
| `before` (`WOTM_GPUFLARE=0, WOTM_INSTPART=0`) | 0.24 ms (0.08 to 0.35) | **5.12 ms** (4.06 to 13.23) |
| `instpart` (`WOTM_GPUFLARE=0, WOTM_INSTPART=1`) | 0.12 ms (0.08 to 0.19) | **1.13 ms** (0.79 to 2.15) |
| `after` (`WOTM_GPUFLARE=1, WOTM_INSTPART=1`) | **0.12 ms** (0.08 to 0.19) | **0.89 ms** (0.76 to 0.99) |

## Pull requests

- Pending PR on branch `sightama/wotlane-graphics-gaps` (to be updated upon merge).

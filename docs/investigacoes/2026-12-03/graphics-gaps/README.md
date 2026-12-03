# Graphics gaps: browser lens flares and instanced particles (Limitation 4.3)

## Problem

1. **Lens flares disabled in the browser:** `web/boot.js` pinned `WOTM_NOFLARE=1` because `Particles::drawFlares` tested 4x4 / 2x2 occlusion by reading the depth buffer back to the CPU (`glReadPixels` / `AsyncDepth` PBOs), which WebGL2 does not support and which stalls GPU pipelines.
2. **Particles on rlgl immediate mode:** `Particles::draw` (`drawSystem`, `drawSynth`) and `Scene::drawSprites` emitted every particle vertex via `rlBegin`/`rlColor4ub`/`rlTexCoord2f`/`rlVertex3f`/`rlEnd`, re-running per-particle VU helpers twice (`dustTrailVu`, `wakeVu`, `striteTriangle`), flushing on every system and every alternating `FX_TEXSPRITE` texture frame.

Both changes are strictly presentation-only (added to `PRESENTATION` in `tools/build_id.py`).

## Design

### (a) GPU depth-texture lens flares (`native/wotm_flare_gpu.hpp`)

- Blits the active view's depth attachment directly on the GPU (`glBlitFramebuffer(..., GL_DEPTH_BUFFER_BIT, GL_NEAREST)`) into a single-sample depth texture whose internal format matches the source FBO (`GL_DEPTH_COMPONENT16`, `GL_DEPTH_COMPONENT24`, `GL_DEPTH_COMPONENT32`, `GL_DEPTH_COMPONENT32F`, `GL_DEPTH24_STENCIL8`, or `GL_DEPTH32F_STENCIL8`, querying `GL_RENDERBUFFER_DEPTH_SIZE` once if unsized `GL_DEPTH_COMPONENT`).
- The source renderbuffer format is queried once per FBO and cached, and the known draw FBO (`fullDepthFbo` / `depthFbo`) is passed directly for both non-MSAA and MSAA views (resolving multisample `GL_DEPTH_COMPONENT24` directly into the matching single-sample depth texture in one blit). The hot path issues zero `glGet*` calls per frame, avoiding synchronous GPU-process IPC stalls in Firefox and Chrome WebGL2.
- **Pass 1 (occlusion, `128x1` RGBA8):** one fragment per active flare samples the depth texture at the exact 16 (infinity light) or 4 (local light) GS pixel taps using `texelFetch`, compares against the CPU double-precision converted depth threshold `dThr`, reads any previous frame count for debounced IDs (`0 < id < 0x7FF`), and packs `(cnt, sumC, sumR, debouncedNum)` into exact bytes `0..255`.
- **Pass 2 (debounce update, `2048x1` RGBA8):** runs only when at least one flare has `0 < id < 0x7FF`, copying `cnt` from `occTex` into `debTex` at texel `(id, 0)`.
- **Pass 3 (instanced flare sprites):** one instanced draw per active sprite layer (`k = 0..17`), reading `(cnt, sumC, sumR, num)` from `occTex` in the vertex shader, computing the exact centroid shift, `ftoi4` quad bounds, and GS truncated additive modulation (`as * 128 > alphaRef`). Flare lists larger than 128 entries are processed in chunks of 128 (no silent truncation).
- **Default and fallback policy (`flaregpu::resolveDrawPolicy`):**
  - **Browser (`__EMSCRIPTEN__`):** OFF by default for now, opt-in via `?WOTM_GPUFLARE=1` (`web/pageenv.js`). Never falls back to CPU `glReadPixels(GL_DEPTH_COMPONENT)` if GPU init or depth FBO setup fails (skips flares cleanly instead of emitting `GL_INVALID_ENUM`). A Settings toggle and default-on wait for real-browser (Chrome/Firefox/Brave + phone) A/B evidence in a follow-up.
  - **Desktop:** CPU readback remains the default; `WOTM_GPUFLARE=1` opts in and falls back to CPU readback if GPU init (`ready()`) or FBO setup returns `false`.

### (b) Instanced and batched particles (`native/wotm_part_gpu.hpp`)

- Replaces rlgl immediate mode in `Particles::draw` and `Scene::drawSprites` with two GPU paths sharing one GS-accurate fragment shader:
  - **Instanced quads (`PartInst`, 40 bytes/instance):** covers `FX_SPRITE`, `FX_TEXSPRITE`, `FX_DUSTTRAIL`, `FX_KITE`, `FX_PEDS`, `FX_SPRINE`, `SynthSystem`, and rotated debris (`Scene::drawSprites`), expanding unit quad corners and rotation on the GPU.
  - **Batched VBO (`PartVert`, 24 bytes/vertex):** covers non-billboard geometry (`FX_STRITE`, `FX_WAKE`, `FX_STRIPE`, `FX_SWEEPTRAIL`, `FX_ARC`, `FX_ARC2`, `FX_CHAIN`, `FX_LINE`).
- Eliminates duplicate per-particle `dustTrailVu`, `wakeVu`, and `striteTriangle` evaluations, uploads all instances and vertices in at most two orphaned stream uploads per flush, coalesces matching consecutive draw states, and groups commutative additive `FX_TEXSPRITE` frames by texture.
- Enabled by default on both browser and desktop (`?WOTM_INSTPART=0` restores rlgl immediate mode for A/B checks).

## Verification

### Determinism and unit tests

- Simulation ID before and after: `wl-b112dc8b18087d1a` on `origin/wip/browser` `99b81f73` (unchanged, verified by `python3 tools/build_id.py` and `python3 tools/test_build_id.py`, 17/17 tests pass).
- State hash comparison (`WOTM_STATEHASH`, `WOTM_FIXEDSTEP=1 WOTM_SEED=7 WOTM_MATCH=3,1,1 WOTM_AIVSAI=1`): `WOTM_NOFLARE=1 WOTM_INSTPART=0` vs `WOTM_GPUFLARE=1 WOTM_INSTPART=1` matched byte-for-byte across all **3,053 frames** (0 differences).
- Native unit tests (`native/tests/wotm_native_test`): **39,977 checks, 0 failures** (covers `depthThreshold` vs CPU `refGsZ` sweep, all WebGL2/GL3 depth formats including `D32` and unsized `GL_DEPTH_COMPONENT` bit depths, `resolveDrawPolicy` browser default-off and no-CPU-fallback guarantee, unbounded flare chunking, `prepareEntry` bounds/direction/layer cutoffs, `PartInst` billboard and rotated debris expansion, `Batch` coalescing/ordering, and GLSL 330 to ES 3.00 structure and uniform/varying interface checks).
- Web unit tests (`node --test web/pageenv.test.mjs`): **15/15 pass** (allows `WOTM_GPUFLARE` and `WOTM_INSTPART` from the address, including in online matches).
- Doc and env checks (`python3 tools/wotm_env.py`, `python3 tools/doclint.py`): **244/244 env vars documented, 0 lint errors**.

### Pixel comparison against native

Measured hidden and muted on macOS (`WOTM_BACKGROUND=2 WOTM_MUTE=1`, 1280x720) comparing CPU vs GPU in the exact same view:

| Check | Scene | MSAA | Views checked | Exact / <= 2 levels | Worst outlier |
|---|---|---:|---:|---:|---|
| `WOTM_FLARECHECK=15` (GPU depth texture vs CPU `glReadPixels`) | 8-monster METRO (`3,1,2,4,5,7,8,9,1`) | 0 | 74 | **74 / 74** views at 0 levels diff | 0 |
| `WOTM_FLARECHECK=15` (direct MSAA depth resolve vs `wotm_msaa` `dfbo`) | 8-monster METRO (`3,1,2,4,5,7,8,9,1`) | 4 | 78 | **78 / 78** views at 0 levels diff | 0 |
| `WOTM_FLARECHECK=10` | 1v1 CENTRAL (`1,1,9`) | 0 | 65 | **65 / 65** views at 0 levels diff (incl. 58,509 px sun flare) | 0 |
| `WOTM_PARTCHECK=15` (instanced/batched vs rlgl immediate mode, frozen tex cache) | 8-monster METRO (`3,1,2,4,5,7,8,9,1`) | 0 | 183 | **89 / 183** views with 0 px > 2 | 405 px > 2 across 168.6M pixels (0.00024%), max 24 px/view (isolated 1-px rasterization boundary / `FX_LINE` / `FX_STRITE` rounding) |

Visual screenshot verification in headless Chrome and Firefox confirmed lens flares (building sign glows, green/red flares, eye lights) and all instanced particle types render cleanly at both MSAA=0 and MSAA=4 with **0 WebGL or console errors**.

## Performance: interleaved A/B before vs after

All timing runs executed under `heavy-run --exclusive` on a single Mac (Apple M1 Max, headless muted browsers, 8-monster METRO `WOTM_MATCH=3,1,2,4,5,7,8,9,1`, `WOTM_FIXEDSTEP=1`, `WOTM_SEED=7`, `WOTM_AIVSAI=1`, 1280x720, 10 s warmup + 12 s measure, 3 interleaved rounds). Benchmark script and raw JSON logs committed in this folder:

- Harness: [`bench.mjs`](bench.mjs)
- Raw logs: [`ab_chrome_8m.json`](ab_chrome_8m.json), [`ab_firefox_8m.json`](ab_firefox_8m.json), [`ab_chrome_msaa4_8m.json`](ab_chrome_msaa4_8m.json), [`ab_firefox_msaa4_8m.json`](ab_firefox_msaa4_8m.json)

Variants:
- `before`: previous browser state (`WOTM_GPUFLARE=0, WOTM_INSTPART=0`).
- `default`: new default (`WOTM_GPUFLARE=0, WOTM_INSTPART=1`; instanced particles ON, browser flares OFF).
- `gpuflare`: opt-in GPU flares + instanced particles (`WOTM_GPUFLARE=1, WOTM_INSTPART=1`).

### Headless Chrome, MSAA=0 (`ab_chrome_8m.json`)

| Variant | Median ms/present | Median ms/redraw | Median FPS | Rounds (ms/present) | Console errors |
|---|---:|---:|---:|---|---:|
| `before` | 7.78 ms | 8.88 ms | 58.3 | 7.80, 7.78, 7.65 | 0 |
| `default` | **7.32 ms (-5.9%)** | **8.64 ms (-2.7%)** | **58.6** | 7.32, 7.08, 7.33 | 0 |
| `gpuflare` | **7.26 ms (-6.7%)** | **8.59 ms (-3.3%)** | **58.6** | 7.27, 7.26, 7.14 | 0 |

### Headless Firefox, MSAA=0 (`ab_firefox_8m.json`)

| Variant | Median ms/present | Median ms/redraw | Median FPS | Rounds (ms/present) | Console errors |
|---|---:|---:|---:|---|---:|
| `before` | 5.05 ms | 10.03 ms | 92.7 | 5.05, 5.01, 5.31 | 0 |
| `default` | **4.09 ms (-19.0%)** | **7.82 ms (-22.0%)** | **119.7 (+29.1%)** | 4.09, 4.09, 4.07 | 0 |
| `gpuflare` | **4.32 ms (-14.5%)** | **8.30 ms (-17.2%)** | **119.7 (+29.1%)** | 4.32, 4.60, 4.26 | 0 |

### Headless Chrome, MSAA=4 (`ab_chrome_msaa4_8m.json`)

| Variant | Median ms/present | Median ms/redraw | Median FPS | Rounds (ms/present) | Console errors |
|---|---:|---:|---:|---|---:|
| `before` | 7.75 ms | 9.09 ms | 58.9 | 7.56, 7.75, 7.87 | 0 |
| `default` | **7.20 ms (-7.1%)** | **8.60 ms (-5.4%)** | **59.2** | 7.19, 7.33, 7.20 | 0 |
| `gpuflare` | **7.21 ms (-7.0%)** | **8.63 ms (-5.1%)** | **59.1** | 7.21, 7.28, 7.15 | 0 |

### Headless Firefox, MSAA=4 (`ab_firefox_msaa4_8m.json`)

| Variant | Median ms/present | Median ms/redraw | Median FPS | Rounds (ms/present) | Console errors |
|---|---:|---:|---:|---|---:|
| `before` | 5.34 ms | 9.62 ms | 87.6 | 5.97, 5.27, 5.34 | 0 |
| `default` | **4.05 ms (-24.2%)** | **7.78 ms (-19.1%)** | **119.9 (+36.9%)** | 4.37, 4.05, 4.05 | 0 |
| `gpuflare` | **4.15 ms (-22.3%)** | **9.86 ms** | **119.7 (+36.6%)** | 4.06, 4.31, 4.15 | 0 |

Note: removing per-frame `glGetIntegerv(READ_FRAMEBUFFER_BINDING)` and blitting multisample `GL_DEPTH_COMPONENT24` directly into `depthTex_` kept MSAA=4 GPU lens flare cost to +0.01 ms/present in Chrome and +0.10 ms/present in Firefox while holding locked 120 FPS in Firefox.

### Native macOS (`WOTM_DRAWSTATS=1`, `WOTM_BACKGROUND=2 WOTM_MUTE=1`, 3 interleaved rounds)

| Variant | `sprites` (debris) ms/view | `particles` (`Fx` + flares) ms/view (median / range) |
|---|---:|---|
| `before` (`WOTM_GPUFLARE=0, WOTM_INSTPART=0`) | 0.24 ms (0.08 to 0.35) | **5.12 ms** (4.06 to 13.23) |
| `instpart` (`WOTM_GPUFLARE=0, WOTM_INSTPART=1`) | 0.12 ms (0.08 to 0.19) | **1.13 ms** (0.79 to 2.15) |
| `gpuflare` (`WOTM_GPUFLARE=1, WOTM_INSTPART=1`) | **0.12 ms** (0.08 to 0.19) | **0.89 ms** (0.76 to 0.99) |

## Pull requests

- PR #267 (`https://github.com/sightama/wotlane/pull/267`) on branch `sightama/wotlane-graphics-gaps` (targeting `wip/browser`).

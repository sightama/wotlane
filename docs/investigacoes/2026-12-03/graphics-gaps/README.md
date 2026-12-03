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

- Simulation ID before and after: `wl-ec5f35c7239f064a` on `origin/wip/browser` `d5012d23` (unchanged, verified by `python3 tools/build_id.py` and `python3 tools/test_build_id.py`, 17/17 tests pass).
- State hash comparison (`WOTM_STATEHASH`, `WOTM_FIXEDSTEP=1 WOTM_SEED=7 WOTM_MATCH=3,1,1 WOTM_AIVSAI=1`): `WOTM_NOFLARE=1 WOTM_INSTPART=0` vs `WOTM_GPUFLARE=1 WOTM_INSTPART=1` matched byte-for-byte across all **3,053 frames** (0 differences).
- Native unit tests (`native/tests/wotm_native_test`): **40,053 checks, 0 failures** (covers `depthThreshold` vs CPU `refGsZ` sweep, all WebGL2/GL3 depth formats including `D32` and unsized `GL_DEPTH_COMPONENT` bit depths, `resolveDrawPolicy` browser default-off and no-CPU-fallback guarantee, unbounded flare chunking, `prepareEntry` bounds/direction/layer cutoffs, `PartInst` billboard and rotated debris expansion, `Batch` coalescing/ordering, and GLSL 330 to ES 3.00 structure and uniform/varying interface checks).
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

Browser timing runs executed under plain `heavy-run` (one slot, shared Mac, Apple M1 Max, headless muted browsers, 8-monster METRO `WOTM_MATCH=3,1,2,4,5,7,8,9,1`, `WOTM_FIXEDSTEP=1`, `WOTM_SEED=7`, `WOTM_AIVSAI=1`, 1280x720, 10 s warmup + 12 s measure, 3 interleaved rounds). Variant switches pass strictly via the page URL (`pageenv.js`), and `bench.mjs` asserts that every `gpuflare` run logs `[flare] gpu active (...)` while every `before` and `default` run logs none (and no stale `[flare] missing GL 3.2 functions` line appears under `__EMSCRIPTEN__`). Benchmark script and raw JSON logs committed in this folder:

- Harness: [`bench.mjs`](bench.mjs)
- Raw logs: [`ab_chrome_8m.json`](ab_chrome_8m.json), [`ab_firefox_8m.json`](ab_firefox_8m.json), [`ab_chrome_msaa4_8m.json`](ab_chrome_msaa4_8m.json), [`ab_firefox_msaa4_8m.json`](ab_firefox_msaa4_8m.json)

Variants:
- `before`: previous browser state (`?WOTM_INSTPART=0`; instanced particles OFF, browser flares OFF).
- `default`: untouched default browser URL (no query switches; instanced particles ON, browser flares OFF).
- `gpuflare`: opt-in GPU flares + instanced particles (`?WOTM_GPUFLARE=1`).

Note on metrics: `ms/present` (`workMs / frames` from `window.wotmFrames`) is sampled at exact start/end timestamps. `ms/redraw` divides exact `workMs` by the coarse 300-frame `[native] frame <n> redraws=<r>` log delta (~5 s cadence over a 12 s window), so `ms/redraw` fluctuates by +/- 20% depending on whether a round straddles 2 or 3 status lines (e.g., an earlier exclusive Firefox MSAA=4 run showed 9.86 ms/redraw vs 7.78 ms/redraw when `gpuflare` caught 50.1 redraws/s vs `default`'s 62.5 redraws/s; in the verified rerun below `default` was 10.34 vs `gpuflare` 9.96 ms/redraw). Real-browser (Chrome/Firefox/Brave + phone) A/B runs remain a follow-up before enabling browser flares by default.

### Headless Chrome, MSAA=0 (`ab_chrome_8m.json`)

| Variant | Median ms/present | Median ms/redraw | Median FPS | Rounds (ms/present) | `[flare] gpu` marker | Console errors |
|---|---:|---:|---:|---|---:|---:|
| `before` | 7.84 ms | 8.96 ms | 58.7 | 7.51, 7.84, 8.36 | 0 / 3 | 0 |
| `default` | **7.62 ms (-2.8%)** | 8.97 ms | 58.3 | 7.07, 7.62, 7.72 | 0 / 3 | 0 |
| `gpuflare` | **7.47 ms (-4.7%)** | 8.79 ms | 58.7 | 7.47, 7.44, 7.48 | **3 / 3** | 0 |

### Headless Firefox, MSAA=0 (`ab_firefox_8m.json`)

| Variant | Median ms/present | Median ms/redraw | Median FPS | Rounds (ms/present) | `[flare] gpu` marker | Console errors |
|---|---:|---:|---:|---|---:|---:|
| `before` | 5.88 ms | 7.22 ms | 81.5 | 7.16, 5.33, 5.88 | 0 / 3 | 0 |
| `default` | **4.46 ms (-24.1%)** | 10.06 ms | **116.0 (+42.3%)** | 4.46, 4.27, 4.66 | 0 / 3 | 0 |
| `gpuflare` | **4.55 ms (-22.6%)** | 8.50 ms | **119.1 (+46.1%)** | 4.40, 5.02, 4.55 | **3 / 3** | 0 |

### Headless Chrome, MSAA=4 (`ab_chrome_msaa4_8m.json`)

| Variant | Median ms/present | Median ms/redraw | Median FPS | Rounds (ms/present) | `[flare] gpu` marker | Console errors |
|---|---:|---:|---:|---|---:|---:|
| `before` | 8.13 ms | 9.16 ms | 58.2 | 8.10, 8.27, 8.13 | 0 / 3 | 0 |
| `default` | **7.56 ms (-7.0%)** | 8.89 ms | 58.6 | 7.53, 8.02, 7.56 | 0 / 3 | 0 |
| `gpuflare` | **7.64 ms (-6.0%)** | 9.00 ms | 58.6 | 7.65, 7.64, 7.64 | **3 / 3** | 0 |

### Headless Firefox, MSAA=4 (`ab_firefox_msaa4_8m.json`)

| Variant | Median ms/present | Median ms/redraw | Median FPS | Rounds (ms/present) | `[flare] gpu` marker | Console errors |
|---|---:|---:|---:|---|---:|---:|
| `before` | 6.26 ms | 9.60 ms | 77.4 | 5.36, 6.53, 6.26 | 0 / 3 | 0 |
| `default` | **4.50 ms (-28.1%)** | 10.34 ms | **118.9 (+53.6%)** | 4.12, 4.50, 4.54 | 0 / 3 | 0 |
| `gpuflare` | **4.46 ms (-28.8%)** | 9.96 ms | **119.3 (+54.1%)** | 4.19, 5.23, 4.46 | **3 / 3** | 0 |

In every `gpuflare` run at both MSAA=0 and MSAA=4, the game logged `[flare] gpu active (1280x720 fmt 0x81a6 msaa=0|1 entries=1)` with 0 console errors and 0 WebGL errors, confirming direct multisample `GL_DEPTH_COMPONENT24` resolve into `depthTex_` with zero per-frame `glGet*` calls.

### Native macOS (`WOTM_DRAWSTATS=1`, `WOTM_BACKGROUND=2 WOTM_MUTE=1`, 3 interleaved rounds)

| Variant | `sprites` (debris) ms/view | `particles` (`Fx` + flares) ms/view (median / range) |
|---|---:|---|
| `before` (`WOTM_GPUFLARE=0, WOTM_INSTPART=0`) | 0.24 ms (0.08 to 0.35) | **5.12 ms** (4.06 to 13.23) |
| `instpart` (`WOTM_GPUFLARE=0, WOTM_INSTPART=1`) | 0.12 ms (0.08 to 0.19) | **1.13 ms** (0.79 to 2.15) |
| `gpuflare` (`WOTM_GPUFLARE=1, WOTM_INSTPART=1`) | **0.12 ms** (0.08 to 0.19) | **0.89 ms** (0.76 to 0.99) |

## Pull requests

- PR #267 (`https://github.com/sightama/wotlane/pull/267`) on branch `sightama/wotlane-graphics-gaps` (targeting `wip/browser`).

# The page's drawing on a phone profile: where it goes and the first fix (2026-12-07 and 08)

The question: where does the page's drawing go on a phone, and what is the biggest cost to cut? Measured with Chromium's mobile
emulation and a 4x CPU throttle on the page's main thread, for a solo fight and for a thin spectator, and the biggest cost fixed.

## Method

- The installed Chrome, headless and muted, on the M1 Max's GPU (ANGLE Metal). A phone held sideways: 844 x 390, device pixel ratio 3,
  touch, `isMobile` (the page sees `pointer: coarse`), and the page's main thread slowed 4x (CDP `Emulation.setCPUThrottlingRate`).
  The game thread is not slowed (CDP can't reach the worker); this measures drawing only.
- **Solo fight:** `tools/browser_mp_test/drawbench.mjs --mobile --throttle 4`, an offline AI vs AI direct fight (`WOTM_MATCH=3,1,1`, 60
  Hz; and `3,1,2,4,5,7,8,9,1` at 30 Hz for 8 monsters), seed 7, 20 s of warm-up and 30 s measured per round, the builds alternating
  over 3 rounds (`heavy-run --exclusive`). Main-thread work is `wotmFrames.workMs`; redraws come from the game's 300-frame lines inside
  the window. `WOTM_DRAWSTATS=1` on both sides gives the per-phase breakdown and the GPU time per redraw (the game's timer query).
- **Thin spectator:** `tools/browser_mp_test/server_copy.mjs --thin --thin-profile 30` (new): a local server with its headless copy of an
  8-seat world fight, one Chrome member, and the thin page in a portrait phone context (390 x 844), slowed 4x once it draws.
- CPU profiles: CDP's sampling profiler on the page (`--profile`, `--thin-profile`), a page built with wasm names.
- "Before" is wip/browser 87e84321 (the page builds `web_dist_pd0`), "after" this branch (`web_dist_pd1`).

## Where it goes (before)

Per drawn view on the phone profile (`WOTM_DRAWSTATS`):

| | solo 1 vs 1 | solo 8 monsters | thin view (8-seat world) |
|---|---|---|---|
| traversal (`drawList` of the stage and monsters) | 5.4 to 6.1 ms | 3.7 to 3.9 | 1.6 to 5.8 |
| of it, the queue's flush (`VtxStream::flush`: the GL calls) | 3.7 to 4.3 | 2.7 to 2.8 | 1.3 to 4.5 |
| shadows (of it, silhouettes) | 0.8 to 1.0 (0.5) | 1.9 to 2.0 (1.5) | 1.5 to 2.2 (1.4 to 1.9) |
| everything else (sky, alpha OT, particles, HUD) | 1.4 to 1.8 | 1.4 | 1.1 to 2.6 |
| GPU per redraw | 2.2 to 2.4 | 2.3 to 2.5 | 1.6 to 2.0 |

The thin view's scene is whatever seat 1's camera shows in that run, so its numbers spread with the run.

The top three costs, the same order in both views:

1. **WebGL calls of the GPU mesh draws** (the flush): each piece bound the program, the MVP, the vertex array, the texture unit and the
   texture before its own uniforms and draw, and the flush bound its own state again after it. In WebGL every call crosses from wasm
   into JavaScript and is validated, and at 4x throttle a few hundred pieces a view make it the largest single cost (`rlDrawRenderBatch`,
   `glBindVertexArray`, `useProgram`, `uniform*`, `wasm-to-js` together about 13% of the solo profile; malloc and free from each piece's
   `shared_ptr` and `std::function` about 2%).
2. **Shadow silhouettes** (`WOTM_GPUSIL`): 1.4 to 1.9 ms a view with 8 monsters.
3. **`drawList`'s own CPU work** (the per-item lookups, `meshDraw` filling uniforms, `Scene::mesh`): about 1.3 to 1.6 ms a view.

`getParameter` (synchronous GL queries) is about 2% of the profile too. A first thin profile was dominated by `readPixels`: the harness
set `WOTM_DUSTLOG` on the thin page, which reads every GPU dust texture back; `--thin-profile` now leaves it off.

## The fix: a run of GPU mesh draws binds only what changes

`gpumesh::Binder` (`native/wotm_gpumesh.hpp`, unit-tested with a recording GL table) issues a run of consecutive GPU mesh draws with
only the calls that change: the program, vertex array and texture unit once, the texture and the MVP when they change, the palette
when its values change (GL keeps a program's uniforms, so they are not loaded again after another GL user), and the culling at the
edges of runs. `VtxStream::custom` tells the draw whether anything else used GL since the previous custom draw (`fresh`), and the
flush treats the culling as unknown after a run. The draws' records come from a pool, and their `std::function` holds only an index
(no allocation per piece).

## Before and after

Solo, main thread per redraw (median of 3 alternating rounds; every round at 60 fps):

| | before | after | change | GPU per redraw, before and after |
|---|---|---|---|---|
| phone profile, 1 vs 1 | 9.32 ms | 7.56 | -19% | 2.36, 2.38 |
| phone profile, 8 monsters (30 Hz) | 10.08 | 9.27 | -8% | 2.32, 2.54 |
| desktop Chrome, 1 vs 1, no throttle | 1.90 | 1.63 | -14% | 2.40, 2.48 |

The flush per drawn view went from 3.7 to 4.3 ms to 2.5 to 2.6 (1 vs 1) and from 2.7 to 2.8 to 2.1 to 2.2 (8 monsters). The GPU time
reads 0.1 to 0.2 ms higher after; the rounds overlap and nothing the change does adds GPU work, so it was not traced further.

Thin view: two alternating pairs gave 2.72 and 4.04 ms per presented frame before, 4.76 and 3.35 after, all at 60 fps and drawing all
30 of the copy's frames a second. The scene changes from run to run (traversal 1.6 to 4.8 ms within one build), so these pairs cannot
show a change of this size either way. The thin page draws through the same `drawList` and `meshDraw`, so the solo numbers carry
over.

## Checks

- Unit test `gpumesh_binder_issues_only_the_calls_that_change`; `sh tools/test_native.sh` passes.
- State hashes, native 1 vs 1 with every GPU switch off against on: identical for all 4051 common frames.
- `WOTM_MESHCHECK` (GPU meshes against the CPU path in the same redraw): 1 vs 1, 63 views, GPU-only pixels over 8 levels median 2, worst
  93; 8 monsters, 43 views, median 2, worst 78, except the first checked view, which differs between the check's own passes at the
  fight's start (the same 140195 pixels showed as CPU-against-CPU noise in a run before this change).
- The thin runs: 21 of 21 `server_copy.mjs` checks, before and after.

## Next

- The silhouettes (cost 2): 1.4 to 1.9 ms a view with 8 monsters on the phone profile.
- What is left of the flush: one 29-vector uniform upload per piece; the lights and the environment map's camera (rows 9 to 15 and 22
  to 28) are the same for every piece of a view and could go once per view.
- A real phone: emulation throttles the CPU but draws on the M1 Max's GPU.

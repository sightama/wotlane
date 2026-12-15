# The presentation's cost in a 16-seat fight, in Firefox and on a phone profile (2026-12-13 and 14)

The question: Firefox is our slowest browser and phones are the weakest clients. In a 16-seat world fight, what are the top
presentation-side costs on the page's main thread (draw, GL calls, JS glue, audio), and which can be cut without touching the
simulation?

## Method

- An offline 16-seat fight as the 16-seat cost tools run it (`tools/thin_copy_cost.sh`): `WOTM_MATCH=3,1,2,4,5,7,8,10,11,3,1,2,4,5,7,8,9`
  (16 monsters on Tsunopolis), `WOTM_PLAYERS=16`, `WOTM_LOCALPLAYER=1` (one seat's view, as each player sees a world fight), AI on
  every seat, 30 Hz (`WOTM_FIXEDSTEP=2`), seed 7. wip/browser b4f3e852, built with wasm names (`--profiling-funcs`).
- Headless and muted. `WOTM_MUTE=1` sets the volume to 0 and still mixes, so the sound's cost is in the profiles.
- **Firefox:** `tools/browser_mp_test/profile_firefox.mjs` (the Gecko profiler, 1 ms), 60 s, desktop context; read with
  `tools/gecko_profile_top.py`. The page thread's "busy" count there includes the event loop's idle wait, which wakes with a little CPU
  (`TaskController::GetRunnableForMTTask::Wait`, 2837 samples); the shares below leave it out.
- **Phone profile:** `drawbench.mjs --mobile --throttle 4 --profile` (Chrome, 844 x 390, DPR 3, `isMobile`, the page's main thread 4x
  slower), 30 s after 20 s of warm-up, without `WOTM_DRAWSTATS` (its timers show up in a profile). `--profile` now lists the functions by
  total time as well as self time (`lib/cpuprofile.mjs` `totalTop`).
- **GL calls per redraw:** `drawbench.mjs --gl-calls-all` (new: every WebGL method counted, not only the synchronous ones). Counts only:
  the wrapper slows the page.

## Firefox

- **The game thread is 92% busy** (18311 of 19805 samples): at 16 seats Firefox's limit is the game, not the presentation. On it, the
  presentation's share is small: the draw snapshot's walk (`Scene::walk`) 1.7% and the sound mix (`snd::Engine::renderFrames`) 3.1%; the
  rest is game code (`hierTraverseAsm` 12%, the VU0 microprograms, collision, VU1 packet building).
- **The page thread is about 34% busy** (about 4 ms per redraw at 84 redraws a second), three quarters of it in `Scene::drawPass`.
  That is all of the thread's time with the profiler on, not only the game loop's own work per redraw that drawbench times
  (`wotmFrames.workMs`, 2.02 ms in the A/B below, without a profiler).
  By total time, of all its samples: the GPU mesh draws (`meshDraw`) 16.6%, raylib's batch flushes (`rlDrawRenderBatch`) 11.7% (8% of
  all samples are flushes forced by a blend change, `rlSetBlendMode`), `glUniform4fv` 7.6%, the interpolation (`showBlend`) 4.6%,
  particles 3.3%, the HUD about 3%.

## Phone profile (Chrome, 4x)

- **The page thread is 49% busy** (the profile's samples outside `(idle)`). The game loop's own work, as drawbench times it, is
  7.55 ms per redraw at 60 redraws a second (each 30 Hz frame drawn twice, interpolated), 45% of the time: the rest is the thread's
  work outside the loop. The A/B below runs without the profiler and measures 6.07 ms; the profiler's own sampling on a 4x slowed
  thread is the likely difference (not measured apart).
- By total time, of all its time: `drawPass` 33%; `wasm-to-js`, the JS glue of the GL calls, 16%; raylib's batch flushes 7.9% (4.5%
  through `rlSetBlendMode`); `meshDraw` 5.2%; `showBlend` 3.9%; particles about 4%; the HUD (`drawBar`, `drawHudAtEdges`,
  `DrawRectanglePro`) about 2%; `glUniform4fv` 1.6%; `getParameter` 1.1%.

## GL calls per redraw

| | phone profile | Firefox |
|---|---|---|
| `useProgram` | 837.6 | 732.8 |
| `bindVertexArray` | 803.6 | 703.4 |
| `uniform4fv` | 509.8 | 435.4 |
| `drawArrays` | 506.8 | 429.2 |
| `bindTexture` | 505.4 | 432.6 |
| `getParameter` (all `ELEMENT_ARRAY_BUFFER_BINDING` but 4) | 483.9 | 433.1 |
| `activeTexture` | 326.9 | 277.9 |
| `disable` | 316.1 | 268.8 |
| blend calls (`blendFunc*`, `blendEquation*`) | 583 | 493 |

All WebGL calls together come to about 5550 a redraw on the phone profile and 4850 in Firefox. About 500 of them are draws, but
1.6 programs and 1.6 vertex arrays are bound per draw. A raylib flush unbinds both, and the next GPU mesh draw binds them again
(`gpumesh::Binder`, `fresh`). Each `bindVertexArray` of raylib's own also asks `getParameter` (Emscripten's `-sFULL_ES3` glue, #448).
`useProgram` and `bindVertexArray` are 1641 calls a redraw on the phone profile (30% of all calls); binding each once per draw would
still take about 1010, so the rebinds above that are about 630 calls (11%). How much of the JS glue's time each kind of call takes
wasn't measured: `--gl-calls-all` counts only (its wrapper on every call slows the page more than the calls cost).

## Tried: skip a mesh draw's uniform upload when it equals the last one

`gpumesh::Binder` uploaded all 29 vectors of `U` on every draw. The change compared them with the last upload, as it already does for
the MVP and the palette (test-first). The 16-seat A/B, 3 rounds each, `heavy-run --exclusive`:

| work per redraw, median | before | after |
|---|---|---|
| phone profile | 6.07 ms | 6.10 ms |
| Firefox | 2.02 ms | 2.01 ms |

No gain, so not shipped. How often the skip hit wasn't measured: the call counts above are from the base build, which uploads on every
draw.

## What's left

- **Fewer rebinds around raylib's flushes:** about 840 `useProgram` and 800 `bindVertexArray` per redraw for 500 draws, about 630
  calls a redraw above one of each per draw. Group the GPU mesh draws between raylib flushes, or keep raylib's batch out of a run of
  mesh draws, and each rebind's JS glue goes with it.
- **Dropping `-sFULL_ES3`** (on hold for a sim-id-changing release): the 480 `getParameter` per redraw.
- **Firefox's game thread** (92% busy): game code, outside the presentation.
- The mesh check at 16 seats, on the build with the uniform skip, gave a worst view of 21798 GPU-only pixels in Firefox (view 31; the
  same view's CPU against CPU differs by 2019; Chrome's worst view, 28644, had 45977 from CPU against CPU). It wasn't run on the
  base build: worth checking there before more draw work.

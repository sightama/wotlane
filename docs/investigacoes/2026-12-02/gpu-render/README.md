# The page's drawing work moved to the GPU (2026-12-02 and 03, limitation 4.2, performance audit item D, #224)

The browser's main thread rebuilt every vertex on the CPU each redraw: per-vertex lighting (`Scene::vertexRgb`), skinning
(`Scene::skinVertexPM`) and the transforms inside `Scene::drawList`, plus the composite dust texture and the shadow silhouettes
rasterized on the CPU (`2026-11-19/performance-audit.md`: `drawList` 29%, lighting 14%, dust 11%, silhouettes 6%, skinning 3% of the
main thread's work in Chrome). This note says what moved, how it was checked and what it bought. The reference is
`docs/passos/NATIVO.md` ("Vertex math on the GPU" and the `WOTM_GPUMESH`, `WOTM_MESHCHECK`, `WOTM_GPUDUST`, `WOTM_GPUSIL` rows).

## What changed

- **`WOTM_GPUMESH=1` (`native/wotm_gpumesh.hpp`, `Scene::meshDraw`):** each `drawList` piece keeps its slot's triangles in object
  space in a GPU arena (uploaded once per mesh and slot), and a vertex shader does what `emitVerts` did: the three-bone skinning, the
  object matrix, the `zBufferFudge`, `vertexRgb` (point lights, unlit, parallel lights in the world or in object space, the bone-rotated
  normal truncated to integers, the specular), the environment map UV, the GS color and alpha and the fog. The fragment shader is the
  draw shader's. Per piece only 29 uniform vectors go out (plus the 32 palette matrices when skinned), as a `VtxStream::custom` command
  in queue order. Sprites, the previous frame's texture, the movie, wireframe and the vertex diagnostics stay on the CPU.
- **Static pieces go through the shader too**, in place of the resident arena. With only skinned and moving pieces on the GPU,
  coplanar layers were split between the shader and the CPU-built arena (a facade and its glass, a monster and its overlay) and float
  rounding decided their depth test: up to 6121 differing pixels in one view. One math path for both layers removed that.
- **On by default in the page** (`web/pageenv.js` `DRAWING_DEFAULTS`: `WOTM_GPUMESH`, `WOTM_GPUDUST`, `WOTM_GPUSIL` = 1; `=0` in the
  address turns each off). Natively all three stay opt-in: the native CPU paths are already fast (SIMD dust raster, resident arena),
  and the hidden-window native runs showed no window-thread gain to set against the GPU cost below.
- **Checks and tools:** `WOTM_MESHCHECK` (the same view drawn CPU, CPU, GPU in one redraw, compared), `tools/drawcheck.sh` (native fight
  on a hidden window), `tools/meshcheck_summary.py`, `tools/browser_mp_test/drawbench.mjs` and `drawbench_matrix.sh` (headless A/B of
  the page's main-thread work), `tools/drawcost.sh` (native GPU time per redraw).

## The simulation does not change

The renderer only reads guest RAM. Native fixed-step AI fights, `WOTM_STATEHASH` with everything on the CPU against `WOTM_GPUMESH=1
WOTM_GPUDUST=1 WOTM_GPUSIL=1`, `tools/statediff.py`: identical for all 2629 common frames (8 monsters, 30 Hz, 90 s) and all 5267 (1 vs
1, 60 Hz, 90 s). Every changed native file is in `tools/build_id.py`'s presentation list, so the simulation id is the same as before.

## Pixels against the CPU renderer

`WOTM_MESHCHECK` draws a view with the CPU path twice and then with the GPU meshes, in the same redraw, and reads all three back
(1281x720, MSAA off). The second CPU drawing is the check's own noise: the dust and particles read live RAM that moves between passes.
Native, M1 Max, `WOTM_GPUMESH=1`, last run (`meshcheck5`):

| fight | views | GPU vs CPU, pixels over 8 levels | CPU vs CPU (noise) | GPU-only pixels over 8 per view: median, worst |
|---|---|---|---|---|
| 1 vs 1 | 46 | 1219 (0.0029%) | 320 | 4, 281 |
| 8 monsters | 35 | 145449 (0.45%) | 140851 | 4, 1863 |

**Tolerance:** per view, a median of a few pixels over 8 levels and at most about 0.25% of the view. The worst views were all looked at:
the extra pixels are z-fighting between surfaces at the same depth (a LOD cross-fade's two trees, a monster's lightning overlay on its
body), where the winner of the depth test depends on the last bits of the position. The GPU fuses multiply-adds, so it can't reproduce
the CPU's last bits, and neither side is the right one (the PS2 resolves these with its integer Z). Side by side the pictures are the
same to the eye. Besides those, about 200 pixels per view differ by 3 to 8 levels more than the noise (1 vs 1: 15600 pixels over 2
levels in 46 views against 6547 for the noise); their cause was not traced.

## Main thread, before and after

Headless and muted, the installed Chrome (ANGLE Metal, the M1 Max's GPU) and Playwright's Firefox (the M1's GPU), an offline AI vs AI
direct fight, `drawbench_matrix.sh`: four variants alternating over 3 rounds, 20 s warm-up and 20 s measured each, `heavy-run
--exclusive`. "Before" is the fork point's page (origin/wip/browser 0bb77c7f); the others are this branch with the switches added in
turn. The number is the page's main-thread work (`wotmFrames.workMs`) per game redraw, the median of the rounds; per presented frame
it is not comparable, because a page with time to spare draws more interpolated frames (with 8 monsters the base page managed about 30
redraws a second in Chrome, every GPU variant 60).

| configuration | before | + GPUMESH | + GPUDUST | + GPUSIL | change |
|---|---|---|---|---|---|
| Chrome, 1 vs 1 (60 Hz) | 4.14 ms | 2.92 | 2.12 | 1.93 | -53% |
| Chrome, 8 monsters (30 Hz) | 5.93 | 3.68 | 3.31 | 2.49 | -58% |
| Firefox, 1 vs 1 | 5.36 | 4.04 | 3.73 | 3.05 | -43% |
| Firefox, 8 monsters | 7.03 | 5.42 | 4.50 | 4.29 | -39% |
| Chrome, 4x CPU throttle, 1 vs 1 | 21.01 | 14.21 | 9.03 | 8.22 | -61% |
| Chrome, 4x CPU throttle, 8 monsters | 24.78 | 16.48 | 13.99 | 10.31 | -58% |

Presented frames per second: with the 4x throttle the page went from 48.3 to 60.0 (1 vs 1) and from 43.5 to 60.0 (8 monsters); in the
other configurations it already held 58 to 60 (Chrome) and about 117 (Firefox's headless frames).

Each switch is a net win on the main thread in all three browser setups, which was the condition for turning it on by default (#224).
The CPU profile of the page with all three on (Chrome, 8 monsters) has the main thread busy 17% of the time; `drawList` itself went
from 704 ms of 12 s (base, 1 vs 1) to 213 ms of 15 s, and the rest is spread over GL calls, none above 1.5%.

## What the GPU pays

`tools/drawcost.sh`, native, hidden window, M1 Max, `GL_TIME_ELAPSED` per redraw (median, 3 rounds alternating):

| fight | all on the CPU | + GPUMESH | + GPUDUST | + GPUSIL |
|---|---|---|---|---|
| 1 vs 1 | 3.46 ms | 2.94 | 3.29 | 3.57 |
| 8 monsters | 4.05 | 4.20 | 4.31 | 5.51 |

The vertex shader costs about nothing against uploading the vertices; the silhouettes cost about 1.2 ms more with 8 monsters (each
silhouette is drawn into a render target and blurred in two passes). On this GPU that leaves most of a 16.7 ms frame free. A weak phone GPU was
not measured: there the dust pass (each texel loops over up to 199 sprites) and the silhouettes are the parts to watch, and each can be
turned off from the address (`?WOTM_GPUSIL=0`, `?WOTM_GPUDUST=0`). The native window thread's totals from the same runs were not used:
with the window hidden the game redraws irregularly (14 to 263 redraws per 300 frames), which swamps the comparison.

## Not done

- A phone or a weak integrated GPU (the GPU side was measured on an M1 Max only).
- The remaining per-draw overhead (one `std::function` and one small allocation per piece, the uniform uploads, the 2 KB palette
  sent again for consecutive pieces of the same monster): about 0.1 ms per redraw in the profile; not worth the code yet.
- The meshes' arena (18.9 MB, plus an orphaned copy at each reset) is never freed and nothing handles a lost WebGL context, as for
  the VtxStream's arena and the render textures. Part of the phone follow-up.

## The arena against every city stage

The arena holds 2^19 vertices and takes the static pieces too, so a stage with more unique vertices than that would start it over
at most once every 600 lists (`gpumesh::Arena`) and leave the rest to the CPU paths meanwhile. Measured with `WOTM_DRAWSTATS=1` on
`tools/drawcheck.sh` (8 monsters, 30 Hz, 50 s, hidden window), the arena's take at the end of each run:

| stage | vertices in the arena | pieces | share of 2^19 |
|---|---|---|---|
| 1 Midtown Park | 193704 | 1437 | 37% |
| 2 Gamblers Gulch | 195366 | 1078 | 37% |
| 4 Metro City | 199380 | 2031 | 38% |
| 7 Baytown | 154338 | 1295 | 29% |
| 9 Tsunopolis | 148410 | 1201 | 28% |
| 11 Capitol | 202824 | 845 | 39% |

No run reset the arena. The resident arena (2^20) is not used while the meshes are on.


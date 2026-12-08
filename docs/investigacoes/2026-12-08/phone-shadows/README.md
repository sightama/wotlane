# The shadow silhouettes on a phone profile: the key and the coverage on the GPU (2026-12-08)

The second cost of `2026-12-08/phone-draw/README.md`: with 8 monsters on the phone profile (Chrome mobile emulation, 4x CPU throttle on
the page's main thread) the shadow silhouettes took 1.4 to 1.9 ms of a view, with `WOTM_GPUSIL` on (the page's default). Same method as
that note: `drawbench.mjs --mobile --throttle 4`, headless and muted, the builds alternating over 3 rounds, `heavy-run --exclusive`.
"Before" is #416 (the GPU mesh binder, page `web_dist_pd1b`), "after" this branch (`web_dist_pd4`).

## Where the silhouettes' time went

A CPU profile of the 8-monster phone run (all GPU switches on) and the per-phase breakdown:

- **The cache key** (`Scene::shadowKey`): 2.0% of the main thread, about 0.33 ms a redraw. Every silhouette rounded each caster's 33
  matrices (the object's and 32 of its palette) with `llround` on a double, a library call in wasm, and mixed them a byte at a time.
  Over 300 frames 1958 silhouettes were rebuilt and 135 reused: the key saved about 6% of the rebuilds and cost more than that.
- **The corners** (`shadowCorners`, inlined into `shadowTexture`): 1.6%, about 0.27 ms. Every rebuild skinned and projected every caster
  triangle on the CPU (three vertices a triangle, unshared) into a list of corners.
- **The coverage draw** (`GpuSilhouette::render`): those corners went through rlgl's immediate mode, one call per corner, and were
  uploaded every rebuild.

## The changes

1. **The key** (`native/wotm_shadowkey.hpp`, unit test `shadow_key_ignores_last_bits_and_sees_real_moves`): the same quantization
   (positions in 1/4 unit, rotations in 1/1024), rounded with one float instruction (`f32.nearest` in wasm) and mixed a word at a time.
2. **The coverage from the mesh arena** (`Scene::silFromArena`, `coverCasters`, `gpumesh::silhouetteVertexShader`): with the GPU meshes
   on, a silhouette's casters go to `GpuSilhouette::render` as arena ranges (every slot of the mesh) with their matrices and palettes,
   and a small program skins them and takes them into the light frame as `forEachTriPos` and `shadowCorners` do (d = p - origin,
   clip = (d . R, d . U) / extent), drawing every covered fragment. A skinned caster without a palette copy (the viewer) or a mesh
   that does not fit the arena keeps the CPU corners. `GpuSilhouette::render` now takes the coverage as a callback.

## Before and after

Main thread per redraw, median of 3 alternating rounds, every round at 60 fps:

| | before | after | change | silhouettes a view, before and after | GPU per redraw |
|---|---|---|---|---|---|
| phone profile, 8 monsters (30 Hz) | 9.32 ms | 7.98 | -14% | 1.48 to 1.55, 0.36 to 0.38 | 2.45, 2.60 |
| phone profile, 1 vs 1 | 7.16 | 6.93 | -3% | 0.43 to 0.49, 0.14 to 0.19 | 2.45, 2.47 |
| desktop Chrome, 8 monsters | 2.10 | 1.82 | -13% | 0.35 to 0.37, 0.09 | 2.31, 2.09 |

The key alone (measured first, against #416 on a slower machine state): silhouettes 1.89 to 1.64 ms a view, about the 0.3 ms the
profile showed.

Native, hidden window, M1 Max (`tools/drawcost.sh`, 8 monsters, 3 rounds alternating, `heavy-run --exclusive`), the three silhouette
paths of the same build: from the arena GPU 3.31 ms and window thread 5.72 ms a redraw; the GPU drawing the CPU corners 4.60 and 8.04;
the CPU raster 2.38 and 5.82. So natively the arena path is also cheaper than the corners it replaces.

## Checks

- Unit tests (`sh tools/test_native.sh`), including the key's.
- `[native] GPU meshes: shadow silhouettes covered from the mesh arena` in the runs: the path is taken.
- `WOTM_SILCHECK` (each GPU silhouette against the CPU raster of the same corners), 8 monsters: before, 11348 silhouettes, worst 53
  levels, 73185 texels over 2 in all (6.4 a silhouette); after, 12139 silhouettes, worst 53, 78129 (6.4 a silhouette). The same spread:
  a texel on a triangle edge, the GPU's fill rule against the CPU's inclusive test.
- `WOTM_MESHCHECK` (now the GPU pass against the CPU pass just before it): 1 vs 1, 63 views, GPU-only pixels over 8 levels median 1,
  worst 1287; 8 monsters, 21 views, median 2, worst 593.
- State hashes, native 8 monsters with every GPU switch off against on: identical for all common frames (2043 with the arena path
  before the logging commit, 905 after on a loaded machine).

## Next

- What is left of the silhouettes (about 0.37 ms a view with 8 monsters): the shared atlas and per-silhouette second pass, a few GL
  calls each, and `GlTarget::current`'s synchronous queries (`getParameter`, about 2% of the profile).
- The receivers' side of the shadows (0.4 to 0.5 ms a view): each receiving item's triangles transformed on the CPU and drawn through
  rlgl's immediate mode.

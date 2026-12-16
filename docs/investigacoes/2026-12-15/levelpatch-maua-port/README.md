# Level patch fixes from upstream's Maua work, 2026-12-15

Recommendation 1 of `docs/investigacoes/2026-12-15/upstream-survey/README.md`, ported by hand from `yanm1103/War_of_the_Monsters_recomp`
branches `mod-mauaclaude` and `editor-maua` (Yan's commits `17306d2b`, `7f51fdf6`, the `Surface` of `458bfdf9`, `0873aab4`). Lane approved
the port. What changed is in the reference docs (`docs/passos/MODS.md`, "Level patches"); this note keeps the measurements and the one
place where we diverge from upstream.

## The net cut by a mesh: upstream's rule and ours

Upstream's `7f51fdf6` gives every `POLY_COLL` collision path a `Surface` (its world triangles) and cuts a vehicle or pedestrian lane only
where the mesh's floor passes 40 to 100 units above the lane. It was written for a `coll_` terrain, which the box rule treated as a solid
block (MAUAC lost all 134 car links). But every stock building's collision is a `POLY_COLL` mesh too (CENTRAL 211 handle'd paths, VEGAS
274, METRO 473), and a building's walls are vertical triangles, which the floor test skips. A moved or copied building over a road
stopped cutting the lane.

Measured with `lvl.py` on the disc: a ground lane through the middle of each tall (60 units or more) handle'd stock building, cut or
not:

| Stage | Buildings | Box rule | Upstream's floor test | Floor and wall test (ours) |
|---|---|---|---|---|
| CENTRAL | 85 | 85 | 15 | 85 |
| VEGAS | 146 | 146 | 76 | 136 |
| METRO | 238 | 238 | 66 | 236 |

The wall test: a triangle steeper than about 76 degrees is a wall, traced in XY by its two farthest corners (the two triangles of a
quad share one trace). A lane point is also blocked when a ray to +X crosses an odd number of the traces of walls that reach into the
40 to 100 band. The few buildings still missed have open meshes (no wall on one side). Terrain slopes and a bridge deck on pylons
beside the lane still pass. `lvl.py` and the game share the rule, so `tools/levelpatch_golden.py` still compares our two sides; our
`lvl.py` no longer matches upstream's here.

Limits added at the same time (a mod's broken or huge mesh must not stall a load): more than 65536 triangles, a coordinate past 1e6 or
not finite, a triangle over 256 buckets on an axis or 2^20 bucket entries make no Surface (the path keeps the box rule); a segment over
4096 samples keeps the box's part.

## Note for Yan (draft; Lane sends it)

> Hi Yan, a heads-up on `7f51fdf6` (cutNets by the `coll_` surface), which we ported to wotlane. `path_surface` / `pathSurface` applies
> to every op 42 leaf, and the disc's buildings use op 42 for their collision too. Their walls are vertical triangles, which
> `Surface.heights` skips, so a stock building moved or copied onto a road no longer cuts the car link or the sidewalk under it, unless
> a floor or roof triangle sits 40 to 100 units above the lane. With a ground lane through the middle of each tall building, only 15
> of 85 buildings cut it in CENTRAL, 76 of 146 in VEGAS and 66 of 238 in METRO (the box rule cut all of them). Own-stage buildings
> placed as props (`0873aab4`) carry the same meshes, so cars and pedestrians can walk through them as well.
> Our fix keeps your floor test and adds a wall test: a triangle steeper than about 76 degrees is a wall, traced in XY by its two
> farthest corners (a quad's two triangles share the trace), and a lane point is blocked when a ray to +X crosses an odd number of the
> traces of walls that reach into the 40 to 100 band. Slopes and bridge decks still pass; buildings cut again (85/85, 136/146,
> 236/238). We also cap the Surface (65536 triangles, coordinates within 1e6, 256 buckets per triangle axis) so a broken mesh in a
> mod cannot stall a load. The code is in wotlane's `tools/lvl.py` (`Surface`) and `native/wotm_levelpatch.cpp`, if it is useful.

## The Maua stage as a stress corpus

Local only: `mods/MauaClaude` from `upstream/mod-mauaclaude`, extracted to a scratch folder, never committed (Yan's content, built from
disc assets and OpenStreetMap data). Its patch is `levels/MAUAC.json` on base CENTRAL.

`lvl.py patch CENTRAL MAUAC.json` with our 4 MB arena: the arena fills (21 prop models skipped, `the 4 MB arena is full`). With the
arena raised in a scratch run, the whole patch takes 8,229,248 arena bytes, places 576 props (568 of them destructible, one
Interactives slot each) and uses 926 of the 1024 Interactives with the props (348 before the patch, 358 after the objects: 324
deletes and 113 copies). Upstream's arena is 8 MB.

In the game (native and browser, the same patch): 113 copies, 324 deletes, `clear` (228), 19 pedestrian groups and 5 props (TERRENO,
CHAO, ESTACAO, TREM, MCDON) apply; 21 prop models are skipped with `the 4 MB arena is full`; Interactives 358 of 1024; 0 car links
cut. The arena is the limit that binds first: under the super map's 2048 Interactives the full patch (926) fits, its 7.85 MB of
arena does not.

Native, the game headless and muted with the AI on every seat (`tools/headless_cost.sh`, 60 s, `WOTM_MODS` pointing at the scratch
folder; the machine was shared with other jobs, so take differences under about 1 ms as noise):

| Fight | Median CPU per frame | Unpaced | Peak memory |
|---|---|---|---|
| MAUAC, 2 monsters, 60 Hz | 2.05 ms | 491 frames/s | 154 MB |
| CENTRAL, 2 monsters, 60 Hz | 2.21 ms | 468 frames/s | 147 MB |
| MAUAC, 8 monsters, 30 Hz | 9.21 ms | 114 frames/s | 155 MB |
| CENTRAL, 8 monsters, 30 Hz | 7.42 ms | 130 frames/s | 148 MB |

Browsers, headless and muted (`tools/browser_mp_test/drawbench.mjs`, 2 monsters, 2 rounds of 20 s after 20 s of warm-up), the page's
main-thread work per frame:

| Browser | MAUAC | CENTRAL |
|---|---|---|
| Chrome (ANGLE Metal, M1 Max) | 2.71 ms, 60 fps | 1.58 ms, 60 fps |
| Firefox (Playwright) | 3.15 ms, 120 fps | 2.61 ms, 120 fps |

Both load the stage (`rtx=MAUAC` in the page's log; the pedestrians draw as pedestrians, not streaks). With the arena limit the
stage is mostly empty ground: the ~460 OSM buildings and 90 trees are the skipped props.

# Super Big Map Design: One World for 10 to 30+ Players (2026-12-07)

Design note for Lane's long-term goal (item 1.3 of `~/.claude/handoffs/wotm-limitations-roadmap.md`): one large world map where 10 to 30 players (and later more) fight seamlessly in the same game.

Context and inputs:
- Roadmap and measurements (`~/.claude/handoffs/wotm-limitations-roadmap.md`, PRs #302, #305, #308, #312, #315, #318, #325-#352)
- Online architecture (`docs/ONLINE.md`, "The global world", "The server's copy of a world fight", "Thin spectators", "Thin players")
- Stage and memory loaders (`native/runtime/wotm_overrides.cpp`, `native/wotm_bigfight.hpp`, `native/wotm_guestmem.hpp`, `native/runtime/wotm_stagemap.inc`, `native/wotm_stagemap.hpp`, `native/wotm_stagemap.cpp`, `native/runtime/wotm_framecapture.inc`, `native/runtime/wotm_thin.inc`, `native/wotm_fx.hpp`)

This is a **design-only** note (no code changes). Item 1.6 (custom stage loader) is owned by Jake; this document does not design his loader and only specifies the requirements a super map needs from it. Figures marked `(est)` are engineering estimates rather than measured numbers.

---

## 1. What Bounds a Map Today

A stock *War of the Monsters* city is roughly 2,800 world units across (`native/wotm_scenestream.hpp:76`). Raw 3D coordinates are **not** the wall: IEEE float32 retains sub-millimeter precision well past 50,000 units, and `wotm::scenestream::kSixteenthsReach` is `1,048,576.f` (nearly 400x a stock stage). Instead, six concrete PS2-era engine and runtime ceilings bound map size today.

### 1.1 Memory Per Stage and the 32 / 64 / 128 MB Guest RAM Layout

| Region / Table | Current Limit | Where Defined | Why It Bounds a Super Map |
|---|---|---|---|
| Lower guest RAM (`PS2_GUEST_RAM_SIZE`) | 32 MB (`0x0000000..0x2000000`) | `wotm_overrides.cpp:1513-1519` | Stage `.NGP` inflates contiguously at `kLoadBase = 0xA00000` (`Shell::LoadLevelDB` -> `zipInflateAll`) with a hard ceiling near `kLoadCeiling = 0x1F10000` (~21.1 MB max before live data and the zip buffer at `0x1F7F840`). `loadMonstersDBHigh` moves monster NGPs and stage/monster `.RTX`/`.TEX` above `0x2000000`, but **the stage NGP itself stays below 32 MB**, and `wotm::stagemap::kMaxNode = 0x2000000 - 0xA00000` assumes all stage nodes live below 32 MB. |
| 64 MB client layout (`kLayoutTop`) | 64 MB (`0x4000000`) | `wotm_guestmem.hpp:27`, `wotm_bigfight.hpp:28` | `[0x2000000, 0x3BFE000)` (~28 MB) holds monster NGPs plus stage/monster `.RTX` and `.TEX`. At 16 monsters (~1.2 MB each), loads already reach `~0x3200000` (~18 MB used). `0x3BFE000..0x3BFF000` holds big-fight tables; `0x3BFF000..0x3FFF000` (4 MB) is the map creator reserve (`kReserve`). |
| 128 MB server-copy RAM (`PS2_RAM_SIZE`) | 128 MB (`0x8000000`) on server copy | `wotm_guestmem.hpp:17-27`, `wotm_bigfight.hpp:31-33,71-81` | Adds 64 MB above `kLayoutTop` (`0x4000000..0x8000000`). `FileTable::loadAddr` spills files whose load would come within 4 MB (`kSpillMargin`) of `kBase` into `0x4000000+` while preserving all `< 0x4000000` addresses. **Two caveats today:** (a) stage NGP still loads below 32 MB (`0xA00000`); (b) each particle shadow copy (`Particles::shadowRam` pool up to 6 buffers in `wotm_fx.hpp:1377-1379`, plus `wotm_thin::particleRam()` in `wotm_thin.inc:188`) allocates `PS2_RAM_SIZE` bytes (128 MB each, up to 768 MB RAM on the server copy) even though particle data lives in lower 32 MB. |
| `fileStatus` file slots | 14 retail / 32 big-fight | `wotm_bigfight.hpp:35-39` | Big-fight `FileTable` supports 32 loaded files (`kSlots = 33`), sufficient for 1 stage + ~30 monster files, but too small if a super map loads many separate chunk/district files through `fileStatus`. |
| `texInfo` and `.RTX` VRAM budget | 1,000 `texId`s + 4 MB PS2 VRAM | `wotm_overrides.cpp:1560-1567` | `texInfo` is a fixed 1,000-entry array in guest BSS; past 1,000 `texId`s the game writes past the array without checking. Separately, the guest `.RTX` loader still enforces PS2 resident VRAM and exits with `"TRYING TO LOAD TOO MUCH TEXTURE"` even though native rendering uses OpenGL/WebGL textures. |

### 1.2 Collision and Pathing Data

- **Single uniform collision grid (`kOpGrid`, op 15, `native/wotm_stagemap.cpp:1090-1125`):** Each stage NGP has exactly one 2D grid (`s16 cols`, `s16 rows`, `f32 minX, minY, maxX, maxY, cellSize`, followed by `cols * rows` linked-list head pointers). Every `hdLosTest`, `hdHatTest`, and `hdLosCSTest` queries this grid. A map 3x wider on each axis covers 9x the area: keeping the same cell size requires 9x the grid header and cell-list nodes, while enlarging cells makes each cell's linked list longer and slows every collision raycast. Anything placed outside the grid's stored `[min, max]` extent loses collision.
- **Static fixed-size pathing tables in lower 32 MB BSS (`native/wotm_syms.h:1721-1773`):**
  - `AiPathNet::monster` at `0x7C3CB0`: fixed `0x5B80` bytes (23,424 bytes)
  - `PathNet::fodder` at `0x7CA4D0`: fixed `0x3010` bytes (12,304 bytes)
  - `PathNet::ped` at `0x7D0000`: fixed `0x3010` bytes (12,304 bytes)
  - These sit in static BSS adjacent to other globals (the exact region where `EnemyInfo::s_info` overflowed into `PedGroup`/`PathNet` in PR #318). Expanding road/nav networks for a multi-district city overflows these fixed buffers unless relocated/expanded like `wotm_bigfight`.

### 1.3 Buildings, Interactives, Power-Ups, and Pedestrians

- **Interactives (`Interactives::addInteractive`, `native/runtime/wotm_stagemap.inc:33-38`):** Hard static table of **1,024 slots** (`s_numInteractives`). The retail game never bounds-checks it; `wotm_stagemap.inc` guards it by returning id `0` past slot 1,024. A single stock city already consumes hundreds of slots (destructible buildings, throwables, props, vehicles, hazards); combining 3 to 4 cities exceeds 1,024 immediately, leaving excess buildings unbreakable or non-interactive.
- **Power-up spawns (`PointToolKit::points`, `native/wotm_stagemap.hpp:48-49`):** Fixed array of **256 points** (`0x40` bytes each). Adequate for a 2x to 3x map if spread cleanly, tight for a 4x+ map with dense pickups.
- **Pedestrians (`PedGroup::s_allPedGroups`, `native/wotm_syms.h:1772`, `native/wotm_stagemap.hpp:177-180`):** Fixed array of `0x50` bytes (**20 `PedGroup*` pointers**), allocated from `MemoryStack::global` (fixed guest heap). Pedestrians and vehicles also share the fixed **98-slot `fx[]`** particle table (`fxaddr::count = 98`, 12,000 bytes/slot, max 1,024 particles per system).

### 1.4 Draw Distance, Culling, and Camera

- **Draw distance and fog:** `worldCtx[0..4]` holds 6 frustum planes (`fovNormsTP`), with `farClip` loaded from VU0 memory 0 (`wotm_fx.hpp:1032`) and fog from `vu1FogParams` (`fogFA`, `fogMaxVal`, `fogFB`). Stock `farClip` and fog are tuned for ~2,800-unit arenas. On a 6,000 to 12,000-unit map, stock `farClip` clips out distant skylines; raising `farClip` without district-level `kOpGroup` bounding spheres makes `Scene::collect` walk and submit far too many items every frame.
- **4 PS2 views vs native chase cameras (`wotm_orbit.inc:42`, `wotm_framecapture.inc:819-864`):** The PS2 engine only has 4 `Cameras::m_cameras[4]` views (seats 1 to 4). Seats 5 to 16 (and 17 to 30+ after D8) use native `chaseCamera` and `chaseScene`. Crucially, **`chaseScene` sets `fovCull = false` (`wotm_framecapture.inc:833-834`) and collects the entire stage every frame**, and `chaseCamera` scans a flat `blockers` vector (`wotm_bsp.hpp`) for camera-vs-building pull-in. On a stock map, one chase view already adds 0.25 to 0.4 ms/frame and produces 140 to 300 KB raw snapshots (`docs/ONLINE.md`). On a 4x larger map with 20+ chase seats, unculled chase collection is an immediate CPU and bandwidth cliff.
- **Thin-client view mask (`native/net/wotm_net_proto.hpp:196-199`):** `SceneSeats::seats` is currently a `uint8_t` bitmask (seats 0 to 7 only). Supporting thin players across 10 to 30+ seats requires widening it (e.g. `uint32_t` or a seat list) and adding per-seat frustum + Area of Interest (AOI) culling.

---

## 2. Candidate Approaches

### Approach A: Stitch Several Stock Cities Into One Stage NGP

Build an offline (or load-time) tool that takes 2 to 4 stock `.NGP` cities, translates each city's scene graph into a quadrant (e.g. 2x2 = ~5,600 x 5,600 units), connects them with simple bridge/water geometry, merges their collision paths into one larger `kOpGrid`, and merges their `AiPathNet`/`PathNet` graphs.

- **What it solves:** Reuses authentic PS2 buildings, destructibles, and textures with zero 3D authoring work; works with existing `DrawItem::node` thin-client addressing once tables are lifted.
- **Hard walls:**
  - Combining 3 to 4 distinct cities' `.NGP` files (~10 to 18 MB) presses hard against the 21 MB lower-32 MB stage ceiling (or forces relocating the stage NGP above 32 MB and lifting `kMaxNode`).
  - Distinct stock cities use distinct texture sets and `.RTX` palettes, blowing straight past `texInfo[1000]` and the 4 MB PS2 `.RTX` VRAM cap unless textures are aggressively deduplicated or `texInfo` + `.RTX` loading are hooked/expanded.
  - Still requires expanding `Interactives` (1,024 -> 4,096+), `AiPathNet`/`PathNet`, `PedGroup[20]`, and fixing `chaseScene` culling.
  - Visually and mechanically awkward: stock cities have hard ocean/cliff/invisible-wall perimeters, mismatched skyboxes/lighting (`paraL`, `fog`), and stage-specific scripts (`sanFranUpdate`, `threeMileUpdateCountDown`, etc.) that assume stock node addresses.

### Approach B: Stream Map Sections (Chunks) In and Out of Guest RAM Dynamically

Keep only 1 to 2 districts loaded in guest RAM at a time and dynamically load/unload districts as players move across borders.

- **Why this is a trap for WotM's recompiled simulation:**
  - In a **shared 10 to 30 player world fight**, players scatter across the entire map at once. Any district containing even one monster, projectile, falling building, or active AI must stay resident in the server copy's simulation RAM simultaneously. Dynamic unloading only saves RAM when all players stay clustered; worst-case resident RAM is identical to holding the whole map loaded.
  - The PS2 engine has **no partial unload/reload**: `LoadLevelDB` -> `dbInitDb` -> `InitAfterDbLoad` builds `Interactives`, `Destructibles`, `CsPool`, `MemoryStack::global`, `kOpGrid`, and `AiPathNet` once with raw guest pointers everywhere. Unloading a chunk mid-fight without dangling pointers would mean rewriting half the PS2 engine's object lifecycle and would break rollback/drop-in snapshots completely.
- **Conclusion on Approach B:** **Do not stream chunks inside the PS2 guest simulation.** Stream only *rendering data* to clients via Area of Interest (Approach C).

### Approach C: Server-Only Big World (128 MB+ Copy) with Thin Clients Seeing an Area of Interest (AOI)

Hold the entire big map resident on the server's headless copy (using 128 MB+ `PS2_RAM_SIZE` and expanded tables), while clients do not simulate the world at all (tier 2 thin players/spectators). For each thin client, the server copy sends only entities, draw items, particles, and sounds within that player's **Area of Interest (AOI)** radius and view frustum.

Note that **Approach C is an execution and delivery architecture, not a map-authoring method**: it pairs with either Approach D (recommended, Jake's loader) or Approach A (stitched prototype) to produce the map loaded on the server copy.

Two sub-tiers of Approach C:
- **C1 (AOI over existing thin render snapshots, near-term):** Clients still load the big map's static meshes/textures once (in native renderer memory, or via a lightweight asset-only load without simulating), while the server copy streams AOI-filtered + frustum-culled + quantized snapshots per seat.
  - Bandwidth from PR #315 measurements: 6.4 Mbit/s raw -> ~3.7 Mbit/s AOI -> ~1.5 to 2.0 Mbit/s AOI + quantized per client at 30 Hz. At 30 players, egress is ~45 to 60 Mbit/s (~20 to 27 GB/hr, roughly $2.50 to $7.50/hr depending on host egress pricing; needs bandwidth monitoring per Lane's note).
- **C2 (AOI + game-state / entity-delta stream + lazy client asset chunks, long-term):** Instead of shipping full `DrawItem` matrices + 32-bone palettes every frame, the server sends compact entity state deltas (position, orientation, anim id/time, building damage state, FX spawn events) within AOI, and the client's native renderer loads district mesh/texture bundles lazily by asset ID (outside guest RAM).
  - Bandwidth from PR #315 measurements: ~0.28 Mbit/s at 8 monsters, ~0.3 to 0.5 Mbit/s (est) at 30 monsters -> ~$0.40 to $0.70/hr for a 30-player room, and phones only keep nearby districts' textures in GPU memory.

### Approach D: Purpose-Built Super Map on Jake's Custom Stage Loader (Item 1.6)

Author (or procedurally/modularly assemble) a single cohesive super map designed for 10 to 30+ players (~5,600 to 10,000 units across, 4x to 10x stock arena area, multiple distinct districts connected by wide avenues, bridges, and landmarks) and load it through Jake's custom stage loader (item 1.6). Paired with Approach C (server copy + thin-client AOI) so ordinary PCs and phones never have to simulate 30 monsters on a giant map.

**What the super map needs from Jake's custom stage loader (1.6)** (interface requirements only; loader internals remain Jake's design):
1. **Large world extent without stock 2,800-unit assumptions:** Support stages 2x to 4x wider per axis (~5,600 to 11,200 units) with clean perimeter boundaries and configurable `farClip` and fog parameters (`vu1FogParams`) matching longer sightlines.
2. **District-grouped scene hierarchy (`kOpGroup`):** Organize static buildings and props under spatial district/block `kOpGroup` nodes with tight bounding spheres so PS2 frustum culling, native `chaseScene` culling, and server-side AOI can reject whole districts in O(1).
3. **Scaled collision grid (`kOpGrid`):** Emit a single valid `kOpGrid` covering the full stage extent with cell size tuned (~150 to 250 units) so per-cell collision lists remain short, or expose clean hooks if the collision grid is moved to high RAM.
4. **Texture and palette discipline:** Keep unique textures/palettes deduplicated across districts (under `texInfo[1000]` and 4 MB `.RTX` VRAM for v1, or compatible with an expanded native texture table for v2 once the PS2 VRAM check is bypassed).
5. **High-count spawns, power-ups, and nav graphs:** Support 30+ distributed monster spawn/respawn points across districts, power-up placement within `PointToolKit::points[256]` (or expanded table), and modular road/nav routes (`AiPathNet`, `PathNet`) that fit either stock BSS limits (v1, sparse/regional nav) or relocated high-RAM tables (v2).
6. **Interactive budget accounting:** Track total `Interactives` count (keeping v1 under 1,024 via non-interactive background/perimeter architecture + interactive core blocks, and scaling to 4,096+ in v2 once `Interactives` is expanded).
7. **Deterministic load layout:** Load to identical guest addresses on any machine running the map (required if tier-1 full-sim desktops share the fight, and required for thin clients referencing `DrawItem::node` until C2 asset IDs exist).

---

## 3. Comparison: Cost, Sim ID, Server Load, and Risks

| Dimension | A: Stitch Stock Cities | B: Guest-RAM Chunk Streaming | C: Server-Only Big World + Thin AOI (C1 / C2) | D: Custom Super Map via Jake's 1.6 Loader (with C) |
|---|---|---|---|---|
| **Rough LOC (est)** | ~1,800 to 3,000 (offline stitcher + grid/path merge + engine table lifts) | ~5,000 to 10,000+ (partial `dbInitDb`/unload, pointer fixups, GC) | C1: ~800 to 1,500 (AOI filter, `chaseScene` culling, `SceneSeats` 32-bit, particle shadow 32 MB cap). C2: +3,000 to 5,000 (client anim/FX/HUD + asset IDs) | ~700 to 1,200 engine table lifts + map authoring/config on top of Jake's 1.6 loader (loader LOC is Jake's) + C1 (~800 to 1,500) |
| **Sim ID (`wotm.buildid`) impact** | **Changes sim ID** (touches `SIMULATION`: `Interactives`, `AiPathNet`, `texInfo`, stage load hooks, big-fight tables). | **Changes sim ID** massively and continuously (core loader/allocator hooks in `SIMULATION`). | **C1:** Zero sim-state change, but **changes sim ID today** unless `wotm_thin.inc` record/play is split into `PRESENTATION` (`tools/build_id.py:117`) and `SceneSeats` wire bump stays in `SIMULATION`. **C2:** Server-only sim + new thin protocol; full-sim lobbies unaffected. | **Changes sim ID once** when Phase 1 engine table lifts land (can be gated behind a big-map flag like `wotm_bigfight::big()` so stock fights keep stock code paths). Adding new maps later does **not** change sim ID (map data is external). |
| **Server CPU & RAM cost** | Copy RAM: ~45 to 75 MB guest (fits 128 MB copy once particle shadows are capped to 32 MB). CPU: ~15 to 22 ms/frame (est) at 16 monsters, ~28 to 40 ms (est) at 30 monsters on C4D without D6 speedups + `chaseScene` culling. | Worse than A/D: peak RAM equals all occupied districts simultaneously, plus severe frame-time spikes (10 to 50+ ms) during chunk loads. | Copy RAM: fits 128 MB copy (after fixing 6 x 128 MB particle shadow pool -> 6 x 32 MB = 192 MB). CPU: AOI + frustum-culled `chaseScene` keeps per-seat render cost ~0.15 to 0.25 ms/seat (est) -> ~4 to 7 ms total for 25 thin seats, fitting 1 C4D core at 30 Hz alongside D6 sim speedups. Bandwidth: C1 ~$2.50 to $7.50/hr at 30 players; C2 ~$0.40 to $0.70/hr. | Same as C, with **lower** CPU and RAM than A because geometry, LODs, `kOpGroup` spheres, and interactive counts are budgeted cleanly for 10 to 30+ players from day one. |
| **Key risks** | `texInfo[1000]` and `.RTX` VRAM overflow across mismatched cities; stage scripts breaking on relocated nodes; seams and awkward gameplay flow between stock city borders; high throwaway effort once 1.6 lands. | Dangling pointers in recompiled PS2 code; catastrophic rollback/drop-in breakage; does not even save server RAM when 10 to 30 players spread out. | C1 egress cost at 30 concurrent thin players ($2.50 to $7.50/hr if running hours/day) until C2; thin-client asset load still needs stage meshes/textures locally in C1; unculled chase views will bottleneck copy CPU if AOI/culling is skipped. | Depends on Jake's 1.6 loader timeline; expanding `Interactives`/`AiPathNet`/`texInfo` requires careful PS2 binary address verification (like PR #318 did for `EnemyInfo::s_info`); 30-player sim CPU still needs D8 + D6 speedups to stay under 33 ms on one C4D core. |

---

## 4. Recommended Order (Fitting After D4, D5, and D8)

The roadmap (`~/.claude/handoffs/wotm-limitations-roadmap.md`) already establishes the core sequence: **D4 server copy (landed) -> D2 16 monsters/humans (landed) -> D5 thin clients (landed, follow-ups pending) -> D8 `TheGame` past 16 (next) + D6 speedups**.

Super-map work should **not** preempt D8 or D5 hardening. Instead, sequence it in four low-risk phases where each phase pays off immediately even before the super map exists:

### Phase 0: Thin-Client & Server-Copy Foundations (Right after D5 fixes, before or alongside D8)
*Rough size: ~500 to 800 LOC. Immediate benefit on today's 16-player world fights.*
1. **Cap particle shadow copies to 32 MB (`PS2_GUEST_RAM_SIZE`) instead of `PS2_RAM_SIZE` (128 MB):** Fixes the 768 MB RAM waste on the 128 MB server copy (`wotm_fx.hpp:1378`, `wotm_thin.inc:188`), freeing server RAM for bigger maps and more players.
2. **Add frustum culling and spatial blocker lookup to `chaseScene` / `chaseCamera`:** Today seats 5 to 16 run `fovCull = false` (`wotm_framecapture.inc:833`) and scan all building blockers linearly. Fixing this cuts both copy CPU and chase frame size before maps grow 4x.
3. **Widen `SceneSeats` past 8 seats and add per-seat AOI culling in `wotm_thin.inc` (Approach C1):** Widen `proto::SceneSeats` from `uint8_t` to `uint32_t` (for up to 32 seats), and cull `items`, `sprites`, `shadows`, and `fx` outside a configurable AOI radius around each seat's camera. Also consider splitting `wotm_thin.inc`'s record/play code into a `PRESENTATION` file so future AOI tuning stops forking `wotm.buildid`.

### Phase 1: Lift Guest-RAM Map Ceilings (After D8 `TheGame` past 16 lands)
*Rough size: ~700 to 1,200 LOC. One-time sim ID bump; gated like `wotm_bigfight` so stock stages stay untouched.*
1. **Expand `Interactives` (1,024 -> 4,096)** and **`PedGroup::s_allPedGroups` (20 -> 64)** via relocated high-RAM tables (same pattern as `wotm_bigfight::FileTable` and `EnemyInfo::s_info`).
2. **Expand `texInfo` (1,000 -> 4,096) and bypass PS2 4 MB `.RTX` VRAM abort** when running under the native renderer (including the headless server copy).
3. **Relocate/expand `AiPathNet::monster`, `PathNet::fodder`, and `PathNet::ped`** into high RAM for big maps, and allow stage `.NGP` (or secondary stage chunks loaded at `LoadLevelDB` time) to spill above 32 MB (`0x4000000+` on the 128 MB copy), lifting `wotm::stagemap::kMaxNode`.
4. **Scale `farClip` and `vu1FogParams`** per stage metadata so distant districts stay visible without hard clipping.

### Phase 2: First Playable Super Map via Jake's Loader (1.6) + Server-Copy AOI (Approach D + C1)
*Rough size: map data + ~300 to 500 LOC glue once 1.6 is ready.*
1. Hand Jake the Phase 1 ceilings and the 7-point loader contract in Section 2 (Approach D) early so 1.6 outputs district-grouped `kOpGroup` spheres, a full-extent `kOpGrid`, 30+ spawns, and deduplicated textures.
2. Ship a **v1 super map** (~5,600 x 5,600 units, 4x stock city area, 3 to 4 distinct districts) running on the 128 MB server copy (with D8 supporting 20 to 30 monsters/humans) and delivered to thin players via Phase 0's AOI stream.
3. **Contingency if 1.6 is delayed by months:** Build a small, throwaway **2-city stitch spike (Approach A)** reusing two cities with shared/pruned textures (< 1,000 `texId`s) strictly to stress-test 20 to 30 player combat density, AOI radius tuning, and server C4D CPU before investing in full super-map authoring. Do not treat stitched stock cities as the permanent super map.

### Phase 3: Bandwidth & Memory Scale for 30+ Players (Approach C2)
*Rough size: ~3,000 to 5,000 LOC. Triggered only once 20 to 30 player rooms run regularly and C1 egress cost matters.*
1. Transition thin clients from quantized render snapshots (C1, ~$2.50 to $7.50/hr at 30 players) to **game-state / entity-delta streaming** (C2, ~$0.40 to $0.70/hr per PR #315) with client-side animation/FX playback.
2. Load district meshes/textures lazily on thin clients by asset ID (outside guest RAM) so phones never hold the whole super map in memory at once.

### Explicitly Rejected Paths
- **Do not implement dynamic chunk streaming inside PS2 guest RAM (Approach B):** High crash/desync risk, breaks rollback/drop-in, and saves zero server RAM when 10 to 30 players spread across the world.
- **Do not let super-map work block D8 or D6:** A 4x larger map is only fun once 20 to 30 monsters can actually fight at 30 Hz on one server core (D8 + D6).

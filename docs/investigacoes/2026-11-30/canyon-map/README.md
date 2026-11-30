# Ironmaw Canyon: an original two-base canyon stage (2026-11-30)

Lane asked for an original custom stage in the box-canyon genre (two opposing bases, a long valley with cover, ridges), sized for 2 to 8
monsters. Nothing from any existing game's layout, geometry, measurements, textures, sounds or names is used; the terrain is one
formula in `tools/canyon_map.py`.

## Summary

- **A stage with new terrain cannot load today.** Jake's loader (`stage.json`, `wotm_stagemap`) only moves, turns, removes and copies
  pieces of a stock stage: no terrain, no spawn points, no AI routes. Upstream's level editor and `tools/lvl*.py` are in the tree
  (#192) and can author all of that, but the only loader that reads their `levels/<ID>.json` is upstream's, and nobody has ported it
  (B0.2 and B0.3 are not started, no branch or PR; Jake has not answered on #10 since 2026-11-09).
- So this is the "deliver the design so it drops in" case. Delivered: the design below, the stage data in upstream's format, a
  generator with tests, and a check that the data passes `tools/lvl.py patch` against the real CANYON1 disc image.
- **Nothing was deployed and no native file changed**, so the simulation id is unchanged (`tools/build_id.py` prints
  `wl-9e8d89be302e43a3` before and after). No file of the game is in the repo.

## How custom stages work today

| piece | state | evidence |
|---|---|---|
| `mods/<mod>/stages/<id>/stage.json`, Jake's schema (`id`, `name`, `base`, `baseHash`, `edits`) | shipped (#48, #49, #73, #74) | `native/wotm_stagemap.*`, `tools/stage_map.py`; `MODS.md` "Known limits": "Move, turn, remove and copy within the stage: no pieces from other stages, no ground or terrain edits"; spawn points "stay where the disc puts them" |
| Upstream's editor `tools/level_editor/` and `tools/lvl.py`, `lvlprop.py`, `lvlterrain.py`, `ngp.py` | in the tree, authoring only (B0 slice 1, #192) | writes `mods/<mod>/levels/<STAGE>.json` (`clear`, `walls`, `grid`, `objects`, `props`, `peds`), `props/<NAME>/` (a glb becomes a prelinked mini `.NGP`), and per-stage `PTS/<ID>.SPT/.PUP/.AIP/.FOP`, `RST/<ID>.MRS` |
| Native loader for those patches (B0.3, `wotm_levelpatch.inc`, upstream's custom stage registry) | **absent** | `grep levelpatch native/` finds nothing; the roadmap lists it as slice 3, "nothing in it starts without his reply on #10" |
| Loader spike (B0.2) | not started | no branch, no PR |

Both formats use `mods/<mod>/stages/<id>/stage.json`, with different schemas. Settling that name is a precondition in the roadmap
(Yan agreed to a single format that we may drive, with Jake). Until then neither the data below nor anything else may sit in a
`mods/` folder: a project mod folder enters the mod digest, so adding one changes the online config hash for everyone who syncs it.
That is why this data lives under `docs/`.

Limits that matter for a canyon (from the global world investigation and the tools):

- Stage image 18.9 MB free on CANYON1 (METRO has 6.4 and fits 8 monsters), runtime 64 MiB; the loader's arena is 8 MB.
- Interactives table 1,024 entries (the stage uses 125, 71 after this patch); destructibles 1,400; power-ups 100 active.
- Terrain prop collision: at most 16,384 triangles (this terrain uses 8,100).
- `.SPT` lists hold 1, 2, 20 and 20 starts (story, players, CPU, respawn); an `.AIP` holds 255 nodes.

## Name

Three candidates; **Ironmaw Canyon** is the pick (stage id `IRONMAW`): the two bases are the jaws, the mesa between them is the anvil.
The others: **Anvil Gorge**, **Cinderfork Pass**. None is a name from another game.

## Design

Top-down plan (north up, west base left). Red and orange arrows are starts and respawns, pink are player starts, green are power-ups,
yellow squares are destructible sites, dashed cyan is the CPUs' route net:

![plan](layout.png)

The whole map is **point-symmetric**: turning it half a turn gives the same map, so neither base has better ground. A test enforces it
for the terrain, the starts, the power-ups, the route net and the destructible sites.

Units are game units (about 18 per meter). X runs west to east, Y south to north. Footprint 4,400 x 2,200 (about 244 x 122 m), the
valley between end walls 3,960 long.

| feature | where | height | notes |
|---|---|---|---|
| Valley floor | the whole valley, an S-curve of amplitude 200 along X | 0 | 1,240 wide (1,400 at the bases) |
| Base plateaus | west `x < -1260`, east `x > 1260` | 180 | full height from `\|x\| = 1560`, then a 300 long ramp toward the middle (about 40 degrees at its steepest) |
| The Anvil (central mesa) | centred on the origin, 380 x 170 body | 240 | steep sides; a 400 long ramp off each end, so the valley splits into a north lane and a south lane, each about 450 wide |
| Ledges | north wall in the west half (`x` -1250 to -170) and, by the half turn, south wall in the east half | 300 | enter low at the west tip and climb a 500 long ramp along the wall; the east end closes against the full wall (a dead end), and the inner lip is a cliff you can drop from; 200 deep |
| Boulders | five pairs, 80 to 120 radius | 130 to 210 | rock formations: cover and obstacles |
| Walls and rim | around the valley | 700 | smooth-step over 140 units; the rim has a 60 high lip so nobody walks off the edge of the terrain |

The max slope of every walkable surface (base ramps, mesa ramps, ledge climb) is under 45 degrees; the mesa sides and the ledge lip are over 70 and the boulder flanks about 67.
The test builds the height grid, flood-fills over cells whose true gradient is under 45 degrees from the west base, and requires the east base, the mesa top and
both ledges to be reached, the rim not to be, and nothing above ledge height to be reached.

**Not in this version:** a cave or a bridge. A height field cannot overhang. Both are a second prop (a glb with `hull_` or `coll_`
meshes, authored in Blender) once the loader runs: a stone arch over the north lane near `x = 500`, and a tunnel through the south wall
linking the east lane to the west base's flank.

### Objects

- **36 destructibles** (18 sites per half): per base 6 buildings (back row of three, two flanks, one at the plateau edge), then cover
  along the lanes and three per ledge pair. They are CANYON1's own destructibles (the game's art, referenced by handle at runtime, never
  copied), picked from the stage's floor-level ones, largest first, handed out in pairs so each pair has two of the same class. The
  other 43 destructibles and the 6 level pickups of CANYON1 are deleted (they would hang in the air over the new ground), and the
  stage's bare scenery is cleared (524 objects, 102 collision paths); the sky stays.
- **Terrain prop** `IRONTERR`: 90 x 45 cells, 8,100 triangles drawn and the same as collision, vertex colors (sand floor, red rock,
  a cool stone base in the west, a warm one in the east), built by `tools/lvlterrain.py` and `tools/lvlprop.py`.
- **Power-ups** (25): per half 12, in pairs: Health 100 and Stamina 100 at the back of each base, Stamina 25 on the base flanks,
  Health 25 or 50 and Stamina 25 or 50 in the lanes, a Cloak and a Stamina 50 on each ledge, and one **Special weapon on the Anvil's top** at the symmetry
  point (the contested spot).
- **Starts**: list 2 (first life): 4 per base; list 3 (respawn): 4 per base; list 1 (players): one per base; list 0 (story): the
  Anvil. Every start faces the middle, 25 units over the ground.
- **CPU route net**: 17 nodes, every link two-way: each base's back and front, two lane nodes per side per lane, the ledge pair, the
  Anvil's foot and its top. A test checks that every node is on walkable ground, that the whole line of every link stays under 45 degrees, and that the net is one piece.

## Data and how to rebuild it

`data/` holds what upstream's tools read, ready to copy into `mods/<mod>/` once the loader and the stage naming exist:

```
data/levels/IRONMAW.json       the level patch (clear, 36 moves, 49 deletes, the terrain prop)
data/PTS/IRONMAW.SPT .PUP .AIP starts, power-ups, route net
data/heightmap.png, colors.png  the terrain recipe (lvlterrain input; 440 x 220 pixels)
```

Regenerate everything, and check it against the disc (the disc is only read):

```
python tools/test_canyon_map.py                                    # no disc needed
python tools/canyon_map.py build <out> --disc <disc>               # data, plan
python tools/lvlterrain.py <out>/heightmap.png <out>/terrain.glb --size 4400 2200 --height 760 --cells 90 --colors <out>/colors.png
python tools/lvlprop.py build <out>/terrain.glb <out>/props/IRONTERR --stage CANYON1 --units blender --name IRONTERR --disc <disc>
python tools/lvl.py --disc <disc> patch CANYON1 <out>/levels/IRONMAW.json --mod <out>
```

Result of the last command on CANYON1 (`tools/lvl.py patch` is the simulator of the hook that applies a patch at the start of
`dbInitDb`): scenery cleared 524, deleted 49, moved 36, prop models 1, arena 337,060 bytes of 8 MB, interactives 71 of 1,024; box
rule 53 of 53 ok, cell rule 53 of 53 paths listed in exactly the cells their box covers, no shared mutable nodes. The prop's
`.NGP` and `.PTR` are built from the user's disc (the template OBJECT is a game node), so they are not in the repo; a player's
install must build them locally from the recipe (`heightmap.png` and the numbers).

## What it needs from the loader (the ask for Jake)

1. Read `mods/<mod>/levels/<ID>.json` as upstream's loader does: `clear`, `objects` with `delete`, `props`.
2. A custom stage entry whose base is CANYON1 and that reads its own `PTS/<ID>.SPT`, `.PUP`, `.AIP` (not the base's), plus a name
   and a selection slot. The `stage.json` name collision settled first.
3. The terrain prop built on the player's machine from the recipe, or a rule on shipping derived `.NGP` (Lane's roadmap rule:
   derived files travel only between lobby members, with consent, never stored or published).
4. The digest: the patch, the three points files and the prop are all simulation (class S), the same files on every PC.

## Not verified (read before trusting the numbers)

- The stage was **not loaded in the game**: there is no loader, so no screenshot of it in the engine exists. The plan above is a
  render of the data, and the checks are the simulator's.
- 45 degrees as the walkable limit, and a lane width of about 450 for giant monsters, are design assumptions. Every number is a
  constant at the top of `tools/canyon_map.py` (`HALF_WIDTH`, `MESA_RAMP`, ...).
- Start list roles: the disc's stages give four list-2 starts and four respawns, which is why there are eight of each here, but no run
  has shown how the game assigns eight monsters to starts. The heading follows the editor's convention (0 is north, clockwise).
- CPUs follow the AI net only if the loader gives the custom stage its own `.AIP`; link widths (25) are the disc's typical value.
- Destructible sites assume the picked pieces are small or medium structures; their drawn size was never looked at, so a piece may
  look odd where it stands. Swap by editing `_SITES` or the piece order.
- Mesh resolution: the terrain prop is 90 x 45 cells, so each cell is about 49 units. Features under about 100 units (the ledge lip,
  boulder shapes, the mesa's steep sides) are approximated by one or two cells and will look blocky. Two props (a west and an east half,
  each 90 x 90 cells, about 24 units) would fix it at 16,200 collision triangles each; untested for cost.

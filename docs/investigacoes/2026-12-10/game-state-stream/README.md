# Game-state streaming to thin clients: design for super map Phase 3 (2026-12-10)

Phase 3 of `docs/investigacoes/2026-12-07/super-map/README.md` (Approach C2): thin clients get the fight's state instead of the
copy's drawing, and draw it themselves. Design only, no code. The stage loader (item 1.6) is Jake's: this note only says what Phase 3
needs from it (lazy assets by id, step 7). Nobody else has this work: no open PR, issue or recent branch names it (checked
2026-12-10).

## 1. What a frame carries today, and where the bytes are

A thin frame is the copy's render snapshot (`native/runtime/wotm_thin.inc`, `record`): every draw item with its matrix, the palettes
(bone matrices) of skinned objects, sprites, shadows with their casters, HUD rectangles and polygons, text, particle systems and the
particle RAM their drawing reads, the sounds playing, camera, lights, fog. The server packs it with zstd against the client's frame
before (`wotm_net_scenezip.hpp`).

Where the packed bytes go (each part packed alone against itself the frame before; the round trip's `[thin] where a frame's bytes go`
line, `tools/thin_cut_measure.sh`, seat 1, Central, AI only, 30 Hz, on wip/browser after #425):

| Part | 8 seats | 16 seats | 16 seats, area of interest 1500 |
|---|---|---|---|
| palettes (bones) | 4.5 KB (8) | 7.9 KB (16) | 5.4 KB (11) |
| particles (systems and their RAM) | 5.3 KB | 3.8 KB | 4.8 KB |
| draw items | 1.3 KB (173) | 1.9 KB (216) | 1.6 KB (231) |
| bars and fades | 1.0 KB | 1.2 KB | 1.6 KB |
| sprites (debris) | 0.1 KB | 1.1 KB | 0.1 KB |
| shadows, text, sounds, the rest | 0.8 KB | 1.2 KB | 1.1 KB |

Palettes and particles are two thirds of a frame; the draw items themselves, matrices included, are small once packed. A whole frame
is 16.7 KB at 8 seats and 18.9 KB at 16 (4.1 and 4.6 Mbit/s at 30 Hz), 13.8 and 16.3 KB with the area of interest; the chase seats
are 10.9 and 12.2 KB with it (`docs/investigacoes/2026-12-08/super-map-phase0-stream/README.md`).

## 2. What a game-state frame carries

One message per frame of the fight's state, cut per client to its area of interest, packed against that client's message before as
today:

- **Monsters** (every one in the area, the client's own always): `_cs` transform (position, a quaternion, scale), animation state
  (animation id, time, blend partner and weight per channel, as the game's animation manager holds them), the state machine id, health,
  special and energy (the HUD), the costume. A monster outside the area: position and health only (the radar, a far silhouette).
- **Objects** that moved since the client's last message (buildings falling, vehicles, thrown props): transform; **damage state** of
  each interactive that changed (its destruction stage, so the client swaps the mesh the game would draw).
- **Events**, each once with the frame it happened in: particle effects started (effect id, position, direction, owner), debris
  pieces thrown (piece, position, velocity, gravity), sounds started with their placement (`soundstream::Place`, so each client mixes
  them for its own camera), hits and kills (the HUD's feedback), round changes.
- **Camera** for the client's own seat (the copy's orbit report, as today) and the frame's fog and lights.

What it no longer carries: palettes (the client animates), particle RAM (the client runs the particles from their start events),
the draw item lists (the client walks the scene itself), HUD rectangles (the client draws the HUD from health, special and energy).

## 3. What the client needs

The thin client already has the game loaded: it loads the fight's level as a spectator does and then stops its game
(`wotmThinWatch`). Its guest RAM holds the stage, the monsters' models and animations, the particle tables. Phase 3 turns that stopped
game into a puppet: the client writes the state it gets into its own RAM and runs the game's own code to draw it. Nothing it runs feeds
back into a simulation, so guest calls that are unsafe on a player's PC (a capture-time call would risk determinism) are safe here.

| Needed on the client | What exists | What is new |
|---|---|---|
| Animation playback | the game's animation code (guest, `animationGetHandle`, the evaluators; `wotm_bigfight.inc` already replaces one for 16 monsters); `Scene::collect` reads the resulting palettes from RAM | writing animation state into each monster's manager and calling the update for the monsters in the area only, at the client's frame rate |
| Scene walk | `Scene::collect` and `takeSnapshot` (native, read guest RAM) | none: the client collects its own snapshot from its puppet RAM, with its own camera and culling |
| Particles | the drawing reads the particle RAM (`wotm_fx.hpp`); `Particles::stepBack` models a step for interpolation (velocity, wind, gravity) | starting an effect from its event: the game's emitter call on the client's RAM, then the game's particle update each frame; or a native stepper built on `stepBack`'s model |
| Debris | `Sprite::step` and `Sprite::grav` (each piece's motion, for interpolation) | moving pieces from their throw event until they land |
| HUD | `emitBars` draws a monster's portrait, health, special and energy from its RAM (`wotm_overrides.cpp`, the chase HUD) | the same for every seat's HUD from the streamed values; the enemy bars from positions |
| Sound | `soundstream::Follower` starts, changes and stops the copy's sounds; `placedFor` mixes a placed sound for a listener | mixing on the client for its own camera (today the copy mixes per seat) |
| Smoothing | frame interpolation (`wotm_interp.hpp`) | interpolating transforms and animation time between state frames at 15 Hz |

The client's CPU cost is unmeasured. Animating 16 monsters and running their particles is part of what the whole game costs today
(10.9 ms a frame at 16 monsters on an M1 Max core, `docs/investigacoes/2026-12-08/thin-copy-cost/README.md`), but how big a part is not
known; step 1 measures it, and the area of interest bounds it (only the monsters and effects near the client).

## 4. Coexisting with render snapshots

- A client says it takes state frames at a new wire level (as `kWireWideSeats` did); the server keeps sending render snapshots
  (`ScenePart`) to everyone else. The two message kinds share the transport, the per-seat queues and the packer.
- Migration is part by part, biggest first, behind one switch per part: the copy sends a hybrid frame in which a part comes as state
  for clients that know it and stays in the snapshot otherwise. Palettes first (animation state instead), then particles (start
  events), then HUD rectangles (values), then the draw items (the client walks the scene).
- Each step is checked like the recording thread was (`tools/thin_record_check.sh`): the client's puppet frame against the copy's
  snapshot of the same frame, drawn and compared (the VU1 check's image compare, `docs/passos/VU1CHECK.md`), with a budget per part
  (the palettes bit for bit, particles within a step's motion, as interpolation already allows).
- A client of an older build keeps getting snapshots; a copy of an older build sends only snapshots (the copy says its level, as
  `WireLevel` does).
- The render snapshot stays for spectators of a whole view, photo mode and the corpus checks.

## 5. Bandwidth

From PR #315's model (`docs/investigacoes/2026-12-05/scale-measurements/README.md`, section (c)): game state per client at 30 Hz is
0.28 Mbit/s at 8 monsters, 0.29 at 12, about 0.3 at 16 (est) and 0.3 to 0.5 at 30 (est); at 15 Hz 0.12, 0.14, about 0.13 and 0.15 to
0.25. The model sends 4 bytes of animation state per monster; if the real state is 32 bytes a monster that change every frame (step 1
measures it), add about 60 kbit/s at 8 monsters and 230 kbit/s at 30, which is the top of the 30-monster range.

| Room, every player a thin client | Render snapshots with area of interest (measured / PR #315) | Game state at 30 Hz (est) | at 15 Hz (est) |
|---|---|---|---|
| 16 players | 3.0 to 4.0 Mbit/s each (measured after #425: chase seats 3.0, seat 1 4.0), 48 to 64 Mbit/s for the room | about 0.3 Mbit/s each, about 5 Mbit/s | about 0.13 each, about 2 Mbit/s |
| 30 players | 5.6 Mbit/s each (PR #315, quantized), about 170 Mbit/s | 0.3 to 0.5 each, 9 to 15 Mbit/s | 0.15 to 0.25 each, 5 to 8 Mbit/s |

At $0.10 a GB, a 30-player room moves from about $7.50 an hour to $0.40 to $0.70 (PR #315's figures). The copy also gets cheaper: one
state message a frame cut per client, instead of a chase scene collected and a frame recorded per followed seat (4.4 ms a frame at 16
seats with every seat followed, the recording half of it moved to a second thread in #444, in review).

## 6. Build plan

Rough line counts (estimates, for an agent writing them); each step ships behind its switch and is checked against the snapshot path.

| Step | What | Lines |
|---|---|---|
| 1 | Measure: the real animation state per monster (the manager's fields that change per frame), its size and change rate; a client-side profile of animation and particles for the monsters in an area; extend `tools/scene_cut.py` with the measured sizes | 200 to 300 |
| 2 | Puppet animation: the client writes animation state into its RAM and runs the game's animation update for the monsters in its area; the copy sends animation state in place of palettes for clients at the new level; check palettes bit for bit against the copy's | 800 to 1,200 |
| 3 | Particles and debris from events: the copy records effect starts and debris throws (hooks on the emitter and debris calls); the client starts them on its RAM and runs the particle update; checked against the copy's particle RAM within a step | 700 to 1,000 |
| 4 | HUD from values: health, special, energy, kills per seat; the client draws every HUD with `emitBars` and the enemy bars from positions | 300 to 400 |
| 5 | Scene from state: object transforms and interactive damage states as deltas; the client collects its own scene from its puppet RAM; draw items leave the frame | 600 to 900 |
| 6 | Sound mixed on the client: sounds start with their placement, the client mixes for its camera; the copy's per-seat mixing goes | 150 to 250 |
| 7 | Lazy assets by id (needs Jake's loader, 1.6): district meshes and textures loaded on demand outside guest RAM, so a phone holds only what is near; needs the loader to give every asset a stable id and a district | 800 to 1,500 |
| 8 | 15 Hz state frames with interpolation of transforms and animation time | 200 to 300 |

In all about 3,750 to 5,850 lines, in line with the super-map note's 3,000 to 5,000. Steps 1 to 4 already cut most of the bytes
(palettes, particles, debris and bars: about 80% of a packed frame at 16 seats by section 1) while the scene still comes as draw items; steps 5 to 8 make the
frame state only.

## 7. Risks

- **Animation state that is not small:** if a monster's animation manager carries more per frame than the model's 4 bytes (blend
  trees, procedural look-at, ragdoll-like throws), the 30-player estimate moves to its top (0.5 Mbit/s); step 1 settles it before step 2.
- **Guest code on the client touching more than it draws:** the animation and particle updates may read or write globals beyond the
  monster (sound triggers, camera shake). On a puppet that only draws this is harmless, but the calls must be bounded so they never
  start the game's own logic again; step 2 lists what each call touches.
- **Client CPU on phones:** a phone that animates every monster in a crowded area may cost more than drawing snapshots; the area of
  interest and a cap on animated monsters (far ones as a pose) bound it; step 1 measures.
- **Two paths to keep:** the render snapshot stays (spectators of whole views, photo mode, corpus checks), so every visual change must
  work in both until the snapshot path is retired for thin players.

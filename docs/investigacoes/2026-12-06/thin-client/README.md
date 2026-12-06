# Thin clients: devices that draw the server's game without running it (D5, 2026-12-06)

Design for D5 of the architecture report (PR #302, `docs/investigacoes/2026-12-05/architecture/README.md` on `sightama/architecture-report`):
the server's copy of a fight (D4, `docs/investigacoes/2026-12-05/server-sim/README.md`) is the only game, and a **tier-2** device draws
what it sends. **Tier 1** is the full game on the device with the server clock (D3, `docs/investigacoes/2026-12-06/server-clock/README.md`,
PRs #317, #323, #324). Both tiers play in one fight; the copy is the truth for both.

Inputs: the prediction spike (PR #305, `docs/investigacoes/2026-12-05/prediction/README.md` on `sightama/prediction-spike`: tier 2 is its
design C, presentation-only prediction) and the scale measurements (`docs/investigacoes/2026-12-05/scale-measurements/README.md`: the
`Scene` stream's bytes and how far each cut takes them). "est" marks my own estimate.

## Summary

- **What the stream carries, first:** the render snapshot the native renderer already draws (`wotm::Snapshot`: draw items with their
  matrices and skin palettes, debris sprites, shadows, fades, HUD polygons and anchors, camera, lights, fog), taken from the server's
  copy. The snapshot is already the boundary between the game and the drawing (`wotmCollectFrame` publishes it), so a thin client
  reuses the whole draw path unchanged and runs no game code at all during the fight.
- **How a thin client draws a monster:** a draw item names its geometry by a guest address (`DrawItem::node`, a `HierObject` inside the
  stage's or the monster's file). A thin client loads the fight's stage and monsters as any member does (the same MATCH line loads the same
  files at the same addresses: lockstep and drop-in already depend on it), stops its game at the fight's first frame, and draws each
  streamed snapshot against its own RAM. The matrix and the 31-bone palette come in the stream; the mesh, textures and `.RTX` palettes are
  the client's own, loaded once.
- **Version 1 is raw:** the snapshot as flat numbers, no compression, about 100 KB a frame at 8 monsters in the scale measurements
  (24 Mbit/s at 30 Hz): fine on a home network, too much for a phone on a cellular link. **Then the cuts** (scale measurements, section
  (c), 8 monsters at 30 Hz, Mbit/s per client, every figure compressed with zstd against the previous frame): whole scene 6.4, area of
  interest 3.7, quantized 2.0, game state 0.28 (modeled), game state at 15 Hz 0.12. The first three reshape the snapshot on the server;
  game state needs the client to run animation, particles, debris and HUD code it does not have; compression needs a compressor in the
  builds (section 10).
- **Spectators first** (no input, no prediction: a phone watching a fight costs drawing only), **then players** (inputs into the server
  clock, the camera turned locally, presses echoed: #305 design C), **then switching tiers** (drop-in's state transfer turns a thin client
  into a tier-1 one; stopping the game turns it back).
- **The slice built with this note:** a phone-class spectator in the browser draws one world fight from the copy's snapshot stream, behind
  a flag, with no sound and no particles. Section 9.

## 1. Two tiers on one server

| | Tier 1: full game, server clock | Tier 2: thin |
|---|---|---|
| Runs | The whole game, every frame; rollback within its window | Nothing of the game during the fight; the level is loaded once |
| Receives | Sealed inputs, every seat (about 12 bytes a seat a frame) | Snapshots of the copy's game (sections 3, 6) |
| Felt delay (player) | Own round trip plus a frame, less the window (D3) | Own round trip plus about one server frame plus smoothing; the camera at once (#305 C) |
| Device cost | A full frame: 7.5 ms (Chrome) to 11 ms (Firefox) at 8 monsters on an M1 Max; players' Windows PCs 3 to 4.5 times that (#305, section 2) | Drawing only. How drawing grows with 16 and 30 monsters is not measured (more items, sprites and palettes each frame); the slice measures it at 8 |
| Who | Fast devices, fights up to 8 | Phones, slow PCs, spectators, fights past 8 |

The copy is the truth for both: tier 1 devices are checked by its hashes (D4), tier 2 devices draw it. The server clock (D3) already lets
a member fall behind alone, so a tier-2 player's inputs are proposals like any member's.

## 2. What exists

| Piece | Where | For tier 2 |
|---|---|---|
| The snapshot the renderer draws | `wotm::Snapshot` (`native/wotm_native.hpp`), collected on the game thread at the end of `hier(0, 0)` (`wotmCollectFrame`, `native/runtime/wotm_framecapture.inc`) and published to the presenter (`wotm_live::Capture`, `native/runtime/wotm_live.inc`) | What the stream carries; the presenter draws it unchanged |
| The whole scene without view culling, with a chase camera | players 5 to 8 (`Snapshot::chase`, `wotm_framecapture.inc`) | Area of interest: one capture serves every client (section 5) |
| The server's copy of every world fight | `wotm_server --sim-exe`, headless (D4) | The source of the stream; headless leaves capture off today (it turns on with the first present) |
| Drop-in: the copy donates its state, a joiner restores and catches up | `native/runtime/wotm_dropin.inc`, `ONLINE` "Drop-in" | Switching tier 2 to tier 1 (section 7) |
| Watchers: a seatless connection that gets every input | `ONLINE` "Watching" | The thin spectator is a watcher that gets snapshots instead |
| The connection drained check | `Server::caughtUp` | Sending a thin client only the newest snapshot it can take |
| Bytes per piece, cuts, a stream model | scale measurements (b), (c); `tools/scene_bytes.py`, `tools/scene_cut.py` | Sizes in section 6 |

## 3. What the stream carries

**Version 1 (the slice):** the published `wotm::Snapshot` of view 0 of the copy, every frame, as a flat record:
- draw items (`items`, `sky`, `overlay`, `hud`, `hp`, `hpOverlay`): matrix, node, draw state; a skinned item's 31-matrix palette once per
  palette block;
- debris sprites (`sprites`), shadow casters (`shadows`), fades (`screenRects`), HUD polygons (`screenPolys`), health-icon anchors
  (`anchors`);
- lights, fog, the game camera, the view context, the frame number, the pause flag.

Left out of version 1: particles (`fx` and the particle RAM copy `fxRam` they draw from: the presenter reads them from RAM), lens flares,
the font hooks' text, photo mode's lights and emitters, other views and the chase view. The presenter draws without them.

**Version 2 (bandwidth):** area of interest, quantization and compression (section 5, 6); particles as a list of live particles
(position, age, packet) the presenter draws from, instead of RAM; text as quads; sound events per listener (section 8).

**Version 3 (game state, Lane's call, section 10):** one transform and an animation state per monster, a transform per moving object,
spawn events for particles and debris. The client computes palettes, particles, debris and HUD itself. About 10 times smaller again, but
the client needs the game's animation, particle, debris and HUD code running outside the game (it runs only inside the full frame today).

## 4. Drawing a monster from the stream

A frame on a thin client:
1. **Once per fight:** boot and load the fight's level from the MATCH line, as a watcher does (stage, monsters, costumes, mods: the
   same files in the same order, so every `HierObject`, texture and `.RTX` lands at the address the copy has). Check it: the client hashes
   its loaded file table (`fileStatus`) and the copy sends its own with the first snapshot; a mismatch refuses tier 2 for that fight
   (est 50 lines).
2. **At the fight's first frame** the game thread stops simulating (the drop-in boundary where a joiner keeps its first frame) and loops:
   take the newest streamed snapshot, decode it, publish it (`Capture::publish`). The presenter draws it as it draws a local capture,
   with the client's frozen RAM for meshes, textures and `.RTX` palettes.
3. **What the presenter still reads from RAM** is the static part of the level (meshes, texture uploads, palettes): it does not change
   during a fight. Anything it reads that the game changes during a fight is a gap the slice shows (version 1 leaves particles out for
   this reason); the slice's proof compares a thin spectator's picture with a full watcher's of the same frame.

So a thin client reuses: the loader, the renderer, the presenter (and in the browser its pacing, the display phase and the WebGL path);
it adds a decoder and a loop.

## 5. Area of interest

A thin client follows one monster (a player its own; a spectator the one it picks). The scale model sent, per client:
- at full rate: items, sprites and particle systems within `near` of the followed monster (600 units in the measurement);
- every 4th frame, staggered: those within `far` (1500);
- always: the HUD, the shadows, every monster's transform, the camera, lights and fog.

Measured on Central (the worst case: everyone is near everyone): 6.4 to 3.7 Mbit/s at 8 monsters; 19 to 12.5 at 30 (est). Two things the
model did not have to build, and the design does:
- **The collection depends on the camera.** The level of detail, the transparent version of a building between the camera and its
  monster (`Scene::nativeEye`) and the particles' projection (`Snapshot::fxCam`) are chosen for one camera; the model used view 0's for
  every client. So either the copy collects once per followed seat (CPU per distinct seat followed: the chase view for players 5 to 8 is
  one such collection), or those choices move to the client (est 300 to 600 lines more). To measure before choosing.
- **Item identity.** "Every 4th frame" needs the client to keep a scene between messages with stable ids per item; a snapshot is a flat
  list rebuilt every frame (its order shifts, which is why the scale measurements' XOR delta gained little). The client keeps the items
  it got and the server sends changes by id (est 300 to 500 lines, both sides).

## 6. Size per piece

**Bytes** (scale measurements (b), raw per frame, 12 monsters at 30 Hz; the slice measures its own):

| Piece | Raw bytes a frame | In version 1 | Cut that applies |
|---|---|---|---|
| Draw items (293) | 37.5 KB | yes | area of interest, quantization (matrix to 3 x 24-bit position, 32-bit rotation, scale byte) |
| Debris sprites (434) | 32.5 KB | yes | area of interest, quantization; game state: spawn events |
| Palettes (12.4 blocks of 2 KB) | 25.5 KB | yes | quantization of the bones; game state: animation state (size unknown) |
| Particles (31 systems) | 23.3 KB | no | a compact list; game state: spawn events |
| Photo-mode lights | 6.3 KB | no | never streamed |
| Shadows | 4.0 KB | yes | always sent in the model |
| HUD and text | 2.9 KB | yes (text no) | none needed |
| Camera, lights, fog, fades, anchors | under 1.5 KB | yes | none needed |

Compressed against the previous frame (zstd), the whole snapshot is 11.2 KB a frame in a 1 vs 1 at 60 Hz (5.4 Mbit/s), 23.5 KB at 8
monsters (5.7 Mbit/s), 35.8 KB at 12 (8.6 Mbit/s). Per client with every cut, 8 monsters: about 2 Mbit/s (render snapshot) or 0.28
(game state).

**Code** (lines, est):

| Piece | Lines | Phase |
|---|---|---|
| Snapshot codec (record, decode, tests) | 500 to 800 | slice |
| The copy captures and sends when a thin client watches | 150 to 250 | slice |
| Server: the stream message, thin watchers, newest-frame sending | 250 to 400 | slice |
| Thin client: stop at the first fight frame, decode and publish loop | 200 to 400 | slice |
| Page: a thin spectator, the flag; proof script | 300 to 450 | slice |
| Area of interest (per-client filter, item ids and a kept scene on the client; section 5) | 600 to 1,000 | version 2 |
| Quantization; compression (a compressor in the native and web builds, section 10) | 300 to 500 | version 2 |
| Particles as a list, text as quads | 300 to 600 | version 2 |
| Sound events per listener | 500 to 1,000 | version 2 |
| Thin players: inputs on the clock, local camera, press echo (#305 C) | 800 to 1,500 | players |
| Switching tiers (drop-in from a thin client; stopping the game) | 300 to 600 | players |
| Game state (version 3): client-side animation, particles, debris, HUD | 5,000 or more | Lane's call |

## 7. Switching tiers

- **Tier 2 to tier 1:** a thin client already has the level loaded. It asks for the fight's state as a joiner does (the copy donates it,
  D4), restores it, catches up on the sealed inputs and from then runs the game; the stream stops. A spectator becomes a full watcher
  the same way; a player keeps its seat (its inputs already go to the clock).
- **Tier 1 to tier 2:** the device stops its game at a frame boundary and the server starts its stream; nothing else changes for the
  others (the clock never waited for it).
- **Who picks:** the device, from its measured frame cost (`affordableWindow` measures it today) and the fight's monster count; a phone
  starts at tier 2.

## 8. Players after spectators

A thin player sends inputs as proposals on the server clock (only clock fights take thin players: in lockstep everyone needs every
input) and draws the stream that follows its own monster. #305 design C adds the parts that do not change the game: the camera turned
locally from the mouse or stick (the copy keeps turning its own from the same input), an immediate echo for a press, smoothing between
server frames. Sound: the game mixes each sound for one listener, the camera or the monster (`calcDualMonoMixVolPan`,
`gUseEarsOnMonster`), so the copy's mix is right for one view only; the copy sends sound events with a position and each client places
them for its own camera (version 2).

## 9. The slice

A **phone-class spectator** (the browser, a phone-sized viewport, no game code during the fight) draws one world fight from the copy's
snapshot stream:

- **Flag:** `wotm_server --thin-stream` (world fights with `--sim-exe`); a client asks for it in its lobby greeting (`HELLO ... thin=1`
  at wire level 7), so its `WATCH` gets `MATCH ... thin=1` and its game runs with `WOTM_THIN=1`. Off by default; other watchers and members
  unchanged. Not with `--spectate-delay`: the drawing is live, and the delay is there against ghosting (a thin client there watches as a
  plain one).
- **The copy** runs with `WOTM_THIN_STREAM=1` whenever the flag is on: it captures and records view 0's snapshot every frame (seat 1's
  camera: the copy plays `WOTM_LOCALPLAYER=1`) and sends it to the server, watched or not.
- **The server** keeps the newest frame and sends it to each thin watcher whose connection has nothing left in the server's own queue
  (`caughtUp`), so the server never queues more than one frame for it; the kernel's and the proxy's buffers can still hold some. A frame
  must fit the WebSocket send cap (`LineSocket::kMaxQueued`, 256 KB, past which the connection closes), so frames are capped below it.
- **The thin client** loads the level, stops at the first fight frame, and publishes each received snapshot; no particles (the street
  crowd is one of them), no sound, no game text, and always seat 1's view in version 1 (a full watcher picks seats with the keys).
- **Proofs:** net unit tests (the codec round trip, the relay); a world fight with native members and the copy, and a thin spectator in
  real Chrome with a phone viewport (muted): it draws the fight (screenshots next to a full watcher's), its frame rate and CPU per frame,
  the bytes a second it receives, the copy's added cost per frame.

## 10. Decisions for Lane

1. **Tier-2 players on the render snapshot or on game state.** The render snapshot reuses the renderer; with area of interest,
   quantization and compression it is about 2 Mbit/s per client at 8 monsters and 5.6 at 30, which for a 30-player all-thin fight at 30
   monsters is about $7.50 an hour of egress (scale measurements, at their $0.10 a GB, a price still to check). Game state is about 0.3 to
   0.5 Mbit/s per client at 30 monsters ($0.40 to $0.70 an hour) but needs 5,000 or more lines of client-side animation, particle, debris
   and HUD code whose feasibility is unknown. Spectators and the slice need neither decision. My recommendation: the render snapshot for tier 2,
   game state only for the pieces that measure biggest (palettes, debris) once players exist.
2. **A compressor in the builds.** The best measured scheme is zstd with the previous frame as dictionary (half of compressing a frame
   alone); the native and web builds have no compressor today (the page's zip code uses the browser's `CompressionStream`). Vendoring zstd
   (BSD) is a new third-party dependency in the native and web builds.

## 11. Measured (the slice)

On the M1 Max, the slice as merged (PRs #328 and the game part), 8-monster world fights at 30 Hz with two Chrome members, a
Firefox member and a native one, the copy on this Mac, and a thin spectator page in real Chrome with a phone viewport (390 x 844,
touch, mobile), muted (`tools/browser_mp_test/server_copy.mjs --thin`, `heavy-run --exclusive`; and the same on the server clock
with `--clock`):

- **The thin page draws the fight** from the copy's frames at 29.6 to 30 frames a second, through new rounds, with no game of its own
  (no state hashes), decoding a frame in 0.13 to 0.16 ms. Both runs: 16 of 16 checks.
- **The copy** spends 0.17 to 0.25 ms a frame recording, frames of 118 to 173 KB (the largest 218 KB); its own frame costs 14 ms of
  process CPU, so recording adds under 2%.
- **The stream is raw**, 30 to 40 Mbit/s for the page. Leaving the draw items' unused lights out cut it by about 10%: items are not
  where the bytes are (debris sprites and palettes are), which is where quantization and compression go next (sections 3, 6).
- **The round trip on one machine** (`WOTM_THIN_SELFTEST=1`, every frame drawn from its recorded bytes): no frame came back
  different; the picture is the game's but for what version 1 leaves out (particles, among them the street crowd, and game text).
- **What the review found** (a fresh Claude reviewer while Neon was signed out; Neon re-review pending): the game's frame counter
  starts again every round, so frames are numbered by the copy; a frame bigger than what a WebSocket may queue goes a part at a time;
  hostile counts never make room for themselves; another build's layout is refused; the runtime's freeze watchdog is fed the
  drawn frame's number.

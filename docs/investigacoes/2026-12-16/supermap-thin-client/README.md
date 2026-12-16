# Super map: a 128 MB thin client for big-map stages (2026-12-16)

The next step after the big arena (`docs/investigacoes/2026-12-16/supermap-phase2-arena/README.md`, #489) and the admission refusal
(#498). A stage whose level patch asks for the big map loads only in a game with 128 MB of RAM. The server's copy has it; every player's
game has 64, so the server refuses them those stages. Lane's direction: players reach a big map through the copy's stream, and a thin
client sees its area of interest. This note says what such a client needs and what the first slice is; it was written before the code.

## What a thin client needs from a big-map stage

A thin client (`docs/investigacoes/2026-12-06/thin-client/README.md`, `native/runtime/wotm_thin.inc`) runs no game during the fight. It
still loads the fight's level as any member does, then draws each streamed frame against its own RAM: a draw item names its mesh by
guest address (`DrawItem::node`), and the meshes, texture uploads and `.RTX` palettes are the client's own, loaded once. The stream
carries matrices, skin palettes, particles, the HUD, the camera and the lights, not geometry.

So the stream alone is not enough: the client needs the stage's static geometry at the copy's addresses. On a big-map stage that means
the moved tables (`texInfo` at `0x7E06000`, which the drawing reads) and the level patch's big arena (`0x6E00000..0x7E00000`, where
the props' and copies' nodes live). Both sit above 64 MB: only a 128 MB runtime holds them. A 128 MB client loads them the way the copy
does, by arming the same gate at the match setup (`wotm_bigmap.inc setStage`: the stage's patch says `"bigMap": true`, and the runtime
has the RAM), so the same mods give the same bytes at the same places.

Streaming the geometry instead (assets by id, Approach C2 of the super map design) removes the need for 128 MB but is a different
protocol and a different renderer input; it is not this step.

## How the client says it has 128 MB

The lobby HELLO carries `ram=<MB>` (#498); a HELLO without it means 64. The game itself never says HELLO: the page (`web/lobby.js`),
`tools/net_lobby.py` and the launcher do, then start the game with the match's environment. So the builder of the HELLO must know the
game's RAM:
- **Native:** the 128 MB game is the existing server-copy build (`tools/setup_server_build.sh`, `runtime/build_server`, CMake
  `WOTM_GUEST_RAM_MB=128`): the same code and simulation id as the 64 MB one, with a window like any other. `net_lobby.py` gets
  `--ram <MB>` for it. A later step can read the size from the build itself instead of a flag.
- **Browser:** a second wasm built with 128 MB of guest RAM, and a page that loads it for a big-map world and says `ram=128`. Not in
  this slice.

## Memory on phones

The guest RAM is one block of the page's memory: 128 MB instead of 64 adds 64 MB to every page that loads the 128 MB build. Desktop
browsers take it. Phones are the risk: a mobile Safari or Chrome tab that already holds the 64 MB build, the renderer's buffers and
the stream may be killed past a few hundred MB. Two things keep the cost down when the browser build comes: only big-map worlds load
the 128 MB wasm (everything else keeps today's), and a thin client never needs the game's own particle shadow pool sized to the whole
RAM (`Particles::shadowRam`, `wotm_thin.inc particleRam`), which should be capped to the 32 MB the particles live in before a phone
loads 128 MB. Measure on a real phone before offering the 128 MB page there.

## Watch or play

Thin players already exist (wire level 10, `docs/ONLINE.md` "Thin players"): a member that runs no game holds a seat on the server
clock, sends its pad samples, and draws the copy's stream of its seat. Nothing in that path depends on the stage, so a 128 MB thin
client can play a big map as a thin player from the start, not only watch. A 128 MB game could even play as a full member (tier 1):
it arms the same gate as the copy, so its state matches. That costs a whole simulation per player on a stage built to be heavy, so the
thin player is the default; full members on 128 MB stay possible but are not the goal.

## The first slice (this PR)

The smallest useful step: a native 128 MB thin player plays a big-map world fight through the stream.
1. `tools/net_lobby.py --ram <MB>`: the HELLO says `ram=<MB>`; with 128 the server admits the client to a big-map stage.
2. A check, `tools/bigmap_thin_check.sh`: a local server (world, copy, server clock, thin stream, `--bigmap-stages`) on a stock city
   whose mod patch asks for the big map; a native thin player from `runtime/build_server` joins with `--thin --ram 128`, loads the stage
   with the gate and the big arena, and draws the copy's frames; a 64 MB client is refused the same world.
3. Docs: how to play a big map from the native build (`docs/ONLINE.md`).

Next steps after it: the browser's 128 MB build and its page switch, the particle pool cap, the thin client's load check covering the
level patch's arena (beside the file table), and reading the RAM size from the build instead of a flag.

## Result

`sh tools/bigmap_thin_check.sh --mods <a mods folder whose CENTRAL patch says "bigMap": true>`, 128 MB build `wl-985c7f4a1a50584f`:
- a 64 MB client (no `--ram`) is refused the world with `bigmap-ram this world's city, stage 1, is a big map ...`;
- the copy and the thin player both turn the big-map gate on and apply the patch with the moved table's 2048 Interactives;
- the thin player holds seat 1 of the 8-seat fight on the server clock (`WOTM_THIN=1`, `WOTM_NETCLOCK=1`) and draws the copy's frames:
  `[thin] frame 300: 300 frames drawn in 10.0 s (30.1 a second), 4775 kbit/s on the wire`, play 0.22 ms a frame, none refused.

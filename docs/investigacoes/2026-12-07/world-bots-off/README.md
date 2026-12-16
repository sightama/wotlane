# Global world: "bots off" design note

Date: 2026-12-07
Base: `origin/wip/browser`

Lane's request: when the first player joins the global world (`WRLD`) and starts the `--world-wait` countdown, give them a button/setting to turn bots off. Reason: friends may show up later, and bot monsters are annoying when nobody else is there.

## Current engine constraints

- **Fixed monster array at stage load.** `userintMainDirect` (`native/runtime/wotm_overrides.cpp`) sets `m_numPlayers = min(WOTM_PLAYERS, 4)` and `m_numAIs` once on stage load. The game cannot load a new monster model or allocate a new monster slot mid-fight without reloading the stage.
- **Seats 1-4 vs seats 5-N.** In `Server::startMatch` (`native/net/wotm_net_server.cpp`), a drop-in world fight (`m->dropIn`) always seats all `cfg_.maxPlayers` (8 by default, up to 16 with `--players`). Unoccupied seats in 1-4 are listed in `WOTM_NETBOTS`, which sets `g_aiVsAiMask` (`wotm_overrides.cpp:3290`) and runs them under game AI for the entire fight; they are never takeable (`Server::kFirstTakeableSeat = 4`). Unoccupied seats in 5-N are pad-AI slots (`wotm_multi.inc`) that switch per frame between AI and pad based on `PadState::kBotMark` (`wotm_lockstep.hpp`). Extra monsters from `--world-monsters > seats` are game-only AIs past the seats.
- **Alone in the city already works.** `wotm_overrides.cpp:3256` already supports `WOTM_PLAYERS=1` and `WOTM_MATCH=<monster>,<stage>` ("alone on the stage, no AI").
- **Simulation id (`tools/build_id.py`).** `wotm_net_server.{hpp,cpp}` are `SERVER_ONLY` (changes do not fork the sim id). `wotm_net_proto.hpp`, `wotm_confighash.hpp`, `wotm_multi.inc`, `wotm_overrides.cpp`, and `wotm_world.inc` are all in `SIMULATION` (any edit forks the sim id and requires rebuilding native, wasm, and the server copy).
- **World rotation auto-rejoin already exists.** `Server::rotateWorld` sends `WORLD WRLD rotating ...` and `Reject world-rotating ...`; `web/front.js` saves identity with `storeWorldRejoin` (`web/world.js`), reloads, and rejoins automatically (retrying `world-busy` up to 10 times).

## 1. Options for what "bots off" means

### Option (a1): Seat only the humans, no drop-in (late joiners wait)

`startMatch` sets `players = humans`, `m->dropIn = false`, no bot seats, no `--world-monsters` extras.

- **Lines of code:** ~100 LOC (server ~50, web ~50, runtime 0).
- **Sim id / wire level / config hash:** Zero runtime or config-hash changes. Sim id unchanged unless `kWire` is bumped in `wotm_net_proto.hpp` (see Wire note below).
- **Drop-in and server copy:** Drop-in is off for the fight; late joiners get `ERROR world-busy` until everyone leaves or the fight rotates (default 600 s). Non-thin mid-fight watchers get `watch-unsupported` (thin spectators still work). Server copy (`--sim-exe`), server clock, and seated thin players work with `players = humans` (low CPU).
- **Gameplay oddities:** Clean empty city and 60 Hz for 1-2 humans, **but fails Lane's reason** because friends who arrive after the 15 s countdown are locked out for up to 10 minutes.

### Option (a2): Seat only the humans; restart the fight on the same city when a friend joins

`startMatch` seats only the humans (`players = humans`, `m->dropIn = false`, no `--world-monsters` extras). While the running fight has `botsOff` and `fighters < maxPlayers`, a mid-fight `JOIN WRLD` triggers a restart on the same stage (same path as `rotateWorld`: `WORLD WRLD restarting stage=<city> next=<city>` and `Reject world-restarting ...`). Existing fighters auto-rejoin via `storeWorldRejoin` (with a short countdown or immediate restart), `botsOff` stays sticky until the world truly empties after a grace window (or is carried by the incoming joiner), and the friend joins the fresh fight with them.

- **Lines of code:** ~200-260 LOC (server ~130, web ~80-110, runtime 0).
- **Sim id / wire level / config hash:** Zero runtime or config-hash changes. Sim id unchanged if we avoid editing `wotm_net_proto.hpp` (see Wire note below); forks sim id only if `kWire` is bumped to 11.
- **Drop-in and server copy:** No snapshot transfer needed. Every mid-fight joiner tears down the match, restarts the server copy (`--sim-exe`) with the new human count, and reloads existing fighters' and watchers' pages (~5-10 s). Works with `--server-clock`, thin spectators, and thin players at match start. Non-thin watchers can still join from frame 0 on restart. Needs a simple cooldown (e.g. 15-30 s) so join/leave spam cannot repeatedly reset an active fight.
- **Gameplay oddities:**
  - Empty city with zero bots and zero statues; 60 Hz for 1-2 humans; lowest CPU on clients and server copy.
  - All 8 seats (including seats 2-4) are available for friends, instead of capping a solo starter at 5 humans (seat 1 + seats 5-8).
  - Tradeoff: every friend arriving mid-fight resets city destruction and kill/grow streaks and causes a ~5-10 s reload for everyone already in the city. Fine when 1 player was roaming alone; noticeable if 2+ friends are already fighting and a 3rd arrives later.

### Option (b1): Keep drop-in seats, server sends neutral inputs instead of bot inputs (motionless statues)

`startMatch` still sets `players = cfg_.maxPlayers` (8) and `m->dropIn = true`, omits `--world-monsters` extras, and sets `m->bots = ""` (empty, identical to an 8-human world fight). On the server, unoccupied seats stay `s.bot = true` (so `takeableSeat` still hands seats 5-8 to drop-in joiners), but `fillBots`, `sealFrame`, and `onReady` send `PadState{}` (neutral, no `kBotMark`) instead of `PadState::botInput()`. Because `WOTM_NETBOTS=""` is set-but-empty: `g_aiVsAiMask` stays 0 (`wotm_overrides.cpp:3290`), `g_takeable` stays true (`wotm_multi.inc:85`), and `wotm_dropin.inc:87` stays enabled.

- **Lines of code:** ~100-130 LOC (server ~50, web ~50-70, runtime 0).
- **Sim id / wire level / config hash:** Zero runtime or config-hash changes (reuses the existing `WOTM_NETBOTS=""` path). Sim id unchanged unless `kWire` is bumped.
- **Drop-in and server copy:** Full seamless drop-in works unchanged (seats 5-8, donors, server copy, server clock, thin spectators, thin players, mid-fight watchers). Leaving hands seat 5-8 back to neutral/idle.
- **Gameplay oddities:**
  - **7 motionless statue monsters stand in the arena** (3 of them in seats 2-4 can never even be taken over by drop-in).
  - Under default `--world-mods glass,grow,kills`, players can punch the statues for free kills and max `grow` size before friends arrive.
  - Still runs 8 monsters at 30 Hz (same CPU cost as a full 8-player fight), and caps drop-in at 5 humans total if 1 player started alone (seats 2-4 stay permanently idle).

### Option (b2): Keep drop-in seats, engine hides/parks unoccupied bot seats until a human takes them

`startMatch` keeps `players = cfg_.maxPlayers` (8) and `m->dropIn = true` (no `--world-monsters` extras), and passes a new flag (e.g. `MATCH bots_off=1` -> `WOTM_NETBOTS_HIDE=1`, added to `wotm_confighash.hpp`). In the runtime (`wotm_multi.inc`, `wotm_overrides.cpp`, `wotm_world.inc`), unoccupied seats (1-4 permanently, 5-N while `g_seats[k].ai == 1`) are parked: hidden (`hierSetCsDrawMe(0)`, `setShadowOnOff(0)`), invulnerable/out (`m_out = 1`, `takeDamage` ignored, `Monster::update` / collision / lock-on / enemy bars skipped). On the frame `kBotMark` clears (a human takes over seat 5-N), the monster unparks and spawns fresh at full health; when the human leaves (`kBotMark` returns), it parks again.

- **Lines of code:** ~280-380 LOC (server ~60, web ~60, runtime ~160-240 + native determinism/rollback/drop-in tests).
- **Sim id / wire level / config hash:** **Forks the simulation id** (edits `SIMULATION` files), adds an env var to `wotm_confighash.hpp`, and bumps `kWire` to 11 in `wotm_net_proto.hpp` (clients below 11 cannot join a parked-bots fight). Requires rebuilding native, wasm, and server copy and deploying together.
- **Drop-in and server copy:** Full seamless drop-in with zero reload (donors, server copy, server clock, thin spectators, thin players, mid-fight watchers all work once updated to the new build). Parked state lives in `seatsPiece` (already in the rollback snapshot).
- **Gameplay oddities:**
  - Empty city when alone, no statues to farm, seamless zero-reload drop-in when friends arrive, fresh spawn on takeover.
  - High engine risk: must verify every PS2 subsystem that iterates `m_monsters` (lock-on targeting, camera framing, collision, `gameResolveLifeAndDeath`, enemy bars, radar/HUD, thin-stream capture, rollback) so parked seats never cause phantom hits, camera snaps, or desyncs.
  - Still runs 8 monster slots at 30 Hz and still limits a solo starter to 5 total humans (seats 2-4 remain permanently parked).

### Summary table

| Option | LOC | Sim id fork? | Config hash? | Seamless drop-in? | Empty city (no statues)? | 60 Hz for 1-2p & all 8 seats? |
|---|---|---|---|---|---|---|
| (a1) Humans only, wait | ~100 | No* | No | No (locked out) | Yes | Yes |
| (a2) Humans only, restart on join | ~230 | No* | No | Reload (~5-10 s) | Yes | Yes |
| (b1) Server-only neutral inputs | ~115 | No* | No | Yes (seats 5-8) | No (7 statues, farmable) | No (30 Hz, max 5p from solo) |
| (b2) Engine hides/parks seats | ~330 | Yes | Yes | Yes (seats 5-8) | Yes | No (30 Hz, max 5p from solo) |

*Sim id stays unchanged unless `kWire` is bumped in `native/net/wotm_net_proto.hpp` (which is in `SIMULATION`).

## 2. Control, wire protocol, and UI

- **Who controls it:** The fighter who starts the `--world-wait` countdown (`Lobby::worldStarter`, set in `addMember` when `!l.worldCounting && !l.match && !c.watcher`).
  - Only during the countdown (`!l.match && l.worldCounting`). Once the fight starts, changing bots is refused (`ERROR the fight has already started`).
  - Non-starters and watchers are refused (`ERROR only the player who started the countdown can change bots`).
  - If the starter leaves during the countdown, control passes to the next waiting fighter (`fighters(l).front()`). If all fighters leave during the countdown (even if watchers remain), `worldCounting`, `worldStarter`, and `worldBotsOff` reset cleanly.
  - All other world settings (`stage`, `wins`, `mods`, `voice`, `watch`) and commands (`START`, `KICK`, `OWNER`) remain fixed and refused.
- **Wire protocol:**
  - Client -> Server: `SET bots=0` or `SET bots=1` (in `Server::setLobby`, when `l.world`, allow only `bots=0|1` from `worldStarter` while counting; any other key or bad state returns an `ERROR`).
  - Server -> Clients (`sendWorld`): append `bots=0` (or `bots=1`) and, while waiting/counting, `starter=<name>` to the `WORLD` line, e.g.:
    `WORLD WRLD waiting seats=1/8 stage=9 start_in=14 bots=0 starter=Ana watching=0`
  - **Wire-level note (`kWire` vs sim id):** `docs/ONLINE.md` ("Wire versions") says `kWire` moves when an optional field is added, but `wotm_net_proto.hpp` is in `SIMULATION` (`tools/build_id.py`), so bumping `kWire` to 11 forks the simulation id. Existing web clients at wire 2-10 parse `WORLD` via `parseLine` + `parseWorld` (`web/lobby.js`), which safely ignores unknown `key=value` fields (similar to how `SETTINGS ... voice=0` was added without bumping `kWire`), and native clients have `wire=0` and never receive `WORLD`. For an engine option like (b2), bumping `kWire=11` comes for free with the sim-id fork; for a server+web option like (a2), keeping `kWire=10` avoids a sim-id fork and lets the server + page deploy without rebuilding wasm/native/sim-exe.
- **World page UI (`web/index.html`, `web/front.js`, `web/world.js`):**
  - On the world waiting card (`showWorldCard`), add a toggle button `#worldBots` in `.actions` next to `#leave`, styled like `#voiceToggle`:
    `<button id="worldBots" type="button" hidden aria-pressed="true">Bots: on</button>`
  - Visible only while `!w.fighting && !w.rotating && !spectating && w.starter === myName`. Clicking sends `SET bots=0` or `SET bots=1` and updates on the next `WORLD` line.
  - Hidden for other waiting fighters and watchers; `worldStatusLine` appends ` Bots off.` whenever `w.bots === false` (leaving the default `Bots: on` text unchanged).
  - For (a2), `worldSummary` on the front panel still shows the fight as joinable when `w.count < w.max` (for a bots-off fight, `lobbyLine` reports human count `< max`, so friends see e.g. `1 of 8 fighting. A fight is on: join takes a free seat.` and clicking Join brings them in).

## 3. Recommendation

**Recommend Option (a2): seat only the humans, and restart the fight on the same city when a friend joins mid-fight.**

Why (a2) over the others:
1. **Matches Lane's goal cleanly:** When alone, the city is truly empty (no annoying bots, no motionless statues, no free kill/grow farming), runs at 60 Hz instead of 30 Hz, and uses minimal CPU on both the browser and `--sim-exe`.
2. **Friends who show up later can actually join, up to all 8 seats:** Unlike (a1), friends are not locked out until rotation. Unlike (b1)/(b2), seats 2-4 are not wasted, so a solo starter can end up in a full 8-human bots-off fight.
3. **Zero engine/desync risk and zero simulation-id fork:** Reuses the existing `rotateWorld` + `storeWorldRejoin` reload flow with no PS2 guest memory hooks, no rollback/lock-on/collision edge cases, and no wasm/native/server-copy rebuild required.
4. **Honest tradeoff:** A mid-fight joiner triggers a ~5-10 s reload and resets the stage/streaks for players already in the city. We should include a short restart cooldown (e.g. 15 s) or keep the restart countdown short (e.g. 3 s while rejoining) so joining feels snappy and cannot be grief-spammed.

If seamless zero-reload drop-in during multi-human fights is more important than 60 Hz / 8-human seats / avoiding a sim-id fork, **Option (b2)** is the right alternative (with higher scope and full native + wasm + copy verification).

### Questions for coordinator before Phase 2
1. Confirm option: proceed with **(a2)** (humans-only + restart on mid-fight join), or prefer **(b2)** (engine-parked drop-in seats) or **(b1)** (server-only neutral statues)?
2. If **(a2)**: should we keep `kWire=10` (avoid touching `wotm_net_proto.hpp` so the simulation id stays unchanged, sending `bots=`/`starter=` on `WORLD` to wire >= 2 like `SETTINGS voice=0`), or bump `kWire=11` in `wotm_net_proto.hpp`?

## 4. Option (b2) in detail: parked seats (2026-12-16)

Lane delegated the choice on 2026-12-16: build (b2) behind a server flag while prod keeps (a2), and he confirms before it ships (it
needs a simulation id release). This section is the design the code follows.

### 4.1 Seating

- A server flag, `wotm_server --world-park-seats`, turns it on. Without it a bots-off fight is (a2) as today, byte for byte.
- With it, a bots-off world fight whose members all know parked seats (wire level 13, see 4.6) is a drop-in fight
  (`Match::dropIn`), seated like a bots-on one: `players = maxPlayers`, humans in seats 1 to h, every other seat a bot seat
  (`Slot::bot`, the server's bot inputs with `PadState::kBotMark`), no `--world-monsters` extras. `Match::parked` marks it and the
  `MATCH` line says `park=1` (the page and `tools/net_lobby.py` turn it into `WOTM_NETPARK=1`, which is in the config hash).
- A joiner takes a free seat 5 to N with the drop-in path (state from the copy or a member, the donor rules of #492, the late copy of
  #485 included, since the fight is `dropIn`): no restart. `restartBotsOff` applies only to a bots-off fight that is not parked.
- If any member is below wire 13 when the fight starts, the fight is (a2) as today (logged), as a member without the server clock
  gets lockstep.

### 4.2 Park and unpark

A seat is parked on a frame when its input for that frame carries the bot mark and the fight is parked (`WOTM_NETPARK=1`). Every PC
reads the same inputs, so every PC parks and unparks a seat on the same frame, as `wotm_multi` already switches seats 5 to 16 between
the AI and a pad (`wotm::seats::update`).

- Seats 5 to N: parked while the seat's input has the bot mark (nobody holds it); a joiner's takeover frame clears the mark and the
  seat unparks; a member who leaves gives the seat back to the bot mark and it parks again.
- Seats 2 to 4: game players under the AI (`g_aiVsAiMask`), never takeable (`Server::kFirstTakeableSeat` = 4). In a parked fight
  they are parked for the whole fight. A seat 1 to 4 whose holder leaves goes back to the bot mark in a parked fight (`Server::dropSlot`;
  without parking it stays the player's, neutral) and parks; it never becomes takeable.
- Park (on the frame the seat becomes parked): the monster is hidden (`hierSetCsDrawMe` 0, `setShadowOnOff` 0, as
  `wotm_coop::eliminate` and the Last Monster Standing's out CPUs), its `m_playerNum` becomes 0 (retail target selection,
  `Monster::getClosestMonster*`, skips a monster whose `m_playerNum` is 0; the HUD's counts too, as `wotm_lms` relies on), it is moved
  to a fixed point far below the stage (out of every collision, lock-on range, camera frame and radar), and from then on its
  `Monster::update` and `Monster::takeDamage` are skipped (no AI, no physics, no fall, no hit).
- Unpark (on the frame a player takes the seat): `Monster::aiInit` respawns it at full health at a start point (the path a Last
  Monster Standing CPU respawns through), `m_playerNum` goes back to 2 (an AI seat driven by its pad, `wotm_multi`), it is shown, and
  the pad drives it from that frame as for any taken seat.
- `m_unkF6` (`ranDeathSequence`) is not used to park: `TheGame::gameResolveLifeAndDeath` reads it to end a round.
- The parked flags are host state in the rollback snapshot (a `parkPiece` next to `seatsPiece`), so a rollback, a joiner's state and
  the copy all hold them.

### 4.3 What touches a parked monster, and why it is safe

| Subsystem | How a parked monster stays out of it |
|---|---|
| Its own update (AI, physics, animation, falling) | `Monster::update` skipped while parked |
| Damage (punches, weapons, debris, buildings) | `Monster::takeDamage` skipped; it is also far from everything |
| Grabs and pickups (`m_target`, `m_grappler`, `m_pickup`) | on the park frame its grabs end through the game's own `StateGrapple::release(false)` (the monster it holds and the one holding it; a holder that stays goes to idle) and it drops what it carries (`dropPickup`, `dropPickupImpaler`): a holder that left would freeze its victim, a victim that left would be carried invisible |
| Homing weapons (`HomingBug` keeps its own target) | a bug homing on a seat that parks flies to the far point until its own drop conditions end it: harmless |
| Target selection and lock-on (`getClosestMonster*`, AI seek) | `m_playerNum` 0 is skipped by retail target selection |
| Monster against monster collision (`collisResolveCsToCsCollisions`) | far below the stage, no contact |
| Cameras (each PC follows its own seat; close combat framing) | no local seat is ever parked; far away for framing |
| HUD (enemy bars, counts), radar | `m_playerNum` 0, hidden |
| World rules (kills, grow, glass) | never dies, never hits; `wotm_world::standing` sees it as down-free, counted nowhere |
| Thin stream and the copy's drawing | hidden (`hierSetCsDrawMe` 0); a thin spectator never follows a parked seat: the server refuses one it asks for, and moves its followers to the first held seat when a seat parks |
| Rollback, drop-in state, repair | the parked flags are a snapshot piece; the monster's own memory is RAM like the rest |

The items in this table are verified by the tests in 4.5 (synctest finds any nondeterminism they leave), not by reading every
caller. The far point and the skipped update are what make the audit small: anything that looks for monsters by distance, by
`m_playerNum` or by update finds nothing.

### 4.4 Why a solo start caps at 5 humans, and lifting it

Seats 1 to 4 are the game's players (`m_numPlayers` is at most 4; their cameras, HUD and `PlayerDat` tables are sized for 4); seats 5
to 16 are AIs that a pad drives (`wotm_multi`). Only seats 5 to N change hands mid-fight. A fight started by one human seats them in
seat 1 and leaves seats 2 to 4 under the AI for the whole fight (parked here), so with 8 seats at most 1 + 4 = 5 humans play.

- Lift 1 (no new code): the existing `--players 16` (seats 5 to 16, `wotm_multi` kPadSeats 12): a solo start then takes up to 1 + 12 =
  13 humans. Cost: the stage loads 16 monster models, as a 16-seat world fight does today (memory on 32 MB games: #498), and parked
  seats are not cheaper than bots: measured headless on the M1 Max (2026-12-16, 30 Hz, unpaced), a 16-seat fight with 15 seats parked
  took 11.4 to 11.9 ms of process CPU per frame and the same fight with 15 bots 11.1 to 11.9 (the other monsters still look at every
  slot each frame: EnemyInfo, the collision and target loops).
- Lift 2 (not in this change): letting a player seat (2 to 4) change hands mid-fight needs the player-seat side of
  `wotm::seats` (the AI-vs-AI mask per frame, the player's camera and HUD on every PC). It would let a solo start reach the full
  seat count; it is a separate step.

### 4.5 Tests

- Synctest (`tools/synctest.sh`, rollback every frame): a parked fight with 2, 5 and 8 humans that join and leave mid-fight. Offline
  there is no server, so a test-only plan (`WOTM_SEATPLAN=<seat>:<from>-<to>,...`, offline only) gives each seat the bot mark outside
  its windows and a moving pad inside them.
- Net tests (`wotm_net_test`): a parked bots-off fight seats a joiner with no restart and everyone's frames go on; the late copy starts
  in a parked fight; a member below wire 13 keeps (a2).
- Native (`tools/copy_selftest.sh --park`): a joiner and a late copy in a parked fight, every member's state frame by frame equal to the
  copy's.
- Flag off byte-identical: the same fight (seed, inputs) with and without this change, `WOTM_STATEHASH` per frame identical
  (`tools/statediff.py`).

### 4.6 Wire and simulation id

`kWire` is 12 today (11 is the wide seats, 12 stream-first joins), so parked seats are wire 13 (`proto::kWirePark`). Raising `kWire`
and adding `WOTM_NETPARK` to the config hash fork the simulation id: native, wasm and the copy are rebuilt and deployed together, and
the server flag stays off in prod until Lane says yes.

## 5. Lifting the solo-start cap (2026-12-16, design only)

A parked fight started by one human takes at most 5 humans on 8 seats (13 on 16). This section weighs two ways to lift it, for Lane to
decide together with section 4.

### 5.1 Why the cap

- The game has at most 4 players: `userintMainDirect` (`wotm_overrides.cpp`) sets `m_numPlayers = min(WOTM_PLAYERS, 4)`, and every seat
  past 4 is an AI (`m_numAIs`). The game's per-player tables are sized for 4: cameras, HUD, `PlayerDat`, tokens, sound events.
- Seats 5 to 16 change hands at a frame: they are AIs that a pad drives (`wotm_multi`: `padAI`, `initSeats`, `aiUpdateInputsFromPad`,
  `wotm::seats`), and the code fixes that base at 4 (`m_monsters[4 + k]`, controller `4 + k`, `seats[4 + k]`, the chase HUD for
  "players 5..16").
- A player seat with no human at the start runs under the AI for the whole fight (`g_aiVsAiMask`, decided at load, which hooks
  `setAIMonster` and `aiInit`). It never changes hands, so in a parked fight it is parked for good (`Server::kFirstTakeableSeat` = 4).

### 5.2 Option A: player seats change hands mid-fight

A joiner takes seat 2, 3 or 4 as a game player.

- **What it needs:**
  - the AI-vs-AI mask per frame, from the seat's bot mark (as `wotm::seats` does for pad seats);
  - the player's Ai object, made at load by `setAIMonster`, handed back and forth, with its damage factor;
  - on the taking PC, the game's view of that player (its camera, HUD and the modern orbit camera, which is for seats 1 to 4 only:
    `wotm_orbit enabled()`);
  - the per-player tables (scores, tokens, `PlayerDat`) following the new holder;
  - on the server, `kFirstTakeableSeat` from 4 to 1 in parked fights.
- **Cost:** 300 to 500 lines in the runtime, about 30 in the server, plus tests (estimate).
- **Risk:** high. Attaching and detaching the AI on a game player mid-fight is new; every per-player table and the camera and HUD swap
  must stay identical on every PC and through rollback.
- **Simulation id and wire:** a simulation id fork, the same one #507 needs if done together; no new wire level inside `park=1`.
- **Gain:** the full cap (8 of 8, 16 of 16), and joiners in seats 2 to 4 get the orbit camera.

### 5.3 Option B (simpler): the starters are the game's only players

In a parked fight the game's player count is the number of humans at the start (1 to 4) instead of always 4. Every other seat is a pad
seat, takeable mid-fight. A solo start is 1 player and 7 pad seats on 8 seats (1 and 15 on 16).

- **What it needs:**
  - `wotm_multi`'s base from 4 to `m_numPlayers`: `padAI`, `initSeats`, AI k's controller `m_numPlayers + k`, the chase HUD;
  - `wotm_padports` keeps borrowing port 7 for controllers past 8 (unchanged);
  - the player count in the game's environment: the server sends the humans at the start, which `park=1` can carry without a new wire
    level;
  - on the server, the takeable seats start at the humans at the start in a parked fight.
- **Game modes:** a solo start is the game's "1 player against CPUs" (`m_mode` 2, which also picks the AIs' costume) instead of mode 3.
  The game's 30 Hz mode (`Shell::Use30HzMode`, 3 or more players) only sets the timer ceiling, which the runtime already raises
  (`timerInit60`), and the VRAM layout. Under the fixed step, fewer players changes no timing.
- **Trade-offs:**
  - A joiner always plays a pad seat, with the classic chase camera and the runtime's chase HUD, as joiners do today. Seats 1 to 4
    keep the orbit camera, and only starters have them.
  - A starter who leaves still parks its seat for good, so after that the fight takes N - 1.
  - Friends who start together still get player seats 1 to 4.
- **Cost:** 100 to 200 lines in the runtime, about 30 in the server, plus tests (estimate): synctest plans with joins in seats 2 to 8,
  `park_selftest.sh`, native and browser joiners.
- **Risk:** lower than A. It reuses the pad-seat path that seats 5 to 16 run today. The care is in changing every "4" together; the
  audit greps are `4 + k`, `kPadSeats`, "seats 5", `kFirstTakeableSeat`, and `wotm_bigfight`'s use of the player count.
- **Simulation id and wire:** a fork (fold it into #507's release); no wire bump inside `park=1`.
- **Gain:** most of it. A solo start takes 8 of 8 humans (1 + 7) instead of 5, and 16 of 16 instead of 13.

### 5.4 Recommendation

Option B, folded into #507 before its release: it lifts the cap fully for the common case (one starter, friends arriving), reuses the
pad-seat machinery that the synctests and the native and browser runs already prove, and costs no extra simulation id release.

Option A is worth it only if joiners must get the modern orbit camera. Letting pad seats use the orbit camera may be smaller than
switching player seats (`wotm_orbit enabled()` limits it to slots 0 to 3; not verified).

### 5.5 Decision and what was built (2026-12-16)

Lane chose option B, folded into #507's release; option A is not done.

Section 5.3 was wrong about 16 seats. The game keeps its AIs in `TheGame::m_monsters[4..15]`, 12 of them, so a fight holds at most
(game players) + 12 monsters (`wotm_monsters::maxInFight`). A solo start on 16 seats with 1 game player would need 15 AIs; slots past
15 exist only with `WOTM_PAST16` in a 128 MB runtime (the server's copy), never in a 64 MB member. So the game's players are
`max(starters, seats - 12)`, 1 to 4 (`proto::parkedGamePlayers`): 8 of 8 humans on 8 seats after a solo start, and still 13 of 16 on
16 seats. Lane accepted that limit for this release.

What changed:
- **Server:** `Match::gamePlayers`, sent as `MATCH park=<n>` and the copy's `WOTM_NETPARK=<n>`; `takeableSeat` starts at seat n + 1
  in a parked fight (`Server::firstTakeableSeat`).
- **Runtime:** `WOTM_NETPARK=<n>` sets the game's players (`g_matchPlayers`), so a solo start is `m_mode` 2. Pad AI k is driven by
  seat n + 1 + k (`wotm_multi::padSeat`) and stays on the game's slot 4 + k. Every place that turned a seat into a monster or a
  view goes through `wotm::seats::slotOfSeat`: parking (`wotm_world.inc`), the chase HUD, the local view (`wotm_netstatus::localSlot`;
  `g_localView` stays the seat), the copy's thin seat frames (`wotm_thin.inc`), the result card and the voice positions. With 4 game
  players the mapping is the identity, so every other fight is unchanged.
- **Page and tools:** `lobby.js` `matchEnv` and `net_lobby.py` pass `park=1` to `4` through.

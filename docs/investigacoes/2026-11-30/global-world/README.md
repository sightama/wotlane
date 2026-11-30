# Global world: usage, one menu, an always-on world, a super map (2026-11-30)

Lane asked for four things before building anything: how much playwotm.com is used, whether the page's menu and the game's menu can be one,
what an always-on "Join global world" needs, and whether every stage can become one huge map. This is investigation and design only. No
feature code was written, nothing was deployed, the VM and Cloudflare were only read, and no game was run locally: every number below comes from
logs, code and docs.

Code references are to `origin/wip/browser` at `8151e592`, the branch the live site runs (this docs branch is cut from `master`, which lacks
the web page, quick rematch, the synctest and the tools folders named below). A cross-model review (Neon, xhigh) of the first draft found
several errors, which are fixed here; where its point stands as an open risk it is in the text.

## Summary

1. **Usage: almost none from strangers, and we cannot see page loads yet.** Since the server went up on 2026-11-12 it logged 240 lobbies and
   195 started matches in 13 active days. 228 of those lobbies are our own test harness or Lane's test names. Only 12 lobbies (9 matches, about 22 player-slots, about 18 minutes
   of play) carry a human-looking player name, from three days: 2026-11-13 (Jake alone), 2026-11-18 (Lane, Jake and a handful of friends' nicknames) and 2026-11-24 (two names). Page loads, unique IPs and countries
   are unavailable: Caddy keeps no access log and the Cloudflare token in the keychain has no analytics permission (the GraphQL call is
   refused with `analytics.read` missing). Section 1 says how to get real numbers with three cheap changes.
2. **Menus: do not merge the code, merge the flow.** The page owns everything before a match (lobby, name, saves, import, loading) and
   it has to, because an online match cannot go back to the game's menus and a finished match reloads the page. The game keeps what only it
   can draw (retail mode screens, creator and map editor panels, the in-match pause and RECOMPILED OPTIONS). Make the page's front panel
   the single main menu, with tiles that deep-link into the game's screens, and give the game's main menu "ONLINE" rows that hand back to
   the page. About 750 lines in total. Section 2.
3. **Global world: build it as a persistent room of 8, in rounds, not as one 100-player match.** The hard limits are real: 8 inputs per
   match (protocol and loader), every client simulates everything, and the server holds no game state. In a lockstep game the world lives only in
   the players' browsers, so "never shuts down" is a room that is always joinable and "resets when everyone leaves" is automatic.
   Phase 1 (about 2,100 lines, buildable now, humans only): a server-owned room on Tsunopolis, endless free-for-all in 5-minute rounds, an
   intermission where the queue gets in, a "Glass" modifier (low health) and a "Grow" modifier (power and size per kill), auto reset. Its
   weak point is that nobody can join mid-round. Phase 2 (about 1,250 lines on top of the planned replay and spectate work, about 2,950
   all in): mid-round drop-in by taking over a bot slot after a replay catch-up, plus spectators. Phase 3: many rooms plus a winner-stays
   arena with 100+ watchers. Section 3. The one unknown that could change the pitch is whether a monster can really grow (3.8).
4. **Super map: no.** All 19 stage images add up to 96.8 MiB against a runtime of 64 MiB, the loader tables top out at 1,024 interactives
   and 1,400 destructibles (the stages together have 1,582 destructibles), and the existing map tools only move, turn, remove and copy
   inside one stage. Cheaper ways to get the feeling: a stage rotation with an intermission vote, one larger
   custom stage. Section 4.

Open questions for Lane are in one list at the end (section 5).

## 1. Usage

### What was readable

| Source | Result |
|---|---|
| `wotm_server` journal on the VM (`journalctl -u wotlane-server`) | Readable, complete since 2026-11-12 (68 MB of journal, retention is not a limit yet). Lobbies, joins, matches, leaves. No IPs, no countries, no browser class outside matches. |
| `/var/log/wotlane` diag files | Readable with sudo, 7 days only. Per match timing numbers, no addresses. Not needed once the journal is read. |
| Caddy access log | Not kept: `/var/log/caddy` is empty and the Caddyfile has no `log` directive. No page-load numbers exist anywhere on the VM. |
| Cloudflare GraphQL analytics | Refused: the token (valid until 2027-11-25) lacks `analytics.read` for the zone. The REST dashboard endpoint and the rulesets call are refused too. The token only does DNS, settings and cache purge. |
| Cloud Monitoring (read-only REST) | Readable: daily CPU, bytes sent and received of the `wotlane-server` VM (the project has another VM; the first draft summed both and the numbers below filter to the right one). |

Lane's home IP and this Mac's smokes cannot be removed by address because the server never logs addresses. The split below is by player
name: the harness names (`P1`, `P2-xxxx`, `Probe*`, `Spare`, `Lister`, `Remember`, `Invitee`, `Ana`, `Bia`, `Browser`, `Mac`, `test` and
so on) against everything else. The second group is "human-looking", not proven human.

### Daily numbers (UTC days)

`stats/daily.md` has the same table; `stats/lobbies.py`, `stats/merge.py` and `stats/mon.py` regenerate it
(`python3 -I stats/lobbies.py <journal> lobbies.json`, `GCP_PROJECT=<project> python3 -I stats/mon.py > mon.txt`,
`python3 -I stats/merge.py lobbies.json mon.txt`). The VM and the server came up on 2026-11-12, so earlier days have no rows.

| UTC day | lobbies | matches started | matches with a human-looking name | distinct human-looking names | VM sent MB | VM received MB |
|---|---|---|---|---|---|---|
| 2026-11-12 | 8 | 7 | 0 | 0 | 6 | 410 |
| 2026-11-13 | 2 | 2 | 1 | 2 | 1 | 4 |
| 2026-11-14 | 6 | 6 | 0 | 0 | 941 | 2762 |
| 2026-11-15 | 13 | 10 | 0 | 0 | 476 | 98 |
| 2026-11-16 | 33 | 25 | 0 | 0 | 4528 | 242 |
| 2026-11-17 | 21 | 19 | 0 | 0 | 7728 | 184 |
| 2026-11-18 | 37 | 33 | 4 | 8 | 1992 | 207 |
| 2026-11-19 | 48 | 34 | 0 | 0 | 773 | 717 |
| 2026-11-20 | 24 | 16 | 0 | 0 | 289 | 73 |
| 2026-11-21 | 0 | 0 | 0 | 0 | 31 | 7 |
| 2026-11-22 | 0 | 0 | 0 | 0 | 26 | 8 |
| 2026-11-23 | 6 | 6 | 0 | 0 | 395 | 45 |
| 2026-11-24 | 22 | 19 | 4 | 2 | 1238 | 138 |
| 2026-11-25 | 19 | 17 | 0 | 0 | 936 | 118 |
| 2026-11-26 | 0 | 0 | 0 | 0 | 212 | 8 |
| 2026-11-27 | 0 | 0 | 0 | 0 | 735 | 25 |
| 2026-11-28 | 0 | 0 | 0 | 0 | 25 | 35 |
| 2026-11-29 | 0 | 0 | 0 | 0 | 5 | 8 |
| 2026-11-30 | 1 | 1 | 0 | 0 | 24 | 21 |

Totals: 240 lobbies, 195 started matches, 11 distinct human-looking names over the whole period (about 7 people: Lane, Jake, four or five
friends on 2026-11-18, and the two names of 2026-11-24, whom I cannot place).

### Reading it

- The only evening with more than three humans is 2026-11-18 (matches of 2, 4, 4 and 4 players on stage 9). The 2026-11-24 names played
  six short lobbies against each other. 2026-11-13 is Jake alone in a one-player lobby.
- Everything else is the harness: 8-player load runs on 2026-11-16, desync matrices, `browser_mp_test` runs, the post-deploy probes.
- No lobby from a stranger exists in the journal. A visitor who loads the page and plays offline leaves no trace in the server at
  all, so "no strangers in lobbies" does not mean "no visitors".
- The VM's egress is a weak proxy for visitors. A page load costs the VM about 17 KB while the Cloudflare edge is warm, and a cold first
  visit is about 50 to 57 MB of disc chunks, so the number depends on edge state (caches are per data center, so sparse visitors from many
  regions hit the origin more often) as much as on visitors. The big days (4.5 GB on 11-16, 7.7 GB on 11-17) are the public release days
  with cold edges and our own cold-cache test runs. 11-14 received 2.8 GB because the disc chunks were uploaded that day.
- 2026-11-26 and 11-27 sent 212 and 735 MB with no lobby, and 11-28 to 11-30 are idle (5 to 25 MB). The two days are offline play, a test
  or a crawler; nothing here tells which. Idle egress is near zero, so a rise with no lobby is worth watching.

### Getting real numbers (cheap, in this order)

1. **Count lobby connections in the server** (about 40 lines in `wotm_net_server.cpp` plus a test, with a daily summary line to the
   journal): a page that reaches the front panel connects to `/lobby` to watch the lobby list. Caddy already hands the server the
   client address as `CF-Connecting-IP`, so the server can count distinct clients per day from a hash with a daily salt that is thrown
   away, and store no address. It is an approximation: one visitor opens several `/lobby` sockets per session (watcher, host or join,
   reconnects, a reload after each match), unsupported browsers and `?WOTM_MATCH` links never connect, and an offline click looks like a
   bounce. Good enough to see a trend.
2. **Add `Analytics:Read` to the Cloudflare token** (Lane, in the dashboard), or read the dashboard once and paste the 30-day numbers. That
   gives requests, unique visitors and the country split with no code.
3. **Turn on Caddy's access log** for `/` only (JSON, with `CF-IPCountry` kept and the address dropped, 7 days). About 10 lines in
   `web/Caddyfile` (in the private coord repo) plus a journald cap. Only worth it if 1 and 2 are not enough.

### One thing worth a look on the VM

`wotm_server` itself is cheap: 2 hours 35 minutes of CPU in 4 days 23 hours, an average of 2.1% of one vCPU (it polls every 5 ms). But
the VM's CPU in Cloud Monitoring has sat at 28% to 34% a day since 2026-11-13, with or without lobbies (even 2026-11-28 to 11-30, when it
was idle). `top` shows nothing that uses it (load average 0.04). I do not understand this; one guess is that the metric is relative to a
shared-core e2-micro's small sustained share, but I have not checked. It is not urgent, but an always-on world makes idle cost matter, so
it should be understood before the machine is sized for load (see 3.9).

## 2. Menu consolidation

### The two menus today

- **The page's front panel** (`web/index.html`, `web/front.js`, `web/settings_ui.js`): name, monster, Single player, Host online, Join by
  code, the open lobby list, the lobby (stage, wins, modifiers, chat, Start), Settings (Saves, Online, Game, Display, Mods, Controls),
  creations import, the map editor entry, Send report. It exists before the wasm is loaded, so it is instant, and `boot.js` prefetches the
  disc chunks while the player is on it.
- **The game's menus** (`native/runtime/wotm_mainmenu.inc`, `wotm_optscreen.inc`, `wotm_pausemenu.inc`, `wotm_levelsel.inc`): the retail
  main menu (single player, multiplayer, options, load game, unlocks) with our rows added (RECOMPILED OPTIONS, QUIT, TRAINING, CREATE),
  the mode screens (adventure, free-for-all, endurance, elimination, minigames), the stage select with photos, the pad selection, the
  pause menu, and the RECOMPILED OPTIONS panel (VIDEO, AUDIO, FEATURES, CAMERA, MODIFIERS, CONTROLS) drawn by the native layer into a
  texture over the big screen.
- **They already share one store.** `web/settings.js` and the in-game panel both read and write the same `settings.ini` in the browser's
  file system. They differ only in the table that lists the options (`OPTIONS` in `settings.js`, `kTabDefs` in `wotm_mainmenu.inc`), so
  the same option has two labels and two hint texts to keep in step.

### What must stay where it is

| Owner | Things | Why it cannot move |
|---|---|---|
| Page | Lobby, host and join, name, chat, invite links, the world's queue | Needs text entry, the clipboard and a WebSocket before any game code runs. The game has no text entry and its menus are drawn from the retail font textures. |
| Page | Saves backup and restore, creations import, report, loading screen, disc download | File pickers, zips and a progress bar that must exist before the game does. |
| Page | The Display, Controls and Online settings a player wants before the game exists | The in-game VIDEO tab changes the same options live (resolution, render scale, anti-aliasing, frame rate), so these are on the page for timing, not because the game cannot. |
| Game | Retail mode screens, stage select, adventure flow, endurance, elimination | They are the game's own state machine; the offline game cannot work without them. |
| Game | CREATE (character creator) and the map editor panels | They draw a live 3D preview and edit game memory. |
| Game | The pause menu, "pause match for everyone", RECOMPILED OPTIONS during a match | A match is running underneath and the player cannot leave it; the panel is the only settings surface that can exist mid-match. |

### Constraints that decide it

- **An online match never goes back to the game's menus.** QUIT closes the game; a finished match reloads the page (quick rematch, #196).
  The page is therefore the permanent shell and every online entry has to be a page feature. Putting the lobby into the game's menus would
  mean booting the game (40 MB of wasm plus the first disc chunks, plus the boot movies) before a visitor can see a lobby, which is worse
  for exactly the visitors we want.
- **Determinism.** A match runs the fixed profile (`kNetKeys`) and the lobby's modifiers; menus never reach the simulation. A menu merge is
  safe as long as the world and lobby settings keep going through the config hash and the page never writes into a running match.
- **The settings split is not a problem.** One file, two views. Keeping both surfaces is right (page before the game, panel during it);
  what is missing is one option table.

### Recommendation

**One menu for the player, two implementations behind it.** Concretely:

1. The page's front panel becomes the main menu: one card, default action "Join global world", tiles for Single player, Play with friends,
   Your stuff and Settings. Each Single player entry deep-links into the game: the page starts the game with an intent
   (a proposed `WOTM_MENU=ffa|adventure|endurance|training|create` variable) and the game opens that screen directly, skipping the retail main menu and its
   "press start" screen.
2. The game's retail main menu stays for the offline path (a start without an intent) and gets two rows, ONLINE and GLOBAL WORLD, that
   hand back to the page. A loaded wasm instance cannot be torn down and restarted with the network environment, so the hand-back is
   what QUIT does today (`wotmQuit` in `web/boot.js`): reload the page with the chosen intent. Screen 1 already uses all seven rows
   (`kMaxRows = 7`: single player, multiplayer, options, RECOMPILED OPTIONS, load game, unlocks, quit), so two more rows need `kMaxRows`
   raised and the list layout checked, or the two rows fold into one ONLINE row that opens the page card.
3. One option table. Generate the in-game tab definitions and the page's `OPTIONS` from one JSON file (or have the page read the game's
   header), so a new option cannot exist in one place only.

Effort: front panel restructure in `web/front.js` and `index.html` about 250 lines plus tests; the menu intent in the game about 250 lines
(`WOTM_MATCH` skips `userintMain` entirely, but `WOTM_MENU` has to drive the retail screen state machine, including Triangle and back
navigation out of the screen it opened on); the row or rows, `kMaxRows` and the reload call about 100; the shared option table about
150. Total about 750 lines.

Simulation id: `tools/build_id.py` leaves out only drawing and measuring files, and `wotm_mainmenu.inc` is not one of them (only the menu
font, legend and prompts are). Each menu change therefore changes the simulation id, so it ships like any other change: the room drains
and the versioned builds keep the old page for people inside. Lobby compatibility is not at risk, only the deploy cadence.

Overlap to flag: Jake's character and map creators (#42, #10) live in the game's CREATE screen and the page's Mods tab; this plan only
adds a link to them and changes neither. The upstream port (PR #236 and the v0.3.0 inventory) adds rows to the same `kScreens` and tab
tables in `wotm_mainmenu.inc` (31 conflict hunks in the trial merge), so the two row additions should land after that port's menu
slices, or the same person should do both.

### Mock outline of the merged menu

```
WAR OF THE MONSTERS  (page card, one screen)
  Name [________]   Monster [ Congar v ]  (3D preview from wotm_model later)

  [ JOIN GLOBAL WORLD ]   5 fighting, round 3:12 left, 2 waiting          <- big default button
  ----------------------------------------------------------------------
  Single player     Adventure | Free-for-all | Endurance | Training | Create
  Play with friends Host a lobby | Join by code [____] | Open lobbies (3)
  Watch             Live rounds  (phase 2)
  Your stuff        Creations (mods) | Map editor | Saves backup
  Settings          Display | Audio | Game and modifiers | Controls | Online | Saves | Send report

IN THE GAME (unchanged surfaces)
  Retail main menu (offline path): Single player | Multiplayer | Options | RECOMPILED OPTIONS | Load game | Unlocks
                                   | ONLINE (back to the page) | GLOBAL WORLD (back to the page) | Quit
  Pause menu: Continue | RECOMPILED OPTIONS | Pause for everyone | Quit (back to the page card)
  RECOMPILED OPTIONS panel: same options as the page's Settings, generated from one table
```

## 3. Global world (always-on server)

### 3.1 The hard constraints, honestly

| Constraint | Value | Source | Consequence |
|---|---|---|---|
| Humans per match | 8 | `kMaxPlayers = 8` in `native/net/wotm_net_proto.hpp`; the game reads exactly 8 controller inputs; the level loader has room for 12 monster files | No 100-player match. Ever, without rewriting the input layer. |
| Monsters the engine can hold | 16 (`TheGame::m_slots`, `EnemyInfo[16][15]`) | `docs/investigacoes/2026-10-18/16_monstros.md` | Up to 16 monsters is possible if the extra ones are bots, but humans stay at 8. |
| Cost of a monster | about 1.2 to 1.6 MB of RAM each; 8 monsters about 9 ms EE per frame, against 6.2 ms with 4; pairwise checks grow with the square | same doc and `NATIVO.md` | Every client pays for every monster. |
| Frame rate with 3 or more players | 30 Hz game mode (half the frames) | `docs/ONLINE.md` | Already how 8-player matches run. |
| Device cost of 8 monsters | 7.5 ms EE per frame at 30 Hz on an M1 Max in Chrome | rollback spike, `docs/investigacoes/2026-11-16/rollback-spike/README.md` | Slower laptops and Firefox struggle; the server already drops a member who holds the match back. |
| Input delay | per player, from that player's round trip and the slowest other player's (`native/net/wotm_net_proto.hpp`); about 3 to 8 frames over the internet, and a 100 ms round trip is about 4 frames at 30 Hz | `docs/ONLINE.md` | One slow or far member raises the delay of everyone who plays with them. A global room mixes continents badly; rooms should be regional. |
| Late join | refused ("lobby is in a match; wait for it to end") | `browser_mp_test` results | Needs new work (3.6). |
| Monster identity per slot | fixed at stage load | `Shell::LoadMonstersDB`; elimination mode preloads 10 monsters | A joiner cannot pick any monster after the load unless the monsters were preloaded. A mid-round joiner gets the monster of the slot they take. |
| Server holds no game state | the server relays inputs; the game runs only on clients | `native/net` | The world exists only while clients run it (3.2). |
| Snapshot size | 39.7 MiB (1 vs 1), 46.9 MiB (8 monsters) | `docs/investigacoes/2026-11-18/rollback-synctest/README.md` | Late join by snapshot is a big transfer, and the snapshot is not proven valid across machines (see 3.6). |
| Replay catch-up speed | measured for 1 vs 1: about 2.9x real time in Chrome, about 1.5x in Firefox (roadmap A3). With 8 monsters at 30 Hz it is lower and unmeasured: 7.5 ms EE per frame on an M1 Max against a 33 ms frame is an upper bound near 4x, and an ordinary laptop is 2 to 3 times slower | roadmap A3, rollback spike | A device only catches up with a live match if it computes faster than real time, and the time to catch up is T / (speed - 1) for a match T seconds old. |

### 3.2 What "always on" means in a lockstep game

The server never simulates. The match state is whatever the clients computed from the same inputs. So:

- The room can be always on (listed, joinable, never auto-closed), but the world inside it exists only while at least one client is
  running it. When the last client leaves, the world is gone. **Lane's "the map resets when everyone has left" is therefore the default
  behavior, not a feature to build.**
- A world that is never empty never resets by itself. After ten minutes of 8-player free-for-all the city is rubble and a joiner who has
  to replay the whole history needs minutes to catch up. So the design needs **rounds** (a length cap, then a fresh stage), and that is a
  decision for Lane (question 1).
- Kill counts, sizes and health live in guest memory on each client, identical everywhere. The server never sees them. A global
  leaderboard needs clients to report events and the server to accept them only when several agree (3.7).

### 3.3 What already exists and can be reused

| Piece | State | Use for the world |
|---|---|---|
| Endless free-for-all (wins to end 0, knocked-out monsters get back up) | in the game and the lobby | The core match. |
| Modifiers (Super Jump, Fast, Turbo): bit enum, lobby text, config hash, page checkboxes, game hooks | `native/net/wotm_modifiers.hpp`, `native/runtime/wotm_modifiers.inc` | The place to add Glass and Grow. |
| `Monster::takeDamage(float, bool, Monster*)` wrapped by the cheats (`takeDamageCheat` in `wotm_overrides.cpp`; victim and attacker are both arguments) | in the tree | Damage taken and dealt scaling. Some damage arrives with a null attacker (debris, shock over time, stage hazards), which the hook must handle. |
| `Monster::incrementWinsThisGame` and `m_winsThisGame` | decompiled, `wotm::fn::incrementWinsThisGame__7Monsteri` | The kill count in the retail free-for-all, guest state. Whether it also counts for the pad-driven slots 5 to 8 (`m_playerNum` 2) is not verified (spike S1). |
| `m_maxHealth`, `m_health` on `Monster` | `include/game/game.h` | Health knobs. (`m_collisionBase` and `m_collisionScale` are not a size knob: `Monster::getCollisionDamage` returns `m_collisionBase + m * m_collisionScale`, the damage of a collision.) |
| Quick rematch: lingering lobby, tokens, ghost members, `REJOIN` | merged in `wip/browser` (#178, #196); not on `master` | A round boundary where everyone goes back to the same lobby. |
| Versioned builds and the simulation id | `/b/<page id>/`, `/b/index.json`, `tools/build_id.py` | A deploy while the world runs does not strand people who are inside. |
| Rollback synctest snapshot (state outside RAM listed, restore proven on one machine) | `sightama/rollback-hybrid-2` | Possible late-join transport later. Not needed for the MVP. |
| Roadmap A1 replays and A3 spectate (input retention, catch-up, barrier exclusion) | planned, not built | The phase 2 and 3 base. |
| Server drops a member who holds a match back | `wotm_net_holdback.hpp` | Protects the room from slow public devices, with limits (3.10). |

### 3.4 The world's rules (proposal)

- **Room:** one server-owned room per region, named WORLD. Created at server start, never owned by a player, settings fixed by the
  server (stage, mods, wins to end 0), players cannot change them. Its lobby shows in the page's list and behind the big button. A normal
  lobby takes its build from its creator; a room with no creator needs its own rule (the server's own deployed simulation id), or the
  build check is off, or the first joiner's stale tab locks everyone else out.
- **Stage:** Tsunopolis, stage 9 (`TOKYO.NGP`). 105 destructibles, 12 spawn points, 165 AI route entries (bots navigate it). Metro, the
  largest stage, already fits eight monsters with about 17 MB of headroom (`NATIVO.md`: stages load below 32 MB, monsters above), so
  Tsunopolis fits. Tokyo Deathmatch (stage 16) is a tighter alternative and a one-value change.
- **Monsters:** the 10 playable species, one per slot at most (8 slots, 10 species: no duplicates, no extra costume files). Stock roster only
  in public rooms, because created skins and mods must be identical on every client (the mod digest refuses mismatches). In phase 1 every
  seated player picks a free species during the intermission and the round loads those eight (or fewer).
- **Round:** 5 minutes of game time (see the weak point in 3.5), a 30 to 45 second intermission, then a fresh stage. The intermission
  has to cover a page reload and a stage load (quick rematch reloads the page, and a 40 MB wasm instance plus a stage load is about 10 to
  15 seconds on a good machine, unmeasured on a bad one). The queue (more than 8 waiting) is first come first in, with players who just
  played going to the back.
- **Round end is a server decision at a future frame.** Endless free-for-all never ends by itself. The server picks the end frame F at least
  a delay ahead of the slowest member and tells every client (a new additive message, like `Pace`); every client quits at F, so the end is
  the same game frame everywhere, not the same wall-clock instant. Closing the connection or sending `Reject` would land people on the
  page's error overlay, so this needs its own message.
- **Respawn:** the existing endless free-for-all respawn (knocked-out monsters get back up at a start point). The kill streak resets on
  death and on the round.
- **Bots:** none in phase 1 (3.5). Empty slots stay empty. Bots arrive with phase 2.

### 3.5 Phase 1, the MVP (buildable now, humans only)

Goal: someone can open the page, press Join global world, pick a free monster, wait for the next intermission, and fight in a persistent
8-slot free-for-all with low health and kill growth, in rounds, with the stage reset between rounds.

| Piece | What | Lines (incl. tests) |
|---|---|---|
| Server: system room | A room created at start with fixed settings, no owner, never closed when empty, a start rule (below), round timer and end-frame message, intermission, the server's own build rule, reuses the lingering lobby and `REJOIN` of quick rematch for the round boundary; additive wire (the `kWire` level moves to 2, `kProtocol` stays 5) | 600 |
| Server: queue | More than 8 waiting: ordered queue, position sent to the page, seats given at the intermission | 250 |
| Modifier `Glass` | `takeDamage` hook multiplies damage taken (a factor, for example 3x); a max-health alternative needs a look at the HUD and pickups | 120 |
| Modifier `Grow` | Per kill streak k (from `incrementWinsThisGame`): damage dealt x (1 + 0.08 k), size if S1 allows (3.8), camera distance for the modern-camera slots; the streak lives in guest memory so it is in the state hash (3.8), resets on death | 300 |
| Plumbing of both modifiers | `Bit` enum and `kNames`, lobby text, `WOTM_MODIFIERS`, config hash, page checkboxes and the in-game MODIFIERS tab (locked online); tests that default-off is state-identical (`tools/synctest.sh`, `tools/determinism_check.py`) and that on is identical across two clients (a replay with both bits on, as the earlier all-modifiers runs did) | 250 |
| Page | Join global world button, status line (round time, queue), waiting card with queue position, monster picker limited to free species | 250 |
| Kill display | The game's own WINS counter in the versus HUD already shows each monster's count; no page overlay in phase 1 (a page scoreboard would need native-to-JS exports and the queued players cannot see it) | 0 |
| Tests and a harness run | `browser_mp_test` session: 8 pages join, a round ends at the end frame, the stage resets, the queue moves | 300 |
| **Total** | | **about 2,070** |

Start rule: the first member waiting starts a 30-second countdown, joiners during it get in, and the round starts with whoever is seated.
Anyone arriving mid-round waits for the next intermission, up to 5 minutes. **That is the weak point of phase 1**: with one human and
no bots, the first player fights alone and every later arrival waits out the round, which is exactly the population section 1 shows.
Phase 1 is therefore a proof of the rules and the modifiers with friends, not a product for strangers. Phase 2 is what makes it one.

Determinism checklist (Glass and Grow): both are modifier bits chosen by the server, carried in `MATCH`, hashed in the config hash, latched at
the fight start at the same frame on every PC, and computed from guest state only. They change the simulation id, so a deploy ships to
every client at once, which the versioned builds handle. Two tests: with the bits off a match is state-identical to today (the
regression), and with them on two clients stay identical through kills, simultaneous deaths and respawns (the actual proof; the first
alone proves nothing about the second).

### 3.6 Phase 2, mid-round drop-in and spectators

The simplest honest drop-in is a **bot takeover**: all slots hold monsters from the start, empty slots are bots, and a joiner takes a bot's
slot at a recorded frame. A leaver hands the slot back to the bot. No monster reload, no new body. The joiner gets the monster of the
slot, so the picker becomes "choose among the bot slots".

- **Which slots can swap.** In this tree only the pad-driven slots (monsters 5 to 8, `m_monsters[4..7]`) can switch between pad input and
  the game's own AI: `padAI` in `wotm_multi.inc` covers those and the slots 1 to 4 run `playerInit` and never call the AI's input
  routine. Slots 1 to 4 can only be bots if the upstream `WOTM_AIVSAI=<list>` port (bots in some player slots, `wotm_ai.inc`) lands.
  Until then phase 2 offers mid-round seats in slots 5 to 8 (which use the chase camera) and seats 1 to 4 at the round start. The
  AI slots also carry AI-only settings (damage factor, special weapon rules, doubled air acceleration in `wotm_multi.inc`) that must
  toggle cleanly on takeover and hand-back.
- **A recorded frame.** The takeover is an event at an agreed frame in the room's event history, so a later joiner's replay applies it
  at the same frame. While catching up, a joiner is outside the holdback, pace, hash comparison and input discard logic (the A3 plan
  already specifies the barrier exclusion).
- **Catching up.** The joiner boots the stage and replays the input history from frame 0 (roadmap A1/A3) at its own speed, then takes the
  slot. The time to be live is T / (s - 1) for a round T seconds old and a catch-up speed of s times real time. With s = 2.9 a joiner at
  minute 3 is live after about 1.6 minutes, at minute 4 after 2.1; with s = 1.5 the same joiners need 6 and 8 minutes, longer than the
  round. A flat floor of 1.3x (what the first draft said) is wrong: the page should join a catch-up only when the estimated catch-up
  time is under a fraction (say 40%) of the round that is left, and otherwise queue for the next one. The numbers for 8 monsters at 30 Hz
  are unmeasured (see 3.1).
- **Input history memory.** Raw inputs for 8 players at 30 Hz for 5 minutes are under 1 MB, but the server's `InputTimeline` keeps them in a
  `std::map` (about 48 to 64 bytes a node), so about 15 to 18 MB per room. Fine for a few rooms; 13 rooms on a small VM want a flat buffer.
- **Snapshot instead of replay** would cut the wait to seconds (39.7 to 46.9 MiB, compressible) but is not ready: restores are proven on one
  machine only, the roadmap lists the `randomAI` host `mt19937` as not held by the snapshot (I did not verify how far that reaches) and a
  sound-engine mismatch is still open. Because the server has no state, the snapshot would also have to be uploaded from a live
  player's browser over a home uplink, stalling that player's connection, and trusted from a stranger, so it needs a second peer's hash
  to agree. Treat it as a later optimization.
- **Spectators** (roadmap A3): a connection that receives inputs and never sends, outside the lockstep barrier and the holdback logic. Cost to
  the server is one relay stream; cost to the device is a full local simulation and a catch-up burst.

Effort: server input retention and takeover event about 350 lines, the game's slot switch and hand-back about 250, catch-up rule and page
about 350, tests about 300. About 1,250 lines on top of A1 and A3, which the roadmap sizes at about 950 and 750 lines of their own. All in,
phase 2 is about 2,950 lines.

### 3.7 Phase 3, toward 100 and more

A 100-player match cannot exist (8 inputs, every client simulates every monster, and lockstep traffic grows with the square of the room).
These are the real ways to 100+ people at once:

1. **Many rooms.** Matchmaking puts each arriving player into the room with a free slot, the same region and a similar device class; rooms
   are created and retired by the server. 13 rooms host about 100 players. About 500 lines (room manager, ranking, page list). Device
   class is hard before the first match: `web/rate.js` only records a verdict after 50 seconds inside an online match, so a new visitor has
   none. A pre-seating benchmark is an extra item (about 150 lines).
2. **A global leaderboard.** Lockstep trusts its clients, so a leaderboard is as honest as the clients. Clients can report kill events (the
   `Hash` message cannot carry them: `proto::decode` insists the message is fully consumed, so a new additive message type is needed),
   and the server counts an event only when two members agree. That fails in a room with one human and is gamed by two tabs of one
   person. Treat it as cosmetic until there is a better trust model. About 300 lines.
3. **A winner-stays arena with a crowd.** 8 fight, everyone else spectates (phase 2) and queues; the champion keeps growing. Spectators are
   cheap for the server (one stream each, inputs only, plus a catch-up burst) and expensive only for themselves. This is the one design
   where 100 people share a single world and see the same fight. About 400 lines on top of phase 2.
4. **Regions.** One VM in us-east1 gives a transatlantic player a 100 ms round trip, about 4 frames of delay at 30 Hz and more with a
   slow partner, a 200 ms round trip about 7. A second VM in Europe and one in Asia, each with its own WORLD, is the honest answer. The
   page picks by measured round trip. About 150 lines plus the ops work.

### 3.8 Low health and kill growth: what is known and what is not

- **Low health.** The game has `m_maxHealth` and `m_health`, a `takeDamage(float, bool, Monster*)` function the cheats already wrap, and a
  health HUD driven by those fields. Scaling damage taken is the safest implementation (one hook, no HUD change). Scaling max health at
  spawn changes how the HUD fills and how health pickups cap, so it needs a look. Either is deterministic as a lobby modifier.
- **Kill count and streak.** `incrementWinsThisGame` is the retail kill credit in the free-for-all, and `m_winsThisGame` is the round total,
  which Glass and Grow must not reset on death (the scoreboard and the wins target read it). A per-life streak needs its own counter.
  Host memory would sit outside the 32 MB state hash and the snapshot, so the counter must live in guest memory, for example in unused
  `Monster` padding (`pad450`, 16 bytes in the decompiled header; whether the assembly really leaves it alone has to be checked).
  Whether kills are credited for the pad-driven slots 5 to 8 and for sourceless damage (debris, hazards) is also unverified; the fallback is
  to read `m_killer` when a monster dies.
- **Size.** This is the unproven part. I found no per-monster visual scale field and no collision size knob in the decompilation. The
  hierarchy has `SCALE_NODE` and `ANIM_SCALE` node types that the native scene honors, so a scale about the monster's root is possible.
  A cosmetic scale at draw time is deterministic (it is presentation) but leaves hit volumes, grapple distances and foot placement at
  the old size; a simulation-side scale of the skeleton is unproven, and every distance constant in the game (grapple range, throw
  alignment, climbing, pickups, the camera) assumes a normal-size monster. Buildings will not fit a 2x monster the same way either.
- **Camera distance is simulation state, not presentation.** The modern orbit camera (`wotm_orbit.inc`, slots 1 to 4) writes the camera
  into guest memory, does collision rays and drives screen-relative controls, so scaling its distance by kills is a simulation change.
  It is deterministic only as a pure function of guest state on every client; the chase camera of slots 5 to 8 is a separate piece.
- **Plan for the unknown:** a one-day spike behind an offline hotkey that scales one monster by 1.25, 1.5 and 2.0 and records what breaks,
  and that checks kill credit for the pad-driven slots and sourceless damage (about 200 lines). If real scaling is poor, ship "growth" as
  power (damage dealt, a small health bonus, an aura and tint) with a modest cap on size, which still reads as "10 kills is a big,
  dangerous monster" and carries the least determinism risk.

### 3.9 Server cost (estimates, not measurements)

- **CPU.** The server is single threaded and blocks in `enet_host_service` for 5 ms a tick; at idle it used 2.1% of a vCPU. A bigger VM
  does not make that one process faster, so the first scaling step is running one server process per few rooms, not a bigger machine.
  The relay is small but behind Caddy and Cloudflare every input is a WebSocket frame. I have not measured an 8-player lobby's cost. A
  load generator that opens N bot lobbies (the server needs no game code; `wotm_net_probe` is the starting point) is about 250 lines
  and answers it in an hour. Do it before sizing the machine.
- **The VM.** An e2-micro has a fraction of a vCPU sustained. 13 lobbies (100 players) will not fit; several processes on an
  e2-standard-2 or similar is the likely floor, and each extra region is another VM. Compute is not the scary line.
- **Egress.** The server marks every slot dirty whenever one player's input extends the contiguous history, and sends on the next 5 ms
  tick, so a client gets up to 100 to 200 `Inputs` messages a second at about 100 bytes with framing: roughly 10 to 25 KB/s down per player
  with 8 in the room (the payload alone, 7 players x 12 bytes at 30 or 60 Hz, is only 2.5 to 5 KB/s). 100 concurrent players is then 1 to
  2.5 MB/s, which is 2.6 to 6.5 TB a month if the world is full all day. At internet egress prices of roughly ten cents a gigabyte (check the
  current price) that is about $260 to $650 a month at full load, and nothing at the usage in section 1. Batching inputs per tick
  would cut it several times over (about 150 lines in the server's send loop, tests included). Cloudflare's free proxy does not change this
  for WebSockets that reach the origin.
- **Spectators and catch-up bursts** add to it: a joining spectator pulls the whole input history (under 1 MB for a 5-minute round) and then
  one stream.
- **First visit** is the larger cost per new player (50 to 57 MB of disc chunks). Chunks are edge-cached per data center, so the origin
  sends each chunk once per cache that misses; sparse visitors from many regions miss often.

### 3.10 Risks and the order to de-risk them

| Risk | Likelihood | What reduces it |
|---|---|---|
| Growth in size breaks physics, camera or grapples | high | Spike S1 before any plumbing. The power-only fallback is always available. |
| Public devices too slow for 8 monsters at 30 Hz | high | The holdback logic does not rescue this: it never cuts a 2-player match, and with two or more slow members alternating at the back nobody is named, so a public room can be slowed by two weak laptops. Regional rooms, a pre-seating benchmark and a device floor for seating are needed. |
| One client ends the round for everyone | medium | The server compares every client's hash to slot 0's and stops the match on any mismatch, so one buggy or hostile client can end a public round on demand, and the state hash covers only the lower 32 MB. Short rounds limit the damage; a quorum rule (drop the odd one out) is a server change to consider (about 150 lines). |
| A tampered client lies about kills or sends impossible inputs | medium | Lockstep trusts clients. Inputs are only pad states, which limits cheating to what a pad can do; claimed kills are cosmetic (3.7 item 2). |
| A deploy changes the simulation id while people are inside | medium | Versioned builds keep the old page for the current round; drain the room at the next intermission. |
| Cross-continent input delay makes the room unplayable | high | Regional rooms (3.7 item 4). |
| Nobody comes, and a room with one human is the whole product | high | Section 1 is the warning: today there are no strangers. Bots (phase 2), a short wait and a good first minute matter more than 100-player scale. |
| Server cost surprises | low now | Load generator first (3.9). |

### 3.11 Overlaps with other work

- **Last Monster Standing and the upstream v0.3.0 port** (worker `ctx_c7aca01f3100`, branch `sightama/upstream-v030-docs` and PR #236).
  LMS is an elimination mode that calls `wotm_coop::revive` and `eliminate` and sits on the co-op platform; the world is a respawning
  free-for-all, so the two are different modes. Shared ground: the per-slot revive and eliminate helpers (useful for the world's death and
  respawn rules), `WOTM_AIVSAI=<list>` (the bot slots in phase 2), and the new rows in `wotm_mainmenu.inc` and the net profile keys. I did
  not touch their files; the orchestrator should tell that worker the world will add modifier bits and a menu row so the two ports do not
  collide in `wotm_modifiers.hpp`, `wotm_mainmenu.inc` and `wotm_confighash.hpp`.
- **Jake (#10, #42, #77, loader B0.3).** The world uses the stock stage and the stock roster, so it does not need the map or character loaders.
  A custom world arena later (made with their tools) would need the same mods on every client, which the mod digest enforces; that is
  the point where the plan meets B0.3. No file of theirs is touched.
- **Rollback (#30, `sightama/rollback-hybrid-2`).** Rollback and late-join snapshots share the same save and restore code; keep the world
  off it until the synctest mismatch closes. A rollback window would also lower the felt delay in a regional room.
- **Quick rematch (#178, #196) and roadmap A1, A3.** The world is built on the lingering lobby; replays and spectate are its phase 2.
  Coordinate on #30 and in the roadmap before anyone starts them.

### 3.12 Effort summary (lines of code, LLM-written, tests included)

| Step | What | Lines |
|---|---|---|
| Spike S1 | Size growth hotkey, kill credit for pad slots and sourceless damage, offline | 200 |
| Spike S2 | Server load generator (N bot lobbies) | 250 |
| Spike S3 | Server counts lobby connections per day (hashed, daily salt) | 40 |
| Phase 1 | The MVP of 3.5 | 2,070 |
| Menu merge (section 2) | Single entry flow | 750 |
| Phase 2 | Bot takeover, catch-up join, spectators, on top of A1 (about 950) and A3 (about 750) | 1,250 (2,950 with A1 and A3) |
| Phase 3 | Rooms, matchmaking, device benchmark, leaderboard, arena, regions | 1,500 |
| Server hardening | Batched inputs, hash quorum, flat input buffer | 400 |

## 4. Super world map

**Verdict: not feasible. Cheaper options give most of the feeling.**

### Why not

- **Memory.** The 19 stage images sum to 96.8 MiB decompressed (METRO alone is 14.7 MiB, CAPITOL 9.4, 3-MILE 8.2). The recompiled runtime has 64 MB
  of RAM, of which the game sees 32 and the monsters load above it; the map creator's reserve takes the top 4 MB. Eight monsters already
  use about 10 to 13 MB. A stage image is pre-linked for address `0xA00000`, so two cannot coexist without relinking or relocating one.
- **Tables the engine fixes.** The Interactives table holds 1,024 entries with no overflow check (the map loader refuses copies past 1,000),
  destructibles stop at 1,400, there are 1,024 CS slots for monsters, debris and shots, power-ups cap at 100. The 19 stages together have
  1,582 destructibles and 4,348 collision paths. The 8 city stages alone have 1,074 destructibles. A merged world would pass the tables
  before it passed memory.
- **Per-stage assets with one slot each.** One collision grid per stage, one background and lighting set (`MRS`), one spawn-point list
  (`SPT`), one AI route set (`AIP`), one set of end points and triggers that the game's own code addresses by stage index. The streaming
  that would load stages in and out does not exist, and the level load is a blocking sequence (`Shell::LoadLevelFiles`).
- **Browser.** The wasm module is about 40 MB and the page already downloads 50 to 57 MB of disc chunks for one stage's boot; more stage data
  per session is more first-visit cost.
- **Tools.** `tools/level_editor`, `tools/lvl.py` and `tools/stage_map.py` (upstream's editor, our stage maps; on `wip/browser`) move, turn,
  remove and copy pieces within one stage. "No pieces from other stages, no ground or terrain edits" is a documented limit of the map
  loader (`MODS.md`, Known limits). CPU routes, spawn points and trigger zones do not follow moved pieces. A super map would need a
  stage compiler that merges node trees, rebases pointers and the PTR fixups, merges collision grids and regenerates routes: a new
  tool, not an edit. That is the area of Jake's map creator (#10, loader B0.3), so this is also an ownership question.

### What gets the feeling for much less

1. **Stage rotation (cheapest, about 100 lines).** The world's room picks the next stage at each round from a list (Tsunopolis, Midtown, Metro,
   Capitol...). The map "changes" every few minutes, using only the stock loader and the round boundary the world already has. Each
   stage's RAM and spawn count have to be checked for 8 monsters, and the disc chunks of a new stage download on first use.
2. **A vote at the intermission (about 150 lines).** The page lets the seated players vote the next stage during the intermission; the server
   sets it. An in-game portal (a trigger zone that picks the stage) would need clients to report a guest-state event and the same
   agreement rule as the leaderboard, so it is research, not a plan.
3. **One larger custom stage (large, owner is Jake).** Take one of the big stages (METRO, VEGAS, ISLAND) and use the map copy tool to copy and
   rearrange pieces up to the table caps (about 676 free interactive entries on CENTRAL, 353 on METRO). It stays inside one stage and one
   RAM budget, and needs the same mods on every client. This is the legitimate "bigger arena" and belongs to the map creator track.
4. **A stitched look, not a stitched world (cosmetic).** Distance backdrops that show the neighboring stage's skyline. Presentation only.

## 5. Open questions for Lane

One list, in the order that unblocks the most:

1. **Rounds or a continuous world?** A world that never ends needs a stage reset rule other than "everyone left", or it becomes rubble and
   late joiners cannot catch up. I recommend 5-minute rounds with a 30 to 45 second intermission. Is that acceptable, or must the city persist?
2. **Is growth worth a spike before we commit?** Real size scaling is the one unknown that could change the pitch. A one-day offline spike
   (S1) decides between true growth and "growth as power with a modest size". OK to run S1 first?
3. **What should the world do when it is nearly empty?** Phase 1 has no bots, so a lone player fights nobody and a second player waits up to
   a round. Section 1 says expect one or two humans. Do you want phase 2 (bots, drop-in) treated as part of the first release, with
   phase 1 only as a friends proof?
4. **Which stage and roster?** Tsunopolis (stage 9) as asked, stock 10-monster roster only in public rooms. Or Tokyo Deathmatch (16) for tighter fights?
5. **Where do we get real visitor numbers?** Add `Analytics:Read` to the Cloudflare token, or paste the dashboard's 30 days, or accept the
   server-side connection counter (S3). Any of the three works; the first is free.
6. **Regional rooms.** Is a second VM (Europe or Asia) acceptable later, and what monthly spend is the ceiling for the world?
7. **Menu merge timing.** Do the single-entry menu (section 2) before the world so "Join global world" has a home, or after the MVP?
8. **The unexplained VM CPU level.** It sits at about 30% a day since 2026-11-13 while `top` shows nothing. Worth an hour now, or only
   before sizing for load?
9. **Who are the two players of 2026-11-24?** Their names are in the server journal. Six short lobbies against each other. If they are strangers, they are the first stranger
   traffic in the log.
10. **Ownership of the stage compiler** if the super map is ever wanted: Jake's map creator track (#10, B0.3) or a separate item.

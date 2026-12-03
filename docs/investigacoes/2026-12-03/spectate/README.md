# Spectate and replays: design and plan (2026-12-03)

Limitation 3.4 part 2 (`~/.claude/handoffs/wotm-limitations.md`): no spectating, no replays. Part 1, the world's mid-fight drop-in, is
on branch `sightama/wotlane-drop-in` (tip `26db8bac` when this was written; its docs are in that branch's `docs/ONLINE.md`, "The global
world", and the design note at `9c0950fd:docs/investigacoes/2026-11-30/global-world-dropin/README.md`). Spectating is a drop-in that never
takes a seat; a replay is a recorded input stream played into the same fixed-step game. This note is design and plan only; nothing here is
built.

**Claims checked:** no open issue, PR or branch on spectating or replays (`gh issue list --search`, `gh pr list --state open`, remote branches
of the last two weeks). Jake's only open PR is #4 (the launcher's bug report). Nobody else is on this.

**Numbers this note sizes with** (all measured elsewhere, cited where they come from):

| What | Value | Source |
|---|---|---|
| Server CPU, one 8-member room at 30 Hz, on the prod e2-micro | 9.2% of one vCPU (3.4% of a core on this Mac's loopback) | `docs/investigacoes/2026-12-02/server-sizing/README.md` section 6 |
| Caddy CPU, 8 browser tabs over wss (tabs ran 4.7 of 30 frames a second) | 5.4% of a vCPU, a fraction of a full match | same, section 6 |
| Bytes per client over wss, 8 bots at 30 Hz | about 5.5 KB/s down, the same up | same, section 6 (`tools/test_load_wss.sh`) |
| Server resident memory, 1 to 8 rooms | 2 to 3 MB | same, section 1 |
| Snapshot delta from the fight's first frame, 8 monsters, 1 to 5 minutes in | 1.2 to 1.7 MB as changed 4 KB pages (0.4 to 0.6 MB brotli) | drop-in design note, "Spike" |
| Snapshot transfer in the drop-in's live runs | about 4 to 5 MB (the coordinator's figure; I did not re-measure it) | coordinator's brief |
| Whole snapshot | 39.7 to 46.9 MiB | limitations 3.4 |
| Catch-up speed s (frame period over frame cost) | 2.2 Chrome and 1.32 Firefox for 8 monsters at 30 Hz; 2.9 and 1.5 for 1 vs 1 at 60 Hz | drop-in design note |
| An input record | 12 bytes on the wire (`PadState`: buttons 2, sticks 4, mouse 4, cam 2), 20 bytes in a `WOTMINP` v3 file | `native/net/wotm_lockstep.hpp`, `native/net/wotm_inputfile.hpp` |

I use 5 MB per snapshot transfer as the planning figure (the larger of the two measurements).

## 1. User experience

### Who can watch what

- **The world.** The front panel's world button today says "A fight is on; joining mid-fight is coming" while a fight runs
  (`web/world.js worldSummary`). With drop-in it becomes a Join; this adds a second button, **Watch**, shown whenever the world has a fight
  on (and also while it waits: a watcher of a waiting world sees the countdown card and the fight from its first frame). The watcher picks
  no species and gives no name beyond the one the page remembers.
- **A private lobby in a match.** The lobby list shows lobbies in a match today with no action. They get a **Watch** button too; a lobby
  with a password asks for it (the same box as Join). The lobby's members are not asked: the owner can turn watching off in the lobby's
  settings (`SET watch=0`, default on). Phase 1 ships the world only; private lobbies are phase 2 (the only difference is which lobby the
  `WATCH` line names, and the password).
- **Devices.** A watcher runs the whole simulation, so it needs the same device a player does, and a little more: it must catch up a few
  seconds of fight faster than real time. The page offers Watch under the same browser check as Play (JSPI, SharedArrayBuffer), and the
  waiting card says "your device is too slow to follow this fight" and goes back to the panel when the catch-up is not shrinking (section 2,
  the 15 s rule).

### What a watcher sees

- **A seat's view, switchable.** The watcher follows one seat at a time and sees exactly what that player sees: for seats 1 to 4 the game's
  own camera and HUD (the camera is room state, driven by that player's synced camera input, so it is the same on every PC), for seats 5 to 8
  the native chase camera and the native HUD that players 5 to 8 already get (`WOTM_LOCALPLAYER` in `docs/passos/NATIVO.md`,
  `native/wotm_chasecam.hpp`). Keys 1 to 8 pick a seat, Tab and the shoulder buttons cycle, on touch a tap on a name in the overlay. The page
  starts on the seat with the most kills (the world's K/D overlay has the counts), or seat 1 when nobody has any.
- **The whole screen.** In a 2 to 4 player private match the game composes all views (quadrants); a watcher can also pick **All** (the game's
  own composition, `localView()` -1) and see every player at once. The world has 4 quadrants plus 4 chase cameras, so All shows seats 1 to 4
  there; the chase seats are single-seat views only.
- **Overlay.** One line at the top: "Watching <name> (<species>)   1-8 switch   Esc leave", and on the right, in place of the player's ping
  and delay, how far behind the live fight the watcher is, in frames ("live" under 5 frames). The K/D overlay and the world's rotation and
  vote lines show as for a player, with the vote buttons disabled (watchers do not vote).
- **No input reaches the fight.** A watcher's pad and keyboard drive only the view switch and the page. It cannot pause; when a member pauses
  (private lobbies: PAUSE MATCH FOR EVERYONE), the watcher sees the paused frame as every other PC does.
- **Sound.** The watcher hears the fight from the followed seat's point of view, as that player does. Muted by default on the Watch card
  (autoplay rules; one click unmutes), as the page does for players today.
- **Becoming a player.** A watcher of the world sees the Join button in the overlay whenever a bot seat is takeable. Phase 1: pressing it
  leaves the watch and joins as a drop-in joiner (a new snapshot, 10 to 25 s). Phase 2: the watcher already holds the live state and the
  inputs, so the join is a `Ready` straight away and a `Takeover` a few frames later (no snapshot, about a second); section 3 lists what
  that needs.
- **Free camera.** Not in this plan. The chase camera plus the game's four views cover the fight; a free camera is a photo-mode feature
  that would come after (it is presentation only, so it has no desync cost; est. 150 lines).

### How many spectators

The cost per watcher is one relay stream (section 2): about 5.5 KB/s and about 1% of a vCPU on the e2-micro. The cap is a server option,
`--spectators <n>` per fight, default 8 (a full world of 8 fighters and 8 watchers costs about twice a fight alone). A watcher past the cap
gets `ERROR watch-full`, the page says "8 people are watching already; try again in a minute". The world's `WORLD` line and the lobby list
carry `watching=<n>` so the page can show "12 watching" and grey the button at the cap.

### Rotation

The world's rotation ends the fight for everyone (`WORLD <code> rotating stage=<city> next=<city>`), the match connections close, and the
members' pages reload and rejoin the world by themselves for up to `REJOIN_TRIES` (`web/world.js`). Watchers are lobby members with a
watcher role (section 2), so they get the same `WORLD` lines and take the same path: the page reloads, sends `WATCH WRLD` again, shows the
countdown card ("The fight starts in 12 s, in Baytown. 5 of 8 seated. You are watching.") with a **Play instead** button that turns the
watcher into a member before the countdown ends (a plain `JOIN` with a species, as from the panel), and when the fight starts the watcher
gets the `MATCH` line with `watch=1` and is in from the first frame, with no snapshot at all. A watcher that arrives while the world waits
is the same case.

## 2. Protocol and server cost

### Lobby side

- New lobby line **`WATCH <code> [password]`** (a level 5 line, see "Wire" below). The server answers as a `JOIN` does (`JOINED`, `MEMBERS`,
  `WORLD`), with the member marked `watch=1` in `MEMBERS`, and:
  - a fight in progress: the fight's own `MATCH` line with **`watch=1`** and a token of its own, `you=` the seat to follow first (the page
    may override it), no `join=`;
  - a waiting lobby or world: nothing more until the match starts, when the watcher gets the `MATCH` line with `watch=1` as the members
    get theirs.
  - refusals: `ERROR watch-full` (the cap), `ERROR watch-off` (the owner turned it off), `ERROR watch-unsupported` (a member of the match is
    below the wire level that carries the snapshot messages: no snapshot, no watching mid-fight; the page offers to wait for the next
    fight), the usual password and build errors (`build differs`: a watcher runs the fight too, so its simulation id must match).
- A watcher is a lobby member with a **watcher role**: it counts in `MEMBERS` (so the page can list who watches) and nowhere else: not in
  seats, the countdown, the fighters count that gates `world-full`, the species uniqueness, the vote, `OWNER`, `START` or `KICK` (the
  owner can `KICK` a watcher). It leaves as a member does (`LEFT`), and the rotation takes it out with the members.
- The page's `matchEnv` (`web/lobby.js`) turns `watch=1` into **`WOTM_NETWATCH=1`** next to `WOTM_NETBOTS`, and leaves `WOTM_LOCALPLAYER`
  as the seat to follow first.

### Match side

The watcher opens the match connection exactly as a joiner does (`Join{token}`), then:

1. **Welcome.** The server finds the token in `Match::watchers`, not `slots`, and answers `Welcome{slot = 0xFF, players}`: no seat. Only a
   client that asked to watch accepts 0xFF; anyone else treats it as the protocol error it is today. Then `Start{delay}` with the room's
   current delay, as to a joiner (a watcher needs the delay only to know the fight's starting frames, which are neutral).
2. **State.** `attachWatcher` joins the watcher to the match's `Transfer` as drop-in's `attachJoiner` does: if a transfer is active or an
   agreed state is cached (below), the watcher gets its `SnapshotPart`s from the cache; otherwise the server asks two donors
   (`SnapshotAsk`), with the same donor choice, agreement rule and timeouts as drop-in. A watcher of a match that started with it (from the
   first frame) needs no state and skips this step.
3. **Inputs.** The watcher gets `Inputs` for every seat from the state's frame on (`relayEnd` is simply `nextMissing(q)` for a client with no
   own seat) and sends `Input` with acks only (`own` empty; the server ignores an `own` run from a watcher). The server's send loop treats
   watchers like slots: send when behind and 16 ms since the last send.
4. **Checks.** The watcher sends its `Hash` every 32 frames as a player does. The server checks it against `Match::agreed` as `checkJoiner`
   does, report-only: a differing hash never touches the room; the watcher is told (`Desync`) and its page offers to watch again (a new
   snapshot). This is the check that the state restores across machines, for free, on every watcher.
5. **No `Ready`, no `Takeover`.** A watcher catches up and then stays a few frames behind the newest inputs for the rest of the fight.

### What a watcher is kept out of

Everything a joiner is kept out of while it catches up, for the whole watch: `pace` (its round trip never sets anyone's delay), `holdbackTick`
and `PaceWatch` (it holds nobody back and is never named in a `HOLD` line), `checkHashes` quorum, `fillBots`'s newest frame, the fighters
count, donor choice (never a donor: it has no `Ready`-proven state and may lag). `discardBefore` **does** count watchers' `need` (a watcher
must get every input it has not acked), bounded by the lag rule: a watcher more than **15 s of frames** behind the newest input (450 frames
at 30 Hz, about 43 KB of 8-seat inputs; the same figure as `kGiveUpSec`) is dropped with `ERROR watch-behind`, so a slow watcher can never
pin the input history.

### The state cache (one upload per wave)

The donors pay for every snapshot with their home uplinks (5 MB each, two donors, about 4 s on a 20 Mbit/s uplink). Drop-in already serves
one transfer to every joiner waiting for it. For watchers the server keeps the **last agreed state** (`Transfer.bytes`, 5 MB) and the inputs
from its frame as long as it is useful: until the inputs from that frame would be discarded anyway, that is, while any watcher or joiner
still needs them, and at most **60 s** (then the inputs from the state's frame are 60 s of catch-up, 8 x 30 x 60 x 12 = 173 KB, about the
limit a Firefox watcher at s 1.32 catches up in 3 minutes). A watcher arriving inside that window gets the cached state and the inputs since,
and no donor hears of it. A wave of watchers (a stream going live, a Discord ping) therefore costs the donors one upload a minute at most,
and the server 5 MB of memory per fight with a cache. Phase 1 may ship without the cache (a snapshot per watcher, like a joiner); it is a
server-only change later.

### Stream sniping

A watcher sees the live fight and could tell a player where everyone is. `--spectate-delay <seconds>` (default 0) makes the server relay
inputs to watchers only once they are that old: the watcher sees the fight late, and nothing else changes (it is just a later `relayEnd`).
The world can run with 3 to 5 s; private lobbies default to 0. This is a few lines in `relayEnd` and `tickWatchers`.

### Wire

Watchers are a new lobby line and a new `Welcome` value, so they need a lobby wire level (**5**: `WATCH`, `MEMBERS watch=1`, `WORLD`
and `LOBBY watching=`) and nothing new on the match connection: the snapshot messages are drop-in's (level 4). A fight whose members are all
at level 4 or above can be watched mid-fight; a fight with an older member can be watched only from its first frame
(`ERROR watch-unsupported` tells the page which case it is). A server without watchers ignores `WATCH` as an unknown line, and the page
hides Watch when `WELCOME wire=` is below 5.

### Server cost per spectator

| | Per watcher | Where it comes from |
|---|---|---|
| Egress | about 5.5 KB/s (about 20 MB an hour) | the measured per-client rate over wss; a watcher has the same down stream as a player and no input up |
| Server CPU on the e2-micro | about 1% of a vCPU | one more send stream in a room that costs 9.2% for 8 members; a member's receive side is about half its cost, so a watcher is between 0.6 and 1.2% |
| Caddy CPU | about 1% of a vCPU | one more TLS WebSocket with the same frame rate; Caddy's cost at the full rate is still unmeasured (sizing README section 6 explains how to measure it with `tools/load_wss.sh`) |
| Memory | under 100 KB (its `need`/`sent` vectors, hashes, acks), plus 5 MB per fight with a cached state | `Slot`-sized bookkeeping |
| Snapshot, once | 5 MB relayed in, 5 MB out, in 32 KB parts: about 2 s of the room's bandwidth | the drop-in transfer |

So 8 watchers on the world cost about as much as the 8 fighters do: the e2-micro, which the sizing note caps at 3 simultaneous matches
until an 8-player match is probed, carries one world fight with its 8 watchers plus one private match. Egress for 8 watchers for an hour is
about 160 MB. The number to verify first (plan step S6) is the real per-watcher CPU with `wotm_net_load --watchers N` behind Caddy.

## 3. Reuse of drop-in, and what must change

All paths are on the drop-in branch.

| Drop-in piece | Reused as is | Must change |
|---|---|---|
| `Server::reserveSeat`, `takeableSeat` (`wotm_net_server.cpp`) | not used: a watcher takes no seat | new `addWatcher(ci, l)` next to them, `Match::watchers` (a vector of a `Watcher` struct: token, name, peer, `need`/`sent`/acks, hashes, `stateSent`/`hasState`, `lastSend`, lag, via/country) |
| Lobby `JOIN` of a fighting world (`world-busy` rule) | the build check and the `l.match` detection | new `WATCH` line handler; `fighters` and `world-full` must not count watchers; `MEMBERS` gains `watch=1`; `WORLD`/`LOBBY` gain `watching=` |
| `matchLine` + `join=1` | the `MATCH` fields | append `watch=1`; `you=` is the seat to follow |
| `Join{token}` handler, `Welcome` | the token lookup, build and config hash refusal | look in `watchers` after `slots`; `Welcome.slot = 0xFF` |
| `attachJoiner`, `Match::Transfer`, `tickTransfer`, donor choice, `snapshotTimeoutMs` | the whole transfer and agreement | `attachWatcher`; `tickTransfer` sends parts to watchers too; the cache (`Transfer` keeps `bytes` and `frame` after `complete`, with an expiry) |
| `relayEnd`, `sendInputs`, the send loop, `discardBefore` | the loop body | generalize over a "receiver" (slot or watcher): `relayEnd` for a watcher is `nextMissing(q)` less the spectate delay; `discardBefore` includes watchers' `need`; a watcher's `Input.own` is ignored |
| `checkJoiner`, `Match::agreed` | the comparison against agreed hashes | a watcher's mismatch sends `Desync` to the watcher only and never promotes it (no `hashesMatched` path) |
| `tickJoiners` (`dropInLimitMs`) | the shape | `tickWatchers`: the 15 s lag drop, the cap, closing watchers with the match |
| `pace`, `holdbackTick`, `PaceWatch`, `fillBots`, `checkHashes` | untouched: they iterate `slots`, and watchers are not slots | nothing, which is the point of a separate list |
| `MatchClient` (`wotm_net_client.hpp`): `lateJoin`, `snapshot()`, `restored()`, `InputTimeline::startAt`, the control queue | all of the snapshot receive path | `ClientConfig::watch`; accept `Welcome` 0xFF; `pushSample` sends nothing (acks only); `ready()`/`takeoverFrame()` unused; expose the lag (newest frame any seat has minus the frame run) for the overlay |
| `wotm_dropin.inc`: phases FirstFrame, Waiting, CatchingUp; the first-frame baseline; the unpaced catch-up without drawing or sound; `kGiveUpSec` | the first three phases and the give-up rule | a `Watching` phase after `CatchingUp` instead of `Ready`: paced to the newest frame its inputs allow, drawing and sound on, no input sampling; `WOTM_NETWATCH=1` read in `init` |
| `wotm_live.inc localView()` | the per-seat view and the chase camera for seats 5 to 8 | from a `static const` read of `WOTM_LOCALPLAYER` to a variable the watcher's keys change; the HUD and sound follow it |
| `wotm_sync.inc` net hash | as is | nothing: a watcher hashes final frames like everyone |
| `web/lobby.js matchEnv`, `web/world.js`, `web/front.js`, `web/messages.js` | the world card, the rejoin loop, the error translation | Watch buttons, `WOTM_NETWATCH`, the watcher overlay strings, the new `ERROR watch-*` codes, "Play instead" |
| `tools/browser_mp_test/dropin.mjs` | the harness (server, members, join timing, checks on hashes and waits) | `watch.mjs`: a watcher instead of a joiner, checks that the watcher's hashes equal `agreed`, its lag stays under a bound, members' waits are unchanged, and that it rejoins after a rotation |

**What the watcher-to-player switch (phase 2) adds:** the client must be able to acquire a seat after `Welcome`: a `Seat{slot}` message (server
to watcher) that moves it from `watchers` into a reserved slot, after which `Ready`/`Takeover` run as for a joiner; in the game,
`wotm_dropin.inc` goes from `Watching` to `Ready` and `WOTM_LOCALPLAYER` becomes the seat; `wotm_multi.inc` already switches a seat 5 to 8
between the AI and a pad at a frame. About 150 lines, after phase 1 is in.

## 4. Replays

### What a replay is

A fixed-step fight is a function of its configuration and its inputs. The runtime already records and replays the inputs of a fight
(`WOTM_INPUTREC`, `WOTM_INPUTPLAY`; `native/net/wotm_inputfile.hpp`, `WOTMINP` version 3: a header with the gameplay modifiers, then one
20-byte record per seat per frame, written from `wotm_sync.inc` only for final frames, so a rollback's predictions never go in). What is
missing for a shareable replay is the configuration and a way to tell that the playback is faithful.

**`WOTMINP` version 4** adds to the header:
- the match configuration as the `MATCH` line carries it: stage, monsters, names, seed, step (30 or 60 Hz), modifiers, kill target, bots
  (the seats the AI held from the start), players; and the config hash (`native/net/wotm_confighash.hpp`) and the simulation id
  (`tools/build_id.py`), which the player refuses to mismatch;
- the room's **agreed state hashes** (frame, 64-bit hash) every 32 frames, appended as the server agrees on them (a trailer section, so the
  file is written incrementally);
- an optional **start state**: the drop-in delta snapshot and its frame, for a recording that starts mid-fight (a watcher or a joiner
  recording from where it came in); 1.2 to 5 MB once. A fight recorded from its first frame has none.

Version 3 files still load with this PC's configuration, as today.

### Size per minute

| Fight | Raw | Compressed (gzip, estimated 8 to 12x: the records repeat) |
|---|---|---|
| 8 seats at 30 Hz | 8 x 30 x 20 B = 4.8 KB/s, **288 KB a minute** | about 30 KB a minute |
| 2 players at 60 Hz | 2 x 60 x 20 B = 2.4 KB/s, 144 KB a minute | about 15 KB a minute |
| Hashes | 64 x 12 B a minute at 30 Hz | negligible |

A 10-minute world fight is about 2.9 MB raw, about 0.3 MB compressed, plus 5 MB if it carries a start state. The compression ratio is an
estimate until measured (plan step R1 measures it on a recorded world fight); a records-only-when-changed encoding would cut the raw size
several times more but is not needed.

### Who records

- **The server records every world fight** (`--replay-dir <dir>`): it sees every seat's inputs and the agreed hashes, costs nothing extra
  on the clients, and the file is complete even when every member drops. One file per fight, named by lobby code and start time. The
  server writes raw records as inputs are agreed (one record per seat per frame, 4.8 KB/s, a buffered append) and compresses on close.
  Replays of private lobbies are recorded only when the owner sets `SET replay=1` (default off: not everyone wants their matches kept).
  Bot seats record the server's bot inputs like any seat.
- **Retention.** `--replay-keep-days <n>` (default 7) and `--replay-max-mb <n>` (default 500): on every close and once an hour the server
  deletes files older than the limit, then the oldest until the folder is under the size cap, as the diagnostics files are rotated
  (`wotm_net_diag.hpp`). At about 0.3 MB per 10-minute world fight, 500 MB is over a thousand fights, so the age limit is the one that bites.
- **What a replay holds about players.** The seats' display names as the `MATCH` line carries them, the species each played, every seat's
  inputs, the stage, seed and modifiers, and the fight's start time. No addresses, countries, tokens or build ids of individual players
  (the simulation id is the build's, not a person's). A watcher's or joiner's own recording holds the same. Anyone with the file sees the
  names, as every member of the fight did.
- **A client can record its own fight** too (the browser writes `WOTM_INPUTREC` into its memory file system and offers "Save replay" at the
  fight's end; a watcher or joiner records from the state it received, with that state as the file's start state). This is the only way to
  get a replay of a private match the owner did not record, and the way a player keeps one without asking the server.
- **Fetching:** a world replay is served by the page's web server from `--replay-dir` through a `/replays/<file>` path (Caddy serves the
  directory; nothing new in `wotm_server`), listed on the panel as "Last fights" with city, time, players and length.

### Playback

`?replay=<url>` on the page (or a file picked from the panel, or `WOTM_INPUTPLAY=<file>` natively, which works today) boots the game with
the header's configuration (`WOTM_MATCH`, `WOTM_PLAYERS`, `WOTM_SEED`, `WOTM_FIXEDSTEP`, `WOTM_MODIFIERS`, `WOTM_KILLTARGET`,
`WOTM_NETBOTS`, no `WOTM_NET`), restores the start state if there is one (the drop-in decoder over its own first frame), and plays the
records by frame index. The view code is the watcher's (section 1: follow a seat, switch, All, overlay). Controls: pause, step one frame,
1x, 2x, 4x (a fixed-step game at 2x runs two frames per present; 4x is bounded by s, about 2.2 in Chrome for 8 monsters, so 4x shows as
"as fast as this device can"), and a timeline bar with the frame and the time.

- **Faithfulness:** the player hashes its state every 32 frames exactly as a net match does and compares with the file's agreed hashes;
  the first difference stops the playback with "this replay diverges at frame N (M s): the game that recorded it computed differently",
  so a replay never silently shows a fight that did not happen. A file whose simulation id differs from the page's build is refused up
  front ("recorded with another version of wotlane"), which is what the simulation id split (`docs/investigacoes/2026-12-03/sim-id-split/`)
  is for: presentation changes keep old replays playable, simulation changes retire them.
- **Seeking:** forward is a fast-forward (unpaced frames without drawing or sound, as the drop-in catch-up, about s times real time).
  Backward restores the nearest earlier **keyframe**: the player keeps a rollback snapshot (`wotm_rollback::g_state.save`, 40 to 47 MB
  each, paged copy) every 60 s, at most 4 (the first frame, the latest, and two spread over the fight), so a seek back costs a restore plus
  a fast-forward of at most a minute (under 30 s in Chrome, about 45 s in Firefox). Memory: about 190 MB for 4 keyframes, within what
  rollback at cap 2 already uses. Seeking is the last replay step and optional.
- **Native:** `WOTM_INPUTPLAY` with the file plus the header's configuration already plays natively (the launcher could get an "Open
  replay" button later; not in this plan).

### What replays cannot do

- Play on a build with another simulation id (refused, by design). Keeping old wasm builds around to play old replays is a hosting
  decision, not in this plan.
- Show a match of players with mods whose digest differs from the local mods (the config hash covers `wotm::mods::digest`): the player
  needs the same mods installed, or the replay is refused with the mismatch named (`confighash::mismatch`).
- Include a sound bank change mid-fight that the state does not carry (the drop-in's open risk, below).

## 5. Build plan

Order: spectate first (S1 to S7), then replays (R1 to R6). Each step is a PR of its own against `wip/browser`, after the drop-in branch has
merged; S1 to S3 can be developed on top of the drop-in branch before that. Line counts are code plus tests, estimated.

### Spectate

| Step | What | Lines | Tests |
|---|---|---|---|
| S1 | **Protocol and server.** `WATCH` line, watcher role in the lobby (`MEMBERS watch=1`, not in seats, countdown, fighters, vote), wire level 5, `Match::watchers`, `Welcome` 0xFF, `attachWatcher` on the shared `Transfer`, inputs relay and acks for watchers, `discardBefore` with watchers, the 15 s lag drop, `--spectators` cap, `watching=` in `WORLD` and `LOBBY`, report-only hash check, closing watchers with the match and on rotation, diag events (`event=watch_*`), the owner's `SET watch=0` | 350 + 250 tests | `wotm_net_test.cpp`: a watcher of a started match gets `Welcome` 0xFF, `Start`, the state parts and every seat's inputs, sends no inputs (an `own` run is ignored); a watcher's hash mismatch reaches the watcher only; a watcher never changes the room's delay or holdback; the cap; the lag drop frees the input history; a watcher of a waiting world gets `MATCH watch=1` at the start; a rotation closes watchers; `test_net_lobby.py`: the `WATCH` line and its errors |
| S2 | **Client netcode.** `ClientConfig::watch`, `Welcome` 0xFF accepted only when watching, `pushSample` sends acks only, `lag()` for the overlay, `WOTM_NETWATCH` parsing | 80 + 60 tests | `wotm_native_test.cpp`: a watching client decodes `Welcome` 0xFF and refuses it otherwise; acks go out, no own run; the lag figure |
| S3 | **Game.** `wotm_dropin.inc` `Watching` phase (catch-up as a joiner, then paced to the newest frame with drawing and sound, no sampling, no give-up after the catch-up but the server's drop), `localView()` switchable and the seat keys, All view where the game composes one, the overlay line and the lag figure, sound follows the followed seat, vote buttons off | 250 + 60 tests | `tools/dropin_selftest.sh` gains a watch variant (a native watcher of a local 8-bot world, `WOTM_BACKGROUND=2`, `WOTM_MUTE=1`); a unit test for the seat-switch key mapping |
| S4 | **Page.** Watch buttons on the world card and on lobbies in a match, `WOTM_NETWATCH` in `matchEnv`, the watching card (state, catch-up, watching, too slow), `ERROR watch-*` messages, rotation rejoin as a watcher with Play instead, `watching=<n>` shown, Join from the overlay (phase 1: leaves and joins) | 150 + 60 tests | `web/lobby.test.mjs` and `web/world.test.mjs`: `matchEnv` with `watch=1`, `worldSummary` with a fight on and watchers, the status lines, the error translations |
| S5 | **End to end.** `tools/browser_mp_test/watch.mjs` from `dropin.mjs`: 2 to 4 members, a watcher mid-fight (Chrome and Firefox), checks: the watcher's hashes equal the room's agreed hashes for the whole run, its lag stays under 10 frames once caught up, the members' frame waits are the same with and without the watcher, a watcher behind the cap is refused, a watcher that joins while the world waits is in from frame 0, the rotation rejoin; a `WOTM_FRAMESPIN` watcher is dropped by the lag rule and the fight goes on | 200 | the script itself, exit 0 on all checks |
| S6 | **Server cost and the cache.** `wotm_net_load --watchers N` (bots that watch: acks only), a run with 8 members and 8 watchers on loopback and, through `tools/load_wss.sh`, against the VM; the state cache with its 60 s expiry; `--spectate-delay` | 180 + 80 tests | `wotm_net_test.cpp`: two watchers 10 s apart get one transfer; the cache expires; the delayed relay; the load run's numbers go into `server-sizing/README.md` |
| S7 | **Docs.** `docs/ONLINE.md` "Watching a fight" (lines, errors, costs, caps), `NATIVO.md` table (`WOTM_NETWATCH`, `--spectators`, `--spectate-delay`), `WEB.md` (the buttons), `ESPINHA.md` if the watcher phase changes the fight loop description | 60 | `python tools/doclint.py`, `python tools/wotm_env.py` |
| | **Spectate total** | **about 1,500 with tests (about 1,000 of code)** | |

The roadmap's 750 for spectate counted the relay and the catch-up only; the watcher role in the lobby, the view switching, the page, rotation
and the e2e are the rest.

### Replays

| Step | What | Lines | Tests |
|---|---|---|---|
| R1 | **File format v4** in `wotm_inputfile.hpp`: configuration header, hash trailer, optional start state; the reader keeps v3 and v2; a measurement of the compressed size of a recorded world fight | 120 + 80 tests | `wotm_native_test.cpp`: round trip of every field, a v3 file still reads, a truncated trailer is tolerated, a mismatched simulation id is reported |
| R2 | **Server recording** (`--replay-dir`): one file per world fight, appended as inputs are agreed, hashes appended as agreed, compressed on close, retention by `--replay-keep-days` and `--replay-max-mb` (oldest first), `SET replay=1` for private lobbies | 160 + 80 tests | `wotm_net_test.cpp`: a 2-member match writes a file whose records equal the inputs the members sent and whose hashes equal `agreed`; a member dropping mid-match leaves a complete file; rotation deletes the oldest |
| R3 | **Client recording** in the browser: `WOTM_INPUTREC` into the memory file system, "Save replay" after the fight, the received state as the start state for a watcher or joiner | 150 + 40 tests | a headless run that records 1 vs 1 and compares the saved file's records with the server's recording of the same fight |
| R4 | **Playback**: `?replay=`, boot from the header, start-state restore, the watcher's view code, pause, step, 1x/2x/4x, timeline, the hash check with the "diverges at frame N" stop, the simulation id and config refusals; "Last fights" on the panel from `/replays/` | 250 + 60 tests | `tools/browser_mp_test/replay.mjs`: record a `dropin.mjs` or `watch.mjs` run, play the file back headless in Chrome and Firefox, every hash equal, the last frame reached; a file with a flipped hash stops at that frame |
| R5 | **Seeking**: keyframes every 60 s (at most 4), seek back by restore plus fast-forward, seek forward unpaced | 150 + 40 tests | `replay.mjs` seeks back and forward and the hashes after each seek still match |
| R6 | **Docs**: `ONLINE.md` "Replays", `NATIVO.md` (`WOTM_INPUTREC` v4 row), `WEB.md`, `FORMATOS.md` (the file format is a game-adjacent format of ours) | 50 | `doclint.py` |
| | **Replays total** | **about 1,150 with tests (about 870 of code)** | |

### Risks

1. **The snapshot across machines.** The drop-in's restore is proven in its e2e (Chrome and Firefox, one machine) and refused on a size
   mismatch, not yet proven native against wasm or on a phone. Every watcher is a free test of it (its hashes against the room's agreed
   hashes, report-only), so the first week of watchers tells us; the `watch.mjs` run makes it a gate.
2. **Donor uplinks.** Without the cache (S6), every watcher costs two members 5 MB of upload. Ship S6 with S1 if the world gets watchers
   in waves; the cache is server-only.
3. **Slow watchers.** A device at s near 1 never finishes the catch-up and is dropped after 15 s of no progress; a device between 1 and
   1.3 takes long (W / (s - 1): 3 s of gap at s 1.1 is 30 s). The card must say what is happening ("catching up, 8 s behind") so it does
   not look hung. Phones are likely below the floor; Watch stays visible to them and fails honestly.
4. **Sound engine state.** PR #271 (`sightama/sound-flat-state`) changes the sound engine's state to plain data and the drop-in encoder
   serializes the rollback pieces, so whichever merges second must re-run `dropin.mjs`; watchers inherit whatever the result is. A sound
   bank loaded after the fight's start is still a known limit of the state (the drop-in note's "Sound banks" risk); a watcher arriving
   after such a change would desync and be told so.
5. **`localView()` is a `static const`** read once from the environment and used across `wotm_live.inc`; making it switchable touches the
   HUD, the sound listener and the chase camera's per-seat state. Drawing only, no desync risk, but the most spread-out edit in S3.
6. **Wire level discipline.** A new lobby level (5) and a new `Welcome` value must follow the "Wire versions" rules in `ONLINE.md` (a server
   sends a level 5 line only to a client that said 5; the page's `WIRE` constant and `web/lobby.test.mjs` keep it equal to `kWire`).
7. **Server state growth.** `Match::watchers`, the cache and the replay writer are the first things that make the server hold more than
   seconds of a fight. All three are bounded (cap, 60 s expiry, rotation by size), and the sizing note's memory numbers must be
   re-measured with watchers (S6).
8. **Replays retire with every simulation change.** Expected and explicit (the refusal names it); the "Last fights" list should hide files
   recorded under another simulation id rather than show dead links. A deploy of a simulation change ends the replayability of the
   world's history; a note in the deploy pipeline doc (the `playwotm` deploy memory) should say so.
9. **Privacy.** A watcher sees players' names as members do; a replay file carries the names (section 4, "What a replay holds about
   players"). Nothing a member does not already see; the retention limits bound how long the public server keeps them.
10. **Estimates.** The line counts assume the drop-in branch as it is at `26db8bac`; its review may move things (the `Transfer` shape, the
    joiner's exclusions) and the S1 estimate with them.

## Decisions (coordinator, 2026-12-03)

1. Watchers are lobby members with a watcher role and a separate `Match::watchers` list on the server, never a seat.
2. The server caches the last agreed state for 60 s so a wave of watchers costs the donors one upload.
3. Cap of 8 watchers per fight; `--spectate-delay` optional and off by default.
4. The server records every world fight; private lobbies only on `SET replay=1`; retention by age (newest 7 days) and a total size cap,
   oldest deleted first; the doc states what player data a replay holds (names).
5. Phases as written. Building starts only after the drop-in branch merges, since spectating reuses its snapshot path.

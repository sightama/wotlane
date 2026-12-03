# Spectate and replays: design and plan (2026-12-03, in progress)

Limitation 3.4 part 2 (`~/.claude/handoffs/wotm-limitations.md`), after the world's mid-fight drop-in (branch `sightama/wotlane-drop-in`,
PR to come). Status: research done, the design text is being written. This note is a checkpoint so the work survives a paused session.

## What is read and settled so far

- **Claims:** no open issue, PR or branch on spectating or replays (`gh issue list --search`, `gh pr list`, remote branches of the last
  two weeks); Jake's only open PR is #4 (launcher bug report). Nobody else is on this.
- **Drop-in path to reuse** (drop-in branch at `26db8bac`, docs in its `docs/ONLINE.md` "The global world" and the design note at
  `9c0950fd:docs/investigacoes/2026-11-30/global-world-dropin/README.md`):
  - Lobby: `JOIN` of a fighting world reserves a bot seat (`Server::reserveSeat`, `takeableSeat`) and answers the fight's `MATCH` line
    with `join=1`; the page turns it into `WOTM_NETBOTS` and `WOTM_NETJOIN=1` (`web/lobby.js matchEnv`).
  - Match: `Join{token}` -> `Welcome{slot, players}`, `Start{delay}`, then `attachJoiner`; the state is asked of two donors
    (`SnapshotAsk`), relayed in 32 KB `SnapshotPart`s only where both agree (`Match::Transfer`), inputs from the asked frame are kept
    for the joiner (`Slot::need`/`sent`, `relayEnd`, `discardBefore`), the joiner is outside pace, holdback and the room's hash quorum
    (`Slot::joiner`, `hashFrom`, `checkJoiner` against `Match::agreed`), then `Ready` -> `Takeover T`.
  - Game: `native/runtime/wotm_dropin.inc` (phases FirstFrame, Waiting, CatchingUp, Ready, Playing; `kReadyWithin` 6, `kGiveUpSec` 15),
    `native/wotm_dropin.hpp` (delta against the first frame: changed 4 KB chunks and pages, streams by hash), the client's
    `snapshot()`/`restored()`/`ready()`/`takeoverFrame()` and `InputTimeline::startAt`.
  - Wire level 4 (`proto::kWireDropIn`); the drop-in messages go only to a world fight whose members are all at 4.
- **Measured numbers to size with** (`docs/investigacoes/2026-12-02/server-sizing/README.md`): one 8-member room costs the server about
  9.2% of a vCPU on the e2-micro (3.4% of a core on loopback), about 5.5 KB/s down per client over wss, 2 to 3 MB resident for 1 to 8
  rooms; the input map is trimmed to what members still need. Snapshot delta: 1.2 to 1.7 MB as changed 4 KB pages at 1 to 5 minutes
  (design note), the coordinator's brief says 4 to 5 MB in the live runs; catch-up speed s about 2.2 (Chrome, 8 monsters at 30 Hz) and
  1.32 (Firefox).
- **Presentation to reuse:** `WOTM_LOCALPLAYER` picks one seat's view (`wotm_live.inc localView()`, a static read once: must become
  switchable); seats 5 to 8 draw with the native chase camera (`native/wotm_chasecam.hpp`) and native HUD, seats 1 to 4 with the game's
  own view and HUD driven by that player's synced camera input.
- **Replay base:** `WOTM_INPUTREC`/`WOTM_INPUTPLAY` (`native/net/wotm_inputfile.hpp`, `WOTMINP` v3: 20-byte records per seat per frame,
  final frames only) already record and replay a fixed-step fight; the file lacks the match configuration (stage, monsters, seed, bots,
  step, simulation id) and the room's agreed hashes.

## Design direction (to be written out)

1. A spectator is a lobby member with a watcher role (new lobby line `WATCH <code>`), never a seat: `Match::watchers` next to `slots`,
   excluded from seats, countdown, votes, pace, holdback, quorum and `fillBots`; it gets `Welcome` with no seat, `Start`, the snapshot
   through the same `Transfer` (one agreed state cached per match and served to every watcher arriving while its inputs are retained, so
   a wave of watchers costs the donors one upload), then `Inputs` for every seat and sends only acks. Per watcher about 5.5 KB/s down and
   about 1% of a vCPU (server plus Caddy), cap `--spectators` per fight (default 8). Optional relay delay for watchers against stream
   sniping. A watcher more than 15 s behind is dropped.
2. The game runs the drop-in phases without `Ready`/`Takeover`: `WOTM_NETWATCH=1`, follows a seat (keys 1 to 8, Tab), overlay with the
   followed player and the lag; a watcher that presses Play becomes a joiner without a new snapshot (phase 2).
3. On rotation watchers leave with the members and the page rejoins the world as a watcher (same `REJOIN_TRIES` path), with a Play
   button during the countdown.
4. Replays: `WOTMINP` v4 header with the `MATCH` configuration, simulation id and the agreed hashes; the server records every world fight
   (`--replay-dir`, about 290 KB raw and about 30 KB compressed per minute at 8 seats and 30 Hz); playback through `?replay=` with the
   watcher's view code, pause and 2x/4x, a hash check that names the frame where a replay diverges; seeking by keyframes later.
5. Estimates: spectate about 1,100 to 1,500 lines with tests (server 350 + 250 tests, client 80, game 250, page 150 + 60, e2e 200,
   load tool 80, docs 60); replays about 1,000 to 1,150.

Next: write sections 1 to 5 in full, with the step-by-step plan, tests and risks, then ask the coordinator to review.

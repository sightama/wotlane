# Global World: mid-fight drop-in (design, spike, plan), 2026-11-30

Question: Lane chose one never-ending city fight (Tsunopolis, 8 seats, respawns, K/D counter, Glass and Grow). How does someone join a
fight that is already running, given that the server holds no game state (it relays inputs; the game runs only on the clients)?
Compared: snapshot transfer, input-replay catch-up, and bot takeover. Earlier analysis: `docs/investigacoes/2026-11-30/global-world/README.md`
section 3.6 (on master, PR #238).

**Answer: snapshot transfer with a bot-takeover seat, the snapshot sent as a delta from the fight's first frame.** A spike (branch
`spike/latejoin-snapshot`, not for merge) shows that a tab which boots late and restores another tab's whole-state snapshot plays on
identical to the tab that made it and to a tab that played from frame 0: Chrome and Firefox, 1 vs 1 at 60 Hz and 8 monsters at 30 Hz,
snapshots taken up to 5 minutes into the fight, and in the longest run 90 hashed frames (3 minutes of play) after the restore, 0
differing. The hash covers what the snapshot holds, so this shows that the snapshot restores across processes and engines and that
nothing outside it diverged in these fights; it cannot see state the snapshot leaves out (see the risks). Measured offline from the same
snapshots, what changes between an early frame (frame 1 or 60; a joiner can compute it by itself) and the snapshot is about 0.4 MB
after 1 minute and 0.6 MB after 5 minutes (brotli), or 1.2 to 1.7 MB sent as changed 4 KB pages, against 12 MB for the whole snapshot;
how it grows over a long fight (30 to 60 minutes; its bound is the whole 49 MB) is not measured. **The spike restored whole snapshots;
the delta encoding and its restore are not built yet** (plan step 1). Replay from frame 0 cannot work for a never-ending fight (the
history grows without bound), and bot takeover is not a transport: it is how the joiner gets a seat, and it is needed with either
transport.

What the spike does **not** show: a fight with human inputs (offline, the net input queue and delay are not in play), the world mode
(#245's last-monster-standing, respawns, fight book), rollback (#248) on, a native client against a browser, a phone, and the delta
restore. Each is a step of the plan below.

## The three options

| | Snapshot transfer (recommended) | Input-replay catch-up | Bot takeover |
|---|---|---|---|
| What it is | A member's client serializes the whole state at an agreed frame F; the joiner restores it and plays on with the inputs from F | The joiner boots the stage and replays every input since frame 0 faster than real time | All seats hold a monster from the start; empty ones are bots; a joiner takes a bot's seat at a recorded frame and a leaver hands it back |
| Role | state transport | state transport | seat model (needed with either transport: monsters are fixed at the stage load) |
| Size | whole state 49.2 MB plus 12.1 MB of music samples (61.3 MB raw, 22 MB gzip). Delta from an early frame, measured offline: 408 to 412 KB after 1 min, 575 KB after 5 min (8 monsters, brotli); 1.2 to 1.7 MB as changed 4 KB pages | inputs from frame 0: 8 players x 30 Hz x a few bytes, under 1 MB per 5 minutes | none of its own |
| Time to be live | boot + transfer + restore + catch-up of the time F to live (table below) | T / (s - 1) for a fight T seconds old at s times real time. After 10 minutes: 8 minutes at s = 2.2 (Chrome, 8 monsters), 31 at s = 1.32 (Firefox); never on a device near s = 1 | n/a |
| Never-ending fight | unaffected (the delta grows slowly with the wreckage) | unworkable: the history and the catch-up grow forever | n/a |
| Server's role | asks a member for the snapshot at frame F, relays it (one 0.4 to 2 MB transfer), keeps the inputs from F, runs the takeover handshake | keeps every input since frame 0 for as long as the fight lives | records the takeover as an event at a frame in the input stream |
| Determinism risk | state the snapshot misses (none in the spike's fights; see the risks below); a snapshot from a broken or cheating member | none new: the replay is the lockstep itself | the seat's AI-only settings must switch exactly at the frame |
| Phone | 0.4 to 1.7 MB is fine on mobile data; the catch-up needs a device faster than the room (table below) | not viable | n/a |

s, the catch-up speed, is the frame period over the cost of a frame: 1 vs 1 at 60 Hz about 2.9 in Chrome and 1.5 in Firefox (roadmap
A3); 8 monsters at 30 Hz about 2.2 in Chrome and 1.32 in Firefox (synctest cost table, 15.2 and 25.2 ms a frame against 33.3, on a
shared machine). Phones are unmeasured and probably below 1.3.

## Spike

Code (branch `spike/latejoin-snapshot`, throwaway): `native/runtime/wotm_rollback.inc` gets a late-join mode next to the synctest
(`WOTM_LATEJOIN_SAVE=<frame>`, `WOTM_LATEJOIN_LOAD=<frame>`, `WOTM_LATEJOIN_HASH=<k>`) that serializes rollback's existing snapshot (the
pieces `WOTM_SYNCTEST` restores: guest RAM, upper RAM in use, scratchpad, CPU context, VU0, the runtime's host state, fixed-step
counters, orbit camera, modifiers, intro flag, sound engine) with its blobs as content, and hands it to the page through
`MAIN_THREAD_EM_ASM`. `tools/browser_mp_test/latejoin_spike.mjs` runs three headless, muted tabs, each in its own browser context and so
its own wasm instance, on a direct AI vs AI fight with fixed step: a host that hands out its snapshot at frame N, a reference that plays
from frame 0, and a joiner that boots after N, restores the host's snapshot (gzip through the harness) at its own frame 59 and plays on.
Every tab hashes the whole snapshot every 60 frames (each piece and every blob); the hashes are compared frame by frame, and the run
passes only with no difference and at least 5 hashes the joiner computed after the restore. `tools/browser_mp_test/latejoin_churn.mjs`
measures what changed between two saved snapshots.

| run | fight | snapshot frame N | joiner (host and reference: Chrome) | hashes the joiner computed after the restore, equal to host and reference | host vs reference |
|---|---|---|---|---|---|
| r1 | 1 vs 1, 60 Hz | 600 | Chrome | 10 of 10 (frames 660 to 1200, 9 s) | 21 / 0 differ |
| r2 | 8 monsters, 30 Hz | 1800 | Firefox | 15 of 15 (1860 to 2700, 28 s) | 46 / 0 |
| r3 | 8 monsters, 30 Hz | 9000 (5 min) | Chrome | 10 of 10 (9060 to 9600, 18 s) | 161 / 0 |
| r4 | 8 monsters, 30 Hz | 1800 | Chrome | 2 of 2 (too short for the pass rule added later) | 33 / 0 |
| r5 | 8 monsters, 30 Hz | 3600 | Firefox | 90 of 90 (3660 to 9000, 3 min) | 151 / 0 |

r1 to r5 ran with the spike's hash switch named `WOTM_STATEHASH`, which `wotm_sync` also reads (a per-frame RAM hash file), so those
tabs also hashed 32 MB a frame into a file named "60"; it does not touch the comparison but slows the tabs. The switch is now
`WOTM_LATEJOIN_HASH`. Their `report.json` also carries a flat-offset delta (11 MB) that the size-changing sound piece misaligns;
`latejoin_churn.mjs` gives the right figures, and the harness no longer writes the old ones.

Costs, on a machine shared with other workers: restore 2.2 to 5.4 ms; decode 15 to 42 ms (232 ms once under load); save 8 to 10 ms
(18 and 29 ms for the very first save in a tab); serialize and hand out 17 to 26 ms (91 ms and 1.2 s for the first one in a tab).

What changes between an early frame and frame 1800 (8 monsters, `latejoin_churn.mjs` on r2, frame 60 to 1800): about 460 KB of guest RAM
(spread over 0x240000 to 0x840000), 34 KB of upper RAM, 3 KB of scratchpad, the CPU context and VU0, and the sound engine's state
(19 to 26 KB, a different size each time). The four blobs (12.1 MB) are music-stream samples; their hashes were the same in every tab at
frame 0, so a joiner can read them from its own disc data instead of receiving them (not built: the spike sends them).

## Recommended design

1. **Seat (bot takeover).** All 8 seats hold monsters from the fight's start; a seat without a human is a bot. A join is the event
   "seat k goes from the AI to player p at frame T", carried in the input stream so every client applies it at T; leaving hands it
   back at a frame. Seats 5 to 8 can switch between the game's AI and a pad today (`padAI` in `wotm_multi.inc`); seats 1 to 4 need the
   upstream `WOTM_AIVSAI=<list>` (bots in player seats). The seat's AI-only settings (damage factor, special weapon rules, air
   acceleration) switch at T. `WOTM_AIVSAI` is in the config hash, so the changing seat list must travel as events, never through it.
   K/D is per seat in the guest (#245); the page shows it per person from frame T. The joiner plays the bot's species: picking a species
   means picking among the free bot seats.
2. **Baseline.** The joiner boots the world's stage with the world's configuration (stage, monsters, seed, modifiers, mods digest: what
   the config hash covers) and stops at the fight's first boundary (`g_index` 0, before any input applies: the lockstep's first frames
   are neutral). That state depends on the configuration only, so it equals every member's: nothing has to be sent for it.
3. **Snapshot at an agreed frame.** The server picks a donor (the member with the best measured frame headroom, desktops first; another
   member if it fails; never the joiner) and sends it "snapshot at frame F", a little ahead of live. F must be a confirmed frame: with
   rollback (#248) on, a frame every member's input for has arrived, saved outside a resimulation (`resimulating()`), so the snapshot is
   never speculative. At F the donor saves (8 to 10 ms on the game thread) and, off the game thread, sends
   what differs from the first frame, compressed, with music blobs as (stream, offset) references: either changed 4 KB pages (it keeps
   12 000 page hashes of its own first frame, 100 KB; 1.2 to 1.7 MB) or the XOR form if it keeps a whole first-frame copy (49 MB; 0.4
   to 0.6 MB; desktops only).
4. **Relay, catch-up, takeover (the handshake).** The server relays the delta in chunks and keeps the room's inputs from F. Seat k stays
   a bot the whole time, so the room never waits for the joiner. The joiner applies the delta at its boundary, restores, and runs the
   inputs from F unpaced, outside the lockstep barrier, holdback and pace. Its input timeline is built only from the server's retained
   inputs (every member's, frames F onward, including the ones queued for F to F + delay before the snapshot); its own sampling, delay
   schedule and sends start at T. When it is within a few frames of live it says READY; the server then picks T = live + margin (the input
   delay plus a few frames), sends the takeover event to everyone, and the joiner's input for seat k counts from T. A joiner that does
   not reach READY within a time limit (or drops) is forgotten, seat k simply stays a bot, and the joiner waits as a spectator and
   retries.
5. **Trust and checking.** The existing RAM hash (every 32 frames, guest RAM only, as 256 hashes of 128 KB blocks, server-compared)
   checks the joiner, but the server keeps it out of the room's compare until it has passed: its hashes for the frames it caught up
   through are checked against the ones the room already sent (the server keeps them with the retained inputs), and a joiner-only
   mismatch drops the joiner (who retries from another donor), never ends the room. Upper RAM and host state are not in that hash; a
   joiner-only divergence there surfaces when it reaches guest RAM. The decoder bounds every count and size it reads (a snapshot comes
   from another player's machine).
6. **Join gate.** The catch-up window W is the time from F to live: donor pick, save, upload, relay, apply and restore, about 2 to 5 s
   estimated. Catch-up then takes W / (s - 1):

   | s | W = 2 s | W = 3 s | W = 5 s |
   |---|---|---|---|
   | 2.2 (Chrome, 8 monsters) | 1.7 s | 2.5 s | 4.2 s |
   | 1.5 | 4 s | 6 s | 10 s |
   | 1.32 (Firefox, 8 monsters) | 6.3 s | 9.4 s | 16 s |
   | 1.1 | 20 s | 30 s | 50 s |

   The joiner estimates s from its own frames after its first seconds (the first frames carry the browser's compile warm-up; the spike
   saw a 1.2 s first hand-out), keeps measuring it during the catch-up, and gives up on the seat (spectator, retry later) when the
   catch-up will not end within the gate; it is offered the join only above a floor (about 1.3), below which it could not keep up with
   the room anyway (the holdback would drop it). Time from Join to playing on a desktop, estimated: cold boot 6 to 15 s (Chrome 6.1 to
   10.8, Firefox 6.4 to 14.6 on fast fiber, 17 to 30 s on 20 Mbit/s: `docs/investigacoes/2026-11-23/online-experience.md`, before the
   whole-game prefetch) plus W plus the catch-up: about 10 to 25 s on fast fiber, up to about 50 s on 20 Mbit/s in Firefox. **Phones
   are unmeasured** (s, boot time, and the memory for a 61 MB snapshot, which the delta form avoids): many are likely below the floor
   and could only watch as spectators (which need a full simulation too, so even that is unproven on a phone).

## Determinism risks

- **State outside the snapshot.** The synctest made the snapshot complete for restores in one process; the spike shows it complete
  across processes and two browser engines for a plain fight. Still open: the world mode (#245's PR reports that its last-monster-standing
  host state first missed the snapshot, 40 mismatches, so every new host module must add its piece); the guest threads besides the
  fight's and their kernel objects (`addPieces` logs them as not saved; identical in a fresh boot of the same configuration, which is
  why the spike passes, but anything that changes them mid-fight would not travel); and `randomAI`'s generator (below). The world-mode
  e2e must rerun this spike's comparison with the world on.
- **Camera and the other small pieces are room state, not presentation.** `orbit::g_cam` holds one camera per view driven by each
  player's synced camera input and writes the game's camera pose into guest RAM (the synctest found that leaving it out breaks RAM);
  every client computes it alike in a net match, so the joiner must inherit it. The same goes for the intro flag, the modifiers' tables
  and the sound engine, which the game polls.
- **Native against wasm.** The pieces hold no host pointers (the CPU context holds registers only), but several are raw `sizeof`
  copies (`R5900Context`, the runtime's host blocks, `orbit::g_cam`/`g_in`) that the no-padding check in `Writer::pod` does not cover; a
  struct of another size on MSVC x64 than in wasm would make the restore refuse the snapshot (the piece's size differs). Plan step 1
  checks the sizes and restores a native snapshot in a tab and the reverse.
- **Host RNGs.** The `std::mt19937` in `wotm_levelsel.inc` picks a RANDOM stage in the menu. The one in `wotm_skins.inc` (`randomAI`,
  seeded by `WOTM_SEED`) picks the AI monsters' skins when a match is set up and is not in the snapshot: if the world's respawns call
  `randomAI` mid-fight, its state must join the snapshot (to check against #245).
- **Upper RAM ranges** come from the end of the stage load (`g_lastLoadEnd`). The restore writes the ranges the snapshot carries; the
  joiner's own load must end at the same place, which the same configuration gives. The encoder should carry the load end and refuse a
  mismatch.
- **Sound banks** live in the host engine, not in the snapshot. A bank the room loaded after the fight's start (a stage event) is missing
  from the joiner's baseline: the snapshot should carry the bank list, and the joiner loads them before it restores.

## Implementation plan (after #240, #243, #245 and the rollback PR #248 land)

| step | what | lines (estimate) |
|---|---|---|
| 1 | Portable snapshot: the encoder (blobs as disc references, load end, sound bank list), the page-hash delta and its restore on a baseline (the spike did not run this), a size check of every piece, a native vs wasm check (a native save restored in a tab and the reverse; needs a native run with a window or a hidden-window switch); tests in `wotm_native_test.cpp` for the encoder and the delta | 450 |
| 2 | Protocol and server: JOIN of a running world, donor choice and fallback, snapshot request at frame F, chunked relay (WebSocket binary and ENet), input and hash retention from F (a flat buffer, not the `std::map` the section 3.6 note sized), the READY and takeover handshake with its time limit, hand-back on leave, the joiner outside the barrier, holdback and the room's hash compare until it passes its own check, a joiner-only mismatch that drops the joiner and never the room, the confirmed-frame rule with rollback (#248); tests in `wotm_net_test.cpp` with a fake donor | 900 |
| 3 | Game: seat switch between AI and pad at a frame for seats 5 to 8 (and 1 to 4 with upstream `WOTM_AIVSAI=<list>`), AI-only settings switched with it, K/D per seat from T, every new host state of the world mode in the snapshot | 300 |
| 4 | Joiner client and page: boot the world's configuration to frame 0, measure s, receive and apply the delta, unpaced catch-up, READY; the waiting card shows progress and the join gate | 400 |
| 5 | Checks: headless e2e (3 to 8 tabs with the world mode on, a joiner mid-fight, mixed browsers and aspect ratios, a joiner from a bad donor, a joiner that drops during catch-up, human-driven seats), a desync matrix scenario "join", the delta's growth over a 30 to 60 minute fight, s and boot time on a real phone, the live smoke | 450 |
| | **total** | **about 2 500** |

Shared with section 3.6's replay plan: the barrier and holdback exclusion and the input retention (part of roadmap A3's 750 lines), here
inside steps 2 and 4. Not needed: replay from frame 0 (A1, about 950 lines). Spectators reuse steps 1, 2 and 4 (a joiner without a seat).

## Decisions (coordinator, 2026-11-30, for Lane's review)

1. Bot takeover on seats 5 to 8 for now; all 8 once upstream `WOTM_AIVSAI=<list>` lands.
2. Catch-up on the joiner only; the room never stalls for a newcomer. A joiner that cannot catch up within the join gate waits as a
   spectator and retries.
3. Donor: the member with the best measured frame headroom (desktops first), any member as a fallback, never the joiner.

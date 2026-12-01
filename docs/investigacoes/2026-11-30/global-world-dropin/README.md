# Global World: mid-fight drop-in (design, spike, plan), 2026-11-30

Question: Lane chose one never-ending city fight (Tsunopolis, 8 seats, respawns, K/D counter, Glass and Grow). How does someone join a
fight that is already running, given that the server holds no game state (it relays inputs; the game runs only on the clients)?
Compared: snapshot transfer, input-replay catch-up, and bot takeover. Earlier analysis: `docs/investigacoes/2026-11-30/global-world/README.md`
section 3.6 (on master, PR #238).

**Answer: snapshot transfer, delivered as a small delta, with a bot-takeover seat.** A spike (branch `spike/latejoin-snapshot`, not
for merge) shows that a tab which boots late and restores another tab's whole-state snapshot is identical to the tab that made it and
to a tab that played from frame 0, in Chrome and Firefox, 1 vs 1 at 60 Hz and 8 monsters at 30 Hz, up to 5 minutes into the fight: 0
differing frames in 4 runs. Because a joiner can rebuild the fight's first frame by itself, what has to travel is only what changed
since then: about 0.4 MB after 1 minute and 0.6 MB after 5 minutes (brotli), or 1.2 to 1.7 MB in the simpler page-granular form,
against 12 MB for the whole snapshot. Replay from frame 0 cannot work for a never-ending fight (its history grows without bound) and
bot takeover is not a transport at all: it is how the joiner gets a seat, and it is needed with either transport.

## The three options

| | Snapshot transfer (recommended) | Input-replay catch-up | Bot takeover |
|---|---|---|---|
| What it is | A member's client serializes the whole state at an agreed frame F; the joiner restores it and plays on with the inputs from F | The joiner boots the stage and replays every input since frame 0 faster than real time | All seats hold a monster from the start; empty ones are bots; a joiner takes a bot's seat at a recorded frame and a leaver hands it back |
| Role | state transport | state transport | seat model (needed with either transport: monsters are fixed at the stage load) |
| Size | whole state 49.2 MB plus 12.1 MB of music samples (61.3 MB raw, 22 MB gzip). Delta from the joiner's own first frame: 408 KB (1 min, 8 monsters), 575 KB (5 min) brotli; 1.2 to 1.7 MB if only changed 4 KB pages are sent | inputs: 8 players x 30 Hz x a few bytes, under 1 MB for 5 minutes, but from frame 0 | none of its own |
| Time to be live | boot (6 to 15 s cold, measured live) + transfer (about 1 to 2 s on 10 Mbit/s) + restore (3 to 5 ms, plus 15 to 230 ms to decode) + catch-up of the few seconds that passed meanwhile | T / (s - 1) for a fight T seconds old at s times real time: Chrome 1 vs 1 s = 2.9, Firefox 1.5; 8 monsters at 30 Hz about 2.2 in Chrome and 1.3 in Firefox (synctest cost table on a shared machine, 15 and 25 ms a frame against 33). After 10 minutes: 8 minutes in Chrome, 31 in Firefox; never on a phone | n/a |
| Never-ending fight | unaffected (the delta grows slowly with the wreckage) | unworkable: the history and the catch-up grow forever | n/a |
| Server's role | asks a member for the snapshot at frame F, relays it (one 0.4 to 2 MB transfer), keeps the inputs from F, schedules the takeover | keeps every input since frame 0 for as long as the fight lives | records the takeover as an event at a frame in the input stream |
| Determinism risk | state the snapshot misses (none found; see below); a snapshot from a cheating or broken member (checked by the RAM hash every 32 frames that already exists) | none new: the replay is the lockstep itself | the AI-only settings of the seat must switch exactly at the frame |
| Phone | delta 0.4 to 1.7 MB is fine on mobile data; the catch-up needs a device a bit faster than the room, which the holdback already requires | not viable | n/a |

## Spike

Code (branch `spike/latejoin-snapshot`, throwaway): `native/runtime/wotm_rollback.inc` gets a late-join mode next to the synctest
(`WOTM_LATEJOIN_SAVE=<frame>`, `WOTM_LATEJOIN_LOAD=<frame>`, `WOTM_STATEHASH=<k>`) that serializes rollback's existing snapshot (the
same pieces `WOTM_SYNCTEST` restores: guest RAM, upper RAM in use, scratchpad, CPU context, VU0, the runtime's host state, fixed-step
counters, orbit camera, modifiers, intro flag, sound engine) with its blobs as content, and hands it to the page through
`MAIN_THREAD_EM_ASM`; `tools/browser_mp_test/latejoin_spike.mjs` runs three headless, muted tabs, each its own wasm instance, on a
direct AI vs AI fight with fixed step: a host that hands out its snapshot at frame N, a reference that plays from frame 0, and a joiner
that boots after N, restores the host's snapshot (gzip through the harness) and plays on. Every tab hashes the whole state every 60
frames, and the hashes are compared frame by frame. `tools/browser_mp_test/latejoin_churn.mjs` measures what changed between two
snapshots.

| run | fight | host frame N | joiner | joiner vs host | joiner vs reference | host vs reference |
|---|---|---|---|---|---|---|
| r1 | 1 vs 1, 60 Hz | 600 | Chrome | 12 equal, 0 differ | 12 / 0 | 21 / 0 |
| r2 | 8 monsters, 30 Hz | 1800 | **Firefox** (host Chrome) | 17 / 0 | 17 / 0 | 46 / 0 |
| r3 | 8 monsters, 30 Hz | 9000 (5 min) | Chrome | 12 / 0 | 12 / 0 | 161 / 0 |
| r4 | 8 monsters, 30 Hz | 1800 | Chrome | 4 / 0 | 4 / 0 | 33 / 0 |

Every joiner restored at its own frame 59 a snapshot from frame 600 to 9000, i.e. from another point of the fight and another wasm
instance (and in r2 another browser engine), and continued identical. Restore 2.9 to 5.4 ms; decode 15 to 30 ms (232 ms once under
load). Host save 8 to 10 ms, serialize and hand out 17 to 26 ms. Machine shared with other workers (load up to 24).

What changes between the joiner's own first frame and the host's frame N (8 monsters, `latejoin_churn.mjs`): about 460 KB of guest
RAM (spread over 0x240000 to 0x840000), 34 KB of upper RAM, 3 KB of scratchpad, the CPU context and VU0, and the sound engine's state
(19 to 26 KB, a different size). The four blobs (12.1 MB) are music-stream samples the joiner can read from its own disc data.

## Recommended design

1. **Seat (bot takeover).** All 8 seats hold monsters from the fight's start; a seat without a human is a bot. A join is the event
   "seat k goes from the AI to player p at frame F", carried in the input stream so every client applies it at F; leaving hands it
   back at a frame. Seats 5 to 8 can switch between the game's AI and a pad today (`padAI` in `wotm_multi.inc`); seats 1 to 4 need the
   upstream `WOTM_AIVSAI=<list>` (bots in player seats). The AI-only settings of those seats (damage factor, special weapon rules, air
   acceleration) switch at F. K/D is per seat in the guest (#245); the page shows it per person from the takeover frame.
2. **Baseline.** The joiner boots the world's stage with the world's configuration (stage, monsters, seed, modifiers, mods digest:
   the same values the config hash covers) and stops at the first fight frame, before any input applies (the lockstep's first frames
   are neutral). That state depends on the configuration only, so it equals every member's frame 1: no transfer needed for it.
3. **Snapshot at an agreed frame.** The server picks a donor (a member on a desktop with a good link; another one if it fails), and
   sends it "snapshot at frame F", F a little ahead. At F the donor saves (8 to 10 ms on the game thread) and, off the game thread,
   sends the pieces that differ from its frame-1 page hashes (it keeps 12 000 page hashes, 100 KB, not a 49 MB copy), compressed,
   with music blobs as (stream, offset) references. 1.2 to 1.7 MB; a donor that keeps a full baseline copy could send the 0.4 to
   0.6 MB XOR form instead (desktop only).
4. **Relay and inputs.** The server relays the delta to the joiner in chunks and keeps the room's inputs from F. The joiner applies
   the delta to its baseline at its boundary, restores, then runs the inputs from F unpaced until it reaches the live frame (a few
   seconds of frames), outside the lockstep barrier, holdback and pace (roadmap A3's barrier exclusion), then the takeover happens at
   the agreed frame and it plays.
5. **Trust and checking.** The existing RAM hash every 32 frames (server-compared) covers the joiner from its first live window: a
   bad snapshot shows as a joiner-only desync, and the joiner retries from another donor. A donor never sees anything from the joiner.
6. **Phones.** About 15 to 25 s from tapping Join to playing, dominated by the cold boot (prefetched disc data and a cached wasm cut
   that; zero-waits items 1 and 2). The joiner must compute the room faster than real time to catch up, which the holdback already
   requires of every member.

## Determinism risks and what covers them

- **State outside the snapshot.** The synctest made the snapshot complete for restores in one process; the spike shows it is also
  complete across processes and across two browser engines (the host state is serialized, not pointed at). Not yet shown: native
  (x86 MSVC, ARM) against wasm. The pieces are plain data with no padding (`has_unique_object_representations` in `wotm_rollback.hpp`)
  and no host pointers (the CPU context holds registers only), so the layout is the same; plan step 1 checks it.
- **Host RNGs.** The `std::mt19937` in `wotm_levelsel.inc` picks a RANDOM stage in the menu. The one in `wotm_skins.inc` (`randomAI`,
  seeded by `WOTM_SEED`) picks the AI monsters' skins when a match is set up; it is not in the snapshot, so if the world's respawns
  (#245) call `randomAI` mid-fight, its state has to join the snapshot (to check once #245 lands). The net client's RNG is not game state.
- **Upper RAM ranges** come from the end of the stage load (`g_lastLoadEnd`). The restore writes the ranges the snapshot carries, so
  the joiner gets the donor's; the joiner's own load must end at the same place for anything above it to match, which the same
  configuration gives. The encoder should carry the load end and refuse a snapshot whose value differs.
- **Sound banks** live in the host engine, not in the snapshot. A bank the room loaded after the fight's start (a stage event) is
  missing from the joiner's baseline: the snapshot should carry the bank generation and the list of loaded banks, and the joiner loads
  them before it restores (the synctest treats a bank change as a barrier for the same reason).

## Implementation plan (after #240, #243, #245 and the rollback PR #248 land)

| step | what | lines (estimate) |
|---|---|---|
| 1 | Portable snapshot: the late-join encoder (pieces, blobs as disc references), page-hash delta and its decoder; unit tests; a native vs wasm check (a native save restored in a browser tab and the reverse, needs a native run with a window or a hidden-window switch) | 450 |
| 2 | Protocol and server: JOIN of a running world, donor choice and fallback, snapshot request at frame F, chunked relay (WebSocket binary and ENet), input retention from F, takeover and hand-back events, joiner outside the barrier until live; tests in `wotm_net_test.cpp` with a fake donor | 700 |
| 3 | Game: seat switch between AI and pad at a frame for seats 5 to 8 (and 1 to 4 with upstream `WOTM_AIVSAI=<list>`), AI-only settings switched with it, K/D per seat from the takeover frame | 250 |
| 4 | Joiner client and page: boot the world's configuration to frame 1, receive and apply the delta, unpaced catch-up, enter the lockstep; the waiting card shows progress | 400 |
| 5 | Checks: headless e2e (3 to 8 tabs, a joiner in mid-fight, mixed browsers and aspect ratios, a joiner from a bad donor), a desync matrix scenario "join", the live smoke | 400 |
| | **total** | **about 2 200** |

Against section 3.6's replay plan (about 2 950 lines with the A1 replay and A3 spectate work it depends on), this is smaller and does
not need A1. Spectators can reuse steps 1, 2 and 4 (a joiner without a seat).

## Questions for Lane

1. Does a joiner have to wait for a bot seat (seats 5 to 8 until upstream `WOTM_AIVSAI=<list>` lands), or should seats 1 to 4 wait for it?
2. Is a brief catch-up (a few seconds of fast-forward on the joiner, nothing for the others) fine, or should the room pause for it
   instead (everyone stalls about 1 to 2 s, the joiner needs no headroom)?
3. Should the donor be limited to desktops (smaller XOR delta, more memory) or any member (page delta)?

# More than 8 human players in one fight (D2 part 2, limitation 1.1)

Design note, before code. D2 part 1 (#325, #329, #330) put 16 monsters in one fight: 4 game players and 12 of the game's AIs, behind the
world's `--world-monsters` setting. This note covers the inputs past 8: seats 9 to 16 driven by people, over the network.

## 1. Where the 8 comes from

- **Controllers.** The game reads pads through `scePadRead(port, slot)`: 2 ports x 4 multitap slots, controllers 0 to 7
  (`wotm_sync.inc`, `kControllers = 8`). Every frame's input of each controller comes from the timeline (`InputTimeline(kControllers)`),
  fed by the network in a match.
- **Player slots.** `TheGame` has 4 player slots (`m_monsters[0..3]`); seats 5 to 8 are AIs (`m_monsters[4..7]`) whose
  `Ai::updateInputs` becomes the game's own `GamePad::loadPadInputs(pad, 4 + k)` (`wotm_multi.inc`, `aiUpdateInputsFromPad`), with
  the AI-only corrections (special weapon, damage factor, air motion). In a world fight with drop-in each of seats 5 to 8 switches
  between the AI and a player at a frame by the bot mark of its input (`wotm::seats`, `g_seats[4]`).
- **Protocol and server.** `proto::kMaxPlayers = 8` (seats, `--players` 2 to 8, kills and deaths per seat at most 8, `bots=` lists).
- **Views.** Seats 5 to 8 see a native chase camera (`Snapshot::chase`, `wotm_framecapture.inc`) and their own bars (`emitChaseHud`);
  a spectator follows seats 1 to 8 with keys 1 to 8.

Nothing in the AI slots stops at 8: part 1 already runs `m_monsters[4..15]` as AIs.

## 2. Inputs for seats 9 to 16

Seats 9 to 16 work like seats 5 to 8: AIs in `m_monsters[8..15]` whose `updateInputs` loads a pad. The question is what pad.

`loadPadInputs` (0x13A020) reads every button through `inputGetInput(id, port)` (0x20BE08) and both sticks through
`inputFixAnalogValue(axis, port)` (0x20C390). Below them, the game's input library keeps its state per library port (0 to 7) in fixed
tables, and the read path touches only these:

| Table | Per port | Read path |
|---|---|---|
| 0x779D00 | 32 bytes: the `scePadRead` data (`inputUpdateState` reads it there) | read (buttons, sticks, pressure) |
| 0x779EA0 | the pad's mode | read |
| 0x779F20 | 0x24 bytes: the button map | read; 8 ports end exactly at 0x77A040 |
| 0x77A040, 0x77A0E0 | flags; 0x77A0E0 is "the port is there" | read |
| 0x779F00 | a one-shot latch | read and written by `inputGetInput` |
| 0x779EE0, 0x779EC0 | key-repeat counter and threshold (300) | written by `inputUpdate` each frame, ports 0 to 7 |

plus the input mode (gp-0x6B64, `inputGetInputMode`), which is global. The tables have room for 8 ports, so nothing can be added past
port 7. A seat past 8 borrows port 7 for the length of one call:

- **Swap port 7.** In `Ai::updateInputs` of seat 9 to 16 (`aiUpdateInputsFromPad`): save port 7's pad data, latch, counter and
  threshold; put in the seat's own latch, counter and threshold (host state kept per seat, in the rollback snapshot like the seats'
  AI marks); write the seat's pad data by calling the runtime's own `scePadRead` stub for port 7's controller (port 1, slot 3: library
  port `port + 2 x slot`, as seats 5 to 8 already rely on) with the seat's input from the timeline as the override, so the bytes are
  exactly what the stub writes for any port (its analog and pressure modes included); call `loadPadInputs(pad, 7)`; keep the seat's
  latch, counter and threshold; put port 7's back. Every PC does the same at the same point of the frame, so it stays deterministic,
  and seat 8 never sees the borrowing.
- **Key repeat.** `inputUpdate` advances the counter and threshold of ports 0 to 7 only. The virtual ports start as
  `inputSetInputMode(0)` leaves a port (latch 0, counter 0, threshold 300) and are not advanced; that matters only in input mode 0
  (menus). A fight with seats past 8 logs an error once if it ever runs in input mode 0.
- **Proof of equality:** a check mode (`WOTM_PADCHECK=1`, measurement only) runs seat 8 through the swap path too, from its own input,
  into a scratch `GamePad`, and compares it with the one the normal path loaded: zero differences over a fight of pad input.
- **The timeline** grows to 16 controllers (`kControllers = 16`); the `scePadRead` hook still answers ports 0 to 7 only.
- **The seats' state** (`g_seats`) grows to 12 (seats 5 to 16).
- **Who is a pad AI.** `WOTM_PLAYERS` up to 16: 4 game players and up to 12 pad AIs (`g_padAIs`). A fight with more than 8 seats has
  more than 8 monsters, so it needs the big-fight tables (part 1): every seat is a monster.

Rejected: answering `inputGetInput` and `inputFixAnalogValue` natively for ports 8 to 15 (a second copy of the library's button map,
pressure and dead zone logic to keep equal), and writing the monster's `GamePad` (+0x5024) directly (the same, one level up). The
swap runs the game's own code on the seat's data.

## 3. Cameras and HUD for seats 9 to 16

The same as seats 5 to 8, extended to the index: the native chase camera on the seat's own monster (`WOTM_LOCALPLAYER` 9 to 16,
`Snapshot::chase`), its bars (`emitChaseHud` with `local` up to `4 + g_padAIs`), and a spectator's keys reaching seats 9 to 16
(the page's seat list; on the native window, Shift + 1 to 8). The chase scene is collected once, for the one followed seat, as today.

The game's own views stay at most 4, as the headless profile found (`docs/investigacoes/2026-12-06/headless-profile/README.md`): with 3
or more players it walks 4 views every frame, and those walks are game state (random draws, effects, `EnemyInfo`'s per-player "in my
view" flag for lock-on and targeting, which pedestrian groups update). Seats 5 to 16 have no game view, so the game's lock-on and
targeting that need one stay with seats 1 to 4, as they already are for seats 5 to 8.

## 4. Protocol and server

- **Seats:** `kMaxPlayers` 16. `--players` past 8 is the world's only (lobbies hold 8, `Server::kMaxLobbyPlayers`) and needs
  `--world-build` (only a build with the big-fight tables and 16 controllers can play); every seat is a monster.
- **No new wire level:** the pinned build refuses every page of another build at its HELLO, JOIN and WATCH, and only a build with
  16 seats can be pinned, so no older client reaches a fight past 8. Fights of 8 or fewer keep working for every level.
- **Per-seat lists:** `bots=` and seat lists to 16 (`seatList(..., 16)`); the copy's kills and deaths (`Score`) carry 16, and so do
  the cells the page reads for the K/D overlay and the voice positions (`wotm::matchresult::kMaxSeats`, `wotm_voicepos.hpp`,
  `web/kd_overlay.js`, `web/voice_space.js`; step 5). The result card's score stays at 8 fighters (`kMaxFighters`).
- **Drop-in:** humans still fill seats 1 to 4 first (the game's player slots, with the game's own HUD and camera), then 5 to 16. Takeable
  seats are 5 to 16 (`kFirstTakeableSeat` stays 4).
- **Rates:** a fight of 3 or more seats already runs at 30 Hz (`matchStep`). The sealed inputs grow to about 12 bytes a seat a frame,
  under 6 KB a second for 16 seats; the `Inputs` packet with its redundancy is measured against the ENet and WebSocket limits in the PR.

## 5. The server clock and the server's copy

- **Clock:** nothing changes per seat; the seal already handles every seat alike (a proposal, a late merge, or a repeat). T0 waits
  for every member's first proposal, so 16 members starting at different times lean on the 20 s fallback more often; a member that
  starts late joins the clock late and catches up, as today.
- **Copy:** it plays as the trusted spectator with the same build, so 16 controllers come with it. Its cost at 16 monsters is 14.4 ms
  a frame (43% of a core, `headless_cost.sh`); pad-driven seats skip the AI's thinking, so 16 humans should cost no more than 4 humans
  and 12 AIs. Measured in the proofs.
- **Every device runs 16 monsters (tier 1):** 14.8 ms a frame native, 21.2 ms Chromium and 31.6 ms Firefox on an M1 Max (part 1's
  table), against the 33.3 ms of a 30 Hz frame. A device past that falls behind alone on the clock and is dropped after 5 s behind;
  slow devices are what tier 2 is for.

## 6. What the thin client (tier 2) needs for these seats

Thin spectators exist (#333, #335): they draw the copy's view 0. A thin *player* of seat 9 to 16 needs what any thin player needs
(`docs/investigacoes/2026-12-06/thin-client/README.md` section 5 onward): its inputs as proposals on the clock, and a stream that
follows its own monster. For seats past 4 that stream is the chase view: the copy collects one chase scene per distinct followed seat,
so its cost grows with the thin players it serves (up to 12 chase collections a frame). Nothing in this part blocks that; it is the
thin player work, and the seat number is just which monster the copy's chase follows.

## 7. Plan

Small PRs into `wip/browser`, test first:

1. **Pad input past 8 (game side).** The port-7 swap (`native/wotm_padports.hpp`, pure, with unit tests) in `aiUpdateInputsFromPad`;
   `kControllers` 16, `g_padAIs` up to 12, `g_seats[12]`; `WOTM_PADCHECK`. Proof: a local
   16-seat fight with recorded input (`WOTM_INPUTPLAY`) where every seat's monster moves (`[multi] player N moved`), synctest at 12 and
   16 seats, and the check mode at zero differences.
2. **Seats past 8 (server and protocol).** `kMaxPlayers` 16, `--players` up to 16 behind `--world` and `--world-build`, per-seat lists.
   Net tests for each.
3. **Views:** `WOTM_LOCALPLAYER` 9 to 16, the chase HUD, the spectator's keys and the page's seat list.
4. **Proofs at 12 and 16 humans** (bots standing in where needed): synctest native, Chromium and Firefox; the desync matrix; drop-in
   and spectate; the server's copy with its cost.
5. **Kills, deaths and voice for 16 seats:** the published cells (`kMaxFighters`, the voice cells) and the page's readers to 16.

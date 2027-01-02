# Playing online (wotlane)

Two to eight friends, each on their own PC and screen, play one War of the Monsters fight over the internet. Each PC runs the whole game
in deterministic mode and only the controller inputs travel (lockstep through a small server, `wotm_server`). Each friend owns the disc
and builds the game from their own ISO: **never share `wotm.exe`, `recomp/`, `disc/` or the ISO**. The server program has no game code
and can be shared freely.

## 1. Everyone: build the same game

1. Install what `tools\setup_runtime.ps1` needs: git, Python 3, CMake 3.24+, and Visual Studio 2022 Build Tools with the C++ workload
   **plus the component "MSVC v143 - VS 2022 C++ x64/x86 build tools (v14.44-17.14)"** (Visual Studio Installer, Modify, Individual
   components). Online play is tested with 14.44, so the setup insists on it.
2. Clone the fork on the same commit as your friends:
   `git clone -b wotlane/mac https://github.com/sightama/wotlane.git` (agree on the commit: `git log -1 --format=%h`).
3. Put your own ISO in `ISO` and run `powershell -ExecutionPolicy Bypass -File tools\setup_runtime.ps1` (about 10 minutes the first
   time). Later updates: `git pull`, then `build_runtime.bat`.
4. Compare build ids in your chat: `python tools\build_id.py`. Everyone must print the same `wl-...` id. The server refuses players with
   a different build (different commit or runtime patch), because the simulation would drift apart. The id is the simulation id: it
   leaves out the files that only draw (`PRESENTATION` in `tools/build_id.py`), the ones not in the game (`NOT_IN_GAME`) and the ones
   only `wotm_server` compiles (`SERVER_ONLY`: the match and master servers and the headers only they include), so builds that differ
   only in drawing play together and a server change needs no player reload (`--full` prints the id of the whole build). What the
   clients and the server both compile (`wotm_net_proto.hpp`, the lockstep, the modifiers, the config hash) stays in the id. Every file
   in `native/` is listed in exactly one of `SIMULATION`, `PRESENTATION`, `NOT_IN_GAME` and `SERVER_ONLY`; `python tools/test_build_id.py`
   fails for a file that is in none, and for a client-compiled file that includes a `SERVER_ONLY` header, so a new file is filed on purpose.

What makes the PCs agree: the game's floating point is meant to give the same bits on Windows, the Mac and the browser (every target
builds with strict float rules, `/fp:precise` on MSVC and `-ffp-contract=off -fno-fast-math` on clang; `tools/fplint.py`, run by the
pre-commit hook and CI, refuses fast-math flags in the port's build files, pragmas that loosen the rules and NaN tests written as
`x != x`), and the server compares the PCs' state hashes every 32 frames and stops the match when two differ. Its VU0 microprograms round to nearest on every build (the PS2
rounds toward zero; `docs/passos/NATIVO.md`, "Native VU0", says which builds are checked against each other), so a fight can differ
from the PS2's in the last bit of a transform while every PC in a match computes the same thing. For the same reason an input
recording (`WOTM_INPUTREC`) replays the same fight only on a build with the same VU0 code.

Friends who don't build get a package instead: on Windows `tools\package_friends.ps1` (checked by `tools\package_check.ps1`), on a Mac
with Apple Silicon `sh tools/package_friends_mac.sh` (checked by `sh tools/package_check_mac.sh`). The Mac package is
`War of the Monsters.app` (`tools/friends/mac/wotlane.sh` inside it, the game with its ffmpeg libraries bundled, `wotm_lobby` and the
repo's mods) plus `README.txt`; it needs no Homebrew or Python. Its first run takes `SCUS_971.97` from the friend's own ISO (checked by
SHA1) into `~/Library/Application Support/wotlane/`, then plain dialogs offer Host a game (shows and copies the 4-letter code), Join a
game (type the code) and Play offline. The app is signed ad hoc only, so macOS asks once to allow it (Privacy & Security, Open Anyway;
the README says how).

## 2. The host: run the server

1. Build it once: `tools\build_net.bat` (it also runs the network tests). The program is `native\net\build\wotm_server.exe`.
2. Start it, one of:
   - **From the launcher (player as host):** section **Online**, press **Host on this PC**. The launcher runs the server hidden (it
     writes `wotm_server.log` next to the launcher and stops when you close the launcher, so keep the launcher open while you play; Play, the offline game, minimizes the launcher instead of closing it while you host, and brings it back when the game closes),
     hosts a lobby on it and shows a box to copy to your friends: the addresses they can type as Server and the lobby code. It also
     asks your router to open the port (UPnP, TCP and UDP; closed again when the launcher closes). If the router refuses, the box says
     so and which local address to forward the port to. To list it publicly, type the **Master server** address and tick **List
     publicly as** (with a name) before pressing **Host on this PC** (see "Public server list" below).
   - **Standalone:** run `native\net\build\wotm_server.exe --port 7777` and leave its window open while you play; close it to stop.
   Players create the lobbies themselves from the launcher (up to 16 at a time, `--lobbies N` to change; `--players 2..8` per lobby, 8 by default;
   `--spectators N` watchers per lobby, 8 by default, and `--spectate-delay <seconds>` to show them the fight late, see "Watching a fight").
   The server holds at most 300 connections, 16 from one address (a send it can't get out yet waits in the connection, up to 256 KB);
   past that a new one gets `ERROR server-busy`. A refused connection, a lobby's or a copy host's, is not closed at once: the server sends
   the line, shuts its writing half and reads what the client still sends until it closes, or 2 s, so the line is not lost to a reset.
3. The first time, Windows Firewall asks about `wotm_server.exe`: allow it on private networks (and public if your network is marked
   public).
4. If UPnP did not open the port, let your friends reach it, one of:
   - **Port forwarding (no extra software):** find your PC's local address with `ipconfig` ("IPv4 Address", for example 192.168.1.50).
     In your router's admin page (usually http://192.168.1.1 or http://192.168.0.1), add a port forwarding rule: external port **7777**,
     internal IP **your PC's IPv4 address**, internal port **7777**, protocol **TCP and UDP** (or "Both"). Friends then connect to your
     public IP (search "what is my ip"). If your provider uses CGNAT (your router's WAN address differs from the public IP), forwarding
     will not work: use the next option.
   - **Free virtual LAN (Tailscale or ZeroTier):** everyone installs the same one and joins your network; friends use your virtual
     address (for example 100.x.y.z with Tailscale). No router changes.
   - **Dedicated server:** any always-on PC can run `wotm_server` the same way (the source builds with CMake on Linux too). Friends use
     that machine's address.

The server is one thread that waits for traffic on all of its sockets and ticks its timers between waits: every 5 ms while anyone is
connected or a match runs, every 100 ms when nobody is (incoming traffic still wakes it at once), so an empty server costs almost no CPU.

### Public server list (master server)

A master server keeps the list of public servers, so players can find them without being told an address.

- **Run the master** (one always-on machine): `wotm_server --master` listens on TCP port **7778** (`--port N` to change). Forward
  that port (TCP only) the same way as above. It needs no game files.
- **List a server publicly:** start it with `--announce <master address>[:7778] --name <name>` (the name: letters, digits, `-` and
  `_`, up to 16). Every 10 s it sends the master its port and its counts (open lobbies, how many wait for players, players); the
  master lists it under the address the announce came from (behind a router, the public one) and drops it 30 s after the last
  announce. An unreachable master never holds up the server's matches.
- **See the list:** `python tools/net_lobby.py --browse <master address>` prints one row per server: name, address, lobbies (and how
  many are waiting), players and ping. `unreachable` means the server announced but nothing answers on its port from here (often a
  router that doesn't forward it); `needs another version` means it speaks another protocol. Join one with
  `--server <address> --list`, then `--code`. In the launcher: section 3.
- **From the launcher:** **List publicly as** (with a name) next to **Host on this PC** starts the hosted server with `--announce`
  to the **Master server** field.

## 3. Everyone: join and play

The launcher opens in **simple mode**: your name, your monster and three buttons.
- **Host a game** opens a lobby on the shared game server (`LobbyClient.DefaultServer`, `35.185.58.174:7777`, always on) and
  shows its 4-letter **code** with **Copy code**; nothing to open on the router. The host picks the stage, wins to end and modifiers
  and presses **Start match**. Hosting on this PC instead is **Host on this PC** in Advanced mode (below); its invite is
  `<address>:<port>/<CODE>`, shown only once the router opened the port (UPnP), otherwise with a line saying it only works on
  Tailscale or the home network (`ServerHost.InviteFor`).
- **Join a game**: type the code and press **Join** (or Enter). A bare code is a lobby on the shared server; `<address>:<port>/<CODE>`
  joins another server. Spaces, a space instead of the slash, a lower-case code, a missing port (7777) and a `wotm://` prefix are
  all accepted. From a Mac or Linux terminal: `sh tools/play_online.sh --host` prints the code, `--join <CODE>` joins it.
- In the lobby every player can still change monster until the match starts (the lobby's `MONSTER` command); the players line shows
  each one's monster, and a monster the lobby refuses (its costumes are taken, or four players already play it: the homing bugs of every monster come from one pool of 12, which a fifth Preytor would overflow, created skins of the monster counting too) goes back to the one the server holds.
- **Play offline**: a fight against the computer on this PC (off while in a lobby: Leave first).
The line at the bottom says what is going on in plain words (server errors are translated: can't reach the host, version or files
differ, invite no longer open, game already started, name taken, game full). **Advanced** opens the full window described below
(public server list, password, master server, AI opponents, cheats, diagnostics); **Simple** goes back. The launcher remembers the mode.

Advanced mode:

1. Open the launcher (`tools\launcher\build.bat` builds `WotM_Launcher.exe` in the repo root).
2. In **Match**, pick **Your monster**. The host also picks the **Stage**.
3. In **Online**, set Server = `<server address>:7777` and type your name. To find a public server instead, type the **Master
   server** address and press **Browse public servers**: one row per server with its name, address, lobbies (waiting), players and
   ping from your PC (`unreachable`: its port doesn't answer from here; `needs another version`: another protocol). Picking a row
   sets Server to it and lists its lobbies. Then:
   - **To host a lobby:** type a **Lobby name** (and a **Password** if you want only friends to get in) and press **Host lobby**.
     The server gives the lobby a 4-letter **code** (it appears in the Code box and under the buttons): tell it to your friends.
     You are the lobby's host: you pick the stage and the **Modifiers** (Super Jump, Fast Monsters, Turbo; Match group) and the
     **Wins to end** (0 = endless) and press **Start match**. Joiners' Modifiers boxes are greyed out in a lobby: everyone plays the
     host's.
   - **To join:** type the code and press **Join by code**, or press **Refresh list**, pick a lobby and press **Join selected**
     (double-click works too). Lobbies marked `[password]` need the host's password in the Password box.
   The line under the buttons lists who is in the lobby, the host, the stage, the wins and the modifiers. If the host leaves, the next
   player becomes the host (and the lobby takes the new host's settings). An empty lobby closes.
4. When everyone is in, the host presses **Start match**. The game opens on every PC, loads the stage and waits until everyone has
   arrived; the server measures the ping and picks the input delay (and keeps adjusting it during the match). The launcher minimizes
   and stays in the lobby.
5. In the game: your controller (or keyboard) drives your monster; the screen shows only your view. Top right: ping and input delay in
   frames. A "Waiting for <name>" message means someone's input is late (everyone pauses together, nobody desyncs).
6. With a wins target, the first to reach it gets the winner's screen: **PLAY AGAIN** (same stage, everyone respawns), **REBUILD LEVEL**
   (the stage is rebuilt) or **QUIT** (and YES): the game closes on every PC and the launcher comes back, still in the same lobby, so the
   host can change the stage or wins and start again. QUIT from the pause menu does the same.

Command line alternative to the launcher (`tools\net_lobby.py`, prints the environment for `wotm.exe` when the match starts):
`--create <lobby> --name Ana --monster 3 [--password <pw>] [--stage N] [--wins N] [--mods jump,fast,turbo] --start-with <players>` hosts a lobby (the code goes
to the console) and starts once that many players are in; `--code <code> --name Bia --monster 1 [--password <pw>]` joins one;
`--list` shows the open lobbies.

## What is different online

- Gameplay modifiers (Super Jump, Fast Monsters, Turbo) are the lobby's: the host sets them (`SET mods=<list>` in the lobby
  protocol, the **Modifiers** boxes in the launcher, `--mods` in `net_lobby.py`), every PC gets them in `MATCH` (`WOTM_MODIFIERS`), and the MODIFIERS tab shows them locked. A PC
  with a different list is refused at join. Turbo doubles the fields per frame during the fight only: menus keep their speed.

- Endless free-for-all with Wins to end 0: knocked-out monsters get back up, no end-of-match screen; QUIT from the pause menu (or closing the window) leaves. With a wins
  target (the host's **Wins to end**) the first to reach it ends the match with the game's PLAY AGAIN / REBUILD LEVEL /
  QUIT screen; any player's controller moves the cursor and confirms, and every PC follows the same choice.
- Start opens your own menu: the match keeps running for everyone and your monster stands still while it is open. **CONTINUE** goes
  back to the fight; **RECOMPILED OPTIONS** has your volume, video, camera and controls (the match-wide settings, lock-on toggle,
  close-up camera and modifiers, show "SET IN THE LOBBY"); **PAUSE MATCH FOR EVERYONE** opens the game's pause on every PC, where
  RESTART and QUIT are, and that pause moves the same everywhere; behind it each PC shows its own player's view as it was when the
  pause began. The menu makes no sound (a sound would change the game's sound
  state on your PC only).
- Everyone plays with the game's default options (difficulty, volumes, controller layout): local saves are neither read nor written
  online, because they live in game memory and would make the PCs drift apart.
- Your camera is yours online: the modern camera with the mouse or a controller's right stick, with your own sensitivity, inversion
  and recenter choice (CAMERA tab, set before the match). They travel with your input, so every PC turns your camera the same way.
  Players 5 to 8 use the classic camera.
- Two gameplay settings are fixed online: the game's own lock-on (no lock-on toggle) and the close-up camera on. Your own settings are
  kept and come back offline. Video settings (resolution, render scale, interpolation, enemy bars, damage numbers, button prompts) stay
  yours. Mouse clicks in menus, photo mode and switching targets with the keyboard are off online (they come from your PC only and
  would make the PCs drift apart).
- Mods: everyone needs the same active mods (same files, same contents), skins and maps made in game included. Otherwise the server
  refuses the join with "game configuration differs from the others: the mods (creations) differ", and the match does not start.
  A PC whose mods folder lacks the match's map or custom stage does not join at all: it shows "This match is on the map \"<id>\",
  which is not in your mods folder: you can't join it" (`[net] not joining:` in its log) and keeps no seat waiting.
  PNG textures are the exception: a PNG named as a texture (`<file>_tNNNN.png`, `docs/passos/MODS.md`) outside `skins/`,
  `monsters/`, `stages/`, `levels/` and `props/` only changes the picture, so it is not part of the mods digest. Players whose texture
  mods differ meet in the same match, and each sees their own.
  In the browser the refused player's status line says their setup differs from the other players' (the first to join sets what
  the others are compared with), and the status line of each player already in names the first player who could not join for
  that reason (`web/log_status.js`).
- Debug keys that change the game or pause it are off: F1 (cheats), F5 (free camera), F6/F7/F8 (pause, step, photo).
- Input delay: 1 frame on a LAN, about 3 to 8 over the internet (each frame is 16.7 ms; 33 ms with 3 or more players, where the game
  runs its own 30 Hz mode, as it does when a phone or tablet is in the match). Each player has their own: the time their input takes to
  reach the slowest other player (half their ping plus half that player's, at the level their ping stays at or under 4/5 of the last 8
  s: a spike shorter than that costs a short wait instead of a frame of delay for everyone; once raised, the delay comes down only when
  at most one sample of the last 8 s is still high, so spikes that keep coming hold it instead of moving it up and down). The server
  re-measures every half second and the game moves the delay one frame at a time, on a frame where your buttons did not change, so a
  press is not lost or doubled (a delay that must grow while the buttons keep changing for 30 frames goes ahead anyway).
- **30 Hz with a phone or a slow computer:** every game frame of an online match is exactly 1/60 s of game time (fixed step, so every
  PC computes the same thing), so a device that computes fewer than 60 game frames a second would slow the whole match down, sound included. A
  phone or tablet (`web/lobby.js` `phoneDevice`: the browser's mobile flag, an Android or mobile User-Agent, or touch as the primary
  pointer; the server also checks the lobby WebSocket's User-Agent) says `hz=30` in its lobby `HELLO`, and so does a computer that
  this browser measured unable to hold 60 in its last 60 Hz match (`web/rate.js`: its own game frames per second, not counting the
  time it waited for the network, median of 5 s windows after the first 20 s, under 55 of 60 or 27.5 of 30; its first slow match still
  runs at its old rate; a window in which the game ran no frames, loading or stopped, is no reading). A 30 Hz match measures it again:
  when its game thread had room for 75 frames a second (1000 / `ee_busy_ms`, the same median), it asks for 60 again, and a 60 Hz match
  clears it from 58 of 60 (above the 55 it fell under, so a device near the line does not flip from session to session). Such a computer also draws light in its matches, like a phone (60 Hz, 75% scale). A match
  with such a member runs in the game's 30 Hz mode (`proto::matchStep`): half the frames for the same game time. Offline the game
  measures real time and lowers its own update rate, so a phone keeps normal speed there either way.
- **A player who holds the match back is taken out:** in lockstep everyone runs at the slowest member's pace, so the server
  (`native/net/wotm_net_holdback.hpp`, sampled every 100 ms) drops a member whose game is in the background for over 3 s while it holds
  everyone back (alone at the back in at least 60% of those samples; a game that keeps up in the background is left alone), or the one
  the others keep waiting on (alone at the back in at least 60% of the samples) while the match's pace stays under 75% of its rate for
  15 s. One outage is not slowness: the window's longest freeze, from 1 s to 7.5 s, is left out of the pace and of who was at the back,
  once a minute for the whole match (a connection held for 6 s keeps its player); a second freeze within the minute (anyone's), a
  freeze past 7.5 s (named once it passes 7.5 s) and a device slow all along still count. It is the same path as leaving: that monster
  is neutral from the first frame the server lacks, on every page, and the others play on. The dropped page stops with the reason
  ("your device or connection could not keep up", or "your game was in the background"); the server logs it and writes `event=dropped`
  to the match's diagnostics. Not in the first 10 s after the match starts moving (a page still loading the stage holds every frame
  back without being slow), so a slow drop comes 25 s in at the earliest; a member's trail is counted less the frames its longer path
  to the server alone accounts for (a far but healthy player is not named). Never down to one player: a match with two people in it
  (bots don't count) is never cut, and when a third takes a seat (a joiner in a world fight of two people and bots) the window starts
  over, so a member is judged only on the pace since the match could cut anyone.
  Two slow members in one match take turns at the back, so neither is named.
- **5 to 8 players:** the game itself only has 4 player slots and 4 cameras. Players 5 to 8 drive monsters in the computer-player slots
  (same controls and moves as players 1 to 4), and their screen uses a camera made by wotlane that follows from behind and above, since
  the game has no camera for them. It does not avoid buildings like the game's camera does, which is why it stays high. Every PC
  simulates all 8 monsters, so 8 players need PCs that run the game comfortably (on Lane's Ryzen 5 5600X a frame with 8 monsters uses
  about half of its time budget).
- 12 players are not possible: the game has exactly 8 controller inputs, the level loader has room for 12 monster files and no more,
  and the per-pair monster checks grow with the square of the count.
- If a player leaves, their monster stands still for the rest of the match (same frame on every PC).
- If the server sees PCs with different game state ("desync") and more than half of the members agree, the others are taken out of
  the match (as if they left; their monster stands still) with a message that their game went out of sync (their log keeps the block hashes, as on any desync; nothing they send after
  that reaches the match), and the rest play on; a player taken out joins again by hand. With no majority (two players who disagree, two against two, no state shared by more than
  half) the match stops on every PC with a message that names the memory blocks that differ
  (`native/net/wotm_net_quorum.hpp`). Please report it with the message and everyone's `runtime\live.err.log` (each one has that
  PC's block hashes of the moment, so two logs are enough to name what diverged). The hash the server enforces covers the lower
  32 MB; the RAM above it that the game uses (the stage's and monsters' files, the map reserve and the top-of-RAM slots: the ranges
  the rollback snapshot keeps) goes with it as 256 more block hashes, which the server compares report-only: a difference goes to its
  log and diagnostics (`event=state_report`, the first few of a match) and the match plays on (`native/wotm_memhash.hpp`). A strict
  majority can take a member out, so several seats in one hand (tabs of one person) can outvote a lone player; that player joins again.

## Who holds the match back

The page shows who is slowing an online match, so a player who feels lag knows whose it is. It is a note only: nothing in the
simulation, the sim id or the guest state reads it, and nobody is dropped by it (that is the holdback above).

- **Server** (`native/net/wotm_net_pacewatch.hpp`, fed every 100 ms from `Server::holdbackTick`). A member's trail is how far its inputs
  are behind the one furthest ahead, less what its steady path and its input delay account for: its base round trip (the fourth
  lowest of 16 in the 8 s window, which spikes in up to three quarters of it do not move) against the shortest one, one way, and its
  delay (what its round trips call for, before a rollback cut) against the longest, so a healthy far player is not at the back.
  The note names the member alone at the back (the only one with the largest trail, above 0) in at least 60% of the last 5 s, once the
  match's pace over those 5 s is under 75% of its rate and over the last 2 s under 92% of it. Only samples taken while the last half second
  ran under 92% of the rate count towards who is at the back, so someone who trails a frame in healthy play is not blamed for another
  member's short freeze. There is no note in the first 10 s of play. A freeze of about a second (one second of five) does not show. A
  member in the background is the holdback's: it hides everyone else's trail and is never named. Two members that trail alike are not
  told apart. It works in a 2-player match too (it drops no one). The note goes when the last 2 s are back at 92% of the rate, or the
  member is no longer at the back in 30% of the window, or it left or went to the background. The server also sends `-` when the named
  member is dropped or leaves, when the match stops on a desync and when it ends.
- **Cause.** `connection` when the member's round trips spread by 40 ms or more (`RttWindow::spreadMs`: the second highest of the 8 s
  window against the base one, so a spike of a couple of seconds counts and a steady high round trip does not) or its base round
  trip is the longest one and the path it makes is more than the 15 frames the input delay is capped at (`proto::overDelayCap`; a near
  member next to a far one shares the path but not the blame); otherwise `device`: its path is steady and it still
  trails, so its game runs behind. A first verdict takes the larger half of the window; a shown cause changes only when 80% of the
  window leans the other way. It is a guess from what the server sees (a device so busy that its pongs run late looks like a connection
  for a moment), which is why the note says "looks like". With `--delay` the server takes no round trip samples, so the cause
  is always `device`.
- **Line.** `HOLD <code> <slot|-> [connection|device]`, to the lobby's members at wire level 3, on every change (`-`: nobody). The slot is
  the match's seat, the same order as the `MATCH` line's names.
- **Page** (`web/hold_note.js`, `#hold` at the bottom middle of the stage): "Bia holds the match back" with "looks like their device
  (low game fps)" or "looks like their connection (late inputs, high ping)"; "You hold the match back" when it is this player. It takes
  no press and hides with the line `HOLD <code> -` or when the lobby connection closes.
- **Check:** `node tools/browser_mp_test/slow_note.mjs` plays a fair match, one with a slow device (`WOTM_FRAMESPIN` on the second tab)
  and one with a spiking connection (`net_lagproxy` spikes) on a local server with links of different round trips, headless and muted,
  and reads both pages' notes: every note must name the right member and cause.

## Rollback

On by default for a member of a fight on the server clock ("The server clock"), with a cap of 6 frames (`proto::kMaxClockWindow`:
enough for a 150 ms round trip with no delay over offline) that its measured costs bring down; off in lockstep, for a spectator, the
server's copy and a thin player. The page turns it off on a phone or a computer measured slow (no room for a redone frame) and, for a
clock member, keeps it at 3 frames on a computer whose browser says it has under 8 GB or does not say (`navigator.deviceMemory`, which
Firefox and Safari leave out; `web/lobby.js` `deviceRollback`); it never turns rollback on where it is off.
`WOTM_ROLLBACK=<n>` (n = 0 to 6 on the clock, 0 to 3 in lockstep; in the browser `?WOTM_ROLLBACK=<n>` in the page address, which the
page then leaves alone) sets the cap for one PC, 0 turning it off (`wotm_prediction.hpp` `rollbackCap`;
`docs/superpowers/specs/2026-11-25-rollback-hybrid-design.md` has the design and its decisions).

- **What it changes:** a PC with rollback runs up to its **window** of frames past the newest input that arrived from the others,
  predicting each missing input as that player's newest one. A frame keeps the prediction it first ran on for all its pad reads, even when
  the real input arrives between two of them. When the real input arrives and differs, it restores the state saved after
  the frame before the wrong one and runs the frames up to the present again (no drawing, sound or pacing in between), then draws the
  corrected frame. The other players see that PC's own inputs as today.
- **Who gets less delay:** a player's input applied k frames sooner reaches every other PC k frames late, and those PCs redo the frames.
  So each PC tells the server its window (match message `Window`), and the server takes the smallest window among the *other* players
  off each player's delay (`proto::delayCut`, 3 frames at most: one PC cannot cut everyone else's delay to 1), never under 1 frame. A
  PC without rollback (or an older build) counts as 0: nobody's delay is cut against it, and its own delay can still be cut when every
  other PC has a window. On the server clock a window lowers its own member's delay only (`clock::adviseDelay`).
- **The window a PC can afford:** every 300 frames (60 for the first two of a fight, so a window can start a couple of seconds
  in) it measures a played frame, a save, a restore and a redone frame on the game thread (until 10 redone frames are measured one
  counts as a played one, and a window with fewer than 3 real restores times a save plus restore of the current state), and q, the share of final frames where
  another player's input changed from the frame before (1 until measured). A prediction goes wrong when an input changes, so a window
  of w rolls back on about min(1, w x q) of the frames: it takes the most frames w with played + save + that share of (restore + w
  redone frames) within 90% of a frame, and one rollback frame (played + save + restore + w redone frames) within 1.8 frames, which
  the next frame's slack absorbs (`wotm_prediction.hpp` `affordableWindow`). A player moving the mouse on every frame gives q near 1:
  a rollback at every frame. The window drops at once and rises
  only after two measuring windows with room, after a drop only after four (`WindowChooser`: a device that affords 1, 1 and 0 by
  turns keeps 0 instead of stepping its delay up and down). Between measuring windows each present frame's whole cost (the frame, the
  state kept at its start, a rollback's restore and redone frames, each counting 1.8 frames at most, so one stall doesn't count as
  rollbacks) is watched: when the last 30 average past the frame (inputs started changing more often than measured, so the window rolls
  back more than it can afford and the game falls behind the match's pace), the window comes down a frame at once (`OverrunWatch`),
  instead of the game running slow until the next measuring window. Frames between 90% of a frame and the whole frame keep the pace;
  the next measuring window lowers that window.
- **A wrong stick may wait:** on the server clock the server tells its members (`MATCH rbk`, `wotm_server --rollback-defer <k>`, 1
  to 3, default 1) how many frames a correction may wait when a prediction was wrong only in the sticks, the mouse or the camera
  settings: the other monster drifts that much longer, then one rollback covers what several would have done (`wotm_prediction.hpp`
  `correctNow`). A wrong button, and anything at a dialog, is corrected at once. Those frames stay unconfirmed (and out of the hash)
  until corrected, the PC keeps k - 1 more states, and the window it affords counts both: the share of frames where another player's
  buttons changed rolls back at once, the frames wrong only in the sticks once in k frames and k - 1 frames deeper.
- **State:** the snapshot is the synctest's (`docs/investigacoes/2026-11-18/rollback-synctest/README.md`): guest RAM in use,
  scratchpad, CPU context, VU0, the host state the game reads back (fixed-step clock, orbit camera, modifiers, intro skip, test cheats,
  and with 3 or 4 players the split screen's: the HUDs' animation states, the strip HUD bar's position, the cinematic view) and the
  sound engine. The 3 and 4 player game modes (`WOTM_MODE`: elimination, dodgeball, big shot, crush; `wotm_modes4.inc`) keep their
  counters in host state no piece holds, so rollback stays off in them with 3 or 4 players (today's lockstep). The synctest redoes frames with the same inputs, so host state left out of the snapshot that the redo rewrites the same
  way goes unseen there; `WOTM_ROLLBACK_MISPREDICT` with 3 and 4 players (`rollback_3p_mispredict`, `rollback_4p_mispredict` in
  `tools/net_checks.py`) redoes them with other inputs and shows it. A state is kept only when a rollback could come back to it (the next frame runs on a prediction, or this one did
  and its inputs are not all in). It keeps cap + 1 + k states (k: the frames a wrong stick may wait, 1 by default) plus one for
  timing, each about 40 MB (47 MB with 8 monsters): about 200 MB at cap 2, 240 MB at cap 3, 420 MB at cap 6 (about 57 MB a state and
  510 MB at cap 6 with 16 monsters), one or two states more at k 2 or 3. At the start it asks
  the allocator for those states at 64 MB each and keeps their room: a device short of memory runs with a smaller cap, or without
  rollback (`[rollback] room for N state(s)`), instead of failing mid-fight at a save (`wotm_prediction.hpp` `blocksThatFit`).
- **Pages written:** the RAM in a kept state is copied in 4 KB pages, and a save or a restore copies only the pages written since
  that state was last saved (`wotm_rollback.hpp`, `State::addPaged`). Every write into guest RAM marks its page in the runtime's
  written-page flags: the recompiled code's stores, the runtime's host writers (memcpy and the other C library stubs, file and disc
  reads, SIF and sound RPC replies, the EE scheduler's words; `tools/runtime_patch/README.md`) and the hooks in `native/`, which write
  guest RAM only through `wotm::guestmem` (`native/wotm_guestmem.hpp`; `tools/guest_write_lint.py`, run by the pre-commit hook,
  rejects a raw write). A write that marks nothing is a desync that shows only when a rollback restores that page:
  `WOTM_ROLLBACK_VERIFY=1` compares every save with the live RAM and names the address. A stage load builds new pieces, so the first
  save after it copies everything.
- **Lockstep points:** a dialog loop's frame (pause, round end) and a frame boundary outside the fight loop wait for every input up to
  them. A wrong prediction found there restores the last fight frame's state through the runtime's unwind (the hook returns with the
  restored pc and the recompiled callers return); a redo that reaches a dialog earlier than the frame it started from ends there.
  A frame boundary on another guest thread's context is a lockstep point that never restores (the kept states hold the old context): a
  wrong prediction found there stops the match with an error, and when it is rtMain's fight loop the states kept from then on are the new context's; no game path is known to do it. A sound bank loaded or unloaded is not a
  lockstep point: the sound engine's state is plain data that names the banks it had loaded, and a restore brings back the ones the game
  unloaded since (the engine keeps them for `kRetireFrames`, 128 frames; a snapshot older than that is refused and stops the match). What a
  stream voice has decoded (its ADPCM history and sample fifo) is not in the state either: it depends on how much of the stream this PC has
  loaded; a restore decodes it again from the engine's ring of block histories (`rebuildHistory`), or from the stream's start.
- **Desync check:** only final frames (every input up to them arrived and was checked) go into the hash the server compares, from the
  live RAM or from the frame's kept state, so PCs with and without rollback compare the same frames. `WOTM_STATEHASH` writes final frames
  only too, and `WOTM_INPUTREC` records the inputs of final frames only (never a prediction).
- **Checks:** `python3 tools/net_checks.py --only rollback_mouse` (and `rollback_pause`, `rollback_wins`, `rollback_mixed`, `rollback_mispredict`,
  `rollback_3p`, `rollback_taps`): two or three native PCs behind a 60 ms round trip, mice that change every 3 frames (every other
  frame in `rollback_taps`), state compared on every final
  frame.

## Wire versions

Older builds keep playing on the newest `wotm_server` (a deploy during a game night must not refuse a player whose page or package is
from before it), so the wire changes only by adding, and every addition is negotiated:

- `kProtocol` (`native/net/wotm_net_proto.hpp`) moves only when a message's format changes; the server refuses another protocol.
- `kWire`, the additive level, moves when a message or an optional field is added. A client says its level in `HELLO` (`wire=<n>`;
  none means 0, every build from before levels) and the server keeps it per connection.
- The server never sends a member what its level does not know: a new message or field is sent only to members at or above the level
  that added it. The first addition that goes to a whole lobby at once also picks, per lobby, the lowest level among its members
  and uses only that (no such line exists yet). Level 1 adds the server's own
  level to `WELCOME` (`WELCOME <lobbies> wire=<n>`); a level 0 client gets `WELCOME <lobbies>` as always. Level 2 adds the global
  world's `WORLD` line (see "The global world"). Level 3 adds the `HOLD` line (see "Who holds the match back"). Level 4 adds the
  world's drop-in: the `MATCH` fields `bots=` and `join=1` and the match messages `SnapshotAsk`, `SnapshotPart`, `Ready` and
  `Takeover`, used only in a world fight whose members are all at level 4. Level 5 adds the spectators (see "Watching a fight"): the
  `WATCH` line, `MATCH watch=1`, the `watching=` fields of `MEMBERS`, `WORLD` and `LOBBY`, and `Welcome` with `kWatcherSlot` on the
  match connection of a client that asked to watch. Level 6 adds the server clock (see "The server clock"): `MATCH clock=1`, in a
  world fight whose members are all at 6, with a member's own seat's sealed inputs in its `Inputs` and `ackOwn` counting its proposals.
  Level 7 adds thin spectators (see "Thin spectators"): `HELLO thin=1`, `MATCH thin=1` and the `ScenePart` match message; at level 8
  a thin spectator's frames come packed (`wotm_net_scenezip.hpp`); at level 9 a thin spectator follows a seat (`SceneSeat`), each
  `ScenePart` names the seat it is drawn for, and the server tells its copy the seats followed (`SceneSeats`). Only a client at 9 is
  one. Level 10 adds thin players (see "Thin players"): `MATCH thin=1` to a member, with `join=1` a seat taken with no state. Level 11
  adds seats past 8 for thin clients: a thin spectator follows seats 9 to 16, a thin player holds one, and `SceneSeats` carries the
  whole 32-seat mask after its first byte whenever such a seat is followed. The copy has no lobby greeting, so a match connection at 11
  says its level in the `WireLevel` match message (only clients send it); a copy that says none is told the first byte alone, all it
  reads, and keeps drawing seats 2 to 8 while it cannot draw a seat past 8. Deploy the copy's build (`--sim-exe`, the copy host) with
  or before the server and the page: until then a client at 11 that follows a seat past 8 gets seat 1's frames. Level 12 adds joins on
  the stream first (`docs/investigacoes/2026-12-07/tier1-rollback/README.md` section 8.3): a client that runs the game and says
  `promote=1` in its `HELLO` joins a fight in progress on the server clock as `MATCH join=1 thin=1 promote=1`, seated at once as a thin
  player and given the fight's state by the copy all the same; its `Promote` match message (sent before any hash of the same tick,
  once, from 64 frames behind the frames sealed to `kHashAheadMax` past them) makes the seat one that runs the game, checked as any
  joiner's (its hashes from its promotion on must match the room's, `kJoinerChecks` of them) before its hashes join the quorum. Its
  inputs start at the state's frame when the state it shares with another joiner was saved before the frame being sealed. A demoted
  seat retrying promotion after a pause on the stream may send `Promote{kNoFrame}` (`0xFFFFFFFF`, `MatchClient::requestPromoteState`) to
  ask the copy for a fresh state instead of resuming 30 s+ behind: accepted only from seats with `demotedAt` set (never from a
  never-demoted stream-first joiner), at most once per `promoteStateCooldownMs` (25 s) and `kMaxPromoteStateRetries` (10) times per
  demotion, and it shares any active incomplete transfer rather than restarting other waiters' downloads. When that transfer fails (no
  donor sends the state) the request goes with it: the seat keeps its own state and is not sent the next one, made for someone else. An older server ignores
  `Promote{kNoFrame}` (its frame looks past the seal), so a newer client against an older server waits out `StateWaitWatch` (25 s) and
  stays on the stream. Level 14 adds monsters past 16 ("Monsters past 16" in "The global world"): `MATCH past16=1`, only in a fight
  whose members and waiting watchers are all at 14. A client below it joins every other fight as before, and keeps a big-map fight
  at its seats' monsters. Level 15 (`kWireSeatsPast16`: a game that holds 30 seats, its controllers, pad seats and chase cameras) is for
  seats 17 to 30 ("Seats past 16"). Every per-seat field of the match messages carries up to `proto::kMaxSeats` (30) seats.
  Level 16 (`kWireStepSwitch`) is a private match's drop to 30 Hz (`Step`,
  `StepSeen`; "Dropping to 30 Hz" in "The server clock").
- The page says its level in `web/lobby.js` (`WIRE`, kept equal to `kWire` by `web/lobby.test.mjs`). `tools/net_lobby.py`
  says its own (`WIRE`). The native game's lobby client (`wotm_lobby_client.cpp`) and the launcher say none yet, so they get only
  level 0 lines, and a private match with one of them in it never drops to 30 Hz (`Server::canSwitchStep`); one must send `wire=` before
  it can get anything newer, since the server cannot tell a client that does not know a level from one that did not say it.
- Match messages travel on the match connection (ENet or `/match`), which does not carry a level: a new match message goes only in a
  match whose members were all at its level when it started (the world's drop-in messages: a world fight with every member at 4),
  and only to members of that match.
- A message only clients send needs no level: a server that does not know it ignores it. `Window` (a PC's rollback budget, "Rollback"
  below) is one.
- Voice chat needs no level: a member gets `VOICE` lines only after it sent `VOICE on` itself, and a server that does not know voice
  answers `ERROR unknown command: VOICE`, on which the page hides its Voice button (see "Voice chat").
- Lobbies compare the simulation id (`tools/build_id.py`): builds that compute alike play together whatever their wire level.

## The global world

`wotm_server --world` opens one server-owned lobby, code `WRLD`, that exists from the start, is listed like any lobby and never closes.
It is one fight at a time, free for all with the stock roster, that moves to the next city every `--world-rotate` seconds.

- **No owner, fixed settings.** `START`, `KICK` and `OWNER` are refused, and `SET` refuses everything except `bots=0|1` during the
  countdown (below). Wins 0 and the modifiers come from `--world-mods` (a lobby's list, default `glass,grow,kills`); the stage is the
  rotation's (below).
- **Seats.** 8. Up to four of each of the ten playable species (one per stock costume), no created skins. A page reload gives the seat up (the world keeps no ghosts).
  A fight with bots on ("Bots" below) seats all 8 (its members all at wire level 4, see "Wire versions"; otherwise only its humans): the humans take
  seats 1 to 4 first, then 5 to 8, and every seat nobody took is a bot with the lowest free stock species (`MATCH ... bots=<seats>`,
  0-based like `you=`; empty when eight humans hold every seat, which still turns drop-in on). So a bots-on world fight with 3 or more seats runs at 30 Hz from its first player on.
- **Seats past 8.** `--players` up to 16 gives the world that many seats (lobbies keep 8, `Server::kMaxLobbyPlayers`). Seats 9 to 16
  are pad AIs of a big fight (`docs/passos/NATIVO.md`, `WOTM_PLAYERS`), so every seat is a monster and every client needs a build
  with 16 controllers and the big-fight tables: the server refuses `--players` past 8 without `--world` and `--world-build`. Humans
  take seats 1 to 4 first, then 5 to 16 (to 30 with "Seats past 16"); bots past the ten species take the species the fight plays least.
- **Monsters past the seats.** `--world-monsters N` (8 to 16, default 8) makes a drop-in world fight `N` monsters: after the seats in
  `MATCH ... monsters=` come `N` minus the seats more, each the stock species the fight plays least (at most four of one,
  `Server::leastUsedSpecies`). At the default 8 nothing is added, whatever `--players` is. They are no seat and nobody's: the game's own
  AIs, in every PC's game alike, never in `bots=`, the kills and deaths per seat or a drop-in. The game holds its players (up to 4 of the
  seats) and 12 AIs (`docs/passos/NATIVO.md`, "More than 8 monsters"), so `Server::worldFightMonsters` caps `N` there: 8 seats hold 16,
  2 seats 14. Past 8 every client needs a build with those tables, so the server refuses to start without `--world-build`. A 16-monster
  fight costs 1.6 to 2.5 times an 8-monster one per frame: in the games, and in the server's copy (`--sim-exe`) about 14 ms of a core
  per frame against 9.
- **Monsters past 16.** `--world-bigmap-monsters N` (17 to 30, off by default, needs `--world-build`) makes a world fight on a big-map
  city (`--bigmap-stages`) whose players all draw the copy's stream (thin, on the server clock) `N` monsters: the seats, then the game's
  own AIs as above, slots 16 to 29 of the past-16 tables (`docs/passos/NATIVO.md`, `WOTM_PAST16`). `Server::bigMapFightMonsters` caps
  `N` at the game's players (up to 4 of the seats) and 26 AIs. Its MATCH carries `past16=1`, and every game of the fight sets
  `WOTM_PAST16=1`: the copy, which runs it, and each player's, which only forms it to draw it. So every `WOTM_MATCH` lists the same
  monsters, and every configuration hash is the same. Every game knows to do that only from wire level 14 (`kWirePast16`), so a fight
  goes past 16 only when every member and every watcher waiting for it is at 14 and draws (a thin spectator, within
  `--thin-spectators`). Otherwise it stays at its seats' monsters. While a fight past 16 lasts, a joiner or a spectator whose game
  would run it, or whose client is below 14, is refused (`ERROR past16`, `ERROR watch-unsupported`): only one that draws and knows
  past16 comes in. One that draws while no copy draws the fight is told so (`ERROR past16 the server is not drawing this fight`).
  The server refuses to start with `--world-bigmap-monsters` outside 17 to 30, or without `--world`, `--bigmap-stages`,
  `--server-clock` and `--thin-stream`. A server binary from before the flag exits on it, so rolling back to one means taking
  the flag off the service's command line.
- **Seats past 16.** `--world-bigmap-seats N` (17 to 30, at most `--world-bigmap-monsters`, off by default) makes a fight past 16
  whose members and waiting watchers are all at wire level 15 seat its AIs too, up to `N`. The seats past the world's are bots that
  a thin joiner at 15 can take, and the copy plays them as players (`WOTM_PLAYERS`, `WOTM_NETBOTS`). A seat past 16 goes only to a
  thin client at 15. While a fight seats past 16, a client below 15 is refused to join or watch it (`Server::past16Wire`).
  Such a fight's places are its seats: once the world's places are taken, a joiner takes a seat past them, and
  the `WORLD` line and the full or busy refusals count the fight's seats (`Server::seatsOf`).
- **Start.** The first member to join starts a countdown (`--world-wait` seconds, default 15); the match starts when it ends or when
  all 8 seats are taken, or at once when the player who started it sends `SET start=1` (the waiting card's **Start now**, shown to that
  player only, as the bots button is; later players drop in). With no member left the world starts over: the next fight is on the stage the
  rotation reached.
- **Bots.** A world countdown starts with bots off (`--world-bots` starts it with bots on). During the initial countdown only, the
  first waiting fighter (handed to the next waiting fighter if they leave before the fight starts) may send `SET bots=1` or `SET bots=0`
  (**Enable bots** / **Disable bots** on the waiting card); every other member sees `Bots off.` in the status line while bots are off.
  With bots on, the fight seats bots as in "Seats" above. With bots off the fight seats only its
  humans (no bots, no `--world-monsters` extras, 60 Hz for 1 or 2 players; `LOBBY WRLD playing ... bots=0` tells joiners on the front
  panel that joining restarts the fight). When a new player sends `JOIN WRLD` while a bots-off fight is running (and seats are free),
  the server restarts the fight on the same city (`WORLD WRLD rotating stage=<city> next=<city> joiner=<name>`, `Reject world-rotating
  next=<city> joiner=<name> ...`), preserving the city's rotation timer, returning fighters' votes, and the bots-off setting. On a
  restart, bots stay locked off (`locked=1`; the joiner cannot flip bots back on) and only return to the server's default once every
  member has left past the restart grace window (`worldRestartGraceMs`, default 20 s). The grace window also holds the restarted countdown until returning
  fighters are back or the grace expires so a slow reload never causes a second restart. A rotation to the next city keeps bots off the
  same way: locked off, the countdown held for the fighters of the bots-off fight, and back to the default only when nobody of that fight is
  there past the grace. Bots the starter enabled stay on across a rotation the same way, without the lock (a returning starter can
  disable them): the countdown waits for the fighters of that fight, and the world goes back to no bots once nobody is seated past the
  grace. A fighter's name stays its own while its game plays the bots-off fight; a seat whose game never connected (its page reloaded
  first) holds no name, so that page's `JOIN WRLD` under the same name restarts the fight with it. Restarts are rate-limited to at most one per
  `worldRestartCooldownMs` (default 30 s) whatever the fighter count: joiners arriving during the cooldown wait in the lobby
  (`restart_in=<s>`) and are all seated together by the next restart. Because a bots-off fight has no drop-in state baseline, a non-thin
  watcher who reloads after a restart and arrives after the countdown ends gets `watch-unsupported` until the next fight (thin
  spectators still watch from any frame).
- **Parked seats.** With `--world-park-seats` (off in prod) and every member at wire 13 (`proto::kWirePark`), a bots-off fight seats
  every place like a bots-on one and parks the free seats (`MATCH park=<n>`, `WOTM_NETPARK=<n>`; a member below 13 keeps the restart
  above, logged): a seat whose input carries the bot mark is hidden, out of target selection, moved far below the stage and does nothing
  until a player takes it, then respawns at a start point (`native/runtime/wotm_world.inc`). The game's players are the starters, n of
  them (`proto::parkedGamePlayers`: the humans at the start, at least the seats past 12, 1 to 4); every seat after them is a pad seat
  (`wotm_multi.inc`: pad AI k is seat n + 1 + k, on the game's AI slot 4 + k, `wotm::seats::slotOfSeat`). A joiner takes a free pad
  seat with drop-in, with no restart, and a copy host that connects mid-fight starts the copy as in any drop-in fight; a joiner below
  wire 13 is refused (`world-busy`, reload). A solo start on 8 seats is the game's "1 player against CPUs" (`m_mode` 2) with seven pad
  seats, so it takes 8 of 8 humans. On 16 seats it takes 13: the game keeps its AIs in `TheGame::m_monsters[4..15]`, 12 of them
  (`wotm_monsters::maxInFight`), so 16 seats need 4 game players and seats 2 to 4 stay parked after a solo start (slots past 15 exist
  only with `WOTM_PAST16` in a 128 MB runtime, the server's copy, never in a 64 MB member). A starter who leaves or whose page reloads
  gives its seat back to the bot mark and it parks for good (a game player's seat never changes hands); the reloaded page comes back as
  a joiner and takes a free pad seat (`world-busy` when every one is held), never its old seat. Design:
  `docs/investigacoes/2026-12-07/world-bots-off/README.md` sections 4 and 5; offline checks: `sh tools/park_selftest.sh`.
- **Rotation.** The first fight is on Tsunopolis (9). A fight lasts `--world-rotate` seconds (default 600; 0: it never rotates) from its
  match being made; then every member gets `WORLD WRLD rotating stage=<city> next=<city>`, is refused out of the match (`Reject`
  `world-rotating next=<city> ...`) and leaves the world's lobby (`LEFT WRLD`), and the empty world starts over on `next`. The cities are
  `--world-stages` (default `1,2,4,7,9,11`: Midtown Park, Gamblers Gulch, Metro City, Baytown, Tsunopolis, Capitol; at least two different
  stock stage numbers, no saved maps, whose files are not on every PC), in that order, wrapping. The page of each member reloads and joins the
  world again by itself (`web/world.js` `storeWorldRejoin`).
- **Vote.** In the last `--world-vote` seconds of a fight (default 60) members send `VOTE <stage>` (another city of the list than the one
  being fought; voting again moves the vote; `ERROR no vote is open`, `ERROR that city is not a choice`). The city with most votes is next;
  a tie goes to the first tied city after the current one in the list's order, and no votes to the list's next. A member who leaves takes their
  vote back. The tally is `native/net/wotm_world_stages.hpp` `Vote`.
- **Big maps.** A stage whose level patch asks for the big map (`"bigMap": true`, `docs/passos/MODS.md`) has two versions. Its
  big-map version loads only in a game with 128 MB of RAM and only when the match asks for it; every player's game has 64 (the server's
  copy has 128). Without the match asking, every game, 64 or 128 MB, plays the stock version, with none of the patch applied: offline
  and in a lobby of its own. Only a world fight on a city of `--bigmap-stages` asks: its MATCH says `bigmap=1`, which the page and
  `tools/net_lobby.py` pass on as `WOTM_BIGMAP=1`, and the server's copy gets `WOTM_BIGMAP=1` from the same per-fight value
  (`Match::bigMap`). `WOTM_BIGMAP` is in the configuration hash, so a game that would play the other version is refused at its join.
  `--bigmap-stages` names those stock stages (`python
  tools/bigmap_stages.py <mods folder>` prints the list from the mods the server's copy and the site use; default none). A world with
  big-map cities keeps at least one stock city in its list and runs with `--server-clock`: the moves off a big map need a city to move
  to, and a 30 Hz device plays a big map only on the stream, which needs the clock. A client
  says its game's RAM in its HELLO (`ram=<MB>`; none means 64). A 64 MB client is refused the world's big-map city with
  `ERROR bigmap-ram ...`, which the page shows as a sentence (`web/messages.js`): it can't join or watch the world on one. A lobby of its
  own is not refused anything for it: it plays the city's stock version. The world never moves off a big-map city for it: a fight on one
  plays the big version only when every fighter seated in it can play that (a 128 MB game, and a 30 Hz device only on the copy's stream);
  otherwise it plays the city's stock version, with no `bigmap=1` for anyone and no `WOTM_BIGMAP` for the copy (`startMatch`,
  `Match::bigMap`). So no player is refused for a big map: one that comes while a fight runs on the big version joins the world without a seat
  (its `WORLD` lines say `wait=bigmap`, and the page says it waits for the next fight), then joins the next one after the rotation
  (`node tools/browser_mp_test/bigmap_wait.mjs --mods <folder> --browser chromium|firefox` checks it in a browser); the rotation
  and the vote go to a big-map city like any other. A fight on the big version whose last fighter that can play it leaves rotates at once
  (a watcher's game does not keep it). The open-lobby list (`LIST`) adds `bigmap=1` to the world's `LOBBY` row while its city is a big map, for a client
  that said `ram=128` or more: only builds that know big maps say `ram=`, so the field needs no wire level, and the page warms its 128 MB
  build on it before the player joins (`docs/passos/WEB.md`). Design:
  `docs/investigacoes/2026-12-16/supermap-phase2-arena/README.md`.
- **Playing a big map (native, 128 MB).** The 128 MB game is the server copy's build (`sh tools/setup_server_build.sh`,
  `runtime/build_server`), a full game with a window. It plays a big-map world as a thin player: `python tools/net_lobby.py --code WRLD
  --name <name> --monster <n> --thin --ram 128 --build <runtime/build_server/ps2xRuntime/wotm.buildid>`, then the game from
  `runtime/build_server` with the printed environment and the world's mods. It loads the stage with the big-map gate and the big arena,
  as the copy does, and draws the copy's stream of its seat. `sh tools/bigmap_thin_check.sh --mods <folder>` checks this end to end.
- **The copy of a big-map world on Linux.** `sh tools/build_runtime_linux.sh --ram 128` builds the x86-64 Linux game with 128 MB of
  guest RAM into `runtime/build_linux128`. The default `build_linux` stays at 64 MB, and only the 128 MB build can arm the big-map gate.
  All of them share `build_dev`'s simulation id. On a Mac the server runs it in its container with `--sim-exe tools/linux_copy.sh
  --sim-env LINUX_COPY_BUILD=build_linux128`. `sh tools/linux_bigmap_check.sh` checks that `build_linux128` arms the gate and that
  `build_linux` refuses the big map.
- **Playing a big map (browser, 128 MB).** A site built with `sh tools/build_web.sh --big` carries the game's 128 MB build in `big/`.
  Its page says `ram=128` in the HELLO (its `version.json` names the build), except on a phone, a computer that says it has under 4 GB
  (`navigator.deviceMemory`) or a browser that draws without the graphics card (software rendering: it can't keep a big map's pace).
  Those keep to the 64 MB build, so big maps are refused to them, and the refusal's sentence says why (`web/lobby.js` `bigMapBlock`).
  A phone's page opened with `?WOTM_BIGMAP_PHONE=1` (off by default, until a real phone shows it holds up) says `ram=128` too, to
  draw the copy's stream only. The server lets a 30 Hz device (`hz=30` or a phone's User-Agent) onto a big map only where the copy's
  stream draws it: before a fight, in the world (a lobby of its own has no copy) with the thin stream on, no spectate delay, the server
  clock for a seat, a copy that can start, and the client asking for the stream (`promote=1`, or `thin=1` to watch); in a fight, where
  the fight seats it thin (`thinPlayerFor`, `thinFor`) and a copy draws it (live, or restarting). One rule decides it
  (`wotm::worldstages::bigMapPlay`), asked as one of three questions: the next fight on a stage (`bigMapNextFight`: a waiting world or
  lobby, a join that restarts the fight, a lobby's stage, the world's next city in the rotation and the vote, the list's `bigmap=1`),
  joining the running fight now (`bigMapJoinFight`: a drop-in in the seat it would take, a watcher, the watchers waiting as a fight
  starts) and the seat a fighter holds (`bigMapHeldSeat`: a fight left with no fighter who plays it rotates early; a fight being made
  moves to a city that is no big map when it would not draw such a fighter, a copy host that left or the clock off). A full or busy
  world says so first. A refused client gets `bigmap-ram`, which names the stream instead of the RAM when it has the 128 MB game. This holds for a computer measured slow (`hz=30`, `ram=128`) as well, with or without
  the phone flag. A MATCH that would still have the phone run its own
  game (no `thin=1`, or `promote=1`) sends the page back to the choice with the same refusal (`phoneOwnGameOnBigMap`).
  `node tools/browser_mp_test/bigmap_phones.mjs --mods <folder>` checks both ways in an iPhone (WebKit) and an Android phone (Playwright's Chromium on the graphics card).
  A big-map stage's MATCH carries `bigmap=1`, for which
  the page loads `big/wotm.js` instead of `wotm.js`. Both builds share one simulation id. On a big-map stage the page plays as a thin
  player without `?thin=1`: the server seats a client that asked to join on the stream first (`promote=1`, the page's default) as a
  thin player, at the fight's start and mid-fight, and never promotes it (MATCH `thin=1`, no `promote=1`), because a page's own game
  falls behind a big map's fight (`node tools/browser_mp_test/bigmap_join.mjs --mods <folder> --join thin|stream` measures both
  joins; `docs/investigacoes/2026-12-16/bigmap-join/README.md`). A client that did not ask for the stream (a native member without
  `--stream-first`) keeps playing its own game, and so does a stream-first member at the start when no copy can start to draw the fight
  (no `--sim-exe` and no copy host connected: the copy VM asleep or booting). The fight on a big map then rests on the copy: a copy
  that leaves mid-fight takes those thin pages out with it ("the server could not draw this fight"). The copy sends a signature of its loaded level with each frame, and a thin client whose level differs draws nothing.
  `node tools/browser_mp_test/bigmap_thin_page.mjs --mods <folder> [--browser firefox]` checks it end to end. Design and measurements:
  `docs/investigacoes/2026-12-16/supermap-thin-client/README.md`. `node tools/browser_mp_test/bigmap_world.mjs --mods <folder>` runs a
  whole big-map world: a native and two browser 128 MB thin players, a 64 MB page refused and then let in once the world moves off the
  big map. It prints each client's seat rate and wire bandwidth and the copy's CPU.
- **Idle.** A member or watcher whose name did nothing for `--world-idle` minutes (default 30; 0: never) is taken out with
  `IDLE WRLD <minutes>`, and its page goes back to the choice saying why. Doing something is real input in a fight (a button, a stick
  out of its rest, the mouse; the neutral pad an idle tab sends is not), `CHAT`, `VOTE` or `MONSTER`; a name's first join starts its
  clock. The server keeps the clock by name, since a page reloads at every rotation, and forgets a name out of the world for 2
  minutes. Nobody in the fight is taken out, while it loads or runs: neither a fighter nor a watcher receiving it (watching is
  presence, and it costs no copy hours: only the play keeps the copy VM up). An idle fighter or watcher goes when its page comes back
  after the rotation and waits in the lobby, before the next fight starts.
- **Bots.** The server makes a bot seat's inputs: neutral, with the bot mark (bit 15 of the camera settings, `PadState::kBotMark`,
  which no player's input carries: the server clears it), up to the newest frame any member has sent, so nobody waits for a bot.
  Seats 1 to 4 are the game's player seats and stay as they started for the whole fight; a bot of seats 5 to 8 can be taken.
- **Joining a fight in progress** (drop-in). A joiner gets a bot's seat among 5 to 8 (the one with the species it picked, else the
  lowest free one) and the fight's own `MATCH` line with `join=1`, its seat and its own token; it plays the bot's species. With all
  four taken or a member below level 4 it gets `ERROR world-busy ...`, and with 8 human fighters `ERROR world-full ...`. Then:
  1. Its match connection arrives: `Welcome`, `Start` (the room's current delay), and the server asks two members, the donors, for
     the state (`SnapshotAsk <frame>`: the room's first frame some input is missing for, plus 5, plus the most any donor runs past
     it, its rollback budget, and the frames of its round trip (an ask lost on the way comes again a round trip later), so that no
     donor has passed the frame when the ask reaches it). Donors are desktops before phones, then the members trailing least, then the shortest round
     trips; never a joiner or a member that is away.
  2. Each donor saves its state at exactly that frame's boundary and sends it in parts of 32 KB. A donor with rollback ("Rollback")
     may run that boundary on predicted inputs: it keeps the state there (again at every redo that passes the frame) and sends it
     once the frame is final (every input up to it arrived and every prediction before it checked; `wotm::dropin::DonorAnswer`),
     so its state is the same bytes as a lockstep member's (shown by the drop-in proof with `--first-member-env WOTM_ROLLBACK=2`, one
     donor with rollback and one without; no unit test drives the game's donor hook). The parts are `SnapshotPart` (frame, total, offset, bytes; at most 64 MB,
     bounds checked when read). The state is encoded as what changed
     since the fight's first frame, which every member holds alike, so two members' states of one frame are the same bytes. A sound
     stream (the stage's music, a voice) travels as its place on the disc, never as its samples: the joiner's sound engine starts its
     own load of that place and plays the stream silent, in step with the fight, until its samples are in (they are only what the
     fight sounds like; the room's hashes cover the game's RAM). A stream-first joiner holds the samples of its music (streams of 2 MiB
     or more, `Engine::holdMusic`) from its start until, once promoted, it is level with the fight (3 sealed frames or fewer to run and
     its round trip within max(1.5 x, + 30 ms) of the lowest it measured, both for 2 s: `wotm_net::MusicReleaseWatch`), 30 s after its
     promotion at the latest, or until it stays on the stream or leaves, so that the copy's stream and then its catch-up have the line.
     The music plays on silent meanwhile, its place in the game unchanged: a stream's voice reads no loop or end marks, so where it is,
     when it ends and `snd_SoundIsStillPlaying` do not depend on its samples, and `snd_IsVAGStreamBuffered` always answers 1. Once
     released the music loads paced: after each 1 MiB run that was a download the loader leaves the line as long again (other streams go
     first meanwhile), and runs that come at once (cached) follow at once. It no longer waits for the stage on screen or the page
     build's music delay: it already waited, and a page that stays on the stream never draws the stage. Held music that no sound plays any
     more at the release (a round that ended meanwhile) is not read; it loads once a sound plays it again (the game, or a rollback into
     that round). A later demotion does not hold it again. A donor's own loads (how far they got, or a read that failed) never
     change what it sends, and it does not wait for them. It
     travels packed with zstd (`wotm_net_statezip.hpp`, level 3, a quarter of its size or less): the donor's `MatchClient::sendSnapshot`
     packs it on the game's encoder thread, the receiver's network thread unpacks it a step at a time between its polls, never on the
     game's thread, its size held to the raw limit (`proto::kMaxSnapshot`) before anything is made for it, and the server relays and
     keeps the packed bytes as they are. Every donor packs the same state to the same bytes (one fixed setting of the vendored zstd). The
     server relays only bytes two donors sent alike: a state comes from another player's machine, and the joiner's game would load
     it. When they differ, one more member is asked with them at a new frame and two of three must agree; with nobody left to ask,
     the joiners are refused. A world with a single member takes that member's state alone. A donor that drops, or has not sent
     everything `snapshotTimeoutMs` (15 s) after the room's inputs reached that frame (a slow room takes longer to get there), is
     left out, and the transfer starts over with the others.
  3. The server keeps every seat's inputs from that frame until the joiner has them and sends them to it, its own seat's too (still
     the bot's). The joiner first runs the fight's first frames on their neutral inputs (the bots' seats bot-marked), which gives it
     the first frame the state is decoded against; once its game has restored the state, its timeline starts at the state's frame
     (`InputTimeline::startAt`) and it runs the frames as fast as it can.
     While it catches up it is out of everyone else's delay, the hold-back and the state-hash check, and nobody waits for it.
  4. Near the newest frame it says `Ready` (again every 15 frames until seated). The server seats it only on what it checked: the
     frame it says is within 12 of the room's first incomplete frame (the pace the members' inputs run at; a member with rollback sends
     inputs past it by its window), and a hash of its matched the room's within 64 of that frame (else it waits, and the server logs
     why every 5 s). It picks the takeover frame T (the newest frame any seat has, plus the joiner's
     delay, plus 2), fills the seat's bot inputs up to T and tells the joiner (`Takeover T`): its own inputs fill the seat from T.
     The members learn of it from the inputs themselves, which carry no bot mark from T, so every PC switches the seat at the same
     frame.
  5. The joiner's state hashes are checked against the ones the room agreed on (the server keeps the last 512): one that differs
     refuses the joiner alone, and 2 equal ones after T make it a member whose hashes join the room's check.
  A joiner not seated within `dropInLimitMs` (120 s), or whose fight has no seated player left, is refused; its seat stays the
  bot's. A player leaving seats 5 to 8 hands the seat back to the bot: the bot's inputs carry on from the first frame the server
  lacks from that player, and no member hears of a drop. One leaving seats 1 to 4 is neutral from there, as in any match. Whoever
  leaves a fight (its match connection ends) leaves the world's lobby too (`LEFT WRLD`).
- **Build.** `--world-build <simulation id>` pins the build the world accepts; without it the first member's build holds until the
  world empties.
- **Sizing.** `sh tools/load_server.sh [--groups N] [--bots N] [--watchers N] [--seconds S] [--rounds N] [--world] [--ws]` starts a local server and
  runs `wotm_net_load` bots against it (private lobbies, or the world; `--ws` plays the matches over the WebSocket as the site
  does; `--watchers` adds spectators per lobby, from the start). It prints matches played and failed, frame wait percentiles, round trip and the server's CPU time and peak memory.
  `wotm_net_load --thin --ram 128` plays thin big-map players (pad samples only, no game), and `--drop-in` takes seats in the world's
  fight in progress: `tools/browser_mp_test/bigmap_world.mjs --fill` seats a fight past 16 with them.
- **`WORLD <code> waiting|fighting seats=<n>/8 [stage=<city>] [start_in=<seconds>] [bots=0] [locked=1] [restart_in=<seconds>] [ends_in=<seconds> [vote=1 tally=<city>:<votes>,... next=<city>]]`**
  goes to members at wire level 2 on every change, each second of a countdown and each second while the vote is open (`stage` only on a server
  that rotates; `bots=0` appears while bots are off, `locked=1` during a restart countdown, `restart_in` while joiners wait out the
  restart cooldown; bots-on lines carry none of these). A member with no seat in a fight on the city's big version, which its game
  can't play, gets `wait=bigmap` on its own lines (the others' lines do not carry it). `WORLD <code> rotating stage=<city> next=<city> [joiner=<name>]`
  is the end of a fight (`joiner` when a player joined a bots-off fight and restarted the same city). Members at level 5 also get `watching=<n>`, the
  watchers (below).

## Watching a fight

A spectator runs the whole fight like a member and sends none of its own inputs: it is a drop-in that never takes a seat. It sees exactly
what the seat it follows sees (the game's camera and HUD for seats 1 to 4, the native chase camera and HUD for seats 5 to 8, `WOTM_LOCALPLAYER`
in `docs/passos/NATIVO.md`) and switches seats with the keys 1 to 8 (Shift + 1 to 8: seats 9 to 16; 0: every view as the game composes them, Tab: the next seat); the corner
shows who it follows and how many frames behind the newest input it runs ("live" under 5). Its keyboard, mouse and pad drive the view switch
only: nothing it does reaches the fight, and it hears the game's own mix like everyone.

- **Lobby.** `WATCH <code> <name> [password]` (wire level 5) makes a member with the **watcher role**: it gets `JOINED`, `SETTINGS`, `MEMBERS`
  and `WORLD` like a member, but it is listed apart (`MEMBERS ... watching=<names>`, to level 5 clients only; an older page would show it
  as a player), counted apart (`WORLD` and `LOBBY ... watching=<n>`) and never in the seats, the countdown, the species, the vote, the
  ownership or the world's build (it is checked against it, never sets it). It leaves as a member does (`LEFT`); the owner can `KICK` it,
  and its removals hold for watching too. A watcher's page that drops leaves no ghost (a ghost comes back as a player). Refusals:
  `ERROR watch-full` (the cap, `--spectators`, 8 by default, at most 223), `ERROR watch-off` (the owner's `SET watch=0`; `SET watch=1` turns it back on),
  `ERROR watch-unsupported` (a fight in progress that can't send its state: a private lobby's, whose members keep no first frame,
  or a server with `--spectate-delay` and no kept state old enough; the next fight can be watched from
  its start), and the usual name, password and build errors.
- **MATCH.** A fight in progress sends the watcher its `MATCH` line at once, with `watch=1 join=1` (the state comes first) and its own token;
  `you=` is the seat to follow first (the first seat a player holds). A waiting lobby sends `MATCH ... watch=1` when the match starts, and
  the watcher is in from the first frame with no state at all. The page's `matchEnv` (`web/lobby.js`) and `tools/net_lobby.py` turn
  `watch=1` into `WOTM_NETWATCH=1` next to `WOTM_NETBOTS` and `WOTM_NETJOIN`.
- **Match connection.** The watcher's `Join{token}` is answered with `Welcome{player = 0xFF (kWatcherSlot), players}`: no seat. A client
  takes that value only when it asked to watch (`ClientConfig::watch`), and a watcher refuses a seat; either way the mismatch is a
  protocol error. Then `Start` with the room's current delay and the `Drop`s of the seats already left; mid-fight, the room's state
  through the drop-in's transfer (`SnapshotPart`s): the watcher joins a transfer under way, gets the kept state (below), or two donors are
  asked as for a joiner. From the state's frame (or frame 0) it gets `Inputs` for every seat and sends `Input` with acks only (an `own`
  run from a watcher is ignored, as is anything else it sends but `Hash`); the send loop treats it like a seat, and a seat's `Drop` reaches
  it too. Its `Hash` every 32 frames (one for a frame no input reached yet, or older than its last, is dropped unread)
  is checked against the hashes the room agreed on, report-only: a difference sends it `Desync` and drops it alone (`event=watch_state_differs`),
  the room untouched. No `Ready`, no `Takeover`: it catches up and then stays a few frames behind the newest inputs; one that falls 90
  frames behind (a slow stretch, a hidden tab) catches up unpaced again.
- **What a watcher is kept out of.** Voice chat (`VOICE` from a watcher is refused and its page shows no voice controls), the delay (`pace`), the holdback and the `HOLD` note, the hash quorum, `fillBots`' newest frame, the
  fighters count and the donor choice: they all iterate the seats, and the watchers are a separate list (`Match::watchers`). The input
  history **does** count a watcher's acks (it must get every input it has not acked), bounded by the lag rule: a watcher whose acks fall
  `watchBehindMs` (15 s) of frames behind the newest input, less the spectate delay, is dropped (`watch-behind`); a seat that left counts
  only up to its drop frame. A mid-fight watcher whose game never connects is dropped after `joinTimeoutMs`; so a slow watcher never pins
  the history. A watcher and a fighter never share a name, even once a native one's lobby connection has closed (`JOIN` and `WATCH` both
  check the match), and a leaving watcher takes out only the watcher of its name.
- **The kept state.** Once everyone waiting has the state, the server keeps it (`Transfer.bytes`, with the inputs from its frame) for
  `stateCacheMs` (60 s), cut to half of `watchBehindMs` (so 7.5 s): the next watcher inside that window gets it and runs the inputs since,
  and no donor hears of it, so a wave of watchers costs the donors one upload per 7.5 s at most and the server one state (a few MB) per
  fight. A state still on its way when its watchers leave runs on and is kept for the next watcher (a watcher that comes and goes costs
  no second upload). A joiner always gets a fresh state (its seat is checked against the live room), which replaces the kept one.
- **Stream sniping.** `--spectate-delay <seconds>` (0 by default) relays a watcher's inputs only once they are that old, so it sees the
  fight late and nothing else changes. A donor's state is the live fight, so with a delay a mid-fight watcher gets only a kept state at
  least that old, else `watch-unsupported`; the delay must stay under the kept state's life (`wotm_server` refuses more than 7 s).
- **End.** The match's end, its cancellation and the world's rotation take the watchers out with the members (the rotation with the same
  `world-rotating next=<city>` refusal, so their pages come back as watchers, `web/world.js storeWorldRejoin`). In the world, whoever
  stops watching leaves the lobby too (`LEFT WRLD`); in a private lobby the watcher stays a member for the next match, and a lobby left
  with watchers alone closes (they get `LEFT`).
- **Cost.** A watcher is one more input stream (about 5.5 KB/s over wss) and about 1% of the e2-micro's vCPU; the state once, 32 KB parts.
  Diagnostics: `event=watch_join`, `watch_attached` (`from=<frame>`, `cached=1` for the kept state), `watch_state_differs`, `watch_left`.
- **Page.** `docs/passos/WEB.md`, "Watching from the page". **Check:** `node tools/browser_mp_test/watch.mjs --site <built web_dist>
  --data <folder>` (headless, muted, the bundled Chromium and Firefox): members fight, a watcher comes mid-fight, its hashes match the
  room's, the members' waits are unchanged, a second watcher gets the kept state, the cap refuses, the rotation brings the watcher back.
  `wotm_net_test watch` has the server's and the client's unit tests; `sh tools/watch_selftest.sh` runs the native check (a local world,
  one native member whose AI fights every seat, a native watcher mid-fight; hidden and silent).

## The server's copy of a world fight

With `--sim-exe <wotm> --sim-elf <discroot/SCUS_971.97> --sim-iso <iso> [--sim-log <folder>] [--sim-env NAME=value]...` (the last one,
repeatable, for checks: what they give every member's game, such as `WOTM_AIVSAI=1`, or `WOTM_STATEHASH`), `wotm_server` runs its own copy of every
world fight: the game, headless (`WOTM_HEADLESS=1`: no window, GL or audio device), as a spectator the server trusts. The server program
itself still has no game code; the copy is a child process, and its files (the game executable, the ELF, the disc image) are on the
server's machine (paths given relative to the server's folder are made absolute: the copy runs in the ELF's folder). Design and
measurements: `docs/investigacoes/2026-12-05/server-sim/README.md`.

- **Start and end.** When the world's match is made the server makes a spectator entry for the copy (name `(server)`, which no player can
  take; never counted in `watching=` nor against `--spectators`) and starts the game in the ELF's folder with the environment a member's
  `MATCH` line gives its game (`WOTM_NET` on 127.0.0.1, its own token, `WOTM_MATCH`, `WOTM_PLAYERS`, `WOTM_FIXEDSTEP`, `WOTM_SEED`,
  `WOTM_KILLTARGET`, `WOTM_MODIFIERS`, `WOTM_NETBOTS`) plus `WOTM_NETWATCH=1`, `WOTM_NETSIM=1`, `WOTM_HEADLESS=1`, `WOTM_MUTE=1`,
  `WOTM_SETTINGS=0`, `WOTM_VBLANK_SPIN=0` (nothing to present on time: its clock thread sleeps instead of spinning), the movie
  skips and `PS2X_CD_IMAGE`; nothing else of the server's environment, and none of its open descriptors
  (sockets, connections). Its output goes to
  `<sim-log>/copy-WRLD.log` (the fight before: `copy-WRLD.prev.log`). Its build id and config hash are checked like anyone's: a copy built
  from another simulation id is refused, and so is one whose config hash differs from the fight's (checked once the first seat sets it,
  whichever arrives first). It ends with its match: refused like every watcher (the headless game then exits with status 3), and the
  process is sent `SIGTERM` and, 2 s later, `SIGKILL` if it is still there; the server never waits on it. A copy taken out mid-fight is
  stopped the same way, at once; one told its state differs gets 5 s to end by itself first (it writes what it keeps
  for a desync). A watcher entry taken out before its game came refuses that game when it comes. The frames that waited for a copy
  that left are judged on the next tick.
- **Pace.** It runs every seat's inputs from the first frame, each frame as soon as its inputs are in (headless fight frames are
  unpaced), so it trails the members' frontier by its loopback hop. `--spectate-delay` does not apply to it. Nobody waits for it: it is
  out of the delay, the holdback and the pace note. Its connection acks every input even when its game is slow, so its lag is read from
  its hashes: a frame every member has hashed waits at most `copyBehindMs` (5 s) for the copy's hash, then the copy is out (`why=behind`)
  and the frame is judged by the members. Like any watcher it is also dropped if its game never reaches the match. With
  `--copy-stall-keeps-seats` (`ServerConfig::copyStallKeepsSeats`, off by default) a copy that late is only late (`event=sim_late`): the
  frames are judged by the members, it is asked for no state, and it keeps drawing for the thin seats; its hashes of the frames judged
  meanwhile are checked against the room's: where two members or more held the room's hash, one that differs takes the copy out; where
  one member alone did, the copy's state stands (it refereed the room before it was late) and that member is the one out, repaired if
  it can be (`event=sim_upheld`): once, with the copy's state once the copy caught up (no member can send it: the state waits), and the
  copy's later hashes that differ from that member take it out no more. One within `kCopyCaughtUpFrames` of the newest judged frame means it caught up: it referees again
  (`event=sim_caught_up`). Late for `copyLostMs` (20 s) it is out. Meanwhile a joiner that runs the game joins with a member's state, not
  on the late copy's stream (no stream-first seat). When it leaves, the seats
  whose game runs stay: a stream-first joiner and a demoted member run the game from their Promote as with the copy, and one that has
  not said so within `copyLostMs` goes ("your game did not take over in time"); only the seats with no game (thin players, thin
  spectators) go with the copy. Without the flag, every thin seat goes with it (but see "Restart").
- **Restart.** With `--copy-restart` (`ServerConfig::copyRestart`, off by default) a copy that leaves a fight is started again on the
  next tick when another can start (a copy host connected, or `--sim-exe`), at most `Server::kCopyRestarts` (2) times a fight
  (`event=sim_restart restarts=<n>`): it joins as a copy started mid-fight does, from a member's state, and referees once its hashes
  hold the room's. Meanwhile no thin seat goes: the thin spectators and thin players keep their place and get the new copy's drawing
  once it referees. One that has not by `copyLostMs` (20 s) after the first copy left lets them go ("the server's drawing of this
  fight did not come back in time"); a restart that cannot start, or one past the limit, lets them go at once, as without the flag.
  A thin client whose drawing stops for `SceneGapWatch::kReconnectingMs` (5 s) says "Reconnecting to the server's drawing" in the
  middle of the screen until the next frame (`wotm_promote.hpp`, `native/runtime/wotm_thin.inc`).
- **Donor.** A joiner's (and a watcher's) state comes from the copy alone while it is in the fight: one copy, taken as it is (the server's
  own computation), so no member uploads a state from home. A copy that does not send it in time is left out and two members are asked,
  as without it.
- **Referee.** The copy's state hash decides on every frame where a member holds it: every member whose hash differs is taken out with the
  usual message, whatever the count, so two members who disagree, or two against two, no longer end the fight for everyone
  (`quorum::judge` with a referee). While the copy is in the fight, judging a frame waits for its hash. When no member holds the copy's
  hash, the copy is the one out (`event=sim_desync` with the differing blocks: the alarm for a platform's different bits) and the
  members' quorum goes on as without it.
- **Repair.** A member whose client says `repair=1` in its `HELLO` (its game can load the copy's state mid-fight) is repaired instead of
  taken out (`Server::repair`, `event=repair` with the differing blocks): it hears `Repair{frame, detail}`, the copy's state follows as a
  joiner's (`SnapshotPart`), its seat stays its own and its inputs go on (a transfer that starts over with another donor keeps them too).
  Its game keeps sending its diverged state's hashes until it loads the copy's, so none of them is checked until it says it did
  (`Repaired{frame}`, the state's frame; one naming another frame is not taken); from then on it is checked as a joiner (`kJoinerChecks`
  of its hashes from the state's frame must match the room's) before its hashes vote again. One that has not said so within
  `repairLoadMs` (20 s) of the server having the whole state to send it is taken out as above, as is one whose hashes from there have
  not matched within as long again: a client can't dodge the check by never taking the state in, never saying it loaded it, or sending
  no hash after. A second desync within a minute of a repair takes it out as above: a member that keeps diverging has a bug to fix.
  Only a client that says `repair=1` gets `Repair` (and sends `Repaired`), so it needs no wire level.
- **Kills and deaths.** The copy sends every seat's kills and deaths from the fight book whenever they change (`Score`, a match message
  only clients send); the server hears it from the copy only. Each change is an `event=score frame= kills= deaths=` line, and each
  player's line of the match summary carries the `kills=` and `deaths=` of the frames that player held the seat: from the first frame
  or a joiner's takeover to the frame it left (a joiner in a bot's seat does not get the bot's). A player who leaves is counted with
  the reports the copy had sent by then.
- **Failure.** A copy that cannot start (`event=sim_failed`), exits (`event=sim_exit status=`, then `sim_gone why=exited` at once),
  falls behind or is refused (`event=sim_gone why=`) leaves the fight as it is without one: members donate and the quorum judges.
- **Diagnostics:** `event=sim_start`, `sim_failed`, `sim_gone`, `sim_exit`, `sim_desync`, `score`.
- **Checks:** `wotm_net_test servers_copy` (the server with a stand-in copy, or a script in the game's place: its environment and
  files, the only donor, the referee settling two members, the copy alone out, the score per holder, the configuration check, the
  spectate delay, a copy that falls behind, exits or never comes, the end with its fight) and `wotm_net_test child_process`. End to end:
  `sh tools/copy_selftest.sh` (native) and `node tools/browser_mp_test/server_copy.mjs` (browsers and a native member). On a live
  site: `node tools/browser_mp_test/stream_live.mjs --check join|demote|repair|repair-twice|bots-off|seats-full --url <site>` (headless, muted
  pages against the site's server and copy: a stream-first join, a slow member demoted and promoted back, a desync repaired, a second
  one taken out, a bots-off join restarting the fight, a fifth joiner refused; `--defaults` uses the site's switches, `--vm` reads
  the server's own logs back; `--shot <png>` with `join` saves the thin spectator's page once it has drawn 300 of the copy's frames,
  to look at the monsters on the server's stream). `--url` is required: `https://playwotm.com/` plays in the live site's public
  world, a local page names its server (`http://127.0.0.1:<port>/?server=ws://127.0.0.1:<ws port>`); without it, or with an
  unknown option or a missing value, the run stops (exit 2) before any browser starts. Against any other server, `seats-full`
  needs `--lobby`. `dropin_live.mjs --url <site>` checks the donor-state join, with the same rules for its options.

### The copy on another machine

The copy can run on a machine of its own (a big VM started only while the world is in use) while `wotm_server` stays on a small one.
Design and measurements: `docs/investigacoes/2026-12-07/on-demand-copy/README.md`.

- **The two sides.** The server runs with `--copy-secret-file <file> --copy-listen <internal IP>[:7779]` and no `--sim-exe`. The
  copy's machine runs `wotm_server --copy-host <server internal IP>[:7779] --copy-secret-file <file> --sim-exe <wotm> --sim-elf
  <SCUS_971.97> --sim-iso <iso> [--sim-log <folder>] [--copy-host-idle <minutes> --copy-host-idle-command <command>]`
  (`native/net/wotm_copy_host.hpp`): the game files are that machine's. `--sim-env`, `--server-clock` and `--thin-stream` stay on
  the server.
- **The copy port.** Copy hosts have a TCP port of their own, `--copy-listen`, bound to the internal address only (the firewall takes
  it from the copy VM alone); the public lobby port, and a browser, get `ERROR copy-host-off`. The copy port holds 4 connections
  (`ERROR copy-host-busy` past them), closes one that has not proved itself in 5 s, and after 5 wrong proofs within a minute answers
  every `COPYHOST` with `ERROR copy-host-busy` until the minute is over.
- **Proof, both ways.** The host sends `COPYHOST 1 <host nonce>` once; the server answers `COPYCHALLENGE <nonce> <proof>` (its nonce
  fresh per connection, its proof `HMAC-SHA1(secret, "wotm copy server " + host nonce)` in hex), and a host that does not get the
  right proof hangs up (it obeys nobody else at that address); the host sends `COPYPROOF <hex HMAC-SHA1(secret, "wotm copy host " +
  nonce)>`, the server answers `COPYHOST ok` or `ERROR copy-host-refused` and closes. Anything else before the proof, a second
  `COPYHOST`, a reflected proof or another connection's nonce are refused the same way. From `COPYHOST ok` on every line ends with a
  MAC (HMAC-SHA1 under a key made from the secret and both nonces, over the sending side, its line count and the line), so something
  between the two can drop lines but never make or replay one. The link is not encrypted (the copy's match token rides in it): it
  belongs on the internal network. The secret is 16 characters at least (`openssl rand -hex 32`). One host at a time: a newer proven
  one takes over (`ERROR copy-host-replaced` to the older). The host alone keeps the server idle (its slow poll).
- **Liveness.** Either side sends `COPY PING` when it has said nothing for 2 s and takes the other for gone after 6 s of nothing, as
  it does when a send fails: a frozen machine or a link dropped without a reset is noticed in seconds.
- **A copy.** At each world fight the server sends `COPY START <id> <lobby> <NAME=value>...`, the environment it gives its own child.
  The host passes on only the game's own variables (`WOTM_*`, `PS2X_*`, never a loader's such as `LD_*` or the shell's), points
  `WOTM_NET` at the server's address as it dialed it (a `WOTM_NET` with no port is refused), puts its own disc in `PS2X_CD_IMAGE`,
  starts the game in the ELF's folder with its output in `<sim-log>/copy-<lobby>.log`, and answers `COPY STARTED <id> <pid>` or `COPY
  FAILED <id> <why>` (the server takes that as exit status 127; a host already running 2 copies refuses more). The game connects to
  the match like the local copy, with its own token. The server's stops are `COPY STOP <id>` (SIGTERM, SIGKILL 2 s later on the
  host) and one `COPY KILL <id>` 2 s after that if the host has not said it ended; 10 s after the kill the server gives it up
  (`event=sim_abandoned`). The host reports `COPY EXIT <id> <status>`. Everything else (donor, referee, score, falling behind) is as
  for the local copy.
- **No host.** With no host connected a world fight runs without a copy (`event=sim_failed why=no-host`): still on the server clock
  with `--server-clock`, members as donors, the members' quorum, no thin stream and so no demotion (a member that falls behind is
  taken out). A host that connects mid-fight starts the running fight's copy at once (`event=sim_start mid_fight=1`, `WOTM_NETJOIN=1`;
  a drop-in fight only, not one with bots off): members send it the fight's state as for a joiner, and once two of its hashes within 30
  frames of the room's newest agreed one match the room's it referees (`event=sim_referee`): from then on it is the donor, the referee
  and the thin stream, and demotion is back. It referees only from a trusted state (`Match::Transfer::trusted`): two donors sent it
  alike, or its one donor was the only member voting. One member's state while others vote (the rest away, say) leaves it a watcher
  that only reports (`event=sim_untrusted`): the hashes do not cover all of a state, and a referee outranks the members' majority.
  Its Score is never heard (`Slot::memberState`): its kills and deaths grew from a member's state, which a lone member could make up. A host that goes
  away takes its copies out at once (`event=sim_exit status=host-gone`, then `sim_gone`), and stops what it ran; it dials again
  every 2 s.
- **The copy VM's watchdog.** With `--copy-host-idle <minutes>` the host runs `--copy-host-idle-command` once (a poweroff) when it has
  run no copy and been asked for none for that long, whatever the server did; once more after its next copy.
- **Starting and stopping the copy VM on demand.** With `--world --copy-secret-file <file> --copy-listen <internal IP>[:7779]
  --copy-wake <script> [--copy-wake-idle <minutes>]`, `wotm_server` runs `<script> start` detached when a world seat sends real input
  (a button, a stick out of its rest, the mouse) while no copy host is connected (at most once a minute, retrying while the world stays
  wanted and backing off to hourly after `budget-exhausted`). The world is wanted for `--copy-wake-idle` minutes (default 15) after its
  last real input: a join, a watch, a fighter on the neutral pad (an idle tab), passive commands and private lobbies never wake the VM
  or keep it up, so a tab left open or a script that joins now and then cannot spend the month's hours. It runs `<script> enforce` every
  5 min while a copy host is connected or the VM may be running to stop the VM once the monthly hours cap is reached (independent of
  `wotm_server`, `wotm-copy-budget.timer` in `docs/investigacoes/2026-12-07/on-demand-copy/` runs `copy_vm.sh enforce` every 10 min on
  the small VM), and runs `<script> stop` `--copy-wake-idle` minutes after the last real input, whoever is still in the world (and once
  after server startup if nobody plays). A hung
  script is killed non-blockingly after 45 s (`why=timeout`), a failing script logs `event=copy_wake_failed why=<reason>` (or
  `copy_sleep_failed`, `copy_budget_exhausted`, `copy_enforce_failed`), and the world plays on without a copy until a host connects.
  `tools/copy_vm.sh start|stop|status|budget|enforce` calls the GCE Compute Engine REST API with a token from the VM metadata server,
  tracks monthly running hours in a pruned local ledger (`COPY_VM_BUDGET_HOURS`, default 75), reconciles out-of-band runs and watchdog
  poweroffs from `lastStartTimestamp`/`lastStopTimestamp`, and optionally falls back to a spare VM (`COPY_VM_FALLBACK`) after repeated
  primary failures. A VM adopted while it was already running (its `lastStartTimestamp` predates the adoption) needs
  `COPY_VM_SINCE=<UTC time>`: running time before it never counts.
- **Budget alerts.** Each `enforce` that reports the month's use (`ok month=<YYYY-MM> used=<h>h (<s>s) budget=<h>h ...`, as
  `copy_vm.sh enforce` prints it) is checked against 50% and 80% of the budget: the first report in a month at or past each logs once
  `copy budget alert: <pct>% of the copy VM's monthly hours used (<used>h of <budget>h, month <YYYY-MM>)` to the server's journal
  (`journalctl -u wotlane-server`) and writes `event=copy_budget_alert pct= month= used_h= budget_h=`. A server restart may log a
  month's alert again. To be told in Google Cloud, the deploy owner makes a log-based alert policy (Monitoring, Alerting, or Logs
  Explorer, Create alert) on the server VM's logs with the query `"copy budget alert:"` (a plain text search), which needs the
  journal shipped to Cloud Logging (the Ops Agent with a journald receiver).
- **Diagnostics:** `event=copy_view rtt_ms= hash_wait_avg_ms= hash_wait_max_ms= frames=` every diagnostics period while a copy is
  in a fight (local or not): its round trip, and how long the frames every member had hashed waited for its hash; `sim_abandoned`,
  `copy_wake`, `copy_wake_ok`, `copy_wake_failed`, `copy_sleep`, `copy_sleep_ok`, `copy_sleep_failed`, `copy_budget_exhausted`,
  `copy_enforce_failed`, `copy_budget_alert`, `world_idle` (a member or watcher taken out for doing nothing).
- **Checks:** `wotm_net_test copy_host`, `copy_port`, `copy_wake` (a real copy host with a script in the game's place, hand-made ones,
  and the waker's real-input rule, cooldown, sleep timer, failure logging, cold start and budget alerts), `wotm_net_test world_idle`
  and `wotm_net_test servers_copy_view`; `python3 -m unittest
  tools/test_copy_vm.py` (`tools/copy_vm.sh` and `wotm_server --copy-wake` against a local HTTP GCE server). End to end:
  `sh tools/copy_selftest.sh --copy-host` (native, the copy host on loopback).
## The server clock

With `--server-clock`, a world fight whose members are all at wire level 6 runs on the server's frames instead of lockstep
(`MATCH clock=1`), whether or not its copy started; otherwise that fight plays lockstep as before. Design: `docs/investigacoes/2026-12-06/server-clock/README.md`.

With `--private-clock` too (`ServerConfig::privateClock`, off by default), a private lobby's match runs on the clock under the same
rule (every member at wire level 6), so one friend's bad link raises only that friend's delay and nobody waits for its inputs. With it
`--server-clock` needs no copy on the command line (`--sim-exe` or `--copy-secret-file`; `Server::clockArgsError`). What
differs from a world fight: there is no copy (no referee, no demotion, no repair; a two-member desync ends the match as in lockstep), no
bot takes a seat, so a member behind the clock is taken out only after `clockLoadMs` (20 s, in place of `clockBehindMs`: REBUILD
LEVEL loads the stage again mid-match, which stops a slow device's game that long, and lockstep waited for it; PLAY AGAIN does not
reload) and leaves its seat playing neutral, and a 2-player match seals at 60 Hz. Until then the member's seat repeats its last input
on every sealed frame: about 25 s for a game that stopped (`clockBehindMs` to fall behind, then `clockLoadMs`), against about 10 s in
a world fight. A world (`--world`) on the clock still needs its copy on the
command line.

**Dropping to 30 Hz.** A private match on the clock at 60 Hz whose members and watchers are all at wire level 16 drops to the game's
30 Hz mode for the rest of the match once a member's game cannot hold 60 (`clock::RateWatch`): the least of its clock lag in each
second rises 5 seconds in a row, by 15 frames or more in all. A hitch (a stage load, a page in the background) steps the lag up once
and a stop adds nothing, so neither switches it. The server picks the switch frame past every member's delay and rollback window
plus `kStepLeadMs` (0.5 s), tells every member and watcher (`Step`, `event=step_switch`), and relays to one that has not answered
`StepSeen` no input it could run that frame with; from that frame it seals at 30 Hz (`clockDeadline` keeps the frames before it on
their period). A member or watcher below level 16 keeps the match at 60, as before.

- **The server's frames.** Frame F is sealed at `t0 + (F + 1)` frame periods (33.3 ms at 30 Hz). The frames start moving once every
  member's game ran its first fight frame, that is once its first two proposals came (one with a start delay of 1), or
  `clockStartWaitMs`, 3 s, after the start without the late ones: one slow device holds nobody back. The first proposal goes out before
  the page has drawn that frame, and a page drawing in software blocks its game on the fight's first draw for seconds. A late member
  catches up on the sealed frames once it draws, and its grace (below) counts from its own first frame; one whose game never runs its
  first frame is taken out `clockStartTimeoutMs`, 20 s, after the start ("your game did not start the fight in time",
  `event=dropped reason=no_first_frame`). From then on the frames are sealed in real time whatever any member does. `Match::inputs` holds sealed frames only; the copy, the watchers, drop-in, the hash check and the summaries read
  them as before.
- **A world fight with one human** (`Server::loneSeat`: one seat a connected human holds, nobody watching, no member waiting out a
  big-map fight; the server's copy is nobody) holds up nobody, so the clock waits for that member. Its first fight frame is waited for as its game's connection is (below):
  while its page lives, up to `loneLoadMs`, 5 minutes, from the start or from the moment it is alone again (a phone on a slow line loads a whole city that long); a game
  whose lobby link has no pings has its match connection as its sign of life. No frame is sealed before
  the member's proposal for it: it never falls behind, the fight runs at its pace, and after a stall the frames go on at the fight's
  pace from then (the deadlines move by the wait, so nothing comes in a burst). Nobody is taken out for being behind; a game that sends
  nothing for `loneGoneMs`, 60 s (a hidden tab, a frozen page), is ("your game stopped", `event=dropped reason=lone_gone`). A second
  human (a joiner's seat, a watcher, a 64 MB member waiting out a big-map fight: a world standing still holds its next fight back)
  ends it: the frames keep the fight's pace from then, the formerly lone member gets its grace from
  then and is judged as every member is, the copy VM is asked for at once (`copyWanted`), and a member behind with no copy to stream
  it is taken out no sooner than `copyChanceMs`, 40 s, after the arrival (a wake takes 17 to 19 s). A member still loading then gets
  `clockStartTimeoutMs` from the arrival. When the joiner leaves, the clock waits for the member again; both ways, as often as it
  happens.
  Before the start, the same member whose game has not connected yet (a first visit on a slow line downloads the game for minutes) is
  waited for past `joinTimeoutMs` while its lobby link answers pings, up to `loneLoadMs`, 5 minutes (`Server::joinTimedOut`): the
  server pings that link every second and lets the member go after `lobbySilenceMs`, 15 s, with no answer (`Server::lonePageSilent`, the
  same check while the clock waits for its first fight frame) (the browser answers pings
  by itself even while busy, so silence is a page that died without closing its link; the lobby pings nobody during a fight, so the
  silence counts from the wait's beginning at the latest, as at a city change). A lobby link without pings (a native game's TCP line)
  gets no such wait: it keeps `joinTimeoutMs`, and the world's time runs. The world's time stands still while its only human loads, before the start and until its game ran its
  first fight frame, even when the frames moved for a second human who came and went meanwhile (one answer for all of these, each poll: `Server::updateLoneWait`): no vote
  opens, no rotation comes, no frame is sealed ahead of it, and the fight then has its whole time. A second human ends that wait
  too: the member still downloading gets `clockStartTimeoutMs` from the arrival, whenever it comes, within `loneLoadMs`. A member
  whose lobby link closed is no lone member waited for: anyone else in the world (a fighter, a watcher) is a second human for it.
  A second human who left leaves no countdown behind. Nothing wakes the copy VM meanwhile: nobody plays. A joiner
  whose seat was reserved in a world fight that never started (its seats went at the join limit) stays in the world, which starts
  the next fight for it.
- **Proposals and the seal** (`native/net/wotm_net_clock.hpp`). A member's inputs are proposals, each for its sample frame plus its
  delay. At a frame's seal each seat gets: its proposal for that frame if it came in time; the proposals that came late (for frames
  already sealed) merged into this one (a button pressed in any is pressed, the mouse motion summed, the sticks of the newest); with
  none, its previous input with no mouse motion; a bot's seat and a joiner's before its takeover, bot inputs; a seat that left,
  neutral. A proposal more than 2 s ahead of the sealed frames is refused. Every member gets every seat's sealed inputs, its own
  included.
- **Each member's delay** covers its own path only: `clock::adviseDelay` is a frame (its sample is taken at its frame's end) plus its
  own round trip plus 5 ms in frames, less its rollback window (`Window`), between 1 and 15; the others' windows and round trips do not
  count. It is corrected by the member's slack (how long before its frame's deadline each proposal arrived): one frame more once more
  than a twentieth of an 8 s window's frames came late (none while its round trip rises: that part covers it), 2 frames over the path
  at most. Proposals count as slack only while the member's game keeps the sealed frames' pace (`clock::Pace`): not while its
  `clock_lag` is past its delay plus its window (a slow stage load, a hitch, a background tab), nor while it slips behind (the least
  `clock_lag` of the last half second a frame or more above the least of the half second 3 s before, or of the oldest half second of a
  younger history from its first second on: a game just under real time, from the fight's first seconds). No
  delay helps either. After its delay changes, the member gets there a frame at a time (many seconds in a busy fight), and its
  `clock_lag` by the new delay reads off by the frames it has to go, so the slip starts over and is measured from the lag before the
  change until the lag 3 s back is there again. After a full 8 s whose 1st percentile of proposals came with more than a frame plus the margin to spare, as many
  frames less as it had to spare beyond the margin (after a stall, the delay comes back in one step; an outlier or two do not hold
  it). The fall's percentile sits well under the rise's twentieth (about three times a window's sampling spread on that share), so
  proposals that come late about as often as a rise needs hold the delay instead of moving it up and down.
  After a drop the slack made, nothing more is taken off until a full second of the member's proposals shows it got there (it steps
  down a frame at a time on quiet frames: their median slack falls by the frames dropped), or 10 s have passed (a member whose slack
  rose meanwhile never shows it; a lowering made too soon is undone by the late share); a frame the slack adds before then moves that
  target, a change of the path does not. The advice waits for every member's first second, by what it proposed, and the fight starts
  at the farthest member's delay (`proto::startDelay`). With `--clock-own-start` (`ServerConfig::clockOwnStart`, off by default) each
  member starts at its own (`clock::adviseDelay` of its round trip at the start, at least 2; `event=delay ... own_start=1`), the frames
  before the fight's start delay stay neutral for everyone, and the advice waits for the member's own first second only
  (`Slot::warmedUp`): a far or slow member's start costs the others nothing. A member whose round trip is not measured yet (a browser
  before its first pong) starts at the fight's, and so does everyone under `--forced-delay`, which wins (`clock::ownStartDelay`).
  `event=delay ... clock=1` in the diagnostics; the periodic diagnostics line of a member adds `clock_lag` (the frames its game trails the sealed ones,
  by its proposals) and `slack_min_ms`, `slack_p1_ms`, `slack_p10_ms`, `slack_med_ms`, `slack_late`, `slack_n` (its proposals' slack
  in the window: the least, the first and tenth percentiles, the median, how many came late and how many there were).
- **Nobody holds the match back.** The holdback and the `HOLD` note are off. A member whose proposals trail the sealed frames by
  `clockBehindMs` (5 s; not in the first `clockGraceMs`, 10 s, after both the frames moving and its own first frame) is taken out with "your device or connection could
  not keep up" (`event=dropped reason=behind_clock`): a stopped game, a long background tab, a device slower than real time. A member
  whose share of the fight's state for a joiner is still on its way is not counted behind (on a slow uplink its proposals wait behind
  the state's bytes); a donor that misses `snapshotTimeoutMs` (15 s) is asked no more for the rest of the fight (`Slot::noDonor`,
  until a new holder takes its seat) and counts again from then, and a member already past the limit is asked only when no other
  member can send the state (all of them behind, as right after an upload): one of them rather than refusing the joiner. The page
  (`web/world.js` `fellBehind`) then rejoins the running fight by itself, a fresh state from the server's copy, at most once a minute per
  tab ("Your device fell behind the fight. Rejoining."), and the same after a drop-in that could not catch up; a second fall within the
  minute says to close other apps and tabs (an empty world starts with bots off). A member whose client can play on the
  stream (`HELLO demote=1`, wire level 12; `promote=1` alone is joining on the stream, not this) in a fight whose copy runs with thin
  streams is demoted instead (`Server::demote`, `event=demoted`): the server sends it `Demote{frame, stays}` and its seat becomes a
  thin player's from there (no leave, no bot, no score change; it samples on a thin player's schedule; it leaves the hash quorum, so no
  frame waits for its hashes), still promotable once its game is back at the sealed frames (`Promote`, checked as a joiner's). Demoted
  again within 30 s of the last time, it stays on the stream for the rest of the fight (`stays`: a `Promote` is ignored). A demoted
  seat that pauses its hidden game for 30 s on the stream may ask the copy for a fresh state with `Promote{kNoFrame}` (at most once per
  25 s and 10 times per demotion; never accepted from never-demoted joiners). A seat currently being repaired (`s.repairing`) is neither
  demoted nor taken out by `behind_clock`; its `repairLoadMs` deadline governs it. Like any thin
  seat, it goes out with the copy. A demoted member that cannot keep even a thin player's schedule is taken out as above.
- **The member's game** (`MatchClient` with `ClientConfig::clock`): its own samples are proposals sent to the server, its own seat's
  inputs in the timeline are the sealed ones, and `prediction(player, frame)` predicts its own seat by what it proposed for that frame.
  The sealed frames pace the game (`wotm_sync::clockBehind`): the vsync pacing wait is skipped while the next frame is already sealed,
  or with rollback while it is less than its window past the sealed frames. A joiner of a clock fight must be at level 6 (else
  `ERROR world-busy`), and gets nothing of its seat's last holder (no proposals, slack, delay, round trips or rollback window).
- **Diagnostics:** `event=clock_start frame= ms= all=` when the frames start moving.
- **Checks:** `wotm_net_test clock_` (the seal's rules, the delay and slack, a fight on the server's frames at 30 Hz with the copy
  running the same inputs, a member whose uplink is held 200 ms holding nobody back, the advice waiting for a member still loading, a
  member 12 s late on its first frame holding the start back at most `clockStartWaitMs` and not taken out, one whose game never starts
  the fight taken out, a
  stall of the server's own taking nobody out, a member who stops taken out, an older member keeping lockstep, a joiner and one taking a
  seat whose holder proposed far ahead, the own seat predicted from its proposal until sealed).

## Thin spectators

With `--thin-stream` (and `--sim-exe`), a spectator whose device only draws watches a world fight without running the game: it gets
the server's copy's drawing of each frame instead of the inputs. Design: `docs/investigacoes/2026-12-06/thin-client/README.md`.

- **Asking for it:** the client says `thin=1` in its `HELLO` (and wire level 9); its `WATCH` then gets `MATCH ... watch=1 thin=1`, with
  no `join=1` even mid-fight, since it needs no state. A client below level 9, a server without `--thin-stream`, or one with
  `--spectate-delay` (the drawing is live, and the delay is there against ghosting) gives a plain spectator's `MATCH`. Deploy the
  server before the page: a page at 9 reads the seat in each `ScenePart`, which a server at 8 does not send.
- **Following a seat:** a thin spectator's keys pick the seat it follows (1 to 8, Shift + 1 to 8 for seats 9 to 16, Tab for every seat in turn, the
  only key for a big-map world's seats 17 to 30), and it says so
  (`SceneSeat`, a seat the fight has); the server tells its copy every seat followed (`SceneSeats`, a mask of 32: `proto::kSceneSeats`). The copy draws seat 1's view always and every followed seat's besides, each `ScenePart`
  naming its seat: seats 2 to 4 from its game views 1 to 3 (the quadrants), each with its own HUD (the hooks keep a followed seat's
  fades, health-icon quads, text and enemy bars apart, moved to the whole screen as that seat's player sees them; from the frame after
  the seat is followed). Seats 5 to 16 have no game view: the copy draws each followed one with its own chase camera, as a player of that
  seat sees it (a collection per seat culled by its chase camera's own view, `chaseScene`/`chaseCamera` per seat, the seat's HUD block from
  `emitChaseHud`, the particles turned to its camera with `Snapshot::fxCam`, which the frame carries). A spectator gets its seat's
  frames while they keep up with seat 1's (within `kSceneStale`, 15 of the copy's frames), and seat 1's otherwise: before the copy
  draws that seat, or when it stops (a frame without that view). A seat nobody follows any more has its frames dropped. Each extra
  seat costs the copy about 0.1 to 0.2 ms a frame at 8 to 16 monsters for seats 2 to 4, and 0.25 to 0.4 ms for seats 5 to 16 (their
  scene is not culled, so their frames are bigger too).
- **Area of interest:** with `WOTM_THIN_AOI=<radius>` on the copy (`wotm_server --sim-env`), every seat's frame leaves out what lies
  past that many world units from the seat's camera (`native/wotm_aoi.hpp`): the draw items of objects (a `_cs`: monsters, buildings,
  vehicles), sprites, shadows, and particle systems with no particle inside. The stage itself (items of no object), the sky and the
  screen lists always go. Off by default; a `[thin] area of interest` line every 300 frames counts what it left out.
  `WOTM_THIN_AOI_BIGMAP=<radius>` does the same only in a big-map fight (the big-map gate on), in place of `WOTM_THIN_AOI` there, so a
  world with big-map cities among stock ones cuts only its big-map fights' streams.
- **Sound for the seat:** each frame carries the copy's sounds mixed for its seat, as the game mixes them for a single player
  (`calcDualMonoMixVolPan` with one monster): the volume by the distance from the seat's camera (its monster with `gUseEarsOnMonster`),
  the pan by its monster's place and heading. The copy learns where each sound is from the game's own placement (it runs
  `calcDualMonoMixVolPan` as the game has it and pairs it with the `snd_Play*` and `snd_SetSoundParams` calls after it that pass its
  volume and pan on unchanged: `wotm_soundstream.hpp` `LastPlace`). A sound the game did not place that way (music, the HUD's, one it
  scaled after placing) keeps the copy's mix, and a sound the copy's game never started (out of earshot of its own listeners) is not
  heard. A full game with several players in the game's player slots mixes every sound for all of their cameras at once (the louder
  in one ear), the same on every PC; a thin client hears its own seat's listener instead. With one player the copy checks itself: a
  `[thin] sounds placed` line every 300 frames counts how many of seat 1's came out as the game mixed them.
- **The copy** runs with `WOTM_THIN_STREAM=1` and sends the drawing of every frame (`MatchClient::sendScene`; recorded and sent on a thread of its own, at most 2 frames
  behind its game, so the game thread only hands each seat's frame over; a newer frame replaces one
  not sent yet) as `ScenePart` messages: parts of at most 32 KB, a frame at most `kMaxScene` (2 MB). The server takes them from its copy
  only. A frame is recorded quantized (`native/runtime/wotm_thin.inc`, `wotm_scenestream.hpp`): a world item's affine matrix as its
  3 x 3 part in half floats and its translation in sixteenths of a unit (a matrix past what those hold goes whole), sprite and shadow
  positions in sixteenths, colors and the other floats of a draw item or a sprite as halves (a point light's position and falloff go
  whole when a half cannot hold them). What stays whole: the matrices of the
  lists the game places in front of the camera (sky, buttons, HUD), a draw item's fade and UV offset, and the HUD's screen positions.
  Each value comes back the same once quantized, so a frame recorded again from one played back has the same bytes. Of the enemy
  bars (`WOTM_ENEMYBARS`), only the copy's own view's go: its game builds them for each of its 4 views, and a thin spectator draws the
  copy's view and every bar its frames carry, whatever seat it follows.
  A frame also carries the game text the copy's font hooks sent last, which a thin spectator shows in place of its stopped game's,
  and the particles the view draws (the street crowd included): the systems and what their drawing reads of the particle RAM
  (`Particles::forEachRange`: each system's fields, its packet before its positions, positions, velocities, ages, and the shared
  tables), positions in sixteenths and velocities as halves (their w as it is), the rest as it is. A thin spectator writes them into
  its own copy of the game's 32 MB, never the game's RAM, and draws from a shadow copy of it as a full game does. And the copy's sounds
  (`native/wotm_soundstream.hpp`): what its game has playing, kept from the game's `snd_*` calls (each sound or stream by the copy's
  handle, its bank's or the stream's disc sector, volume, pan and pitch as the engine applied them, and its pause, a group's pause
  included), the master volume per group and mono. A thin spectator stops its own game's sounds and brings its engine to the copy's
  every frame: a sound that appears starts (its bank found by sector, or loaded), one that changed is set, one that is gone stops, and
  a handle the copy gave to another sound starts that one; a bank or a stream that did not load is asked again 150 frames later. Its
  engine steps on time, since its game has no frames. The mix is the copy's view's, like the picture. A stream that began before the
  spectator came (the stage's music) starts from its beginning. A frame whose sounds are neither a bank's sound nor a stream, a
  stream outside the groups or a value outside 16 bits is refused.
  A thin spectator takes every frame as untrusted bytes: it plays one only whole, of this build's layout, with nothing the copy never
  records, or refuses it. A palette has exactly the 32 matrices a skinned item's bones index; at most `kMaxPalettes`, `kMaxRects`,
  `kMaxPolys`, `kMaxText` and `kMaxAnchors` of each list; a particle system of `fx[]` at most once; a particle RAM range inside the
  RAM; and its particle bytes go into its copy of the RAM only once the whole frame was read. The smoke texture's step count is held
  to `wotm::dust::kMaxLoop`. Check: `tools/thin_hostile_selftest.sh` (`WOTM_THIN_HOSTILE`: frames made hostile from a captured one
  are refused with the particle RAM left as it was).
- **The server** keeps the newest whole frame, while some thin spectator watches, and sends each one a frame a part at a time, every
  part once its connection took the one before (`Server::sendScenes`, as the state's parts go: a WebSocket may hold
  `LineSocket::kMaxQueued`, 256 KB, and a frame can be bigger); a frame on its way is finished, then the newest goes. A slow device gets
  fewer frames and the server never queues more than a part for it. Each frame goes packed for that spectator (`scenezip::Packer`, one
  per spectator): zstd (vendored, `native/third_party/zstd`) with the frame it sent that spectator before as the dictionary, since most of
  a frame is what the one before had; the first frame and one every 300 go alone, and one that packs past `kMaxScene` is not sent.
  Packing runs on the server's thread: about 0.25 to 0.5 ms a frame a spectator with 8 to 16 monsters. A thin spectator gets no inputs (its `need` stays `kNoFrame`), holds
  no input back, is never "behind", and counts in the spectators' cap; at most `thinSpectators` (2) per fight, the rest watch as plain
  ones. It needs the copy live: a fight whose copy did not start gives a plain spectator, and when the copy leaves, each thin spectator
  is taken out ("the server's drawing of this fight stopped; watch again"). It needs no state, so a fight without drop-in takes it
  mid-fight.
- **The copy** sends a frame only once the one before has left (`Transport::drained`), so no queue of frames builds behind a slow server.
- **The spectator** puts each frame back together (`proto::SceneAssembly`: a newer frame drops one still arriving), unpacks every one
  against the one before as it comes (`scenezip::Unpacker`; one packed against a frame it does not have waits for the next frame alone),
  and takes the newest (`MatchClient::takeScene`); `MatchClient::sceneStats` counts the frames, their bytes on the wire and those that
  did not open.
- **Checks:** `wotm_net_test scenezip_` (each frame against the one before, far smaller than alone; a frame against a missing one waits
  for the next alone; bad bytes refused), `proto_scene` (the part bounds, splitting and assembling, a newer frame dropping one still arriving) and `thin_`
  (a thin spectator gets the copy's newest frames whole and no inputs, over WebSocket too with frames past the queue's 256 KB; a plain
  spectator, an older build, a server without the flag or with a spectate delay get none; the cap; the copy needed; no drop-in needed).

## Thin players

With `--thin-stream` and `--server-clock` (and `--sim-exe`), a device that only draws can hold a seat in a world fight: it runs no game,
sends its pad's samples, and draws the copy's frames of its own seat. Design: `docs/investigacoes/2026-12-06/thin-client/README.md`
(section 8) and #305's design C.

- **Asking for it:** the client says `thin=1` in its `HELLO` at wire level 10 and joins the world. In a fight on the server clock its
  `MATCH` says `thin=1` (`Server::thinPlayerFor`); a client below 10, a fight in lockstep, a server with a spectate delay (its frames
  would come that late), a fight in progress whose copy is out, or a seat past 8 for a client below level 11 (`proto::kSceneSeatsByte`,
  the first byte of `SceneSeats`) gets a member's `MATCH` and runs the game.
- **Its seat:** its samples are proposals like any member's on the server clock. Its game stops at the fight's first frame (as a thin
  spectator's), and from then on it takes a pad sample whenever one is due (`wotmThinSample`, `MatchClient::sampleDue`): when the
  frame it fills is within its delay of the frames sealed, as for a game that runs each frame once it is sealed. Seals it sees late (a
  busy page) make a few samples due at once, whose frames are sealed already (the seal merges them), so its proposals never run far
  past its delay. It sends no hashes, so it is never in the quorum (`hashFrom` stays `kNoFrame`; one it sends anyway is dropped, as
  is any member's hash of a frame further than `Server::kHashAheadMax` past the frames sealed, `kNoFrame` among them), and it never donates the fight's state. A transfer of the state for another
  joiner that fails leaves a thin joiner waiting for its seat (it needs none).
- **Joining a fight in progress:** `MATCH ... join=1 thin=1`. It takes a bot's seat with no state: the server asks no donor for one, its
  game skips the drop-in (`wotm_dropin.inc`), and it says it is ready once its game stops at the fight. Its inputs start at the frame
  being sealed when it connects, which the server tells it (`ThinStart`), and it keeps only the last 256 frames of them. The server
  seats it at once, from a frame its delay can reach, as a member outside the quorum. A seat its last holder left starts over for it:
  its frames start alone (none packed against the last holder's). The copy's frames go to a seat taken mid-fight (this join, and a
  stream-first one with `promote=1`) only from its first sample (`Slot::sceneHeld`): until then its game loads the stage and draws
  nothing, and the frames, 4 to 10 Mbit/s, would share its line with that download. With `--state-at-fight`
  (`ServerConfig::stateAtFight`, off by default) the fight's state for a stream-first joiner waits for that first sample too: the
  4 to 5 MB state stays off its line during the load, and its game catches up from a frame of after the load instead of one of its join.
  It shares a transfer on its way only when that one's frame is at or past its `ThinStart` (`Slot::stateFloor`); one of an earlier frame
  ends first, and then it gets its own.
- **The fight's hashes:** with no member seated that runs the game (bots and thin players only), the copy's hash is the fight's, so a
  joiner that runs the game is checked against it.
- **What it draws:** the frames of its own seat (it follows its seat as a thin spectator does), and the copy's sound mixed for it.
  Nothing of the gameplay is predicted: a press acts once the server's frame with it comes back. Two things that change no game state
  show at once (#305's design C):
  - **Its camera:** in seats 1 to 4 (the copy's game views, whose orbit camera the stick and mouse turn; seats 5 to 16 are chase
    cameras, which follow the monster), each of the copy's frames of that seat carries its orbit's report (`wotm::orbitturn::Report`,
    `wotm_orbit.inc report`, kept apart from the orbit's game state, which the rollback and a drop-in's state carry): whether the stick
    and mouse turn the camera (no target locked or its aim fading, not sliding in, and the stick read this frame: when the game skips
    the player's input, the orbit turns by the last stick again), the last net frames whose
    stick and mouse it ran, its pivot, angle and elevation, and an epoch that changes when they move other than by the stick and mouse (a
    restart, a cut, another camera's, a recenter). The thin player turns the frame's camera around the pivot by
    the inputs past those frames: its seat's sealed ones as far as they came (a sample that reached the server late landed on a later
    frame, merged, and a missing one repeated the stick), then its own samples as its delay schedule filled the frames (a delay rise
    repeats the sample before, a fall carries a skipped sample's mouse into the next: `MatchClient::pushSample`'s fills;
    `native/wotm_orbitahead.hpp`: `inputsAhead`, `ahead`, `turned`). The turn per input is the orbit's own (the game's right-stick curve,
    `inputFixAnalogValue`, the orbit's dead zone, sensitivity and limits: `native/wotm_orbitturn.hpp`, which the orbit runs). Its own
    mouse turns it: the window captures the cursor while asked (`wotm::mouse::want`), which the thin player does on every frame of its
    own seat (1 to 4, the modern camera, not paused), as the orbit does in a game that runs.
    The HUD made for the copy's camera follows
    (`wotm_photo::followThinCamera`, as photo mode moves it; edge bars it cannot place stay), and the particles are drawn for the turned
    camera (`Snapshot::fxCam`). It checks itself (`[thin] local camera:`): its turn math by the sealed inputs between two of the copy's
    frames against the copy's own change of angle and elevation (`between`), and the angle it drew for its samples through a frame
    against the copy's once the copy ran those (both within one epoch). The copy with `WOTM_ORBITLOG` checks the right-stick bytes the game makes from each input
    against `wotm::orbitturn::stickBytes`.
  - **Its presses:** a ring per face button or shoulder over the bottom of the game's frame, in a pad's layout, the moment it samples
    the press (`wotm_thin::drawEcho`).
- **A slow link** (`--thin-pace`, off by default): the server hands a frame to a thin client on a WebSocket only while the frames
  already on their way to it are not late by more than 80 ms past that connection's round trip on an empty line
  (`ServerConfig::thinPaceLateMs`; `native/net/wotm_net_sendlag.hpp` `SendLag`, from a ping after each frame, whose pong comes back once
  the other end has read the frame; such a ping leaves the round trip of the delay advice alone). That base is the fastest round trip of
  the last 10 s, or the last one measured on an empty line when faster: on a link a little slower than the stream the line never empties
  by itself, so when no pong came back within 5 ms of that round trip for 10 s, the next frame waits until the frames before it are read
  and goes after a ping of its own. Without it, the server hands over the
  newest frame whenever its own write buffer is empty, and the frames queue in its socket, any proxy and the slow link: at 5 Mbit/s a
  frame is 1.3 to 1.9 s old when it opens, at 2 Mbit/s about 4 s. With it (30-monster frames, `wotm_net_test thinlink_table` with
  `WOTM_THINLINK_FRAMES`): at 5 Mbit/s and 40 ms 21.8 frames a second, 209 ms old at the 95th percentile; at 3 Mbit/s 328 to 483 ms; at
  2 Mbit/s 465 to 704 ms; with no limit the same frames a second as without it. The input delay at 5 Mbit/s stays at 4 to 5 frames: its
  seals wait behind the frame on the wire. ENet clients are not paced. Between frames the page shows the last one (no blending online).
- **Without the copy** it cannot play: when the copy leaves (it exits, or falls behind the room), each thin player is taken out ("the
  server's drawing of this fight stopped; join again"); when the copy does not start, so is each one seated at the fight's start ("the
  server could not draw this fight; join again"), and one that connects only afterwards is told it was taken out.
- **Checks:** `wotm_net_test thin_player_` (its samples drive its seat every frame and the copy runs them, it gets its seat's frames
  and the fight goes on without its hashes; a joiner takes a bot's seat with no state, its inputs from the live frame; a page that
  stalls keeps its proposals within its delay; a copy that falls behind takes it out and the fight goes on; it takes a seat another
  thin player left; alone with bots it lets a joiner be checked by the copy; a client below level 10 plays as a member; a hash it
  sends is dropped; taken out before it connects, it is told; a transfer that fails for another joiner leaves it waiting; past the
  8 seats a copy draws it plays as a member; and `member_hash_far_past_the_sealed_frames_is_ignored`) and
  `tools/browser_mp_test/server_copy.mjs --clock --thin --thin-player` (a phone page joins the fight in progress as a thin player; with
  `--thin-start` it holds a seat from the start, its scripted mouse and right stick turn its camera ahead of the copy's, its turn math
  gives the copy's turn exactly, the game's stick bytes are the header's, it captures the mouse for its camera, and its presses show at
  once).

## Voice chat

The browser version has proximity voice chat in every lobby and in the world. Joining the world, hosting or joining a lobby with voice on
turns it on by itself and asks for the microphone once (`web/voice_ui.js` autoStart): allowed, it is push to talk with a toast that says
the key ("Voice on: hold V to talk"; "hold TALK" on a phone); refused, the player listens only ("Mic blocked: you can still hear others").
A refusal, or the player turning voice off, is kept in the browser (`wotlane.voiceDeclined`) and the next join asks nothing; nor does
one whose browser permission is already denied, or safe mode. Turning voice on by hand forgets the refusal. A player who chose open mic
before starts muted when voice turns on by itself, so nothing is sent before they act. In the fight, **Voice** at the bottom left (VOICE
under MIC on a phone) opens a menu: turn voice on or off, push to talk or open mic, Hide voice chat. **How you talk** in the voice line (and in **Settings, Voice**) picks **Push to talk** (the default) or **Open mic (always on)**;
the choice is kept in the browser and applies at once. Push to talk is held by a key (V by default; Settings, Voice changes it and refuses
a key the game's buttons or the browser use), an optional controller button (none by default; the Guide button is the only one the game
leaves free), **Hold to talk** in the voice line, or **TALK** on a touch screen (MIC under it mutes, VOICE under that opens the menu). The three are placed among the touch controls as
drawn, in the face buttons' third of the screen from its outer edge inward (never the middle third, the view, nor the stick's side, where
the stick floats under the thumb), clear of the controls and the counter, leaving the world vote one of its rooms (grid, 32px grid or slim row) where they fit elsewhere;
smaller where the screen is cramped, and as a last resort one row of small buttons at the top edge
(`web/touch_room.js`, `web/voice_keys.js` voiceButtonRects); things placed over the game avoid them through `reservedRects`. **Mute mic** in the fight (bottom left, over the badge) stops sending until it is pressed again. The keys and buttons are listed
in Settings, Controls, Voice chat (`web/controls.js` voiceRows). In the lobby everyone is heard at full volume; in the fight a voice is as
loud as the two monsters are close and comes from the side of the screen it is on. A player who refuses the microphone still hears
everyone. **Mute** on a member's row stops their audio and tells their page to stop sending it; mutes are kept in the browser by
name (a convenience: names are not unique). The owner of a private lobby can untick **Voice chat in this lobby**: everyone leaves
voice and nobody can turn it on until it is ticked again (the world has no owner and always has voice). **Hide voice chat** (safe mode,
for a shared family browser) turns voice off and keeps its controls hidden in that browser until **Show voice chat**. Voice follows the lobby: leaving, being removed or losing the connection ends it, and it
goes on through the match on the lobby connection (it is not in lockstep). The design is in
`docs/investigacoes/2026-12-03/proximity-chat/README.md`.

- **Relay only.** Every link goes through the TURN relay (coturn on the server's VM) and never peer to peer, so no player sees another's
  address: the page's links use `iceTransportPolicy: 'relay'`, it drops every candidate that is not a relay one, sent or received,
  strips them from the session descriptions, and blanks a relay candidate's related address (`raddr 0.0.0.0 rport 0`: it would be the
  player's own public address) both ways (`web/voice.js`). Without a relay configured the server refuses voice
  (`ERROR voice is not available on this server`).
- **Transport** (`web/voice.js`, `MeshTransport`): one `RTCPeerConnection` per other member in voice (a mesh). Of each pair the
  name that sorts first offers. Each description goes out whole, its relay candidates in it, once gathering is over (at most 3 s): one
  signal per link and none per candidate, so a lobby of 8 joins, and restarts on a renewed credential, well inside the rate limit. The
  offerer restarts ICE once when a link fails. The page keeps it behind one interface (`join`, `updateIce`, `addPeer`, `removePeer`, `receive`,
  `send`, `setHear`, `leave`, `peers`, `stats`), so an SFU can replace the mesh with nothing above it changing.
- **Proximity** (`web/voice_space.js`): the game publishes each monster's position and height, the local camera and the screen's
  right after every game frame (`native/wotm_voicepos.hpp`, `wotm_web_voice`; read-only, filed `PRESENTATION`). Seat `i` of the
  `MATCH` names is monster slot `i`. The gain is 1 up to `near`, then `near / d`, and 0 from `far` on; a voice cut at `far` is heard
  again inside `far - hysteresis`. A cut voice is also not sent: the listener's page sends `hear 0` and the speaker's page stops
  sending to it. Left and right come from the screen's right (the world-to-screen matrix), the distance from the listener's monster.
  `localStorage` keys `wotlane.voiceNear`, `wotlane.voiceFar` (game units), `wotlane.voiceProximity` (`0`: everyone at full volume)
  and `wotlane.voiceOpenMic` change them for one browser.
- **Audio** (`web/voice_mixer.js`): a separate `AudioContext` per page; per member a chain of volume (mute), proximity gain and stereo
  pan into a master gain. Each remote stream also sits in a muted `<audio>` element, which Chrome needs to feed it to Web Audio.

Lobby lines (any time a member is in a lobby, before and during the match; nothing waits for a reply):

- Client: `VOICE on` (joins voice, or asks for a fresh relay credential), `VOICE off`, `VOICE to <name> <kind> <payload>` with
  `kind` one of `offer`, `answer`, `ice`, `bye`, `hear` and `payload` one word of base64 (a session description or candidate as JSON;
  `0`/`1` for `hear`), at most 8192 bytes. The owner's `SET voice=0|1` turns voice off or on for a private lobby; `SETTINGS` then
  ends with ` voice=0` while it is off, and `VOICE on` gets `ERROR voice is off in this lobby`. Every `VOICE` line counts against one bucket per member: 40 at once, then 5 a second
  (`ERROR voice: signaling too fast`).
- Server: `VOICE <code> turn <ttl> <user> <password> <url,...>` (to the member that said `VOICE on`); `VOICE <code> on|off <name>` (who
  is in voice: a joiner gets one `on` per member already in it); `VOICE <code> from <name> <kind> <payload>` (relayed to the named
  member only, never looked inside, never logged). A signal to a member that is not in voice gets `VOICE <code> off <name>` back.
- The `<ttl>` is the credential's life; the page asks again at 80% of it and restarts ICE with the fresh one.
- The credential follows coturn's shared-secret scheme: user `<expiry unix time>:<random id>` (no player name), password
  base64(HMAC-SHA1(secret, user)). Each `VOICE on` mints a fresh one, so each player has their own; past its expiry it opens no new
  allocation (one already open keeps refreshing). A connection may mint 3 and a client address 8 (an IPv6 one by its /64; `--voice-mints-per-address`) per credential
  life (`ERROR voice: too many voice credentials, try again later`), so one visitor cannot take the relay's quota.

**The relay: coturn on the VM, closed.** `wotm_server --turn-secret-file <file> --turn-urls <turn: URLs, comma-separated> [--turn-ttl
600]`; the secret is read from the file (a systemd credential) so it never shows in the process list. `tools/voice/setup_turn.sh` (run
on the VM by the deploy owner) installs coturn with `tools/voice/turnserver.conf.in`. Both ends of every voice link are relay addresses
of this server, so it relays to its own public address and to nothing else (`denied-peer-ip` every address, private and loopback
ranges included; `allowed-peer-ip` the VM's public one): it is no open relay. No TCP relay endpoints, no STUN, no TLS listener, no CLI;
per-user and total allocation quotas sized for one full lobby through a credential renewal (a page allocates per other member, per URL
and per network interface of its device); 10000 bytes a second per allocation, reserved out of a 5000000 bytes a second server total;
and coturn runs niced below `wotm_server` (`Nice=10`, `CPUWeight=20`), so voice cannot starve the game server. It needs UDP and TCP 3478 and UDP 49160-49999 open (Caddy keeps 443); the script prints the firewall rule and the
unit lines it leaves to the deploy owner, and `--check` asks the running relay to relay to a public address with a credential minted
from the secret: it must refuse (403). `node tools/browser_mp_test/voice_relay_check.mjs` checks the same configuration locally with
coturn's own client: its own address relays; other loopback, private and public peers get 403; expired and forged credentials 401; STUN
no answer.

Cost: one stream per listener per speaker in range, about 58 kbps on the wire (every sender is capped at 32 kbps of Opus;
`docs/investigacoes/2026-12-05/proximity-voice/README.md` has the measurement, and coturn's CPU). `node tools/browser_mp_test/voice.mjs
--site <web_dist> --data <folder>` checks it in real browsers against a local coturn and server: relay-only links, no address but the
relay's in any signal, push to talk, proximity in a world fight, and no desync with voice on. Without the game:
`node tools/browser_mp_test/voice_lobby.mjs` checks the owner's switch, safe mode and one session after Leave and Join again;
`node tools/browser_mp_test/voice_controls.mjs` checks push to talk and open mic, the talk key and controller button, Mute mic and a phone's TALK and MIC;
`node tools/browser_mp_test/voice_auto.mjs` checks voice turning on at a world join, the allowed and refused microphone, no second ask, and the fight's Voice menu;
`node tools/browser_mp_test/voice_mesh.mjs` checks a full lobby of 8 (28 links, a credential renewal, no refused signal) and measures
coturn's CPU with everyone talking.

## Diagnostics

When an online match goes badly (lag, stutter, a freeze) the server holds what every player's page and the server itself saw, so the
cause can be read afterwards without asking anyone to copy logs.

- **What a page sends.** The browser version sends `DIAG <key=value>...` lines over its lobby connection (`web/diag.js`; the lines are
  never relayed and never answered): once on joining a lobby (`why=join`: the device and the build), every 5 s of a match
  (`why=periodic`) and once when the match ends (`why=end`, with the device again). A periodic report holds, for the last 5 s: `fps`
  (frames presented) and `gfps` (game frames computed per second; `hz` is what it should be, 60 or 30), `work_ms` (the game loop's time
  per presented frame), `ee_busy_ms` and `ee_idle_ms` (the game thread's own time per game frame: busy, and idle waiting for a vblank
  or an event; wall time: the window less those idle waits and the waits for the network, so a device whose game thread can't keep up
  shows a busy time near the frame's 16.7 or 33.3 ms), `fr_len` (the game frames by length, without their network waits: how many took
  up to 1.25, 1.75, 2.25 and more frame periods; frames that round up to a whole extra vsync land in the third, pauses and hidden tabs
  in the last), `vbl_late_ms` and `vbl_slow` (how late, on average, the game's vblank clock woke past its target, and how many of its
  wakes were over half a vblank late: under a ms normally, since the clock spins the last stretch before each vblank even on a coarse
  system timer; several ms means its thread was starved of CPU; with the spin off (`WOTM_VBLANK_SPIN=0`) a large value on a coarse system timer is expected and not a sign of starvation), `waits`
  and `wait_ms` (how often and for how long the game was blocked waiting for the other players' input; `waits_tot` and `wait_tot_ms`
  since the start), `delay` (input delay, frames), `ping_ms`, `ping_max_ms` and `jitter_ms` (the round trip the server measures and
  sends each player every 500 ms: a browser can't time its WebSocket pings itself), `late` (animation frames that took over 25 ms),
  `ee_busy_max_ms` and `ee_busy_max_frame` (the window's worst half second of game-thread time per frame, and the frame it ended on:
  a hitch lined up with a death or a respawn), `cpu_pressure` (the browser's CPU pressure, the worst of `nominal`, `fair`, `serious`,
  `critical` in the window: the whole device, other apps and heat included; Chrome and Edge only),
  `raf_med_ms` (the median interval: the rate the page really gets, about 33 under a 30 fps power-saving cap), `raf_p95_ms` and
  `raf_max_ms`, `lt_n`, `lt_ms` and `lt_max_ms` (main-thread tasks over 50 ms, Chrome and Edge only), `au_cb`, `au_gaps` and
  `au_max_ms` (audio callbacks, and the ones later than 1.5 buffers, which are dropped buffers), `au_buf_ms` (the length of one audio
  buffer), `hid_s` (seconds the tab was hidden), `focus_pct` (share of samples with the page focused), `lag_ms` and `lag_max_ms` (how
  late a task posted to the page ran: the match WebSocket waits in that queue), `tmr_ms` and `tmr_max_ms` (the same for a setTimeout: a page
  whose timers are throttled or starved shows it here while `lag_ms` stays low), the input latency (below), plus `up_s`, `frame`,
  `build`, `players`. The device is the class of device: `touch`, `mobile`, `os`, `ua` (browser name and major version, for example
  `Chrome-131`; never the user agent string), `cores`, `mem_gb`, `dpr`, `scr` (window size), `net`, `dl_mbps` and `est_rtt_ms` (the
  browser's own connection estimate), `gpu` (the GPU model from WebGL, `software ...` when the browser draws without one: hardware
  acceleration off or the GPU blocked), `gl_sw` (1 when WebGL2 refuses a context that asks to fail on a major performance caveat but gives a plain
  one: drawing in software, which a browser that masks the renderer string, as Brave does with `gpu=Brave`, still shows; 0 means none
  detected, since a browser may not flag every software renderer: one forced by a command-line flag shows only in `gpu`). A field the browser can't give
  is left out.
- **Input latency.** The `lat_` fields follow each button or key that went down in the window, from the moment the page saw it to the
  first present that draws the game frame applying it (`native/wotm_latency.hpp`; the page gives the time of each keydown and of each pad
  button it sees go down, `wotm_web_input_at`, and the game takes the earliest one since its previous sample; a pad counts from its own
  timestamp, the touch controls from the animation frame that read them, which leaves out up to one frame): `lat_n` presses,
  `lat_ms` (median), `lat_p95_ms` and `lat_max_ms` of that total, and the medians of its stages: `lat_in_ms` (the page saw it until
  the game sampled it), `lat_dl_ms` (the sample until the game frame that applies it starts, without waits: the input delay),
  `lat_st_ms` (waits for the other players' input in between), `lat_sim_ms` (that frame's start to its capture for drawing),
  `lat_pr_ms` (the capture to the animation frame after the draw that first includes it). `lat_bl_ms` is apart: with frame
  interpolation on, the time from that present to the first one that shows the frame whole (the blend of the last two frames gives the
  newest a growing weight). `lat_unk` counts presses the page gave no time for (they count in the stages from `lat_dl_ms` on, not in
  the total or `lat_in_ms`). A present is timed at the animation frame after the draw, so it is a multiple of the display's refresh;
  the compositor and the display add their own time after it, which a page can't see. Measured on this computer by
  `node tools/browser_mp_test/latency.mjs` (tabs behind `tools/net_lagproxy.py --tcp` links with a round trip, jitter and spikes).
  `python3 tools/diag_waits.py <run dir>` sums up a local run's steady windows per player (waits per 5 s, wait share, gfps, fps,
  `ee_busy_ms`, `fr_len`, `raf_p95_ms`, `lat_ms` and the server's `behind_avg`), to compare runs before and after a pacing change;
  `sh tools/timesync_sim/run.sh` simulates the lockstep's waits between a fast and a slow device, with and without a frame-advantage
  stretch.
  With rollback on ("Rollback"): `rb_win` (the frames this PC runs past its newest confirmed input), `rb_n` and `rb_frames` (the
  window's rollbacks and frames redone), `rb_redo_ms` (a redone frame, with the state it keeps) and `rb_save_ms` (a state kept).
  `disc_net_mb` and `disc_hit_mb`: the disc megabytes the game and the page's prefetch got in the window that the browser's disc cache
  did not serve (the HTTP cache may have answered them) and that it served (`web/diag.js` DiscWatch, the game's worker threads'
  synchronous reads included). A match start whose first frames came late with a large `disc_net_mb` waited on its download.
  `disc_stored_mb` and `disc_refused_mb`: the megabytes the disc cache kept and left out in the window (the whole-game prefetch's
  included); `disc_free_mb`: the room it saw under 90% of the quota at its last refusal for space (none after a failed put or a
  worker's put of another file version).
- **What the server adds.** Every 5 s of a started match, one line per player: `transport` (ws or enet), `hz`, `delay`, `rtt_ms`,
  `rtt_high_ms`, `rtt_level_ms` (the round trip the delay covers: what the ping stays at or under 4/5 of the last 8 s), `in_pkts`
  (input packets since the last line), `out_pkts` (the input packets the server sent the player since then), `in_gap_avg_ms` and `in_gap_max_ms` (how far apart the player's input packets arrived),
  `behind_max` and `behind_avg` (frames the player's inputs trailed the player furthest ahead, sampled every 100 ms; in lockstep this
  is who the others wait for), `hold_behind_max` (the most frames the Holdback judged the player behind by, after what its longer
  path explains), `away` and `state_kb` (a joiner: how much of the room's state has been sent to it, in KB). Events: `join` (with
  `half_rate`, and `country`: a browser's country as Cloudflare's `CF-IPCountry` gives it, `-` for none; never an address), `match_start`, `start`, `delay` (each
  delay change, with the `rtt_level_ms` it covers), `away`, `left`, `desync` (the match stopped), `desync_out` (one member taken out by the majority), `state_report` (memory above 32 MB differs, report only), `match_over`.
- **Where it goes.** Every line is journaled (`journalctl -u wotlane-server`, lines starting `[diag]`). With `--diag-dir <folder>`
  (the live server uses `/var/log/wotlane`) each line is also appended, with a UTC time, to that lobby's file: `<UTC time>-<code>-lobby.log`
  until the match starts, then `<UTC time>-<code>-match.log`. Files older than `--diag-days` (default 7) are deleted, and the oldest go
  while the folder is over `--diag-max-mb` (default 64); a file stops growing at 2 MB (a line says so), and players' reports only get
  three quarters of that, so the server's own lines always fit. Without `--diag-dir` (a server run on a PC to play with friends) no
  file is written.
- **Slow loop passes.** The files are written on the server's loop, the thread that relays every match. A loop pass (everything after
  its wait for a socket) that takes over 250 ms holds every match and lobby that long, and gets one journal line:
  `[server] slow loop pass: <ms> ms; <part> <ms> ms, ...` with its three slowest parts (`tickMatches`, `serviceEnet`, ... as in
  `Server::poll`). The diag file writes are timed on their own as `diag file writes` and taken out of the part that wrote them, so a
  disk that blocks shows as itself. At most one line every 5 s; the next line says how many slow passes were left out since the one before.
- **Privacy.** The lines hold the player's chosen name, the browser and device class above, and timings; no address, no user agent
  string, no language, and never chat text (the server's chat code is the only place that reads it, and it writes nothing). A DIAG line
  is checked by `native/net/wotm_net_diag.hpp`: keys are lower-case words, values are short tokens of letters, digits and `. _ : , / +
  -`, at most 80 fields; anything else is dropped. The keys the server's own lines use (`src`, `lobby`, `player`, `event`, `slot`,
  `transport`) can't be repeated by a report. A connection may send 10 DIAG lines per 10 s.
- **Who the line is about.** From a connection in a lobby the server writes `src=client lobby=<code> player=<name>` itself. A report
  from a connection in no lobby (a page back on its front panel after a match) says which lobby and player it was, and nothing proves
  that, so it goes to the day's `reports-<date>.log` as `src=client_outside claimed_lobby=<code> claimed_player=<name>`, never into a
  lobby's file.
- **Send report.** A player flags a bad match from the page (front panel after a match, or Settings, Online tab): the last match's
  numbers, this device and a note of up to 200 characters (`why=report`, `note="..."`). The page says what it sends.
- **Match summaries.** When a started match ends, the server writes one `event=summary` line per player: `slot`, `country` (Cloudflare's
  `CF-IPCountry`, `-` for none), `transport`, `hz`, `players`, `secs`, the server's round trips (`rtt_med_ms`, `rtt_p95_ms`, `rtt_max_ms`),
  `delay_min` and `delay_max` (frames), `reports` (the page's periodic reports it got) and, from them, `lag_med_ms`, `lag_max_ms`,
  `waits` and `wait_ms` (the page's totals at its last report) and `ua`. The line goes into the match's file with `player=<name>`, and into
  `summary-<date>.log`, one file per UTC day, without any name (the lobby code and slot only). Those files are kept for 60 days
  (`Limits::summaryKeepDays`), outside the match files' size total; a day's file stops growing at `maxFileBytes` (2 MiB) and all of them together stay under
  `maxSummaryBytes` (the newest file always stays). `secs` counts from the first frame. The match's file has the line of every player who played a frame (one
  that dropped within seconds included); the day's file only has matches of two or more players that lasted `summaryMinSecs` (10 s, the match's length, so a player who left early still has a line), so a lobby opened and closed over
  and over cannot fill it. A seat nobody reached writes nothing, and a player with no round-trip sample has no `rtt_` fields. The page's numbers are its own claims: only plain non-negative decimals in a sane range are kept
  (`lag_ms` and `lag_max_ms` up to 600000, `waits_tot` up to 1e7, `wait_tot_ms` up to 8.64e7), the totals never go down, and `ua` is a short token.
  `python3 tools/diag_summary.py <folder> [--days 14]` sums a copy of them up per country: players, median and 90th percentile ping,
  worst ping, delay, the share of players whose main thread lagged over 5 ms, the share of play time spent waiting, and the browser.
  `via` is the path the connection took (`direct`: the hostname that skips Cloudflare, `proxied`, `fallback`: the page meant the direct one and came through Cloudflare,
  `-` for none; the hostname and Cloudflare's header decide, the page's HELLO `path=` only fills in; `docs/passos/DIRECT_WEBSOCKET.md`); `--split-path` compares the
  paths within each country.
- **Reading it.** `sh scripts/match_diag.sh <lobby code>|latest` in the private coord repo pulls the files over `gcloud compute ssh`
  and prints, per player, the device, the numbers, what looks wrong (a game that computes fewer frames than the match needs, time blocked
  waiting, high ping or jitter, bursts of input packets, late frames, long tasks, dropped audio buffers, a hidden tab), who likely held the
  match back, the events and the players' notes; `--raw` prints the lines. `python3 tools/match_timeline.py <match.log>` prints one
  match as a timeline: each member's 5 s rows with flags (STARVED, STALLS, BEHIND, HIDDEN, PRESSURE) between the deaths, delay changes
  and rotations; `--replay` models the server clock's delay from the rows, with the one-frame decay and with the decay by spare frames.
- **Older servers and pages.** A server from before this answers a DIAG line with `ERROR unknown command: DIAG`, which the page
  recognizes, stops sending, and never mistakes for the answer to something else. A page from before this sends none, and the summary
  says the match has no client reports. The protocol number stays 5.

## Troubleshooting

- "different build": someone is on another commit. Compare `python tools\build_id.py`; `git pull` and rebuild.
- "game configuration differs from the others": the text after it says what differs. "the game settings differ": someone launched with
  different game options (enemy bars, cheats, `WOTM_RATEMIN`, wins target); use the same launcher checkboxes in the Mods group. "the mods
  (creations) differ": a different set of mods in `mods`; copy the same mod folders (folders whose name starts with `_` are off and do not
  count), or in the browser import the same creations. Without either text, a player runs a much older build.
- "no answer from the server": the server is not running, the port is not forwarded (TCP and UDP), or a firewall blocks it.
  `native/net/build/wotm_net_probe <host>[:7777]` (built with the server) checks a server from any PC without the game: two clients
  form a lobby over TCP and play a short match over UDP; it says which step fails.
- A browser's ping spikes: `python3 tools/ws_ping.py <ws or wss URL>` prints a WebSocket round trip every 100 ms (the server's own
  pings of a browser). Run at the same time from the player's PC (`wss://<site>/lobby`, and `--connect-to <origin IP> --insecure` to
  leave Cloudflare out) and on the server's machine (`ws://127.0.0.1:<ws port>/lobby`, and through the web server in front), the
  series tell the player's own link from Cloudflare, the web server and wotm_server's loop.
- Test everything on one PC: `powershell -File tools\net_check.ps1` starts a server and two games and checks that both stay identical;
  `powershell -File tools\net_checks.ps1` runs the online checks (per-PC settings, mouse, photo mode, pause, wins target, mods).
  On macOS and Linux (and on Windows too) the same checks are `python3 tools/net_check.py` and `python3 tools/net_checks.py [--only
  <name>]`, with `tools/live_check.py` and `tools/determinism_check.py` for the single-game ones; their shared part is
  `tools/gamecheck.py` (tested by `tools/test_gamecheck.py`). `net_check.py --rtt 20,60 --jitter 10` puts `tools/net_lagproxy.py` between
  the games and the server (a round trip per player, the last value covering the rest), so the server's ping sees it; every 600 frames
  each game logs `[net] pace:` (its delay, ping and stalls) and the check prints each player's average delay and stalls. The browsers'
  WebSocket goes through `net_lagproxy.py --tcp` (`--spike <port>:<every s>:<extra ms>:<length ms>` adds a periodic jump in one link's
  round trip), which `tools/browser_mp_test/latency.mjs` uses.

# Browser multiplayer test

Drives 1 to 8 players in separate desktop-browser contexts (each with its own OPFS, so its own saves, mods and creations) through the
web front panel and a match, on a local `wotm_server` or on the live site, and writes a results table. A ninth player at a full lobby
must be refused. The exit code is 1 when any row fails.

## Run

```
sh tools/test_net.sh notest                 # builds native/net/build/wotm_server
sh tools/build_web.sh                       # builds <runtime>/web_dist (see docs/passos/WEB.md)
npm install --prefix tools/browser_mp_test  # playwright (or have it in the global npm root; run.mjs falls back to it)
node tools/browser_mp_test/run.mjs --players 1,2,3,4,5,6,7,8 --disc <extracted disc folder>
node tools/browser_mp_test/run.mjs --target live --players 1,2,4   # shorter confirmation pass
node tools/browser_mp_test/run.mjs --target live --players 2 --browser chrome --firefox 1   # live smoke after a deploy: Chrome with Firefox
node tools/browser_mp_test/run.mjs --target live --players 2 --browser brave                # ... and Brave (the supported browsers)
node --test tools/browser_mp_test/test/     # the log readers
```

`--help` lists every option. Local runs start their own `wotm_server` and `tools/serve_web.py` on free ports and stop them at the end.
Use `--site <dir>` to test a `web_dist` copy and `--data <dir>` for the folder with `game.iso` and `SCUS_971.97`. Results (logs,
screenshots, `results.md`, `results.json`) go to `<runtime>/browser_mp_test/<time>/`, or `--out`.

`node tools/browser_mp_test/result_card.mjs [--browser chromium|chrome|brave|firefox] [--ai]` plays a 2-player match to a wins target of 1 on a local server (with the round-ending cheat, or with `--ai` the game's AI in every seat), reads the score the game publishes (`wotm_web_result`) on both tabs once the Save result card button shows, saves the card on both and checks it is a 1200x630 PNG with the same score on both tabs. `rounds played` reads 0 with `--ai` and with the cheat (those paths do not go through the human battle evaluation that counts rounds), so the card leaves that line out.

`node tools/browser_mp_test/slow_note.mjs [--cases fair,device,devicenear,connection] [--secs 70]` plays 2-player matches on a local server (links of 20 and 120 ms), headless and muted, and reads the "who holds the match back" note (`web/hold_note.js`) on both pages: none in a fair match; with `WOTM_FRAMESPIN` on one tab both pages name that tab as a device (the far one or the near one); with a spiking link (`net_lagproxy` spike) as a connection, and the note goes between spikes. It needs a built `web_dist` (`--site`), the data folder (`--data`) and `native/net/build/wotm_server`; one screenshot per case goes to `--out`.

`node tools/browser_mp_test/page_ux.mjs [--keep-shots <dir>] [--headed] [--browser chromium|firefox]` checks the master volume slider (`web/volume.js`: the Settings slider, the bar slider, the remembered level, the gain on every audio context, mute at 0) and the mouse capture hint (`web/mouse_hint.js`) on `web/` served as the site, without the game, headless and muted. It also checks that the destination keeps its `maxChannelCount` and that an audio worklet node connects through the master gain. Headless Chromium refuses the pointer lock, so there the granted path (the Esc hint, then the release) runs only with `--headed`, a short visible window; headless Firefox grants it.

`node tools/browser_mp_test/controls_help.mjs [--keep-shots <dir>] [--browser chromium|firefox|webkit]` checks the front page's Controls section (`web/controls_help.js`) in headless, muted Chromium, Firefox and WebKit at 360 and 430 px phone sizes (touch) and a 1280 px window: it opens on Touch when the browser reports no fine pointer, each tab shows only its own table, nothing scrolls sideways or sticks out of the card, the section starts closed on a phone and open on a wide window, the tabs fit on one row and are big enough to tap, and the arrows, Home and End move between tabs.

`node tools/browser_mp_test/voice.mjs --site <web_dist> --data <folder with game.iso> [--browser chromium|chrome|firefox]` checks voice chat (docs/ONLINE.md "Voice chat") on a local coturn (`brew install coturn`) and `wotm_server --world`, two muted pages with a fake microphone (a speech-like signal from `lib/voice_wav.py` in Chromium, a tone in Firefox): both links relay to relay and no non-relay candidate in any signal sent, push to talk heard while held and silent after, the measured egress to one listener, then in the world fight full volume inside the near radius, quieter by about near/d past it, nothing and no traffic past the far radius, back again in range, 400 frames with no desync and no page error. It reads the monsters' positions with the page's own `voice_space.js` (its cell layout is the one its game publishes) and prints a warning naming the page id when that layout differs from this checkout's, as on a site still serving an older build.

`node tools/browser_mp_test/voice_lobby.mjs [--browser chromium|firefox]` checks voice chat's lobby controls without the game (web/ served as the site): the owner's Voice chat switch, safe mode (Hide voice chat), and one session with one microphone request after Leave and Join again. `node tools/browser_mp_test/voice_controls.mjs [--browser chromium|firefox|webkit] [--keep-shots <dir>]` checks the player's voice controls the same way: push to talk or open mic from the voice line and Settings, Voice; the talk key capture and its refusals (a game key, a browser key); a controller talk button (a stand-in `navigator.getGamepads`); Mute mic in the fight; and on a phone (Chromium and WebKit) TALK and MIC clear of every touch control at 640 to 932 wide held sideways, and the voice line fitting 360 and 430 wide. WebKit has no mute switch: its pages send every sound into a silent gain. `node tools/browser_mp_test/voice_auto.mjs [--browser chromium|firefox|webkit] [--keep-shots <dir>]` checks voice turning on by itself at a world join (`wotm_server --world`): one microphone request, push to talk and its toast; a refused microphone (a second browser that refuses it: Chromium `--use-fake-ui-for-media-stream=deny`, Firefox `permissions.default.microphone` 2, WebKit no permission) listening only with its toast, and no second ask after a refusal or after the player turned voice off; the Voice menu in the fight; open mic starting muted; and on a phone TALK, MIC and VOICE off the stick side and the middle third, clear of its zone and resting circle, every control, the counter and each other at 568x320 to 932x430, sizes 1.0 to 1.4, either hand. `node tools/browser_mp_test/voice_mesh.mjs [--pages 8]` puts 8 pages on open mic in one lobby (28 links), checks every link is relay to relay, survives a credential renewal (`--turn-ttl 60`) with no signal refused, and prints coturn's CPU with everyone talking. `node tools/browser_mp_test/voice_relay_check.mjs` drives the same locked-down coturn with its own client (`turnutils_uclient`): it relays to its own address only (403 for any other peer), refuses expired and forged credentials (401) and answers no STUN.

`voice.mjs --trace` keeps a voice timeline in each page (every 250 ms: each peer connection's RTP counters and sender track, the audio contexts' states, the heard level and gain, the main thread's lag; and each key, VOICE line, `replaceTrack` and harness step) and writes it as `trace_<name>.json` with the logs; `node tools/browser_mp_test/voice_trace_read.mjs <trace_listener.json> --speaker <trace_speaker.json> --from "<step>"` prints the two side by side. `voice.mjs --url <site> --local-voice` serves this checkout's `web/voice*.js` in place of the live site's, so a voice fix is checked against the live server and relay before a deploy.

`node tools/browser_mp_test/direct_path.mjs --site <web_dist> --data <folder with game.iso>` checks the page's path choice on a local server (the direct hostname answering, a closed port falling back, the proxied path) by the `via=` of the server's join diagnostics (`docs/passos/DIRECT_WEBSOCKET.md`).

`node tools/browser_mp_test/world_fell_behind.mjs` checks, the same way with one page, a world member taken out for falling behind the server clock: the page reloads once, rejoins the world with the same name and monster, and a second fall within the minute does not reload. `node tools/browser_mp_test/world_panel.mjs [--keep-shots <dir>]` checks the global world's front panel on a local `wotm_server --world` with `web/` served as the site (no game, no build needed): the Join global world button, the waiting card and its countdown, the greyed-out species, the message for a fight in progress and the kills and deaths counter. `node tools/browser_mp_test/world_match.mjs --site <built web_dist> --data <folder with game.iso and SCUS_971.97>` plays a real 2-player world match through the front panel, headless and muted: the server starts it on Tsunopolis, both games run 400 frames with no desync, and both K/D counters read the same. `--monsters 5,5` makes both players the same monster (Preytor twice: the world takes up to four of a species, each with its own stock costume), which checks the game with duplicates in one fight; `world_panel.mjs` runs its server with a 60 s countdown so that its five pages join inside it.

`node tools/browser_mp_test/account_saves.mjs [--browser chromium|chrome|firefox] [--headed] [--keep-shots <dir>]` checks the optional sign-in without the game: the accounts service with its dev identity behind `tools/serve_web.py --api`, `web/` served as the site, two muted browser profiles of one account. It signs both in, carries saves from one to the other and back by the automatic sync (page load, a hidden page, a closed page, a restore on the Saves tab), settles a conflict with "Keep the account's" and deletes the account (`docs/passos/WEB.md`, "Account").

`node tools/browser_mp_test/quit_starved.mjs --browser firefox|chromium|chrome [--hidden]` loads `web/reload.js` in a page whose `setTimeout`, `setInterval` and `requestAnimationFrame` are disabled and checks that the reload still happens (QUIT must not wait on a timer). `timer_heartbeat.mjs` prints how late `setTimeout` fires on each of several tabs under a game-like load.

`run.mjs --diag-out <file>` (not `desync.mjs` or `latency.mjs`) appends every `DIAG` line each tab sends on its lobby socket (`web/diag.js`: the join report, the periodic ones, the last
one) to the file, one per line as `<time> <player name> <line>`. It reads Playwright's WebSocket frame events, so it works on the live site,
where the server's own diagnostics files (`wotm_server --diag-dir`) are out of reach, and gives a match per player.

A live run targets https://playwotm.com/ (`--url` for another site; `--password` or `WOTM_SITE_PASSWORD` only for a site behind the password gate). Every tab downloads the game's data (57 MB), so keep live
runs short, and use your own lobbies (each run makes its own). The live server's log is out of reach, so a live run judges by the tabs'
logs only (the server-side DESYNC and "left the match" checks are local only).

## What each session checks

| session | rows |
|---|---|
| `match` | `lobby` (host, join, every tab lists every member, the code), `lobby_errors` (duplicate name, wrong and short code), `cap_refused` (N=8: the ninth join), `lobby_leave` (N<8: Leave brings back the Host/Join choice without a reload and the others see the member go), `lobby_chat` (a chat line typed in one tab reaches every tab as plain text with the sender's name; a burst is refused with a message), `lobby_ping` (every tab shows each member's ping in ms while the lobby waits), `lobby_list` (a player on the Host/Join choice sees the lobby with its owner and n/8, and Join on the row puts them in; at N=8 Join is off), `invite_link` (N<=6: Copy invite link gives `/?join=CODE`; a new profile that opens it finds the code filled in and joins after typing a name, a profile with a remembered name joins by itself, and the address loses the code), `picks` (a monster change and the owner's stage and wins reach every tab), `match_start` (every tab starts as player i of N), `inputs` (every tab sees a held button from every player in `WOTM_PADLOG`), `sync` (state hashes equal on every shared frame, no server DESYNC), `health`, `perf`, `late_join`, `leave` (a closed tab: the others go on), `refresh` (a reloaded tab: front panel, cannot rejoin mid-match), `refusal_message_stays` |
| `round` | `round_end`, `win_screen` (wins 1 and the `vencer` cheat), `rematch` (PLAY AGAIN, round 2 in sync), `quit` (QUIT returns every tab to the front panel), `rematch_lobby` (quick rematch: every page loads again and is back in its lobby by itself, the owner's button reads Rematch), `rematch_match` (Rematch starts the next match on every tab) |
| `stall` | `stall_detected`, `away_note` (hidden tab), `stall_prompt` (60 s), `keep_waiting`, `stall_recovery`, `connection_lost`, `reconnect` |
| `creations` | a created map and skin imported in every tab, picked in the lobby and played (N=2 and 4); `creations_missing`: one tab without them is refused with an explanation |
| `saves` | the Settings card's Saves tab on seeded saves, without booting the game: `saves_list`, `saves_backup` (a zip download), `saves_delete` (with its automatic backup), `saves_restore`, `saves_refused` (a zip that is not a save changes nothing) |
| `movies` | the startup movies on Single player: `movie_plays_during_boot` (the movie shows while the game's boot runs), `movie_skippable` (Esc skips each of the two), `movie_game_runs`, `movie_original` (keys do nothing), `movie_off` (no movie file requested); skipped without `data/movies/` (`tools/web_movies.py`) |
| `single` | `settings_page` (Resolution and Anti-aliasing set on the Settings page reach the game's log) and `single_player` (the front panel's Single player button boots the game) |
| `remap` | `remap_card` (a key button waits for a key and Esc cancels it), `remap_mouse` (a mouse button is taken as a key and the next click still works), `remap_conflict` (a key another button has swaps, and the card says so), `remap_file` (settings.ini has KB_LAYOUT and the KB_ lines) and `remap_game` (a key no default uses, held in a match, is the button it was given to) |
| `audio` | a 2-player match where the last player set effects and music volume to 0 on the Settings page and the first left them at 100: `audio_settings_reach_the_game` (each game logs the volumes it was given and no tab crashed), `audio_loud_is_heard` (the first player's audio output has sound in most windows), `audio_off_is_silent` (the last player's output stays at digital silence over the fight; the probe is `lib/audio.mjs`). Run with `--firefox 2` for Firefox on both |

`stall` and `creations` run only at the `--deep-n` player counts (default 2, 4, 8); `audio` runs at `--players 2`.

## How it works

- `lib/player.mjs` is one player: a context, the front panel's buttons, the page log (`window.wotmLog`, which the game's stdout and stderr
  fill), the keyboard (the game's default layout: arrows d-pad, WASD stick, Space X, E circle; it reads it as pad 1), a held network (`freezeNetwork`), a hidden tab (`hide`) and a dropped connection.
  A test-only `Module` setter adds `WOTM_PADLOG` and `WOTM_CHEATS` to the game's environment: nothing in `web/` changes.
- Sync: the game prints `[net] hash of frame N` for one in 16 of its state hashes (all 32 MB of guest RAM); every tab must print the same
  hash for a frame. On a local server `wotm_server`'s own DESYNC line is checked as well.
- Frame rate: the slope of those hash lines' frame index over time. A lockstep match runs at the slowest tab's pace, so one number
  describes all tabs. CPU: cumulative CPU time of every browser process (`SystemInfo.getProcessInfo`) over the play window; `perf` says
  when the machine itself is the limit (fps under 50 with the browser using over 75% of the cores).
- Chromium (headless shell, software GL) is the default; `--browser chrome` uses the installed Chrome with the GPU, `--headed` shows the
  windows. Both need `WOTM_LANE_AWAY=1` (Lane said they stepped away): a headless installed Chrome took Lane's focus while Lane was at
  the Mac, and a window takes the screen. `refuseUnsafeLaunch` in `lib/infra.mjs` refuses the installed Chrome and Brave (a `chrome`
  or `msedge` channel, any `executablePath`) and `headless: false` on every engine; `loadPlaywright()`, the one way the tools get
  Playwright, checks every launch with it, and so does `muted()`. Without the switch, use `--browser firefox` (the real GPU) or
  `--browser chromium` (software GL), headless. `--isolation browser` starts one browser per player. `--firefox K` makes the last K players of every lobby use Playwright's Firefox
  (a mixed lobby; needs a build with Firefox support). The lobby gets its own window height (`--lobby-height`; the card is taller than 400 px with 8
  members and scrolls) and the game its own size (`--height`).
- `PS2X_PAD` scripted pads are not used: the page address doesn't pass `PS2X_PAD` to the game (`web/pageenv.js` allowlist), and the harness drives the keyboard. In the browser build a script's seconds count from the first pad read (`g_ps2PadClock`, `native/runtime/wotm_pad.inc`), because raylib's `GetTime()` is a wall-clock time there.

## Desync matrix

`node tools/browser_mp_test/desync.mjs --cases 3,4,5,8+2,5+5 --scenarios baseline,pause,personal,pause_away,away,stall,refresh,leave,mix --reps 3`
plays full matches to the win screen (`WOTM_CHEATS=vencer`, wins 1) after a scripted trigger and compares every tab's state hashes (and
locally the server's DESYNC lines). A case `A+B` runs lobbies of A and B at the same time on one server. `--firefox K` and `--mods
jump,fast,turbo` apply to every lobby; `--target live` needs no password on the open site. `--sizes 640x480,640x360,840x360` gives each player of a lobby (by position) its own
game window, for players whose screens have different shapes; `--shots` saves every tab's screen in the fight. A problem with no state difference at a host
load over twice the cores is `OVERLOAD` (inconclusive), not a failure. Results: `results.md` and `results.json` in `--out`, with each trial's stage and
seed. In `away` and `pause_away` (and `mix`) the server takes the hidden player out if it held everyone back for over 3 s in the background
(`native/net/wotm_net_holdback.hpp`): it then leaves the win screen and the comparison of the frames after it went, and otherwise it
must reach the win screen in step like the others;
any other stop fails the trial. Run it under `caffeinate -dis` (display sleep freezes tabs),
from the tree the `web_dist` was built from. See
`docs/investigacoes/2026-11-16/desync-matrix/`.

## Input latency

`node tools/browser_mp_test/latency.mjs --players 4 --rtt 60,60,70,80 --jitter 15 --spike 4:6:150:400 --secs 120 --browser chrome --unlock-frames`
plays a local AI match with every tab behind its own `tools/net_lagproxy.py --tcp` link (round trip, jitter, and a periodic spike on
one player), taps Space in every tab every 0.35 to 1 s (`--press-ms`), and prints each player's input latency from the server's
diagnostics files (`lat_` fields, `docs/ONLINE.md` "Diagnostics"): presses, the total (press to the first present that draws it) and its
stages, the delays and pings seen. `--browser brave` runs Brave (`WOTM_BRAVE`: its binary) with Shields at their defaults. `--browser chrome` uses the GPU; the default headless Chromium draws in software, at a few frames a
second on a busy machine, which the present stage then shows. Results: `summary.json`, the diag files, `server.log` and `proxy.log` in
`--out`. The summary reader is `lib/latency.mjs` (tested in `test/latency.test.mjs`). The keys are Playwright's, sent straight to the page:
the time the system and the browser take to deliver a real key is not in the numbers.
`--http-mbps 20 --lobby-secs 30` models a slow line and a lobby that waits: each Chromium tab's downloads are limited once its page
has loaded, so a match start that waits on its disc download shows in the first windows' `disc_net_mb` and the server's `in_gap_max_ms`.

## Disc prefetch

`node tools/browser_mp_test/prefetch_probe.mjs --flow page --browser chrome --mbps 20 [--live https://playwotm.com] [--timeline]`
measures the whole-game prefetch (`web/game_prefetch.js`) in fresh browser profiles of their own (a disk HTTP cache like a real one):
a fight opened straight away (the prefetch must not slow the first load: compare with a dist without it), then a profile left on
the front panel until the page logs how its prefetch ended, and a fight after it (0 MiB from the network once it is done). `--mbps`
throttles a Chromium page's network (DevTools emulation), `--timeline` prints the disc channel per 5 s (game downloads, cache hits,
game reads started, background downloads), and each fight line counts the chunk file requests seen. `--flow fps --secs 60 --headed`
opens a fight and compares the frame times of the seconds with background downloads against those without. `--flow visits
--visits 3 --live https://playwotm.com` opens the same fight in one profile again and again: each visit's seconds to the game's
runtime start and to the fight (the seconds count from boot.js's start), and in Chromium how `wotm.wasm` came (a 200 of 0 bytes
came from a browser cache, memory or disk; Firefox's requests are not seen). `--flow probe` fetches the
whole set from the script instead, and reports the storage quota and what `persist()` answers. The local server sends the page with
`no-store`, so locally every visit downloads the wasm again; `--live` gives the real caching. Muted like every check here.

## A tab left open across a deploy (a web dist before a release)

`node tools/browser_mp_test/world_build_reload.mjs --site <web_dist> --data <runtime>/web_data [--browser firefox]` lays the dist out as
the live site is (`deploy_web.sh`): its `entry.html` at `/`, sending the browser on to the build under `b/<page id>/`. Two sites:
- the new one, whose `/` goes to the dist's build, plus a copy at `b/<old page>/` whose `version.json` names another simulation id
  (a tab left open on the last release);
- a stale one, whose `/` goes to that old build (the server moved, the site's page not yet).

A local `wotm_server --world` is pinned to the dist's id. The run checks the page's own reload for the world's build refusal (`web/builds.js` `worldBuildReload`):
- a player and a watcher on the old page come back after one reload, onto `/` and on to the new build, with the same name and choice;
- every line of the waiting card leads with "The game was updated.", also after its countdown rewrites it;
- the page's settings are untouched;
- on the stale site the page reloads once, then the refusal's own sentence stays.

It fails at once when its server or a web server does not come up, and stops them on Ctrl-C or SIGTERM. Headless and muted; run it
under heavy-run.

## Joining the world

`node tools/browser_mp_test/join_probe.mjs --browser chromium|firefox --runs N` times a first visitor's join of a local world with a
fight in progress, behind one throttled line (`--help`): each mark from the navigation to the first stream frame and the promotion,
the bytes over the line by each, and the worst frame gaps (the visitor's on the stream and on its own game, the keeping member's over
the visit). `node tools/browser_mp_test/state_at_fight_ab.mjs` runs it with `wotm_server --state-at-fight` off and on, in turn, in
Firefox and Chromium, and decides from the visits whether the flag goes on, by a rule it prints and writes to `rule.txt` before the
first run (`lib/ab_stats.mjs`, tested in `test/ab_stats.test.mjs`). It is a timing measurement: run it alone through
`heavy-run --exclusive`. It refuses to start while the Teamfight Tactics client or `gaming_mode.sh` runs, and `--dry-run` checks
the guards and what the runs need, and runs the report on made-up visits (which keep the flag off: the decision fails closed on anything that is not a whole measurement), with no browser.

## Fight screenshot (a web dist before a deploy)

`node tools/browser_mp_test/fightshot.mjs chromium|chrome|firefox|brave <page url> <png> [secs] [--log <file>]` opens an AI vs AI fight
on a served page in a headless, muted browser, waits `secs` (default 15) after it starts and saves a screenshot: a quick look that the
fight draws (not black, HUD only) and reaches its frames. Exit 1 when the fight does not start within 180 s or the page stops (its
status shows "Stopped: ...", the runtime's abort); exit 2 on bad usage.

## GPU dust check

`node tools/browser_mp_test/dustcheck.mjs firefox|chrome|brave <page url> [secs] [--log <file>] [--headed]` opens an AI vs AI fight on a served
page (`python3 tools/serve_web.py --site <dist> --data <disc folder>`) with `WOTM_GPUDUST=1 WOTM_DUSTCHECK=1` from the address and
sums the game's `[dustcheck]` lines: each GPU dust texture read back against the CPU raster of the same sprites (`docs/passos/NATIVO.md`).
Exit 1 when a texel is off by more than 2 levels or no line came (the GPU path did not run). The browser runs headless (Firefox draws on
the GPU there; a headless Chrome may use software GL); `--headed` opens a window, with `WOTM_LANE_AWAY=1` only.

## Rollback synctest

`node tools/browser_mp_test/synctest.mjs --browser chrome|firefox --back 2 [--step 2 --match 3,1,2,4,5,7,8,9,1] --minutes 30` serves a
built `web_dist` and runs one AI vs AI direct fight with `WOTM_SYNCTEST` (`docs/passos/NATIVO.md`): every fight frame goes n frames back
and is redone, and the whole state is compared with the first run. It prints the game's `[synctest]` lines (cost every 300 frames,
mismatches) and exits 1 on a mismatch; the game's log goes to `runtime/browser_synctest/`, and `python3 tools/synctest_cost.py <logs>`
turns the cost lines into a table. `--env K=V` adds game variables (`WOTM_SYNCTEST_SKIP=sound`, `WOTM_FRAMESPIN=8`). See
`docs/investigacoes/2026-11-18/rollback-synctest/`.

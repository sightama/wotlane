# A first visitor's join when the world is cold (2026-12-17)

Lane's goal is instant joins. This note looks at a visitor who arrives when the world is cold: the copy VM asleep under the budget
timer, the server idle, nobody playing. How long from opening the page to the first frame of their fight, and where does that time go?
#515 (`docs/investigacoes/2026-12-16/instant-join/README.md`) measured a warm world instead, with a fight running and its copy up.

## Setup
`node tools/browser_mp_test/join_probe.mjs --cold --world-wait 15` is the cold world on this Mac:
- The server has a copy port that no host has dialed, as the site's server has while the copy VM sleeps (`--copy-secret-file`,
  `--copy-listen`, no `--sim-exe`).
- Nobody plays.
- The countdown is the site's 15 s.

The visitor is a fresh profile on a 20 Mbit/s line with a 30 ms round trip, using a local copy of the public site (Caddy over HTTPS).
It presses Join global world as soon as the button shows. The visit is timed from the navigation to its own game starting the fight
(`[net] start: player`, mark `ownStart`).

## Where the time goes (Chromium, before)
| Mark | s | MiB over the line by then |
|---|---|---|
| Join pressed | 3.6 | 1.2 |
| wasm in | 4.9 | 4.0 |
| boot chunks in | 9.2 | 13.4 |
| MATCH (the countdown ends) | 20.2 | 30.4 |
| runtime starts | 23.7 | 38.0 |
| own fight start | 24.9 | 38.0 |

- **The copy VM is not on this path.** The first fight starts without a copy, on the server clock with the members as donors.
  The VM wakes on a fighter's first real input and connects about 20 s later. The copy then joins the running fight late, from a
  member's state (`docs/ONLINE.md`, "Starting and stopping the copy VM on demand").
- **The countdown is 16.6 s of the 25.** The page has everything it needs by about 10 s, then waits.
- **3.5 s after MATCH go to the built-in mods.** The page downloaded them only when the game started, and the bytes competed with
  the whole-game prefetch until that stopped. The shorter the countdown, the more that prefetch is still running at MATCH: with a 5 s
  countdown the gap after MATCH was 9 s.

## The change: the built-in mods download while the visitor is on the front panel
`web/boot.js` starts `downloadBuiltinMods` (`web/builtin_mods.js`) with the page. It fetches the files the copy into the mods folder
will need, and nothing when this browser already has the same mods. At the game's start, `syncMods` only writes them. The copy itself
stays at the game's start, so a tab still never changes the mods folder under another tab's running game. If the early download
fails, the copy fetches the files itself, as before. This is a page-only change: no simulation id, wire level or server change.

## Results (own fight start, seconds since the navigation; two fresh visitors each)
| Browser | Countdown | Before | After |
|---|---|---|---|
| Chromium | 15 s (the site) | 24.9, 24.9 | 22.9, 22.8 |
| Chromium | 5 s | 21.5, 21.3 | 16.2, 15.8 |
| Firefox | 15 s | 22.6, 23.4 | 19.5, 19.9 |
| Firefox | 5 s | 15.9, 15.8 | 13.3, 13.1 |

## What is left: the countdown
After this change a cold visitor waits mostly for the world's 15 s countdown. It gathers players and holds the first fighter's bots
on/off choice, and drop-in lets later players join a fight in progress. Decided with the coordinator: keep 15 s as the default and give the first
fighter a "Start now" button that ends the countdown at once (the next PR).

## Start now
The waiting card's **Start now** is shown to the countdown's starter, as the bots button is. It sends `SET start=1`, and the server
ends the countdown at once. Later players drop in. Measured with `join_probe.mjs --cold --start-now --world-wait 15`: the visitor
presses it as soon as it shows. The built-in mods change above is in all of these runs.

| Browser | Waits out the 15 s countdown | Presses Start now |
|---|---|---|
| Chromium | 22.9, 22.8 | 14.9, 15.7 (pressed at 5.2 and 6.5 s, MATCH 0.1 s later) |
| Firefox | 19.5, 19.9 | 13.1, 13.1 (pressed at 2.5 and 2.2 s) |

What is left after MATCH is the page's own downloading and booting. A visitor who presses at once reaches MATCH before the boot chunks
are in, so the game starts about 8 s after MATCH on this 20 Mbit/s line.

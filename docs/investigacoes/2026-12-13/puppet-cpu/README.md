# A puppet thin client's CPU: the game's own animation and particle code per frame (2026-12-13)

Step 1 of the game-state streaming design (`docs/investigacoes/2026-12-10/game-state-stream/README.md`, PR #445): what a thin client
would spend running the game's own animation, particle and debris code on its own RAM, the parts a puppet runs instead of receiving
palettes and particle RAM.

## How

`WOTM_ANIMPROF=1` (`native/runtime/wotm_animprof.inc`) wraps the game's functions with timers (wall time, callees included, outermost
calls only): `AnimPlayer::UpdateAnimations` (the animation players' advance, which calls the bone evaluation
`animationProcessActiveTree`, timed on its own too), `particleMove`, `Debris::update` and `RigidDebris::update`; natively also `hier`
(the draw traversal) and `TheGame::Update` for scale. The whole game runs (an AI-only fight); the timed parts are what a puppet would
run, for every monster (a puppet with an area of interest runs fewer). `tools/puppet_cost.sh`: Central, 30 Hz, `WOTM_SEED=7`, 8 and
16 monsters (16: `WOTM_PLAYERS=16`), natively (`tools/headless_cost.sh`, unpaced) and in Chrome, Firefox, WebKit and Chrome's phone
profile (`drawbench.mjs --show animprof`: headless, muted, two rounds of 30 s), on the M1 Max in an exclusive heavy-run slot.

In the browser build only the parts are timed: `hier` and `TheGame::Update` wait for the next frame inside them, which a host
function around them cannot do there (the first browser run with them wrapped never reached the fight).

## Per game frame (30 Hz)

Animation is the advance, the bone evaluation included in it. Medians of the 300-frame windows natively (windows that held a stage
load, about 3 s each, left out by the median); the two browser rounds agreed within 2%.

| | 8 monsters: animation | particles | debris | in all | 16 monsters: animation | particles | debris | in all |
|---|---|---|---|---|---|---|---|---|
| native | 0.58 ms | 0.09 | 0.00 | 0.7 ms | 0.86 ms | 0.11 | 0.01 | 1.0 ms |
| Chrome | 1.33 | 0.29 | 0.02 | 1.6 | 1.36 | 0.10 | 0.00 | 1.5 |
| Firefox | 1.59 | 0.43 | 0.03 | 2.1 | 1.94 | 0.16 | 0.00 | 2.1 |
| WebKit | 1.19 | 0.67 | 0.02 | 1.9 | 1.33 | 0.17 | 0.00 | 1.5 |

Natively these parts are about 9% of the whole game's frame (7.9 ms of CPU a frame at 8 monsters, 10.7 at 16, by
`headless_cost.sh`). The game evaluates 126 skinned objects a frame at 8 monsters and 169 at 16 (the stage's animated objects
included), so animation grows slower than the monster count.

**The phone profile does not measure a phone here:** Chrome's CPU throttle slows the page's main thread, not the game's thread
(a known limit of the CDP emulation), so its numbers equal Chrome's (1.26 and 1.37 ms of animation). The
page's own main-thread work under the throttle was 7.5 ms a frame at 8 monsters and 13.4 at 16 (4 views). A phone core runs this wasm
some times slower than an M1 Max core; at 3 to 5 times slower the puppet's parts would take about 5 to 10 ms of a 33 ms frame at 16
monsters with every monster animated, and less with the area of interest. A real phone measurement (the page on a phone with
`WOTM_ANIMPROF=1`) is still to do.

## Does the plan hold

Yes, for steps 2 and 3. Running the game's own animation and particle code for every monster costs 1.5 to 2.1 ms a frame in the three
browsers on this Mac at 16 monsters, about 5% of a 30 Hz frame, and grows slowly with the monster count. That is small next to what the
page already spends on its main thread (drawbench's work per frame: Chrome 1.8 ms at 8 monsters and 5.4 at 16 with 4 views, Firefox
2.8 and 8.6, WebKit 3.6 and 9.9), so a puppet that animates and runs particles itself is affordable, and
the plan's order stands: animation state in place of palettes first (step 2), then particle events (step 3). Two things to settle in
those steps: the cost on a real phone, and whether the puppet must also run parts of the traversal (`hier`, 0.75 ms native at 8
monsters, 1.3 at 16) or `Scene::collect` covers them from the transforms it gets.

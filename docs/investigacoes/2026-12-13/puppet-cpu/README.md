# A puppet thin client's CPU: the game's own animation and particle code per frame (2026-12-13)

Step 1 of the game-state streaming design (`docs/investigacoes/2026-12-10/game-state-stream/README.md`, PR #445): what a thin client
would spend running the game's own animation, particle and debris code on its own RAM, the parts a puppet runs instead of receiving
palettes and particle RAM.

## How

`WOTM_ANIMPROF=1` (`native/runtime/wotm_animprof.inc`) wraps the game's functions with timers (wall time, callees included, outermost
calls only): `AnimPlayer::UpdateAnimations` (the animation players' advance, the curve and blend evaluation `animationProcessActiveTree`
included; `WOTM_ANIMPROF=2` times that evaluation on its own too, a few hundred calls a frame whose timers then add to the advance),
`particleMove`, `Debris::update` and `RigidDebris::update`; natively also `hier` (the draw traversal, where the bone palettes are
built) and `TheGame::Update`. The whole game runs (an AI-only fight); the timed parts are what a puppet would run, for every monster
(a puppet with an area of interest runs fewer). The counts start over after a second without a fight frame, so a report holds fight
frames only. A call that leaves its function before returning (`ctx->pc` not the caller's `ra`: a guest thread switch) is counted with
the time it had and named in the report, which then reads as a lower bound for that part.

`tools/puppet_cost.sh`: Central, 30 Hz, `WOTM_SEED=7`, 8 and 16 monsters (16: `WOTM_PLAYERS=16`), natively (`tools/headless_cost.sh`,
unpaced, 90 s) and in Chrome, Firefox, WebKit and Chrome's phone profile (`drawbench.mjs --show animprof`: headless, muted, two rounds
of 30 s), on the M1 Max in an exclusive heavy-run slot. Every [animprof] line of every round goes into the summary; the numbers below
are their medians.

In the browser build only the parts are timed: `hier` and `TheGame::Update` wait for the next frame inside them, which a host
function around them cannot do there (the first browser run with them wrapped never reached the fight).

## Per game frame (30 Hz)

| | 8 monsters: animation | particles | debris | in all | 16 monsters: animation | particles | debris | in all |
|---|---|---|---|---|---|---|---|---|
| native | 0.58 ms | 0.08 | 0.00 | 0.66 ms | 0.83 ms | 0.09 | 0.01 | 0.93 ms |
| Chrome | 1.12 | 0.29 | 0.03 | 1.45 | 1.27 | 0.18 | 0.02 | 1.46 |
| Firefox | 1.39 | 0.43 | 0.06 | 1.88 | 1.78 | 0.39 | 0.03 | 2.20 |
| WebKit | 1.04 | 0.67 | 0.03 | 1.74 | 1.27 | 0.38 | 0.02 | 1.67 |

The advance left before returning on 0.01% to 0.02% of its calls, so its numbers are whole. With the evaluation's own timers inside
it (the first measurement) the browsers' advance read about 15% higher (Chrome 1.33 ms at 8 monsters, now 1.12); natively the
difference is within the noise. The game evaluates 134 skinned objects a frame at 8 monsters and 181 at 16 (the stage's animated
objects included), so animation grows slower than the monster count. Natively these parts are about 9% of the whole game's frame
(7.9 ms of CPU a frame at 8 monsters, 10.7 at 16, by `headless_cost.sh`).

**The bone palettes are not in these numbers.** The game builds them in the draw traversal (`hier`'s skeleton nodes), which a puppet
would also run. `hier` cannot be timed whole: it leaves before returning on about half its calls (49% at 8 monsters, 50% at 16),
natively as in the browser, so the native 0.87 ms at 8 monsters and 0.75 ms at 16 is a lower bound for the whole traversal (palettes,
culling and the draw lists), and the browser build cannot time it at all. With the browsers' advance 1.5 to 2.1 times the native one,
a puppet that also ran the traversal would spend at least about 1.1 to 1.8 ms more a frame in the browsers, so about 3 to 4 ms at 16
monsters. Step 2 does not build that puppet (it sends the palettes smaller, `docs/investigacoes/2026-12-10/game-state-stream/README.md`
section 8), so this bounds the later option, not step 2.

**The phone profile does not measure a phone here:** Chrome's CPU throttle slows the page's main thread, not the game's thread
(a known limit of the CDP emulation), so its numbers equal Chrome's (1.40 and 1.46 ms in all). The page's own main-thread work under
the throttle was 7.9 ms a frame at 8 monsters and 15.7 at 16 (4 views). A phone core runs this wasm some times slower than an M1 Max
core; at 3 to 5 times slower the puppet's parts would take about 5 to 10 ms of a 33 ms frame at 16 monsters with every monster
animated (more with the traversal), and less with the area of interest. A real phone measurement (the page on a phone with
`WOTM_ANIMPROF=1`) is still to do.

## Does the plan hold

For the animation and particle code itself, yes: 1.5 to 2.2 ms a frame in the three browsers on this Mac at 16 monsters, about 5% of a
30 Hz frame, growing slowly with the monster count, small next to what the page already spends on its main thread (drawbench's work
per frame: Chrome 1.8 ms at 8 monsters and 5.5 at 16 with 4 views, Firefox 2.8 and 8.5 per redraw, WebKit 3.7 and 12 per redraw). Two
things move the step 2 decision: a puppet would also run the traversal that builds the palettes (at least 1 to 2 ms more), and the
animation state is a pointer-linked tree, not a small state to stream (the design note's section 8). Step 2 is therefore the palettes
sent smaller, with no puppet; the costs above bound the puppet as the later option. The cost on a real phone is still to measure.

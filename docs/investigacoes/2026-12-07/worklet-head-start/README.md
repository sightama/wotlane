# Online sound after a long game frame: the worklet's head start learns (2026-12-07)

Leftover of `docs/investigacoes/2026-12-03/sound-state/README.md`: online, the game thread mixes the sound one game frame at a time (the
engine's state is the game's, so the sound cannot be mixed ahead of the game or anywhere else), so the sound can only be as far ahead of the
worklet as the game is. The worklet started playing after 21 ms and a game frame longer than what was queued ran it dry: a dropout.

## Why not the other options

- Mixing ahead on the engine's output thread (what fixed the offline case) would run the sound's state ahead of the game's frames and
  break what the game reads back (`isPlaying`, the tick count). A larger ring changes nothing: the ring was never the limit, the game's
  frames are.
- A fixed longer head start puts the delay on every online sound all the time (an online match's sound is already one game frame behind).

## What changed (`web/snd_worklet.js`, no wasm change)

- Each time the ring runs dry the head start doubles, up to 7 times what it started with (21 ms to 150 ms online, offline the ring's half),
  and after 5 s without running dry it steps back down by a quarter. The first long frame is a dropout; the next ones, while the head
  start is long enough, are not. After a long frame the game catches up unpaced (`clockBehind` in `wotm_sync.inc`), which refills the
  cushion.
- A catch-up burst leaves the queue longer than the head start for good (the sound stays that much behind the picture): when the queue
  stayed more than two frames over the head start for a whole second, the excess is skipped (counted as an overrun).
- The stale-ring skip (a hidden tab) now fires only when the audio thread was not running (`currentFrame` jumped by more than 0.5 s). In the
  first A/B the old rule skipped up to 250 ms of sound during live play after a catch-up burst (2 to 14 times in 40 s).

## Proof

- `web/snd_worklet.test.mjs` simulates the game: 800 frames per 16.7 ms, a 90 ms stall every 2 s, catching up unpaced after. The first stalls
  run the ring dry (at most three: 21, 43, 85 ms of head start), from the fourth on none does; the limit holds under 600 ms stalls; after
  60 quiet seconds the head start is back to 21 ms; a burst is trimmed back near the head start within seconds; a burst while running is
  played, not skipped.
- Browser, headless Chrome muted, fixed step 60 Hz (an online match's path), interleaved A B, 3 runs of 40 s, the build with the old
  `snd_worklet.js` against the same build with the new one (`tools/browser_mp_test/audio_glitches.mjs --fixed`):

| | before | after |
|---|---|---|
| main thread blocked 90 ms every 2 s (game frames over 100 ms: 20, 2, 14 and 20, 3, 3) | 1, 2, 2 = 5 dropouts | 1, 1, 1 = 3 |
| nothing blocked | 2, 2, 2 = 6 | 1, 1, 1 = 3 |

The differences are small and the runs share the Mac with other builds, so this is consistent with the unit test, not a measurement of the
size of the effect: about one dropout per run is at the start of the match in both builds, and the long game frames are few. An earlier
version of this change, without the trim and the awake test, showed the queue growing to 341 ms in two runs (the sound would have stayed
late); the final version's queue never went past 55 ms.

## After review

- The trim counted what the offline output thread keeps queued on purpose (4800 frames) as excess, so it fired about every second offline
  (9 overruns in 10 s, a click each). The page now tells the worklet how much the writer keeps queued (`ahead`: 4800 offline, 0 online), and
  the trim leaves that alone. `snd_worklet.test.mjs` has an offline pump test (10 s, 0 overruns), red before. Browser, headless Chrome muted,
  free-running (offline), the build before against the build after, 2 runs of 30 s each: 0 dropouts and 0 overruns in all four. Fixed step with
  a 90 ms stall every 2 s: 2 dropouts before, 1 after, 0 overruns.
- A suspended AudioContext stops `currentFrame`, so after a resume the gap test could not see that up to 341 ms queued meanwhile was stale.
  The page posts `resumed` from `ctx.onstatechange` when the context runs again, and the worklet treats it as the asleep signal, once
  (`a context that was suspended and resumed ...` test, red before).

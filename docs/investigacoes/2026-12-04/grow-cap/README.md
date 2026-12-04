# Grow: how big a monster can get before the stages stop working

Question: can `kGrowMaxSizeMilli` (`native/net/wotm_modifiers.hpp`, 1500) go up? Two failure modes were measured: a bigger monster
jamming in the buildings (stuck), and a bigger monster no longer able to climb.

## Method
`tools/grow_stuck.sh --stage <n> --seed <s>` (hidden, muted, `WOTM_FIXEDSTEP=1`): 4 AI monsters (`WOTM_MATCH=3,<stage>,1,2,5`, all on
the AI), 90 game seconds, the `grow` modifier with `WOTM_GROW_MILLI` forcing every monster to one size, `WOTM_POSLOG=30`.
`tools/grow_stuck.py` reads the log:
- stuck windows: a living monster within 50 units of one spot for 5 s;
- climbs: each `[climb]` line (`StateClimb::transitionInto`) and how high the monster gets in the next 10 s;
- climb checks: each answer of `StateClimb::transitionOK` and `StateClimb::transitionFeasible` (`[climbtry]` lines; `ok` is asked
  every frame and answers 1 exactly when a climb starts, `feasible` is the gate the navigator asks when it wants to climb).
Stages 4 (Metro City) and 7 (Baytown), seeds 7, 8, 9; stage 9 (Tsunopolis) seed 7 from the earlier pass. Logs:
`<runtime>/grow_stuck/stage<n>_seed<s>_<size>.log` (disposable). The climb checks exist only in the runs made after the hook was
added (stage 4 seed 7 at 1.0x, 2.0x, 2.5x, 3.0x; stage 7 seeds 8 and 9, and seed 7 at 2.5x and 3.0x).

## Results
Stuck windows (sum over the 4 monsters) / climbs started / highest gain / feasible checks allowed of asked:

| stage, seed | 1.0x | 1.5x | 2.0x | 2.5x | 3.0x |
|---|---|---|---|---|---|
| 4, 7 | 0 / 9 / 477 / 17 of 218 | 0 / 2 / 492 | 0 / 5 / 609 / 8 of 107 | 0 / 0 / - / 0 of 86 | 0 / 0 / - / 0 of 81 |
| 4, 8 | 1 / 9 / 798 | 0 / 3 / 479 | 1 / 3 / 600 | | 1 / 0 / - |
| 4, 9 | 2 / 6 / 663 | 0 / 4 / 819 | 0 / 1 / 210 | | 0 / 0 / - |
| 7, 7 | 1 / 15 / 532 | 1 / 9 / 536 | 1 / 5 / 235 | 0 / 0 / - / 0 of 264 | 0 / 0 / - / 0 of 85 |
| 7, 8 | 0 / 2 / 463 / 4 of 163 | 0 / 4 / 608 / 8 of 189 | 1 / 3 / 702 / 6 of 165 | | 0 / 0 / - / 0 of 348 |
| 7, 9 | 0 / 8 / 505 / 15 of 198 | 0 / 5 / 455 / 10 of 160 | 0 / 1 / 117 / 2 of 45 | | 0 / 0 / - / 0 of 96 |
| 9, 7 | 0 | 1 | 1 | | 1 |

## What the numbers say
- **Stuck is not size-linked.** 0 to 2 windows per run at every size, in a different monster each time; the same spread at 1.0x as at 3.0x.
  World collision radii are constants that Grow does not scale, so a bigger monster cannot jam harder against a building.
- **Climbing stops between 2.0x and 2.5x.** At 1.0x to 2.0x the navigator's climb requests pass `transitionFeasible` some of the time
  (1.0x: 17 of 218, 4 of 163, 15 of 198; 2.0x: 8 of 107, 6 of 165, 2 of 45) and the climbs that start gain 117 to 819 units. At 2.5x and
  3.0x every request is refused (0 of 86, 264, 81, 85, 348, 96 on both stages): no climb starts in any of the 9 runs at those sizes. The
  refusals come from the game's own check, not from the AI giving up: the navigator keeps asking at the same rate.
- **2.0x already climbs less.** Fewer climbs start (1 to 5 per run against 2 to 15 at 1.0x) and the gate passes a smaller share of
  requests (stage 7 seed 9: 2 of 45 against 15 of 198). What is scaled is the climb's half width and the body probe's reach
  (`wotm_world.inc`, the getters of #272), so the probe that `transitionFeasible` runs reaches past or inside the wall more often.

## Proposal
Keep `kGrowMaxSizeMilli` at 1500. 2.5x and above is out: the monster can no longer climb anything. 2.0x is the only candidate above
1.5x and it climbs on fewer tries; raising to it needs a human climb check (the pad script `PS2X_PAD` has no R3, the game's climb
button, so the check is by hand: hold R3 facing a building at 2.0x on stages 4, 7 and 9) and a look at which probe in
`transitionFeasible` fails at 2.5x. Until then 1.5x stands.

## Open
- Why `transitionFeasible` refuses at 2.5x: the asm (`asm/nonmatchings/.../transitionFeasible__10StateClimb.s`, 0xFC bytes) is not
  in this worktree; read it against the scaled getters to see whether unscaling one probe would let bigger monsters climb.
- The comment above `kGrowMaxSizeMilli` still says hit volumes keep the normal size; #272 made them follow the size.

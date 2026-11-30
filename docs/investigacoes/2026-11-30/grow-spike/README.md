# Kill growth spike (S1): can a monster grow with each kill? (2026-11-30)

Spike S1 of the global world design (`../global-world/README.md`, section 3.8). Lane's idea: every kill makes your monster slightly
bigger, 10 kills is big and powerful. Code references are to `origin/wip/browser` at `8151e592`. The prototype is on the branch
`sightama/grow-spike-proto` (commit `fe6d08c9`, 89 lines in `native/runtime/wotm_growspike.inc` plus 2 lines in `wotm_overrides.cpp`). It is
throwaway, off unless `WOTM_GROWSPIKE` is set, and not merged.

## Verdict

- **Drawn size: yes, and it is a small change.** `_cs` (the monster's instance, `Monster::m_cs`) has `scaleMe` (+0xF) and `scale`
  (+0x80, a vector). Setting `scaleMe = 1` and `scale = (s, s, s)` scales the whole skeleton and model. The native scene already honors
  it (`drawCs` in `native/wotm_native.hpp`) and so does the retail hierarchy traversal (`hierTraceCsList`). No other visual scale field
  exists; this is the one.
- **Deterministic: yes, shown.** The size is written from guest state only (fixed factor, or `1 + k * m_winsThisGame`), on entry to
  `Monster::update`, every frame. Two runs of the same fight, the second with random slow frames, gave identical per-frame state hashes
  for 1.5x, 2.0x (with body dimensions and damage scaling on) and kill-driven growth.
- **Physically consistent: not shown, and likely incomplete.** This spike did not measure collision with buildings, climbing, grabs or
  throws. Static reading says the cs scale does not reach them (see Risks). Treat size above about 1.5x as unproven.
- **Power-only growth is the safe fallback and is cheap** (damage dealt, health, speed; see below). Recommended: ship growth as power plus
  a modest drawn size, not a physical size.

## Where monster size lives

| What | Where | Scaled by the cs scale? |
|---|---|---|
| Drawn model and skeleton | `_cs::scale` and `scaleMe` on `Monster::m_cs` | Yes (this is the knob) |
| Collision damage | `m_collisionBase`, `m_collisionScale` (`Monster::getCollisionDamage`) | No, it is damage, not size |
| Body dimensions | `m_bodyHeight` (0xB4), `m_heightAboveCOG` (0xB8), `m_rearOffset` (0xC0), `m_width` (0xC4); `m_dynamics.m_cogOffset` (0, 0, 15) | No. Plain floats; the spike scaled them in `WOTM_GROWSPIKE_SIM=1` |
| Climb probes | `StateClimb::init` copies `m_width / 2`; probe reach is the constant 80, probe radius 1 (`src/game/MovementStates.cpp`, around lines 790 and 1180) | No. Probes are rotated by the cs matrix (rotation only) and translated; scale is not applied |
| World collision | `hdSphereTest`, `hdBundledSphereTest` with constant radii (`src/common/hdSphere.cpp`) | No |
| Camera framing | Per-monster camera table in the Monster (distances, `wotm_custom.inc` `camTable` scales it for custom monsters); the orbit camera reads the POV offset from it (`wotm_orbit.inc`) | No. Camera distance is guest state, so scaling the table is a simulation change, deterministic if derived from guest state |
| Shadow | `m_shadow` (a separate cs) | No |

## What the prototype did

`WOTM_GROWSPIKE=<s>` or `kills:<k>`, `WOTM_GROWSPIKE_SLOT=<n>`, `WOTM_GROWSPIKE_SIM=1` (body dimensions x s), `WOTM_GROWSPIKE_POWER=1`
(damage dealt x s, via the `Monster::takeDamage` attacker argument). Runs were muted, hidden (`WOTM_BACKGROUND=2`), offline, AI opponent,
`WOTM_FIXEDSTEP=1`, seed 1234.

### State hash check (`tools/determinism_check.py --secs 50`)

| Setting | Result |
|---|---|
| `WOTM_GROWSPIKE=2.0`, SIM, POWER | PASSED, identical for 741 frames (A has 2853) |
| `WOTM_GROWSPIKE=1.5`, SIM, POWER | PASSED, identical for 937 frames (A has 2391) |
| `WOTM_GROWSPIKE=kills:0.1`, SIM, POWER | PASSED, identical for 941 frames (A has 1657) |
| flag off | PASSED, identical for 1115 frames; differs from every grown run at frame 0 in 2 blocks of 128 KB (`tools/statediff.py`), so the size really is in the hashed state |

Run B is the slow-frame run, so it compares fewer frames than A; the compared prefix is identical. The kill-driven run did not reach
a kill in 50 seconds, so the `m_winsThisGame` path was hashed but never changed the size.

### Screenshots (hidden window, `WOTM_SHOTS`, 27 s after start)

`grow_1.0x.jpg`, `grow_1.5x.jpg`, `grow_2.0x.jpg` in this folder. The 2.0x monster fills the frame and its tail is already against the
camera; the camera does not scale. The fights are AI driven, so the monsters stand in different places in each image: use them as proof
that the size changes, not as a measured comparison.

## Risks (not tested unless stated)

1. **Hit volumes and probes do not scale.** Punch reach, grab distance, climb probes and body collision use constants and the cs matrix
   without scale, so a 2x monster looks twice as big but hits and climbs like a 1x one. Buildings (climb height, crush, walking through a
   street) are the likely visible failure. Not measured.
2. **Camera.** The 2.0x shot shows the camera inside the monster. Scaling the camera table by the same factor fixes the framing; it is
   simulation state and has to be a function of guest state.
3. **Rollback.** The spike keeps the original body dimensions in host memory (`g_base`). Rollback restores guest RAM only, so a
   restore, a late joiner or a rematch at the same address can compound the scale or keep the wrong base. A real version must derive the
   base from guest memory (for example from the loaded monster data, or unused `Monster` padding) or avoid touching the base dimensions.
   The drawn scale alone has no such problem: it is rewritten from `m_winsThisGame` each frame. Found by a Claude review of the diff;
   Neon was out of quota (resets about 3.5 hours after this run), so the cross-model rule fell back to a fresh Claude reviewer.
4. **Uniform scale only.** The traversal reads only `scale.x` (`1 / scale.x` into a scratchpad cell, `hierTraceCsList`), so non-uniform
   scales are not safe.
5. **Settings must match on every peer.** The spike reads the environment; production would carry the factor in the modifier bits and the
   config hash like Super Jump and Fast.
6. **Not checked:** kill credit for the pad-driven slots 5 to 8 and for sourceless damage, the in-game effect of the damage scaling
   (hooked and hashed but the damage numbers were not logged), the rollback synctest with growth on, and the browser build.
   `m_damageModifier` (0x69A8) is the block damage scale, not damage dealt, so it is not a growth knob.

## Recommended approach

Ship **Grow** as power first and a capped drawn size second:

1. Per kill streak k (reset on death, counter in guest memory): damage dealt x (1 + 0.08 k), as the design already lists. Hook is the
   `takeDamage` attacker argument (the spike's version is 5 lines); sourceless damage needs the fallback of reading `m_killer`.
2. Drawn size 1 + 0.05 k, capped at 1.5x, via `_cs` scale, written on entry to `Monster::update` from guest state (about 25 lines).
3. Scale the monster's camera table by the same factor from guest state (about 40 lines, borrow `camTable` from `wotm_custom.inc`).
4. Leave `m_width`, `m_bodyHeight` and the probes alone until a gameplay test (a 1.5x monster against buildings, climb and grab) says
   which constants need scaling. If it does, that is a second spike of about 150 lines, driven by the same size function.

Effort for the real thing on top of the modifier plumbing already counted in the design (300 lines for Grow): about 150 lines of hook
code, 150 lines of tests (hash identity off versus today, two-client identity with growth on through kills and respawns). The 2.0x and
physical-size path is not recommended without the second spike.

# Limitation 2.4, part 2: wotm_live.inc's drawing leaves the simulation id

## Claim check
No issue, open PR or recent branch by anyone else touches `tools/build_id.py` or `wotm_live.inc`'s layout (checked 2026-12-05 with
`gh pr list`, `gh issue list` and the remote branches; the earlier sim-id branches, #258 and #260, are merged). Based on
`origin/wip/browser` at 7f32e080.

## Problem
`native/runtime/wotm_live.inc` (2861 lines) counts as simulation, and most of it only draws: every render tweak there moved the
simulation id and made every player reload (#288 changed the `[chase]` log and the building query timing, #293 the enemy bars' shift;
both changed only drawing). Of its last 60 commits, 115 hunks were in `wotmDrawNative` alone.

## Change
- `split_live.py` (kept here to show exactly what moved) cut these line ranges of 7f32e080 into presentation files, each included by
  `wotm_live.inc` at the place the code was:
  - `wotm_bootscreen.inc` (lines 138-281): the boot trace and the overlay scale.
  - `wotm_window.inc` (328-742): crash report, the present's `State`, frame size and aspect, present rate, monitor, fullscreen.
  - `wotm_framecapture.inc` (789-1798 without the three pieces below): HUD, text and fade hooks, the chase camera of players 5..8,
    the scene and frame capture (`wotmCollectFrame`), the damage numbers.
  - `wotm_present.inc` (1815-2816): `wotmDrawNative` and `wotmFlareCapture`.
- Kept in `wotm_live.inc` (they change the game, or write state the simulation reads): the FMV and VU0 hooks, the `Capture` hand-off
  (in the browser it adds to `g_wotmVblankSlewUs`, which the runtime's vblank clock reads), `wotmFontSetTexId` (sets
  `wotm_training::g_fontTex0`), `wotmCaptureFrame`'s first line (`wotmMainMenuLogoFrame` writes guest RAM; the rest of the capture is
  `wotmCollectFrame`) and the debug menu's keys (`wotmDebugMenuKeys` writes the cheats; the present draws the menu from what it returns) and the confirm button's
  name (`wotmPublishConfirmLabel`: `wotm_save.inc` writes it into the game's save-screen text).
- `tools/build_id.py`: the four files under `PRESENTATION`.
- `tools/test_build_id.py`:
  - the presentation write check (`game_state_write`, with its own test) reads `const uint8_t *rdram` as a read; it fails on a writable
    `uint8_t *rdram` (any spacing), any `const_cast`, a C cast of `rdram` to a pointer, an index store or `++`/`--` into `rdram`,
    `wotm::guestmem` writers, and a write (atomic `store`/`fetch_*`/`exchange`/`compare_exchange_*`, `=`, compound assignment,
    `++`/`--`) to a `g_` global that a simulation file or runtime patch mentions. An assignment to a global a presentation file defines
    (its own, even when a simulation file has one of the same name in its namespace) passes; an atomic write is checked by name alone.
    Comments are stripped, string literals kept.
  - `test_the_live_layer_keeps_only_simulation_code` fails when `wotm_live.inc` makes a drawing or window call (raylib `Draw*`, `Begin*Mode`,
    `rl*`, `SetWindow*`...): drawing code goes in a presentation file;
  - `test_a_change_in_the_live_presentation_files_leaves_the_simulation_id`.
- A second commit only updates comments and reference docs that named `wotm_live.inc` for code that moved.

## Evidence

### The move is a move (`preprocessed.diff`)
`preprocess_tu.sh` preprocesses the translation unit that compiles `wotm_live.inc` (`ps2_runtime.cpp`, wotm target, macOS build_dev)
without line markers. Base vs this branch differ only in: the namespace closed and reopened around `Capture` (twice), `wotmFontSetTexId`
and the `wotmMainMenuLogoFrame` declaration placed after the capture code, `wotmCaptureFrame` split into the logo write plus
`wotmCollectFrame`, and the debug menu's key block moved into `wotmDebugMenuKeys`, the confirm button's name moved into `wotmPublishConfirmLabel`, plus two
`__FILE__` paths (the base was built in another folder). Everything else is the same text in the same order.

### Simulation ids (`ids.txt`, this Mac's runtime: PS2Recomp 2c5fbb9 + patches, same recomp)
| tree | simulation id | full id |
| --- | --- | --- |
| base 7f32e080 | wl-e82eba4938a1dd12 | wl-e49d28422c61c33b |
| branch head (128f7e9e) | wl-12080d04a77bf19f | wl-b0b8a8b16f00f145 |
| base + a #288/#293-like tweak (a `[chase]` log word, the bar shift order) | wl-fbfc644549d28896 (moved) | wl-40f2769c225db852 |
| branch + the same tweak in `wotm_framecapture.inc` | wl-12080d04a77bf19f (kept) | wl-6f673f8a2beb546d |

The simulation id changes once with this PR, and cannot not: it hashes the text of every simulation file, and `wotm_live.inc` loses
2500 lines (the move), plus the comment-only edits in simulation files (second commit) and the confirm-label function (review). That one change is the file move itself: the
simulation's code is the same (preprocessed diff above, and the state hashes below), so after this PR's deploy the next render tweak
keeps the id.

### The simulation is the same (`statehash.txt`)
The same fixed-step AI vs AI fight (`tools/drawcheck.sh`: WOTM_SEED=7, WOTM_MATCH=3,1,1, hidden window, muted, `WOTM_STATEHASH`) on the
base build and the branch build: the per-frame hash of the game's 32 MB is identical on every frame both runs reached
(`tools/statediff.py`: 3458 and 3333 frames in two pairs of runs before the review fix, 3425 frames against the final build).

### The drawing is the same (`replay_images.txt`, `snapcmp.sh`, `natcmp.py`)
Timed screenshots (`WOTM_SHOTS`) cannot be paired: they fire on the window clock, and the frame on screen at that moment differs between
two runs (the logged g_frame is RAM's, not the drawn frame's; only 7 of 61 and 9 of 239 branch shots matched any base image pixel for pixel;
base against base was not run). So the comparison is frame-exact instead: the branch's test build recorded 8
fight frames to a `.vu1snap` (`WOTM_VU1CHECK=4`, `WOTM_VU1CHECK_SNAP`), and both builds replayed them headless (`ps2EntryRunner --vu1cmp`,
which collects and draws each frame natively from the saved RAM through the moved capture and present code). All 8 native images
(640x448) are identical pixel for pixel; the `[vu1check]` lines differ only in the measured collection time (ms).

### Tests
- `python3 tools/test_build_id.py`: 24 tests OK (red first: the two split tests failed before the files existed and were filed).
- `sh tools/test_native.sh`: 0 failures. `sh tools/build_runtime.sh`: builds, no warning in the moved files; the build prints
  `build wl-12080d04a77bf19f`.
- `sh tools/synctest.sh --seconds 120` (native): 6300 checks, 0 mismatches (before and after the review fix).
- `sh tools/build_web.sh` and `sh tools/test_web.sh`: built; 800 tests pass, page id PASSED (before and after the review fix).
- `node tools/browser_mp_test/synctest.mjs --browser chrome --minutes 3` (real Chrome, muted): 8700 checks, then 9600 after the review fix, 0 mismatches.

## Review (Neon high, cross-family)
Three findings taken: the first version of the write check let through what the old one caught (`uint8_t* rdram`, C casts, `const_cast`
to other types, guestmem writers, plain assignments and compare_exchange to simulation-read globals), and stripped `//` inside string
literals; all fixed with a test per bypass. The tightened check then caught a real case: the present set `wotm::mouse::g_confirmLabel`,
which `wotm_save.inc` writes into the game's text, so that computation went back to `wotm_live.inc` (`wotmPublishConfirmLabel`). Not
taken: moving `wotmFontSetTexId` out (it sets `wotm_training::g_fontTex0`, which `wotm_trainview.inc`, a simulation file, reads).

## Not done
`Capture` (its browser vblank slew) stays simulation: `g_wotmVblankSlewUs` is read by the runtime patch, so the write check refuses it in
a presentation file. The `build_id.py` comment already calls the slew wall-clock pacing only; moving it out would need the check to
accept that one global by name, a call for the owner.

# Which of six files may leave the simulation id

Test for leaving: the file never writes guest state or anything the state hash or snapshot covers, shown by reading its writes and
by an A/B run with the file's effect toggled.

| file | verdict | evidence |
| --- | --- | --- |
| `wotm_saveicon.hpp` | moved to `PRESENTATION` | No `rdram`, `ctx`, `registerFunction` or `g_wotm*` write (the pattern check in `test_presentation_files_do_not_write_game_state` passes). It only reads `g_wotmSaveCount` and the disc's ICON.ICO and draws in the window (`wotm_scene.inc` calls `presenter().present`). `tools/determinism_check.py --match 3,1,1 --players 2 --secs 60 --env-b WOTM_SAVEICON_TEST=1` (run B forces the icon every 3 s): "PASSED identical state on every compared frame", 1538 compared frames (`determinism_saveicon.txt`). Run B's log shows `[wotm] save icon: ICON.ICO from the disc, 1158 vertices` (`load()`, `wotm_saveicon.hpp:187`) and run A's has no such line, so the forced icon loaded and drew. B compared 1538 frames against A's 3233 because B is the slow-frame run (up to 40 ms of delay per frame) and both last 60 s; the tool compares the frames both reached. |
| `wotm_savepics.hpp` | stays | Writes nothing to guest state, but no run here exercises it: its users are the save modal (`wotm_save.inc`), the 3 and 4 player selection (`wotm_padsel.inc`), the stage selection (`wotm_levelsel.inc`) and the creator, all menu code that sets what the match starts with, and none opens in an AI-vs-AI direct fight. Without a toggled run it cannot be proven. |
| `wotm_hudedge.hpp` | stays | `isWinsText` is called by `skipWins` (`wotm_training.inc`), which sets `ctx->pc = ra` to skip a guest function: it decides what the game executes. |
| `wotm_netstatus.h` | stays | `g_active` gates the keys that change the game online, and `wotm_sync.inc` writes it. |
| `wotm_personalpause.hpp` | stays | Decides what input this PC sends to the lockstep (neutral input, or one Start), so it is simulation input. |
| `wotm_fmv.hpp` | stays | Its hooks replace game functions and write `movieRequested`, `movieIsPlaying` and `movieIsCompletelyFinished` in guest RAM. |

## Effect on ids
`python tools/build_id.py` on the tree before and after (fixed PS2Recomp commit): simulation id wl-aaed3b7afed87efc to
wl-3e2ef0a3bf05fc16 once, because the file leaves the hash; the full id is unchanged (wl-8bef6159494d5307). After the change a
`wotm_saveicon.hpp` edit no longer moves the simulation id. Players on the build before this PR and on the one after do not share
a lobby (one-time fork), so it should land with a build everyone updates to anyway.

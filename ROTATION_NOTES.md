# World work: state and exact next steps (written at the Fable handoff, 2026-12-04)

Worktree: /Users/vulcan/orca/workspaces/wotlane/wotlane-global-world-build (the runtime and builds live here). Rules that apply: headless and muted only
(native runs with WOTM_BACKGROUND=2) unless the coordinator says Lane is away; every heavy job through `heavy-run -- <cmd>`; stop processes by PID
only (never pkill with a pattern); no attribution lines in commits or PR text; a native/ change touches the simulation id; run `python3 tools/guest_write_lint.py`
and `python3 tools/doclint.py` before a commit; write the PR body to a file and use `gh pr create --body-file`.

## Merged to wip/browser (all handed to the deploy owner through the coordinator)
#263 world rules (kills/deaths, Glass, Grow), #264 guest-write lint in CI, #265 stage rotation + vote, #272 Grow hit volumes (BodyScope, getters),
#276 duplicate monsters in the world, #277 friendly "Fight over: moving to <city>", #279 lobbies take at most 4 of one monster (launcher message too).

## Open
- PR #280 (branch sightama/world-dupes-harness): tools only (world_panel.mjs 60 s countdown, world_match.mjs --frames/--deadline, README). Checked headless:
  world_panel 15/15, world_match --monsters 5,5 7/7. Next: when its CI is green (`gh pr checks 280`), `gh pr merge 280 --merge`, then tell the coordinator
  (`orca orchestration send --type question ...`; it changes no game or server code).
- Branch sightama/grow-measure (pushed, 2440e180 and later): the stuck-in-buildings measurement for Grow sizes. Test-only code: WOTM_GROW_MILLI (size past the
  1.5x cap), WOTM_POSLOG=<frames> ([pos] lines and, new and NOT YET COMPILED, [climb] lines from a hook on StateClimb::transitionInto in native/runtime/wotm_world.inc),
  tools/grow_stuck.sh, tools/grow_stuck.py (+ tools/test_grow_stuck.py). Not in any PR yet.

## Grow measurement: what is known and what is next
Agreed with the coordinator: keep the 1.5x cap (kGrowMaxSizeMilli in native/net/wotm_modifiers.hpp) until stages 4 and 7 are measured with 3 seeds per size and
a climb test shows climbs still start and finish at 1x, 2x, 3x. Metric: windows where a living monster stays within 50 units for 5 s (tools/grow_stuck.py).
Stage 9 (Tsunopolis), seed 7, 4 AI monsters, 90 s: stuck windows 0 / 1 / 1 / 1 at 1.0x / 1.5x / 2.0x / 3.0x, in a different monster each time, so no size-linked trend
(world collision radii are constants and not scaled, so a bigger monster cannot jam harder against a building; what grows is hit/grab reach, the climb's halfWidth
and body-probe reach (+0x2BC), and visual clipping). Stage 4 seed 7 so far: 0 windows at 1.0x and 1.5x (2.0x/3.0x logs: runtime/grow_stuck/stage4_seed7_<size>.log if present).
Exact next steps:
1. `git checkout sightama/grow-measure && git merge origin/wip/browser` (the branch is already merged with the Grow PR #272).
2. `sh tools/build_runtime.sh` under heavy-run (compiles the new [climb] hook; fix any compile error in climbInto in native/runtime/wotm_world.inc).
3. For stage in 4 7, seed in 7 8 9: `heavy-run -- sh tools/grow_stuck.sh --stage <stage> --seed <seed>` (about 7 minutes each, prints one line per size: stuck windows, path,
   and from now on "climbs: N started, highest gain G"). Logs: runtime/grow_stuck/stage<n>_seed<s>_<size>.log.
4. Climb test: with WOTM_POSLOG the [climb] lines give each climb a monster starts; grow_stuck.py reports how high it gets in the next 10 s. Compare 1x, 2x, 3x
   across seeds (AI monsters climb on their own on some stages; if too few climbs occur, drive player 1 with a PS2X_PAD script at a building: the script format is
   `start_s:duration_s:button` and applies to player 1, see docs/passos/NATIVO.md "Test script", and run WOTM_MATCH=3,<stage>,<AI> without WOTM_AIVSAI).
5. Report to the coordinator with the table; only then propose raising the cap (a native change: its own PR, synctest + desync matrix 2 and 4 players with kills,glass,grow).

## Other open items
- #272 got a Fable review (clean); the coordinator planned a Neon re-review after Dec 8.
- Known and left: wotm_lms.inc livesHook ordering and its 32-bit read of the one-byte m_dead (LMS code, not changed).
- Reference: the world's rules are documented in docs/passos/NATIVO.md (the global world's rules), the rotation/vote in docs/ONLINE.md "The global world" and
  docs/passos/WEB.md; the drop-in worker's rotation contract is in the coordinator's hands (scratchpad DROPIN_ROTATION_CONTRACT.md).

## Useful commands
- Native tests (light): `sh tools/test_native.sh`, `sh tools/test_net.sh`, `node --test web/*.test.mjs`, `python3 -m unittest discover -s tools -p 'test_*.py'`.
- Synctest hidden: `WOTM_BACKGROUND=2 sh tools/synctest.sh --seconds 60 WOTM_BACKGROUND=2 WOTM_MODIFIERS=kills,glass,grow` (add `--match 3,1,2,4,5,7,8,9,1 --step 2` for 8 players).
- Web build then e2e: `sh tools/build_web.sh`; copy runtime/web_dist to a scratch folder; `node tools/browser_mp_test/world_rotation.mjs --site <copy> --data runtime/web_data`
  or `world_match.mjs ... --monsters 5,5`; desync matrix `node tools/browser_mp_test/desync.mjs --cases 2,4 --scenarios baseline --mods kills,glass,grow --site <copy> --data runtime/web_data`.
- After a branch switch with a different PS2Recomp patch: reset runtime/PS2Recomp to the base commit in tools/setup_runtime.sh and `git apply` tools/runtime_patch/wotm-runtime.patch and ps2recomp-fpu-sqrt.patch.

## Resume note (Fable worker, stopped 2026-12-04 by budget; no code changed)
- PR #280 is merged into wip/browser (merge efbd724f). Coordinator told (msg_94ffba12cfc0).
- build_id server-only classification (task 2), findings so far:
  * The client (ps2_runtime, native and wasm) links the whole wotm_net static library, but the linker pulls only the objects it references.
    nm of runtime/build_dev/ps2xRuntime/wotm shows nothing from wotm_net_server.cpp.o, wotm_net_master.cpp.o or wotm_lobby_client.cpp.o
    (only header-inline duplicates such as std::piecewise_construct and wotm_net::ws::base64's table); wotm_net_client, transport_enet and
    transport_ws objects are linked.
  * Client entry points into native/net (includes): native/runtime/wotm_overrides.cpp -> wotm_net_client.hpp, wotm_prediction.hpp,
    wotm_monsters.hpp, wotm_lockstep.hpp, wotm_inputfile.hpp, wotm_confighash.hpp, wotm_camsettings.hpp; native/wotm_settings.hpp ->
    wotm_modifiers.hpp; native/wotm_creator.hpp -> wotm_monsters.hpp. Transitive: wotm_net_proto.hpp, wotm_net_transport.hpp,
    wotm_net_wslink.hpp (via transport_ws), wotm_net_socket.hpp, wotm_net_ws.hpp.
  * Server-only candidates (not included by any client TU, not linked): wotm_net_server.cpp/.hpp, wotm_server.cpp, wotm_net_master.cpp/.hpp,
    wotm_net_holdback.hpp, wotm_net_pacewatch.hpp, wotm_net_diag.hpp, wotm_net_visitors.hpp, wotm_net_quorum.hpp, wotm_world_stages.hpp.
    Not in the game at all (standalone exes): wotm_net_test.cpp, wotm_net_probe.cpp, wotm_net_load.cpp/.hpp, wotm_lobby.cpp, wotm_lobby_client.cpp/.hpp.
    Must keep counting: wotm_net_proto.hpp, wotm_lockstep.hpp, wotm_modifiers.hpp, wotm_monsters.hpp, wotm_confighash.hpp, wotm_camsettings.hpp,
    wotm_inputfile.hpp, wotm_prediction.hpp, wotm_net_client.*, transports, wotm_net_socket/ws/wslink.hpp, CMakeLists.txt.
  * Plan: in tools/build_id.py replace the single 'native/net' SIMULATION entry with the per-file list, add a SERVER_ONLY tuple (left out of the
    simulation id like NOT_IN_GAME) and file the test/probe/load/lobby exes under NOT_IN_GAME; test_build_id.py: add a test that a change to
    wotm_net_server.cpp keeps the simulation id and a change to wotm_net_proto.hpp moves it, extend the exactly-once test to the new tuple, and
    add a check that no client TU (native/ outside net, plus the net files the client includes) includes a SERVER_ONLY header. Then docs/ONLINE.md
    (the simulation id text) and a small PR to wip/browser; ask the coordinator for review.
- Grow measurement (task 3) not started; steps unchanged above.

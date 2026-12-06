#!/bin/sh
# ABOUTME: Proves the headless game (WOTM_HEADLESS=1: no window, GL or audio device) computes the same fight as a windowed run: an
# ABOUTME: offline AI vs AI fight twice, hidden window then headless, compared frame by frame (tools/determinism_check.py --env-b).
set -eu
. "$(dirname "$0")/posix_env.sh"

usage() {
    cat <<EOF
usage: sh tools/headless_check.sh [--match <spec>] [--players <n>] [--step 1|2] [--secs <s>]
  --match    direct fight (WOTM_MATCH, default 3,1,2,4,5,7,8,10,9: 8 monsters on Tsunopolis, as a world fight)
  --players  WOTM_PLAYERS (default 8)
  --step     fixed step in fields (default 2: 30 Hz, what a world fight with 3 or more seats runs at)
  --secs     how long each run lasts (default 60)
Run A opens its window hidden (WOTM_BACKGROUND=2); run B is headless, so it runs the fight unpaced and gets further in the same
time: the frames both reached are compared. Both make no sound. Logs and hashes: <runtime>/det_A.* and det_B.*. Exit 0 when the
state is the same on every compared frame and run B opened no window.
EOF
}

match=3,1,2,4,5,7,8,10,9 players=8 step=2 secs=60
while [ $# -gt 0 ]; do
    case $1 in --match|--players|--step|--secs) [ $# -ge 2 ] || { usage >&2; exit 2; } ;; esac
    case $1 in
        -h|--help) usage; exit 0 ;;
        --match) match=$2; shift 2 ;;
        --players) players=$2; shift 2 ;;
        --step) step=$2; shift 2 ;;
        --secs) secs=$2; shift 2 ;;
        *) usage >&2; exit 2 ;;
    esac
done
need python3
rt=$(runtime_dir)
export WOTM_BACKGROUND=2 WOTM_MUTE=1
python3 "$REPO/tools/determinism_check.py" --match "$match" --players "$players" --step "$step" --secs "$secs" --delay 0 \
    --env-b "WOTM_HEADLESS=1" || exit 1
log=$rt/det_B.log
grep -q '^\[boot\].*no window (WOTM_HEADLESS)' "$log" || fail "run B did not start headless (no '[boot] ... no window' line in $log)"
if grep -q '^\[boot\].*opening the window' "$log"; then fail "run B opened a window (see $log)"; fi
frames=$(sed -n 's/^\[headless\] fight frame \([0-9]*\).*/\1/p' "$log" | tail -n 1)
echo "PASSED  run B was headless${frames:+ (reached fight frame $frames)}"

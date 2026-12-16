#!/bin/sh
# ABOUTME: Checks a local player's chase camera past seat 8 (WOTM_LOCALPLAYER 9 to 16): an offline 16-monster fight must log
# ABOUTME: that seat's [chase] line, which it does only when its chase view was collected. Exit status 0 when it does.
set -eu
. "$(dirname "$0")/posix_env.sh"

usage() {
    cat <<EOF
usage: sh tools/chase_seat_check.sh [--seat <n>] [--seconds <s>] [--log <file>] [--build <dir>]
  --seat     the local player's seat, 5 to 16 (default 9)
  --seconds  how long the game runs (default 90)
  --log      the game's stderr (default <runtime>/chase_seat_<pid>.err.log)
  --build    build folder inside the runtime folder (default build_dev)
An offline 16-monster fight on Tsunopolis, every seat under the AI, seen as player <n> (WOTM_LOCALPLAYER). The capture logs a
"[chase] player <n>:" line every 300 frames of that seat's chase view. Prints those lines. The window opens hidden
(WOTM_BACKGROUND=2) and makes no sound.
EOF
}

seat=9 seconds=90 log= build=build_dev
while [ $# -gt 0 ]; do
    case $1 in --seat|--seconds|--log|--build) [ $# -ge 2 ] || { usage >&2; exit 2; } ;; esac
    case $1 in
        -h|--help) usage; exit 0 ;;
        --seat) seat=$2; shift 2 ;;
        --seconds) seconds=$2; shift 2 ;;
        --log) log=$2; shift 2 ;;
        --build) build=$2; shift 2 ;;
        *) usage >&2; exit 2 ;;
    esac
done
case $seat in 5|6|7|8|9|10|11|12|13|14|15|16) ;; *) fail "--seat $seat: a chase seat is 5 to 16" ;; esac
rt=$(runtime_dir)
exe=$rt/$build/ps2xRuntime/wotm
[ -x "$exe" ] || fail "no $exe (sh tools/build_runtime.sh)"
elf=$rt/discroot/SCUS_971.97
[ -f "$elf" ] || fail "no $elf (sh tools/setup_runtime.sh)"
if [ -z "${PS2X_CD_IMAGE:-}" ]; then
    [ -f "$rt/.wotm_iso" ] || fail "no ISO: set PS2X_CD_IMAGE (or run sh tools/setup_runtime.sh)"
    PS2X_CD_IMAGE=$(cat "$rt/.wotm_iso")
fi
[ -n "$log" ] || log=$rt/chase_seat_$$.err.log
case $log in /*) ;; *) log=$PWD/$log ;; esac   # the game runs in discroot
need timeout caffeinate

export PS2X_CD_IMAGE PS2X_NO_VU1=1 PS2X_NO_VIF1=1 PS2X_NO_GS=1 PS2X_SCENE=1 PS2X_FMV=1 WOTM_MUTE=1
export WOTM_MATCH=3,1,2,4,5,7,8,10,11,1,2,4,5,7,8,10,9 WOTM_PLAYERS=16 WOTM_AIVSAI=1 WOTM_FIXEDSTEP=2 WOTM_SEED=7 WOTM_LOCALPLAYER=$seat
export WOTM_BACKGROUND="${WOTM_BACKGROUND:-2}"
echo "chase camera of seat $seat; log $log"
(cd "$rt/discroot" && caffeinate -d -i -s timeout "$seconds" "$exe" "$elf" 2>"$log" >/dev/null) || true

if grep -E "^\[chase\] player $seat:" "$log"; then
    exit 0
fi
echo "no [chase] line for player $seat: its chase view was not collected (see $log)"
exit 1

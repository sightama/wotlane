#!/bin/sh
# ABOUTME: Runs the native game with WOTM_VU0AB (every VU0 microprogram call also runs the exact-flags copy and the two are compared) on
# ABOUTME: an AI vs AI direct fight, hidden and muted, then prints the check's lines and a summary.
set -eu
. "$(dirname "$0")/posix_env.sh"

usage() {
    cat <<EOF
usage: sh tools/vu0ab.sh [--match <spec>] [--step 1|2] [--seconds <s>] [--log <file>] [--build <dir>] [VAR=value...]
  --match    direct fight (WOTM_MATCH, default 3,1,1: 1 vs 1); 8 monsters: 3,1,2,4,5,7,8,9,1
  --step     fixed step in fields (WOTM_FIXEDSTEP, default 1)
  --seconds  how long the game runs (default 90)
  --log      the game's stderr (default <runtime>/logs/vu0ab_<pid>.err.log)
  --build    build folder inside the runtime folder (default build_dev)
  VAR=value  more environment for the game
The window is hidden (WOTM_BACKGROUND=2) and the sound off (WOTM_MUTE=1). Every million VU0 calls the game logs the calls and the
mismatches (registers, flags, pc, cycles or VU0 data memory differing between the float-path program and the exact one); the first
10 mismatches are logged one by one. Exit status 1 when a mismatch was logged or no check line came.
EOF
}

match=3,1,1 step=1 seconds=90 log= build=build_dev
while [ $# -gt 0 ]; do
    case $1 in --match|--step|--seconds|--log|--build) [ $# -ge 2 ] || { usage >&2; exit 2; } ;; esac
    case $1 in
        -h|--help) usage; exit 0 ;;
        --match) match=$2; shift 2 ;;
        --step) step=$2; shift 2 ;;
        --seconds) seconds=$2; shift 2 ;;
        --log) log=$2; shift 2 ;;
        --build) build=$2; shift 2 ;;
        *=*) export "$1"; shift ;;
        *) usage >&2; exit 2 ;;
    esac
done

rt=$(runtime_dir)
exe=$rt/$build/ps2xRuntime/wotm
[ -x "$exe" ] || fail "no $exe (sh tools/build_runtime.sh)"
elf=$rt/discroot/SCUS_971.97
[ -f "$elf" ] || fail "no $elf (sh tools/setup_runtime.sh)"
if [ -z "${PS2X_CD_IMAGE:-}" ]; then
    [ -f "$rt/.wotm_iso" ] || fail "no ISO: set PS2X_CD_IMAGE (or run sh tools/setup_runtime.sh)"
    PS2X_CD_IMAGE=$(cat "$rt/.wotm_iso")
fi
mkdir -p "$rt/logs"
[ -n "$log" ] || log=$rt/logs/vu0ab_$$.err.log
case $log in /*) ;; *) log=$PWD/$log ;; esac   # the game runs in discroot
need timeout
keepawake=   # macOS: a sleeping display fails the game window (caffeinate keeps it awake); elsewhere nothing
if command -v caffeinate >/dev/null 2>&1; then keepawake="caffeinate -d -i -s"; fi

export PS2X_CD_IMAGE PS2X_NO_VU1=1 PS2X_NO_VIF1=1 PS2X_NO_GS=1 PS2X_SCENE=1 PS2X_FMV=1
export WOTM_MATCH=$match WOTM_FIXEDSTEP=$step WOTM_SEED=7 WOTM_MUTE=1 WOTM_AIVSAI=1 WOTM_BACKGROUND=2 WOTM_VU0AB=1
echo "vu0ab: match $match, step $step, ${seconds}s; log $log"
(cd "$rt/discroot" && $keepawake timeout "$seconds" "$exe" "$elf" 2>"$log" >/dev/null) || true

grep -E '^\[vu0ab\]' "$log" | cut -c1-300 || true
calls=$(sed -n 's/^\[vu0ab\] \([0-9][0-9]*\) calls,.*/\1/p' "$log" | tail -1)
mismatches=$(grep -c '^\[vu0ab\] MISMATCH' "$log" || true)
echo "summary: ${calls:-0} calls checked, $mismatches mismatch line(s)"
[ "${calls:-0}" -gt 0 ] && [ "$mismatches" -eq 0 ]

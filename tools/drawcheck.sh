#!/bin/sh
# ABOUTME: Runs the native game on a fixed-step AI vs AI direct fight with the window hidden and no sound, for drawing checks that
# ABOUTME: read their own results (WOTM_MESHCHECK, WOTM_DUSTCHECK, WOTM_SILCHECK) or compare runs (WOTM_STATEHASH), and summarizes them.
set -eu
. "$(dirname "$0")/posix_env.sh"
usage() {
    cat <<EOF
usage: sh tools/drawcheck.sh [--match <spec>] [--step 1|2] [--seconds <s>] [--log <file>] [--build <dir>] [VAR=value...]
  --match    direct fight (WOTM_MATCH, default 3,1,1: 1 vs 1); 8 monsters: 3,1,2,4,5,7,8,9,1
  --step     fixed step in fields (WOTM_FIXEDSTEP, default 1 = 60 Hz; 2 = 30 Hz)
  --seconds  how long the game runs (default 60)
  --log      the game's stderr (default <runtime>/drawcheck_<pid>.err.log)
  --build    build folder inside the runtime folder (default build_dev)
  VAR=value  more environment for the game: WOTM_GPUMESH=1 WOTM_MESHCHECK=30, WOTM_STATEHASH=<file>, WOTM_MSAA=0...
The run uses WOTM_SEED=7, WOTM_AIVSAI=1, WOTM_MUTE=1 and WOTM_BACKGROUND=2 (hidden window; the checks read their own render
targets, never the screen). Prints the [meshcheck], [dustcheck] and [silcheck] summary and the log's last lines; exit status 1 when
no fight frame was drawn ([native] frame lines missing).
EOF
}
match=3,1,1 step=1 seconds=60 log= build=build_dev vars=
while [ $# -gt 0 ]; do
    case $1 in --match|--step|--seconds|--log|--build) [ $# -ge 2 ] || { usage >&2; exit 2; } ;; esac
    case $1 in
        -h|--help) usage; exit 0 ;;
        --match) match=$2; shift 2 ;;
        --step) step=$2; shift 2 ;;
        --seconds) seconds=$2; shift 2 ;;
        --log) log=$2; shift 2 ;;
        --build) build=$2; shift 2 ;;
        *=*) vars="$vars $1"; shift ;;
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
[ -n "$log" ] || log=$rt/drawcheck_$$.err.log
case $log in /*) ;; *) log=$PWD/$log ;; esac   # the game runs in discroot
need timeout caffeinate
export PS2X_CD_IMAGE PS2X_NO_VU1=1 PS2X_NO_VIF1=1 PS2X_NO_GS=1 PS2X_SCENE=1 PS2X_FMV=1 PS2X_STATS=1
export WOTM_MATCH=$match WOTM_FIXEDSTEP=$step WOTM_SEED=7 WOTM_AIVSAI=1 WOTM_MUTE=1 WOTM_BACKGROUND=2
for v in $vars; do export "$v"; done
echo "drawcheck: match $match, step $step, ${seconds}s,$vars; log $log"
(cd "$rt/discroot" && caffeinate -d timeout "$seconds" "$exe" "$elf" 2>"$log" >/dev/null) || true

[ -f "$log" ] || fail "the game left no log at $log"
for tag in meshcheck dustcheck silcheck; do
    n=$(grep -c "^\[$tag\] view\|^\[$tag\]" "$log" || true)
    [ "$n" -gt 0 ] || continue
    echo "$tag: $n line(s); the last 3:"
    grep "^\[$tag\]" "$log" | tail -3 | cut -c1-300
done
grep -E '^\[native\] (GPU|redraw:)' "$log" | tail -2 | cut -c1-300 || true
frames=$(grep -c '^\[native\] frame [0-9]* redraws=' "$log" || true)
echo "summary: $frames [native] frame line(s)"
[ "$frames" -gt 0 ]

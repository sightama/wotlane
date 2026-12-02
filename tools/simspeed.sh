#!/bin/sh
# ABOUTME: Times one part of the simulation old against new in a single native run (WOTM_SIMAB: the variant alternates every frame of a
# ABOUTME: fixed-step AI vs AI fight, hidden and muted) and prints the per-frame game thread CPU time of each and their paired difference.
set -eu
. "$(dirname "$0")/posix_env.sh"

usage() {
    cat <<EOF
usage: sh tools/simspeed.sh [--part vu0|walk] [--match <spec>] [--step 1|2] [--seconds <s>] [--back <n>] [--log <file>] [--build <dir>] [VAR=value...]
  --part     what alternates (default vu0): vu0 = VU0 flags in double for every operation (old) or from the float result where
             possible (new); walk = the original hierarchy walk functions (old) or the ones with host registers (new)
  --match    direct fight (WOTM_MATCH, default 3,1,1: 1 vs 1); 8 monsters: 3,1,2,4,5,7,8,9,1
  --step     fixed step in fields (WOTM_FIXEDSTEP, default 1; 2 = the 30 Hz mode of 3 or more players)
  --seconds  how long the game runs (default 120)
  --back     also run rollback's synctest going n frames back (WOTM_SYNCTEST): the redone frames, which are pure simulation, are
             timed too (default 0: off)
  --log      the game's stderr (default <runtime>/logs/simspeed_<part>_<pid>.err.log)
  --build    build folder inside the runtime folder (default build_dev)
  VAR=value  more environment for the game
Both variants give the same bits, so they can alternate in one run: noise from other load hits both. The game logs a [simab] line
every 600 played frames (cumulative); this prints them and the last one is the result. Run it in a heavy-run slot.
EOF
}

part=vu0 match=3,1,1 step=1 seconds=120 back=0 log= build=build_dev
while [ $# -gt 0 ]; do
    case $1 in --part|--match|--step|--seconds|--back|--log|--build) [ $# -ge 2 ] || { usage >&2; exit 2; } ;; esac
    case $1 in
        -h|--help) usage; exit 0 ;;
        --part) part=$2; shift 2 ;;
        --match) match=$2; shift 2 ;;
        --step) step=$2; shift 2 ;;
        --seconds) seconds=$2; shift 2 ;;
        --back) back=$2; shift 2 ;;
        --log) log=$2; shift 2 ;;
        --build) build=$2; shift 2 ;;
        *=*) export "$1"; shift ;;
        *) usage >&2; exit 2 ;;
    esac
done
case $part in vu0|walk) ;; *) fail "--part takes vu0 or walk (got $part)" ;; esac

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
[ -n "$log" ] || log=$rt/logs/simspeed_${part}_$$.err.log
case $log in /*) ;; *) log=$PWD/$log ;; esac   # the game runs in discroot
need timeout caffeinate

export PS2X_CD_IMAGE PS2X_NO_VU1=1 PS2X_NO_VIF1=1 PS2X_NO_GS=1 PS2X_SCENE=1 PS2X_FMV=1
export WOTM_MATCH=$match WOTM_FIXEDSTEP=$step WOTM_SEED=7 WOTM_MUTE=1 WOTM_AIVSAI=1 WOTM_BACKGROUND=2 WOTM_SIMAB=$part
if [ "$back" -gt 0 ]; then export WOTM_SYNCTEST=$back; fi
echo "simspeed: $part, match $match, step $step, ${seconds}s, synctest back $back; log $log"
(cd "$rt/discroot" && caffeinate -d -u timeout "$seconds" "$exe" "$elf" 2>"$log" >/dev/null) || true   # display awake: a sleeping one fails the window

grep -E '^\[simab\]' "$log" | cut -c1-400 || true
grep -q '^\[simab\] [a-z0-9]*, ' "$log" || fail "no [simab] line (fewer than 600 fight frames?); log: $log"

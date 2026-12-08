#!/bin/sh
# ABOUTME: Times two ways of running the VU0 programs against each other in one native run (WOTM_SIMAB: they alternate every frame of a
# ABOUTME: fixed-step AI vs AI fight, hidden and muted) and prints the per-frame game thread CPU time of each and their paired difference.
set -eu
. "$(dirname "$0")/posix_env.sh"

usage() {
    cat <<EOF
usage: sh tools/simspeed.sh [--arms vu0|wrap|snd|regs] [--match <spec>] [--step 1|2] [--seconds <s>] [--back <n>] [--log <file>] [--build <dir>] [VAR=value...]
  --arms     what alternates (WOTM_SIMAB, default vu0): vu0, the arithmetic (old: every VU0 operand normalized; new: an
             operand the generator proved normalized taken as it is); wrap, the wrapper (old: the whole VU0 state cleared
             before the EE registers are copied in; new: only the copy); snd, a frame no one hears (old: its sound mixed
             and thrown away; new: the sound engine only advanced); regs, where a VU0 program runs (old: on a copy of the
             context's VU0 registers, copied back after; new: on the context's registers)
  --match    direct fight (WOTM_MATCH, default 3,1,1: 1 vs 1); 8 monsters: 3,1,2,4,5,7,8,9,1
  --step     fixed step in fields (WOTM_FIXEDSTEP, default 1; 2 = the 30 Hz mode of 3 or more players)
  --seconds  how long the game runs (default 120)
  --back     also run rollback's synctest going n frames back (WOTM_SYNCTEST): the redone frames, which are pure simulation, are
             timed too (default 0: off)
  --log      the game's stderr (default <runtime>/logs/simspeed_<pid>.err.log)
  --build    build folder inside the runtime folder (default build_dev)
  VAR=value  more environment for the game
Both arms give the same bits, so they can alternate in one run: noise from other load hits both. The game logs a [simab] line
every 600 played frames (cumulative); this prints them and the last one is the result. Run it in a heavy-run slot.
EOF
}

arms=vu0 match=3,1,1 step=1 seconds=120 back=0 log= build=build_dev
while [ $# -gt 0 ]; do
    case $1 in --arms|--match|--step|--seconds|--back|--log|--build) [ $# -ge 2 ] || { usage >&2; exit 2; } ;; esac
    case $1 in
        -h|--help) usage; exit 0 ;;
        --arms) arms=$2; shift 2 ;;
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

case $arms in vu0|wrap|snd|regs) ;; *) usage >&2; exit 2 ;; esac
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
[ -n "$log" ] || log=$rt/logs/simspeed_$$.err.log
case $log in /*) ;; *) log=$PWD/$log ;; esac   # the game runs in discroot
need timeout
keepawake=   # macOS: a sleeping display fails the game window (caffeinate keeps it awake); elsewhere nothing
if command -v caffeinate >/dev/null 2>&1; then keepawake="caffeinate -d -u"; fi

export PS2X_CD_IMAGE PS2X_NO_VU1=1 PS2X_NO_VIF1=1 PS2X_NO_GS=1 PS2X_SCENE=1 PS2X_FMV=1
export WOTM_MATCH=$match WOTM_FIXEDSTEP=$step WOTM_SEED=7 WOTM_MUTE=1 WOTM_AIVSAI=1 WOTM_BACKGROUND=2 WOTM_SIMAB=$arms
if [ "$back" -gt 0 ]; then export WOTM_SYNCTEST=$back; fi
echo "simspeed: $arms, match $match, step $step, ${seconds}s, synctest back $back; log $log"
(cd "$rt/discroot" && $keepawake timeout "$seconds" "$exe" "$elf" 2>"$log" >/dev/null) || true

grep -E '^\[simab\]' "$log" | cut -c1-400 || true
grep -q "^\[simab\] $arms, " "$log" || fail "no [simab] line (fewer than 600 fight frames?); log: $log"

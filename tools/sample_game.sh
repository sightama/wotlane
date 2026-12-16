#!/bin/sh
# ABOUTME: Profiles the native game's thread with macOS `sample` on an AI vs AI direct fight, hidden and muted, and summarizes the
# ABOUTME: report with tools/sample_top.py (hierarchy walk, VU0 programs and wrapper, top functions by self time).
set -eu
. "$(dirname "$0")/posix_env.sh"

usage() {
    cat <<EOF
usage: sh tools/sample_game.sh [--match <spec>] [--step 1|2] [--warmup <s>] [--seconds <s>] [--out <file>] [--build <dir>] [VAR=value...]
  --match    direct fight (WOTM_MATCH, default 3,1,1: 1 vs 1); 8 monsters: 3,1,2,4,5,7,8,9,1
  --step     fixed step in fields (WOTM_FIXEDSTEP, default 1)
  --warmup   seconds before sampling starts, for the fight to be under way (default 40)
  --seconds  how long sample records (default 20)
  --out      the sample report (default <runtime>/logs/sample_<pid>.txt; the game's stderr goes next to it as .err.log)
  --build    build folder inside the runtime folder (default build_dev)
  VAR=value  more environment for the game
The window is hidden (WOTM_BACKGROUND=2) and the sound off (WOTM_MUTE=1); the game is stopped by its own pid at the end. Prints
tools/sample_top.py's summary of the game thread (--under executeVU0Microprogram for the VU0 call's breakdown). Shares are of the
thread's busy samples, so other load on the machine only adds noise; run it in a heavy-run slot anyway.
EOF
}

match=3,1,1 step=1 warmup=40 seconds=20 out= build=build_dev
while [ $# -gt 0 ]; do
    case $1 in --match|--step|--warmup|--seconds|--out|--build) [ $# -ge 2 ] || { usage >&2; exit 2; } ;; esac
    case $1 in
        -h|--help) usage; exit 0 ;;
        --match) match=$2; shift 2 ;;
        --step) step=$2; shift 2 ;;
        --warmup) warmup=$2; shift 2 ;;
        --seconds) seconds=$2; shift 2 ;;
        --out) out=$2; shift 2 ;;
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
[ -n "$out" ] || out=$rt/logs/sample_$$.txt
case $out in /*) ;; *) out=$PWD/$out ;; esac   # the game runs in discroot
log=${out%.txt}.err.log
need sample caffeinate python3

export PS2X_CD_IMAGE PS2X_NO_VU1=1 PS2X_NO_VIF1=1 PS2X_NO_GS=1 PS2X_SCENE=1 PS2X_FMV=1
export WOTM_MATCH=$match WOTM_FIXEDSTEP=$step WOTM_SEED=7 WOTM_MUTE=1 WOTM_AIVSAI=1 WOTM_BACKGROUND=2
echo "sample_game: match $match, step $step, warmup ${warmup}s, sample ${seconds}s; report $out"
# caffeinate execs the game in its own process (the assertion lives in a child), so the subshell's pid is the game's
(cd "$rt/discroot" && exec caffeinate -d -i -s "$exe" "$elf" 2>"$log" >/dev/null) &
game=$!
sleep "$warmup"
case $(ps -o comm= -p "$game" 2>/dev/null) in
    */wotm) ;;
    *) kill "$game" 2>/dev/null || true; fail "the game is not running after the warmup; log: $log" ;;
esac
sample "$game" "$seconds" -file "$out" >/dev/null
kill "$game" 2>/dev/null || true
wait "$game" 2>/dev/null || true
python3 "$REPO/tools/sample_top.py" "$out" --under executeVU0Microprogram

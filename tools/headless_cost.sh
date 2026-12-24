#!/bin/sh
# ABOUTME: Measures what the headless game (WOTM_HEADLESS=1, the server's copy of a world fight) costs: an offline AI vs AI fight run
# ABOUTME: unpaced, its [headless] lines (frames per second, process CPU per frame), peak resident memory and CPU time per thread.
set -eu
. "$(dirname "$0")/posix_env.sh"

usage() {
    cat <<EOF
usage: sh tools/headless_cost.sh [--match <spec>] [--players <n>] [--step 1|2] [--seconds <s>] [--exe <wotm>] [--log <file>] [VAR=value...]
  --match    direct fight (WOTM_MATCH, default 3,1,2,4,5,7,8,10,9: 8 monsters on Tsunopolis, as a world fight)
  --players  WOTM_PLAYERS (default 8)
  --step     fixed step in fields (default 2: 30 Hz, what a world fight with 3 or more seats runs at)
  --seconds  how long the game runs (default 90)
  --exe      the game (default <runtime>/build_dev/ps2xRuntime/wotm)
  --log      the game's stderr (default <runtime>/headless_cost_<pid>.err.log)
  VAR=value  more environment for the game, set after the defaults (a big-map level patch, WOTM_MODS=<dense mods>, applies only
             with WOTM_BIGMAP=1 too, as in a world fight)
The game runs headless and silent with no state hash (WOTM_STATEHASH would hash 32 MB a frame), the AI on every seat. Unpaced, it
computes frames as fast as this machine allows, so its frames per second is the most one core gives this fight, and its process CPU
per frame times the fight's rate (30 at --step 2) is what it costs to keep up. Prints the [headless] lines, their median, the peak
resident memory and, on macOS, the CPU time of each thread at the end.
EOF
}

match=3,1,2,4,5,7,8,10,9 players=8 step=2 seconds=90 exe= log= vars=
while [ $# -gt 0 ]; do
    case $1 in --match|--players|--step|--seconds|--exe|--log) [ $# -ge 2 ] || { usage >&2; exit 2; } ;; esac
    case $1 in
        -h|--help) usage; exit 0 ;;
        --match) match=$2; shift 2 ;;
        --players) players=$2; shift 2 ;;
        --step) step=$2; shift 2 ;;
        --seconds) seconds=$2; shift 2 ;;
        --exe) exe=$2; shift 2 ;;
        --log) log=$2; shift 2 ;;
        *=*) vars="$vars $1"; shift ;;
        *) usage >&2; exit 2 ;;
    esac
done
rt=$(runtime_dir)
[ -n "$exe" ] || exe=$rt/build_dev/ps2xRuntime/wotm
[ -x "$exe" ] || fail "no $exe (sh tools/build_runtime.sh)"
case $exe in /*) ;; *) exe=$PWD/$exe ;; esac   # the game runs in discroot: every path it gets is absolute
rt=$(cd "$rt" && pwd)
elf=$rt/discroot/SCUS_971.97
[ -f "$elf" ] || fail "no $elf (sh tools/setup_runtime.sh)"
if [ -z "${PS2X_CD_IMAGE:-}" ]; then
    [ -f "$rt/.wotm_iso" ] || fail "no ISO: set PS2X_CD_IMAGE (or run sh tools/setup_runtime.sh)"
    PS2X_CD_IMAGE=$(cat "$rt/.wotm_iso")
fi
case $PS2X_CD_IMAGE in /*) ;; *) PS2X_CD_IMAGE=$PWD/$PS2X_CD_IMAGE ;; esac
[ -n "$log" ] || log=$rt/headless_cost_$$.err.log
case $log in /*) ;; *) log=$PWD/$log ;; esac   # the game runs in discroot

export PS2X_CD_IMAGE PS2X_SKIP_MOVIES=1 PS2X_SKIP_CMOVIE=1 WOTM_HEADLESS=1 WOTM_MUTE=1 WOTM_SETTINGS=0 WOTM_AIVSAI=1 WOTM_SEED=7
export WOTM_MATCH=$match WOTM_PLAYERS=$players WOTM_FIXEDSTEP=$step
unset WOTM_STATEHASH
for v in $vars; do export "$v"; done
echo "headless cost: match $match, $players players, step $step, ${seconds}s; log $log"
(cd "$rt/discroot" && exec "$exe" "$elf" 2>"$log" >/dev/null) &
pid=$!
trap '[ -z "$pid" ] || kill "$pid" 2>/dev/null || true' EXIT
trap 'exit 130' INT TERM   # the game runs unpaced: an interrupted measurement must not leave it running
peak=0
i=0
while [ "$i" -lt "$seconds" ] && kill -0 "$pid" 2>/dev/null; do
    sleep 1
    i=$((i + 1))
    rss=$(ps -o rss= -p "$pid" 2>/dev/null | tr -d ' ')
    [ -n "$rss" ] && [ "$rss" -gt "$peak" ] && peak=$rss
done
threads=
if [ "$(uname)" = Darwin ]; then threads=$(ps -M -p "$pid" 2>/dev/null || true); fi
kill "$pid" 2>/dev/null || true
wait "$pid" 2>/dev/null || true
pid=   # reaped: its number may be another process's by the time this script exits
grep '^\[headless\]' "$log" || echo "no [headless] line (see $log)"
lines=$(grep -c '^\[headless\]' "$log" || true)
if [ "${lines:-0}" -gt 0 ]; then
    fps=$(sed -n 's/^\[headless\] fight frame [0-9]*: \([0-9.]*\) frames\/s.*/\1/p' "$log" | sort -n | awk '{a[NR]=$1} END {print a[int((NR+1)/2)]}')
    cpu=$(sed -n 's/^\[headless\] .*, \([0-9.]*\) ms of process CPU per frame.*/\1/p' "$log" | sort -n | awk '{a[NR]=$1} END {print a[int((NR+1)/2)]}')
    rate=$((60 / step))
    echo "median: $fps frames/s unpaced, $cpu ms of process CPU per frame; keeping up at $rate frames/s: $(echo "$cpu $rate" | awk '{printf "%.0f", $1 * $2 / 10}')% of one core"
fi
echo "peak resident memory: $((peak / 1024)) MB"
[ -n "$threads" ] && printf 'threads at the end (CPU time each):\n%s\n' "$threads"
exit 0

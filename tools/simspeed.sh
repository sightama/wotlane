#!/bin/sh
# ABOUTME: Measures the native game thread's busy time per frame on a fixed-step AI vs AI fight, alternating variants given as
# ABOUTME: environment settings (e.g. WOTM_VU0_EXACT=1 against the default), hidden and muted; prints the median per variant.
set -eu
. "$(dirname "$0")/posix_env.sh"

usage() {
    cat <<EOF
usage: sh tools/simspeed.sh [--match <spec>] [--step 1|2] [--seconds <s>] [--skip <s>] [--rounds <n>] [--build <dir>] <variant>...
  <variant>  name=VAR=value[,VAR=value...] or name= for no extra settings, e.g.  base=WOTM_VU0_EXACT=1  fast=
  --match    direct fight (WOTM_MATCH, default 3,1,1: 1 vs 1); 8 monsters: 3,1,2,4,5,7,8,9,1
  --step     fixed step in fields (WOTM_FIXEDSTEP, default 1)
  --seconds  length of each run (default 90)
  --skip     seconds left out at the start of each run: boot and stage load (default 40)
  --rounds   how many times each variant runs, alternating (default 3)
  --build    build folder inside the runtime folder (default build_dev)
Busy time is the game thread's wall time less its idle waits ([time] lines of PS2X_STATS), per game frame, over 300-frame windows.
Each window's figure goes to <runtime>/logs/simspeed/<variant>.txt; the summary is the median and the lowest window per variant.
Run it on a quiet machine (inside lockf -k /tmp/wotlane-heavy.lock): other load shows up as busy time.
EOF
}

match=3,1,1 step=1 seconds=90 skip=40 rounds=3 build=build_dev
while [ $# -gt 0 ]; do
    case $1 in --match|--step|--seconds|--skip|--rounds|--build) [ $# -ge 2 ] || { usage >&2; exit 2; } ;; esac
    case $1 in
        -h|--help) usage; exit 0 ;;
        --match) match=$2; shift 2 ;;
        --step) step=$2; shift 2 ;;
        --seconds) seconds=$2; shift 2 ;;
        --skip) skip=$2; shift 2 ;;
        --rounds) rounds=$2; shift 2 ;;
        --build) build=$2; shift 2 ;;
        -*) usage >&2; exit 2 ;;
        *) break ;;
    esac
done
[ $# -gt 0 ] || { usage >&2; exit 2; }

rt=$(runtime_dir)
exe=$rt/$build/ps2xRuntime/wotm
[ -x "$exe" ] || fail "no $exe (sh tools/build_runtime.sh)"
elf=$rt/discroot/SCUS_971.97
[ -f "$elf" ] || fail "no $elf (sh tools/setup_runtime.sh)"
if [ -z "${PS2X_CD_IMAGE:-}" ]; then
    [ -f "$rt/.wotm_iso" ] || fail "no ISO: set PS2X_CD_IMAGE (or run sh tools/setup_runtime.sh)"
    PS2X_CD_IMAGE=$(cat "$rt/.wotm_iso")
fi
need timeout caffeinate awk sort
out=$rt/logs/simspeed
mkdir -p "$out"
for v in "$@"; do : >"$out/${v%%=*}.txt"; done

export PS2X_CD_IMAGE PS2X_NO_VU1=1 PS2X_NO_VIF1=1 PS2X_NO_GS=1 PS2X_SCENE=1 PS2X_FMV=1 PS2X_STATS=1
export WOTM_MATCH=$match WOTM_FIXEDSTEP=$step WOTM_SEED=7 WOTM_MUTE=1 WOTM_AIVSAI=1 WOTM_BACKGROUND=2
round=0
while [ $round -lt "$rounds" ]; do
    round=$((round + 1))
    for v in "$@"; do
        name=${v%%=*} settings=${v#*=}
        log=$out/$name.$round.err.log
        echo "round $round: $name ${settings:-(no extra settings)}"
        # the variant's settings only for this run (a subshell), the game in discroot under a display kept awake
        (
            IFS=,
            for kv in $settings; do [ -n "$kv" ] && export "$kv"; done
            cd "$rt/discroot" && caffeinate -d -u timeout "$seconds" "$exe" "$elf" 2>"$log" >/dev/null
        ) || true
        # [time] t=<s> frames=<n> ... then [time]   idleMs=<ms>: busy per frame over each window after --skip
        grep -E '^\[time\] t=|idleMs=' "$log" | paste - - | awk -v skip="$skip" '
            { for (i = 1; i <= NF; i++) { if ($i ~ /^t=/) t = substr($i, 3); if ($i ~ /^frames=/) f = substr($i, 8); if ($i ~ /^idleMs=/) id = substr($i, 8) } }
            pt != "" && pt >= skip && f > pf { printf "%.3f\n", ((t - pt) * 1000 - (id - pid)) / (f - pf) }
            { pt = t; pf = f; pid = id }' >>"$out/$name.txt"
    done
done

echo "busy ms per frame (game thread), $match, step $step, $rounds rounds of ${seconds}s, first ${skip}s left out:"
for v in "$@"; do
    name=${v%%=*}
    sort -n "$out/$name.txt" | awk -v n="$name" '{ a[NR] = $1 } END { if (NR == 0) { printf "  %-10s no windows\n", n; exit }
        m = (NR % 2) ? a[(NR + 1) / 2] : (a[NR / 2] + a[NR / 2 + 1]) / 2; printf "  %-10s median %.2f  lowest %.2f  (%d windows)\n", n, m, a[1], NR }'
done

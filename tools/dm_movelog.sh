#!/bin/sh
# ABOUTME: Prediction spike (scratch branch, not for merge): AI vs AI direct fights with WOTM_MOVELOG on, hidden and muted, one log per
# ABOUTME: (match, seed), for tools/dm_replay.py.
# usage: sh tools/dm_movelog.sh <out dir> <seconds> <step> <match> <seed>...
set -eu
. "$(dirname "$0")/posix_env.sh"
[ $# -ge 5 ] || fail "usage: sh tools/dm_movelog.sh <out dir> <seconds> <step> <match> <seed>..."
out=$1 seconds=$2 step=$3 match=$4
shift 4
rt=$(runtime_dir)
exe=$rt/build_dev/ps2xRuntime/wotm
elf=$rt/discroot/SCUS_971.97
[ -x "$exe" ] || fail "no $exe (sh tools/build_runtime.sh)"
mkdir -p "$out"
case $out in /*) ;; *) out=$PWD/$out ;; esac
export PS2X_CD_IMAGE="$(cat "$rt/.wotm_iso")" PS2X_NO_VU1=1 PS2X_NO_VIF1=1 PS2X_NO_GS=1 PS2X_SCENE=1 PS2X_FMV=1
export WOTM_MATCH=$match WOTM_FIXEDSTEP=$step WOTM_MUTE=1 WOTM_BACKGROUND=2 WOTM_AIVSAI=${WOTM_AIVSAI:-1}
for seed in "$@"; do
    name=$(printf '%s' "$match" | tr ',' '-')_s${seed}
    log=$out/$name.movelog
    (cd "$rt/discroot" && WOTM_SEED=$seed WOTM_MOVELOG=$log caffeinate -d -u gtimeout "$seconds" "$exe" "$elf" 2>"$out/$name.err.log" >/dev/null) || true
    echo "$name: $(wc -l <"$log" | tr -d ' ') lines"
done

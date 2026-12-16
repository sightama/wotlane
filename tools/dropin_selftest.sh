#!/bin/sh
# ABOUTME: Runs the native game's drop-in self-test (WOTM_DROPIN_SELFTEST): hostile states, each with one host value out of range, must
# ABOUTME: be refused by a joiner's restore check, and the game's own state must pass. Exit status 0 when every case is right.
set -eu
. "$(dirname "$0")/posix_env.sh"

usage() {
    cat <<EOF
usage: sh tools/dropin_selftest.sh [--seconds <s>] [--log <file>] [--build <dir>]
  --seconds  how long the game may run before the self-test must have finished (default 90)
  --log      the game's stderr (default <runtime>/dropin_selftest_<pid>.err.log)
  --build    build folder inside the runtime folder (default build_dev)
An offline 8-monster fight on Tsunopolis at 30 Hz (players 5 to 8 on pads, as in a world fight); at its frame 60 the game runs the
cases of wotm_dropin.inc selfTest and stops. Prints the [dropin] lines. The window opens hidden (WOTM_BACKGROUND=2) and makes no sound.
EOF
}

seconds=90 log= build=build_dev
while [ $# -gt 0 ]; do
    case $1 in --seconds|--log|--build) [ $# -ge 2 ] || { usage >&2; exit 2; } ;; esac
    case $1 in
        -h|--help) usage; exit 0 ;;
        --seconds) seconds=$2; shift 2 ;;
        --log) log=$2; shift 2 ;;
        --build) build=$2; shift 2 ;;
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
[ -n "$log" ] || log=$rt/dropin_selftest_$$.err.log
case $log in /*) ;; *) log=$PWD/$log ;; esac   # the game runs in discroot
need timeout caffeinate

export PS2X_CD_IMAGE PS2X_NO_VU1=1 PS2X_NO_VIF1=1 PS2X_NO_GS=1 PS2X_SCENE=1 PS2X_FMV=1 WOTM_MUTE=1
export WOTM_MATCH=3,1,2,4,5,7,8,10,9 WOTM_PLAYERS=8 WOTM_AIVSAI=1 WOTM_FIXEDSTEP=2 WOTM_SEED=7 WOTM_DROPIN_SELFTEST=1
export WOTM_BACKGROUND="${WOTM_BACKGROUND:-2}"
echo "drop-in self-test; log $log"
(cd "$rt/discroot" && caffeinate -d -i -s timeout "$seconds" "$exe" "$elf" 2>"$log" >/dev/null) || true

grep -E '^\[dropin\] self-test' "$log" || echo "no self-test line (see $log)"
grep -q '^\[dropin\] self-test: .* FAILED' "$log" && exit 1
right=$(sed -n 's/^\[dropin\] self-test: \([0-9][0-9]*\) of \([0-9][0-9]*\) cases right$/\1 \2/p' "$log")
[ -n "$right" ] && [ "${right% *}" = "${right#* }" ]

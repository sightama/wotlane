#!/bin/sh
# ABOUTME: Proves the x86-64 Linux build (the server's copy of a world fight) computes the same states as this machine's build: one
# ABOUTME: offline AI fight, headless, on build_dev and on build_linux (in its container, tools/linux_copy.sh), compared frame by frame.
set -eu
. "$(dirname "$0")/posix_env.sh"

usage() {
    cat <<EOF
usage: sh tools/linux_bits.sh [--match <spec>] [--players <n>] [--step 1|2] [--seconds <s>] [--out <dir>]
  --match    direct fight (WOTM_MATCH, default 3,1,2,4,5,7,8,10,9: 8 monsters on Tsunopolis, as a world fight)
  --players  WOTM_PLAYERS (default 8)
  --step     fixed step in fields (default 2: 30 Hz)
  --seconds  how long each build runs the fight (default 120); both run unpaced, so the frames both reach are compared
  --out      where the hashes and logs go (default <runtime>/linux_bits_<pid>)
Needs build_dev (sh tools/build_runtime.sh) and build_linux with the same simulation id (sh tools/build_runtime_linux.sh), and Docker.
On a Mac the Linux build runs emulated, several times slower: it reaches fewer frames, which is all the comparison needs. Both runs
are headless and silent with the AI on every seat (WOTM_AIVSAI=1, WOTM_SEED=7). Exit 0 when every compared frame is the same state.
EOF
}

match=3,1,2,4,5,7,8,10,9 players=8 step=2 seconds=120 out=
while [ $# -gt 0 ]; do
    case $1 in --match|--players|--step|--seconds|--out) [ $# -ge 2 ] || { usage >&2; exit 2; } ;; esac
    case $1 in
        -h|--help) usage; exit 0 ;;
        --match) match=$2; shift 2 ;;
        --players) players=$2; shift 2 ;;
        --step) step=$2; shift 2 ;;
        --seconds) seconds=$2; shift 2 ;;
        --out) out=$2; shift 2 ;;
        *) usage >&2; exit 2 ;;
    esac
done
need python3
need docker
rt=$(runtime_dir)
dev=$rt/build_dev/ps2xRuntime
[ -x "$dev/wotm" ] || fail "no $dev/wotm (sh tools/build_runtime.sh)"
[ -x "$rt/build_linux/ps2xRuntime/wotm" ] || fail "no build_linux (sh tools/build_runtime_linux.sh)"
[ "$(cat "$dev/wotm.buildid")" = "$(cat "$rt/build_linux/ps2xRuntime/wotm.buildid")" ] ||
    fail "build_dev and build_linux have different simulation ids (rebuild the older one)"
rt=$(cd "$rt" && pwd)   # both games run in the discroot: every path they get is absolute
elf=$rt/discroot/SCUS_971.97
if [ -z "${PS2X_CD_IMAGE:-}" ]; then
    [ -f "$rt/.wotm_iso" ] || fail "no ISO: set PS2X_CD_IMAGE (or run sh tools/setup_runtime.sh)"
    PS2X_CD_IMAGE=$(cat "$rt/.wotm_iso")
fi
case $PS2X_CD_IMAGE in /*) ;; *) PS2X_CD_IMAGE=$PWD/$PS2X_CD_IMAGE ;; esac
[ -n "$out" ] || out=$rt/linux_bits_$$
case $out in /*) ;; *) out=$PWD/$out ;; esac
mkdir -p "$out"

export PS2X_CD_IMAGE PS2X_SKIP_MOVIES=1 PS2X_SKIP_CMOVIE=1 WOTM_HEADLESS=1 WOTM_MUTE=1 WOTM_SETTINGS=0 WOTM_AIVSAI=1 WOTM_SEED=7
export WOTM_MATCH=$match WOTM_PLAYERS=$players WOTM_FIXEDSTEP=$step
pid=
trap '[ -z "$pid" ] || kill "$pid" 2>/dev/null || true' EXIT
trap 'exit 130' INT TERM
run() {   # <name> <program>: the fight for $seconds, its hashes in <out>/<name>.hash, its stderr in <out>/<name>.err.log
    echo "== $1 ($seconds s)"
    (cd "$rt/discroot" && export WOTM_STATEHASH="$out/$1.hash" && exec "$2" "$elf" 2>"$out/$1.err.log" >/dev/null) &
    pid=$!
    i=0
    while [ "$i" -lt "$seconds" ] && kill -0 "$pid" 2>/dev/null; do sleep 1; i=$((i + 1)); done
    kill "$pid" 2>/dev/null || true
    wait "$pid" 2>/dev/null || true
    pid=
    grep '^\[headless\]' "$out/$1.err.log" | tail -n 1 || true
}
run mac "$dev/wotm"
run linux "$REPO/tools/linux_copy.sh"
echo "== states, frame by frame"
diff=$(python3 "$REPO/tools/statediff.py" "$out/mac.hash" "$out/linux.hash" || true)
echo "$diff"
case $diff in "identical for 0 frames"*) fail "no frame to compare (see $out/linux.err.log)" ;; identical*) echo "PASSED  the same state on every compared frame" ;; *) fail "the builds differ (logs in $out)" ;; esac

#!/bin/sh
# ABOUTME: Checks that the big-map gate arms only in the 128 MB Linux copy build: build_linux128 turns it on, build_linux (64 MB) refuses
# ABOUTME: the big map. Each runs in its container (tools/linux_copy.sh), offline, headless and muted. Exit 0 when both hold.
set -eu
. "$(dirname "$0")/posix_env.sh"

usage() {
    cat <<EOF
usage: sh tools/linux_bigmap_check.sh [--seconds <s>] [--out <folder>]
  --seconds  how long each game runs (default 150: the container under Rosetta boots slowly)
  --out      where the logs go (default a new temporary folder)
Needs both Linux builds: sh tools/build_runtime_linux.sh and sh tools/build_runtime_linux.sh --ram 128. Each plays an AI vs AI fight
on stock CENTRAL with WOTM_BIGMAP=1 (the gate asked for, no mod needed). Expected:
  build_linux128: "[bigmap] on" (the moved tables in place) and fight frames ("[headless] fight frame");
  build_linux:    "[bigmap] ERROR ... refusing" (64 MB has no room for the moved tables) and no "[bigmap] on".
Run it under heavy-run.
EOF
}
seconds=150 out=
while [ $# -gt 0 ]; do
    case $1 in --seconds|--out) [ $# -ge 2 ] || { usage >&2; exit 2; } ;; esac
    case $1 in
        -h|--help) usage; exit 0 ;;
        --seconds) seconds=$2; shift 2 ;;
        --out) out=$2; shift 2 ;;
        *) usage >&2; exit 2 ;;
    esac
done
need docker gtimeout
rt=$(runtime_dir)
for b in build_linux build_linux128; do
    [ -x "$rt/$b/ps2xRuntime/wotm" ] || fail "no $rt/$b/ps2xRuntime/wotm (sh tools/build_runtime_linux.sh$([ $b = build_linux ] || echo ' --ram 128'))"
done
[ -f "$rt/.wotm_iso" ] || fail "no $rt/.wotm_iso (sh tools/setup_runtime.sh)"
[ -n "$out" ] || out=$(mktemp -d "${TMPDIR:-/tmp}/linux_bigmap.XXXXXX")
mkdir -p "$out"
out=$(cd "$out" && pwd)

run() {   # run <build>: the game's stderr in $out/<build>.err.log
    (
        cd "$rt/discroot"
        export LINUX_COPY_BUILD=$1 PS2X_CD_IMAGE="$(cat "$rt/.wotm_iso")" PS2X_SKIP_MOVIES=1 PS2X_SKIP_CMOVIE=1 WOTM_HEADLESS=1 \
            WOTM_MUTE=1 WOTM_SETTINGS=0 WOTM_AIVSAI=1 WOTM_SEED=7 WOTM_MATCH=3,1,1 WOTM_FIXEDSTEP=2 WOTM_BIGMAP=1
        gtimeout "$seconds" sh "$REPO/tools/linux_copy.sh" "$rt/discroot/SCUS_971.97"
    ) >/dev/null 2>"$out/$1.err.log" || true
}
bad=0
run build_linux128
log=$out/build_linux128.err.log
if grep -q '^\[bigmap\] on' "$log" && grep -q '^\[headless\] fight frame' "$log"; then
    echo "ok      build_linux128 arms the gate and fights: $(grep -m1 '^\[bigmap\] on' "$log" | cut -c1-110)"
else
    echo "FAILED  build_linux128 did not arm the gate and fight ($(grep -m1 '^\[bigmap\]' "$log" | cut -c1-140))"
    bad=$((bad + 1))
fi
run build_linux
log=$out/build_linux.err.log
if grep -q '^\[bigmap\] ERROR: .*refusing' "$log" && ! grep -q '^\[bigmap\] on' "$log"; then
    echo "ok      build_linux (64 MB) refuses the big map: $(grep -m1 '^\[bigmap\] ERROR' "$log" | cut -c1-140)"
else
    echo "FAILED  build_linux (64 MB) did not refuse the big map ($(grep -m1 '^\[bigmap\]' "$log" | cut -c1-140))"
    bad=$((bad + 1))
fi
echo "$bad failed (logs: $out)"
[ "$bad" -eq 0 ]

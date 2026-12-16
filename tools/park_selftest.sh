#!/bin/sh
# ABOUTME: Offline checks of parked seats (WOTM_NETPARK, docs/investigacoes/2026-12-07/world-bots-off/README.md section 4) under the
# ABOUTME: rollback synctest: seats joining, leaving and coming back, seat 1 leaving and rejoining, and a seat parking mid-grab both ways.
set -eu
. "$(dirname "$0")/posix_env.sh"

usage() {
    cat <<EOF
usage: sh tools/park_selftest.sh [--build <dir>] [--out <dir>]
  --build  build folder inside the runtime folder (default build_dev; sh tools/build_runtime.sh)
  --out    where the logs go (default <runtime>/park_selftest_<pid>)
Runs tools/synctest.sh (30 Hz, 2 frames back at every frame) on an 8-seat parked fight with a WOTM_SEATPLAN per case and checks the
game's [world] and [grab] lines:
  joins    seats 5 to 8 join, leave and come back: each unparks with its special weapon and parks again on its frame
  seat1    seat 1 leaves at 601 and comes back at 900 (through playerInit): it parks and unparks on those frames
  holder   seat 5 grabs seat 1 at frame 900 (WOTM_GRABTEST) and parks at 931: it lets go, both are free on frame 932
  victim   seat 1 grabs seat 5 at frame 900 and seat 5 parks at 931: seat 1 lets go, both are free on frame 932
Every case also needs its synctest checks with no mismatch. Prints one line per check; exit status 0 when every check passes.
EOF
}

build=build_dev out=
while [ $# -gt 0 ]; do
    case $1 in --build|--out) [ $# -ge 2 ] || { usage >&2; exit 2; } ;; esac
    case $1 in
        -h|--help) usage; exit 0 ;;
        --build) build=$2; shift 2 ;;
        --out) out=$2; shift 2 ;;
        *) usage >&2; exit 2 ;;
    esac
done
rt=$(runtime_dir)
[ -n "$out" ] || out=$rt/park_selftest_$$
mkdir -p "$out"

status=0
check() {   # <text> <0 passed / 1 failed>
    if [ "$2" -eq 0 ]; then echo "ok      $1"; else echo "FAILED  $1"; status=1; fi
}
has() { if grep -qE "$1" "$2" 2>/dev/null; then echo 0; else echo 1; fi; }   # <regex> <file>: 0 when a line matches

run() {   # <case> [VAR=value...]: an 8-seat parked fight (seat 1 the AI, seats 2 to 8 bot seats) with that plan; log <out>/<case>.err.log
    name=$1
    shift
    sh "$REPO/tools/synctest.sh" --build "$build" --match 3,1,2,4,5,7,8,9,1 --step 2 --seconds 60 --log "$out/$name.err.log" \
        WOTM_PLAYERS=8 WOTM_NETBOTS=1,2,3,4,5,6,7 WOTM_NETPARK=1 WOTM_GRABLOG=1 "$@" >"$out/$name.out" 2>&1 || true
    summary=$(grep '^summary:' "$out/$name.out" | tail -n 1)
    case $summary in
        "summary: 0 checks"*) d=1 ;;
        *" 0 mismatch line(s)") d=0 ;;
        *) d=1 ;;
    esac
    check "$name: synctest with no mismatch (${summary#summary: })" $d
}

echo "== joins: seats 5 to 8 join, leave and come back"
run joins WOTM_SEATPLAN=5:150-850,6:250-500,7:350-850,8:450-700,6:600-850
log=$out/joins.err.log
for s in 5 6 7 8; do
    check "joins: seat $s unparked with its special weapon" "$(has "^\[world\] seat $s unparked \(a player takes it\) from frame [0-9]+ \(special weapon [1-9]" "$log")"
done
check "joins: seat 6 parked on leaving (frame 501) and unparked on coming back (frame 600)" \
    "$(if grep -q '^\[world\] seat 6 parked from frame 501 ' "$log" && grep -q '^\[world\] seat 6 unparked (a player takes it) from frame 600 ' "$log"; then echo 0; else echo 1; fi)"

echo "== seat1: seat 1 leaves and comes back"
run seat1 WOTM_SEATPLAN=1:0-600,1:900-1700
log=$out/seat1.err.log
check "seat1: parked from frame 601" "$(has '^\[world\] seat 1 parked from frame 601 ' "$log")"
check "seat1: unparked from frame 900" "$(has '^\[world\] seat 1 unparked \(a player takes it\) from frame 900 ' "$log")"

echo "== holder: a seat parks while holding another"
run holder WOTM_SEATPLAN=5:100-930 WOTM_GRABTEST=5:1:900
log=$out/holder.err.log
check "holder: the grab took (seat 5 holding, seat 1 held)" \
    "$(if grep -q '^\[grab\] seat 5 from frame 900: holding' "$log" && grep -q '^\[grab\] seat 1 from frame 900: held' "$log"; then echo 0; else echo 1; fi)"
check "holder: seat 5 let go as it parked" "$(has '^\[world\] seat 5 parked from frame 931 \(.*let go of the monster it held\)' "$log")"
check "holder: seat 1 free on the next frame" "$(has '^\[grab\] seat 1 from frame 932: free' "$log")"

echo "== victim: a seat parks while held"
run victim WOTM_SEATPLAN=5:100-930 WOTM_GRABTEST=1:5:900
log=$out/victim.err.log
check "victim: the grab took (seat 1 holding, seat 5 held)" \
    "$(if grep -q '^\[grab\] seat 1 from frame 900: holding' "$log" && grep -q '^\[grab\] seat 5 from frame 900: held' "$log"; then echo 0; else echo 1; fi)"
check "victim: seat 5 was let go as it parked" "$(has '^\[world\] seat 5 parked from frame 931 \(.*let go by the monster holding it\)' "$log")"
check "victim: seat 1 free on the next frame" "$(has '^\[grab\] seat 1 from frame 932: free' "$log")"

echo "logs: $out"
exit $status

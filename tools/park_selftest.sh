#!/bin/sh
# ABOUTME: Offline checks of parked seats (WOTM_NETPARK, docs/investigacoes/2026-12-07/world-bots-off/README.md section 4) under the
# ABOUTME: rollback synctest: a solo start filling to 8, seats joining and leaving, seat 1 rejoining, parking mid-grab, and 16 seats.
set -eu
. "$(dirname "$0")/posix_env.sh"

usage() {
    cat <<EOF
usage: sh tools/park_selftest.sh [--build <dir>] [--out <dir>]
  --build  build folder inside the runtime folder (default build_dev; sh tools/build_runtime.sh)
  --out    where the logs go (default <runtime>/park_selftest_<pid>)
Runs tools/synctest.sh (30 Hz, 2 frames back at every frame) on an 8-seat parked fight whose game has 1 player (a solo start,
WOTM_NETPARK=1: seat 1, the AI, and seven pad seats) with a WOTM_SEATPLAN per case and checks the game's [world], [multi] and [grab] lines:
  humans2  seat 2 joins: 2 humans
  humans5  seats 2 to 5 join: 5 humans
  solo8    seats 2 to 8 join, filling the fight: each unparks with its special weapon, its pad drives it and it moves
  two      a start of 2 (WOTM_NETPARK=2: seats 1 and 2 the game's players): seats 3 to 8 join
  joins    seats 5 to 8 join, leave and come back: each unparks with its special weapon and parks again on its frame
  seat1    seat 1 leaves at 601 and comes back at 900 (through playerInit): it parks and unparks on those frames
  holder   seat 5 grabs seat 1 at frame 900 (WOTM_GRABTEST) and parks at 931: it lets go, both are free on frame 932
  victim   seat 1 grabs seat 5 at frame 900 and seat 5 parks at 931: seat 1 lets go, both are free on frame 932
  sixteen  16 seats, whose game keeps 4 players for its 12 AIs (WOTM_NETPARK=4): seats 5 to 16 join, seats 2 to 4 stay parked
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

# <case> [VAR=value...]: an 8-seat parked fight (seat 1 the AI, seats 2 to 8 bot seats) with that plan (a VAR after the defaults wins);
# log <out>/<case>.err.log. $match: the monsters and the stage (default 8 monsters)
run() {
    name=$1
    shift
    sh "$REPO/tools/synctest.sh" --build "$build" --match "${match:-3,1,2,4,5,7,8,9,1}" --step 2 --seconds 60 --log "$out/$name.err.log" \
        WOTM_PLAYERS=8 WOTM_NETBOTS=1,2,3,4,5,6,7 WOTM_NETPARK=1 WOTM_GRABLOG=1 "$@" >"$out/$name.out" 2>&1 || true
    summary=$(grep '^summary:' "$out/$name.out" | tail -n 1)
    case $summary in
        "summary: 0 checks"*) d=1 ;;
        *" 0 mismatch line(s)") d=0 ;;
        *) d=1 ;;
    esac
    check "$name: synctest with no mismatch (${summary#summary: })" $d
}

# each of seats <from> to <to> of the case's log unparked with its special weapon, became a player's, and its pad moved its monster
joined() {   # <case> <from> <to>
    s=$2
    while [ "$s" -le "$3" ]; do
        check "$1: seat $s unparked with its special weapon" \
            "$(has "^\[world\] seat $s unparked \(a player takes it\) from frame [0-9]+ \(special weapon [1-9]" "$out/$1.err.log")"
        check "$1: seat $s a player's" "$(has "^\[multi\] seat $s: a player's from frame [0-9]+" "$out/$1.err.log")"
        check "$1: seat $s moved by its pad" "$(has "^\[multi\] player $s moved [1-9][0-9]* units" "$out/$1.err.log")"
        s=$((s + 1))
    done
}

echo "== humans2: a solo start, seat 2 joins"
run humans2 WOTM_SEATPLAN=2:150-1700
check "humans2: the game has 1 player" "$(has '^\[world\] parked seats: .*the game has 1 player' "$out/humans2.err.log")"
joined humans2 2 2

echo "== humans5: a solo start, seats 2 to 5 join"
run humans5 WOTM_SEATPLAN=2:150-1700,3:250-1700,4:350-1700,5:450-1700
joined humans5 2 5

echo "== solo8: a solo start fills the fight, seats 2 to 8 join"
run solo8 WOTM_SEATPLAN=2:150-1700,3:200-1700,4:250-1700,5:300-1700,6:350-1700,7:400-1700,8:450-1700
joined solo8 2 8
check "solo8: each seat's monster slot is its own (the fight book counts by slot, the score goes out by seat)" \
    "$(has '^\[world\] each seat'"'"'s monster slot \(seat:slot\): 1:0 2:1 3:2 4:3 5:4 6:5 7:6 8:7$' "$out/solo8.err.log")"

echo "== two: a start of 2, seats 3 to 8 join"
run two WOTM_NETPARK=2 WOTM_NETBOTS=2,3,4,5,6,7 WOTM_SEATPLAN=3:150-1700,4:250-1700,5:350-1700,6:450-1700,7:550-1700,8:650-1700
check "two: the game has 2 players" "$(has '^\[world\] parked seats: .*the game has 2 player' "$out/two.err.log")"
joined two 3 8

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

echo "== sixteen: 16 seats keep 4 game players, seats 5 to 16 join"
match=3,1,2,4,5,7,8,9,3,1,2,4,5,7,8,9,1 run sixteen WOTM_PLAYERS=16 WOTM_NETPARK=4 WOTM_NETBOTS=1,2,3,4,5,6,7,8,9,10,11,12,13,14,15 \
    WOTM_SEATPLAN=5:150-1700,6:200-1700,7:250-1700,8:300-1700,9:350-1700,10:400-1700,11:450-1700,12:500-1700,13:550-1700,14:600-1700,15:650-1700,16:700-1700
joined sixteen 5 16
check "sixteen: seats 2 to 4 never unparked" "$(if grep -qE '^\[world\] seat [234] unparked' "$out/sixteen.err.log"; then echo 1; else echo 0; fi)"

echo "logs: $out"
exit $status

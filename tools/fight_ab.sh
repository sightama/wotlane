#!/bin/sh
# ABOUTME: A/B of a change to the translated game or the runtime: on one build, records an 8-monster and a 16-monster headless fight's
# ABOUTME: per-frame state hashes and frame cost; --compare then checks two recordings hold the same state on every frame both reached.
set -eu
. "$(dirname "$0")/posix_env.sh"

usage() {
    cat <<EOF
usage: sh tools/fight_ab.sh --build <dir> --out <folder> [--seconds <s>]
       sh tools/fight_ab.sh --compare <folder A> <folder B>
  --build    build folder inside the runtime folder (build_dev, build_server...)
  --out      where the recording goes: <n>.hash and <n>.hash.err.log (the hashed run), <n>.ram.bin (the whole runtime RAM at frame
             $DUMP of that run, WOTM_STATEDUMP: 64 or 128 MB, past the 32 MB the hash covers), <n>.cost.txt (tools/headless_cost.sh)
  --seconds  how long each run lasts (default 60)
  --compare  for 8 and 16: the first frame whose state differs (tools/statediff.py, over the frames both runs reached), whether the
             two RAM dumps are the same byte for byte, and the two median costs; exit 1 when either differs or a recording is missing
The fights: 8 monsters (3,1,2,4,5,7,8,10,9, 8 players) and 16 (3,1,2,4,5,7,8,9,10,11,3,1,2,4,5,7,1, 4 players), AI on every seat,
WOTM_SEED=7, step 2 (30 Hz), headless and silent. The hashed run and the cost run are separate (the hash reads 32 MB a frame). Run it
under heavy-run --exclusive: the costs are only comparable on a quiet machine.
EOF
}

FIGHTS='8:3,1,2,4,5,7,8,10,9:8 16:3,1,2,4,5,7,8,9,10,11,3,1,2,4,5,7,1:4'
DUMP=1200   # the fight frame whose RAM the hashed run dumps (WOTM_STATEDUMP; both fights reach it in seconds)

if [ "${1:-}" = --compare ]; then
    [ $# -eq 3 ] || { usage >&2; exit 2; }
    a=$2 b=$3 bad=0
    for f in $FIGHTS; do
        n=${f%%:*}
        [ -s "$a/$n.hash" ] && [ -s "$b/$n.hash" ] || { echo "$n monsters: missing $a/$n.hash or $b/$n.hash"; bad=1; continue; }
        echo "== $n monsters"
        python3 "$REPO/tools/statediff.py" "$a/$n.hash" "$b/$n.hash" || bad=1
        if [ -s "$a/$n.ram.bin" ] && [ -s "$b/$n.ram.bin" ]; then
            if cmp -s "$a/$n.ram.bin" "$b/$n.ram.bin"; then
                echo "whole RAM at frame $DUMP: identical ($(wc -c <"$a/$n.ram.bin" | tr -d ' ') bytes)"
            else
                echo "whole RAM at frame $DUMP: $(cmp "$a/$n.ram.bin" "$b/$n.ram.bin" 2>&1 | head -n 1)"
                bad=1
            fi
        else
            echo "whole RAM at frame $DUMP: missing $a/$n.ram.bin or $b/$n.ram.bin"
            bad=1
        fi
        for d in "$a" "$b"; do echo "  $d: $(grep '^median:' "$d/$n.cost.txt" 2>/dev/null || echo 'no cost')"; done
    done
    exit $bad
fi

build= out= seconds=60
while [ $# -gt 0 ]; do
    case $1 in --build|--out|--seconds) [ $# -ge 2 ] || { usage >&2; exit 2; } ;; esac
    case $1 in
        -h|--help) usage; exit 0 ;;
        --build) build=$2; shift 2 ;;
        --out) out=$2; shift 2 ;;
        --seconds) seconds=$2; shift 2 ;;
        *) usage >&2; exit 2 ;;
    esac
done
[ -n "$build" ] && [ -n "$out" ] || { usage >&2; exit 2; }
rt=$(runtime_dir)
exe=$rt/$build/ps2xRuntime/wotm
[ -x "$exe" ] || fail "no $exe (sh tools/build_runtime.sh $build)"
mkdir -p "$out"
out=$(cd "$out" && pwd)   # the game runs in discroot: every path it gets is absolute
for f in $FIGHTS; do
    n=${f%%:*} rest=${f#*:}
    match=${rest%%:*} players=${rest#*:}
    rm -f "$out/$n.hash" "$out/$n.ram.bin" "$rt/discroot/state_$DUMP.bin"
    echo "== $n monsters ($build): hashed run"
    sh "$REPO/tools/headless_cost.sh" --exe "$exe" --match "$match" --players "$players" --seconds "$seconds" \
        --log "$out/$n.hash.err.log" "WOTM_STATEHASH=$out/$n.hash" "WOTM_STATEDUMP=$DUMP" | grep '^median:' || true
    [ -s "$out/$n.hash" ] || fail "no state hashes in $out/$n.hash (see $out/$n.hash.err.log)"
    [ -s "$rt/discroot/state_$DUMP.bin" ] || fail "no RAM dump at frame $DUMP (see $out/$n.hash.err.log)"
    mv "$rt/discroot/state_$DUMP.bin" "$out/$n.ram.bin"
    echo "== $n monsters ($build): cost run"
    sh "$REPO/tools/headless_cost.sh" --exe "$exe" --match "$match" --players "$players" --seconds "$seconds" \
        --log "$out/$n.cost.err.log" >"$out/$n.cost.txt"
    grep '^median:' "$out/$n.cost.txt" || fail "no cost (see $out/$n.cost.txt)"
done

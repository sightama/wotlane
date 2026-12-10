#!/bin/sh
# ABOUTME: Checks the copy's thin-stream recording thread: every frame it records must be byte for byte what the game thread records
# ABOUTME: (WOTM_THIN_CHECKTHREAD), and the game's state hashes must be the same as with the recording on the game thread (WOTM_THIN_RECORDSYNC).
set -eu
. "$(dirname "$0")/posix_env.sh"

usage() {
    cat <<EOF
usage: sh tools/thin_record_check.sh [--seats <n>] [--seconds <s>] [--out <dir>]
  --seats    the fight's seats, all followed (default 16)
  --seconds  length of each run (default 60)
  --out      folder for the logs and state hashes (default <runtime>/thinrecord/<date_time>)
Two tools/headless_cost.sh runs of the same AI-only fight (WOTM_SEED=7, 30 Hz) as the server's copy with every seat followed and no match:
  1. WOTM_THIN_CHECKTHREAD=1: the recording thread records each seat's frame, the game thread records it too, and the
     "[thin] recording thread" lines count the frames that differ (a frame the thread read while the game thread changed it)
  2. WOTM_THIN_RECORDSYNC=1: every frame recorded on the game thread, as before the thread
and tools/statediff.py compares the two runs' state hashes (WOTM_STATEHASH) over the frames both reached. Exit status 0 when frames were
checked, none differed and the state hashes are identical.
EOF
}
seats=16 seconds=60 out=
while [ $# -gt 0 ]; do
    case $1 in
        -h|--help) usage; exit 0 ;;
        --seats|--seconds|--out) [ $# -ge 2 ] || fail "$1 needs a value (see --help)" ;;
        *) usage >&2; exit 2 ;;
    esac
    case $1 in
        --seats) seats=$2 ;;
        --seconds) seconds=$2 ;;
        --out) out=$2 ;;
    esac
    shift 2
done
rt=$(runtime_dir)
[ -n "$out" ] || out=$rt/thinrecord/$(date +%Y%m%d_%H%M%S)
case $out in /*) ;; *) out=$PWD/$out ;; esac
mkdir -p "$out"
match=$(printf '%s\n' "3,1,2,4,5,7,8,10,11,3,1,2,4,5,7,8" | cut -d, -f1-"$seats" | sed 's/$/,9/')
mask=$(awk -v n="$seats" 'BEGIN { m = 0; for (i = 1; i < n; i++) m += 2 ^ i; printf "0x%X", m }')
common="WOTM_LOCALPLAYER=1 WOTM_THIN_STREAM=1 WOTM_THIN_SEATS=$mask"
# shellcheck disable=SC2086
sh "$REPO/tools/headless_cost.sh" --match "$match" --players "$seats" --seconds "$seconds" --log "$out/thread.log" $common \
    WOTM_THIN_CHECKTHREAD=1 WOTM_STATEHASH="$out/thread.hash" | grep '^median:' || true
# shellcheck disable=SC2086
sh "$REPO/tools/headless_cost.sh" --match "$match" --players "$seats" --seconds "$seconds" --log "$out/sync.log" $common \
    WOTM_THIN_RECORDSYNC=1 WOTM_STATEHASH="$out/sync.hash" | grep '^median:' || true

ok=1
checked=$(sed -n 's/^\[thin\] recording thread: \([0-9]*\) frames checked.*/\1/p' "$out/thread.log" | awk '{ s += $1 } END { print s + 0 }')
differ=$(sed -n 's/^\[thin\] recording thread: .* \([0-9]*\) differ.*/\1/p' "$out/thread.log" | awk '{ s += $1 } END { print s + 0 }')
echo "recording thread: $checked frames checked against the game thread's, $differ differ"
[ "$checked" -gt 0 ] && [ "$differ" -eq 0 ] || ok=0
grep -q '^\[thin\] recording thread' "$out/sync.log" && { echo "the run with WOTM_THIN_RECORDSYNC=1 used the thread"; ok=0; }
if [ -s "$out/thread.hash" ] && [ -s "$out/sync.hash" ]; then
    python3 "$REPO/tools/statediff.py" "$out/thread.hash" "$out/sync.hash" || ok=0
else
    echo "no state hash file (see $out/*.log)"
    ok=0
fi
[ "$ok" -eq 1 ] && echo "PASS" || { echo "FAIL (logs in $out)"; exit 1; }

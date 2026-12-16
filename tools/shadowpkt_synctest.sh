#!/bin/sh
# ABOUTME: Red/green proof of the psObjectCull shadow packet guard (native/wotm_shadowpkt.hpp): rollback's synctest on a dense big-map
# ABOUTME: fight with the guard off (WOTM_SHADOWGUARD=0: must freeze or mismatch) and on (must pass, with the guard firing).
set -eu
. "$(dirname "$0")/posix_env.sh"

usage() {
    cat <<EOF
usage: sh tools/shadowpkt_synctest.sh --mods <folder> [--match <spec>] [--seconds <s>] [--build <dir>] [--out <folder>]
  --mods     a mods folder with a stage dense enough to fill a shadow packet (the full Maua patch: upstream's mods/MauaClaude,
             not in this repo); it goes to the game as WOTM_MODS
  --match    direct fight (default 3,1,@mauac: one player under the AI against one AI on the Maua stage)
  --seconds  how long each run lasts (default 90)
  --build    build folder inside the runtime folder (default build_server: the 128 MB build the big-map gate needs)
  --out      where the two logs go (default a new temporary folder)
Both runs: sh tools/synctest.sh --back 2 --step 1 with WOTM_BIGMAP=1, seed 7, no sound, hidden window. Expected:
  guard off: the fight freezes (no synctest cost line, which comes every 300 fight frames) or the synctest logs a MISMATCH;
  guard on:  cost lines, no MISMATCH, and at least one "[wotm] shadow packet full" line.
Exit status 0 when both hold. Run it under heavy-run.
EOF
}

mods= match=3,1,@mauac seconds=90 build=build_server out=
while [ $# -gt 0 ]; do
    case $1 in --mods|--match|--seconds|--build|--out) [ $# -ge 2 ] || { usage >&2; exit 2; } ;; esac
    case $1 in
        -h|--help) usage; exit 0 ;;
        --mods) mods=$2; shift 2 ;;
        --match) match=$2; shift 2 ;;
        --seconds) seconds=$2; shift 2 ;;
        --build) build=$2; shift 2 ;;
        --out) out=$2; shift 2 ;;
        *) usage >&2; exit 2 ;;
    esac
done
[ -n "$mods" ] && [ -d "$mods" ] || { usage >&2; fail "--mods <folder> is needed"; }
mods=$(cd "$mods" && pwd)
[ -n "$out" ] || out=$(mktemp -d "${TMPDIR:-/tmp}/shadowpkt-synctest.XXXXXX")
mkdir -p "$out"
out=$(cd "$out" && pwd)

run() {   # run <name> [VAR=value]: synctest.sh's exit status
    sh "$REPO/tools/synctest.sh" --back 2 --step 1 --match "$match" --seconds "$seconds" --build "$build" --log "$out/$1.err.log" \
        WOTM_BIGMAP=1 WOTM_MODS="$mods" "${2:-WOTM_SHADOWGUARD=1}" > "$out/$1.txt" 2>&1
}

status=0
run off WOTM_SHADOWGUARD=0 && off=0 || off=$?
offChecks=$(sed -n 's/^summary: \([0-9]*\) checks.*/\1/p' "$out/off.txt")
offMismatch=$(grep -c '^\[synctest\] MISMATCH' "$out/off.err.log" || true)
if [ "$off" -ne 0 ] && { [ "${offChecks:-0}" -eq 0 ] || [ "$offMismatch" -gt 0 ]; }; then
    echo "ok      guard off: the fight breaks ($offChecks checks, $offMismatch mismatch line(s))"
else
    echo "FAILED  guard off: the fight ran clean ($offChecks checks, $offMismatch mismatch line(s)); this stage does not fill a shadow packet"
    status=1
fi
run on && on=0 || on=$?
onChecks=$(sed -n 's/^summary: \([0-9]*\) checks.*/\1/p' "$out/on.txt")
fired=$(grep -c '^\[wotm\] shadow packet full' "$out/on.err.log" || true)
if [ "$on" -eq 0 ] && [ "$fired" -gt 0 ]; then
    echo "ok      guard on: $onChecks checks, no mismatch, $fired guard line(s)"
else
    echo "FAILED  guard on: synctest exit $on, $onChecks checks, $fired guard line(s)"
    status=1
fi
echo "logs: $out (off.err.log, on.err.log)"
exit "$status"

#!/bin/sh
# ABOUTME: Proof that mod PNG textures never reach the simulation: the same seeded fights (headless, or drawing in a hidden window) with
# ABOUTME: the repo's mods and with their PNG textures removed must hash the same on every frame (tools/statediff.py). Exit 0 if all match.
set -eu
. "$(dirname "$0")/posix_env.sh"

usage() {
    cat <<EOF
usage: sh tools/texmods_proof.sh [--exe <wotm>] [--out <folder>] [--seconds <s>] [--draw]
  --exe      the game to run (default: <runtime>/build_dev/ps2xRuntime/wotm)
  --out      where the mods copies, logs and hashes go (default: a temporary folder)
  --seconds  length of each fight (default 45)
  --draw     the game draws every frame in a hidden window (WOTM_BACKGROUND=2), so the PNGs are decoded and drawn; default headless
Runs each fight twice with WOTM_SEED=7: WOTM_MODS=<copy of the repo's mods>, then the same copy without the PNGs the texture index
takes (names <file>_t<id>.png and the custom monsters' "portrait" files). The state hashes of every frame both runs reach must be
identical. Fights: 8 monsters, Togera against Congar, and Goliath Prime (the mod's portrait PNG) against Congar. Run it under
heavy-run; every game is muted, and with --draw its window stays hidden.
EOF
}
exe='' out='' seconds=45 draw=''
while [ $# -gt 0 ]; do
    case $1 in --exe|--out|--seconds) [ $# -ge 2 ] || { usage >&2; exit 2; } ;; esac
    case $1 in
        -h|--help) usage; exit 0 ;;
        --exe) exe=$2; shift 2 ;;
        --out) out=$2; shift 2 ;;
        --seconds) seconds=$2; shift 2 ;;
        --draw) draw=1; shift ;;
        *) usage >&2; exit 2 ;;
    esac
done
[ -n "$exe" ] || exe=$(runtime_dir)/build_dev/ps2xRuntime/wotm
[ -x "$exe" ] || fail "no game at $exe"
[ -n "$out" ] || out=$(mktemp -d "${TMPDIR:-/tmp}/texmods_proof.XXXXXX")
mkdir -p "$out"
out=$(cd "$out" && pwd)

rm -rf "$out/with" "$out/without"
cp -R "$REPO/mods" "$out/with"
cp -R "$REPO/mods" "$out/without"
removed=$(find "$out/without" -type f \( -iname '*_t[0-9]*.png' -o -iname '*_rtx_t[0-9]*.png' \) -print)
for m in "$out"/without/*/monsters/*/monster.json; do
    [ -f "$m" ] || continue
    p=$(sed -n 's/.*"portrait"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/p' "$m")
    [ -n "$p" ] && [ -f "$(dirname "$(dirname "$(dirname "$m")")")/$p" ] && removed="$removed
$(dirname "$(dirname "$(dirname "$m")")")/$p"
done
[ -n "$removed" ] || fail "the repo's mods hold no PNG texture: nothing to prove"
printf '%s\n' "$removed" | while IFS= read -r f; do [ -n "$f" ] && rm -f "$f"; done
echo "removed in the second run: $(printf '%s\n' "$removed" | grep -c .) PNG(s)"

bad=0
check() { if [ "$1" = ok ]; then echo "ok      $2"; else echo "FAILED  $2"; bad=$((bad + 1)); fi; }
fight() {   # fight <match> <players> <log> [VAR=value...]
    match=$1 players=$2 log=$3
    shift 3
    gtimeout 900 sh "$REPO/tools/headless_cost.sh" --exe "$exe" --match "$match" --players "$players" --seconds "$seconds" --log "$log" "$@" >/dev/null 2>&1 || true
}
[ -n "$draw" ] && set -- WOTM_HEADLESS=0 WOTM_BACKGROUND=2 || set --
for f in m8:3,1,2,4,5,7,8,10,9:8 c2:3,1,1:2 g2:goliath,1,1:2; do
    n=${f%%:*} rest=${f#*:}
    match=${rest%%:*} players=${rest#*:}
    for side in with without; do
        fight "$match" "$players" "$out/$side.$n.err.log" WOTM_SEED=7 "WOTM_MODS=$out/$side" "WOTM_STATEHASH=$out/$side.$n.hash" "$@"
    done
    r=$(python3 "$REPO/tools/statediff.py" "$out/with.$n.hash" "$out/without.$n.hash" 2>&1 | tail -1)
    case $r in identical*) check ok "$n: $r" ;; *) check bad "$n: $r" ;; esac
done
echo "$bad failed (logs: $out)"
[ "$bad" = 0 ]

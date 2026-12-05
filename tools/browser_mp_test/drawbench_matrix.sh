#!/bin/sh
# ABOUTME: Runs drawbench.mjs over the drawing matrix: Chrome, Firefox and Chrome with a 4x CPU throttle, 1 vs 1 and 8 monsters,
# ABOUTME: each configuration its own heavy-run --exclusive piece (about 12 minutes with four variants), the variants alternating within it.
set -eu
usage() {
    cat <<EOF
usage: sh tools/browser_mp_test/drawbench_matrix.sh --out <dir> --variant <name>:<web_dist>[:K=V,K=V] [--variant ...] [--rounds N] [--only <config>]
  --variant  a page and its extra game environment, as drawbench.mjs takes it; repeatable (e.g. base:runtime/web_dist_base,
             all:runtime/web_dist:WOTM_GPUMESH=1,WOTM_GPUDUST=1,WOTM_GPUSIL=1)
  --out      folder for one JSON and one log per configuration
  --rounds   rounds per variant (default 3)
  --only     run one configuration: chrome_1v1, chrome_8m, firefox_1v1, firefox_8m, throttle_1v1, throttle_8m
Each round: 20 s of warm-up, then 30 s measured (at least three of the game's 300-frame lines at 30 Hz). Headless and muted.
EOF
}
out= rounds=3 only=
set --  "$@" --end
while [ "$1" != --end ]; do
    case $1 in
        -h|--help) usage; exit 0 ;;
        --out) out=$2; shift 2 ;;
        --rounds) rounds=$2; shift 2 ;;
        --only) only=$2; shift 2 ;;
        --variant) set -- "$@" --variant "$2"; shift 2 ;;   # kept, after --end, for drawbench
        *) usage >&2; exit 2 ;;
    esac
done
shift   # --end; what is left is the --variant list
[ -n "$out" ] && [ $# -gt 0 ] || { usage >&2; exit 2; }
mkdir -p "$out"
here=$(cd "$(dirname "$0")" && pwd)
for cfg in chrome_1v1 chrome_8m firefox_1v1 firefox_8m throttle_1v1 throttle_8m; do
    [ -z "$only" ] || [ "$only" = "$cfg" ] || continue
    case $cfg in
        chrome_*) b="--browser chrome" ;;
        firefox_*) b="--browser firefox" ;;
        throttle_*) b="--browser chrome --throttle 4" ;;
    esac
    case $cfg in
        *_8m) m="--match 3,1,2,4,5,7,8,9,1 --step 2" ;;
        *) m="--match 3,1,1 --step 1" ;;
    esac
    echo "== $cfg"
    # shellcheck disable=SC2086  # b and m are lists of options
    heavy-run --exclusive -- node "$here/drawbench.mjs" $b $m --rounds "$rounds" --warmup 20 --seconds 30 --json "$out/$cfg.json" "$@" \
        >"$out/$cfg.log" 2>&1 || echo "$cfg failed: see $out/$cfg.log"
    grep '^median' "$out/$cfg.log" || true
done

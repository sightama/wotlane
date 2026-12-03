#!/bin/sh
# ABOUTME: Runs drawbench.mjs over the GPU drawing matrix: Chrome, Firefox and Chrome with a 4x CPU throttle, 1 vs 1 and 8 monsters,
# ABOUTME: each configuration its own heavy-run --exclusive piece (about 10 minutes), the four variants alternating within it.
set -eu
usage() {
    cat <<EOF
usage: sh tools/browser_mp_test/drawbench_matrix.sh --base <web_dist> --branch <web_dist> --out <dir> [--rounds N] [--only <config>]
  --base     the page before (no GPU drawing switches)
  --branch   the page with WOTM_GPUMESH (the variants add WOTM_GPUDUST, then WOTM_GPUSIL)
  --out      folder for one JSON and one log per configuration
  --rounds   rounds per variant (default 3)
  --only     run one configuration: chrome_1v1, chrome_8m, firefox_1v1, firefox_8m, throttle_1v1, throttle_8m
Variants: base, mesh (WOTM_GPUMESH=1), mesh+dust (and WOTM_GPUDUST=1), mesh+dust+sil (and WOTM_GPUSIL=1). Headless and muted.
EOF
}
base= branch= out= rounds=3 only=
while [ $# -gt 0 ]; do
    case $1 in
        -h|--help) usage; exit 0 ;;
        --base) base=$2; shift 2 ;;
        --branch) branch=$2; shift 2 ;;
        --out) out=$2; shift 2 ;;
        --rounds) rounds=$2; shift 2 ;;
        --only) only=$2; shift 2 ;;
        *) usage >&2; exit 2 ;;
    esac
done
[ -n "$base" ] && [ -n "$branch" ] && [ -n "$out" ] || { usage >&2; exit 2; }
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
    heavy-run --exclusive -- node "$here/drawbench.mjs" $b $m --rounds "$rounds" --warmup 20 --seconds 20 --json "$out/$cfg.json" \
        --variant "base:$base" --variant "mesh:$branch:WOTM_GPUMESH=1" --variant "mesh+dust:$branch:WOTM_GPUMESH=1,WOTM_GPUDUST=1" \
        --variant "mesh+dust+sil:$branch:WOTM_GPUMESH=1,WOTM_GPUDUST=1,WOTM_GPUSIL=1" >"$out/$cfg.log" 2>&1 || echo "$cfg failed: see $out/$cfg.log"
    grep '^median' "$out/$cfg.log" || true
done

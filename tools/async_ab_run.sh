#!/bin/sh
# ABOUTME: Interleaved A/B of two built web_dist folders in one headless browser: cost mode runs A, B, A, B ... (the game thread's frame
# ABOUTME: cost from the synctest) and prints a table; hash mode records both builds' per-frame state hashes and compares them.
set -eu
. "$(dirname "$0")/posix_env.sh"

usage() {
    cat <<EOF
usage: sh tools/async_ab_run.sh cost|hash <browser> <match> <siteA> <siteB> [rounds] [minutes or frames]
  cost  <browser> <match> <siteA> <siteB> [rounds=2] [minutes=2]   alternates A and B for that many rounds
  hash  <browser> <match> <siteA> <siteB> [-] [frames=1800]        one run of each, then async_ab_compare.mjs
  browser: chrome, chromium, firefox or webkit (all headless).  match: 3,1,1 (1v1) or 3,1,2,4,5,7,8,9,1 (8 monsters).
  Run it under heavy-run, as one piece of under 15 minutes. Output: <runtime>/async_ab/<label>_<browser>_<mode>_<n>m.log and the table on
  stdout, with the host load average before and after each run (other workers' jobs share this Mac).
EOF
}
case ${1:-} in -h|--help|'') usage; exit 0 ;; esac
[ $# -ge 5 ] || { usage >&2; exit 2; }
mode=$1 browser=$2 match=$3 a=$4 b=$5 rounds=${6:-2} amount=${7:-}
rt=$(runtime_dir)
out=$rt/async_ab
mkdir -p "$out"
tool=$REPO/tools/browser_mp_test/async_ab.mjs
la() { uptime | sed 's/.*load averages*: //'; }

if [ "$mode" = cost ]; then
    minutes=${amount:-2}
    r=1
    while [ "$r" -le "$rounds" ]; do
        for site in "$a" "$b"; do
            echo "round $r $(basename "$site") load before: $(la)"
            node "$tool" --mode cost --browser "$browser" --match "$match" --site "$site" --minutes "$minutes" --out "$out" \
                --label "$(basename "$site")_r$r" | grep "^summary" || echo "no summary for $site round $r"
            echo "   load after: $(la)"
        done
        r=$((r + 1))
    done
elif [ "$mode" = hash ]; then
    frames=${amount:-1800}
    n=$(($(echo "$match" | tr -cd ',' | wc -c)))
    for site in "$a" "$b"; do
        node "$tool" --mode hash --browser "$browser" --match "$match" --site "$site" --frames "$frames" --out "$out" --label "$(basename "$site")"
    done
    node "$REPO/tools/browser_mp_test/async_ab_compare.mjs" "$out/$(basename "$a")_${browser}_hash_${n}m.hash" "$out/$(basename "$b")_${browser}_hash_${n}m.hash"
else
    usage >&2
    exit 2
fi

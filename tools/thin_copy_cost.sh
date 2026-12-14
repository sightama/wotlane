#!/bin/sh
# ABOUTME: Splits the server copy's CPU per frame with thin streams into simulation, seat 1's capture and recording, and the other seats
# ABOUTME: (chase collection and recording), at 8 and 16 seats with the area of interest off and on, by headless_cost.sh runs per setup.
set -eu
. "$(dirname "$0")/posix_env.sh"

usage() {
    cat <<EOF
usage: sh tools/thin_copy_cost.sh [--seats <list>] [--aoi <radius>] [--rounds <n>] [--seconds <s>] [--out <dir>] [VAR=value...]
  --seats    comma list of fight sizes (default 8,16): that many monsters and seats (WOTM_PLAYERS), all AI
  --aoi      the area of interest radius for the last setup (default 1500)
  --rounds   rounds; each runs every setup of every size once, in a rotating order (default 2)
  --seconds  length of each run (default 90)
  --out      folder for the logs and summary.txt (default <runtime>/thincost/<date_time>)
  VAR=value  more environment for every run (e.g. WOTM_THIN_RECORDSYNC=1: the recording on the game thread)
Per fight size, four setups, each a tools/headless_cost.sh run (headless, silent, unpaced, 30 Hz, the copy's view WOTM_LOCALPLAYER=1):
  sim     the game alone: no capture (what a copy without thin clients costs)
  seat1   WOTM_THIN_STREAM=1 with no match: seat 1's frame captured and recorded every frame (nothing is sent)
  all     and every other seat followed (WOTM_THIN_SEATS): game views 2 to 4, chase cameras 5 to 16, each collected and recorded
  aoi     the same with WOTM_THIN_AOI=<radius>
Each line of the summary: the median process CPU per frame (all threads) and frames/s, and from the [thin] lines seat 1's record time
and the other seats' record and chase collection times per frame. Unpaced, as headless_cost.sh measures; a paced copy online costs about
1.6 times its offline frame (docs/investigacoes/2026-12-05/server-sim/README.md). Run it in an exclusive heavy-run slot.
EOF
}
seats=8,16 aoi=1500 rounds=2 seconds=90 out= vars=
while [ $# -gt 0 ]; do
    case $1 in --seats|--aoi|--rounds|--seconds|--out) [ $# -ge 2 ] || fail "$1 needs a value (see --help)" ;; esac
    case $1 in
        -h|--help) usage; exit 0 ;;
        *=*) vars="$vars $1"; shift ;;
        --seats) seats=$2; shift 2 ;;
        --aoi) aoi=$2; shift 2 ;;
        --rounds) rounds=$2; shift 2 ;;
        --seconds) seconds=$2; shift 2 ;;
        --out) out=$2; shift 2 ;;
        *) usage >&2; exit 2 ;;
    esac
done
rt=$(runtime_dir)
[ -n "$out" ] || out=$rt/thincost/$(date +%Y%m%d_%H%M%S)
case $out in /*) ;; *) out=$PWD/$out ;; esac
mkdir -p "$out"
summary=$out/summary.txt
: >"$summary"

match_for() {   # the first n monsters of a fixed rotation (repeats get the next free costume) on Tsunopolis, as headless_cost.sh's default
    printf '%s\n' "3,1,2,4,5,7,8,10,11,3,1,2,4,5,7,8" | cut -d, -f1-"$1" | sed 's/$/,9/'
}
# the mean of the numbers sed expression `expr` takes from the log's lines, past the first such line
mean_of() {
    sed -n "$1" "$2" | awk '{ if (NR > 1) { s += $1; n++ } } END { if (n) printf "%.2f", s / n; else printf "-" }'
}

r=0
while [ "$r" -lt "$rounds" ]; do
    for n in $(printf '%s\n' "$seats" | tr ',' ' '); do
        mask=$(awk -v n="$n" 'BEGIN { m = 0; for (i = 1; i < n; i++) m += 2 ^ i; printf "0x%X", m }')
        setups="sim seat1 all aoi"
        [ $((r % 2)) -eq 1 ] && setups="aoi all seat1 sim"
        for s in $setups; do
            case $s in
                sim) env= ;;
                seat1) env="WOTM_THIN_STREAM=1" ;;
                all) env="WOTM_THIN_STREAM=1 WOTM_THIN_SEATS=$mask" ;;
                aoi) env="WOTM_THIN_STREAM=1 WOTM_THIN_SEATS=$mask WOTM_THIN_AOI=$aoi" ;;
            esac
            log=$out/${n}s_${s}_r$r.log
            # shellcheck disable=SC2086
            res=$(sh "$REPO/tools/headless_cost.sh" --match "$(match_for "$n")" --players "$n" --seconds "$seconds" --log "$log" \
                WOTM_LOCALPLAYER=1 $env $vars | grep '^median:' || echo "median: no [headless] line")
            rec=$(mean_of 's/^\[thin\] stream: .*record \([0-9.]*\) ms.*/\1/p' "$log")
            # other seats: frames drawn, record ms each; chase collections, ms each (per 300 recorded frames)
            other=$(sed -n 's/^\[thin\] other seats: \([0-9]*\) frames drawn, \([0-9.]*\) ms .* \([0-9]*\) chase views collected, \([0-9.]*\) ms each.*/\1 \2 \3 \4/p' "$log" |
                awk '{ if (NR > 1) { rec += $1 * $2 / 300; chase += $3 * $4 / 300; n++ } } END { if (n) printf "%.2f %.2f", rec / n, chase / n; else printf "- -" }')
            echo "$n seats, $s, round $r: ${res#median: }; seat 1 record $rec ms; other seats record ${other% *} ms and chase ${other#* } ms per frame" |
                tee -a "$summary"
        done
    done
    r=$((r + 1))
done
echo "summary: $summary"

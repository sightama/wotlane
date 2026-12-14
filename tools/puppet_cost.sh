#!/bin/sh
# ABOUTME: Measures what a thin client run as a puppet would spend per frame on the game's own animation, particle and debris code
# ABOUTME: (WOTM_ANIMPROF) at 8 and 16 monsters: natively and in Chrome, Firefox, WebKit and Chrome's phone profile, headless and muted.
set -eu
. "$(dirname "$0")/posix_env.sh"

usage() {
    cat <<EOF
usage: sh tools/puppet_cost.sh [--sizes <list>] [--engines <list>] [--rounds <n>] [--seconds <s>] [--site <dir>] [--out <dir>]
  --sizes    comma list of monster counts (default 8,16); 16 runs with WOTM_PLAYERS=16
  --engines  comma list of native, chrome, firefox, webkit, phone (default all): phone is Chrome with --mobile and a 4x CPU throttle
  --rounds   rounds per browser run (default 2)
  --seconds  measured seconds per round (default 30; native runs 90 s)
  --site     the built page (default <runtime>/web_dist)
  --out      folder for the logs and summary.txt (default <runtime>/puppet/<date_time>)
Every run is an AI-only direct fight on Central at 30 Hz (WOTM_FIXEDSTEP=2, WOTM_SEED=7) with WOTM_ANIMPROF=1: the game runs whole, and
the [animprof] lines time the parts a puppet client would run (bone evaluation, animation advance, particles, debris) beside the
game's draw traversal and logic. The summary keeps every [animprof] line of each round (the browsers: drawbench.mjs --show animprof;
native: tools/headless_cost.sh, unpaced, its first line left out as the fight's start), a "no line matching" line where a round had
none, and a FAILED line for a run that failed (the script then exits 1 after the others). Run it in an exclusive heavy-run slot; the
phone profile's throttle is Chrome's CDP emulation.
EOF
}
sizes=8,16 engines=native,chrome,firefox,webkit,phone rounds=2 seconds=30 site= out=
while [ $# -gt 0 ]; do
    case $1 in
        -h|--help) usage; exit 0 ;;
        --sizes|--engines|--rounds|--seconds|--site|--out) [ $# -ge 2 ] || fail "$1 needs a value (see --help)" ;;
        *) usage >&2; exit 2 ;;
    esac
    case $1 in
        --sizes) sizes=$2 ;;
        --engines) engines=$2 ;;
        --rounds) rounds=$2 ;;
        --seconds) seconds=$2 ;;
        --site) site=$2 ;;
        --out) out=$2 ;;
    esac
    shift 2
done
rt=$(runtime_dir)
[ -n "$site" ] || site=$rt/web_dist
[ -n "$out" ] || out=$rt/puppet/$(date +%Y%m%d_%H%M%S)
case $out in /*) ;; *) out=$PWD/$out ;; esac
mkdir -p "$out"
summary=$out/summary.txt
: >"$summary"
need node gtimeout
failed=0

# ran <label> <log> <status>: a failed run goes in the summary and fails the script at the end
ran() {
    [ "$3" -eq 0 ] && return 0
    echo "$1: FAILED (exit $3), see $2" >>"$summary"
    failed=1
}
# kept <label> <what> <lines>: the lines into the summary, or a line saying there was no <what> line
kept() {
    if [ -n "$3" ]; then printf '%s\n' "$3" | sed "s/^/$1: /" >>"$summary"; else echo "$1: no $2 line" >>"$summary"; fi
}

match_for() {   # the first n monsters of a fixed rotation (repeats get the next free costume) on Central
    printf '%s\n' "3,1,2,4,5,7,8,9,10,11,3,1,2,4,5,7" | cut -d, -f1-"$1" | sed 's/$/,1/'
}

for n in $(printf '%s\n' "$sizes" | tr ',' ' '); do
    match=$(match_for "$n")
    players=
    [ "$n" -gt 8 ] && players=$n
    for e in $(printf '%s\n' "$engines" | tr ',' ' '); do
        log=$out/${n}m_$e.log
        case $e in
            native)
                st=0
                gtimeout 300 sh "$REPO/tools/headless_cost.sh" --match "$match" --players "${players:-8}" --seconds 90 --log "$log.err" \
                    WOTM_ANIMPROF=1 >"$log" 2>&1 || st=$?
                ran "$n monsters, native" "$log" "$st"
                kept "$n monsters, native" "[animprof]" "$(grep '^\[animprof\] per frame' "$log.err" 2>/dev/null | tail -n +2)"
                ;;
            chrome|firefox|webkit|phone)
                browser=$e extra=
                [ "$e" = phone ] && browser=chrome extra="--mobile --throttle 4"
                env="--env WOTM_ANIMPROF=1"
                [ -n "$players" ] && env="$env --env WOTM_PLAYERS=$players"
                st=0
                # shellcheck disable=SC2086
                gtimeout 1800 node "$REPO/tools/browser_mp_test/drawbench.mjs" --browser "$browser" $extra --match "$match" --step 2 \
                    --rounds "$rounds" --seconds "$seconds" --variant "base:$site" $env --show animprof >"$log" 2>&1 || st=$?
                ran "$n monsters, $e" "$log" "$st"
                kept "$n monsters, $e" "[animprof]" "$(grep -E '\[animprof\] per frame|no line matching' "$log" | sed 's/^ *[0-9.]*s *//; s/^ *//')"
                kept "$n monsters, $e" "fps" "$(grep -E '^ +base +[0-9.]+ fps' "$log" | sed 's/^ *//')"
                ;;
            *) fail "unknown engine $e" ;;
        esac
    done
done
cat "$summary"
echo "summary: $summary"
exit "$failed"

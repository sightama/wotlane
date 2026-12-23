#!/bin/sh
# ABOUTME: A/B of the server clock in a private lobby (wotm_server --private-clock, #525): the same private match with one friend on a bad
# ABOUTME: link, flag off then on, each under heavy-run; prints each player's first and worst diag windows (window_summary.mjs).
set -eu
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)

usage() {
    cat <<EOF
usage: sh tools/browser_mp_test/private_clock_ab.sh --site <web_dist> --data <web_data> [--rounds 1] [--secs 60] [--rtt 40,40,1500]
                                                     [--browser chrome] [--firefox 0] [--software-gl 0]
                                                     [--server <wotm_server>] [--out <dir>] [--exclusive] [--dry-run]
  A private match of as many players as --rtt has values (the last one the bad link), run as today (lockstep), then with
  --server-clock --private-clock, --rounds times each (off and on in turn). Each run is latency.mjs (muted).
  --site, --data   the web build and the disc files the tabs load (latency.mjs --site/--data)
  --browser        the tabs' browser: chrome (default; visible windows), brave, or chromium (Playwright's, software GL, headless)
  --firefox K      the last K tabs in Playwright's Firefox (latency.mjs --firefox)
  --software-gl K  the K tabs before those in a headless Chromium drawing with software GL: a slow device (latency.mjs --software-gl)
  --dry-run        print the latency.mjs commands, run nothing
  --server         default native/net/build/wotm_server (this checkout's)
  --exclusive      heavy-run --exclusive (timing on a quiet machine); default: one shared slot, off and on back to back
  --out            default runtime/private_clock_ab/<time>: each run's folder (off1, on1, ...) and its window table (off1.txt...)
Prints per run the window table: for the clean players, compare off and on on the first window (lat_ms, wait_ms) and the worst.
EOF
}

site= data= rounds=1 secs=60 rtt=40,40,1500 server=$repo/native/net/build/wotm_server out= exclusive=
browser=chrome firefox=0 softgl=0 dry=
while [ $# -gt 0 ]; do
    case $1 in
        -h|--help) usage; exit 0 ;;
        --site) site=$2; shift 2 ;;
        --data) data=$2; shift 2 ;;
        --rounds) rounds=$2; shift 2 ;;
        --secs) secs=$2; shift 2 ;;
        --rtt) rtt=$2; shift 2 ;;
        --server) server=$2; shift 2 ;;
        --out) out=$2; shift 2 ;;
        --exclusive) exclusive=--exclusive; shift ;;
        --browser) browser=$2; shift 2 ;;
        --firefox) firefox=$2; shift 2 ;;
        --software-gl) softgl=$2; shift 2 ;;
        --dry-run) dry=1; shift ;;
        *) usage >&2; exit 2 ;;
    esac
done
[ -n "$site" ] && [ -n "$data" ] || { usage >&2; exit 2; }
case $browser in chrome | brave | chromium) ;; *) echo "private_clock_ab: --browser: chrome, brave or chromium (got $browser)" >&2; exit 2 ;; esac
[ -n "$dry" ] || [ -x "$server" ] || { echo "private_clock_ab: no $server (sh tools/test_net.sh notest)" >&2; exit 1; }
players=$(echo "$rtt" | tr ',' '\n' | wc -l | tr -d ' ')
[ -n "$out" ] || out=$repo/runtime/private_clock_ab/$(date +%Y%m%d-%H%M%S)
[ -n "$dry" ] || mkdir -p "$out"

r=1
while [ "$r" -le "$rounds" ]; do
    for mode in off on; do
        run=$out/$mode$r
        set --
        [ "$mode" = on ] && set -- --server-arg --server-clock --server-arg --private-clock
        echo "== $mode, round $r ($players players, rtt $rtt, $secs s)"
        if [ -n "$dry" ]; then
            echo "node $here/latency.mjs --players $players --rtt $rtt --secs $secs --browser $browser --firefox $firefox --software-gl $softgl" \
                "--site $site --data $data --server $server $* --out $run"
            continue
        fi
        if ! heavy-run $exclusive -- node "$here/latency.mjs" --players "$players" --rtt "$rtt" --secs "$secs" --browser "$browser" \
            --firefox "$firefox" --software-gl "$softgl" --site "$site" --data "$data" --server "$server" "$@" --out "$run" >"$run.log" 2>&1; then
            tail -20 "$run.log" >&2
            echo "private_clock_ab: the $mode run of round $r failed; full log: $run.log" >&2
            exit 1
        fi
        node "$here/window_summary.mjs" "$run/diag" >"$out/$mode$r.txt" || { echo "private_clock_ab: no summary of $run/diag" >&2; exit 1; }
        cat "$out/$mode$r.txt"
    done
    r=$((r + 1))
done
[ -n "$dry" ] || echo "results: $out"

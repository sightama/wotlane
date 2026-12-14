#!/bin/sh
# ABOUTME: Reproduces the tier-1 rollback design's measurements: felt input delay on the server clock in real Chrome and Firefox, with and
# ABOUTME: without today's rollback (latency.mjs --clock), and the simulated frame's cost at 8 and 16 monsters (scale_measure.sh).
set -eu
REPO=$(cd "$(dirname "$0")/../../../.." && pwd)

usage() {
    cat <<'EOF'
usage: sh docs/investigacoes/2026-12-07/tier1-rollback/measure.sh [--only latency|cost|thin] [--runs <list>] [--site <dir>] [--secs <s>]
                                                                  [--out <dir>] [--one-job] [--dry-run]
  --only     run one part: latency (world fights on the server clock), cost (synctest at 8 and 16 monsters) or thin
  --runs     comma list of the latency runs below to run (default clock_a, clock_rb_a and clock_rbmp_b; clock_b only when named)
  --site     built page (default <runtime>/web_dist); it must come from the same commit as build_dev and native/net/build
  --secs     seconds of presses in each latency run (default 90)
  --out      results folder (default <runtime>/tier1/<date_time>); each run gets its own subfolder and log
  --one-job  everything in one heavy-run slot (one wait in the queue instead of one per run)
  --dry-run  print the runs, run nothing
Needs: runtime/build_dev (the server's copy), native/net/build/wotm_server, the page, runtime/web_data (game.iso, SCUS_971.97).
Every run takes a heavy-run slot (or shares the one of --one-job) and is cut by gtimeout. Browsers are headless and muted, the
native game hidden (WOTM_BACKGROUND=2).

Latency runs (three tabs in the world, 30 Hz, jitter 5 ms; P1 and P2 real Chrome, P3 Firefox):
  clock_a       round trips 20, 60, 150 ms, no rollback (what prod runs)
  clock_rb_a    the same with WOTM_ROLLBACK=3 (today's rollback, its window from measured costs)
  clock_b       round trips 150, 60, 20 ms (Firefox the near one), no rollback (only with --runs; the README has no numbers of it)
  clock_rbmp_b  the same with WOTM_ROLLBACK=3 and WOTM_ROLLBACK_MISPREDICT=1 (every predicted frame rolls back: the worst case)
Cost runs: scale_measure.sh, native, Chromium and Firefox, one round of 8 monsters (WOTM_PLAYERS=8) and one of 16 (WOTM_PLAYERS=16),
the 30 Hz step, synctest 2 frames back.
Thin runs: server_copy.mjs on the server clock, two Chrome members and a thin player holding a seat, 8 and 16 monsters
(--world-monsters); the thin page's kbit/s on the wire.
EOF
}

only='' runs=clock_a,clock_rb_a,clock_rbmp_b site='' secs=90 out='' dry=0 onejob=0
# parse <arguments>: the options into the variables above, checked (a function, so the script keeps its own arguments for --one-job)
parse() {
    while [ $# -gt 0 ]; do
        case $1 in --only|--runs|--site|--secs|--out) [ $# -ge 2 ] || { echo "$1 needs a value" >&2; usage >&2; exit 2; } ;; esac
        case $1 in
            -h|--help) usage; exit 0 ;;
            --only) only=$2; shift 2 ;;
            --runs) runs=$2; shift 2 ;;
            --site) site=$2; shift 2 ;;
            --secs) secs=$2; shift 2 ;;
            --out) out=$2; shift 2 ;;
            --one-job) onejob=1; shift ;;
            --dry-run) dry=1; shift ;;
            *) echo "unknown option: $1" >&2; usage >&2; exit 2 ;;
        esac
    done
    case $only in
        ''|latency|cost|thin) ;;
        *) echo "--only: latency, cost or thin, not '$only'" >&2; exit 2 ;;
    esac
    for r in $(echo "$runs" | tr ',' ' '); do
        case $r in
            clock_a|clock_rb_a|clock_b|clock_rbmp_b) ;;
            *) echo "--runs: clock_a, clock_rb_a, clock_b or clock_rbmp_b, not '$r'" >&2; exit 2 ;;
        esac
    done
}
parse "$@"

# --one-job: this script again inside one heavy-run slot, where the runs' own heavy-run calls (here and in scale_measure.sh) become
# `/usr/bin/env -- <command>`, which runs the command at once
if [ "$onejob" -eq 1 ] && [ "${HEAVY_RUN:-}" != /usr/bin/env ]; then
    exec "${HEAVY_RUN:-$HOME/projects/agent-ops/bin/heavy-run}" -- /usr/bin/env HEAVY_RUN=/usr/bin/env sh "$0" "$@"
fi

rt=$REPO/runtime
[ -n "$site" ] || site=$rt/web_dist
[ -n "$out" ] || out=$rt/tier1/$(date +%Y%m%d_%H%M%S)
heavy=${HEAVY_RUN:-$HOME/projects/agent-ops/bin/heavy-run}
if [ "$dry" -eq 0 ]; then
    [ -x "$heavy" ] || { echo "no heavy-run at $heavy (set HEAVY_RUN)" >&2; exit 2; }
    for tool in gtimeout caffeinate node; do
        command -v "$tool" >/dev/null 2>&1 || { echo "$tool not found (gtimeout: brew install coreutils)" >&2; exit 2; }
    done
    mkdir -p "$out"
fi

# latency_run <name> <rtts> [env...]: one world fight on the server clock, its summary printed and kept in <out>/<name>/
latency_run() {
    name=$1 rtts=$2
    shift 2
    case ",$runs," in *",$name,"*) ;; *) return 0 ;; esac
    envs=''
    for e in "$@"; do envs="$envs --env $e"; done
    cmd="caffeinate -dis gtimeout $((secs + 600)) node '$REPO/tools/browser_mp_test/latency.mjs' --clock --players 3 --browser chrome --firefox 1 \
--rtt $rtts --jitter 5 --secs $secs --site '$site' --out '$out/$name'$envs"
    echo "== $name: $cmd"
    [ "$dry" -eq 1 ] && return 0
    "$heavy" -- sh -c "$cmd" >"$out/$name.log" 2>&1 || echo "$name: exit $? (log: $out/$name.log)"
    sed -n '/^start delay/,$p' "$out/$name.log"
}

if [ -z "$only" ] || [ "$only" = latency ]; then
    latency_run clock_a 20,60,150
    latency_run clock_rb_a 20,60,150 WOTM_ROLLBACK=3
    latency_run clock_b 150,60,20
    latency_run clock_rbmp_b 150,60,20 WOTM_ROLLBACK=3 WOTM_ROLLBACK_MISPREDICT=1
fi

if [ -z "$only" ] || [ "$only" = cost ]; then
    for n in 8 16; do
        cmd="sh '$REPO/tools/scale_measure.sh' --configs $n@2 --rounds 1 --seconds 150 --site '$site' --out '$out/cost_$n' --env WOTM_PLAYERS=$n"
        echo "== cost_$n: $cmd"
        [ "$dry" -eq 1 ] && continue
        sh -c "$cmd" >"$out/cost_$n.log" 2>&1 || echo "cost_$n: exit $? (log: $out/cost_$n.log)"
        tail -n 20 "$out/cost_$n/summary.txt" 2>/dev/null || tail -n 20 "$out/cost_$n.log"
    done
fi

# thin_run <monsters>: two Chrome members and a thin player holding a seat from the start, on the server clock; prints the thin
# spectator page's kbit/s on the wire per 300 frames (results.json "thin")
thin_run() {
    n=$1 extra=''
    [ "$n" -gt 8 ] && extra=" --server-arg=--world-monsters --server-arg=$n"
    cmd="caffeinate -dis gtimeout 900 node '$REPO/tools/browser_mp_test/server_copy.mjs' --site '$site' --data '$rt/web_data' --runtime '$rt' \
--members 2 --browser chrome --clock --thin --thin-player --thin-start --join-after 0 --run 60 --out '$out/thin_$n'$extra"
    echo "== thin_$n: $cmd"
    [ "$dry" -eq 1 ] && return 0
    "$heavy" -- sh -c "$cmd" >"$out/thin_$n.log" 2>&1 || echo "thin_$n: exit $? (log: $out/thin_$n.log)"
    grep -o '"thin": *\[[^]]*\]' "$out/thin_$n/results.json" 2>/dev/null | tr '{' '\n' | grep -o '"kbits":[0-9]*' | tr '\n' ' '
    echo
}

if [ -z "$only" ] || [ "$only" = thin ]; then
    thin_run 8
    thin_run 16
fi
echo "results: $out"

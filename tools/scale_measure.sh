#!/bin/sh
# ABOUTME: Times the simulated frame at several monster counts on native, bundled Chromium and Firefox: rollback synctest runs of AI-only
# ABOUTME: direct fights, interleaved (round by round, engine by engine, counts in a rotating order), each engine round in its own heavy-run slot.
set -eu
. "$(dirname "$0")/posix_env.sh"

usage() {
    cat <<EOF
usage: sh tools/scale_measure.sh [--configs <list>] [--engines <list>] [--rounds <n>] [--seconds <s>] [--stage <n>] [--out <dir>]
                                 [--site <dir>] [--build <dir>] [--env K=V]... [--dry-run]
  --configs  comma list of <monsters>@<step> (default 2@1,2@2,8@2,12@2): step 1 = 60 Hz, 2 = the 30 Hz of 3 or more players online
  --engines  comma list of native, chromium (Playwright's bundled one), firefox (Playwright's) (default all three)
  --rounds   rounds; each round runs every engine once, every config once per engine (default 2)
  --first-round  number of the first round (default 0; resume a cut-off run into the same --out)
  --seconds  length of each run (default 150; the first 300-frame window is dropped by synctest_cost.py)
  --stage    stage (WOTM_MATCH's last field, default 1: Central)
  --out      folder for the logs and summary.txt (default <runtime>/scale/<date_time>)
  --site     built page for the browsers (default <runtime>/web_dist)   --build   native build folder (default build_dev)
  --env      more game environment for every run (repeatable), e.g. WOTM_SCALE16=1 for the measurement build's 13 monsters
  --dry-run  print the runs, run nothing
Monster lists take the first N of 3,1,2,4,5,7,8,9,10,11,3,1,2,4,5,7 (repeats get the next free costume). Every run is AI only,
WOTM_SEED=7, synctest 2 frames back (the redone frames are pure simulation), muted, hidden window or headless browser. More than 8
monsters needs a build that lifts the direct match's 7 AI cap (docs/investigacoes/2026-12-05/scale-measurements/).
Each engine round is one heavy-run job under gtimeout. Prints synctest_cost.py's table per engine and config at the end
(summary.txt); the redone frame column is the simulated frame's cost.
EOF
}

configs=2@1,2@2,8@2,12@2 engines=native,chromium,firefox rounds=2 first=0 seconds=150 stage=1 out= site= build=build_dev dry=0 env=
while [ $# -gt 0 ]; do
    case $1 in --configs|--engines|--rounds|--first-round|--seconds|--stage|--out|--site|--build|--env) [ $# -ge 2 ] || { usage >&2; exit 2; } ;; esac
    case $1 in
        -h|--help) usage; exit 0 ;;
        --configs) configs=$2; shift 2 ;;
        --engines) engines=$2; shift 2 ;;
        --rounds) rounds=$2; shift 2 ;;
        --first-round) first=$2; shift 2 ;;
        --seconds) seconds=$2; shift 2 ;;
        --stage) stage=$2; shift 2 ;;
        --out) out=$2; shift 2 ;;
        --site) site=$2; shift 2 ;;
        --build) build=$2; shift 2 ;;
        --env) env="$env $2"; shift 2 ;;
        --dry-run) dry=1; shift ;;
        *) usage >&2; exit 2 ;;
    esac
done
rt=$(runtime_dir)
[ -n "$out" ] || out=$rt/scale/$(date +%Y%m%d_%H%M%S)
[ -n "$site" ] || site=$rt/web_dist
case $out in /*) ;; *) out=$PWD/$out ;; esac
heavy=${HEAVY_RUN:-$HOME/projects/agent-ops/bin/heavy-run}
[ "$dry" -eq 1 ] || { need gtimeout node; [ -x "$heavy" ] || fail "no heavy-run at $heavy (set HEAVY_RUN)"; mkdir -p "$out"; }

# match_for <n> <stage>: the first n monsters of the fixed rotation, then the stage
match_for() {
    printf '%s\n' "3,1,2,4,5,7,8,9,10,11,3,1,2,4,5,7" | cut -d, -f1-"$1" | sed "s/\$/,$2/"
}

# the configs in the order for round r: rotated by r, so no config always runs first or last
order_for() {
    n=$(printf '%s\n' "$configs" | tr ',' '\n' | grep -c .)
    k=$(( $1 % n ))
    printf '%s\n' "$configs" | tr ',' '\n' | awk -v k="$k" -v n="$n" '{ a[NR - 1] = $0 } END { for (i = 0; i < n; i++) print a[(i + k) % n] }'
}

# one engine round as a single shell command (what heavy-run runs)
round_cmd() {
    eng=$1 r=$2 cmd=
    for c in $(order_for "$r"); do
        m=${c%@*} s=${c#*@}
        match=$(match_for "$m" "$stage")
        log=$out/${eng}_${m}m_step${s}_r${r}.log
        case $eng in
            native) one="gtimeout $((seconds + 120)) sh '$REPO/tools/synctest.sh' --match $match --step $s --seconds $seconds --build $build --log '$log'$env" ;;
            chromium|firefox)
                mins=$(awk -v s="$seconds" 'BEGIN { printf "%.2f", s / 60 }')
                envs=$(for e in $env; do printf " --env %s" "$e"; done)
                one="gtimeout $((seconds + 240)) node '$REPO/tools/browser_mp_test/synctest.mjs' --browser $eng --match $match --step $s --minutes $mins --site '$site'$envs --out '$out/${eng}_${m}m_step${s}_r${r}'" ;;
            *) fail "unknown engine $eng" ;;
        esac
        cmd="$cmd $one > '$out/${eng}_${m}m_step${s}_r${r}.out' 2>&1;"
    done
    printf '%s\n' "$cmd"
}

r=$first
while [ "$r" -lt "$((first + rounds))" ]; do
    for eng in $(printf '%s\n' "$engines" | tr ',' ' '); do
        cmd=$(round_cmd "$eng" "$r")
        if [ "$dry" -eq 1 ]; then printf 'round %s %s:%s\n' "$r" "$eng" "$cmd"; continue; fi
        step "round $r: $eng"
        "$heavy" -- sh -c "$cmd" || true
    done
    r=$((r + 1))
done
[ "$dry" -eq 1 ] && exit 0

# the browser runner writes its log inside its own folder; gather one table per engine and config
{
    for eng in $(printf '%s\n' "$engines" | tr ',' ' '); do
        for c in $(printf '%s\n' "$configs" | tr ',' ' '); do
            m=${c%@*} s=${c#*@}
            logs=$(ls "$out/${eng}_${m}m_step${s}_r"*.log "$out/${eng}_${m}m_step${s}_r"*/*.log 2>/dev/null || true)
            [ -n "$logs" ] || { echo "$eng $m monsters step $s: no log"; continue; }
            echo "== $eng, $m monsters, step $s"
            # shellcheck disable=SC2086
            python3 "$REPO/tools/synctest_cost.py" $logs
        done
    done
} | tee "$out/summary.txt"

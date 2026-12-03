#!/bin/sh
# ABOUTME: Native drawing cost A/B: alternates variants (environment settings) over hidden, muted fixed-step fights with WOTM_DRAWSTATS
# ABOUTME: and prints, per variant, the GPU time per redraw (GL_TIME_ELAPSED) and the window thread's time per redraw, as medians.
set -eu
. "$(dirname "$0")/posix_env.sh"
usage() {
    cat <<EOF
usage: sh tools/drawcost.sh [--match <spec>] [--step 1|2] [--seconds <s>] [--rounds <n>] --variant <name>:<VAR=v,VAR=v> [--variant ...]
  --match, --step, --seconds   the fight (tools/drawcheck.sh; default 3,1,1, 1, 60)
  --rounds                     rounds; the variants alternate within each (default 3)
  --variant                    a name and its environment (e.g. off:WOTM_GPUMESH=0, mesh:WOTM_GPUMESH=1); at least one
Each run's log: <runtime>/logs/drawcost_<name>_<round>.err.log. The numbers are the [native] "GPU per redraw" and "per redraw ...
total" lines (every 300 frames), the first two left out (stage load). Run it under heavy-run --exclusive: it measures time.
EOF
}
match=3,1,1 step=1 seconds=60 rounds=3 variants=
while [ $# -gt 0 ]; do
    case $1 in --match|--step|--seconds|--rounds|--variant) [ $# -ge 2 ] || { usage >&2; exit 2; } ;; esac
    case $1 in
        -h|--help) usage; exit 0 ;;
        --match) match=$2; shift 2 ;;
        --step) step=$2; shift 2 ;;
        --seconds) seconds=$2; shift 2 ;;
        --rounds) rounds=$2; shift 2 ;;
        --variant) variants="$variants $2"; shift 2 ;;
        *) usage >&2; exit 2 ;;
    esac
done
[ -n "$variants" ] || { usage >&2; exit 2; }
rt=$(runtime_dir)
r=1
while [ "$r" -le "$rounds" ]; do
    for v in $variants; do
        name=${v%%:*}
        vars=$(printf '%s' "${v#*:}" | tr ',' ' ')
        # shellcheck disable=SC2086  # vars is a list of VAR=value
        sh "$(dirname "$0")/drawcheck.sh" --match "$match" --step "$step" --seconds "$seconds" --log "$rt/logs/drawcost_${name}_$r.err.log" \
            WOTM_DRAWSTATS=1 WOTM_MSAA=0 $vars >/dev/null || echo "$name round $r: no fight frames (see the log)"
    done
    r=$((r + 1))
done
for v in $variants; do
    name=${v%%:*}
    awk -v name="$name" '
        FNR == 1 { kg = 0; kc = 0 }   # each log: its first two samples are the stage load
        /^\[native\] GPU per redraw:/ { if (++kg > 2) g[++ng] = $5 }
        /^\[native\] per redraw \(x/ { sub(/,$/, "", $7); if (++kc > 2) c[++nc] = $7 }
        function med(a, n,   i, j, t) { for (i = 1; i <= n; i++) for (j = i + 1; j <= n; j++) if (a[j] < a[i]) { t = a[i]; a[i] = a[j]; a[j] = t } return n ? a[int((n + 1) / 2)] : -1 }
        END { printf "%-14s GPU %.2f ms/redraw, window thread %.2f ms/redraw (%d samples)\n", name, med(g, ng), med(c, nc), ng }' \
        "$rt"/logs/drawcost_"${name}"_*.err.log
done

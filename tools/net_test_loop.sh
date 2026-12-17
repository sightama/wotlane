#!/bin/sh
# ABOUTME: Runs one wotm_net_test test many times, several copies at once, to reproduce a flake that shows only under load (the way a
# ABOUTME: shared machine's full run loads it), or stopped for seconds (--stall). One line per round and a summary; failing logs are kept.
set -eu
. "$(dirname "$0")/posix_env.sh"

usage() {
    cat <<EOF
usage: sh tools/net_test_loop.sh [--copies 8] [--rounds 20] [--stall <after s>:<for s>] [--exe <wotm_net_test>] [--out <dir>] <test name prefix>
  --copies  copies of the test run at once in a round (default 8): they load the machine as a full run does
  --rounds  rounds (default 20)
  --stall   stop each copy's whole process <after s> into its run for <for s> (SIGSTOP, SIGCONT): the stall a loaded machine
            gives a process now and then, server thread included (fractions of a second work: 0.3:6)
  --exe     the test binary (default native/net/build/wotm_net_test): another build's, to compare
  --out     where the logs go (default /tmp/net_test_loop_<pid>): one file per run, WOTM_NET_TEST_LOG=1 (the servers log to it)
Needs native/net/build/wotm_net_test (sh tools/test_net.sh notest). Run it under heavy-run: it loads the machine on purpose.
Prints per round how many runs failed, then the total; exit status 1 when any failed. Failing logs stay in --out, passing ones go.
EOF
}

copies=8 rounds=20 out= stall= exe=
while [ $# -gt 0 ]; do
    case $1 in
        -h|--help) usage; exit 0 ;;
        --copies) copies=$2; shift 2 ;;
        --rounds) rounds=$2; shift 2 ;;
        --out) out=$2; shift 2 ;;
        --stall) stall=$2; shift 2 ;;
        --exe) exe=$2; shift 2 ;;
        -*) usage >&2; exit 2 ;;
        *) break ;;
    esac
done
[ $# -eq 1 ] || { usage >&2; exit 2; }
name=$1
[ -n "$exe" ] || exe=$REPO/native/net/build/wotm_net_test
[ -x "$exe" ] || fail "no $exe (sh tools/test_net.sh notest)"
[ -n "$out" ] || out=/tmp/net_test_loop_$$
mkdir -p "$out"

failed=0 runs=0 r=1
while [ "$r" -le "$rounds" ]; do
    c=1 pids=
    while [ "$c" -le "$copies" ]; do
        WOTM_NET_TEST_LOG=1 "$exe" "$name" >"$out/r${r}_c${c}.log" 2>&1 &
        pid=$!
        pids="$pids $pid"
        # (a test that ended before its stall is not stopped: kill finds no process)
        [ -z "$stall" ] || (sleep "${stall%%:*}"; kill -STOP "$pid" 2>/dev/null && sleep "${stall#*:}"; kill -CONT "$pid" 2>/dev/null) &
        c=$((c + 1))
    done
    roundFailed=0
    for p in $pids; do wait "$p" || true; done
    c=1
    while [ "$c" -le "$copies" ]; do
        f=$out/r${r}_c${c}.log
        runs=$((runs + 1))
        if grep -q '^FAILED' "$f" || ! grep -q ' 0 failure(s)' "$f"; then
            roundFailed=$((roundFailed + 1))
        else
            rm -f "$f"
        fi
        c=$((c + 1))
    done
    failed=$((failed + roundFailed))
    echo "round $r: $roundFailed of $copies failed"
    r=$((r + 1))
done
echo "$name: $failed of $runs runs failed (failing logs in $out)"
[ "$failed" -eq 0 ]

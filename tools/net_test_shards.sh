#!/bin/sh
# ABOUTME: Runs wotm_net_test in WOTM_NET_TEST_SHARDS processes side by side (default 1: one process, as always), each with --shard K/N,
# ABOUTME: and fails when a shard fails, prints no result, or the shards together ran another number of tests than --list names.
# Usage: sh tools/net_test_shards.sh <wotm_net_test> <log folder> [<part of a test name>]
# The CI sets WOTM_NET_TEST_SHARDS (.github/workflows/tests.yml); a local run keeps 1 unless it sets it. Logs: <log folder>/test.log
# (one shard) or test.<K>.log per shard; this prints the failures, each shard's lines prefixed with [shard K/N], and the time it took.
set -u
exe=${1:?usage: sh tools/net_test_shards.sh <wotm_net_test> <log folder> [<part of a test name>]}
dir=${2:?usage: sh tools/net_test_shards.sh <wotm_net_test> <log folder> [<part of a test name>]}
only=${3-}
n=${WOTM_NET_TEST_SHARDS:-1}
case $n in '' | *[!0-9]*) n=0 ;; esac
if [ "$n" -lt 1 ] || [ "$n" -gt 16 ]; then
    echo "WOTM_NET_TEST_SHARDS takes 1 to 16, got '${WOTM_NET_TEST_SHARDS-}'" >&2
    exit 2
fi
start=$(date +%s)

if [ "$n" = 1 ]; then
    status=0
    "$exe" ${only:+"$only"} >"$dir/test.log" 2>&1 || status=$?
    grep -v '^ok ' "$dir/test.log" || true   # failures and the totals line; the full list is in test.log
    echo "tests took $(($(date +%s) - start)) s (1 process)"
    exit "$status"
fi

"$exe" --list ${only:+"$only"} >"$dir/tests.list" || { echo "$exe --list failed" >&2; exit 1; }
expected=$(grep -c . "$dir/tests.list")
rm -f "$dir"/test.*.end   # an earlier run's (with more shards, some would stay and mislead)
pids=
k=1
while [ "$k" -le "$n" ]; do
    # its status and the second it ended, kept for the report (each shard's own time: the slowest says how even the split is)
    (status=0; "$exe" --shard "$k/$n" ${only:+"$only"} >"$dir/test.$k.log" 2>&1 || status=$?; date +%s >"$dir/test.$k.end"; exit "$status") &
    pids="$pids $!"
    k=$((k + 1))
done

failed=0 total=0 k=1
for pid in $pids; do
    status=0
    wait "$pid" || status=$?
    log=$dir/test.$k.log
    echo "shard $k/$n took $(($(cat "$dir/test.$k.end" 2>/dev/null || date +%s) - start)) s"
    grep -v '^ok ' "$log" | sed "s|^|[shard $k/$n] |"
    # its own summary: the log's last two lines, "<n> test(s) run" then the totals (a test may print such a line of its own earlier, and
    # a shard that stops after it has no summary); CR left out (a Windows build ends its lines with CR LF)
    ran=$(tr -d '\r' <"$log" | grep . | tail -2 | sed -n '1s/^\([0-9][0-9]*\) test(s) run$/\1/p')
    tr -d '\r' <"$log" | grep . | tail -1 | grep -qE '^[0-9]+ checks, [0-9]+ failure\(s\)$' || ran=""
    if [ -z "$ran" ]; then
        # the test it stopped in: the first of its share of the list that its log does not end
        stopped=$("$exe" --list --shard "$k/$n" ${only:+"$only"} | tr -d '\r' | while read -r t; do
            tr -d '\r' <"$log" | grep -qE "^(ok |FAILED) +$t\$" || { echo "$t"; break; }
        done)
        echo "shard $k/$n printed no result (status $status); it stopped in ${stopped:-a test it does not name} (log: $log)"
        failed=1
    else
        total=$((total + ran))
        [ "$status" = 0 ] || failed=1
    fi
    k=$((k + 1))
done
if [ "$failed" = 0 ] && [ "$total" != "$expected" ]; then
    echo "the shards ran $total tests, the list has $expected (list: $dir/tests.list)"
    failed=1
fi
echo "$expected tests in $n shards took $(($(date +%s) - start)) s"
exit "$failed"

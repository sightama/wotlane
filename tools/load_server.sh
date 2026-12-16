#!/bin/sh
# ABOUTME: Sizes wotm_server: starts a local server, runs the wotm_net_load bots against it and prints the bots' summary plus the
# ABOUTME: server's CPU and memory over the run. Use before changing the VM, or after a server change that could cost more per match.
set -eu
. "$(dirname "$0")/posix_env.sh"

usage() {
    cat <<EOF
usage: sh tools/load_server.sh [--groups N] [--bots N] [--watchers N] [--seconds S] [--rounds N] [--world] [--ws]
  Builds native/net (tools/test_net.sh notest), starts wotm_server on port 7899 (with --world and a pinned build when --world is
  given), runs wotm_net_load with the same options and prints:
    - the load generator's summary line (matches played and failed, frame wait p50/p95/p99/max, round trip)
    - the server's CPU seconds and peak resident memory over the run (from ps, sampled once a second)
  --ws plays the matches over the server's WebSocket (port 7898), the transport the site uses.
  --watchers adds that many spectators per group, from the match's start (the frame waits stay the members').
  The server runs with --spectators 64 so the cap never refuses one.
  Defaults: 2 groups x 8 bots, 20 s, 1 round. Logs: native/net/build/load_server.log and load.log. Exit 0 when every match ran.
  Run it muted and alone: it uses real sockets and one CPU per group; other heavy runs distort the numbers.
EOF
}

groups=2 bots=8 watchers=0 seconds=20 rounds=1 world= ws=
while [ $# -gt 0 ]; do
    case $1 in
        -h|--help) usage; exit 0 ;;
        --groups) groups=$2; shift 2 ;;
        --bots) bots=$2; shift 2 ;;
        --watchers) watchers=$2; shift 2 ;;
        --seconds) seconds=$2; shift 2 ;;
        --rounds) rounds=$2; shift 2 ;;
        --world) world=1; shift ;;
        --ws) ws=1; shift ;;
        *) usage >&2; fail "unknown option $1" ;;
    esac
done

sh "$REPO/tools/test_net.sh" notest || fail "the netcode build failed"
build=$REPO/native/net/build
port=7899
wsport=7898
server_args="--port $port --lobbies $((groups + 2)) --spectators 64"
[ -n "$ws" ] && server_args="$server_args --ws-port $wsport"
[ -n "$world" ] && server_args="$server_args --world --world-bots --world-build load --world-wait 2"
# shellcheck disable=SC2086
"$build/wotm_server" $server_args >"$build/load_server.log" 2>&1 &
server=$!
trap 'kill $server 2>/dev/null || true' EXIT INT TERM
sleep 1
kill -0 $server 2>/dev/null || { cat "$build/load_server.log" >&2; fail "wotm_server did not start (port $port busy?)"; }

load_args="127.0.0.1:$port --groups $groups --bots $bots --watchers $watchers --seconds $seconds --rounds $rounds"
[ -n "$world" ] && load_args="$load_args --world"
[ -n "$ws" ] && load_args="$load_args --match-url ws://127.0.0.1:$wsport/match"
# shellcheck disable=SC2086
"$build/wotm_net_load" $load_args >"$build/load.log" 2>&1 &
load=$!
peak_kb=0
while kill -0 $load 2>/dev/null; do
    rss=$(ps -o rss= -p $server | tr -d ' ')
    [ -n "$rss" ] && [ "$rss" -gt "$peak_kb" ] && peak_kb=$rss
    sleep 1
done
status=0
wait $load || status=$?
cpu=$(ps -o time= -p $server | tr -d ' ')
cat "$build/load.log"
echo "server: cpu time $cpu, peak resident memory $((peak_kb / 1024)) MB"
exit $status

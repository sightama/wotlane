#!/bin/sh
# ABOUTME: Runs the wotm_net_load bots against a remote server with the matches over wss:// (through Caddy and TLS, as browsers connect):
# ABOUTME: starts tools/wss_tunnel.py, points the bots at it, prints the summaries and fails unless every match kept its full rate.
set -eu
. "$(dirname "$0")/posix_env.sh"

usage() {
    cat <<EOF
usage: sh tools/load_wss.sh --lobby HOST[:PORT] --wss wss://HOST[:PORT]/match [--cafile FILE] [--connect ADDRESS] [--groups N] [--bots N] [--seconds S] [--rounds N] [--force]
  The bots form lobbies over TCP on --lobby (default port 7777) and play each match over the wss URL: tools/wss_tunnel.py listens on
  127.0.0.1, rewrites the Host header and speaks TLS to the server, so Caddy and the server see what a browser sends.
  Prints the load generator's summary line (matches played and failed, frame wait p50/p95/p99/max, round trip, the slowest match's frame
  rate) and the tunnel's line (connections, refused, bytes up and down). Defaults: 1 group x 8 bots, 20 s, 1 round. Logs:
  native/net/build/load_wss.log and tunnel_wss.log.
  Exit 0 only when every match was played, the tunnel refused nothing and the slowest match ran at 95% or more of the nominal frame rate.
  A client that cannot keep the rate sends less than a real match and makes the server and Caddy look cheaper, so such a run fails.
  Limits, since this points real load at a server: at most 2 groups, 8 bots, 300 s and 3 rounds each; --force lifts them.
  --cafile FILE  also trust this certificate (a local Caddy's root); the system's authorities are always trusted.
  --connect ADDRESS  dial this address (an IP or a name, no port or brackets: the port is the --wss URL's) for the wss matches,
                 still checking TLS against and sending the --wss host: a server before its DNS points at it (give --lobby the
                 same address)
  Needs python3 and a built tools/test_net.sh (this script builds it). Run it from a machine that is not the server: the bots and the
  tunnel use CPU of their own. For the server's own cost run tools/server_vm_probe.sh on the VM during the run.
EOF
}

lobby='' wss='' cafile='' connect='' connect_given='' groups=1 bots=8 seconds=20 rounds=1 force=''
while [ $# -gt 0 ]; do
    case $1 in
        -h|--help) usage; exit 0 ;;
        --force) force=1; shift ;;
        --lobby|--wss|--cafile|--connect|--groups|--bots|--seconds|--rounds)
            [ $# -ge 2 ] || { usage >&2; fail "$1 needs a value"; }
            case $1 in
                --lobby) lobby=$2 ;; --wss) wss=$2 ;; --cafile) cafile=$2 ;; --connect) connect=$2 connect_given=1 ;;
                --groups) groups=$2 ;; --bots) bots=$2 ;; --seconds) seconds=$2 ;; --rounds) rounds=$2 ;;
            esac
            shift 2 ;;
        *) usage >&2; fail "unknown option $1" ;;
    esac
done
[ -n "$lobby" ] || { usage >&2; fail "--lobby is required"; }
[ -n "$wss" ] || { usage >&2; fail "--wss is required"; }
[ -z "$connect_given" ] || [ -n "$connect" ] || fail "--connect is empty (an unset variable?): it would dial the --wss host instead"
case $wss in wss://*) ;; *) fail "--wss must start with wss:// (got $wss)" ;; esac

# limit_check <option> <value> <largest without --force>
limit_check() {
    case $2 in ''|*[!0-9]*) fail "$1 must be a whole number from 1 (got \"$2\")" ;; esac
    [ "$2" -ge 1 ] || fail "$1 must be a whole number from 1 (got \"$2\")"
    [ -n "$force" ] || [ "$2" -le "$3" ] || fail "$1 $2 is over the limit of $3 (--force lifts it)"
}
limit_check --groups "$groups" 2
limit_check --bots "$bots" 8
limit_check --seconds "$seconds" 300
limit_check --rounds "$rounds" 3
need python3

sh "$REPO/tools/test_net.sh" notest || fail "the netcode build failed"
build=$REPO/native/net/build
path=/${wss#wss://*/}
[ "$path" = "/$wss" ] && path=/match   # no path in the URL

set -- "$wss"
[ -n "$cafile" ] && set -- "$wss" --cafile "$cafile"
[ -n "$connect" ] && set -- "$@" --connect "$connect"
python3 "$REPO/tools/wss_tunnel.py" "$@" >"$build/tunnel_wss.log" 2>&1 &
tunnel=$!
load=''
# shellcheck disable=SC2329   # called through trap
stop_all() {
    # set -e is active in a trap, and a kill of a process that already ended would turn a passing run's exit status into a failure
    [ -z "$load" ] || kill "$load" 2>/dev/null || true
    kill "$tunnel" 2>/dev/null || true
}
trap stop_all EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
port=''
for _ in $(seq 1 40); do
    port=$(sed -n 's/^listening 127.0.0.1://p' "$build/tunnel_wss.log")
    [ -n "$port" ] && break
    kill -0 $tunnel 2>/dev/null || { cat "$build/tunnel_wss.log" >&2; fail "the tunnel did not start"; }
    sleep 0.25
done
[ -n "$port" ] || fail "the tunnel did not report its port; log: $build/tunnel_wss.log"

"$build/wotm_net_load" "$lobby" --groups "$groups" --bots "$bots" --seconds "$seconds" --rounds "$rounds" \
    --match-url "ws://127.0.0.1:$port$path" >"$build/load_wss.log" 2>&1 &
load=$!
status=0
wait $load || status=$?
load=''
kill -TERM $tunnel 2>/dev/null || true
wait $tunnel 2>/dev/null || true
cat "$build/load_wss.log"
tunnel_line=$(grep '^tunnel:' "$build/tunnel_wss.log" || true)
echo "${tunnel_line:-tunnel: no stats line (log: $build/tunnel_wss.log)}"

# A client side that cannot keep the rate (a slow tunnel or machine) sends less than a full match would, so the server and Caddy look
# cheaper: such a run fails
problems=0
if [ "$status" -ne 0 ]; then
    echo "check: FAILED, the load generator reported a failure"
    problems=1
fi
refused=$(printf '%s\n' "$tunnel_line" | sed -n 's/.*refused \([0-9]*\),.*/\1/p')
if [ -z "$refused" ]; then
    echo "check: FAILED, no tunnel counts to read"
    problems=1
elif [ "$refused" -ne 0 ]; then
    echo "check: FAILED, the tunnel refused $refused connection(s) (certificate or connection trouble: see $build/tunnel_wss.log)"
    problems=1
fi
percent=$(sed -n 's/.*frame rate min [0-9.]* of [0-9.]* Hz (\([0-9.]*\)%).*/\1/p' "$build/load_wss.log" | head -1)
if [ -z "$percent" ]; then
    echo "check: FAILED, no frame rate in the summary, so nothing shows that the bots kept the rate"
    problems=1
elif awk -v p="$percent" 'BEGIN { exit !(p < 95) }'; then   # the number as printed, with its decimal, not an integer that rounds 94.5 up
    echo "check: FAILED, SLOW CLIENT SIDE: the slowest match ran at $percent% of the nominal rate, so the server and Caddy cost is understated. Run from a faster machine or with fewer bots."
    problems=1
fi
if [ "$problems" -eq 0 ]; then
    echo "check: every match kept $percent% or more of the nominal rate and nothing was refused, so the load was the full one"
    exit 0
fi
exit 1

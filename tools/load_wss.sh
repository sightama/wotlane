#!/bin/sh
# ABOUTME: Runs the wotm_net_load bots against a remote server with the matches over wss:// (through Caddy and TLS, as browsers connect):
# ABOUTME: starts tools/wss_tunnel.py, points the bots at it and prints the bots' summary and the tunnel's byte counts.
set -eu
. "$(dirname "$0")/posix_env.sh"

usage() {
    cat <<EOF
usage: sh tools/load_wss.sh --lobby HOST[:PORT] --wss wss://HOST[:PORT]/match [--cafile FILE] [--groups N] [--bots N] [--seconds S] [--rounds N]
  The bots form lobbies over TCP on --lobby (default port 7777) and play each match over the wss URL: tools/wss_tunnel.py listens on
  127.0.0.1, rewrites the Host header and speaks TLS to the server, so Caddy and the server see what a browser sends.
  Prints the load generator's summary line (matches played and failed, frame wait p50/p95/p99/max, round trip) and the tunnel's line
  (connections, refused, bytes up and down). Defaults: 1 group x 8 bots, 20 s, 1 round. Logs: native/net/build/load_wss.log, tunnel_wss.log.
  --cafile FILE  also trust this certificate (a local Caddy's root); the system's authorities are always trusted.
  Needs python3 and a built tools/test_net.sh (this script builds it). Run it from a machine that is not the server: the bots and the
  tunnel use CPU of their own. For the server's own cost run tools/server_vm_probe.sh on the VM during the run.
EOF
}

lobby='' wss='' cafile='' groups=1 bots=8 seconds=20 rounds=1
while [ $# -gt 0 ]; do
    case $1 in
        -h|--help) usage; exit 0 ;;
        --lobby|--wss|--cafile|--groups|--bots|--seconds|--rounds)
            [ $# -ge 2 ] || { usage >&2; fail "$1 needs a value"; }
            case $1 in
                --lobby) lobby=$2 ;; --wss) wss=$2 ;; --cafile) cafile=$2 ;;
                --groups) groups=$2 ;; --bots) bots=$2 ;; --seconds) seconds=$2 ;; --rounds) rounds=$2 ;;
            esac
            shift 2 ;;
        *) usage >&2; fail "unknown option $1" ;;
    esac
done
[ -n "$lobby" ] || { usage >&2; fail "--lobby is required"; }
[ -n "$wss" ] || { usage >&2; fail "--wss is required"; }
case $wss in wss://*) ;; *) fail "--wss must start with wss:// (got $wss)" ;; esac
need python3

sh "$REPO/tools/test_net.sh" notest || fail "the netcode build failed"
build=$REPO/native/net/build
path=/${wss#wss://*/}
[ "$path" = "/$wss" ] && path=/match   # no path in the URL

tunnel_args=$wss
[ -n "$cafile" ] && tunnel_args="$wss --cafile $cafile"
# shellcheck disable=SC2086
python3 "$REPO/tools/wss_tunnel.py" $tunnel_args >"$build/tunnel_wss.log" 2>&1 &
tunnel=$!
trap 'kill $tunnel 2>/dev/null || true' EXIT INT TERM
port=
for _ in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do
    port=$(sed -n 's/^listening 127.0.0.1://p' "$build/tunnel_wss.log")
    [ -n "$port" ] && break
    kill -0 $tunnel 2>/dev/null || { cat "$build/tunnel_wss.log" >&2; fail "the tunnel did not start"; }
    sleep 0.25
done
[ -n "$port" ] || fail "the tunnel did not report its port; log: $build/tunnel_wss.log"

status=0
"$build/wotm_net_load" "$lobby" --groups "$groups" --bots "$bots" --seconds "$seconds" --rounds "$rounds" \
    --match-url "ws://127.0.0.1:$port$path" >"$build/load_wss.log" 2>&1 || status=$?
kill -TERM $tunnel 2>/dev/null || true
wait $tunnel 2>/dev/null || true
cat "$build/load_wss.log"
grep '^tunnel:' "$build/tunnel_wss.log" || echo "tunnel: no stats line (log: $build/tunnel_wss.log)"
exit $status

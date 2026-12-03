#!/bin/sh
# ABOUTME: End-to-end check of tools/load_wss.sh: a local wotm_server behind a local Caddy (its own throwaway certificate authority),
# ABOUTME: 8 bots playing a short match over wss:// through the tunnel. Skips when caddy is not installed. Exit 0 when the match ran.
set -eu
. "$(dirname "$0")/posix_env.sh"

case ${1:-} in -h|--help) echo "usage: sh tools/test_load_wss.sh   (needs caddy, python3, uses ports 7898, 7899 and 8443)"; exit 0 ;; esac
command -v caddy >/dev/null 2>&1 || { echo "skipped: caddy is not installed"; exit 0; }

sh "$REPO/tools/test_net.sh" notest || fail "the netcode build failed"
build=$REPO/native/net/build
tmp=$(mktemp -d)
caddy_pid='' server_pid=''
trap '[ -n "$caddy_pid" ] && kill $caddy_pid 2>/dev/null; [ -n "$server_pid" ] && kill $server_pid 2>/dev/null; rm -rf "$tmp"' EXIT INT TERM

# Caddy keeps its state under XDG_*: a private folder, and skip_install_trust so no system trust store or keychain is touched
cat >"$tmp/Caddyfile" <<EOF
{
    skip_install_trust
    admin off
    auto_https disable_redirects
}
https://localhost:8443 {
    tls internal
    reverse_proxy 127.0.0.1:7898
}
EOF
XDG_DATA_HOME=$tmp/data XDG_CONFIG_HOME=$tmp/config caddy run --config "$tmp/Caddyfile" --adapter caddyfile >"$tmp/caddy.log" 2>&1 &
caddy_pid=$!
"$build/wotm_server" --port 7899 --lobbies 3 --ws-port 7898 >"$tmp/server.log" 2>&1 &
server_pid=$!
root=$tmp/data/caddy/pki/authorities/local/root.crt
for _ in $(seq 1 40); do [ -f "$root" ] && break; sleep 0.25; done
[ -f "$root" ] || { cat "$tmp/caddy.log" >&2; fail "caddy made no root certificate"; }
sleep 1

out=$(sh "$REPO/tools/load_wss.sh" --lobby 127.0.0.1:7899 --wss wss://localhost:8443/match --cafile "$root" --groups 1 --bots 8 --seconds 8) || {
    printf '%s\n' "$out" >&2
    fail "the load run failed"
}
printf '%s\n' "$out"
printf '%s\n' "$out" | grep -q 'PASS  1 match(es) played, 0 failed' || fail "the match did not run"
printf '%s\n' "$out" | grep -q '^tunnel: connections [1-9]' || fail "no connection went through the tunnel"
echo "ok     8 bots played a match over wss:// through Caddy"

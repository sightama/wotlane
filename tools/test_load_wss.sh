#!/bin/sh
# ABOUTME: Checks tools/load_wss.sh: bad or excessive options are refused before anything starts; then, with caddy installed, an
# ABOUTME: end-to-end run: a local wotm_server behind a local Caddy (its own throwaway authority), 8 bots over wss:// through the tunnel.
set -eu
. "$(dirname "$0")/posix_env.sh"

case ${1:-} in -h|--help) echo "usage: sh tools/test_load_wss.sh   (the end-to-end part needs caddy and python3 and uses ports 7898, 7899 and 8443)"; exit 0 ;; esac

fails=0
refused() {   # refused <name> <message part> <load_wss.sh options...>
    name=$1 part=$2; shift 2
    out=$(sh "$REPO/tools/load_wss.sh" "$@" 2>&1) && status=0 || status=$?
    if [ "$status" -ne 0 ] && printf '%s' "$out" | grep -q -- "$part"; then echo "ok     $name"; else echo "FAILED $name (status $status): $out"; fails=$((fails + 1)); fi
}
base="--lobby 127.0.0.1:7899 --wss wss://localhost:8443/match"
# shellcheck disable=SC2086
{
refused "no lobby is refused" "--lobby is required" --wss wss://localhost:8443/match
refused "no wss url is refused" "--wss is required" --lobby 127.0.0.1:7899
refused "a ws:// url is refused" "must start with wss://" --lobby 127.0.0.1:7899 --wss ws://localhost/match
refused "a missing value is refused" "needs a value" $base --bots
refused "a word for bots is refused" "--bots must be a whole number" $base --bots many
refused "zero seconds is refused" "--seconds must be a whole number" $base --seconds 0
refused "three groups need --force" "--groups 3 is over the limit of 2" $base --groups 3
refused "nine bots need --force" "--bots 9 is over the limit of 8" $base --bots 9
refused "an hour needs --force" "--seconds 3600 is over the limit of 300" $base --seconds 3600
refused "four rounds need --force" "--rounds 4 is over the limit of 3" $base --rounds 4
refused "an unknown option is refused" "unknown option" $base --bogus
refused "--connect without an address is refused" "needs a value" $base --connect
refused "an empty --connect is refused" "--connect is empty" $base --connect ''
}
[ "$fails" -eq 0 ] || { echo "$fails failure(s)"; exit 1; }

command -v caddy >/dev/null 2>&1 || { echo "skipped the end-to-end part: caddy is not installed"; exit 0; }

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
https://localhost:8443, https://ws.example.invalid:8443 {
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
for _ in $(seq 1 40); do grep -q 'listening on port' "$tmp/server.log" && grep -q 'serving initial configuration' "$tmp/caddy.log" && break; sleep 0.25; done
grep -q 'listening on port' "$tmp/server.log" || { cat "$tmp/server.log" >&2; fail "wotm_server did not start"; }
grep -q 'serving initial configuration' "$tmp/caddy.log" || { cat "$tmp/caddy.log" >&2; fail "caddy did not start"; }

out=$(sh "$REPO/tools/load_wss.sh" --lobby 127.0.0.1:7899 --wss wss://localhost:8443/match --cafile "$root" --groups 1 --bots 8 --seconds 8) || {
    printf '%s\n' "$out" >&2
    fail "the load run failed"
}
printf '%s\n' "$out"
printf '%s\n' "$out" | grep -q 'PASS  1 match(es) played, 0 failed' || fail "the match did not run"
printf '%s\n' "$out" | grep -q '^tunnel: connections 8, refused 0,' || fail "the 8 bots did not all go through the tunnel"
printf '%s\n' "$out" | grep -q '^check: every match kept' || fail "the bots did not keep the nominal rate"
echo "ok     8 bots played a match over wss:// through Caddy"

# a server named in the URL that no resolver knows, reached at --connect: what a new VM looks like before DNS points at it
out=$(sh "$REPO/tools/load_wss.sh" --lobby 127.0.0.1:7899 --wss wss://ws.example.invalid:8443/match --connect 127.0.0.1 --cafile "$root" --groups 1 --bots 8 --seconds 8) || {
    printf '%s\n' "$out" >&2
    fail "the load run with --connect failed"
}
printf '%s\n' "$out" | grep -q '^tunnel: connections 8, refused 0,' || fail "with --connect the 8 bots did not all go through the tunnel"
printf '%s\n' "$out" | grep -q 'PASS  1 match(es) played, 0 failed' || fail "with --connect the match did not run"
echo "ok     --connect: 8 bots played over wss:// to a name no resolver knows"

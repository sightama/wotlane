#!/bin/sh
# ABOUTME: Runs Caddy locally with the public site's header block and accounts.caddy in front of the real accounts service, and checks what
# ABOUTME: players get: /api/signin unframable and not isolated, the rest of /api isolated and no-store, the dev identity unreachable.
# Usage: sh accounts/deploy/test_caddy.sh   (needs caddy, node and curl; exits 1 on the first failed check, -v keeps the logs' folder)
set -eu
here=$(cd "$(dirname "$0")" && pwd)
keep=${1:-}
work=$(mktemp -d)
pids=
cleanup() {
  for p in $pids; do kill "$p" 2>/dev/null || true; wait "$p" 2>/dev/null || true; done
  if [ "$keep" = -v ]; then echo "logs: $work"; else rm -rf "$work"; fi
}
trap cleanup EXIT

free_port() { node -e 'const s=require("net").createServer().listen(0,"127.0.0.1",()=>{console.log(s.address().port);s.close()})'; }
site=$(free_port)
api=$(free_port)

# the service on its own port; the snippet's 7791 is pointed at it below
WOTLANE_GOOGLE_CLIENT_ID=caddy-test.apps.googleusercontent.com node "$here/../wotlane_accounts.mjs" --data "$work/data" --port "$api" \
  --dev-identity --origin "http://127.0.0.1:$site" >"$work/accounts.log" 2>&1 &
pids="$pids $!"

# the production site's header block (wotlane-coord web/Caddyfile) with the matcher accounts.caddy asks for, then the snippet
{
  printf '{\n\tadmin off\n\tauto_https off\n}\n:%s {\n' "$site"
  printf '\theader @isolated {\n\t\tCross-Origin-Opener-Policy same-origin\n\t\tCross-Origin-Embedder-Policy require-corp\n'
  printf '\t\tCross-Origin-Resource-Policy same-origin\n\t\tX-Content-Type-Options nosniff\n\t\tReferrer-Policy no-referrer\n\t\t-Server\n\t}\n'
  grep -v '^#' "$here/accounts.caddy" | sed "s/127.0.0.1:7791/127.0.0.1:$api/"
  printf '\thandle {\n\t\trespond "page" 200\n\t}\n}\n'
} >"$work/Caddyfile"
caddy run --config "$work/Caddyfile" --adapter caddyfile >"$work/caddy.log" 2>&1 &
pids="$pids $!"

base=http://127.0.0.1:$site
for try in $(seq 50); do
  curl -fs "$base/api/config" >/dev/null 2>&1 && break
  [ "$try" = 50 ] && { echo "FAILED: caddy or the service did not come up (-v keeps the logs)"; exit 1; }
  sleep 0.2
done

fails=0
check() {   # check <name> <command...>: the command's success is the check
  name=$1; shift
  if "$@"; then echo "ok      $name"; else echo "FAILED  $name"; fails=$((fails + 1)); fi
}
header() { curl -fsS -D - -o /dev/null "$1" | tr -d '\r' | grep -i "^$2:" | cut -d' ' -f2-; }

status=$(curl -s -o /dev/null -w '%{http_code}' "$base/api/signin")
check 'sign-in page answers' test "$status" = 200
check 'sign-in page is not cross-origin isolated' test -z "$(header "$base/api/signin" Cross-Origin-Embedder-Policy)"
check "sign-in page's opener policy lets Google's window open" test "$(header "$base/api/signin" Cross-Origin-Opener-Policy)" = same-origin-allow-popups
csp=$(header "$base/api/signin" Content-Security-Policy)
check "sign-in page keeps the service's whole CSP" sh -c "echo \"$csp\" | grep -q \"default-src 'none'\" && echo \"$csp\" | grep -q \"frame-ancestors 'none'\""
check 'sign-in page sends one CSP' test "$(curl -fsS -D - -o /dev/null "$base/api/signin" | grep -ci '^content-security-policy:')" = 1
check 'sign-in page cannot be framed (X-Frame-Options)' test "$(header "$base/api/signin" X-Frame-Options)" = DENY
check 'sign-in page is nosniff' test "$(header "$base/api/signin" X-Content-Type-Options)" = nosniff
check 'sign-in page keeps HSTS' test "$(header "$base/api/signin" Strict-Transport-Security)" = max-age=2592000
check 'sign-in page sends its referrer policy' test "$(header "$base/api/signin" Referrer-Policy)" = strict-origin-when-cross-origin
check 'sign-in page does not name the server' test -z "$(header "$base/api/signin" Server)"
check "sign-in page sets the nonce cookie" sh -c "curl -fsS -D - -o /dev/null '$base/api/signin' | grep -qi '^set-cookie: __Host-wl_nonce='"
check "sign-in page carries Google's button" sh -c "curl -fsS '$base/api/signin' | grep -q 'data-client_id=\"caddy-test.apps.googleusercontent.com\"'"
check 'the rest of /api stays isolated' test "$(header "$base/api/config" Cross-Origin-Embedder-Policy)" = require-corp
check '/api answers are never cached' test "$(header "$base/api/config" Cache-Control)" = no-store
check 'the game page stays isolated' test "$(header "$base/" Cross-Origin-Embedder-Policy)" = require-corp
dev=$(curl -s -o /dev/null -w '%{http_code}' -X POST -H 'content-type: application/json' -H 'x-wotlane: 1' -d '{"email":"a@b.c"}' "$base/api/auth/dev")
check 'the dev identity is unreachable through Caddy' test "$dev" = 404
direct=$(curl -s -o /dev/null -w '%{http_code}' -X POST -H 'content-type: application/json' -H 'x-wotlane: 1' -d '{"email":"a@b.c"}' "http://127.0.0.1:$api/api/auth/dev")
check '(and reachable directly, so the check above means something)' test "$direct" = 204

[ "$fails" = 0 ] || { echo "$fails check(s) failed (-v keeps the logs)"; exit 1; }
echo "all checks passed"

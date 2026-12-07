#!/bin/sh
# ABOUTME: Installs or updates the accounts service on the wotlane VM (Debian 12): Node from Debian, the service files, the unit, the env
# ABOUTME: file and the nightly backup timer. Run on the VM as root from a folder holding accounts/. Does not touch Caddy.
# Usage: sudo sh accounts/deploy/install_vm.sh <google client id>
#   The client id is public (it ends in .apps.googleusercontent.com); no secret is involved. Caddy: add accounts/deploy/accounts.caddy
#   to the site block and reload it separately (the deploy owner's Caddyfile).
set -eu

client_id=${1:-}
# one line of letters, digits, dots, dashes and underscores: the id goes into the env file, where a newline would add a variable
if ! printf '%s' "$client_id" | grep -Eqx '[A-Za-z0-9._-]+\.apps\.googleusercontent\.com' || [ "$(printf '%s' "$client_id" | wc -l)" -ne 0 ]; then
  echo "error: give the Google OAuth client id (letters, digits, dots and dashes, ending in .apps.googleusercontent.com)" >&2
  exit 2
fi
src=$(cd "$(dirname "$0")/.." && pwd)
[ -f "$src/wotlane_accounts.mjs" ] || { echo "error: run from a checkout that has accounts/wotlane_accounts.mjs" >&2; exit 2; }

# Debian 12's nodejs is 18.x, which has everything the service uses (node:test, fetch, JWK keys)
if ! command -v node >/dev/null; then
  apt-get -qq update && apt-get -qq install -y nodejs >/dev/null
fi
major=$(node -p 'process.versions.node.split(".")[0]')
[ "$major" -ge 18 ] || { echo "error: node $major is too old (18 or later)" >&2; exit 1; }

install -d -m 755 /opt/wotlane/accounts
install -m 644 "$src"/google_token.mjs "$src"/store.mjs "$src"/server.mjs "$src"/signin_page.mjs "$src"/wotlane_accounts.mjs /opt/wotlane/accounts/
install -m 755 "$src"/deploy/backup.sh /opt/wotlane/accounts/
install -d -m 755 /etc/wotlane
printf 'WOTLANE_GOOGLE_CLIENT_ID=%s\n' "$client_id" >/etc/wotlane/accounts.env
chmod 644 /etc/wotlane/accounts.env
install -m 644 "$src"/deploy/wotlane-accounts.service "$src"/deploy/wotlane-accounts-backup.service "$src"/deploy/wotlane-accounts-backup.timer \
  /etc/systemd/system/
install -d -m 700 /var/backups/wotlane-accounts
systemctl daemon-reload
systemctl enable --now wotlane-accounts.service wotlane-accounts-backup.timer
systemctl restart wotlane-accounts.service
for try in 1 2 3 4 5 6 7 8 9 10; do
  curl -fsS http://127.0.0.1:7791/api/config && echo && break
  [ "$try" = 10 ] && { echo "error: the service does not answer; journalctl -u wotlane-accounts" >&2; exit 1; }
  sleep 1
done
echo "ok: wotlane-accounts runs; add accounts/deploy/accounts.caddy to the Caddyfile to open /api/*"

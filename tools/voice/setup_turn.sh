#!/bin/sh
# ABOUTME: Sets up voice chat's TURN relay (coturn) on the game server's VM: package, shared secret, /etc/turnserver.conf, service, and
# ABOUTME: the wotm_server flags. Run ON the VM by the deploy owner (sudo); it changes nothing in the firewall or the game server's unit.
set -eu

usage() {
    cat <<EOF
usage: sudo sh setup_turn.sh --external-ip <VM public IP> [--internal-ip <VM private IP>] [--dry-run | --check]

  Installs coturn, makes the shared secret /etc/wotlane/turn.secret (mode 600, kept when it exists), renders
  tools/voice/turnserver.conf.in into /etc/turnserver.conf (mode 600) and enables the coturn service. Then prints what is left to the
  deploy owner, which this script does not do: the firewall rule, and the wotm_server flags (docs/ONLINE.md "Voice chat").
  --internal-ip  default: the first address of \`hostname -I\`
  --dry-run      print the rendered config with the secret masked; change nothing
  --check        change nothing; with the relay running (needs python3), mint a credential from the secret as wotm_server does and ask the relay
                 (coturn's turnutils_uclient) to relay to a public address: it must refuse it (403), which also shows the credential works
EOF
}

ext='' int='' dry=0 check=0
while [ $# -gt 0 ]; do
    case $1 in
        --external-ip) ext=${2-}; shift 2 ;;
        --internal-ip) int=${2-}; shift 2 ;;
        --dry-run) dry=1; shift ;;
        --check) check=1; shift ;;
        -h|--help) usage; exit 0 ;;
        *) usage >&2; exit 2 ;;
    esac
done
[ -n "$ext" ] || { usage >&2; echo "setup_turn: --external-ip is required" >&2; exit 2; }
[ -n "$int" ] || int=$(hostname -I 2>/dev/null | awk '{print $1}')
[ -n "$int" ] || { echo "setup_turn: no private address found; pass --internal-ip" >&2; exit 1; }
# both go into the relay's allowed peer and listening addresses: a typo must stop here
ipv4() { printf %s "$1" | awk -F. 'NF == 4 { for (i = 1; i <= 4; i++) if ($i !~ /^[0-9]+$/ || $i > 255) exit 1; ok = 1 } END { exit !ok }'; }
ipv4 "$ext" || { echo "setup_turn: --external-ip $ext is not an IPv4 address" >&2; exit 2; }
ipv4 "$int" || { echo "setup_turn: --internal-ip $int is not an IPv4 address" >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
template=$here/turnserver.conf.in
[ -f "$template" ] || { echo "setup_turn: $template not found" >&2; exit 1; }

render() {   # render, with the secret in $TURN_SECRET (the environment, never a command line another user could read in ps)
    sed -e "s|@EXTERNAL_IP@|$ext|g" -e "s|@INTERNAL_IP@|$int|g" "$template" | awk '{ gsub(/@SECRET@/, ENVIRON["TURN_SECRET"]) } 1'
}

if [ "$dry" = 1 ]; then
    TURN_SECRET='<secret>' render
    exit 0
fi
[ "$(id -u)" = 0 ] || { echo "setup_turn: run with sudo" >&2; exit 1; }

if [ "$check" = 1 ]; then
    [ -s /etc/wotlane/turn.secret ] || { echo "setup_turn: no /etc/wotlane/turn.secret: run without --check first" >&2; exit 1; }
    command -v turnutils_uclient >/dev/null 2>&1 || { echo "setup_turn: turnutils_uclient not found (it comes with the coturn package)" >&2; exit 1; }
    user="$(( $(date +%s) + 120 )):setupcheck"
    # the HMAC as wotm_server makes it; the secret is read from its file, never put on a command line
    pass=$(python3 -c 'import base64, hashlib, hmac, sys; k = open("/etc/wotlane/turn.secret").read().strip().encode(); print(base64.b64encode(hmac.new(k, sys.argv[1].encode(), hashlib.sha1).digest()).decode())' "$user")
    out=$(timeout 10 turnutils_uclient -u "$user" -w "$pass" -p 3478 -e 8.8.8.8 -r 53 -n 1 -c -X "$int" 2>&1 || true)
    if printf %s "$out" | grep -q 'error 403'; then
        echo "ok: the relay took the credential and refused a public peer (403): it is a closed relay"
        exit 0
    fi
    printf '%s\n' "$out" | tail -5
    echo "setup_turn: the relay did not refuse the public peer with 403 (wrong secret, relay not running, or not closed)" >&2
    exit 1
fi

command -v turnserver >/dev/null 2>&1 || { apt-get update -q && apt-get install -y -q coturn; }
[ -d /etc/wotlane ] || install -d -m 755 /etc/wotlane   # an existing one keeps its mode (server.env lives there)
if [ ! -s /etc/wotlane/turn.secret ]; then
    umask 077
    head -c 32 /dev/urandom | od -An -tx1 | tr -d ' \n' >/etc/wotlane/turn.secret
    echo >>/etc/wotlane/turn.secret
fi
chmod 600 /etc/wotlane/turn.secret
umask 077
TURN_SECRET=$(tr -d '\n' </etc/wotlane/turn.secret) render >/etc/turnserver.conf.new
chown root:turnserver /etc/turnserver.conf.new 2>/dev/null && chmod 640 /etc/turnserver.conf.new || chmod 600 /etc/turnserver.conf.new
mv /etc/turnserver.conf.new /etc/turnserver.conf
# Debian's package starts coturn only with TURNSERVER_ENABLED=1 in /etc/default/coturn (older packages)
[ -f /etc/default/coturn ] && sed -i 's/^#\?TURNSERVER_ENABLED=.*/TURNSERVER_ENABLED=1/' /etc/default/coturn
# the game server comes first on this small VM: coturn runs at a lower CPU priority and a smaller CPU share than wotm_server
install -d -m 755 /etc/systemd/system/coturn.service.d
printf '[Service]\nNice=10\nCPUWeight=20\n' >/etc/systemd/system/coturn.service.d/wotlane.conf
systemctl daemon-reload
systemctl enable coturn >/dev/null 2>&1 || true
systemctl restart coturn
sleep 1
systemctl is-active --quiet coturn || { journalctl -u coturn -n 20 --no-pager; echo "setup_turn: coturn did not stay up" >&2; exit 1; }
echo "coturn is up on $int:3478 (public $ext), relay ports 49160-49999 UDP"
cat <<EOF

Left to the deploy owner (this script does not do them):
1. Firewall (GCP): allow UDP 3478, TCP 3478 and UDP 49160-49999 to the VM, e.g.
     gcloud compute firewall-rules create wotlane-turn --network default --direction INGRESS \\
       --allow udp:3478,tcp:3478,udp:49160-49999 --target-tags <the VM's network tag>
2. wotm_server: give it the secret as a systemd credential and the URLs (coord scripts/wotlane-server.service):
     LoadCredential=turn.secret:/etc/wotlane/turn.secret
     and in /etc/wotlane/server.env:
     WOTM_SERVER_VOICE="--turn-secret-file /run/credentials/wotlane-server.service/turn.secret --turn-urls turn:ws.playwotm.com:3478?transport=udp,turn:ws.playwotm.com:3478?transport=tcp"
     with \$WOTM_SERVER_VOICE added to the unit's ExecStart, then restart wotlane-server.
3. sudo sh setup_turn.sh --external-ip $ext --check: the relay must refuse a public peer (403).
4. On the site, from two browsers on different networks, both in the world with voice on: wotmVoice.stats() in each page's console
   must show the link connected, relay on both ends. This is also the check that Google Cloud carries the relay's traffic to its own
   public address (both ends of every link are this relay); if links stay "new" or "failed", read journalctl -u coturn.
EOF

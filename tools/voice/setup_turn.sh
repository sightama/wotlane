#!/bin/sh
# ABOUTME: Sets up voice chat's fallback TURN relay (coturn) on the game server's VM: package, shared secret, /etc/turnserver.conf, service, and
# ABOUTME: the wotm_server flags. Run ON the VM by the deploy owner (sudo); it changes nothing in the firewall or the game server's unit.
set -eu

usage() {
    cat <<EOF
usage: sudo sh setup_turn.sh --external-ip <VM public IP> [--internal-ip <VM private IP>] [--dry-run]

  Installs coturn, makes the shared secret /etc/wotlane/turn.secret (mode 600, kept when it exists), renders
  tools/voice/turnserver.conf.in into /etc/turnserver.conf (mode 600) and enables the coturn service. Then prints what is left to the
  deploy owner, which this script does not do: the firewall rule, and the wotm_server flags (docs/ONLINE.md "Voice chat").
  --internal-ip  default: the first address of \`hostname -I\`
  --dry-run      print the rendered config with the secret masked; change nothing
EOF
}

ext='' int='' dry=0
while [ $# -gt 0 ]; do
    case $1 in
        --external-ip) ext=${2-}; shift 2 ;;
        --internal-ip) int=${2-}; shift 2 ;;
        --dry-run) dry=1; shift ;;
        -h|--help) usage; exit 0 ;;
        *) usage >&2; exit 2 ;;
    esac
done
[ -n "$ext" ] || { usage >&2; echo "setup_turn: --external-ip is required" >&2; exit 2; }
[ -n "$int" ] || int=$(hostname -I 2>/dev/null | awk '{print $1}')
[ -n "$int" ] || { echo "setup_turn: no private address found; pass --internal-ip" >&2; exit 1; }
here=$(cd "$(dirname "$0")" && pwd)
template=$here/turnserver.conf.in
[ -f "$template" ] || { echo "setup_turn: $template not found" >&2; exit 1; }

render() {   # render <secret>
    sed -e "s|@EXTERNAL_IP@|$ext|g" -e "s|@INTERNAL_IP@|$int|g" -e "s|@SECRET@|$1|g" "$template"
}

if [ "$dry" = 1 ]; then
    render '<secret>'
    exit 0
fi
[ "$(id -u)" = 0 ] || { echo "setup_turn: run with sudo" >&2; exit 1; }

command -v turnserver >/dev/null 2>&1 || { apt-get update -q && apt-get install -y -q coturn; }
install -d -m 755 /etc/wotlane
if [ ! -s /etc/wotlane/turn.secret ]; then
    umask 077
    head -c 32 /dev/urandom | od -An -tx1 | tr -d ' \n' >/etc/wotlane/turn.secret
    echo >>/etc/wotlane/turn.secret
fi
chmod 600 /etc/wotlane/turn.secret
secret=$(tr -d '\n' </etc/wotlane/turn.secret)
umask 077
render "$secret" >/etc/turnserver.conf.new
chown root:turnserver /etc/turnserver.conf.new 2>/dev/null && chmod 640 /etc/turnserver.conf.new || chmod 600 /etc/turnserver.conf.new
mv /etc/turnserver.conf.new /etc/turnserver.conf
# Debian's package starts coturn only with TURNSERVER_ENABLED=1 in /etc/default/coturn (older packages)
[ -f /etc/default/coturn ] && sed -i 's/^#\?TURNSERVER_ENABLED=.*/TURNSERVER_ENABLED=1/' /etc/default/coturn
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
3. Check from a browser on another network: tools/browser_mp_test/voice.mjs runs locally; on the site, two pages in the world with
   voice on must show "relay" in wotmVoice.stats().
EOF

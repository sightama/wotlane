#!/bin/sh
# ABOUTME: Local proof of dropin_live.mjs --copy: a local world server whose copy host starts only when its --copy-wake script runs,
# ABOUTME: the built site, and the drop-in run; with presses it must pass, with --no-press it must fail (nothing wakes the copy).
set -eu
usage() {
    cat <<EOF
usage: sh tools/browser_mp_test/dropin_copy_local.sh --runtime <runtime folder> --site <built web_dist> --out <dir> [--no-press]
                                                     [--browser firefox|chromium-gpu] [--server <wotm_server>]
  --runtime  the runtime of the same build as the site: its build_dev/ps2xRuntime/wotm is the copy, discroot/SCUS_971.97 and
             .wotm_iso its files, web_data the site's disc
  --site     the built page (e.g. runtime/web_dist_deploy_<commit>)
  --out      folder for server.log, copyhost.log, wake.log, dropin.txt and the page logs (made if missing)
  --no-press the members press nothing: the copy must not wake and the run must fail
  --browser  dropin_live's browser (default firefox)
  --server   the wotm_server to run (default native/net/build/wotm_server of this checkout)
The copy host is a second wotm_server --copy-host on this machine, started by the server's wake script on its first real press and
stopped by its stop; nothing starts it otherwise. Browsers run headless and muted, the copy headless and muted. Exit status is
dropin_live's (0 PASSED). Queue it through heavy-run: it runs three browsers and a native game.
EOF
}
repo=$(cd "$(dirname "$0")/../.." && pwd)
runtime="" site="" out="" nopress="" browser=firefox server="$repo/native/net/build/wotm_server"
while [ $# -gt 0 ]; do
    case "$1" in
        --runtime) runtime=${2:?--runtime needs a folder}; shift 2 ;;
        --site) site=${2:?--site needs a folder}; shift 2 ;;
        --out) out=${2:?--out needs a folder}; shift 2 ;;
        --browser) browser=${2:?--browser needs a name}; shift 2 ;;
        --server) server=${2:?--server needs a program}; shift 2 ;;
        --no-press) nopress=--no-press; shift ;;
        -h|--help) usage; exit 0 ;;
        *) echo "dropin_copy_local: unknown argument $1" >&2; usage >&2; exit 2 ;;
    esac
done
[ -n "$runtime" ] && [ -n "$site" ] && [ -n "$out" ] || { usage >&2; exit 2; }
runtime=$(cd "$runtime" && pwd) site=$(cd "$site" && pwd)
exe="$runtime/build_dev/ps2xRuntime/wotm" elf="$runtime/discroot/SCUS_971.97"
for f in "$server" "$exe" "$elf" "$runtime/.wotm_iso" "$runtime/web_data/game.iso" "$site/version.json"; do
    [ -e "$f" ] || { echo "dropin_copy_local: missing $f" >&2; exit 2; }
done
iso=$(cat "$runtime/.wotm_iso")
mkdir -p "$out"
out=$(cd "$out" && pwd)

# three free local ports in a row from a start picked by this script's PID
free() { ! nc -z 127.0.0.1 "$1" 2>/dev/null; }
base=$((20000 + $$ % 20000))
while ! { free "$base" && free $((base + 1)) && free $((base + 2)) && free $((base + 3)); }; do base=$((base + 4)); done
tcp=$base ws=$((base + 1)) copyport=$((base + 2)) web=$((base + 3))

printf 'a-local-secret-of-the-copy-host-0123\n' > "$out/copy.secret"
chmod 600 "$out/copy.secret"
# the wake script: start runs the copy host detached (its output in copyhost.log, its PID in copyhost.pid), stop ends that PID
cat > "$out/wake.sh" <<EOF
#!/bin/sh
echo "\$(date '+%T') \$1" >> "$out/wake.log"
case "\$1" in
    start)
        if [ -f "$out/copyhost.pid" ] && kill -0 "\$(cat "$out/copyhost.pid")" 2>/dev/null; then exit 0; fi
        nohup "$server" --copy-host 127.0.0.1:$copyport --copy-secret-file "$out/copy.secret" --sim-exe "$exe" --sim-elf "$elf" \\
            --sim-iso "$iso" --sim-log "$out" </dev/null >>"$out/copyhost.log" 2>&1 &
        echo \$! > "$out/copyhost.pid" ;;
    stop)
        [ -f "$out/copyhost.pid" ] && kill "\$(cat "$out/copyhost.pid")" 2>/dev/null; rm -f "$out/copyhost.pid" ;;
esac
exit 0
EOF
chmod 755 "$out/wake.sh"
rm -f "$out/wake.log" "$out/copyhost.pid"

# every process this script starts is stopped on any exit: an early stop, INT, TERM or the end of the run
pids="" serverpid="" nodepid=""
cleanup() {
    set +e
    trap - EXIT INT TERM
    [ -f "$out/copyhost.pid" ] && kill "$(cat "$out/copyhost.pid")" 2>/dev/null
    for p in $nodepid $pids; do kill "$p" 2>/dev/null; done
    wait 2>/dev/null
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

"$server" --port "$tcp" --ws-port "$ws" --world --world-bots --world-wait 20 --diag-dir "$out/diag" \
    --copy-secret-file "$out/copy.secret" --copy-listen "127.0.0.1:$copyport" --copy-wake "$out/wake.sh" --copy-wake-idle 1 \
    >"$out/server.log" 2>&1 &
serverpid=$!
pids="$pids $serverpid"
python3 "$repo/tools/serve_web.py" --port "$web" --site "$site" --data "$runtime/web_data" >"$out/serve_web.log" 2>&1 &
pids="$pids $!"
# both servers answer before the run: a dead wotm_server would otherwise pass for a --no-press proof
up=0
for _ in $(seq 1 100); do
    kill -0 "$serverpid" 2>/dev/null || { echo "dropin_copy_local: wotm_server exited before the run (see $out/server.log)" >&2; exit 2; }
    nc -z 127.0.0.1 "$tcp" 2>/dev/null && { up=1; break; }
    sleep 0.2
done
[ "$up" -eq 1 ] || { echo "dropin_copy_local: wotm_server never listened on port $tcp (see $out/server.log)" >&2; exit 2; }
up=0
for _ in $(seq 1 50); do curl -sf "http://127.0.0.1:$web/" >/dev/null && { up=1; break; }; sleep 0.2; done
[ "$up" -eq 1 ] || { echo "dropin_copy_local: the site never answered on port $web (see $out/serve_web.log)" >&2; exit 2; }

status=0
node "$repo/tools/browser_mp_test/dropin_live.mjs" --url "http://127.0.0.1:$web/?server=ws://127.0.0.1:$ws" --browser "$browser" \
    --copy $nopress --server-log "$out/server.log" --out "$out/pages" >"$out/dropin.txt" 2>&1 &
nodepid=$!
wait "$nodepid" || status=$?
nodepid=""
grep -E 'copy|state|seat|stopped|PASSED|FAILED' "$out/dropin.txt" || true
echo "wake script runs: $(tr '\n' ' ' < "$out/wake.log" 2>/dev/null || echo none)"
echo "logs: $out"
kill -0 "$serverpid" 2>/dev/null || { echo "dropin_copy_local: wotm_server exited during the run, so the run proves nothing (see $out/server.log)" >&2; exit 2; }
exit "$status"

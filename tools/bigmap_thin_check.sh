#!/bin/sh
# ABOUTME: Checks that a native 128 MB thin player plays a big-map world fight through the server copy's stream, and that a 64 MB
# ABOUTME: client is refused that world (docs/investigacoes/2026-12-16/supermap-thin-client). Exit 0 when every check passes.
set -eu
. "$(dirname "$0")/posix_env.sh"

usage() {
    cat <<EOF
usage: sh tools/bigmap_thin_check.sh --mods <folder> [--out <folder>] [--seconds <s>] [--port <tcp port>]
  --mods     a mods folder with one mod holding levels/CENTRAL.json that says "bigMap": true (CENTRAL, stage 1, is the world's city
             here; tools/levelpatch_golden.py --keep DIR makes patches to start from)
  --out      where the logs go (default: a temporary folder)
  --seconds  how long the thin player runs (default 90)
  --port     the server's lobby port (default 7871; the match port is the next one)
What runs: wotm_server --world on cities 1,4 with --bigmap-stages 1, the server clock and the thin stream, its copy the 128 MB build
(runtime/build_server, tools/setup_server_build.sh); a thin player from the same build joins with tools/net_lobby.py --thin --ram 128
and runs hidden and silent; a 64 MB client (no --ram) tries the same world. Checks:
  1. the 64 MB client is refused with the big-map reason;
  2. the copy and the thin player each turn the big-map gate on and apply the patch with the moved table's 2048 Interactives;
  3. the thin player draws the copy's frames ("[thin] frame N: 300 frames drawn").
Run it under heavy-run; every game runs hidden and muted.
EOF
}
mods='' out='' seconds=90 port=7871
while [ $# -gt 0 ]; do
    case $1 in --mods|--out|--seconds|--port) [ $# -ge 2 ] || { usage >&2; exit 2; } ;; esac
    case $1 in
        -h|--help) usage; exit 0 ;;
        --mods) mods=$(cd "$2" && pwd); shift 2 ;;
        --out) out=$2; shift 2 ;;
        --seconds) seconds=$2; shift 2 ;;
        --port) port=$2; shift 2 ;;
        *) usage >&2; exit 2 ;;
    esac
done
[ -n "$mods" ] || { usage >&2; exit 2; }
rt=$(runtime_dir)
exe=$rt/build_server/ps2xRuntime/wotm
[ -x "$exe" ] || fail "no $exe (sh tools/setup_server_build.sh)"
server=$REPO/native/net/build/wotm_server
[ -x "$server" ] || fail "no $server (sh tools/test_net.sh notest)"
[ -f "$rt/.wotm_iso" ] || fail "no $rt/.wotm_iso (sh tools/setup_runtime.sh)"
iso=$(cat "$rt/.wotm_iso")
build=$(cat "$rt/build_server/ps2xRuntime/wotm.buildid")
grep -rqs '"bigMap": *true' "$mods"/*/levels/CENTRAL.json "$mods"/*/levels/central.json || fail "no levels/CENTRAL.json with \"bigMap\": true in $mods"
[ -n "$out" ] || out=$(mktemp -d "${TMPDIR:-/tmp}/bigmap_thin.XXXXXX")
mkdir -p "$out"
out=$(cd "$out" && pwd)
pids=''
cleanup() { for p in $pids; do kill "$p" 2>/dev/null || true; done; }
trap cleanup EXIT INT TERM
bad=0
check() { if [ "$1" = ok ]; then echo "ok      $2"; else echo "FAILED  $2"; bad=$((bad + 1)); fi; }

"$server" --port "$port" --world --world-bots --world-wait 20 --world-stages 1,4 --bigmap-stages 1 --server-clock --thin-stream \
    --sim-exe "$exe" --sim-elf "$rt/discroot/SCUS_971.97" --sim-iso "$iso" --sim-log "$out" --sim-env "WOTM_MODS=$mods" \
    >"$out/server.log" 2>&1 &
pids="$pids $!"
caffeinate -d -u -w $$ &   # a hidden window hangs at "opening the window" once the display sleeps
pids="$pids $!"
sleep 1

# the thin player: joins (its lobby connection stays), then its game runs with the match's environment
python3 "$REPO/tools/net_lobby.py" --server "127.0.0.1:$port" --build "$build" --code WRLD --name T1 --monster 3 --thin --ram 128 --stay \
    >"$out/thin.env" 2>"$out/thin.lobby.log" &
lobby=$!
pids="$pids $lobby"
for i in $(seq 1 120); do grep -q '^WOTM_NET=' "$out/thin.env" 2>/dev/null && break; sleep 1; done
grep -q '^WOTM_NET=' "$out/thin.env" || fail "the thin player got no match (see $out/thin.lobby.log and $out/server.log)"
# the 64 MB client: refused the world, whose fight is on the big map
if python3 "$REPO/tools/net_lobby.py" --server "127.0.0.1:$port" --build "$build" --code WRLD --name S1 --monster 4 \
    >"$out/small.env" 2>"$out/small.lobby.log"; then
    check bad "a 64 MB client was let into the big-map world"
elif grep -q 'big map' "$out/small.lobby.log"; then
    check ok "a 64 MB client is refused the big-map world: $(head -c 120 "$out/small.lobby.log" | tr '\n' ' ')"
else
    check bad "a 64 MB client failed for another reason: $(head -c 200 "$out/small.lobby.log" | tr '\n' ' ')"
fi
(
    set -a
    . "$out/thin.env"
    set +a
    export PS2X_CD_IMAGE="$iso" PS2X_NO_VU1=1 PS2X_NO_VIF1=1 PS2X_NO_GS=1 PS2X_SCENE=1 PS2X_FMV=1 WOTM_MUTE=1 WOTM_BACKGROUND=2 \
        WOTM_SETTINGS=0 WOTM_MODS="$mods"
    cd "$rt/discroot" && exec gtimeout "$seconds" "$exe" "$rt/discroot/SCUS_971.97"
) >/dev/null 2>"$out/thin.err.log" || true

copy=$(ls "$out"/copy-WRLD*.log 2>/dev/null | head -1)
for who in copy thin; do
    log=$out/thin.err.log
    [ "$who" = copy ] && log=${copy:-/dev/null}
    if grep -q '^\[bigmap\] on' "$log" && grep -q '^\[levels\] CENTRAL <- ' "$log" && grep -q 'of 2048 before the patch' "$log"; then
        check ok "$who: the big-map gate on, the patch applied with 2048 Interactives"
    else
        check bad "$who: no big-map load ($(grep -m1 -E '^\[(bigmap|levels)\]' "$log" | head -c 160))"
    fi
done
if drawn=$(grep -m1 '^\[thin\] frame [0-9]*: 300 frames drawn' "$out/thin.err.log"); then
    check ok "the thin player draws the copy's frames: $drawn"
else
    check bad "the thin player drew no frames (see $out/thin.err.log)"
fi
echo "$bad failed (logs: $out)"
[ "$bad" = 0 ]

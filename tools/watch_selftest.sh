#!/bin/sh
# ABOUTME: Native spectator check: a local wotm_server --world, one native member (the game's AI drives every seat) and a native watcher that
# ABOUTME: comes mid-fight (WATCH), gets the room's state and watches; the watcher's hashes must match the room's and the room never waits for it.
set -eu
. "$(dirname "$0")/posix_env.sh"

usage() {
    cat <<EOF
usage: sh tools/watch_selftest.sh [--watch-after <s>] [--run-after <s>] [--build <dir>] [--out <dir>]
  --watch-after  seconds of fight before the watcher comes (default 25)
  --run-after    seconds the watcher must keep watching after it caught up (default 20)
  --build        build folder inside the runtime folder (default build_dev)
  --out          where the logs go (default <runtime>/watch_selftest_<pid>)
A local wotm_server --world (native/net/build, sh tools/test_net.sh notest) with a 5 s countdown; Ana's native game joins the world
(WOTM_AIVSAI: the AI fights with every seat), and after --watch-after seconds Wes's native game watches it (tools/net_lobby.py --watch):
it must get the state, catch up and watch, with every state hash matching the room's; the server must log no desync and no watcher
dropped. Both games run hidden (WOTM_BACKGROUND=2) and silent (WOTM_MUTE=1). Exit status 0 when every check passes.
EOF
}

watch_after=25 run_after=20 build=build_dev out=
while [ $# -gt 0 ]; do
    case $1 in --watch-after|--run-after|--build|--out) [ $# -ge 2 ] || { usage >&2; exit 2; } ;; esac
    case $1 in
        -h|--help) usage; exit 0 ;;
        --watch-after) watch_after=$2; shift 2 ;;
        --run-after) run_after=$2; shift 2 ;;
        --build) build=$2; shift 2 ;;
        --out) out=$2; shift 2 ;;
        *) usage >&2; exit 2 ;;
    esac
done
rt=$(runtime_dir)
exe=$rt/$build/ps2xRuntime/wotm
[ -x "$exe" ] || fail "no $exe (sh tools/build_runtime.sh)"
elf=$rt/discroot/SCUS_971.97
[ -f "$elf" ] || fail "no $elf (sh tools/setup_runtime.sh)"
server=$REPO/native/net/build/wotm_server
[ -x "$server" ] || fail "no $server (sh tools/test_net.sh notest)"
if [ -z "${PS2X_CD_IMAGE:-}" ]; then
    [ -f "$rt/.wotm_iso" ] || fail "no ISO: set PS2X_CD_IMAGE (or run sh tools/setup_runtime.sh)"
    PS2X_CD_IMAGE=$(cat "$rt/.wotm_iso")
fi
[ -n "$out" ] || out=$rt/watch_selftest_$$
case $out in /*) ;; *) out=$PWD/$out ;; esac
mkdir -p "$out"
need timeout caffeinate python3
build_id=$(python3 "$REPO/tools/build_id.py")
port=$((7900 + $$ % 90))

export PS2X_CD_IMAGE PS2X_NO_VU1=1 PS2X_NO_VIF1=1 PS2X_NO_GS=1 PS2X_SCENE=1 PS2X_FMV=1 WOTM_MUTE=1 WOTM_AIVSAI=1
export WOTM_BACKGROUND="${WOTM_BACKGROUND:-2}"
pids=
cleanup() {
    for p in $pids; do kill "$p" 2>/dev/null || true; done
}
trap cleanup EXIT INT TERM

echo "== server on port $port (logs in $out)"
"$server" --port "$port" --world --world-bots --world-wait 5 --delay 3 >"$out/server.log" 2>&1 &
pids="$pids $!"
sleep 0.5

# the member: its lobby connection stays up in the background (the world takes a page's lobby socket going away as a leave)
echo "== Ana joins the world"
python3 "$REPO/tools/net_lobby.py" --server "127.0.0.1:$port" --code WRLD --name Ana --monster 3 --build "$build_id" >"$out/ana.env" 2>"$out/ana.lobby.log" || {
    cat "$out/ana.lobby.log" >&2; fail "Ana could not join the world"; }
grep -q '^WOTM_NETTOKEN=' "$out/ana.env" || { cat "$out/ana.env" >&2; fail "no MATCH for Ana"; }
run_game() {   # <env file> <log>: the game in discroot with the match environment, hidden and silent
    (cd "$rt/discroot" && set -a && . "$1" && set +a && exec caffeinate -d -i -s "$exe" "$elf" 2>"$2" >/dev/null) &
    pids="$pids $!"
    echo "$!"
}
ana_pid=$(run_game "$out/ana.env" "$out/ana.err.log")
echo "== Ana's game is pid $ana_pid; waiting for the fight"
for i in $(seq 1 120); do grep -q '^\[net\] start: player' "$out/ana.err.log" 2>/dev/null && break; sleep 1; done
grep -q '^\[net\] start: player' "$out/ana.err.log" || { tail -20 "$out/ana.err.log" >&2; fail "Ana's game never reached the fight"; }
sleep "$watch_after"

echo "== Wes watches the fight in progress"
python3 "$REPO/tools/net_lobby.py" --server "127.0.0.1:$port" --code WRLD --watch --name Wes --build "$build_id" >"$out/wes.env" 2>"$out/wes.lobby.log" || {
    cat "$out/wes.lobby.log" >&2; fail "Wes could not watch the world"; }
grep -q '^WOTM_NETWATCH=1' "$out/wes.env" || { cat "$out/wes.env" >&2; fail "Wes's MATCH line has no watch=1"; }
grep -q '^WOTM_NETJOIN=1' "$out/wes.env" || fail "Wes's MATCH line has no join=1 (a fight in progress sends the state first)"
wes_pid=$(run_game "$out/wes.env" "$out/wes.err.log")
echo "== Wes's game is pid $wes_pid; waiting for it to catch up"
for i in $(seq 1 180); do grep -q 'caught up at frame .*, watching' "$out/wes.err.log" 2>/dev/null && break; grep -q '^\[net\] stopped' "$out/wes.err.log" 2>/dev/null && break; sleep 1; done
status=0
check() {   # <text> <ok: 0/1>
    if [ "$2" -eq 0 ]; then echo "ok      $1"; else echo "FAILED  $1"; status=1; fi
}
grep -q '^\[net\] start: watching the fight' "$out/wes.err.log"; check "Wes's game runs as a spectator (no seat)" $?
grep -q '^\[dropin\] restored the state of frame' "$out/wes.err.log"; check "Wes restored the room's state" $?
grep -q 'caught up at frame .*, watching' "$out/wes.err.log"; check "Wes caught up and watches" $?
grep -q 'Wes watches the fight in progress' "$out/server.log"; check "the server lists Wes as a watcher of the fight in progress" $?
sleep "$run_after"
grep -q "Wes's state differs" "$out/server.log" && d=1 || d=0; check "Wes's state hashes matched the room's" $d
grep -q 'Wes stopped watching' "$out/server.log" && d=1 || d=0; check "Wes kept watching for $run_after s" $d
grep -q 'takes seat .* over' "$out/server.log" && d=1 || d=0; check "no seat changed hands" $d
grep -qi 'DESYNC' "$out/server.log" && d=1 || d=0; check "the server saw no desync" $d
grep -q '^\[net\] stopped' "$out/ana.err.log" && d=1 || d=0; check "Ana's fight went on" $d
grep -q '^\[net\] stopped' "$out/wes.err.log" && d=1 || d=0; check "Wes's game never stopped" $d
grep -E '^\[dropin\] (restored|caught up)|^\[net\] start' "$out/wes.err.log" | head -5
grep -E 'watches the fight|state at frame|stopped watching|state differs' "$out/server.log" | head -8
echo "logs: $out"
exit $status

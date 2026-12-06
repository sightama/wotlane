#!/bin/sh
# ABOUTME: Native check of the server's own copy of a world fight: a local wotm_server --world --sim-exe, native members (the AI drives
# ABOUTME: every seat), the headless copy the server starts, an optional mid-fight joiner and an optional member made to desync.
set -eu
. "$(dirname "$0")/posix_env.sh"

usage() {
    cat <<EOF
usage: sh tools/copy_selftest.sh [--members 1|2] [--desync-at <frame>] [--join-after <s>] [--run <s>] [--build <dir>] [--out <dir>]
  --members     native members in the world fight (default 1); with 2 both join before the countdown ends
  --desync-at   the second member's state is made to differ at this fight frame (WOTM_DESYNC_AT; needs --members 2): the copy
                must take that member out while the first member and the copy play on
  --join-after  seconds of fight before a native joiner comes (default 30; 0: none): its state must come from the copy alone
  --run         seconds of fight in all (default 90)
  --build       build folder inside the runtime folder (default build_dev)
  --out         where the logs go (default <runtime>/copy_selftest_<pid>)
A local wotm_server --world (native/net/build, sh tools/test_net.sh notest) with a 5 s countdown and --sim-exe: the server starts the
headless game as its copy of the fight. Every game (members, joiner, copy) writes its per-frame state hash (WOTM_STATEHASH) and runs
the AI on every seat (WOTM_AIVSAI=1, given to the copy with --sim-env). Checks: the copy reached the fight and was never out, decided
hash frames, every frame the first member and the copy both ran is the same state (tools/statediff.py), the joiner's state came from
the copy and no member sent one, the member made to desync was taken out and the rest played on, the copy reported a score. Members
run hidden (WOTM_BACKGROUND=2), everything silent (WOTM_MUTE=1). Prints the copy's [headless] cost lines. Exit status 0 when every
check passes.
EOF
}

members=1 desync_at= join_after=30 run=90 build=build_dev out=
while [ $# -gt 0 ]; do
    case $1 in --members|--desync-at|--join-after|--run|--build|--out) [ $# -ge 2 ] || { usage >&2; exit 2; } ;; esac
    case $1 in
        -h|--help) usage; exit 0 ;;
        --members) members=$2; shift 2 ;;
        --desync-at) desync_at=$2; shift 2 ;;
        --join-after) join_after=$2; shift 2 ;;
        --run) run=$2; shift 2 ;;
        --build) build=$2; shift 2 ;;
        --out) out=$2; shift 2 ;;
        *) usage >&2; exit 2 ;;
    esac
done
case $members in 1|2) ;; *) fail "--members takes 1 or 2" ;; esac
[ -z "$desync_at" ] || [ "$members" -eq 2 ] || fail "--desync-at needs --members 2"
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
[ -n "$out" ] || out=$rt/copy_selftest_$$
case $out in /*) ;; *) out=$PWD/$out ;; esac
mkdir -p "$out/diag"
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

echo "== server on port $port with its copy (logs in $out)"
"$server" --port "$port" --world --world-wait 5 --delay 3 --diag-dir "$out/diag" \
    --sim-exe "$exe" --sim-elf "$elf" --sim-iso "$PS2X_CD_IMAGE" --sim-log "$out" \
    --sim-env WOTM_AIVSAI=1 --sim-env "WOTM_STATEHASH=$out/copy.hash" >"$out/server.log" 2>&1 &
server_pid=$!
pids="$pids $server_pid"
sleep 0.5

lobby() {   # <name> <monster> <env file> [more net_lobby.py words]: joins the world and writes the game's environment
    name=$1 monster=$2 env=$3
    shift 3
    python3 "$REPO/tools/net_lobby.py" --server "127.0.0.1:$port" --code WRLD --name "$name" --monster "$monster" --build "$build_id" "$@" \
        >"$env" 2>"$env.lobby.log"
}
run_game() {   # <env file> <log> [NAME=value...]: the game in discroot with the match environment, hidden and silent; prints its pid
    envf=$1 log=$2
    shift 2
    (cd "$rt/discroot" && set -a && . "$envf" && for v in "$@"; do export "$v"; done && set +a && exec caffeinate -d -u "$exe" "$elf" 2>"$log" >/dev/null) &
    pids="$pids $!"
    echo "$!"
}

echo "== members join the world"
lobby Ana 3 "$out/ana.env" &
lobby_a=$!
if [ "$members" -eq 2 ]; then
    lobby Bia 2 "$out/bia.env" &
    lobby_b=$!
    wait "$lobby_b" || { cat "$out/bia.env.lobby.log" >&2; fail "Bia could not join the world"; }
fi
wait "$lobby_a" || { cat "$out/ana.env.lobby.log" >&2; fail "Ana could not join the world"; }
ana_pid=$(run_game "$out/ana.env" "$out/ana.err.log" "WOTM_STATEHASH=$out/ana.hash")
if [ "$members" -eq 2 ]; then
    bia_pid=$(run_game "$out/bia.env" "$out/bia.err.log" "WOTM_STATEHASH=$out/bia.hash" ${desync_at:+"WOTM_DESYNC_AT=$desync_at"})
fi
for i in $(seq 1 120); do grep -q '^\[net\] start: player' "$out/ana.err.log" 2>/dev/null && break; sleep 1; done
grep -q '^\[net\] start: player' "$out/ana.err.log" || { tail -20 "$out/ana.err.log" >&2; fail "Ana's game never reached the fight"; }
echo "== the fight runs"
t0=$(date +%s)
if [ "$join_after" -gt 0 ]; then
    sleep "$join_after"
    echo "== Cy joins the fight in progress"
    lobby Cy 4 "$out/cy.env" || { cat "$out/cy.env.lobby.log" >&2; fail "Cy could not join the world"; }
    grep -q '^WOTM_NETJOIN=1' "$out/cy.env" || fail "Cy's MATCH line has no join=1"
    cy_pid=$(run_game "$out/cy.env" "$out/cy.err.log" "WOTM_STATEHASH=$out/cy.hash")
fi
left=$((run - ($(date +%s) - t0)))
[ "$left" -gt 0 ] && sleep "$left"

status=0
check() {   # <text> <ok: 0/1>
    if [ "$2" -eq 0 ]; then echo "ok      $1"; else echo "FAILED  $1"; status=1; fi
}
copy_log=$out/copy-WRLD.log
grep -q "the server's copy of the fight starts (pid" "$out/server.log"; check "the server started its copy" $?
grep -q '(server) reached the match (watching)' "$out/server.log"; check "the copy reached the fight" $?
grep -q '^\[boot\].*no window (WOTM_HEADLESS)' "$copy_log"; check "the copy runs headless" $?
grep -q "copy of the fight is out" "$out/server.log" && d=1 || d=0; check "the copy stayed in the fight" $d
grep -q 'event=sim_desync' "$out/diag"/* 2>/dev/null && d=1 || d=0; check "no member's state left the copy alone" $d
grep -q '^\[net\] stopped' "$out/ana.err.log" && d=1 || d=0; check "Ana's fight went on" $d
grep -q 'event=score' "$out/diag"/* 2>/dev/null; check "the copy reported the kills and deaths (Score)" $?
if [ "$join_after" -gt 0 ]; then
    grep -q "(server) sends the fight's state at frame" "$out/server.log"; check "the joiner's state was asked of the copy" $?
    grep -q "arrived (.*1 of 1 donor(s) alike)" "$out/server.log"; check "the copy's state went to the joiner on its own" $?
    grep -q '^\[dropin\] sent the state' "$out/ana.err.log" ${bia_pid:+"$out/bia.err.log"} && d=1 || d=0; check "no member uploaded a state" $d
    grep -q '^\[dropin\] restored the state of frame' "$out/cy.err.log"; check "Cy restored the copy's state" $?
    grep -q 'Cy takes seat .* over' "$out/server.log"; check "Cy took the seat" $?
fi
if [ -n "$desync_at" ]; then
    grep -q "DESYNC frame .*: Bia's state differs from the others': taken out" "$out/server.log"; check "Bia (made to desync) was taken out" $?
    grep -q "^\[net\] stopped.*taken out" "$out/bia.err.log"; check "Bia's game was told" $?
fi
echo "== state hashes, frame by frame"
python3 "$REPO/tools/statediff.py" "$out/ana.hash" "$out/copy.hash"; check "Ana and the copy: the same state on every frame both ran" $?
if [ "$members" -eq 2 ] && [ -z "$desync_at" ]; then
    python3 "$REPO/tools/statediff.py" "$out/bia.hash" "$out/copy.hash"; check "Bia and the copy: the same state on every frame both ran" $?
fi
echo "== the members leave: the match ends and the copy with it"
for p in $ana_pid ${bia_pid:-} ${cy_pid:-}; do kill "$p" 2>/dev/null || true; done
for i in $(seq 1 60); do grep -q "copy of the fight is out after deciding" "$out/server.log" && break; sleep 1; done
decided=$(sed -n "s/.*copy of the fight is out after deciding \([0-9]*\) frame(s) of hashes: the fight is over.*/\1/p" "$out/server.log" | tail -n 1)
[ "${decided:-0}" -gt 0 ]; check "the copy decided ${decided:-0} frames of hashes and left with the fight's end" $?
for i in $(seq 1 10); do grep -q "the server's copy of the fight ended (exit status" "$out/server.log" && break; sleep 1; done
grep -q "the server's copy of the fight ended (exit status" "$out/server.log"; check "its process ended with the fight" $?
grep -E "copy of the fight (starts|is out|ended)|sends the fight's state|state at frame .* arrived|DESYNC|takes seat" "$out/server.log" | head -12
grep '^\[headless\]' "$copy_log" | tail -n 5
echo "logs: $out"
exit $status

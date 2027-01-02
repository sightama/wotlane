#!/bin/sh
# ABOUTME: Native check of the server's own copy of a world fight: a local wotm_server --world --sim-exe, native members (the AI drives
# ABOUTME: every seat), the headless copy the server starts, an optional mid-fight joiner and an optional member made to desync.
set -eu
. "$(dirname "$0")/posix_env.sh"

usage() {
    cat <<EOF
usage: sh tools/copy_selftest.sh [--members 1|2] [--desync-at <frame>] [--join-after <s>] [--run <s>] [--build <dir>] [--copy-exe <program>]
                              [--no-copy-hash] [--clock] [--copy-host] [--thin] [--thin-exit <frame>] [--thin-sync] [--stream-first] [--stay-thin]
                              [--drop-promote] [--host-after <s>] [--kill-copy-at <s>] [--lag-member <frame>] [--lag-joiner <frame>] [--music-cap] [--park] [--world-mods <list>]
                              [--member-env NAME=value]...
                              [--joiner-env NAME=value]... [--copy-env NAME=value]... [--out <dir>]
  --members     native members in the world fight (default 1); with 2 both join before the countdown ends
  --desync-at   the second member's state is made to differ at this fight frame (WOTM_DESYNC_AT; needs --members 2): the copy
                must take that member out while the first member and the copy play on
  --join-after  seconds of fight before a native joiner comes (default 30; 0: none): its state must come from the copy alone
  --run         seconds of fight in all (default 90)
  --build       build folder inside the runtime folder (default build_dev)
  --copy-exe    what the server runs as its copy (default: the build's wotm; tools/linux_copy.sh runs the x86-64 Linux build in its container)
  --no-copy-hash  the copy writes no per-frame state hash (WOTM_STATEHASH hashes 32 MB a frame), as on the server: its [headless]
                lines are then what the fight costs; the frame-by-frame comparison with the copy is left out
  --clock       the server clock (wotm_server --server-clock, docs/ONLINE.md "The server clock"): the fight runs on the server's frames,
                each member's delay from its own path (no fixed --delay); checks that the frames ran on the clock
  --copy-host   the copy runs on a copy host (a second wotm_server --copy-host, here on loopback) that dials the server and
                proves a secret (docs/ONLINE.md "The copy on another machine"), as it does when the copy has a machine of its own
  --host-after  with --copy-host and --clock (both implied): the copy host connects this many seconds into the fight, as the
                on-demand copy VM does once the first press wakes it: the fight starts with no copy (on the clock all the same), the
                late host starts its copy from a member's state, and the copy referees once its hashes hold the room's. Checks
                those steps and prints when each came; a copy seeded from a member's state reports no Score
  --kill-copy-at  the copy's process is killed (SIGKILL) this many seconds into the fight, with wotm_server --copy-restart (implies
                --clock and --no-copy-hash; not with --copy-host): another copy starts from a member's state and referees. Prints when
                each step came after the kill; with --stay-thin (Cy on the stream by then: --join-after below it) also Cy's waits for
                a frame of a second or more ([thin] a frame after <ms> ms with none), and checks Cy kept its seat. A fight won before
                --run ends moves the world on and stops every game (its checks then fail): keep --run short (60)
  --park        a bots-off fight with parked seats (wotm_server --world-park-seats; implies --clock): checks the games got
                WOTM_NETPARK, the free seats parked from the first frame, a joiner took a seat with no restart and it unparked
  --lag-member  with 2 members (implied): Bia joins able to be demoted (--stream-first: promote=1 demote=1) and her game burns 60 ms
                a frame for 180 fight frames from this one (WOTM_FRAMESPIN), so she falls behind the clock; checks that she was
                demoted to the copy's stream of her seat instead of taken out (implies --thin and --clock)
  --lag-joiner  with --stream-first: Cy's game burns 60 ms a frame for 180 fight frames from this one (pick one after its
                promotion), so the server demotes it; checks that it was demoted, not taken out, and that its held music loaded
                once only (a demotion keeps the music it has); with --music-cap, that the demotion came while it was held
  --music-cap   with --stream-first (promoted): Cy never counts as level with the fight (WOTM_MUSIC_LEVEL_MS=60000), so its held
                music loads 30 s after its promotion; checks that it did (keep --run 90 or more)
  --thin        the server sends thin streams (wotm_server --thin-stream): the copy records its drawing on its recording thread with
                its match connection up; the server ends the copy with the fight (SIGTERM)
  --thin-exit   with --thin: at this frame of its own the copy ends as it does when its match stops (WOTM_THIN_EXITAT: netFail's
                way, exit status 3), its recording thread holding frames and its match connection up: the thread must send them all
                and end first; the copy leaves the fight early, so the checks of its staying in it are left out
  --thin-sync   with --thin: the copy records on its game thread (WOTM_THIN_RECORDSYNC=1): no recording thread is made, and none
                reports anything, at its end either (with --thin-exit, its way out finishes none)
  --stream-first  with --clock: enables --thin-stream and joins Cy with --stream-first (WOTM_STREAMFIRST=1); checks stream drawing,
                state restore, promotion, and frame-by-frame hash agreement with the copy
  --stay-thin   with --stream-first: expects Cy to fall back to staying on the stream (e.g. with --joiner-env WOTM_FRAMESPIN=50)
                instead of promoting
  --drop-promote  with --stream-first: runs wotm_server --test-drop-promote and checks PromoteRetry exhausts 3 retries and falls back to stayThin
  --repair      members send repair=1 in HELLO (WOTM_REPAIR=1): with --desync-at <f>, Bia is repaired from the copy's state and plays on;
                with --desync-at <f1>,<f2>, the first desync is repaired and the second within 60 s takes Bia out
  --world-mods  modifiers passed to wotm_server --world-mods (e.g. glass,grow,kills,turbo)
  --member-env  one more variable for every member's and the joiner's game (repeatable), e.g. WOTM_ROLLBACK=2; NAME=value with no
                spaces or wildcards in it
  --joiner-env  one more variable for Cy's game only (repeatable), e.g. WOTM_FRAMESPIN=50
  --copy-env    one more variable for the server's copy (repeatable, wotm_server --sim-env), e.g. WOTM_NET_SAVESTATE=<dir>
  --out         where the logs go (default <runtime>/copy_selftest_<pid>)
A local wotm_server --world (native/net/build, sh tools/test_net.sh notest) with a 5 s countdown and --sim-exe: the server starts the
headless game as its copy of the fight. Every game (members, joiner, copy) writes its per-frame state hash (WOTM_STATEHASH) and runs
the AI on every seat (WOTM_AIVSAI=1, given to the copy with --sim-env). Checks: the copy reached the fight and was never out, every
frame a member and the copy both ran is the same state (tools/statediff.py), the joiner's state came from the copy and no member
sent one, the member made to desync was taken out and the rest played on, the copy reported a score, decided hash frames and ended
with the fight. Members run hidden (WOTM_BACKGROUND=2), everything silent (WOTM_MUTE=1). Prints the copy's [headless] cost lines.
Exit status 0 when every check passes.
EOF
}

members=1 desync_at= join_after=30 run=90 build=build_dev copy_exe= copy_hash=1 clock= copy_host= thin= thin_exit= thin_sync= stream_first= stay_thin= drop_promote= repair= world_mods= member_env= joiner_env= copy_env= lag_joiner= music_cap= out=
host_after= lag_member= park= kill_copy_at=
while [ $# -gt 0 ]; do
    case $1 in --members|--desync-at|--join-after|--run|--build|--copy-exe|--member-env|--joiner-env|--copy-env|--world-mods|--thin-exit|--host-after|--kill-copy-at|--lag-member|--lag-joiner|--out) [ $# -ge 2 ] || { usage >&2; exit 2; } ;; esac
    case $1 in
        -h|--help) usage; exit 0 ;;
        --members) members=$2; shift 2 ;;
        --desync-at) desync_at=$2; shift 2 ;;
        --join-after) join_after=$2; shift 2 ;;
        --run) run=$2; shift 2 ;;
        --build) build=$2; shift 2 ;;
        --copy-exe) copy_exe=$2; shift 2 ;;
        --no-copy-hash) copy_hash=; shift ;;
        --clock) clock=1; shift ;;
        --copy-host) copy_host=1; shift ;;
        --thin) thin=1; shift ;;
        --thin-exit) thin=1 thin_exit=$2; shift 2 ;;
        --thin-sync) thin=1 thin_sync=1; shift ;;
        --stream-first) clock=1 thin=1 stream_first=1; shift ;;
        --stay-thin) clock=1 thin=1 stream_first=1 stay_thin=1; shift ;;
        --drop-promote) clock=1 thin=1 stream_first=1 stay_thin=1 drop_promote=1; shift ;;
        --repair) repair=1; shift ;;
        --host-after) host_after=$2 copy_host=1 clock=1; shift 2 ;;
        --kill-copy-at) kill_copy_at=$2 clock=1; shift 2 ;;
        --lag-member) lag_member=$2 members=2 thin=1 clock=1; shift 2 ;;
        --lag-joiner) lag_joiner=$2; shift 2 ;;
        --music-cap) music_cap=1; shift ;;
        --park) park=1 clock=1; shift ;;
        --world-mods) world_mods=$2; shift 2 ;;
        --member-env)
            case $2 in   # the last pattern: no "=" in it
                *[[:space:]*?[]*|=*|"${2%%=*}") echo "copy_selftest.sh: --member-env takes NAME=value with no spaces or wildcards: $2" >&2; exit 2 ;;
            esac
            member_env="$member_env $2"; shift 2 ;;
        --copy-env)
            case $2 in
                *[[:space:]*?[]*|=*|"${2%%=*}") echo "copy_selftest.sh: --copy-env takes NAME=value with no spaces or wildcards: $2" >&2; exit 2 ;;
            esac
            copy_env="$copy_env --sim-env $2"; shift 2 ;;
        --joiner-env)
            case $2 in
                *[[:space:]*?[]*|=*|"${2%%=*}") echo "copy_selftest.sh: --joiner-env takes NAME=value with no spaces or wildcards: $2" >&2; exit 2 ;;
            esac
            joiner_env="$joiner_env $2"; shift 2 ;;
        --out) out=$2; shift 2 ;;
        *) usage >&2; exit 2 ;;
    esac
done
case $members in 1|2) ;; *) fail "--members takes 1 or 2" ;; esac
case ${host_after:-0} in *[!0-9]*) fail "--host-after takes whole seconds" ;; esac
case ${kill_copy_at:-0} in *[!0-9]*) fail "--kill-copy-at takes whole seconds" ;; esac
[ -z "$kill_copy_at" ] || [ -z "$copy_host" ] || fail "--kill-copy-at kills the copy the server runs itself: not with --copy-host or --host-after"
[ -z "$kill_copy_at" ] || copy_hash=   # the copy that starts again would write the same hash file over the first one's
case ${lag_member:-0} in *[!0-9]*) fail "--lag-member takes a fight frame" ;; esac
[ -z "$lag_member" ] || [ "$members" -eq 2 ] || fail "--lag-member needs 2 members (it lags Bia)"
case ${lag_joiner:-0} in *[!0-9]*) fail "--lag-joiner takes a fight frame" ;; esac
[ -z "$lag_joiner" ] || { [ -n "$stream_first" ] && [ -z "$stay_thin" ]; } || fail "--lag-joiner needs --stream-first (and Cy promoted: not --stay-thin)"
[ -z "$music_cap" ] || { [ -n "$stream_first" ] && [ -z "$stay_thin" ]; } || fail "--music-cap needs --stream-first (and Cy promoted: not --stay-thin)"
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
rm -rf "$out"
mkdir -p "$out/diag"
need caffeinate python3
# the id the games send: their wotm.buildid (the build may come from another checkout), else this checkout's for that runtime
build_id=$(cat "$(dirname "$exe")/wotm.buildid" 2>/dev/null || python3 "$REPO/tools/build_id.py" --runtime "$rt")
port=$((7900 + $$ % 90))

export PS2X_CD_IMAGE PS2X_NO_VU1=1 PS2X_NO_VIF1=1 PS2X_NO_GS=1 PS2X_SCENE=1 PS2X_FMV=1 WOTM_MUTE=1 WOTM_AIVSAI=1
export WOTM_BACKGROUND="${WOTM_BACKGROUND:-2}"
pids=
cleanup() {
    for p in $pids; do kill "$p" 2>/dev/null || true; done
}
trap cleanup EXIT INT TERM
caffeinate -d -i -s -w $$ &   # hidden game windows hang at "opening the window" once the display sleeps
pids="$pids $!"

echo "== server on port $port with its copy (logs in $out)"
timing="--delay 3"   # lockstep with a fixed delay of 3 frames; on the clock each member's delay comes from its own path
[ -z "$clock" ] || timing="--server-clock"
[ -z "$thin" ] || timing="$timing --thin-stream"
[ -z "$drop_promote" ] || timing="$timing --test-drop-promote"
[ -z "$kill_copy_at" ] || timing="$timing --copy-restart"
bots=--world-bots   # bots on (the checks below seat a joiner in a bot's seat); a parked fight is a bots-off one
[ -z "$park" ] || timing="$timing --world-park-seats" bots=
# the copy's files: given to the server, or with --copy-host to the copy host (the server then gets the secret and its copy port)
set -- --sim-exe "${copy_exe:-$exe}" --sim-elf "$elf" --sim-iso "$PS2X_CD_IMAGE" --sim-log "$out"
if [ -n "$copy_host" ]; then
    need openssl
    (umask 077 && openssl rand -hex 32 >"$out/copy.secret")
    start_host() {   # the copy host dials the server and runs the copies with the game's files
        "$server" --copy-host "127.0.0.1:$((port + 100))" --copy-secret-file "$out/copy.secret" --sim-exe "${copy_exe:-$exe}" --sim-elf "$elf" \
            --sim-iso "$PS2X_CD_IMAGE" --sim-log "$out" >"$out/copyhost.log" 2>&1 &
        pids="$pids $!"
    }
    [ -n "$host_after" ] || start_host   # with --host-after it comes during the fight
    set -- --copy-secret-file "$out/copy.secret" --copy-listen "127.0.0.1:$((port + 100))"   # the copy port, on loopback here
fi
# shellcheck disable=SC2086
"$server" --port "$port" --world $bots --world-wait 5 ${world_mods:+--world-mods "$world_mods"} $timing --diag-dir "$out/diag" "$@" \
    --sim-env WOTM_AIVSAI=1 $copy_env ${copy_hash:+--sim-env "WOTM_STATEHASH=$out/copy.hash"} ${thin_exit:+--sim-env "WOTM_THIN_EXITAT=$thin_exit"} ${thin_sync:+--sim-env WOTM_THIN_RECORDSYNC=1} \
    >"$out/server.log" 2>&1 &
pids="$pids $!"
sleep 0.5
if [ -n "$copy_host" ] && [ -z "$host_after" ]; then
    for i in $(seq 1 20); do grep -q 'a copy host connected' "$out/server.log" && break; sleep 0.5; done
    grep -q 'a copy host connected' "$out/server.log" || { cat "$out/copyhost.log" >&2; fail "the copy host never connected"; }
fi

lobby() {   # <name> <monster> [extra net_lobby args...]: joins the world with its lobby connection kept open (--stay); env to <out>/<name>.env
    _name=$1 _mon=$2; shift 2
    python3 "$REPO/tools/net_lobby.py" --server "127.0.0.1:$port" --code WRLD --name "$_name" --monster "$_mon" --build "$build_id" --stay "$@" \
        >"$out/$_name.env" 2>"$out/$_name.lobby.log" &
    pids="$pids $!"
}
lobby_wait() {   # <name>: until its environment is complete
    for i in $(seq 1 60); do grep -q '^WOTM_NETBOTS=' "$out/$1.env" 2>/dev/null && return 0; sleep 1; done
    cat "$out/$1.lobby.log" >&2
    fail "$1 got no MATCH line"
}
run_game() {   # <name> [NAME=value...]: the game in discroot with its match environment, hidden and silent; <out>/<name>.err.log
    name=$1
    shift
    (cd "$rt/discroot" && set -a && . "$out/$name.env" && for v in "$@"; do export "$v"; done && set +a &&
        exec "$exe" "$elf" 2>"$out/$name.err.log" >/dev/null) &
    pids="$pids $!"
    echo "$!"
}
has() {   # <regex> <file>...: 0 when one of the files has a matching line (it never stops the script)
    re=$1
    shift
    if grep -qE "$re" "$@" 2>/dev/null; then return 0; else return 1; fi
}
status=0
check() {   # <text> <0 passed / 1 failed>
    if [ "$2" -eq 0 ]; then echo "ok      $1"; else echo "FAILED  $1"; status=1; fi
}
yes_if() { if has "$@"; then echo 0; else echo 1; fi; }   # <regex> <file>...: 0 when present
no_if() { if has "$@"; then echo 1; else echo 0; fi; }    # <regex> <file>...: 0 when absent
before_if() {   # <regex a> <regex b> <file>: 0 when a's first line comes before b's first line (both present)
    a=$(grep -nE "$1" "$3" 2>/dev/null | head -1 | cut -d: -f1)
    b=$(grep -nE "$2" "$3" 2>/dev/null | head -1 | cut -d: -f1)
    if [ -n "$a" ] && [ -n "$b" ] && [ "$a" -lt "$b" ]; then echo 0; else echo 1; fi
}
held_loads_once() {   # <file>: 0 when each music load the release counted finished paced, and none of their LSNs loaded twice
    n=$(grep -oE "^\[dropin\] stream-first: the stage's music loads now \(.*, [0-9]+ held load\(s\)\)$" "$1" 2>/dev/null | grep -oE '[0-9]+ held' | cut -d' ' -f1)
    lsns=$(grep -E '^\[snd\] stream at LSN [0-9]+: [0-9]+ KiB in [0-9]+ ms \(paced\)$' "$1" 2>/dev/null | sed -E 's/^\[snd\] stream at LSN ([0-9]+):.*/\1/')
    [ "$(echo "$n" | grep -c .)" -eq 1 ] && [ "$n" -gt 0 ] && [ "$(echo "$lsns" | grep -c .)" -eq "$n" ] || { echo 1; return; }
    for l in $lsns; do
        [ "$(grep -cE "^\[snd\] stream at LSN $l: " "$1")" -eq 1 ] || { echo 1; return; }
    done
    echo 0
}

echo "== members join the world"
lobby Ana 3 ${repair:+--repair}
[ "$members" -eq 2 ] && lobby Bia 2 ${repair:+--repair} ${lag_member:+--stream-first}
lobby_wait Ana
[ "$members" -eq 2 ] && lobby_wait Bia
# shellcheck disable=SC2086
ana_pid=$(run_game Ana "WOTM_STATEHASH=$out/ana.hash" $member_env)
pids="$pids $ana_pid"   # run_game runs in a subshell: its own pids list is lost
bia_pid=
# shellcheck disable=SC2086
bia_spin=
[ -z "$lag_member" ] || bia_spin="WOTM_FRAMESPIN=60@$lag_member-$((lag_member + 179))"   # 180 frames 60 ms slower each: well behind the clock
# shellcheck disable=SC2086
[ "$members" -eq 2 ] && bia_pid=$(run_game Bia "WOTM_STATEHASH=$out/bia.hash" ${desync_at:+"WOTM_DESYNC_AT=$desync_at"} ${bia_spin:+"$bia_spin"} $member_env)
pids="$pids $bia_pid"
for i in $(seq 1 120); do has '^\[net\] start: player' "$out/Ana.err.log" && break; sleep 1; done
has '^\[net\] start: player' "$out/Ana.err.log" || { tail -20 "$out/Ana.err.log" >&2; fail "Ana's game never reached the fight"; }
echo "== the fight runs"
t0=$(date +%s)
upto() { _left=$(($1 - ($(date +%s) - t0))); [ "$_left" -le 0 ] || sleep "$_left"; }   # <s>: until that many seconds into the fight
step_t=0 step_since=
step() {   # <what> <regex> <file>...: waits for it up to 90 s after step_t and prints when it came (after $step_since)
    while [ $(($(date +%s) - step_t)) -lt 90 ]; do
        if has "$2" "$3" ${4:+"$4"}; then
            echo "   +$(($(date +%s) - step_t)) s after $step_since ($(($(date +%s) - t0)) s into the fight): $1"
            return 0
        fi
        sleep 0.5
    done
    echo "   not within 90 s of $step_since: $1"
}
if [ -n "$host_after" ]; then
    upto "$host_after"
    echo "== the copy host connects, $host_after s into the fight"
    step_t=$(date +%s) step_since="the host started"
    start_host
    step "the host connected" 'a copy host connected' "$out/server.log"
    step "the copy started" "copy of the fight starts on the copy host in the fight in progress" "$out/server.log"
    step "a member was asked for the state" "(Ana|Bia) sends? the fight's state at frame" "$out/server.log"
    step "the state arrived" "the fight's state at frame [0-9]+ arrived" "$out/server.log"
    step "the copy restored it" '^\[dropin\] restored the state of frame' "$out/copy-WRLD.log"
    step "the copy referees" 'it referees from frame' "$out/server.log"
fi
cy_pid=
if [ "$join_after" -gt 0 ]; then
    upto "$join_after"
    echo "== Cy joins the fight in progress"
    if [ -n "$stream_first" ]; then
        lobby Cy 4 --stream-first ${repair:+--repair}
    else
        lobby Cy 4 ${repair:+--repair}
    fi
    lobby_wait Cy
    has '^WOTM_NETJOIN=1' "$out/Cy.env" || fail "Cy's MATCH line has no join=1"
    if [ -n "$stream_first" ]; then
        has '^WOTM_THIN=1' "$out/Cy.env" || fail "Cy's MATCH line has no thin=1"
        has '^WOTM_STREAMFIRST=1' "$out/Cy.env" || fail "Cy's MATCH line has no promote=1"
    fi
    # shellcheck disable=SC2086
    cy_spin=
    [ -z "$lag_joiner" ] || cy_spin="WOTM_FRAMESPIN=60@$lag_joiner-$((lag_joiner + 179))"   # as Bia's with --lag-member
    cy_cap=
    [ -z "$music_cap" ] || cy_cap="WOTM_MUSIC_LEVEL_MS=60000"   # longer than the cap: the cap lets the music go
    cy_pid=$(run_game Cy "WOTM_STATEHASH=$out/cy.hash" ${cy_spin:+"$cy_spin"} ${cy_cap:+"$cy_cap"} $member_env $joiner_env)
    pids="$pids $cy_pid"
fi
if [ -n "$kill_copy_at" ]; then
    upto "$kill_copy_at"
    copy_pid=$(sed -n "s/.*the server's copy of the fight starts (pid \([0-9]*\)).*/\1/p" "$out/server.log" | head -n 1)
    [ -n "$copy_pid" ] || fail "no copy pid in $out/server.log"
    cp "$out/copy-WRLD.log" "$out/copy-WRLD.first.log" 2>/dev/null || true
    echo "== the copy (pid $copy_pid) is killed, $kill_copy_at s into the fight"
    step_t=$(date +%s) step_since="the kill"
    cy_from=$(($(wc -l 2>/dev/null <"$out/Cy.err.log" || echo 0) + 1))   # Cy's lines from the kill on (a wait before it is no redraw)
    kill -9 "$copy_pid"
    step "the copy was out" "copy of the fight is out after deciding" "$out/server.log"
    step "another copy was asked for" "copy of the fight starts again \(1 of" "$out/server.log"
    step "it started" "copy of the fight starts \(pid [0-9]+\) in the fight in progress" "$out/server.log"
    step "a member was asked for the state" "(Ana|Bia) sends? the fight's state at frame" "$out/server.log"
    step "the state arrived" "the fight's state at frame [0-9]+ arrived" "$out/server.log"
    step "the copy restored it" '^\[dropin\] restored the state of frame' "$out/copy-WRLD.log"
    step "the copy referees" 'it referees from frame' "$out/server.log"
    if [ -n "$stay_thin" ]; then
        step "Cy drew again after a wait" '^\[thin\] a frame after [0-9]+ ms with none' "$out/Cy.err.log"
        grep '^\[thin\] a frame after' "$out/Cy.err.log" | tail -n 3
    fi
fi
left=$((run - ($(date +%s) - t0)))
[ "$left" -gt 0 ] && sleep "$left"

copy_log=$out/copy-WRLD.log
check "the server started its copy" "$(yes_if "the server's copy of the fight starts( \(pid| on the copy host)" "$out/server.log")"
[ -z "$copy_host" ] || check "the copy host ran it" "$(yes_if 'copy WRLD-[0-9]+ of lobby WRLD starts' "$out/copyhost.log")"
check "the copy reached the fight" "$(yes_if '\(server\) reached the match \(watching\)' "$out/server.log")"
if [ -n "$clock" ]; then
    check "the fight ran on the server clock" "$(yes_if 'the server clock starts at frame' "$out/server.log")"
    check "the members were on the clock" "$(yes_if '^WOTM_NETCLOCK=1' "$out/Ana.env")"
fi
check "the copy runs headless" "$(yes_if '^\[boot\].*no window \(WOTM_HEADLESS\)' "$copy_log")"
[ -n "$thin_exit" ] || [ -n "$kill_copy_at" ] || check "the copy stayed in the fight" "$(no_if "copy of the fight is out" "$out/server.log")"
if [ -n "$kill_copy_at" ]; then
    check "the copy started again after the kill" "$(yes_if 'event=sim_restart restarts=1' "$out"/diag/*)"
    check "the new copy restored a member's state" "$(yes_if '^\[dropin\] restored the state of frame' "$out/copy-WRLD.log")"
    check "the new copy referees" "$(yes_if 'it referees from frame' "$out/server.log")"
    if [ -n "$stay_thin" ]; then
        check "Cy kept its seat through the restart" "$(no_if '^\[net\] stopped' "$out/Cy.err.log")"
        tail -n "+$cy_from" "$out/Cy.err.log" 2>/dev/null >"$out/Cy.after-kill.log" || :   # (no log: Cy never ran, the check below fails)
        check "Cy drew again after the kill" "$(yes_if '^\[thin\] a frame after [0-9]+ ms with none' "$out/Cy.after-kill.log")"
    fi
fi
check "no member's state left the copy alone" "$(no_if 'event=sim_desync' "$out"/diag/*)"
check "Ana's fight went on" "$(no_if '^\[net\] stopped' "$out/Ana.err.log")"
if [ -n "$host_after" ]; then
    check "the fight started with no copy (no host yet)" "$(yes_if "copy of the fight did not start \(no-host\)" "$out/server.log")"
    check "the late host started the copy in the fight in progress" "$(yes_if "copy of the fight starts on the copy host in the fight in progress" "$out/server.log")"
    check "a member sent the copy the fight's state" "$(yes_if "(Ana|Bia) sends? the fight's state at frame" "$out/server.log")"
    check "the copy restored that state" "$(yes_if '^\[dropin\] restored the state of frame' "$copy_log")"
    check "the copy referees" "$(yes_if 'it referees from frame' "$out/server.log")"
    check "the member-seeded copy's kills and deaths were not heard" "$(no_if 'event=score' "$out"/diag/*)"
else
    check "the copy reported the kills and deaths (Score)" "$(yes_if 'event=score' "$out"/diag/*)"
fi
if [ -n "$park" ]; then
    check "the members' fight parks its free seats (WOTM_NETPARK: the game's players)" "$(yes_if '^WOTM_NETPARK=[1-4]$' "$out/Ana.env")"
    check "Ana's game parked the free seats from the first frame" "$(yes_if '^\[world\] seat [0-9]+ parked from frame 0 ' "$out/Ana.err.log")"
    check "nobody's join restarted the fight" "$(no_if 'restarting the fight' "$out/server.log")"
    if [ "$join_after" -gt 0 ]; then
        check "Cy's seat unparked on Ana's game" "$(yes_if '^\[world\] seat [0-9]+ unparked \(a player takes it\)' "$out/Ana.err.log")"
        check "Cy's seat unparked on the copy" "$(yes_if '^\[world\] seat [0-9]+ unparked \(a player takes it\)' "$copy_log")"
        check "Cy's seat kept its special weapon on unpark" "$(yes_if '^\[world\] seat [0-9]+ unparked \(a player takes it\) from frame [0-9]+ \(special weapon [1-9]' "$out/Ana.err.log")"
    fi
fi
if [ -n "$lag_member" ]; then
    check "Bia (slowed from frame $lag_member) was demoted to her seat's stream" "$(yes_if 'event=demoted player=Bia' "$out"/diag/*)"
    check "Bia was not taken out" "$(no_if 'event=dropped player=Bia' "$out"/diag/*)"
    grep -h "Bia is .* behind the server clock\|Bia in seat [0-9]* runs the game" "$out/server.log" | head -4 || true
fi
if [ "$join_after" -gt 0 ]; then
    check "the joiner's state was asked of the copy" "$(yes_if "\(server\) sends the fight's state at frame" "$out/server.log")"
    check "the copy's state went to the joiner on its own" "$(yes_if 'arrived \(.*1 of 1 donor\(s\) alike\)' "$out/server.log")"
    if [ -n "$host_after" ]; then   # the members sent the copy its state; the joiner's came from the copy, with no fallback
        check "the copy answered the joiner's ask (no fallback to the members)" "$(no_if "\(server\) did not send the fight's state" "$out/server.log")"
    elif [ -z "$kill_copy_at" ]; then   # (the copy started again after the kill takes a member's state)
        check "no member uploaded a state" "$(no_if '^\[dropin\] sent the state' "$out/Ana.err.log" "$out/Bia.err.log")"
    fi
    check "Cy restored the copy's state" "$(yes_if '^\[dropin\] restored the state of frame' "$out/Cy.err.log")"
    check "Cy took the seat" "$(yes_if 'Cy takes seat .* over' "$out/server.log")"
    if [ -n "$stream_first" ]; then
        check "Cy drew the copy's stream first" "$(yes_if '^\[thin\] stream-first: first frame [0-9]+ drawn' "$out/Cy.err.log")"
        check "Cy held the stage's music on the stream" "$(yes_if "^\\[dropin\\] stream-first: the stage's music waits until it is level with the fight$" "$out/Cy.err.log")"
        check "no member held its music" "$(no_if "the stage's music" "$out/Ana.err.log" "$out/Bia.err.log")"
        if [ -n "$stay_thin" ]; then
            if [ -n "$drop_promote" ]; then
                check "Cy retried Promote 3 times when dropped" "$(yes_if '^\[dropin\] stream-first: stream still arriving after promote; resending promote at frame [0-9]+ \(retry 3\)' "$out/Cy.err.log")"
                check "Cy fell back to stream after PromoteRetry exhausted" "$(yes_if '^\[dropin\] stream-first: the server kept this seat on the stream after promote retries; staying on the stream$' "$out/Cy.err.log")"
                # Cy runs the game on its side after its promotion until the server's refusal: its music loads once it is level, or on the stay
                check "Cy's held music loaded once level or on the stay" "$(yes_if "^\\[dropin\\] stream-first: the stage's music loads now \\((level with the fight|stays on the stream), [1-9][0-9]* held load\\(s\\)\\)$" "$out/Cy.err.log")"
                check "every held music load finished once, paced" "$(held_loads_once "$out/Cy.err.log")"
            else
                check "Cy fell back to staying on the stream" "$(yes_if '^\[dropin\] stream-first: .*; staying on the stream$' "$out/Cy.err.log")"
                check "Cy's held music loaded once it stayed on the stream" "$(yes_if "^\\[dropin\\] stream-first: the stage's music loads now \\(stays on the stream, [1-9][0-9]* held load\\(s\\)\\)$" "$out/Cy.err.log")"
                check "every held music load finished once, paced" "$(held_loads_once "$out/Cy.err.log")"
            fi
            check "Cy stayed seated without promoting" "$(no_if 'Cy in seat [0-9]+ runs the game from frame [0-9]+' "$out/server.log")"
            check "Cy's fight did not stop on fallback" "$(no_if '^\[net\] stopped' "$out/Cy.err.log")"
        else
            check "Cy promoted to the game" "$(yes_if '^\[dropin\] stream-first: promoted at frame [0-9]+' "$out/Cy.err.log")"
            if [ -n "$music_cap" ]; then why='30 s after promotion'; else why='level with the fight'; fi
            check "Cy's held music loaded after its promotion ($why)" "$(before_if '^\[dropin\] stream-first: promoted at frame [0-9]+' "^\\[dropin\\] stream-first: the stage's music loads now \\($why, [1-9][0-9]* held load\\(s\\)\\)$" "$out/Cy.err.log")"
            check "every held music load finished once, paced" "$(held_loads_once "$out/Cy.err.log")"
            if [ -n "$kill_copy_at" ]; then   # the new copy's state from the members, Cy among them: its state is theirs
                check "Cy (its music held while it caught up) sent the new copy the fight's state" "$(yes_if "lobby [A-Z0-9-]+: ([A-Za-z]+,)*Cy(,[A-Za-z]+)* sends? the fight's state at frame" "$out/server.log")"
                check "the donors' states were alike" "$(yes_if "the fight's state at frame [0-9]+ arrived \\(.*(2 of 2|3 of 3) donor\\(s\\) alike\\)" "$out/server.log")"
            fi
            check "the server promoted Cy" "$(yes_if 'Cy in seat [0-9]+ runs the game from frame [0-9]+' "$out/server.log")"
            check "diag recorded Cy's promotion" "$(yes_if 'event=promoted player=Cy ' "$out"/diag/*)"
            check "Cy finished presentation switch" "$(yes_if '^\[thin\] stream-first: presentation (speed-up done \(.*, null_fx=0\)|already at live)' "$out/Cy.err.log")"
            check "no null particle shadow frames during stream-first" "$(yes_if '^\[thin\] stream-first: switching to the game .*null_fx=0\)' "$out/Cy.err.log")"
            if [ -n "$lag_joiner" ]; then
                check "Cy (slowed from frame $lag_joiner) was demoted to its seat's stream" "$(yes_if 'event=demoted player=Cy' "$out"/diag/*)"
                check "Cy was not taken out" "$(no_if 'event=dropped player=Cy' "$out"/diag/*)"
                check "Cy's music loaded once only, its demotion kept it" "$(held_loads_once "$out/Cy.err.log")"
                [ -z "$music_cap" ] || check "Cy was demoted while its music was held" "$(before_if '^\[dropin\] demotion: server demoted seat' "^\\[dropin\\] stream-first: the stage's music loads now" "$out/Cy.err.log")"
                grep -E '^\[dropin\] demotion:' "$out/Cy.err.log" | head -4 || true
            fi
        fi
        grep -E '^\[thin\] stream-first:|^\[dropin\] stream-first:' "$out/Cy.err.log" || true
    fi
fi
if [ -n "$desync_at" ]; then
    if [ -n "$repair" ]; then
        check "Bia (made to desync at $desync_at) was repaired with the copy's state" "$(yes_if "DESYNC frame .*: Bia's state differs from the copy's: repaired with the copy's state" "$out/server.log")"
        check "diag recorded Bia's repair" "$(yes_if 'event=repair player=Bia ' "$out"/diag/*)"
        check "Bia restored the copy's repair state" "$(yes_if '^\[dropin\] repair: restored the copy'\''s state of frame [0-9]+' "$out/Bia.err.log")"
        check "Bia caught up and reported repaired" "$(yes_if '^\[dropin\] repair: caught up at frame [0-9]+.*reported repaired\([0-9]+\)' "$out/Bia.err.log")"
        check "the server accepted Bia's repaired state" "$(yes_if "Bia's game loaded the copy's state of frame [0-9]+" "$out/server.log")"
        check "Bia's state matched the fight's again" "$(yes_if "Bia's state matches the fight's: a member like the others" "$out/server.log")"
        case $desync_at in
            *,*)
                check "Bia's second desync within 60 s took it out" "$(yes_if "DESYNC frame .*: Bia's state differs from the others': taken out" "$out/server.log")"
                check "Bia's game was told" "$(yes_if '^\[net\] stopped.*taken out' "$out/Bia.err.log")" ;;
            *)
                check "Bia was not taken out" "$(no_if "DESYNC frame .*: Bia's state differs from the others': taken out" "$out/server.log")"
                check "Bia's fight went on after repair" "$(no_if '^\[net\] stopped' "$out/Bia.err.log")" ;;
        esac
        grep -E '^\[dropin\] repair' "$out/Bia.err.log" || true
    else
        check "Bia (made to desync at $desync_at) was taken out" "$(yes_if "DESYNC frame .*: Bia's state differs from the others': taken out" "$out/server.log")"
        check "Bia's game was told" "$(yes_if '^\[net\] stopped.*taken out' "$out/Bia.err.log")"
    fi
    check "nobody else was taken out" "$(no_if "DESYNC frame .*: (Ana|Cy)'s state" "$out/server.log")"
fi
echo "== state hashes, frame by frame"
[ -z "$copy_hash" ] || check "the copy wrote its state hashes" "$(if [ -s "$out/copy.hash" ]; then echo 0; else echo 1; fi)"
for who in ana bia cy; do
    [ "$who" = cy ] && [ -n "$stay_thin" ] && continue
    [ -f "$out/$who.hash" ] && [ -f "$out/copy.hash" ] || continue
    after=-1   # matched by frame: a joiner's own first frames are compared from the state it restored on
    [ "$who" = cy ] && after=$(sed -n 's/^\[dropin\] restored the state of frame \([0-9]*\).*/\1/p' "$out/Cy.err.log" | head -n 1)
    # a copy started mid-fight is compared from the state it restored on
    [ "$who" != cy ] && [ -n "$host_after" ] && after=$(sed -n 's/^\[dropin\] restored the state of frame \([0-9]*\).*/\1/p' "$copy_log" | head -n 1)
    [ "$who" = bia ] && [ -n "$repair" ] && [ -n "$desync_at" ] && after=$(sed -n "s/^\[dropin\] repair: restored the copy's state of frame \([0-9]*\).*/\1/p" "$out/Bia.err.log" | head -n 1)
    diff=$(python3 "$REPO/tools/statediff.py" "$out/$who.hash" "$out/copy.hash" --by-frame "${after:--1}" || true)
    echo "$diff"
    if [ "$who" = bia ] && [ -n "$desync_at" ]; then   # Bia differs on purpose, from the frame it was told to
        if [ -n "$repair" ]; then
            case $desync_at in
                *,*)
                    second_at=${desync_at#*,}
                    case $diff in *"first difference at frame index $second_at "*) d=0 ;; *) d=1 ;; esac
                    check "bia and the copy: identical after repair (frame $after) up to second desync at $second_at" $d ;;
                *)
                    case $diff in "identical for 0 frames"*) d=1 ;; identical*) d=0 ;; *) d=1 ;; esac
                    check "bia and the copy: the same state on every frame after repair (frame $after)" $d ;;
            esac
            continue
        fi
        case $diff in *"first difference at frame index $desync_at "*) d=0 ;; *) d=1 ;; esac
        check "bia and the copy: the same state up to frame $desync_at, where Bia was made to differ" $d
        continue
    fi
    case $diff in "identical for 0 frames"*) d=1 ;; identical*) d=0 ;; *) d=1 ;; esac   # no frame compared proves nothing
    check "$who and the copy: the same state on every frame both ran" $d
done
if [ -n "$stream_first" ] && [ -z "$stay_thin" ] && [ -f "$out/cy.hash" ] && [ -f "$out/ana.hash" ]; then   # Cy held its music until promotion
    after=$(sed -n 's/^\[dropin\] restored the state of frame \([0-9]*\).*/\1/p' "$out/Cy.err.log" | head -n 1)
    diff=$(python3 "$REPO/tools/statediff.py" "$out/cy.hash" "$out/ana.hash" --by-frame "${after:--1}" || true)
    echo "$diff"
    case $diff in "identical for 0 frames"*) d=1 ;; identical*) d=0 ;; *) d=1 ;; esac
    check "cy (its music held while it caught up) and ana: the same state on every frame both ran" $d
fi
echo "== the members leave: the match ends and the copy with it"
for p in $ana_pid $bia_pid $cy_pid; do kill "$p" 2>/dev/null || true; done
for i in $(seq 1 60); do has "copy of the fight is out after deciding [0-9]+ frame\(s\) of hashes: the fight is over" "$out/server.log" && break; sleep 1; done
decided=$(sed -n "s/.*copy of the fight is out after deciding \([0-9]*\) frame(s) of hashes: the fight is over.*/\1/p" "$out/server.log" | tail -n 1)
if [ "${decided:-0}" -gt 0 ]; then d=0; else d=1; fi
[ -n "$thin_exit" ] || check "the copy decided ${decided:-0} frames of hashes and left with the fight's end" $d
for i in $(seq 1 10); do has "the server's copy of the fight ended \(exit status" "$out/server.log" && break; sleep 1; done
check "its process ended with the fight" "$(yes_if "the server's copy of the fight ended \(exit status" "$out/server.log")"
[ -z "$copy_host" ] || check "the copy host saw it end" "$(yes_if 'copy WRLD-[0-9]+ ended' "$out/copyhost.log")"
if [ -n "$thin" ]; then   # the copy recorded on its recording thread; with --thin-exit it stopped with frames in hand and sent them all
    if [ -n "$thin_sync" ]; then
        check "the copy recorded its drawing on its game thread: no recording thread said anything" "$(no_if '^\[thin\] recording thread' "$copy_log")"
    else
        check "the copy recorded its drawing on its recording thread" "$(yes_if '^\[thin\] recording thread: ' "$copy_log")"
    fi
    if [ -n "$thin_exit" ]; then
        check "the copy exited at its frame $thin_exit" "$(yes_if "^\[thin\] WOTM_THIN_EXITAT: the copy exits at its frame $thin_exit" "$copy_log")"
        [ -n "$thin_sync" ] || check "its recording thread sent every frame it held and ended" "$(yes_if '^\[thin\] recording thread finished: [1-9][0-9]* frames recorded and sent, 0 left' "$copy_log")"
        check "the copy ended as a stopped match ends it (exit status 3)" "$(yes_if "the server's copy of the fight ended \(exit status 3\)" "$out/server.log")"
    fi   # without it the server ends the copy with SIGTERM at the fight's end, which drops the frames in hand (nobody watches then)
    grep -h '^\[thin\] recording thread' "$copy_log" | tail -n 2
fi
grep -E "copy of the fight (starts|is out|ended)|sends the fight's state|state at frame .* arrived|DESYNC|takes seat" "$out/server.log" | head -12
grep '^\[headless\]' "$copy_log" | tail -n 5
grep -h 'event=copy_view' "$out"/diag/* | sed 's/.*event=copy_view/copy_view:/' | tail -n 5
echo "logs: $out"
exit $status

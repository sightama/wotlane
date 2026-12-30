#!/bin/sh
# ABOUTME: Tests dropin_copy_local.sh with stand-ins for wotm_server and node (no browser, no game): a server that never listens or dies
# ABOUTME: stops it with exit 2, and after a TERM or an early end every process it started is gone. Usage: sh test/dropin_copy_local.test.sh
cd "$(dirname "$0")/.." || exit 2
script=$(pwd)/dropin_copy_local.sh
runtime=${DROPIN_TEST_RUNTIME:-$HOME/orca/workspaces/wotlane/wotlane-deploy-owner-2/runtime}
site=${DROPIN_TEST_SITE:-$runtime/web_dist_deploy_bd4f588f}
[ -d "$runtime" ] && [ -d "$site" ] || { echo "skipped: no runtime at $runtime (DROPIN_TEST_RUNTIME, DROPIN_TEST_SITE)"; exit 0; }
t=$(mktemp -d "$HOME/scratch/test_dropin_copy_local.XXXXXX") || exit 2
mkdir -p "$t/bin"
fails=0
check() { if [ "$2" = 0 ]; then echo "ok    $1"; else echo "FAIL  $1: $3"; fails=$((fails + 1)); fi; }
# a server that listens on its --port (nc), forever or for 4 s
cat >"$t/server_listens" <<'EOF'
#!/bin/sh
while [ $# -gt 0 ]; do [ "$1" = --port ] && port=$2; shift; done
exec nc -lk 127.0.0.1 "$port"
EOF
cat >"$t/server_dies" <<'EOF'
#!/bin/sh
while [ $# -gt 0 ]; do [ "$1" = --port ] && port=$2; shift; done
nc -lk 127.0.0.1 "$port" & sleep 4; kill $!; exit 1
EOF
printf '#!/bin/sh\nexec sleep 300\n' >"$t/server_silent"
printf '#!/bin/sh\nexit 1\n' >"$t/server_exits"
# node: says FAILED after DROPIN_FAKE_NODE_S seconds; with DROPIN_FAKE_DEAD_HOST it first leaves a copy host PID that is already gone.
# Like dropin_live (Playwright closes its browsers on TERM) it takes its own child with it when stopped
cat >"$t/bin/node" <<'EOF'
#!/bin/sh
while [ $# -gt 0 ]; do [ "$1" = --server-log ] && dir=$(dirname "$2"); shift; done
if [ -n "${DROPIN_FAKE_DEAD_HOST:-}" ]; then sh -c 'exit 0' & dead=$!; wait $dead; echo $dead >"$dir/copyhost.pid"; fi
sleep "${DROPIN_FAKE_NODE_S:-1}" & s=$!
trap 'kill $s; exit 143' TERM
wait $s; echo FAILED; exit 1
EOF
chmod +x "$t"/server_* "$t/bin/node"
# the script's descendants, recorded while it runs; after it ends none of them may be alive
descendants() { for c in $(pgrep -P "$1"); do echo "$c"; descendants "$c"; done; }
run() {   # name of the run, then the script's arguments: runs it in the background and records its descendants into $t/<name>.pids
    name=$1; shift
    PATH="$t/bin:$PATH" sh "$script" --runtime "$runtime" --site "$site" --out "$t/$name" "$@" >"$t/$name.txt" 2>&1 & sp=$!
    : >"$t/$name.pids"
}
record() { descendants "$sp" >>"$t/$name.pids"; }
finish() {   # waits up to $1 s for the script, recording as it goes; sets st (124 when it did not end)
    st=124
    for _ in $(seq 1 $(($1 * 5))); do
        record
        kill -0 "$sp" 2>/dev/null || { wait "$sp"; st=$?; break; }
        sleep 0.2
    done
}
alive() { for p in $(sort -u "$t/$name.pids"); do kill -0 "$p" 2>/dev/null && ps -o pid=,command= -p "$p"; done; }

run o1 --server "$t/server_silent"; finish 60
[ $st = 2 ] && grep -q "never listened" "$t/o1.txt"; check "a server that never listens stops the run (exit 2)" $? "exit $st: $(cat "$t/o1.txt")"
sleep 1; [ -z "$(alive)" ]; check "nothing it started is left after it" $? "$(alive)"

run o2 --server "$t/server_exits"; finish 60
[ $st = 2 ] && grep -q "wotm_server exited" "$t/o2.txt"; check "a server that exits at once stops the run (exit 2)" $? "exit $st: $(cat "$t/o2.txt")"

DROPIN_FAKE_NODE_S=8 run o3 --server "$t/server_dies"; finish 60
[ $st = 2 ] && grep -q "wotm_server exited during the run" "$t/o3.txt"; check "a server that dies during the run is exit 2, not a failed run" $? "exit $st: $(cat "$t/o3.txt")"
sleep 1; [ -z "$(alive)" ]; check "nothing it started is left after it" $? "$(alive)"

export DROPIN_FAKE_NODE_S=60 DROPIN_FAKE_DEAD_HOST=1
run o4 --server "$t/server_listens"
for _ in $(seq 1 40); do record; [ -f "$t/o4/copyhost.pid" ] && break; sleep 0.25; done
sleep 1; record; kill -TERM "$sp"; finish 10
[ $st != 124 ]; check "TERM ends the script (with a copy host that is already gone)" $? "$(cat "$t/o4.txt")"
sleep 1; [ -z "$(alive)" ]; check "every process it started is gone after TERM" $? "$(alive)"
unset DROPIN_FAKE_DEAD_HOST

set -m   # job control: a background job of a non-interactive sh would otherwise start with INT ignored, as no terminal's Ctrl-C does
run o5 --server "$t/server_listens"
set +m
for _ in $(seq 1 16); do record; sleep 0.25; done
kill -INT "$sp"; finish 10
[ $st != 124 ]; check "INT ends the script" $? "$(cat "$t/o5.txt")"
sleep 1; [ -z "$(alive)" ]; check "every process it started is gone after INT" $? "$(alive)"

for n in o1 o3 o4 o5; do name=$n; for p in $(alive | awk '{print $1}'); do kill "$p" 2>/dev/null; done; done
rm -rf "$t"
[ $fails -eq 0 ] && echo "all passed" || { echo "$fails failed"; exit 1; }

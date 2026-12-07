#!/bin/sh
# ABOUTME: Cross-machine check of the copy host: two temporary VMs (a small one running wotm_server, a c4d running the copy host, the
# ABOUTME: copy and the world's members, all headless), a world fight over the internal network, the logs back here, then both deleted.
set -eu

usage() {
    cat <<EOF
usage: sh gcp_pair.sh up|run|fetch|down|all --server-bin <linux wotm_server> --game <linux runtime folder> --iso <iso> [options]
  up      create the two VMs (labels purpose=copytest) and copy the files over
  run     one world fight: wotm_server --world --server-clock --copy-secret-file on the small VM; on the c4d the copy host
          (wotm_server --copy-host <the small VM's internal address>), one member (Ana) from the start and a joiner (Cy) after
          --join-after seconds, every game headless and silent with the AI on every seat
  fetch   copy the logs and diagnostics back into --out
  boot    stop the c4d and time its start (API RUNNING, ssh answering), three times
  down    delete both VMs (and their disks)
  all     up, run, fetch, boot, down (down also when a step fails)
options:
  --project <id>       default playwotm
  --zone <zone>        default us-east1-b
  --server-type <t>    default e2-small        --copy-type <t>  default c4d-standard-4
  --server-bin <file>  wotm_server built for x86-64 Linux (Debian 12)
  --game <folder>      a runtime with build_linux/ps2xRuntime/wotm (and its wotm.buildid) and discroot/SCUS_971.97
  --iso <file>         the disc image (it goes to the c4d only)
  --run <s>            seconds of fight (default 120)       --join-after <s>  default 40
  --out <folder>       where fetch puts the logs (default ./gcp_pair_out)
Needs gcloud logged in with rights on the project. The VMs are named copytest-server and copytest-copy.
EOF
}

project=playwotm zone=us-east1-b server_type=e2-small copy_type=c4d-standard-4 server_bin= game= iso= run=120 join_after=40 out=$PWD/gcp_pair_out
[ $# -ge 1 ] || { usage >&2; exit 2; }
step=$1
shift
while [ $# -gt 0 ]; do
    [ $# -ge 2 ] || { usage >&2; exit 2; }
    case $1 in
        --project) project=$2 ;; --zone) zone=$2 ;; --server-type) server_type=$2 ;; --copy-type) copy_type=$2 ;;
        --server-bin) server_bin=$2 ;; --game) game=$2 ;; --iso) iso=$2 ;; --run) run=$2 ;; --join-after) join_after=$2 ;;
        --out) out=$2 ;;
        *) usage >&2; exit 2 ;;
    esac
    shift 2
done
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../../../.." && pwd)
g() { gcloud --project "$project" "$@"; }
retry() {   # <command...>: up to 5 tries, 10 s apart (a fresh VM's sshd restarts once its keys arrive)
    for try in 1 2 3 4 5; do "$@" && return 0; echo "gcp_pair.sh: try $try failed: $*" >&2; sleep 10; done
    return 1
}
on() {   # <vm> <command>: runs it there
    vm=$1
    shift
    retry g compute ssh "$vm" --zone "$zone" --quiet --command "$*"
}
put() { retry g compute scp --zone "$zone" "$@"; }   # <files...> <vm>:<path>
fail() { echo "gcp_pair.sh: $*" >&2; exit 1; }

up() {
    [ -x "$server_bin" ] || fail "no --server-bin"
    [ -x "$game/build_linux/ps2xRuntime/wotm" ] || fail "no $game/build_linux/ps2xRuntime/wotm"
    [ -f "$iso" ] || fail "no --iso"
    g compute instances create copytest-server --zone "$zone" --machine-type "$server_type" --image-family debian-12 \
        --image-project debian-cloud --boot-disk-size 10GB --labels purpose=copytest
    g compute instances create copytest-copy --zone "$zone" --machine-type "$copy_type" --image-family debian-12 \
        --image-project debian-cloud --boot-disk-size 20GB --boot-disk-type hyperdisk-balanced --labels purpose=copytest
    for i in $(seq 1 30); do on copytest-copy true 2>/dev/null && on copytest-server true 2>/dev/null && break; sleep 5; done
    openssl rand -hex 32 >"$out.secret"
    put "$server_bin" "$out.secret" copytest-server:
    on copytest-copy "sudo apt-get -qq update && sudo apt-get -qq install -y libopengl0 >/dev/null && mkdir -p discroot/mods discroot/mc0 discroot/mc1"
    put "$server_bin" "$out.secret" "$game/build_linux/ps2xRuntime/wotm" \
        "$game/build_linux/ps2xRuntime/wotm.buildid" "$repo/tools/net_lobby.py" copytest-copy:
    put "$game/discroot/SCUS_971.97" copytest-copy:discroot/
    put "$iso" copytest-copy:game.iso
    rm -f "$out.secret"
}

run_fight() {
    sip=$(g compute instances describe copytest-server --zone "$zone" --format='value(networkInterfaces[0].networkIP)')
    on copytest-server "pkill -x wotm_server; rm -rf diag; mkdir -p diag; setsid -f ./wotm_server --port 7777 --world --world-wait 5 \
        --server-clock --diag-dir diag --copy-secret-file \$(ls *.secret) --copy-listen $sip:7779 --sim-env WOTM_AIVSAI=1 \
        >server.log 2>&1 </dev/null; sleep 1"
    # the games' common environment, as tools/copy_selftest.sh gives its members, headless (no display here)
    genv='PS2X_CD_IMAGE=$HOME/game.iso PS2X_NO_VU1=1 PS2X_NO_VIF1=1 PS2X_NO_GS=1 PS2X_SCENE=1 PS2X_FMV=1 WOTM_MUTE=1 WOTM_AIVSAI=1 WOTM_HEADLESS=1'
    on copytest-copy "pkill -x wotm; pkill -x wotm_server; pkill -f '^python3 net_lobby.py'; rm -rf logs; mkdir -p logs; \
        setsid -f ./wotm_server --copy-host $sip:7779 --copy-secret-file \$(ls *.secret) --sim-exe \$HOME/wotm \
        --sim-elf \$HOME/discroot/SCUS_971.97 --sim-iso \$HOME/game.iso --sim-log \$HOME/logs >logs/copyhost.log 2>&1 </dev/null; \
        sleep 2; b=\$(cat wotm.buildid); \
        setsid -f python3 net_lobby.py --server $sip:7777 --code WRLD --name Ana --monster 3 --build \$b --stay >logs/Ana.env 2>logs/Ana.lobby.log </dev/null; \
        for i in \$(seq 1 60); do grep -q '^WOTM_NETBOTS=' logs/Ana.env && break; sleep 1; done; \
        (cd discroot && set -a && . ../logs/Ana.env && export $genv && set +a && setsid -f ../wotm SCUS_971.97 >../logs/Ana.err.log 2>&1 </dev/null)"
    echo "== $(date -u +%T) the fight runs ($run s; Cy joins after $join_after s)"
    sleep "$join_after"
    on copytest-copy "b=\$(cat wotm.buildid); \
        setsid -f python3 net_lobby.py --server $sip:7777 --code WRLD --name Cy --monster 4 --build \$b --stay >logs/Cy.env 2>logs/Cy.lobby.log </dev/null; \
        for i in \$(seq 1 60); do grep -q '^WOTM_NETBOTS=' logs/Cy.env && break; sleep 1; done; \
        (cd discroot && set -a && . ../logs/Cy.env && export $genv && set +a && setsid -f ../wotm SCUS_971.97 >../logs/Cy.err.log 2>&1 </dev/null)"
    sleep "$((run - join_after))"
    echo "== $(date -u +%T) the members leave"
    on copytest-copy "pkill -x wotm; pkill -f '^python3 net_lobby.py'; sleep 8; pkill -x wotm_server; true"
    on copytest-server "pkill -x wotm_server; true"
}

fetch() {
    mkdir -p "$out"
    put --recurse copytest-server:server.log copytest-server:diag "$out/"
    put --recurse copytest-copy:logs "$out/"
    on copytest-copy "ping -c 20 -i 0.2 -q \$(getent hosts copytest-server | cut -d' ' -f1) || true" >"$out/ping.txt" 2>&1 || true
}

boot() {   # the c4d stopped, then started: seconds until the API says RUNNING and until ssh answers (three times)
    mkdir -p "$out"
    for n in 1 2 3; do
        g compute instances stop copytest-copy --zone "$zone" --quiet
        t0=$(date +%s)
        g compute instances start copytest-copy --zone "$zone" --quiet
        t1=$(date +%s)
        until g compute ssh copytest-copy --zone "$zone" --quiet --command true 2>/dev/null; do sleep 1; done
        t2=$(date +%s)
        echo "start $n: RUNNING after $((t1 - t0)) s, ssh after $((t2 - t0)) s" | tee -a "$out/boot.txt"
    done
}

down() {
    g compute instances delete copytest-server copytest-copy --zone "$zone" --quiet
}

case $step in
    up) up ;;
    run) run_fight ;;
    fetch) fetch ;;
    boot) boot ;;
    down) down ;;
    all)
        trap down EXIT
        up
        run_fight
        fetch
        boot
        ;;
    -h|--help) usage ;;
    *) usage >&2; exit 2 ;;
esac

#!/bin/sh
# ABOUTME: Times the copy VM's cold start as the world would see it: the VM stopped, then started through the API, until wotm_server on
# ABOUTME: the other VM logs "a copy host connected" (the copy host runs as a systemd unit on the copy VM). Prints one line per try.
set -eu

usage() {
    cat <<EOF
usage: sh boot_time.sh [--project playwotm] [--zone us-east1-b] [--copy copytest-copy] [--server copytest-server] [--tries 3]
Needs the copy host enabled as a systemd unit on --copy and wotm_server writing server.log in its home folder on --server
(gcp_pair.sh up, then the unit; see README.md). Each try: stop --copy, start it, then poll --server's server.log every second.
EOF
}
project=playwotm zone=us-east1-b copy=copytest-copy server=copytest-server tries=3
while [ $# -gt 0 ]; do
    case $1 in
        -h|--help) usage; exit 0 ;;
    esac
    [ $# -ge 2 ] || { usage >&2; exit 2; }
    case $1 in
        --project) project=$2 ;; --zone) zone=$2 ;; --copy) copy=$2 ;; --server) server=$2 ;; --tries) tries=$2 ;;
        *) usage >&2; exit 2 ;;
    esac
    shift 2
done
g() { gcloud --project "$project" "$@"; }
connected() { g compute ssh "$server" --zone "$zone" --quiet --command "grep -c 'a copy host connected' server.log" 2>/dev/null || echo 0; }
for n in $(seq 1 "$tries"); do
    g compute instances stop "$copy" --zone "$zone" --quiet >/dev/null 2>&1
    before=$(connected)
    t0=$(date +%s)
    g compute instances start "$copy" --zone "$zone" --quiet >/dev/null 2>&1
    t1=$(date +%s)
    until [ "$(connected)" -gt "$before" ]; do sleep 1; done
    t2=$(date +%s)
    echo "try $n: start call returned (RUNNING) after $((t1 - t0)) s, copy host connected after $((t2 - t0)) s"
done

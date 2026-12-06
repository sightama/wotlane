#!/bin/sh
# ABOUTME: Configures and builds runtime/build_server: the game with 128 MB of runtime RAM (CMake WOTM_GUEST_RAM_MB=128), for the server's
# ABOUTME: copy only, whose fights can load more monster files than 64 MB holds. Same flags as build_dev otherwise.
set -eu
. "$(dirname "$0")/posix_env.sh"

usage() {
    cat <<EOF
usage: sh tools/setup_server_build.sh [--configure-only]
  Configures runtime/build_server (once) with build_dev's flags and WOTM_GUEST_RAM_MB=128, then builds its wotm
  (tools/build_runtime.sh build_server wotm). Run sh tools/setup_runtime.sh first. Players' builds stay at 64 MB.
  --configure-only  stop after configuring
Logs: runtime/logs/setup_configure_server.log and runtime/logs/build_server.log.
EOF
}

configure_only=0
while [ $# -gt 0 ]; do
    case $1 in
        -h|--help) usage; exit 0 ;;
        --configure-only) configure_only=1; shift ;;
        *) usage >&2; exit 2 ;;
    esac
done

rt=$(runtime_dir)
pr=$rt/PS2Recomp
[ -d "$pr" ] || fail "no PS2Recomp in $rt (run sh tools/setup_runtime.sh first)"
need cmake ninja
mkdir -p "$rt/logs"
if [ ! -f "$rt/build_server/build.ninja" ]; then
    run_logged "$rt/logs/setup_configure_server.log" cmake -S "$pr" -G Ninja -DCMAKE_BUILD_TYPE=Release -DWOTM_NATIVE_DIR="$REPO/native" \
        -DPS2X_FAST_LINK=ON -DPS2X_ENABLE_AGRESSIVE_LOGS=OFF -DPS2X_ENABLE_IOP_RPC_TRACE=OFF -DPS2X_BUILD_RECOMP=OFF \
        -DPS2X_BUILD_ANALYZER=OFF -DPS2X_BUILD_TEST=OFF -DPS2X_BUILD_STUDIO=OFF -DPS2X_ENABLE_DEBUG_UI=OFF \
        -DPS2X_RUNNER_DIR="$REPO/recomp/retail" -DWOTM_GUEST_RAM_MB=128 -B "$rt/build_server"
fi
[ "$configure_only" -eq 1 ] && exit 0
sh "$REPO/tools/build_runtime.sh" build_server wotm

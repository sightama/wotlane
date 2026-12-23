#!/bin/sh
# ABOUTME: Builds the native game for x86-64 Linux in a container (Docker; on Apple silicon through Rosetta), into <runtime>/build_linux:
# ABOUTME: the server's headless copy on the VM, which also shows x86-64 computes the players' bits; --ram 128: its big-map variant.
set -eu
. "$(dirname "$0")/posix_env.sh"

usage() {
    cat <<EOF
usage: sh tools/build_runtime_linux.sh [--image-only] [--ram 64|128]
  --image-only  only build the image (wotlane-runtime-linux, from tools/runtime_linux.Dockerfile)
  --ram 128     the copy for big-map worlds: 128 MB of guest RAM (CMake WOTM_GUEST_RAM_MB=128, like tools/setup_server_build.sh on
                the Mac), the only Linux build that can arm the big-map gate, into <runtime>/build_linux128. Default 64: build_linux
Needs Docker and a runtime set up by sh tools/setup_runtime.sh (the patched PS2Recomp, recomp/retail, disc/SCUS_971.97). The repo is
mounted at its own path, so the build folder <runtime>/build_linux is configured like build_dev (same -D flags, no FFmpeg: the copy
plays no movie) and built with tools/build_runtime.sh. The game is <runtime>/build_linux/ps2xRuntime/wotm, with its wotm.buildid,
which must equal build_dev's (tools/build_id.py: the simulation id does not depend on the platform). Full output:
<runtime>/logs/<build>.log and <runtime>/logs/<build>_docker.log (<build>: build_linux or build_linux128). Run it under heavy-run.
EOF
}
image_only=0 ram=64
while [ $# -gt 0 ]; do
    case $1 in
        -h|--help) usage; exit 0 ;;
        --image-only) image_only=1; shift ;;
        --ram) [ $# -ge 2 ] || { usage >&2; exit 2; }; ram=$2; shift 2 ;;
        *) usage >&2; exit 2 ;;
    esac
done
case $ram in
    64) build=build_linux ram_flag= ;;
    128) build=build_linux128 ram_flag=' -DWOTM_GUEST_RAM_MB=128' ;;
    *) fail "--ram takes 64 or 128 (got $ram)" ;;
esac
need docker
rt=$(runtime_dir)
[ -f "$REPO/recomp/retail/register_functions.cpp" ] || fail "no translated game in $REPO/recomp/retail (sh tools/setup_runtime.sh)"
mkdir -p "$rt/logs"
image=wotlane-runtime-linux
step "image $image"
docker build --platform linux/amd64 -t "$image" -f "$REPO/tools/runtime_linux.Dockerfile" "$REPO/tools" >"$rt/logs/build_linux_image.log" 2>&1 ||
    { tail -20 "$rt/logs/build_linux_image.log" >&2; fail "the image did not build (see $rt/logs/build_linux_image.log)"; }
[ "$image_only" -eq 1 ] && exit 0

# the same flags as build_dev (tools/setup_runtime.sh), without FFmpeg
configure="cmake -S '$rt/PS2Recomp' -G Ninja -DCMAKE_BUILD_TYPE=Release -DWOTM_NATIVE_DIR='$REPO/native' \
    -DPS2X_FAST_LINK=ON -DPS2X_ENABLE_AGRESSIVE_LOGS=OFF -DPS2X_ENABLE_IOP_RPC_TRACE=OFF -DPS2X_BUILD_RECOMP=OFF \
    -DPS2X_BUILD_ANALYZER=OFF -DPS2X_BUILD_TEST=OFF -DPS2X_BUILD_STUDIO=OFF -DPS2X_ENABLE_DEBUG_UI=OFF -DPS2X_ENABLE_FFMPEG=OFF \
    -DPS2X_RUNNER_DIR='$REPO/recomp/retail'$ram_flag -B '$rt/$build'"
step "build $build in the container (logs: $rt/logs/${build}_docker.log)"
mounts="-v $REPO:$REPO"
case $rt in "$REPO"/*) ;; *) mounts="$mounts -v $rt:$rt" ;; esac
# a worktree's disc/ may be a link to the main clone's: its target is mounted read-only too, or the build finds no ELF for the VU0 code
if [ -d "$REPO/disc" ]; then
    disc=$(cd "$REPO/disc" && pwd -P)
    case $disc in "$REPO"/*|"$rt"/*) ;; *) mounts="$mounts -v $disc:$disc:ro" ;; esac
fi
# a worktree's .git names the main clone's git folder: mounted read-only at its own path, so git (the version string) works inside
common=$(cd "$REPO" && git rev-parse --path-format=absolute --git-common-dir)
case $common in "$REPO"/*) ;; *) mounts="$mounts -v $common:$common:ro" ;; esac
# the build's parallel jobs, when set (heavy-run sets them): without it the container's ninja uses every CPU of the VM
jobs=${CMAKE_BUILD_PARALLEL_LEVEL:+-e CMAKE_BUILD_PARALLEL_LEVEL=$CMAKE_BUILD_PARALLEL_LEVEL}
# shellcheck disable=SC2086
docker run --rm --platform linux/amd64 $mounts $jobs -w "$REPO" "$image" sh -c "
    set -e
    git config --global --add safe.directory '*'
    [ -f '$rt/$build/build.ninja' ] || $configure
    WOTM_RECOMP_DIR='$rt' sh tools/build_runtime.sh $build wotm" >"$rt/logs/${build}_docker.log" 2>&1 ||
    { tail -30 "$rt/logs/${build}_docker.log" >&2; fail "the Linux build failed (see $rt/logs/${build}_docker.log)"; }
tail -3 "$rt/logs/${build}_docker.log"
file "$rt/$build/ps2xRuntime/wotm" 2>/dev/null || true
if [ -f "$rt/build_dev/ps2xRuntime/wotm.buildid" ]; then
    a=$(cat "$rt/build_dev/ps2xRuntime/wotm.buildid") b=$(cat "$rt/$build/ps2xRuntime/wotm.buildid")
    [ "$a" = "$b" ] && echo "simulation id $b, the same as build_dev's" || fail "simulation id $b differs from build_dev's $a"
fi

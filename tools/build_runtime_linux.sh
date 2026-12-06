#!/bin/sh
# ABOUTME: Builds the native game for x86-64 Linux in a container (Docker; on Apple silicon through Rosetta), into <runtime>/build_linux:
# ABOUTME: the build the server's headless copy of a world fight runs on the VM, and the one that shows x86-64 computes the players' bits.
set -eu
. "$(dirname "$0")/posix_env.sh"

usage() {
    cat <<EOF
usage: sh tools/build_runtime_linux.sh [--image-only]
  --image-only  only build the image (wotlane-runtime-linux, from tools/runtime_linux.Dockerfile)
Needs Docker and a runtime set up by sh tools/setup_runtime.sh (the patched PS2Recomp, recomp/retail, disc/SCUS_971.97). The repo is
mounted at its own path, so the build folder <runtime>/build_linux is configured like build_dev (same -D flags, no FFmpeg: the copy
plays no movie) and built with tools/build_runtime.sh. The game is <runtime>/build_linux/ps2xRuntime/wotm, with its wotm.buildid,
which must equal build_dev's (tools/build_id.py: the simulation id does not depend on the platform). Full output:
<runtime>/logs/build_linux.log and <runtime>/logs/build_linux_docker.log.
EOF
}
image_only=0
case ${1:-} in
    -h|--help) usage; exit 0 ;;
    --image-only) image_only=1 ;;
    '') ;;
    *) usage >&2; exit 2 ;;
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
    -DPS2X_RUNNER_DIR='$REPO/recomp/retail' -B '$rt/build_linux'"
step "build in the container (logs: $rt/logs/build_linux_docker.log)"
mounts="-v $REPO:$REPO"
case $rt in "$REPO"/*) ;; *) mounts="$mounts -v $rt:$rt" ;; esac
# a worktree's .git names the main clone's git folder: mounted read-only at its own path, so git (the version string) works inside
common=$(cd "$REPO" && git rev-parse --path-format=absolute --git-common-dir)
case $common in "$REPO"/*) ;; *) mounts="$mounts -v $common:$common:ro" ;; esac
# shellcheck disable=SC2086
docker run --rm --platform linux/amd64 $mounts -w "$REPO" "$image" sh -c "
    set -e
    git config --global --add safe.directory '*'
    [ -f '$rt/build_linux/build.ninja' ] || $configure
    WOTM_RECOMP_DIR='$rt' sh tools/build_runtime.sh build_linux wotm" >"$rt/logs/build_linux_docker.log" 2>&1 ||
    { tail -30 "$rt/logs/build_linux_docker.log" >&2; fail "the Linux build failed (see $rt/logs/build_linux_docker.log)"; }
tail -3 "$rt/logs/build_linux_docker.log"
file "$rt/build_linux/ps2xRuntime/wotm" 2>/dev/null || true
if [ -f "$rt/build_dev/ps2xRuntime/wotm.buildid" ]; then
    a=$(cat "$rt/build_dev/ps2xRuntime/wotm.buildid") b=$(cat "$rt/build_linux/ps2xRuntime/wotm.buildid")
    [ "$a" = "$b" ] && echo "simulation id $b, the same as build_dev's" || fail "simulation id $b differs from build_dev's $a"
fi

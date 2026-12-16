#!/bin/sh
# ABOUTME: Runs the x86-64 Linux build of the game (tools/build_runtime_linux.sh) in its container in place of the game, for
# ABOUTME: wotm_server --sim-exe in checks on a Mac: the copy's environment goes into the container and 127.0.0.1 becomes the host.
# usage (by wotm_server, never by hand): linux_copy.sh <the ELF>, with the copy's environment and the discroot as the folder. The
# repo, the runtime folder, the ISO's folder, the mods folder (WOTM_MODS) and the folder of the copy's state hash file (WOTM_STATEHASH)
# are mounted at their own paths; the game runs where it was started (the discroot). LINUX_COPY_BUILD picks the build.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$here/.." && pwd)
PATH=/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin   # wotm_server passes the copy none of its own environment
HOME=${HOME:-/Users/$(id -un)}                        # docker reads its context from there
export PATH HOME
# the runtime folder as tools/posix_env.sh runtime_dir finds it (WOTM_RECOMP_DIR never reaches the copy)
if [ -n "${WOTM_RECOMP_DIR:-}" ]; then rt=$WOTM_RECOMP_DIR
elif [ -f "$REPO/.wotm_recomp_dir" ]; then rt=$(tr -d '\r\n' <"$REPO/.wotm_recomp_dir")
else rt=$REPO/runtime; fi
# which Linux build: build_linux (64 MB), or build_linux128 for a big-map world (wotm_server --sim-env LINUX_COPY_BUILD=build_linux128)
build=${LINUX_COPY_BUILD:-build_linux}
case $build in build_linux|build_linux128) ;; *) echo "linux_copy.sh: LINUX_COPY_BUILD is build_linux or build_linux128 (got $build)" >&2; exit 1 ;; esac
exe=$rt/$build/ps2xRuntime/wotm
[ -x "$exe" ] || { echo "linux_copy.sh: no $exe (sh tools/build_runtime_linux.sh$([ "$build" = build_linux ] || echo " --ram 128"))" >&2; exit 1; }
mkdir -p "$rt/logs"
envfile=$(mktemp "$rt/logs/linux_copy_env.XXXXXX")   # left there: the docker process takes this one's place (exec, below)
# the game's own variables, with the server's loopback address made the Mac's as seen from the container
env | grep -E '^(WOTM|PS2X)_[A-Z0-9_]*=' | sed 's/^WOTM_NET=127\.0\.0\.1:/WOTM_NET=host.docker.internal:/' >"$envfile"
elf=$1
# the docker command line, built in the positional parameters so a path with spaces stays one argument; each folder is mounted once
set -- run --rm --init --platform linux/amd64 --env-file "$envfile" -v "$REPO:$REPO"
mounted="$REPO" extra=
mount() {   # <folder> [ro]: adds -v <folder>:<folder>[:ro] unless a mounted folder holds it (the writable ones go first)
    dir=${1%/}
    old=$IFS
    IFS='|'
    for m in $mounted; do case $dir in "$m"|"$m"/*) IFS=$old; return 0 ;; esac; done
    IFS=$old
    mounted="$mounted|$dir"
    extra="$extra|$dir:$dir${2:+:$2}"
}
mount "$rt"
[ -z "${WOTM_STATEHASH:-}" ] || mount "$(dirname "$WOTM_STATEHASH")"
[ -z "${PS2X_CD_IMAGE:-}" ] || mount "$(dirname "$PS2X_CD_IMAGE")" ro
case ${WOTM_MODS:-0} in 0|/) ;; *) mount "$WOTM_MODS" ro ;; esac   # a mods folder outside the repo (a world's --sim-env WOTM_MODS)
old=$IFS
IFS='|'
set -f
for v in $extra; do [ -z "$v" ] || set -- "$@" -v "$v"; done
set +f
IFS=$old
# exec: wotm_server's SIGTERM reaches docker, which passes it on to the game (--init)
exec docker "$@" -w "$PWD" wotlane-runtime-linux "$exe" "$elf"

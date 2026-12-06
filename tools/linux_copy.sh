#!/bin/sh
# ABOUTME: Runs the x86-64 Linux build of the game (tools/build_runtime_linux.sh) in its container in place of the game, for
# ABOUTME: wotm_server --sim-exe in checks on a Mac: the copy's environment goes into the container and 127.0.0.1 becomes the host.
# usage (by wotm_server, never by hand): linux_copy.sh <the ELF>, with the copy's environment and the discroot as the folder. The
# repo, the runtime folder and the ISO's folder are mounted at their own paths; the game runs where it was started (the discroot).
set -eu
here=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$here/.." && pwd)
PATH=/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin   # wotm_server passes the copy none of its own environment
HOME=${HOME:-/Users/$(id -un)}                        # docker reads its context from there
export PATH HOME
rt=${WOTM_RECOMP_DIR:-$REPO/runtime}
exe=$rt/build_linux/ps2xRuntime/wotm
[ -x "$exe" ] || { echo "linux_copy.sh: no $exe (sh tools/build_runtime_linux.sh)" >&2; exit 1; }
mkdir -p "$rt/logs"
envfile=$(mktemp "$rt/logs/linux_copy_env.XXXXXX")   # left there: the docker process takes this one's place (exec, below)
# the game's own variables, with the server's loopback address made the Mac's as seen from the container
env | grep -E '^(WOTM|PS2X)_[A-Z0-9_]*=' | sed 's/^WOTM_NET=127\.0\.0\.1:/WOTM_NET=host.docker.internal:/' >"$envfile"
mounts="-v $REPO:$REPO"
case $rt in "$REPO"/*) ;; *) mounts="$mounts -v $rt:$rt" ;; esac
if [ -n "${PS2X_CD_IMAGE:-}" ]; then
    isodir=$(dirname "$PS2X_CD_IMAGE")
    case $isodir in "$REPO"/*|"$rt"/*) ;; *) mounts="$mounts -v $isodir:$isodir:ro" ;; esac
fi
# exec: wotm_server's SIGTERM reaches docker, which passes it on to the game (--init)
# shellcheck disable=SC2086
exec docker run --rm --init --platform linux/amd64 --env-file "$envfile" $mounts -w "$PWD" wotlane-runtime-linux "$exe" "$@"

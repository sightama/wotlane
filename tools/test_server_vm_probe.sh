#!/bin/sh
# ABOUTME: Checks tools/server_vm_probe.sh: a bad --seconds or option is refused with status 2, and (on Linux) the journal part prints
# ABOUTME: the visitors lines from a fake journalctl, streams it without buffering, and says so when nothing matches.
set -eu

case ${1:-} in -h|--help) echo "usage: sh tools/test_server_vm_probe.sh"; exit 0 ;; esac
here=$(cd "$(dirname "$0")" && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
fails=0
check() { if [ "$2" = "$3" ]; then echo "ok     $1"; else echo "FAILED $1: got \"$2\", wanted \"$3\""; fails=$((fails + 1)); fi; }
status_of() { sh "$here/server_vm_probe.sh" "$@" >/dev/null 2>&1 && echo 0 || echo $?; }

check "seconds 0 is refused" "$(status_of --seconds 0)" 2
check "seconds 00 is refused" "$(status_of --seconds 00)" 2
check "seconds 000 is refused" "$(status_of --seconds 000)" 2
check "seconds x is refused" "$(status_of --seconds x)" 2
check "seconds -3 is refused" "$(status_of --seconds -3)" 2
check "a missing value is refused" "$(status_of --seconds)" 2
check "an unknown option is refused" "$(status_of --bogus)" 2

# the journal part needs /proc, so only on Linux
if [ -r /proc/stat ]; then
    mkdir "$tmp/bin"
    cat >"$tmp/bin/journalctl" <<'EOF'
#!/bin/sh
echo "Dec 03 10:00:00 vm wotm_server[1]: [server] listening on port 7899"
echo "Dec 03 10:00:01 vm wotm_server[1]: [server] visitors day=2026-12-03 connections=3 visitors=2 countries=BR:1,US:1"
echo "Dec 03 10:00:02 vm wotm_server[1]: [server] player visitors joined"
echo "Dec 03 11:00:01 vm wotm_server[1]: [server] visitors (shutdown) day=2026-12-03 connections=4 visitors=3 countries=BR:2,US:1"
EOF
    chmod +x "$tmp/bin/journalctl"
    out=$(PATH="$tmp/bin:$PATH" sh "$here/server_vm_probe.sh" --seconds 1 2>&1)
    check "the visitors lines are shown" "$(printf '%s\n' "$out" | grep -c '\[server\] visitors')" 2
    check "an unrelated line with the word is not shown" "$(printf '%s\n' "$out" | grep -c 'player visitors joined')" 0

    cat >"$tmp/bin/journalctl" <<'EOF'
#!/bin/sh
echo "Dec 03 10:00:00 vm wotm_server[1]: [server] listening on port 7899"
EOF
    out=$(PATH="$tmp/bin:$PATH" sh "$here/server_vm_probe.sh" --seconds 1 2>&1)
    check "no lines says so" "$(printf '%s\n' "$out" | grep -c 'no visitors lines in the last 24 hours')" 1

    # the journal goes straight into grep: a journalctl that writes much more than the shell should hold in a variable still works, and
    # the probe does not wait for it to end before it reads
    cat >"$tmp/bin/journalctl" <<'EOF'
#!/bin/sh
i=0
while [ $i -lt 20000 ]; do echo "Dec 03 10:00:00 vm wotm_server[1]: [server] match noise $i"; i=$((i + 1)); done
echo "Dec 03 10:00:01 vm wotm_server[1]: [server] visitors day=2026-12-03 connections=1 visitors=1 countries=-"
EOF
    out=$(PATH="$tmp/bin:$PATH" sh "$here/server_vm_probe.sh" --seconds 1 2>&1)
    check "a long journal still gives its visitors line" "$(printf '%s\n' "$out" | grep -c '\[server\] visitors day=')" 1
    # shellcheck disable=SC2016   # a literal pattern, not an expansion
    grep -q 'journal=\$(journalctl' "$here/server_vm_probe.sh" && buffered=yes || buffered=no
    check "the journal is not held in a variable" "$buffered" no
fi

if [ "$fails" -eq 0 ]; then echo "all ok"; else echo "$fails failure(s)"; exit 1; fi

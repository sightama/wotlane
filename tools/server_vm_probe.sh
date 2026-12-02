#!/bin/sh
# ABOUTME: Read-only snapshot of where a Linux VM's CPU and memory go (per process, steal, swap, pressure, wotm_server's own use).
# ABOUTME: Run it ON the server VM by the deploy owner; it changes nothing and prints one report to paste back.
set -u

usage() {
    cat <<EOF
usage: sh tools/server_vm_probe.sh [--seconds S] [--unit NAME]
  Samples the VM for S seconds (default 60) and prints, in this order:
    1. CPU split from /proc/stat (user, system, iowait, steal, idle) over the sample, as a percent of all vCPUs
    2. the processes that used the most CPU in the sample (from /proc/<pid>/stat, so no extra tools are needed)
    3. memory, swap and swap traffic (/proc/meminfo, /proc/vmstat pswpin and pswpout)
    4. pressure stall numbers (/proc/pressure/cpu, memory) when the kernel has them
    5. the server unit's state (systemctl show NAME) and its journal lines about visitors
    6. cumulative CPU time of the top processes since boot (ps), which shows what burned CPU while nobody looked
  It reads only /proc, ps, systemctl show and journalctl. It writes nothing and needs no sudo, except that journalctl may need it to
  read the unit's journal (that part is skipped with a note when it is refused).
  --unit NAME  the systemd unit of wotm_server (default wotlane-server)
EOF
}

seconds=60 unit=wotlane-server
while [ $# -gt 0 ]; do
    case $1 in
        -h|--help) usage; exit 0 ;;
        --seconds) seconds=$2; shift 2 ;;
        --unit) unit=$2; shift 2 ;;
        *) usage >&2; echo "unknown option $1" >&2; exit 2 ;;
    esac
done
[ -r /proc/stat ] || { echo "this script needs Linux (/proc/stat)" >&2; exit 2; }

hz=$(getconf CLK_TCK)
snap_dir=$(mktemp -d)
trap 'rm -rf "$snap_dir"' EXIT INT TERM

snapshot() {   # $1 = before|after
    head -1 /proc/stat >"$snap_dir/$1.cpu"
    for p in /proc/[0-9]*; do
        pid=${p#/proc/}
        [ -r "$p/stat" ] || continue
        comm=$(tr ' ' '_' <"$p/comm" 2>/dev/null) || continue
        # the command name sits in parentheses and may hold spaces: cut it and the state off, so utime and stime are fields 11 and 12
        sed -e 's/^.*) [A-Za-z] //' "$p/stat" 2>/dev/null | awk -v pid="$pid" -v comm="$comm" '{print pid, comm, $11 + $12}'
    done >"$snap_dir/$1.procs" 2>/dev/null
    grep -E '^pswp(in|out) ' /proc/vmstat >"$snap_dir/$1.swap" 2>/dev/null
}

echo "== server VM probe: $(hostname), $(date -u +%Y-%m-%dT%H:%M:%SZ), $seconds s sample, $(getconf _NPROCESSORS_ONLN) vCPU =="
snapshot before
sleep "$seconds"
snapshot after

echo
echo "-- 1. CPU split over the sample (percent of all vCPUs)"
awk -v hz="$hz" '
    NR == FNR { for (i = 2; i <= 9; i++) b[i] = $i; next }
    { for (i = 2; i <= 9; i++) d[i] = $i - b[i]; total = 0; for (i = 2; i <= 9; i++) total += d[i]
      if (total == 0) total = 1
      printf "user %.1f  nice %.1f  system %.1f  idle %.1f  iowait %.1f  irq+softirq %.1f  steal %.1f\n",
          100*d[2]/total, 100*d[3]/total, 100*d[4]/total, 100*d[5]/total, 100*d[6]/total, 100*(d[7]+d[8])/total, 100*d[9]/total }
' "$snap_dir/before.cpu" "$snap_dir/after.cpu"

echo
echo "-- 2. processes by CPU used in the sample (percent of ONE vCPU)"
awk -v sec="$seconds" -v hz="$hz" '
    NR == FNR { t[$1] = $3; next }
    ($1 in t) { used = ($3 - t[$1]) / hz; if (used > 0) printf "%6.2f %s (pid %s)\n", 100 * used / sec, $2, $1 }
' "$snap_dir/before.procs" "$snap_dir/after.procs" | sort -rn | head -10

echo
echo "-- 3. memory and swap"
grep -E '^(MemTotal|MemAvailable|SwapTotal|SwapFree|Cached|Slab):' /proc/meminfo
awk 'NR == FNR { b[$1] = $2; next } { printf "%s during the sample: %d pages\n", $1, $2 - b[$1] }' "$snap_dir/before.swap" "$snap_dir/after.swap"

echo
echo "-- 4. pressure stall (share of time tasks waited; empty when the kernel has no PSI)"
for f in cpu memory io; do
    [ -r /proc/pressure/$f ] && { echo "$f:"; sed 's/^/  /' /proc/pressure/$f; }
done

echo
echo "-- 5. $unit"
if command -v systemctl >/dev/null 2>&1; then
    systemctl show "$unit" -p ActiveState -p SubState -p MainPID -p NRestarts -p CPUUsageNSec -p MemoryCurrent -p ActiveEnterTimestamp 2>/dev/null
else
    echo "no systemctl"
fi
if command -v journalctl >/dev/null 2>&1; then
    journalctl -u "$unit" --no-pager -n 400 2>/dev/null | grep -E 'visitors' | tail -30 || echo "(no visitors lines yet, or the journal is not readable without sudo)"
fi

echo
echo "-- 6. cumulative CPU time since boot, top 10 (uptime: $(uptime -p 2>/dev/null || uptime))"
ps -eo pid,etime,time,pcpu,rss,comm --sort=-time 2>/dev/null | head -11

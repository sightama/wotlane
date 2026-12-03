#!/bin/sh
# ABOUTME: Read-only snapshot of where a Linux VM's CPU and memory go (per process, steal, swap, pressure, wotm_server's own use).
# ABOUTME: Run it ON the server VM by the deploy owner; it writes no file and changes nothing, and prints one report to paste back.
set -u

usage() {
    cat <<EOF
usage: sh tools/server_vm_probe.sh [--seconds S] [--unit NAME]
  Samples the VM for S seconds (default 60, a whole number from 1) and prints, in this order:
    1. CPU split from /proc/stat (user, system, iowait, steal, idle) over the sample, as a percent of all vCPUs
    2. the processes that used the most CPU in the sample (from /proc/<pid>/stat, so no extra tools are needed)
    3. memory, swap and swap traffic (/proc/meminfo, /proc/vmstat pswpin and pswpout)
    4. pressure stall numbers (/proc/pressure/cpu, memory, io) when the kernel has them
    5. the server unit's state (systemctl show NAME) and its journal lines about visitors from the last 24 hours
    6. cumulative CPU time of the top processes since boot (ps), which shows what burned CPU while nobody looked
  It reads only /proc, ps, systemctl show and journalctl. It writes no file: the samples are held in memory, and the process list is read
  with one cat and one awk each time, so the probe itself adds almost no CPU inside the sample. journalctl may need sudo to read the unit's
  journal (that part says so when it is refused). Blind spot: a short-lived child process that starts and ends inside the sample shows in
  section 1 but in no process line of section 2.
  --unit NAME  the systemd unit of wotm_server (default wotlane-server)
EOF
}

seconds=60 unit=wotlane-server
while [ $# -gt 0 ]; do
    case $1 in
        -h|--help) usage; exit 0 ;;
        --seconds|--unit) [ $# -ge 2 ] || { usage >&2; echo "$1 needs a value" >&2; exit 2; }
            if [ "$1" = --seconds ]; then seconds=$2; else unit=$2; fi
            shift 2 ;;
        *) usage >&2; echo "unknown option $1" >&2; exit 2 ;;
    esac
done
case $seconds in ''|*[!0-9]*|0) usage >&2; echo "--seconds must be a whole number from 1" >&2; exit 2 ;; esac
[ -r /proc/stat ] || { echo "this script needs Linux (/proc/stat)" >&2; exit 2; }

hz=$(getconf CLK_TCK)

# every process's pid, command and CPU ticks (utime + stime), one line each: a single cat of the stat files and a single awk
procs() {
    cat /proc/[0-9]*/stat 2>/dev/null | awk '{
        open = index($0, "("); close_ = 0
        for (i = length($0); i > open; i--) if (substr($0, i, 1) == ")") { close_ = i; break }
        if (!close_) next
        name = substr($0, open + 1, close_ - open - 1); gsub(/ /, "_", name)
        n = split(substr($0, close_ + 2), f, " ")   # f[1] is the state, so utime and stime are f[12] and f[13]
        print $1, name, f[12] + f[13]
    }'
}

echo "== server VM probe: $(hostname), $(date -u +%Y-%m-%dT%H:%M:%SZ), $seconds s sample, $(getconf _NPROCESSORS_ONLN) vCPU =="
# the process list goes first before the sleep and last after it, with /proc/stat read closest to the sleep, so the two windows overlap
procs_before=$(procs)
cpu_before=$(head -1 /proc/stat)
swap_before=$(grep -E '^pswp(in|out) ' /proc/vmstat 2>/dev/null)
sleep "$seconds"
cpu_after=$(head -1 /proc/stat)
swap_after=$(grep -E '^pswp(in|out) ' /proc/vmstat 2>/dev/null)
procs_after=$(procs)

echo
echo "-- 1. CPU split over the sample (percent of all vCPUs)"
printf '%s\n%s\n' "$cpu_before" "$cpu_after" | awk '
    NR == 1 { for (i = 2; i <= 9; i++) b[i] = $i; next }
    { for (i = 2; i <= 9; i++) d[i] = $i - b[i]; total = 0; for (i = 2; i <= 9; i++) total += d[i]
      if (total == 0) total = 1
      printf "user %.1f  nice %.1f  system %.1f  idle %.1f  iowait %.1f  irq+softirq %.1f  steal %.1f\n",
          100*d[2]/total, 100*d[3]/total, 100*d[4]/total, 100*d[5]/total, 100*d[6]/total, 100*(d[7]+d[8])/total, 100*d[9]/total }
'

echo
echo "-- 2. processes by CPU used in the sample (percent of ONE vCPU)"
{ printf '%s\n' "$procs_before" | sed 's/^/B /'; printf '%s\n' "$procs_after" | sed 's/^/A /'; } | awk -v sec="$seconds" -v hz="$hz" '
    $1 == "B" { t[$2] = $4; next }
    ($2 in t) { used = ($4 - t[$2]) / hz; if (used > 0) printf "%6.2f %s (pid %s)\n", 100 * used / sec, $3, $2 }
' | sort -rn | head -10

echo
echo "-- 3. memory and swap"
grep -E '^(MemTotal|MemAvailable|SwapTotal|SwapFree|Cached|Slab):' /proc/meminfo
{ printf '%s\n' "$swap_before" | sed 's/^/B /'; printf '%s\n' "$swap_after" | sed 's/^/A /'; } | awk '
    $1 == "B" { b[$2] = $3; next }
    { printf "%s during the sample: %d pages\n", $2, $3 - b[$2] }
'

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
    journal=$(journalctl -u "$unit" --no-pager --since "24 hours ago" 2>/dev/null) || journal=
    lines=$(printf '%s\n' "$journal" | grep -E '\[server\] visitors( \((day ended|shutdown)\))? day=' | tail -30)
    if [ -n "$lines" ]; then
        printf '%s\n' "$lines"
    else
        echo "(no visitors lines in the last 24 hours: the server may not have them yet, or the journal needs sudo to read)"
    fi
fi

echo
echo "-- 6. cumulative CPU time since boot, top 10 (uptime: $(uptime -p 2>/dev/null || uptime))"
ps -eo pid,etime,time,pcpu,rss,comm --sort=-time 2>/dev/null | head -11

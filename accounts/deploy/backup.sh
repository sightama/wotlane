#!/bin/sh
# ABOUTME: The accounts' nightly backup: archives the data folder to <dest>/accounts-<date>.tar.gz and drops archives older than 13 days,
# ABOUTME: so a deleted account is out of every backup within 14 days (the sign-in page's privacy text promises it). Run by its systemd unit.
# Usage: sh backup.sh <data folder> <backup folder> [max MiB]
#   Exits 0 when the archive was written (GNU tar's status 1, files the live service changed while tar read them, still counts: the
#   next night's archive has them), non-zero when tar failed; old archives are dropped either way.
#   The disk is the game server's: the archives together stay under <max MiB> (default 3072; the oldest go first, tonight's always stays),
#   and a night whose archive could leave under 2 GiB free on the disk is skipped (non-zero; archives over 13 days still go).
set -u
if [ $# -lt 2 ] || [ $# -gt 3 ]; then
  echo "usage: sh backup.sh <data folder> <backup folder> [max MiB]" >&2
  exit 2
fi
data=$1
dest=$2
max_kib=$(( ${3:-3072} * 1024 ))
keep_free_kib=$(( 2048 * 1024 ))
archive="$dest/accounts-$(date -u +%Y%m%d).tar.gz"

# 13 days in minutes: an archive goes on the first nightly run after it is 13 days old, at the latest 14 days after it was made
drop_aged() { find "$dest" -name 'accounts-*.tar.gz' -mmin +18720 -delete; }

# the archive is at most about the data's size (gzip of it); it must still leave keep_free_kib free
free_kib=$(df -Pk "$dest" | awk 'NR == 2 { print $4 }')
data_kib=$(du -sk "$data" | awk '{ print $1 }')
if [ "$((free_kib - data_kib))" -lt "$keep_free_kib" ]; then
  drop_aged
  echo "error: only ${free_kib} KiB free on the backup disk for ${data_kib} KiB of data (2 GiB must stay free); no archive tonight" >&2
  exit 1
fi

# written under another name first, so a failed run never leaves a partial archive that looks whole
tar --warning=no-file-changed --warning=no-file-removed --exclude='*.tmp' -C "$data" -czf "$archive.part" .
rc=$?
if [ "$rc" -le 1 ]; then
  mv "$archive.part" "$archive"
else
  rm -f "$archive.part"
  echo "error: tar failed with status $rc; no archive tonight" >&2
fi
drop_aged

# the cap: newest first, keep while the running total fits (the newest always stays), drop the rest
total=0
for f in $(ls -1t "$dest"/accounts-*.tar.gz 2>/dev/null); do
  kib=$(( ($(wc -c <"$f") + 1023) / 1024 ))
  total=$((total + kib))
  if [ "$total" -gt "$max_kib" ] && [ "$total" -ne "$kib" ]; then
    rm -f "$f"
  fi
done
[ "$rc" -le 1 ]

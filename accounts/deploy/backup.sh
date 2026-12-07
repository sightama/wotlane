#!/bin/sh
# ABOUTME: The accounts' nightly backup: archives the data folder to <dest>/accounts-<date>.tar.gz and drops archives older than 13 days,
# ABOUTME: so a deleted account is out of every backup within 14 days (the sign-in page's privacy text promises it). Run by its systemd unit.
# Usage: sh backup.sh <data folder> <backup folder>
#   Exits 0 when the archive was written (GNU tar's status 1, files the live service changed while tar read them, still counts: the
#   next night's archive has them), non-zero when tar failed; old archives are dropped either way.
set -u
if [ $# -ne 2 ]; then
  echo "usage: sh backup.sh <data folder> <backup folder>" >&2
  exit 2
fi
data=$1
dest=$2
archive="$dest/accounts-$(date -u +%Y%m%d).tar.gz"

# written under another name first, so a failed run never leaves a partial archive that looks whole
tar --warning=no-file-changed --warning=no-file-removed --exclude='*.tmp' -C "$data" -czf "$archive.part" .
rc=$?
if [ "$rc" -le 1 ]; then
  mv "$archive.part" "$archive"
else
  rm -f "$archive.part"
  echo "error: tar failed with status $rc; no archive tonight" >&2
fi

# 13 days in minutes: an archive goes on the first nightly run after it is 13 days old, at the latest 14 days after it was made
find "$dest" -name 'accounts-*.tar.gz' -mmin +18720 -delete
[ "$rc" -le 1 ]

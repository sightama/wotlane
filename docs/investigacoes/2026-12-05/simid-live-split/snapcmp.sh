#!/bin/sh
# ABOUTME: Records .vu1snap frames of a fight with the branch's test build, then replays them (--vu1cmp: the native image drawn from
# ABOUTME: the saved RAM, no game running) with the base and branch builds. Usage: sh snapcmp.sh <out folder>; paths are this Mac's.
set -u
R=/Users/vulcan/orca/workspaces/wotlane/wotlane-simid-split
B=$R/.claude/worktrees/simid-base
O=$1
mkdir -p $O/rec $O/base $O/branch
export PS2X_CD_IMAGE=$(cat $R/runtime/.wotm_iso) PS2X_NO_VU1=1 PS2X_NO_VIF1=1 PS2X_NO_GS=1 PS2X_SCENE=1 PS2X_FMV=1
export WOTM_MATCH=3,1,1 WOTM_FIXEDSTEP=1 WOTM_SEED=7 WOTM_AIVSAI=1 WOTM_MUTE=1 WOTM_BACKGROUND=2
(cd $R/runtime/discroot && WOTM_VU1CHECK=4 WOTM_VU1CHECK_SNAP=$O/rec/fight WOTM_VU1CHECK_SHOTS=8 caffeinate -d timeout 70 \
  $R/runtime/build_dev/ps2xRuntime/ps2EntryRunner $R/runtime/discroot/SCUS_971.97 > /dev/null 2> $O/rec.err.log)
ls -la $O/rec
for n in base branch; do
  d=$R; [ $n = base ] && d=$B
  cp -c $O/rec/*.vu1snap $O/$n/
  (cd $d/runtime/discroot && WOTM_VU1CHECK= caffeinate -d timeout 300 $d/runtime/build_dev/ps2xRuntime/ps2EntryRunner --vu1cmp $O/$n/*.vu1snap \
    > /dev/null 2> $O/$n.err.log); echo "$n replay exit $?"
  ls $O/$n | grep -c png
done

#!/bin/bash
# lowering-mem-fit.sh <id> — does the default lowering of the self-build MLIR fit in 8 GiB?
# (benchmarks/lowering-mem-loop.md §3.) Runs eco-boot-native once inside a cgroup v2 group with
# memory.max = 8 GiB and no swap, and prints FITS or OOM, the group's memory.peak and the
# memory.events counters. Not a timed run: the wall it prints is only a sanity figure.
#
# The group is /sys/fs/cgroup/eco8g. If it is missing, this script creates it, which needs
# passwordless sudo and, in this container, every process moved out of the root group first
# (the root group cannot enable +memory for its children while it holds processes):
#   sudo mkdir /sys/fs/cgroup/base
#   for p in $(cat /sys/fs/cgroup/cgroup.procs); do echo $p | sudo tee /sys/fs/cgroup/base/cgroup.procs; done
#   echo +memory | sudo tee /sys/fs/cgroup/cgroup.subtree_control
set -u
ID=${1:?usage: lowering-mem-fit.sh <id>}
L=/work/stats-lowering-mem
CG=/sys/fs/cgroup/eco8g
mkdir -p "$L"
# A fresh group per run, so memory.peak and memory.events count this run only (a write to
# memory.peak resets it only as seen through the writer's own file descriptor).
[ -d "$CG" ] && { sudo -n rmdir "$CG" || { echo "cannot remove $CG (still in use?)"; exit 2; }; }
sudo -n mkdir "$CG" || { echo "cannot create $CG (see the header)"; exit 2; }
sudo -n sh -c "echo 8G > $CG/memory.max; echo 0 > $CG/memory.swap.max" || exit 2
before=$(awk '/^oom_kill /{print $2}' "$CG/memory.events")
(
  ulimit -c 0
  sudo -n sh -c "echo $BASHPID > $CG/cgroup.procs" || { echo "could not join $CG"; exit 2; }
  exec /usr/bin/time -v -o "$L/$ID.fit.time" \
    /work/build/runtime/src/codegen/eco-boot-native \
    /work/build/compiler/build-kernel/bin/eco-compiler-boot.mlir -o "$L/$ID.fit.elf" \
    > "$L/$ID.fit.stdout" 2> "$L/$ID.fit.stderr"
)
rc=$?
after=$(awk '/^oom_kill /{print $2}' "$CG/memory.events")
if [ $rc = 0 ] && [ "$after" = "$before" ] && [ -s "$L/$ID.fit.elf" ]; then v=FITS; else v=OOM; fi
echo "$ID: $v (rc $rc, oom_kill $before -> $after)"
echo "memory.peak=$(cat $CG/memory.peak 2>/dev/null)"
grep -E "Elapsed|Maximum resident" "$L/$ID.fit.time"
rm -f "$L/$ID.fit.elf"

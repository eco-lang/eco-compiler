#!/bin/bash
ulimit -c 0
# size.sh TAG CURES [ENV=..]: machine code of the whole compiler with these cures
T=$1; C=$2; shift 2; mkdir -p /tmp/fix/d/size
[ -e /tmp/fix/d/size/$T.claimed ] && exit 0; touch /tmp/fix/d/size/$T.claimed
env ECO_CURES=$C ECO_CAPHOIST_PLAN_STATS=1 ECO_GCFREE_PLAN_STATS=1 ECO_LIST_TEMPLATE_DEBUG=1 "$@" flock /tmp/fix/heavy.lock ${BOOTX:-/tmp/fix/d/tree/build-native/runtime/src/codegen/eco-boot-native-1} /tmp/ic/base/cold.mlir -o /tmp/fix/d/size/$T > /tmp/fix/d/size/$T.log 2>&1 || { echo "$T FAILED"; tail -5 /tmp/fix/d/size/$T.log; exit 1; }
/opt/llvm-mlir/bin/llvm-nm --print-size --defined-only /tmp/fix/d/size/$T > /tmp/fix/d/size/$T.nm 2>/dev/null
echo "$T [$C $*] $(size -A /tmp/fix/d/size/$T | awk '$1==".text"{t=$2} $1 ~ /llvm_stackmaps|eh_frame$/{o=o" "$1"="$2} END{print ".text="t o}') file=$(stat -c %s /tmp/fix/d/size/$T)" | tee -a /tmp/fix/d/size/all.txt
grep -E "caphoist-plan|gcfree-plan" /tmp/fix/d/size/$T.log | sed 's/ time=.*//'

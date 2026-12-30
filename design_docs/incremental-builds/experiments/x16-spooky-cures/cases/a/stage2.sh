#!/bin/bash
ulimit -c 0
# stage2.sh NAME: link NAME's own output for the compiler (self.mlir) to eco2, let eco2 compile the compiler, compare with the unchanged compiler's output; allocation figures of eco (old forms) and eco2 (new forms) on the same work
set -u; N=$1; V=/tmp/fix/v/$N; T=/tmp/ic/tree; export ECO_HOME=/tmp/fix/eco-home
[ -f $V/eco2 ] || flock /tmp/fix/heavy.lock $T/build-native/runtime/src/codegen/eco-boot-native $V/self.mlir -o $V/eco2 > $V/link2.log 2>&1 || { tail -5 $V/link2.log; exit 1; }
cd $V/selfp
for e in ${2:-eco eco2}; do
  flock /tmp/fix/heavy.lock $V/$e make --optimize --stats --kernel-package eco/compiler --local-package eco/kernel=$T/eco-kernel --local-package eco/system=$T/system-kernel --config $T/compiler/cmake/bootstrap/caches-off.json --output=$V/by-$e.mlir src/Terminal/Main.elm < /dev/null > $V/by-$e.log 2>&1; echo "$N $e exit $?"
  R=/tmp/ic/base/cold.mlir; [ $e = eco ] && R=$V/self.mlir   # eco2 is built from the UNCHANGED sources: it must write what the unchanged compiler writes
  cmp $V/by-$e.mlir $R && echo "$N: output of $e == $R"
done

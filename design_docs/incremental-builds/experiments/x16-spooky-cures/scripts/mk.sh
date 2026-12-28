#!/bin/bash
# mk.sh NAME [apply]: build a changed compiler. First call makes /tmp/fix/v/NAME/project (a copy with warm caches); edit project/src/..., then call again.
set -euo pipefail
N=$1; V=/tmp/fix/v/$N; T=/tmp/ic/tree; export ECO_HOME=/tmp/fix/eco-home
if [ ! -d $V/project ]; then mkdir -p $V; cp -a /tmp/ic/base/project $V/project; echo "ready: edit $V/project/src, then run mk.sh $N again"; exit 0; fi
cd $V/project
(diff -ru $T/compiler/src src || true) > $V/changes.patch
flock /tmp/fix/heavy.lock /tmp/ic/bin/eco-cur make --optimize --kernel-package eco/compiler --local-package eco/kernel=$T/eco-kernel --local-package eco/system=$T/system-kernel --output=$V/x.mlir src/Terminal/Main.elm > $V/fe.log 2>&1 || { tr '\r' '\n' < $V/fe.log | grep -v '^Compiling' | head -60; exit 1; }
flock /tmp/fix/heavy.lock ${BOOT:-$T/build-native/runtime/src/codegen/eco-boot-native} $V/x.mlir -o $V/eco > $V/link.log 2>&1 || { tail -30 $V/link.log; exit 1; }
echo "built $V/eco ($(wc -l < $V/changes.patch) lines of patch)"

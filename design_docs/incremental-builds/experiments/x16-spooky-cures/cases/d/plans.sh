#!/bin/bash
ulimit -c 0
E=/tmp/fix/d/tree/build-native/runtime/src/codegen/ecoc-1
for c in none 49m 49f 50 50l; do
ECO_CURES=$c $E /tmp/ic/base/cold.mlir -emit=unit-plan > /tmp/fix/d/plan/$c.txt 2>&1; echo "$c rc=$?"; done

#!/bin/bash
D=/tmp/x7k/x7c/step3; mkdir -p $D/cmp
for e in base2 e1 e2 e3 e4 e5 e6 e7 e8 e9 e10 e11 e12 e13 e14; do
  [ -f $D/$e.off.txt ] || continue
  python3 /tmp/x7k/x7c/scripts/mlir_funcs.py $D/base.txt $D/$e.txt --modules /tmp/x7k/x7c/self-modules.txt --json $D/cmp/$e.global.json --dump-dir $D/cmp/$e.global > /dev/null
  python3 /tmp/x7k/x7c/scripts/mlir_funcs.py $D/base.off.txt $D/$e.off.txt --modules /tmp/x7k/x7c/self-modules.txt --json $D/cmp/$e.off.json --dump-dir $D/cmp/$e.off > /dev/null
  echo "$e done"
done

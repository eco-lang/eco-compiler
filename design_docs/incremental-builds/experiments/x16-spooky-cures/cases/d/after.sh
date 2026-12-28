#!/bin/bash
ulimit -c 0
cd /tmp/fix/d
until grep -q "^rc=" rebase.log 2>/dev/null; do sleep 5; done
grep -q "^rc=0" rebase.log || { echo "rebuild failed"; tail -20 rebase.log; exit 1; }
R=$PWD/tree/build-native/runtime/src/codegen/eco-run; A=47,47b,48,49u,49s,50l,55,56
bug/many.sh $R $A
python3 run_e2e.py h0 none --run $R 2>&1 | cut -c1-300 | head -8
python3 run_e2e.py h1 $A --run $R 2>&1 | cut -c1-300 | head -8
python3 run_e2e.py h2 $A --run $R --args "-O2 --eager --tier=off" --env "ECO_HEAP_CONFIG=/work/test/support/heap-tiny-nursery.json ECO_GC_WALK_CHECK=1" 2>&1 | cut -c1-300 | head -8
for c in none $A; do echo "## lit $c"; python3 lit.py $c; done
CURES=$A python3 prove.py unwind mismatch solo solo2 shape2 veq4 append > prove4.txt 2>&1
grep -E "^=====|^--- (tier0|level)" prove4.txt | cut -c1-200 | sed 's/_\$_[0-9]*//g'
echo ALLDONE

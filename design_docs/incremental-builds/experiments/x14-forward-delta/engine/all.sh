#!/bin/bash
# all.sh : replays every extracted edit forward and backward, warm and cold; writes results.tsv and logs/replay-*.log
cd /tmp/ic/scale/engine; L=../logs; ST=../stores; if [ -n "$PRECISE" ]; then L=../logs/precise; ST=../stores/precise; fi; mkdir -p $L $ST; E=${*:-$(ls ../dumps | grep -v '^base$')}
[ -e $ST/base ] || ./engine build base $ST/base > $L/build-base.log
for e in $E; do [ -e ../dumps/$e/DONE ] || continue
 unset DECL; P=/work/test/incremental/edits/$e.patch; [ -e $P ] || P=../edits/$e.patch; grep -qE '^[+-](type [A-Z]|    [|=] [A-Z][A-Za-z]*( |$))' $P && export DECL=1
 [ -e $ST/$e ] || ./engine build $e $ST/$e > $L/build-$e.log
 ./truth base $e > $L/truth-$e.log 2>&1
 ./engine replay $ST/base base $e -v > $L/replay-$e-fwd.log; COLD=1 ./engine replay $ST/base base $e > $L/replay-$e-fwd-cold.log
 ./engine replay $ST/$e $e base -v > $L/replay-$e-back.log; COLD=1 ./engine replay $ST/$e $e base > $L/replay-$e-back-cold.log
 grep -h "^TSV" $L/replay-$e-fwd.log $L/replay-$e-back.log
done

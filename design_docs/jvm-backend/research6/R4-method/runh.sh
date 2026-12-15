#!/bin/bash
# runh.sh TAG WARM RUNS : the micro-harness variants, one process each. "orig" rows run the cell variants against
# the as-built runtime (bench.jar); the others against the prototype runtime (chunk classes, Cons.tail() with
# a null check, non-final ConsJ/D/C/O). Default: views do not memoise; MEMO=1 adds -Dr4.memo=true.
cd /tmp/jvm6/R4/harness
J=/work/build/toolchain/jdk/bin/java
W=$2; R=$3
P=classes:/tmp/jvm6/R4/proto/classes:/tmp/jvm6/R4/bench-rw-range.jar
O=classes:/tmp/jvm6/R3/proj/build/bench.jar
{
for v in sum-field sum-acc dot-field dot-acc dot-inst; do echo "orig  $($J -cp $O r4.Walk $v $W $R)"; done
for v in sum-field sum-acc sum-chunk-acc sum-chunk-tmpl sum-cells-tmpl dot-field dot-acc dot-inst dot-chunk-acc dot-chunk-cursor dot-cells-cursor td-stage2 td-stage2-cc rev-stage2 app-stage2 foldr-stage2 foldr-cells; do
  echo "proto $($J -cp $P r4.Walk $v $W $R)"
done
for v in sum-chunk-acc dot-chunk-acc td-stage2; do echo "memo  $($J -Dr4.memo=true -cp $P r4.Walk $v $W $R)"; done
echo "share $($J -Dr4.share=true -cp $P r4.Walk td-stage2 $W $R)"
} | tee /tmp/jvm6/R4/res/$1.txt

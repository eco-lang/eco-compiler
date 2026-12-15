#!/usr/bin/env bash
J=/work/build/toolchain/jdk/bin/java; P=/tmp/jvm6/R2/proto; B=/tmp/jvm5/bench/suite/build/bench.jar
echo "== stock kernel"; $J -cp $P/cls-decomp:$B r2.Decomp 2000 8
echo "== fast kernel"; $J -cp $P/cls-kernel:$P/cls-decomp:$B r2.Decomp 2000 8

cd /tmp/jvm6/R1/h
for v in minXor andAdd andAddByte countEq minXorPair minXor2 vec vecPair; do
  /work/build/toolchain/jdk/bin/java --add-modules jdk.incubator.vector -cp vclasses:classes:/tmp/jvm6/R1/bin/bench.jar eco.runtime.R1Scan $v 2>&1 | grep scan
done

#!/usr/bin/env bash
J=/work/build/toolchain/jdk/bin/java; R2=/tmp/jvm6/R2; B=/tmp/jvm5/bench/suite/build/bench.jar
W=${W:-15}; R=${R:-10}
one() { local name=$1 cp=$2 w=$3; printf '%-12s ' "$name"; $J --enable-native-access=ALL-UNNAMED -cp $cp eco.program.Main $w --warmup $W --runs $R 2>&1 | grep -E "^${w%%=*} "; }
FR="bytes-frame=15000 bytes-frame-prefixed=15000"
FUSEDSET="$FR utf8-bytes=1300000 adler32=1800000 base64=770000"
UNF="bytes-static=1100000 bytes-dynamic=840000 binary-format=13000 decoded-snapshot=11000 bytes-f32-rows=3200 bytes-u8-rows=3500"
for w in $FUSEDSET $UNF; do one baseline $B $w; done
for w in $FUSEDSET; do one jvmc-fused $R2/proto/cls-span:$R2/jars/bench-f.jar $w; done
for w in $FR; do one widths $R2/proto/cls-widths:$B $w; done
for w in $FR base64=770000 $UNF; do one kern+widths $R2/proto/cls-both:$B $w; done

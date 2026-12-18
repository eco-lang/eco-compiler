#!/bin/bash
# tune.sh <k>: copy the built eco-run as tune<k>, run the D3 then D2 legs (development set only).
set -u
k=$1; ID=06-best-defer-large; D=/tmp/ecorun/predloop/$ID; B=/work/benchmarks
mkdir -p $D/tune$k && cp /work/build/runtime/src/codegen/eco-run $D/tune$k/eco-run
E=$D/tune$k/eco-run; sha256sum $E | cut -c1-16
ulimit -c 0; export ECO_HOME=/tmp/eco-home-work
python3 -I $B/spec-predict-startup.py $ID-tune$k $E hello/run:dev:lazy hello/run:opt:lazy bench/list:dev:lazy \
  bench/list:opt:lazy bench/ep1:dev:lazy bench/ep1:opt:lazy > /tmp/ecorun/predloop/$ID-tune$k-d3.txt 2>&1; echo d3 rc=$?
$B/spec-predict-probe.sh $ID-tune$k $E > /tmp/ecorun/predloop/$ID-tune$k-d2.txt 2>&1; echo d2 rc=$?

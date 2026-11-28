#!/bin/bash
# tt-loop-census.sh ID — benchmarks/typetable-hash-loop.md: one untimed cold self-compile of the census build
# $BK/bin/eco-opt${ID} (its [ttcensus] Debug.log lines), summed into local-dev/typetable-hash-loop/${ID}/census.txt.
set -u
ID=${1:?census id}
BK=/work/build/compiler/build-kernel
S=/tmp/claude-1000/-work/12c9e1d9-8a98-4a74-a85d-e83aa540543f/scratchpad
OUT=/work/local-dev/typetable-hash-loop/$ID; mkdir -p "$OUT"
cd $BK && rm -rf eco-stuff && touch ~/.eco/0.2.0/packages/registry.dat
( ulimit -c 0; env ECO_MONO_ENGINE=solver ECO_MONO_LSS=1 ./bin/eco-opt$ID make --optimize --kernel-package eco/compiler \
    --local-package eco/kernel=/work/eco-kernel-cpp --output=$S/$ID-out.mlir /work/compiler/src/Terminal/Main.elm > $S/$ID-run.log 2>&1 )
echo "census rc=$?"
python3 /work/benchmarks/tt-census-sum.py $S/$ID-run.log > "$OUT/census.txt"
rm -f $S/$ID-out.mlir
cat "$OUT/census.txt"

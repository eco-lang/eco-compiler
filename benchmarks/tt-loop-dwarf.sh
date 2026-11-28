#!/bin/bash
# tt-loop-dwarf.sh ID ROOT_RE — benchmarks/typetable-hash-loop.md: one cold self-compile of $BK/bin/eco-opt$ID under
# `perf record -F 250 --call-graph dwarf` (C++ runtime frames have no frame pointer, so only DWARF unwinding
# attributes the equality and hashing kernels to their Elm caller), then the leaf symbols of every sample under a
# frame matching ROOT_RE (tt-perf-under.py) into local-dev/typetable-hash-loop/$ID/under.txt. perf.data is deleted.
set -u
ID=${1:?id}; ROOT=${2:?root regex}
BK=/work/build/compiler/build-kernel
T=/tmp/claude-1000/-work/12c9e1d9-8a98-4a74-a85d-e83aa540543f/scratchpad/tt-dwarf-$ID
OUT=/work/local-dev/typetable-hash-loop/$ID
rm -rf "$T"; mkdir -p "$T" "$OUT"
cd $BK && rm -rf eco-stuff && touch ~/.eco/0.2.0/packages/registry.dat
sudo -n perf record -F 250 --call-graph dwarf,16384 -o "$T/perf.data" -- sudo -u dev env ECO_MONO_ENGINE=solver ECO_MONO_LSS=1 bash -c "ulimit -c 0; exec ./bin/eco-opt$ID make --optimize --kernel-package eco/compiler --local-package eco/kernel=/work/eco-kernel-cpp --output=$T/out.mlir /work/compiler/src/Terminal/Main.elm" > "$T/run.log" 2>&1
echo "dwarf perf rc=$?"
sudo -n chown -R dev "$T"
perf script -i "$T/perf.data" -F ip,sym 2>/dev/null > "$T/script.txt"
python3 /work/benchmarks/tt-perf-under.py "$ROOT" < "$T/script.txt" > "$OUT/under.txt"
head -1 "$OUT/under.txt"
# ROOTS_EXTRA="name=regex ...": one more split per entry, into under-<name>.txt.
for nr in ${ROOTS_EXTRA:-encode=TypeTable_intern stamp=SolverRoots_stamp}; do
  python3 /work/benchmarks/tt-perf-under.py "${nr#*=}" < "$T/script.txt" > "$OUT/under-${nr%%=*}.txt"
  head -1 "$OUT/under-${nr%%=*}.txt"
done
rm -rf "$T"
echo DWARF-DONE

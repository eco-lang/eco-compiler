#!/bin/bash
# tt-loop-perf.sh ID REGEX — the profiled run of benchmarks/typetable-hash-loop.md Phase 3: one cold self-compile of
# $BK/bin/eco-opt$ID under `perf record -F 999` (the compiler runs as dev), then a report of the top functions, the
# share of the lookup path (symbols matching REGEX), and `perf annotate` of each lookup-path symbol above 0.1 %.
# perf.txt is kept in local-dev/typetable-hash-loop/$ID/; perf.data stays in the scratchpad until the next profile of $ID.
set -u
ID=${1:?id}; RE=${2:?symbol regex}
BK=/work/build/compiler/build-kernel
TMP=/tmp/claude-1000/-work/12c9e1d9-8a98-4a74-a85d-e83aa540543f/scratchpad/tt-perf-$ID
OUT=/work/local-dev/typetable-hash-loop/$ID
rm -rf "$TMP"; mkdir -p "$TMP" "$OUT"
cd $BK && rm -rf eco-stuff && touch ~/.eco/0.2.0/packages/registry.dat
sudo -n perf record -F 999 -g -o "$TMP/perf.data" -- sudo -u dev env ECO_MONO_ENGINE=solver ECO_MONO_LSS=1 bash -c "ulimit -c 0; exec ./bin/eco-opt$ID make --optimize --kernel-package eco/compiler --local-package eco/kernel=/work/eco-kernel-cpp --output=$TMP/out.mlir /work/compiler/src/Terminal/Main.elm" > "$TMP/run.log" 2>&1
echo "perf rc=$?"
sudo -n chown -R dev "$TMP"
# One line per symbol: "overhead% samples symbol" (perf pads the columns and ends each line with "- -").
perf report -i "$TMP/perf.data" --no-children --sort symbol -F overhead,sample,symbol --stdio 2>/dev/null \
  | grep -v '^#' | grep -v '^$' | sed -E 's/ +- +- *$//; s/\[\.\] //; s/\[k\] //; s/^ +//; s/  +/ /g' | sort -t" " -k2,2 -rn > "$TMP/all.txt"
{
  echo "== top 60 symbols (samples at 999 Hz, all threads) =="
  head -60 "$TMP/all.txt"
  echo
  echo "== lookup path: symbols matching $RE =="
  grep -E "$RE" "$TMP/all.txt" | tee "$TMP/path.txt"
  awk '{gsub("%","",$1); p+=$1; s+=$2} END {printf "lookup path total: %.2f %% of samples, %d samples\n", p, s}' "$TMP/path.txt"
  awk '{s+=$2} END {printf "all samples: %d\n", s}' "$TMP/all.txt"
  echo
  echo "== inclusive (self + callees, frame-pointer stacks) of the TypeTable entry points =="
  perf report -i "$TMP/perf.data" --children --sort symbol -F children,overhead,symbol --stdio -g none 2>/dev/null \
    | grep -v '^#' | grep -v '^$' | sed -E 's/ +- +- *$//; s/\[\.\] //; s/^ +//; s/  +/ /g' \
    | grep -E 'TypeTable_(intern|internChildren|hashT|refMaybe)_|Typed_Optimized_(nodeEncoderD|globalGraphEncoder|localGraphEncoder|encodeLocal|encodeGlobal)' | head -20
  echo "(columns: inclusive %, self %, symbol)"
} > "$OUT/perf.txt"
# Annotate each lookup-path symbol at 0.1 % or more (the symbol is everything after the two numbers).
awk '{o=$1; gsub("%","",o); if (o+0 >= 0.1) { $1=""; $2=""; sub(/^ +/, ""); print } }' "$TMP/path.txt" > "$TMP/hot.txt"
while IFS= read -r sym; do
  { echo; echo "== annotate $sym =="; perf annotate -i "$TMP/perf.data" --stdio -M intel "$sym" 2>/dev/null | grep -v '^\s*$' | head -400; } >> "$OUT/perf.txt"
done < "$TMP/hot.txt"
rm -f "$TMP/out.mlir"
grep "lookup path total" "$OUT/perf.txt"
echo PERF-DONE

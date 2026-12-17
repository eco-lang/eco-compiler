#!/bin/bash
# tt-loop-run.sh CAND [BASE] — Phase 3 of benchmarks/typetable-hash-loop.md: three cold self-compiles of
# $BK/bin/eco-opt$CAND interleaved with three of $BK/bin/eco-opt$BASE (default TH0), then determinism,
# fixed-point and base-identity checks, and a one-line-per-run stat table.
set -u
CAND=${1:?candidate id}; BASE=${2:-TH0}
cd /work/build/compiler/build-kernel
ENV="ECO_MONO_ENGINE=solver ECO_MONO_LSS=1"
REG=~/.eco/$(cat "$(dirname "$0")/../version.txt")/packages/registry.dat
OUT=/work/local-dev/typetable-hash-loop/$CAND
mkdir -p "$OUT/runs"
ulimit -c 0
for R in 1 2 3; do
  for ARM in $CAND $BASE; do
    rm -rf eco-stuff
    touch "$REG"
    env $ENV /usr/bin/time -v -o "$OUT/runs/$ARM-r$R.time" \
      "./bin/eco-opt$ARM" make --stats --optimize --kernel-package eco/compiler \
        --local-package eco/kernel=/work/eco-kernel \
        --output="bin/tt-$ARM-r$R-out.mlir" /work/compiler/src/Terminal/Main.elm \
        > "$OUT/runs/$ARM-r$R.stdout" 2> "$OUT/runs/$ARM-r$R.stderr"
    echo "$ARM r$R rc=$? $(grep 'Elapsed' "$OUT/runs/$ARM-r$R.time")"
    grep -a "\[gc-stats\] SIG" "$OUT/runs/$ARM-r$R.stderr" && echo "CRASH $ARM r$R"
    if [ $R = 1 ]; then
      rm -rf "/work/local-dev/typetable-hash-loop/stuff-$ARM"; cp -r eco-stuff "/work/local-dev/typetable-hash-loop/stuff-$ARM"
    fi
  done
done
ok=1
for ARM in $CAND $BASE; do
  cmp -s bin/tt-$ARM-r1-out.mlir bin/tt-$ARM-r2-out.mlir && cmp -s bin/tt-$ARM-r2-out.mlir bin/tt-$ARM-r3-out.mlir \
    || { echo "NONDETERMINISTIC $ARM"; ok=0; }
done
cmp -s bin/tt-$CAND-r1-out.mlir bin/eco$CAND.mlir && echo "fixed point: same" || { echo "fixed point: DIFF"; ok=0; }
cmp -s bin/tt-$CAND-r1-out.mlir bin/tt-$BASE-r1-out.mlir && echo "out.mlir == base" || echo "out.mlir DIFFERS from base (expected only if the compiler source differs)"
diff -r -q -x d.dat "/work/local-dev/typetable-hash-loop/stuff-$CAND" "/work/local-dev/typetable-hash-loop/stuff-$BASE" > "$OUT/ecot-diff.txt" \
  && echo "eco-stuff (.ecot/.eci) == base" || echo "eco-stuff DIFFERS from base: $(wc -l < "$OUT/ecot-diff.txt") files (see ecot-diff.txt)"
[ $ok = 1 ] && echo "deterministic + fixed point"
num() { grep -a "^  $2" "$1" | head -1 | awk '{v=$(NF-1); u=$NF; if (u=="ms") v=v/1000; print v}'; }
{
printf "arm\trun\twall_s\tpcb_s\tmono_s\tmlir_s\tmaxrss_kB\n"
for ARM in $CAND $BASE; do for R in 1 2 3; do
  t="$OUT/runs/$ARM-r$R.time"; e="$OUT/runs/$ARM-r$R.stderr"
  w=$(grep 'Elapsed' "$t" | awk '{print $NF}' | awk -F: '{print ($1*60)+$2}')
  rss=$(grep 'Maximum resident' "$t" | awk '{print $NF}')
  printf "%s\tr%s\t%s\t%s\t%s\t%s\t%s\n" "$ARM" "$R" "$w" "$(num "$e" 'parse / check / build')" \
    "$(num "$e" monomorphization)" "$(num "$e" 'MLIR codegen')" "$rss"
done; done
} | tee "$OUT/times.tsv"
python3 - "$OUT/times.tsv" <<'EOF'
import csv, sys, statistics as st
rows = list(csv.DictReader(open(sys.argv[1]), delimiter="\t"))
arms = []
for r in rows:
    if r["arm"] not in arms: arms.append(r["arm"])
med = {}
for a in arms:
    rs = [r for r in rows if r["arm"] == a]
    med[a] = {k: st.median(float(r[k]) for r in rs if r[k] not in ("", "NA")) for k in ("wall_s", "pcb_s", "mono_s", "mlir_s", "maxrss_kB")}
    print("median %-6s wall %.2f  pcb %.2f  mono %.2f  mlir %.2f  rss %.0f" % (a, *[med[a][k] for k in ("wall_s", "pcb_s", "mono_s", "mlir_s", "maxrss_kB")]))
c, b = arms
print("delta  wall %+.2f s (%+.1f %%)  pcb %+.2f s" % (med[c]["wall_s"] - med[b]["wall_s"], 100 * (med[c]["wall_s"] / med[b]["wall_s"] - 1), med[c]["pcb_s"] - med[b]["pcb_s"]))
EOF
rm -f bin/tt-$CAND-r2-out.mlir bin/tt-$CAND-r3-out.mlir bin/tt-$BASE-r2-out.mlir bin/tt-$BASE-r3-out.mlir
echo RUN-DONE

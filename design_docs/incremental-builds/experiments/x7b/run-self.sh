#!/bin/bash
# X7b self-compile census: base vs x7b census-off vs x7b census-on, cold.
# MLIR is not run-to-run deterministic on self-compile, so compare
# name-normalized text (numeric suffixes squashed) and report raw diff size too.
set -u
B=/tmp/x7k/variants/base/bin/eco; X=/tmp/x7k/variants/x7b/bin/eco; O=/tmp/x7k/instr-runs
PK=$(ls -d /tmp/x7k/eco-home/*/packages | tail -1)
/tmp/x7k/bin/compile-self.sh $B self-x7b-base cold
/tmp/x7k/bin/compile-self.sh $X self-x7b-off cold
ECO_INC_OWNER_CENSUS=$O/self.jsonl /tmp/x7k/bin/compile-self.sh $X self-x7b-on cold
for t in base off on; do
  /opt/llvm-mlir/bin/mlir-opt --allow-unregistered-dialect /tmp/x7k/runs/self-x7b-$t/bin/out.mlir -o $O/self-$t.txt
  sed -E 's/[0-9]+/N/g' $O/self-$t.txt | sort > $O/self-$t.norm
  echo "$t: $(wc -c < /tmp/x7k/runs/self-x7b-$t/bin/out.mlir) bytes, $(wc -l < $O/self-$t.txt) lines"
done
for p in "base off" "off on" "base on"; do
  set -- $p
  echo "raw text diff $1 vs $2: $(diff $O/self-$1.txt $O/self-$2.txt | grep -c '^[<>]') lines"
  echo "normalized (sorted) diff $1 vs $2: $(diff $O/self-$1.norm $O/self-$2.norm | grep -c '^[<>]') lines"
done
grep -E 'Elapsed|Maximum resident' /tmp/x7k/runs/self-x7b-{base,off,on}/time.txt
ls -la $O/self.jsonl $O/self.jsonl.imports.jsonl
/usr/bin/time -v -o $O/self-analysis.time python3 -I /tmp/x7k/analysis/analyze.py $O/self.jsonl --eco-home "$PK" --per-spec $O/self.per-spec.tsv > $O/self.report.txt 2>&1
echo "analysis exit=$? -> $O/self.report.txt"
grep -E 'Elapsed|Maximum resident' $O/self-analysis.time

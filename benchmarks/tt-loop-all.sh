#!/bin/bash
# tt-loop-all.sh ID BASE PERF_RE ART_RE — Phases 2-3 of benchmarks/typetable-hash-loop.md in order: timed runs,
# then the profiled run, the artifacts and the DWARF attribution (never concurrently with a timed run).
set -u
ID=$1; BASE=$2; PRE=$3; ARE=$4
/work/benchmarks/tt-loop-run.sh "$ID" "$BASE"
/work/benchmarks/tt-loop-perf.sh "$ID" "$PRE"
/work/benchmarks/tt-loop-artifacts.sh "$ID" "$ARE"
/work/benchmarks/tt-loop-dwarf.sh "$ID" "${ROOT_RE:-TypeTable_intern_}"
echo ALL-DONE

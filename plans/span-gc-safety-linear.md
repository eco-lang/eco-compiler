---
status: done
updated: 2026-12-11
---

# SpanToLLVM's GC-safety analysis in linear time

## Problem

`SpanToLLVMPass` takes most of the MLIR lowering pipeline when the compiler builds itself. On the
2026-12-10 lowering baseline (`local-dev/bench-history/lowering/devbox-xeon6/20261210-221713-baseline`,
bootstrap Stage 7b's `eco-compiler-boot.mlir`) it took 28.0 s of the 33.5 s pipeline, and 32.9 s in
that day's bootstrap. It runs on one thread, before the parallel LLVM stages, so the whole time is
on the critical path: about a third of Stage 7b's 86 s.

A `perf` profile of the main thread inside the pass's time window (`ECO_LOWERING_TIMELINE`) puts
over 90 % of it in one loop of `SpanGCSafety::insertRebases`:

| Share | Function | What calls it |
|---|---|---|
| 44.0 % | `mlir::Value::getParentBlock` | `visibleAt`, per GC point per cursor |
| 30.0 % | `SpanToLLVMPass::runOnOperation` (self) | the inlined loop body |
| 13.6 % | `mlir::Block::findAncestorOpInBlock` | `visibleAt` |
| 4.3 % | `eco::SpanCursorType::getFamily` | `isIndexCursorValue`, per GC point per cursor |

The dialect conversion itself is under 1 %.

## Cause

One `SpanGCSafety` object is run on every top-level op of the module in turn (BFOPS_039). Its
`cursors` and `rebasedCursors` lists are never cleared, so by the last function they hold every
cursor in the module. Three loops walk them:

1. **`insertRebases`**: for every GC point of the function being analysed, it tests every cursor
   in `cursors` with `visibleAt` and `usedAfter`. That is GC points × cursors **of the whole module
   so far**: quadratic in the module. A cursor of another function is never visible, so all that
   work finds nothing.
2. **`insertBuilders`**: rebuilds a set from all of `rebasedCursors` for each function, and for
   each array builder written across a GC point walks all of `cursors`: again proportional to the
   whole module, per function.
3. **Inside one function**, `insertRebases` is still GC points × cursors, and `verify`'s
   `collectBetween` walks a block backwards from each cursor use, which is uses × block length.
   Neither is visible in the profile today, but both are quadratic in a function's size, and the
   compiler's largest functions (parsers) are the ones that grow.

Only `bufferOf` (the union-find, `buffers`, `ambiguous`) and the `mayCollect` memo are read after
`run`, by the patterns and by the pass's fresh-builder walk. `cursors` and `rebasedCursors` are
scratch for the function being analysed.

## Design

The analysis's results do not change: the same rebases, resolves and builder ends are inserted, in
the same order, with the same errors. Only how the candidates are found changes.

**D1. Per-function scratch.** `run` clears `cursors` and `rebasedCursors` before analysing a
function. The union-find, buffer map, resolved set and memo stay, as `bufferOf` and `mayCollect`
need them after `run`. This alone removes the module-wide quadratic (causes 1 and 2).

**D2. A sweep over each block in `insertRebases`.** At a GC point at position `k` of a block, the
cursors to rebase are exactly the pointer cursors (not index cursors) that are visible there and
used after it. For each block with a GC point:

- The candidates are the block's own cursor arguments (visible from position 0), the cursor results
  of its ops (visible from the op's position + 1), and cursors defined in an enclosing block that
  are visible at the block and used inside it (visible from 0). Each gets `last`, the largest
  position in the block of an ancestor of one of its uses. It is live at `k` when
  `from <= k < last`, which is `visibleAt && usedAfter`.
- The block is swept once in op order, with the live cursors kept ordered by their index in
  `cursors` (the order the old loop visited them in, so the new ops come out in the same order). At
  a GC point every live cursor is rebased as before. Its later uses then belong to the fresh cursor,
  so the old one leaves the live set, and the fresh one, given the next index, joins it from
  `k + 1` to the old `last`.

The cost is the block's size plus, for each cursor, its uses times the nesting depth between use
and definition: linear for a fixed nesting depth.

**D3. `insertBuilders` by class.** The cursors of `cursors` are grouped by class representative
once per function, and only when it has a builder to mark. Each builder visits the members of its
own rebased classes, in index order, instead of every cursor.

**D4. `verify` with GC-point prefix counts.** A per-block table of positions and running counts of
GC points answers "is there a GC point between these two ops of one block" in constant time, and a
per-region total answers the unstructured case. `collectBetween` keeps its exact rules (scan the
use's blocks back to the definition's, a collecting loop on the way counts, a different block of
one region counts any GC point in the region). The old scan runs only to name the GC point in the
error.

## Steps

1. Keep the current `eco-boot-native` as the reference. Implement D1-D4 in
   `runtime/src/codegen/Passes/SpanToLLVM.cpp`, and update the class comment ("its cursor classes
   accumulate across them") to say what is kept across functions and what is not.
2. **Same output.** Lower `eco-compiler-boot.mlir` with the reference and with the new backend,
   each with `--mlir-print-ir-after-all`, keeping the dump after `SpanToLLVMPass`. The IR after the pass and the executable must be
   byte-identical. This checks every rebase, resolve, builder end and error path the self-build
   exercises.
3. **Tests.** The span-related E2E groups (`Bytes`, `String`, `Array`, `List`, `Json`, `Encode`) and
   the codegen tests (`build/test/test --filter`), once each, output to a file.
4. **Measure.** `local-dev/bench-history/bin/lowering.sh span-gc-linear` on the same MLIR as the
   baseline, and `lowering-compare.py` against `20261210-221713-baseline`.
5. Profile once more; if anything in SpanToLLVM is still more than a few percent of the pipeline,
   note it here.

## Invariants and docs

No invariant changes: BFOPS_039 and SPAN_002 describe what the analysis inserts, which is unchanged.
No theory document describes the analysis's algorithm, so only the class comment changes.

## Relation to PR #42

PR #42 runs this pass in parallel chunks, and part of its 24x speedup came from each chunk's
analysis object holding only that chunk's cursors, which shrinks the quadratic rather than removing
it. With the analysis linear, whether parallelism is still worth it can be judged on what is left.

## Results (2026-12-11)

- **Same output.** On `eco-compiler-boot.mlir` the IR after `SpanToLLVMPass` (283 MB) and the
  executable (136 MB) are byte-identical to the reference backend's.
- **Tests.** `build/test/test --filter` Bytes 103, String 234, Array 69, List 188, Json 47,
  Encode 52, Span 5, codegen 505: all pass.
- **Measure.** `lowering/devbox-xeon6/20261211-000413-span-gc-linear` against
  `20261210-221713-baseline`, same MLIR (sha256 `46e62014cfe30196`):

  | | baseline | linear | change |
  |---|---|---|---|
  | `SpanToLLVMPass` | 27.96 s | 2.98 s | -89 % |
  | MLIR lowering pipeline | 33.51 s | 8.50 s | -75 % |
  | LLVM backend | 49.53 s | 46.48 s | -6 % |
  | wall | 86.0 s | 58.0 s | -33 % |
  | user CPU | 664 s | 637 s | -4 % |
  | max RSS | 11.0 GiB | 11.0 GiB | flat |

  D1 alone measured 2.9 s for the pass. D2-D4 remove the in-function quadratics, which the
  self-build does not reach, so they do not show in its time.
- **Profile.** In the pass's window the main thread is flat: IR walks 10 %, `isCursor` 5 %,
  `mayCollect` 4 %, then the dialect-conversion framework spread over many entries
  (`isLegal`, `wasOpReplaced`, replacement lookups, op creation). Nothing quadratic is left. The
  pass is still 35 % of the pipeline. What is left is the conversion itself and the analysis's
  several walks of the module, which PR #42's chunking could split across threads.

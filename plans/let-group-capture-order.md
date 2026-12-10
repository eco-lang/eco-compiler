---
status: done
updated: 2026-12-10
---

# Decide a let group's capture order once, in the IR (PR #38)

Mutually recursive `let` closures are built together by `eco.papCreateGroup`, whose layout puts each
member's ordinary captures first and its sibling-closure slots after them (`Ops.td`). Two places
decide that slot order, each on its own:

| Where | Order it assumes |
|---|---|
| `AbiCloning.insertInstance` (`MonoOpt/AbiCloning.elm:564`), which stamps calls' `captureAbi` | `ClosureInfo.captures` as written |
| `Expr.generateLetGroup` (`GenerateMlir/Expr.elm:6005` slot kinds, `:6162` queued lambda) | non-siblings, then siblings |

When an unboxed capture comes after a sibling, the `$cap` evaluator and the calls disagree and
lowering fails with CGEN_CLOSURE_005. elm-explorations/test's `Fuzz.listOfLengthBetween` does this
(`go` captures the Int `lo`, its sibling `addItem`, then the Int `hi`).

PR #38 (MartinSStewart) fixes it by copying `detectMutualRecGroup` and its SCC search, about 200
lines, into `AbiCloning`, so that it predicts the order code generation will choose. That works, but
the two copies run on different trees: a change to the group rule, or a pass between `AbiCloning`
and code generation that changes a let chain (call staging, borrow inference, CSE, CafHoist), makes
them disagree again. It also leaves a third copy of the order: `generateLetGroup` computes it twice,
for the slot kinds and for the queued lambda. This plan takes the PR's diagnosis and test case, and
decides the order once instead.

## Steps

1. **Test first.** `test/elm/src/MutualLetRecIntAfterSiblingCaptureTest.elm`: `upTo` (Int, sibling,
   Int captures) and `takeBetween` (`listOfLengthBetween` with its random choices replaced by a
   `List Bool`; Int, sibling, Int, closure and Float captures). Expected output recorded from the
   official compiler under node. **Done 2026-12-10:** fails natively with `CGEN_CLOSURE_005:
   _capture_abi entry 2 has type '!eco.value' but fast evaluator ..._lambda_3$cap' expects 'i64'`.
   With PR #38's patch applied it passed, as did the real `Fuzz.listOfLengthBetween`.
2. **Share the group detection.** Move `detectMutualRecGroup` and its helpers, one contiguous block
   of `GenerateMlir/Expr.elm` (`ClosureBinding`, `classifyClosureDef`, `closureSiblingRefs`,
   `computeSCC`, `splitMutualRecGroup`, `closureBindingToDef`, `rebuildLetChainFromDefs`,
   `collectClosurePrefix`, `splitAtIndex`, `splitLetChain`), to a new `Compiler.MonoOpt.LetGroup`.
   `Expr` uses it from there, and `TailRec` calls `LetGroup.splitMutualRecGroup` instead of
   `Expr.splitMutualRecGroup`. GenerateMlir already imports MonoOpt modules. No change in output.
3. **Normalize before `AbiCloning`.** A step in `GlobalOptimize.globalOptimizeWithStats` immediately
   before `AbiCloning` (after `Staging.regroup`, which keeps captures and let chains) rewrites each
   group member's `ClosureInfo.captures` to non-siblings followed by siblings, keeping the relative
   order within each part, as `generateLetGroup`'s partition does today. It visits every `let` and
   asks `detectMutualRecGroup` at each, as code generation does; a member also seen as part of a
   smaller group further down is harmless, since only the suffix matters. `AbiCloning` is unchanged:
   `captures` is now the slot order, and every user of it (the `$cap` evaluator, `papCreateGroup`,
   call stamps, a lambda generated from elsewhere) sees one order.
4. **Code generation takes the order as given.** `generateLetGroup` stops reordering, in both places:
   the slot kinds, cross edges and queued lambda all come from `captures` as written. It checks
   instead that each member's sibling captures form a suffix of its captures, and otherwise crashes
   with `Expr.generateLetGroup: MONO_036 ...`, so that a pass which breaks a group after step 3 fails
   there, by name, not at MLIR verification. Every MLIR path runs global optimization first
   (`Pipeline.Steps`, `TestLogic.TestPipeline`); unit tests that generate MLIR from a hand-built
   graph are covered by elm-tests.
5. **Invariant.** Add MONO_036 to `design_docs/invariants.csv`: a closure's `ClosureInfo.captures`
   lists its capture slots in slot order; for a member of a mutually recursive let group, its sibling
   captures come last. Reference it from CGEN_CLOSURE_005.

**Steps 2-5 done 2026-12-10.** `Compiler.MonoOpt.LetGroup` holds the moved block, plus
`isSiblingCapture`, `siblingCapturesLast` and `orderGroupCaptures`; `GlobalOptimize` runs
`orderGroupCaptures` between `Staging.regroup` and `AbiCloning`; `generateLetGroup` checks with
`checkSiblingCapturesLast` and partitions only to split operands from cross edges; MONO_036 is in
`design_docs/invariants.csv` and CGEN_CLOSURE_005 points to it. Results, caches wiped:
- JIT `build/test/test --filter LetRec` 9/9 and `--filter MutualRec` 7/7, the new test among them.
- elm-tests 22,529 and 918 passed, 0 failed.
- The real `Fuzz.listOfLengthBetween` through `Test.Runner.fuzz`, and the verbatim copy, build and
  run natively, with the output they gave under PR #38's patch.
- Negative control: with `orderGroupCaptures` switched off, compiling the new test crashes with
  `Expr.generateLetGroup: MONO_036 let group member go captures a sibling before another value: hi,
  step, lo`.

The pre-fix self-build MLIR (the 2026-12-10 13:36 bootstrap's `eco-compiler.mlir` and
`eco-compiler-boot.mlir`) is kept in the session scratchpad (`letgroup/*.prefix.mlir`) for the
comparison at the gate.

## Exit

`MutualLetRecIntAfterSiblingCaptureTest` and the existing `MutualLetRec*` and `LetRec*` tests pass
natively, elm-tests pass (the TestLogic pipeline generates MLIR for `SourceIR.TailLoopMutualRecCases`
and the other let-group cases), and the full gate runs when the user says so. The self-build's MLIR
may change: a group member's reordered captures change its `AbiCloning` instance layout, so any
difference is checked to come from that. The diagnosis and the test case are credited to PR #38's
author, and the PR is closed in favour of this change.

## Gate (2026-12-10)

Full gate + heap-validate green, run with plans/kernel-call-declared-arity.md in the same tree. The
self-build MLIR comparison against the pre-fix copy was dropped at the user's call: by then the tree
also held PR #49's fix and the kernel-arity change, so a diff would no longer isolate this one.

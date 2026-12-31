# t11: the miscompile of `Decide.install`

Machine: P machine. M = measured, R = read in code, E = estimated.

## Verdict
| compiler | result |
|---|---|
| `$BOOT_ECO` (2026-12-27 18:50) | has the bug (M) |
| today's `/work/compiler/src` (built as `ws/bin/exact`, unmodified) | does not have it (M) |

Today's source does have a DIFFERENT live bug, see "Second bug".

## Run
    bash t.sh <compiler> small W6      # expected z: 77; $BOOT_ECO gives 10, today 77
    bash t.sh <compiler> small D       # $BOOT_ECO: SIGSEGV in Dict.insert; today right
    bash t.sh <compiler> small C       # the literal text of install with stub types; same
    bash t.sh <compiler> test InnerFunctionRecordBranchTest
`t.sh` = `eco make --optimize --debug --text-mlir --output=x.mlir`, then `eco-run --optimize x.mlir`.
A, B, V2, V3, V9, W3, W5 are shapes that do not fail with the old compiler either.

## Cause (old compiler)
1. In a `let` function without a closed type, `r : { e | z : Int }`. A value `let c = if .. then r else { r | z = x }` got a NEW id for `e`, because `AssignMVarIds.rewriteDef` opened a new name scope for each `let` definition (`withFreshBinding`; old source `/work/local-dev/incremental-dev/src.orig/Compiler/PreMono/AssignMVarIds.elm:1066-1082`). (R)
2. Nothing connects that new variable to the record passed in. `classifyRecordExt` (`Solver/Store.elm:3557-3571`) reads an unknown extension as "no more fields", so the type is a closed `{ z : Int }`. (R)
3. An `if`/`case` takes its type from there unless a type variable is visible (`Translate.elm`, `TOpt.If`), and a closed narrow record shows none. (R)
4. Codegen lays the record out from that type: reads slot 0/1 of the wide record, and an update builds a record of only the named fields. In C the narrow record is arity0BySpec 0, psplitPromoted 1, sretPromoted 2; slot 1 of the wide one is the Int `nextOpId`. (M: MLIR of C and D)

Size, field kinds, `$psplit`, struct return and the inliner play no part: W6 has two Int fields.

## What fixed it
`rewriteDef` no longer opens a scope (`AssignMVarIds.elm:1110`), invariant MONO_049 part (1), added 2026-12-27.
- M: today's source with only that scope put back (`patches/ablation-freshlet.patch`) fails again on C, D, V7, W6 and the test.
- M: today's source without `seedExtensions` (MONO_049 part (2)) passes C, D, V1, V4, V7, W1, W6, X1, X3, X4 and the test, but fails `InnerFunctionOpenRecordTest`. That part cures a neighbouring case, not this one.
Broken invariants: MONO_029 (layout connectivity), hence MONO_007; now stated as MONO_049.

## Tests
`AssignMVarIdsTest` "a let keeps the ids of the definition it is in" covers the cause as a unit. `InnerFunctionOpenRecordTest` covers field reads after Maybe/list/tuple, and one plain update, not an `if`/`case` giving the record. With the scope put back it does print wrong values. Proposed: `test/src/InnerFunctionRecordBranchTest.elm` into `/work/test/elm/src/`; it passes today, fails with `$BOOT_ECO`.

## Second bug, live today
Mutually recursive `let` functions used at two layouts: only the first gets a right version.
    bash t.sh ws/bin/exact small Y4    # expected (80,8), gives (80,2)
    bash t.sh ws/bin/exact small Y7    # tuples, no records: SIGSEGV
`$BOOT_ECO` has it too. One layout only (Y1) is right.
M: in the MLIR of Y4 the code for `{ z = 5 }` (`f` and `g` inlined) builds the right one-field record, then calls the `f` made for the two-field record.
Likely cause (R, not proven by a fix): a group becomes nested `Let`s (`LocalOpt/Typed/Expression.elm`, `Can.LetRec`, the `_ ->` branch), so `g` is translated when `f` is no longer on the `localMulti` stack, and `Engine.recordMultiInstance` (`Engine.elm:4233-4236`) then falls back to the bare name `f`, the first version. A fix would record and build the versions of a group together. Not tried.
`RecursivePolymorphicLetTest` has a mutual pair only at top level, which works.

## Not verified
- The full-size crash was not rerun. C has the literal function text and the same crash (0 passed to `Dict.insert`).
- E2E suite not run; programs were run with `eco-run`, not as linked binaries.
- Expected values are by hand, not from stock Elm.
- Whether other tracks' compilers built with `$BOOT_ECO` are hit elsewhere: not checked.

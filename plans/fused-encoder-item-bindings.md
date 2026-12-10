---
status: done
updated: 2026-12-10
---

# Bind what a fused encoder looks through (PRs #27 and #54)

A fused `Bytes.Encode.encode (Bytes.Encode.sequence (List.map f xs))` compiles the body of the item
function `f` inside the loop (`Reify.buildLoopNode`). Nothing `f` defines at run time is generated:

| What `f` defines | Still referenced by | State |
|---|---|---|
| a `let`, e.g. `let tile = ...` | the writes | was fixed by `Reify.inlineSpineLets` (plans/kv-stores-and-interning.md §2.6); now `Reify.letInNode` (step 2) |
| the `_v0` of a destructuring `let (Shape s) = ...` | `MonoRoot "_v0"` in destructor paths | fixed (step 2): PR #27's crash 2, `lookupVar: unbound variable _v0` |
| the closure `f` itself | the `List.map` specialization the monomorphizer still emits | fixed (step 3): PR #54 part 1, "references undefined fast evaluator" |

Outside loops there is no such gap: an encoder function called directly (`encode (encoder x)`) with
its own lets and a destructuring `let` compiles and runs correctly (`EncodeInlinedLetTest`, step 1),
so it stays as a regression test only.

`inlineSpineLets` fixes the first row by substitution: it copies a let's bound expression into every
use, nested closures included, which changes a closure's body but not its `lambdaId`. PR #54 queues
the original closure `f`, whose generation queues its nested closures with their original bodies. A
nested closure the fused path compiled from a substituted body then shares an id with a different
body, and `Lambdas.sameLambda` fails with MONO_019. PR #27's `letInNode` binds by wrapping instead
(each value that reads `tile` becomes `let tile = ... in value`), which leaves closure bodies as
written, the property `Expr.resolveFusedLets` already keeps for MONO_019. So #27's approach goes in
first and #54 part 1 on top of it.

PR #54 part 2 (an unused `Bytes.Decode.bytes n` emits `eco.span.advance`, not `eco.span.extract`) is
independent of the rest.

## Steps

1. **Tests first.** They fail natively today; the JS backend does not fuse, so they pass there.
   - `test/elm-bytes/src/EncodeMappedListLetsTest.elm`: PR #27's test (a record `let` named like an
     Int `let` elsewhere, and a destructuring `let`).
   - `test/elm-bytes/src/EncodeInlinedLetTest.elm`: `encode (encoder x)` where the inlined `encoder`
     binds a `let` and a destructuring `let`, not through `List.map`.
   - `test/elm-bytes/src/EncodeMappedLambdaTest.elm`: an inline lambda in
     `sequence (List.map (\x -> ...) xs)`, with and without a capture.
   - `test/elm-bytes/src/EncodeMappedLambdaNestedTest.elm`: the item lambda binds a `let` that a
     nested closure reads, the MONO_019 case once #54 part 1 is in.
   - `test/eco-mlir/src/BytesSkipUnusedTest.elm`: `D.bytes n |> D.andThen (\_ -> ...)` with a constant
     and a read length; `CHECK-MLIR: eco.span.advance`, `CHECK-MLIR-NOT: eco.span.extract`.

   Expected output is recorded from the official compiler's JavaScript under node. `-- XFAIL-NATIVE:`
   covers only a failing run, not a front-end crash, so the tests go in unmarked.

   **Done 2026-12-10.** Every CHECK line matches the official compiler's output under node. Natively,
   on the JIT (`build/test/test --filter Encode`, `--filter BytesSkipUnused`, caches wiped):
   - `EncodeMappedListLetsTest`: the front end crashes, `lookupVar: unbound variable _v0 [in
     EncodeMappedListLetsTest_encodeAllNormalized_$_7/bf-enc ...]` (PR #27's crash 2).
   - `EncodeMappedLambdaTest`: `'eco.papExtend' op references undefined fast evaluator
     'EncodeMappedLambdaTest_lambda_2$cap'` (PR #54 part 1).
   - `EncodeMappedLambdaNestedTest`: the same, for `EncodeMappedLambdaNestedTest_lambda_9`.
   - `BytesSkipUnusedTest`: the results are right, but the MLIR has two `eco.span.extract` and no
     `eco.span.advance` (PR #54 part 2).
   - `EncodeInlinedLetTest` passes, as do `EncodeLetNameInTwoEncodersTest` and the other 47 tests the
     `Encode` filter selects.

   The JS E2E runner covers only `test/eco-system` and `test/elm-conformance`, so these tests run
   natively only; their JavaScript behaviour is the recorded official output.
2. **PR #27, rebased.**
   - Drop its Expr.elm hunk: today's `resolveFusedLets` already leaves names bound inside the value
     alone (lets, tail defs and their parameters, closure parameters).
   - `letInNode` in the `MonoLet` case of `reifyEncoderHelpStrict`.
   - `buildLoopNode` stops calling `inlineSpineLets`, so a loop item's spine lets go through that
     case; delete `inlineSpineLets`.
   - Share one path-root helper: `Expr.pathRootName` cannot be imported by `Reify` (Expr imports
     Reify), so move it to `Compiler.IR.Mono.Traverse` and use it from both, instead of #27's copy.
   - `EncodeLetNameInTwoEncodersTest` (the §2.6 regression test) must keep passing.
3. **PR #54 part 1** on top: `queueSkippedLambdas` as written.
4. **PR #54 part 2,** separately: `skipIfUnused` in BytesFusion/Emit.elm.

**Steps 2-4 done 2026-12-10.** PR #27's commit (a2fb9900) and PR #54's two (9dcc9cec part 1,
bd99a199 part 2) are cherry-picked with Martin Stewart as author; #27's Expr.elm hunk is dropped,
since master's `resolveFusedLets` already excludes those names and closure parameters too. On top of
them, one commit: `buildLoopNode` reifies the item body as written, so its lets reach `letInNode`, and
`inlineSpineLets` is deleted; `Compiler.IR.Mono.Traverse.pathRoot` replaces the four copies of the
path-root walk (`Expr.pathRootName`, #27's `Reify.pathRoot`, `CafHoist.pathRoot`,
`KnownCtorCase.pathRoot`). On the JIT, caches wiped, `build/test/test --filter elm-bytes/` passes
126 of 126 and `--filter eco-mlir/` 53 of 53, the five tests and `EncodeLetNameInTwoEncodersTest`
among them; `BytesSkipUnusedTest`'s MLIR has two `eco.span.advance` and no `eco.span.extract`.

## Exit

The five tests pass natively and under JavaScript, `EncodeLetNameInTwoEncodersTest` and the rest of
`test/elm-bytes` and `test/eco-mlir` still pass, and the full gate is run when the user says so. Each
fix is credited to its PR's author.

**Done 2026-12-10.** Full gate and heap-validate green on the user's go: `full` (JIT E2E 3,422/3,422,
JS E2E 351/351), elm-tests 22,529 + 918, bootstrap (native fixed point), AOT 1,640/1,640, kernel
overrides 33/33, stress 115/115, `build-validate` check 3,423/3,423 and stress 115/115. Self-build
61.68 s median against 60.64 s on 2026-12-08 (+1.7 %, at the noise line); the suite's median move
against the morning's baseline is 0.0 %, the Bytes workloads level or faster
(local-dev/bench-history runs `20261210-130542-fused-bindings`, `20261210-131248-fused-bindings`).

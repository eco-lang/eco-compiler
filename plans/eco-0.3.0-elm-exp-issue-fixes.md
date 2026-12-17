---
status: done
updated: 2026-12-17
---

# Fixes for the defects found by the 0.3.0 elm-explorations series

## Purpose

The 0.3.0 elm-explorations series (`plans/eco-0.3.0-elm-explorations.md`) left eight defects open.
They are recorded in that plan's Part 6 ("Found during implementation, to fix after the series");
this plan carries each one's reproduction and what is known about it. The
user decided on 2026-12-17 that only these eight need fixes. This plan fixes seven of them; the
eighth, the package-cache race (1.5), is deferred by the user (see "What this plan does not do").

The other entries of that file are out of scope: the `Bytes` hash difference, `eco test` under
Stage 1, the build-system gaps, the 19 JS-host compiler tests and eco-test's known limits.

The plan was adversarially reviewed against the code on 2026-12-17; the review's findings are
folded in, and "Review (2026-12-17)" at the end lists what changed.

## Rules that apply to every step

- **Expose each defect as a failing test first, then fix it** (user rule). A step's test is written
  and seen failing for the right reason before its fix lands.
- Read `design_docs/invariants.csv` before steps F1 to F6, which touch codegen, monomorphization,
  representation or the runtime. A changed rule amends its invariant row. Before any change under
  `runtime/src/allocator/` (F6's CAF promotion) read `test/tla/README.md`.
- Stage 1 (`compiler/src`) must stay buildable by stock `elm make`. Run `elm-tests` once after any
  compiler Elm change (baseline 2026-12-17: 918 + 22,668 passed, 0 failed).
- Every test and dev build is `--optimize`, plus `--debug` when the program uses `Debug.*`. Note
  that `--debug` changes optimization (OPT_DEBUG_ORDER_001), so a `Debug.log`-instrumented build can
  hide a miscompile; prefer diagnosis without it.
- Tests run once with output to a file, then the file is read. Inside a step, filtered runs only
  (`TEST_FILTER=...`); the unfiltered gates run once at the end, on the user's go.
- Temporary files only under `/tmp/`. Nothing is committed from the container.

## Decisions

- **D1 (F3), decided 2026-12-17: keep the modulo 2^64 wrap at type `Int`.** An integer literal
  outside the 64-bit range keeps today's recorded meaning at type `Int` (`compiler/src/Data/Int64.elm`
  header, `compiler/src/Compiler/Parse/Number.elm`, `plans/review-bug-triage-fixes.md`; pinned by
  `compiler/tests/Compiler/Parse/NumberTest.elm` and
  `test/eco-divergence/src/HexLiteralNegativeI64Test.elm`). F3 fixes only the `Float` use.
- **D2 (F4 + F5), decided 2026-12-17 after F4's diagnosis: option (c).** `taggerFunction` becomes a
  coercion kernel: `taggerFunction tagger` evaluates to the stored tagger closure, with an explicit
  MONO_037 exception limited to kernels whose argument already is the closure (see "D2 analysis"
  under F5). B4 (`Html.map` over a tuple- or record-shaped handler with a primitive message reads the
  unboxed slot as a pointer natively) is recorded as a native divergence with a pinned
  `-- XFAIL-NATIVE:` test; its real fix (forwarding a package definition to a kernel) is not part of
  this plan.

## The steps

Numbered in implementation order. Each has what is known (with sources), the test, the diagnosis
where the cause is not confirmed, and the fix.

### F1. The native compiler's infinite-type check never fires

**Known.** The native `eco` segfaults (exit 139) on `f x = x x` and `f x = [x, [x]]`, and accepts
`f x = let g y = y y in 1` with exit 0; Stage 1 reports INFINITE TYPE for all three (reproduced
2026-12-17). Ordinary type errors are reported natively. The segfault is stack exhaustion in
`Compiler.Type.Type.variableToCanType` on a cyclic type. A small native program using `List.member`
and `==` on `type Point = Pt Int` gives the right answers.

**Not known.** Whether `Occurs.occurs` runs and answers wrongly, or never runs. In
`compiler/src/Compiler/Type/Solve.elm` (lines 379 and 454) it runs inside a continuation composed
with `>>`, as `IO.foldM occurs` over the `let`'s locals. A miscompile of that continuation, or of
`occursHelp` (a function of four arguments once `IO`'s state is counted, passed partially applied to
`IO.foldrM`; eco's known partial-application and staging bug class), gives the same symptoms.

**Cost.** The fix adds no check: `Solve.occurs` already runs on every `let`'s header variables in
every build. Fixing the miscompile could change the walk's cost (if the miscompile ends it early),
so measure the compiler's self-build once before and once after, on the same named machine, with the
numbers in this plan's notes, and flag a change of 5 % or more.

**Test first.** A native compile-error gate: the E2E harness compiling `test/elm-compile-errors`
(223 programs, each with a `-- CHECK:` line on its report title; `test/ElmCompileErrorsTest.hpp`)
with the native `eco` instead of Stage 1. Today `test/ElmE2ETestBase.hpp` hard-wires `guida.js`;
add a compiler override and a CMake target that needs the bootstrapped `eco` (like
`eco-test-compat`). The infinite-type cases fail. Later, once the construct is found, a small native
E2E program in `test/elm/` that shows it without the compiler.

**Diagnosis, cheapest first.**
1. Does the JVM-built compiler (`bootstrap-jvm` output) report INFINITE TYPE? The JVM lowers the
   same MLIR: a correct JVM answer puts the bug in the C++ native lowering; a wrong one in the
   shared Elm codegen or monomorphization.
2. A unit test of `Occurs.occurs` on a hand-built cyclic store, plus one that runs `Solve` on
   `f x = x x` and checks `occurs` was called, run natively under eco-test with
   `test/scripts/run-eco-elm-tests.py --only <chunk>` (one runner build, about 60 to 100 s).
   The 10 existing failures are in the heavy chunks (heavy-1, heavy-7); they show the symptom but
   not the cause.
3. Only if that does not isolate it, compare the native and JS MLIR of the functions involved, or
   build an instrumented native compiler (with the `--debug` caveat above).

**Fix.** In the pass the diagnosis names. Re-bootstrap (on the user's go) and re-run the native
compile-error gate and `eco-elm-tests`: the 10 infinite-type failures (of the 30 native failures sub-plan 12
recorded) must pass.

### F2. `HoleyAliasLocalRecTest` fails natively

Right after F1, because it may share F1's cause.

**Known.** The failing expectation is GBox's (`HoleyAliasLocalRecTest.elm`, around lines 159 to
164): `List.map2 (<|) [ isPairIntFloat, isRecFloatInt ] fs == [ True, True ]`, a list of closures
applied through `map2 (<|)`. Box and RBox, which use the same field comparisons, pass. The test's
failure message already prints the shapes (`Mono.monoTypeToDebugString`, line 156).

**Diagnosis.** Read the full failure message from the saved `eco-elm-tests` results and compare the
printed shapes with the JS run.
- Shapes differ: the native compiler monomorphizes differently. Reduce to a native E2E program.
- Shapes match: the GBox expectation's own code is miscompiled (the closure list and `map2 (<|)`,
  again the partial-application class). Reduce to a native E2E program.

**Fix.** Whatever the reduction shows. If F1's fix closes it, confirm by re-running the test
natively after F1's re-bootstrap.

### F3. Large integer literals at type `Float`

**Known.**
- Source literals are `Int Int String` (`compiler/src/Compiler/IR/Source.elm:395`); the `String` is
  the literal's exact text (`Compiler/Parse/Number.elm:160-165`).
- Canonicalization drops the text: `Src.Int int _ -> Can.Int int`
  (`Compiler/Canonicalize/Expression.elm:196-197`); `Can.Int Int`, then `TOpt.Int Region Int Meta`.
- An unannotated literal has type `number` and is resolved only at monomorphization (MONO_028); the
  same literal can be `Int` in one specialisation and `Float` in another.
- On the JS host, Stage 1 parses `9223372036854775808` to -2^63 as well (`Data/Int64.elm`), and
  rejects literals whose wrapped value needs more than 53 bits with `NumberInexactOnHost`
  (`Number.elm:171-177`). So the series' note that "JS keeps the value" most likely describes
  stock Elm, not eco's JS backend. Check eco-JS first and correct the issue entry.

**Test first.** E2E programs on native, JVM and eco-JS: integer-form literals 2^63, 2^64 and one
over 53 significant bits, used at type `Float` (annotated, and through a `number`-typed top-level
value used as `Float`), printing the correctly rounded double (for 2^63, `9.223372036854776e18`).
The reference is the correct double, not another backend.

**Fix.**
1. Carry the exact value through to where the type is known: add the literal text (or a
   "does not fit Int" flag plus its `Float` value) to `Can.Int`, the typed IR and `TOpt.Int`,
   and at monomorphization, where the literal's type is a concrete `MFloat`, lower it from that
   value. This changes typed-artifact serialization: bump the artifact or cache version.
2. Stage 1's `NumberInexactOnHost` rejection must not fire for a literal that will be a `Float`;
   since the parser cannot know the type, move that check to the same mono-time decision (or accept
   the literal at parse time and report inexactness only for an `Int` use).
3. At type `Int`, nothing changes (D1): the literal still wraps modulo 2^64, and the pinned tests
   stay as they are.
4. Record the literal semantics in `design_docs/elm-divergence.md` (today only `elm/parser` is
   there, in 4.7).

### F4. Mixing custom-type and Int messages with `Test.Html.Event`

F4 and F5 are one design problem: a type variable that a kernel's signature makes up. F4 is
diagnosed first; F5's fix depends on it (D2).

**Known.** In a program using both message types, the custom-message site receives a function
specialised for `Int`: an assertion in `spliceArgsForSaturatedCall` natively, a
`ClassCastException` on the JVM. Each message type alone works. Pinned by
`test/elm-explorations/src/TestHtmlEventMixedMsgTest.elm`. In the installed package
(`~/.eco/0.3.0/packages/elm-explorations/test/2.2.1/src/Test/Html/Internal/Inert.elm:113-123`) the
call is `mapHandler (taggerFunction tagger) (taggedEventDecoder rest ...)`: an eta-expanded partial
application of the kernel, not a source lambda. `taggedEventDecoder : List Tagger -> EventHandler
-> Handler msg` never mentions `a`, so by MONO_003, MONO_021 and MONO_029 `a` should be erased
(boxed), never `MInt`.

**Diagnosis.** Find why `a` becomes `MInt` at all. Dump the mono graph of the pinned test in both
engines. Candidates: the shared-lambda-id class (PR #49 and the partial-lambda and arrow fixes), and
the known `mono.validate` arrow-check failure under the solver engine.

**Fix.** In the monomorphizer, in both engines (the engines' equivalence check must agree), with a
unit test in `compiler/tests/Compiler/Monomorphize/`. Then the pinned test runs natively and on the
JVM; remove its expected-failure and JVM-skip directives once F5 is also in.

### F5. `Test.Html.Event` with an Int or Float message aborts natively

**Known.** The kernel `Elm_Kernel_HtmlAsJson_taggerFunction(HPtr tagger, HPtr value)`
(`elm-explorations-kernel/src/test/HtmlAsJsonExports.cpp:582-588`) takes two arguments, per
MONO_037; plan 05 found that a one-argument identity kernel crashed in
`spliceArgsForSaturatedCall`. The tagger is the stored Elm closure itself. The box that aborts is in
the compiler's eta-expanded lambda (`eco.box`, plan 05's problem 1). Pinned by
`test/elm-explorations/src/TestHtmlEventPrimitiveMsgTest.elm` (`-- XFAIL-NATIVE:`).

**Options (D2), to choose after F4's diagnosis.**
- (a) A two-argument compiler intrinsic that lowers `taggerFunction t v` to a closure application of
  `t` to `v`. Today's intrinsics (`compiler/src/Compiler/IR/Kernel/Intrinsics.elm`) are pure inline
  operations that constant folding and inlining treat as arithmetic; a closure call can allocate and
  run the GC, so this is a new category and needs its own invariant row. Soundness must be argued
  against REP_CLOSURE_003 (the call's argument kind must match the stored closure's parameter kind),
  MONO_003 and REP_BOX_001/002: the stored closure's `a` is the real message type, while the call
  site's `a` is erased.
- (b) Typed-apply kernel variants: route through `eco_apply_closure_eval`, which already takes
  per-argument kinds (`runtime/src/allocator/RuntimeExports.h:703-742`); variant symbols keyed on
  the argument kind and the result kind (precedent: `resultElementSuffix` in
  `compiler/src/Compiler/GenerateMlir/KernelAbi.elm`).
- (c) Whatever F4's diagnosis shows makes `a` correctly erased and boxed-free.

**D2 analysis (2026-12-17), written after F4; the decision is the user's.**

What F4 showed about `a`:
- In the single-tagger case (`[ tagger ] -> mapHandler (taggerFunction tagger) (eventDecoder h)`)
  `a` is genuinely free. Since F4 it is erased (`!eco.value`) in every spec. Before F4 the solver
  engine wrongly made it `Int`.
- In the multi-tagger case (`tagger :: rest`) Elm's typing makes `a = msg`: the recursive call in an
  annotated body uses the rigid `msg`, and stock Elm 0.19.1 rejects polymorphic recursion. That is
  correct typing, but at run time it can be false. For example,
  `Html.map String.fromInt (Html.map (\n -> n + 1) ...)` has `a = String` statically while the
  value is an Int.
- So no static choice of `a` is right. The kernels make up both `a` and `msg`, and only code that
  reads a value's kind at run time handles the message correctly. That code is the Json kernel's
  callback application, and HtmlAsJson's `mapEventTupleEval`/`mapEventRecordEval`, which already
  compose `Html.Attributes.map` taggers.
- Erasing `a` therefore does not remove the box. Option (c) as written ("make `a` erased") is
  already true after F4, and the pinned tests still abort.

Where an Int message is boxed or misread natively today (MLIR of `TestHtmlEventPrimitiveMsgTest`
and `TestHtmlEventMixedMsgTest` after F4; probe programs under /tmp, not kept):
- **B1, the abort both pinned tests hit.**
  - Where: `Elm_Kernel_Json_run` → `applyDecoderCallback` (`elm-kernel/src/json/JsonExports.cpp:978`)
    → `eco_apply_closure_eval` → `spliceArgsForSaturatedCall` (`RuntimeExports.cpp:2913`), which
    boxes because the caller's kind is Int and the closure's slot is boxed.
  - Why: the decoder holds the raw Int with its kind (HEAP_046). The closure `Json.map` applies is
    the single-tagger eta lambda `\_kv6 -> taggerFunction tagger _kv6`, whose parameter is the
    erased `a`.
- **B2.** `eco.box` of the i64 parameter in the multi-tagger eta lambda `(value, i64) -> i64`, before
  the boxed-ABI kernel call (REP_ABI_001).
- **B3.** Inside the kernel, `eco_apply_closure(tagger, …)` returns `HPtr`, so an Int that the tagger
  returns comes back boxed and the lambda unboxes it.
- **B4, a new latent defect, not a box: a layout misread.**
  - Trigger: `Html.map` over a `stopPropagationOn`/`preventDefaultOn` (tuple) or `custom` (record)
    handler with a primitive message.
  - Cause: `Inert.mapHandler` at the erased `a` runs `Tuple.mapFirst_$` with `tuple2:v:v`, and the
    `Custom` record lambda with `record:3:v:v:v`. Both read the message slot as `!eco.value`, but the
    tuple was built at `(Int, Bool)` with `unboxed_bitmap = 1`, and compiled readers use the static
    layout only (HEAP_046, MONO_029).
  - Effect: a probe (`Html.map (\n -> n + 1)` over `stopPropagationOn "click" (Decode.succeed
    ( 41, True ))`) gets a SIGSEGV natively, before any box check. Its custom-message twin passes.
  - Not covered: no pinned test covers B4 yet. The JVM reads `Object` fields uniformly and is not
    affected; JS is not affected. F5 should add it as an `-- XFAIL-NATIVE:` test first.

**Option (a): a two-argument intrinsic lowering to a closure application.**
- *What changes where:*
  - A new kind of row in `Compiler/IR/Kernel/Intrinsics.elm` (or a MonoOpt rewrite) turns
    `taggerFunction t v` into a generic closure call of `t` with `v` (`eco.papExtend` at the call
    site's static kinds).
  - Inlining and constant folding must treat it as a call that can allocate or collect, not as
    arithmetic. It needs a new invariant row.
- *Invariants:*
  - REP_CLOSURE_003 holds only through the run-time reconciliation in `spliceArgs` (the static `a`
    is erased or wrong; see above).
  - MONO_037 is unchanged: the declared arity is still 2, and only the body of the eta lambda
    changes.
  - MONO_003 is unaffected. REP_BOX_001/002: removes B2 and B3 only.
- *JVM:* nothing new, since `eco.papExtend` already lowers. The kernel `HtmlAsJson.taggerFunction`
  becomes dead on both backends.
- *Risk and size:*
  - Medium size: a new intrinsic category, an invariant row, tests.
  - It does not make either pinned test pass, because B1 occurs before the lambda is entered.
  - It does not touch B4.
- *Verdict:* insufficient alone.

**Option (b): typed-apply kernel variants via `eco_apply_closure_eval`.**
- *What changes where:*
  - Variant symbols `Elm_Kernel_HtmlAsJson_taggerFunction_<argKind><resultKind>`, natively
    (`HtmlAsJsonExports.cpp`) and on the JVM (`HtmlAsJson.java` plus the kernel-twin and
    kernel-ABI tables).
  - `KernelAbi.elm` would choose the variant from the call's static kinds. `resultElementSuffix` is
    a precedent for result kinds only, so argument-kind suffixes are new.
  - That makes up to 16 variants (4 argument kinds times 4 result kinds), for one kernel.
- *Invariants:*
  - REP_ABI_001 gains a second kind of exception (argument-kind variants). REP_BOX_001/002: removes
    B2 and B3 only.
  - MONO_037 is unchanged. REP_CLOSURE_003 is as in (a).
- *JVM:* new methods and table rows. `jvm-check-kernel-abi` and `jvm-check-kernel-table` must be
  updated.
- *Risk and size:*
  - Medium to large, and specific to one kernel.
  - Same gap as (a): B1's lambda has an erased parameter, so it would pick the boxed variant and
    still box at `Json.map`. B4 is untouched.
- *Verdict:* insufficient, and costlier than (a).

**Option (c), what F4 makes possible: `taggerFunction tagger` evaluates to the tagger closure
itself.**
- *Principle:* a transparent closure coercion, the closure analogue of the identity
  `eventHandler`.
- *What changes where:*
  - A per-kernel flag, for example a `Compiler.IR.Kernel.Visibility`/`KernelIntrinsics` row
    "CoerceToClosure", tells `TypedKernelValues` not to eta-expand an under-applied reference with
    one argument. The flag is limited to kernels whose first argument is the stored Elm closure.
  - The reference then lowers to its argument. In SSA the value is unchanged (`!eco.value`, a
    closure is always boxed); only its logical type changes, from `Tagger` to `a -> msg`.
  - A saturated call `taggerFunction t v` (none exists in Inert) would stay a call of the
    two-argument kernel.
  - `Json.map f` then applies the real tagger. The kernel passes the message in its own kind, and
    `nextParamKind(f)` is the tagger's real parameter kind, so B1, B2 and B3 all disappear for every
    message type and for any nesting of taggers. Static `a` is never consulted at an application
    that the kernel performs.
- *Invariants:*
  - MONO_037 needs an explicit exception: a coercion kernel used with fewer arguments than its
    declared arity is not eta-expanded. The JVM's `JVM_CLOSURE_*` closure handling is unchanged.
  - REP_CLOSURE_003: applications by compiled code at the static type stay reconciled by
    `spliceArgs`. They box only where compiled code holds a primitive at a static primitive kind and
    the real closure's slot is boxed, which needs a wrong static `a`. No pinned test reaches that.
  - MONO_003 and MONO_021 are unchanged: `a` stays erased.
  - REP_BOX_001/002: B1 to B3 are removed rather than allowed.
- *JVM:* the same MLIR, minus a kernel call. `HtmlAsJson.taggerFunction` stays for the saturated
  form. The JVM already passes, and its run should stay green.
- *Risk and size:*
  - Small to medium: a flag and the `TypedKernelValues` and lowering cases, plus unit tests in
    `compiler/tests/Compiler/PreMono/`.
  - The risk is the coercion's soundness argument, which holds only for a kernel whose argument
    already is the closure. That is true of `taggerFunction` on all three backends: JS returns
    `tagger.a`, which is the function itself.
  - B4 remains.
- *B4 needs its own sub-decision under any option:*
  - (i) Forward `Test.Html.Internal.Inert.mapHandler` (or `taggedEventDecoder`) to HtmlAsJson's
    existing kind-aware `mapHandler`/`composeHandler`. This needs a package-definition-to-kernel
    override, and I found no such mechanism in the compiler. `AliasForward` handles only defs whose
    body is a kernel.
  - (ii) Record it as a native divergence (`elm-divergence.md`) with a pinned `-- XFAIL-NATIVE:`
    test.
  - Kind-aware reads at erased types would contradict HEAP_046 and are not proposed.

**Recommendation:**
- (c) for B1 to B3. It is the only option under which both pinned tests can pass natively, and it
  is the smallest.
- (a) and (b) are not recommended, because neither reaches B1.
- For B4, add the failing test in F5 first, then choose (i) or (ii). (i) is the real fix but needs
  the new override mechanism, which is its own design decision.

**Fix.** The chosen option, natively and on the JVM: both lower the same MLIR, so the JVM lowering
is part of the step, and `TestHtmlEvent*` re-run on the JVM. The pinned test passes natively;
remove `-- XFAIL-NATIVE:`.

### F6. A top-level `Float`, `Int` or `Char` is recomputed at each use

**Known.** CAF memoization stamps `eco.caf_memo` only on thunks returning `!eco.value`, with slot
value 0 meaning "not yet computed" (CGEN_068; `design_docs/caf-memoization-design.md` DS4/DS5).
It is lazy: a guard installed in EcoToLLVM (`installCafMemoGuard`) and a caller fast path. Scalar
thunks are excluded, so they run at every use; plan 03 found it ("compiled without
`eco.caf_memo`"). The design document already specifies the scalar extension (DS5): a separate
initialized flag, and the slot never rooted, because `createGlobalRootInitFunction` walks internal
`__eco_caf$*` i64 globals and would read a raw Int as a pointer (recorded with HEAP_035). The JVM
consumes the same MLIR, and JVM_CGEN_006 requires a memoized thunk to be `() -> !eco.value` in a
static `Object` field, so the JVM has the same gap and would reject a scalar-stamped thunk.

**Test first.** A native and JVM E2E program whose top-level `Float` is computed by a user function
(not foldable by CGEN_082 or the inliner) that also emits a distinct `Debug.log` line, used three
times. `-- CHECK:` the log line, then `-- CHECK-NEXT:` the three uses' output, so a second log line
fails the test (`test/CheckPatterns.hpp` has no count directive). The same for `Int` and `Char`.

**What is on and off today.** CAF memoization itself is on (`cafMemo.enabled = True` in
`Compiler/Config.elm`'s `default`). What ships off is CAF hoisting (`cafMemo.hoist.enabled`,
`plans/caf-hoist-closed-expressions.md`): moving closed sub-expressions into new memoized thunks
measured +1.5 % / +0.9 % wall, because a memoized call loses to building a small value inline
(HEAP_034) on hot paths, and hoisting a function-typed expression out of callee position broke
the call's staging (a typed-apply abort). Only its data-only mode (`hoist.constData`) is on, in
optimized mode. The same economics apply here: memoize a scalar thunk only when its body does
real work (a call, not a literal or a folded constant; CGEN_082 already folds constants), and
measure the compiler's self-build and the benchmark suite once before and after.

**Fix.** Implement DS5's scalar memoization:
- a distinct slot prefix (not `__eco_caf$`), so root registration and `eco_caf_promote` never touch
  it, plus an initialized-flag global;
- the guard and the caller fast path for `i64`, `f64` and `i16` results (the pointer path's
  `icmp ne 0` test is wrong for scalars);
- the JVM: a static primitive field and flag per scalar CAF;
- amend CGEN_068, HEAP_035 and JVM_CGEN_006. If `eco_caf_promote`
  (`runtime/src/allocator/RuntimeExports.cpp`) changes, read `test/tla/README.md` first and run the
  TLA canary.

### F7. The JS backend crashes on an application-local kernel

**Known.** Only a kernel application may have kernel modules (`compiler/src/Compiler/Parse/Module.elm`
around 155-166, `compiler/src/Builder/Build.elm:970`, flag `--kernel-package <pkg>`). For packages,
`Builder/Deps/Details.elm` reads a kernel module's code into `RKernelLocal chunks` (around 2291);
for the project's own modules, `Builder/Build.elm` records `RKernel` without code (1112: "never
produced"; 1176), so JS generation finds no graph entry and crashes with
`Map.!: given key is not an element in the map`. Native output does not need the JS code.

**Test first.** A JS E2E or compiler-IO test: a kernel application (`--kernel-package`) with one
`Eco/Kernel/<Name>.js` function and a module calling it, reduced from `spikes/tensor-max/`
(`build.sh:64` has the flags). It crashes today.

**Fix.** In `Build.elm`, read and chunk the project's own kernel files with the same function
`Details.elm` uses (share it), and add them to the graph as `RKernelLocal`. Native and JVM outputs
unchanged (re-run the test's native build).

## Order, re-bootstraps and gates

| Order | Step | Seen fixed through |
|---|---|---|
| 1 | F1 occurs check | the native compiler: needs a re-bootstrap |
| 2 | F2 HoleyAliasLocalRecTest | the native compiler: same re-bootstrap |
| 3 | F3 large literals | Stage 1 E2E (`full`) |
| 4 | F4 tagger specialisation | Stage 1 E2E (`full`, `full-jvm`) |
| 5 | F5 taggerFunction (after D2) | Stage 1 E2E (`full`, `full-jvm`) |
| 6 | F6 scalar CAF memoization | Stage 1 E2E (`full`, `full-jvm`) |
| 7 | F7 application-local JS kernels | a JS test, on Stage 1 |

Steps 3 to 7 are visible through Stage 1, which `full` rebuilds; a native re-bootstrap is needed for
F1 and F2 (the native compiler's own behaviour), and once at the end so the shipped compiler carries
everything.

**End-of-work gates, once, on the user's go:** `elm-tests`; `full`; `eco-jvm` then `check-jvm`
(separately); `full-jvm`; `build-validate` and `tla-canary` if F6 touches runtime or allocator code;
`bootstrap`; `bootstrap-jvm` (F1, F5, F6 change shared MLIR); the native compile-error gate;
`eco-elm-tests` (expected: only the 19 JS-host failures remain, from 30);
`eco-test-compat{,-js,-jvm}`.

**Bookkeeping.** As each step lands: this plan's front matter (`partial` with `remaining`); mark the
item as fixed in `plans/eco-0.3.0-elm-explorations.md` Part 6, and update that plan's sub-plan 05,
which stays `partial` until F4 and F5 land.

## What this plan does not do

- Fix the package-cache race. The user deferred it on 2026-12-17: no lock
  implementation now; this kind of concurrency problem will be addressed later. What the review found
  stays recorded for that work: `lockWithFileLock` in `compiler/src/Utils/Main.elm` takes no lock,
  so `refreshLocalPackageIfStale` (`Builder/Deps/Details.elm`) and the package downloads in
  `Builder/Deps/Solver.elm` are unprotected between processes, and `FileSystem.move` exists for a
  stage-and-move copy. Until then, run such compiles sequentially or seed the package cache first.

- Mark the 19 JS-host compiler tests JS-only (a separate user decision).
- Change elm-explorations/test's quadratic list building or eco-test's known limits.
- Fix the `Bytes` hash difference, `eco test` under Stage 1, or the build-system gaps.

## Review (2026-12-17)

An adversarial review checked every claim against the code: 3 blockers, 8 major and 9 minor
findings, all folded in above. The main corrections:
- The package-cache race (the first draft's F7): the registry lock is a no-op, so the race needs no
  reader. The user then deferred this item (2026-12-17); the findings are kept under "What this
  plan does not do", and the old F8 is now F7.
- F3: the literal text is dropped at canonicalization and the type is known only at
  monomorphization; the fix carries the value through the IRs. The first draft's compile error at
  type `Int` would reverse a recorded design; the user kept the wrap (D1). eco's JS output most likely
  wraps too, so the reference is the correct double.
- F4 and F5 are one problem, a kernel-fabricated type variable; the first draft's identity intrinsic
  contradicts MONO_037 and plan 05's finding, and is replaced by options under D2.
- F6: the mechanism is CGEN_068's lazy `!eco.value`-only memoization, and the design document's DS5
  already specifies the scalar extension; the JVM must be done in the same step.
- F1: whether `occurs` runs at all is unknown; the cheapest discriminator (does the JVM-built
  compiler get it right?) comes first, and the existing compile-error programs are reused.
- F2: the failing expectation is GBox's closure list through `map2 (<|)`, not the field comparison.
- Wrong test paths and the missing `--kernel-package` flag in F7's (then F8's) repro are corrected; the
  invariant-reading rule now names F1 to F6; the gates add `elm-tests`, `check-jvm`,
  `bootstrap-jvm` and `tla-canary`.

## Implementation notes

### F1 and F2 (2026-12-17)

**Both causes are in the solver engine's lambda-set specialization (LSS), shared by native and JVM,
not in the native lowering.** The native compiler is built by the bootstrap with the default
solver+LSS engine; Stage 6's `eco-compiler` (built with `ECO_MONO_ENGINE=subst`) reports INFINITE
TYPE, while `eco-compiler-boot`, `eco-compiler-boot-2` and `eco` all exit 139 on
`f x = let g y = y y in 1`. A Stage-1-compiled native probe that parses, canonicalizes and
typechecks that program answers "no error" under solver+LSS and "type error(s)" with
`ECO_MONO_ENGINE=subst` or with `{"mono":{"lss":{"enabled":false}}}`. A hand-built cyclic store
given to `Occurs.occurs` directly is answered correctly.

**F1 cause.** `Compiler.Type.Solve.solveGo` passes its continuation `cont` through self tail calls
(`newCont = IO.andThen (... IO.foldM occurs ...) >> cont`). A tail-recursive definition reads its
parameter types once, from its demand, before its body is translated; a function that only a tail
call passes was missing from the parameter's lambda set, which stayed `{ identity }`, so every
call through `cont` was devirtualized to `identity` (the MLIR of `solveGo` replaces each `cont`
application with its argument) and the occurs continuations never ran. Unannotated or annotated,
any argument form other than passing the parameter on unchanged shows it.

**F1 fix.** `Translate.poisonTailCallChangedParams`: with LSS on, before the parameter types are
read, every parameter that some self tail call passes something other than the parameter itself
gets ⊤ sets, written through the function variable's own arrows. Called in `specializeCycleFuncDef`
(top-level, TailDef arm), `translateTailDefSingle` and `retranslateTailAtInstance` (local loops).
⊤ is always sound (LSS_005). A fixpoint retranslation that joins the tail-call arguments' sets would
keep more precision but is a much larger change; not done. New invariant LSS_044.

**F2 cause: not F1's.** `List.map2 (<|) [ isA, isB ] xs` after an earlier `List.map isA` gives
`[True,False]` instead of `[True,True]` (LSS on; LSS off is right). The list's element arrow shares
its set slot with `isA`'s own annotation arrow (arrow identity), which `List.map isA` had already
filled; the argument `(<|)` was translated before the list, so its specialization was filed at the
set `{ isA }` before the list added `isB`, and `Basics_apL` called `isA` for every element.
HoleyAliasLocalRecTest's GBox expectation is exactly this shape
(`List.map2 (<|) [ isPairIntFloat, isRecFloatInt ] fs`, after earlier `List.map` uses).

**F2 fix.** LSS_043's argument ordering gets a middle tier (`Translate.traverseByTier`,
`argTier`): other arguments, then references to a global or recursive-group function
(`VarGlobal`/`VarCycle` whose type is an arrow at its head), then lambda literals. The global goes
before the lambdas because its instantiation writes its signature's sets, which a lambda sibling may
read. LSS_043 amended.

**Files.**
- `compiler/src/Compiler/Monomorphize/Solver/Translate.elm`: both fixes.
- `test/ElmE2ETestBase.hpp`: `compileErrorCompilerCommand()`, the `ECO_E2E_COMPILER` override, read
  by COMPILE-ERROR tests only (the run tests' MLIR cache is keyed on mtime alone).
- `compiler/CMakeLists.txt`: target `native-compile-errors` (needs `eco` and `test`; runs
  `test --filter elm-compile-errors/$TEST_FILTER` with `ECO_E2E_COMPILER=$<TARGET_FILE:eco>`).
- `test/elm-compile-errors/src/InfiniteType{SelfApplication,ListOfItself,UnusedLocalSelfApplication}Test.elm`.
- `test/elm/src/TailCallFunctionArgLambdaSetTest.elm` (F1, 8 CHECK lines),
  `test/elm/src/KernelCallbackGlobalRefLambdaSetTest.elm` (F2, 4 CHECK lines).
- `compiler/tests/Compiler/Monomorphize/Solver/LssTailCallArgFlowTest.elm` (4 tests: no singleton
  head set on a loop's function parameter that a tail call changes).
- `design_docs/invariants.csv`: LSS_043 amended, LSS_044 added.
- `compiler/tests/Compiler/Monomorphize/Solver/LambdaArgOrderTest.elm`: docstring reference renamed.
- `local-dev/bench-history/bin/selfbuild.sh`: stale `--local-package eco/kernel=/work/eco-kernel-cpp`
  (the folder is `eco-kernel` since Dec 16) corrected; the script could not run without it.

**Tests (before the fixes).**
- Native compile-error gate with the 2026-12-17 bootstrapped `eco`, all 221 programs: 220 passed,
  1 failed (InfiniteTypeSelfAppliedArgumentOnBothSidesTest, TYPE MISMATCH instead of INFINITE TYPE).
  With the 3 new programs, `InfiniteType` filter: 0 of 4 (three exit 139, one TYPE MISMATCH).
- The F1 E2E program natively: every value wrong (`compose: 0`, `state: (0,[])`, ...); the unit
  test 0 of 4 (singleton sets `set [6]`, `set [5]`, `set [8]; set [7]`, `set [6]`). The F2 program's
  `apL` case wrong (`[True,False]`).

**Tests (after, Stage 1).**
- Unit test 4/4; `elm-tests` 918/0 and 22,672/0 (22,668 + the 4 new).
- `TEST_FILTER=LambdaSet` `full`: 4/4 native E2E (both new programs and two existing).
- `test --filter elm-compile-errors/InfiniteType` with Stage 1: 4/4.
- The probe above: "type error(s)" for `let g y = y y` under solver+LSS.

**Self-build cost** (devbox-xeon6, `selfbuild.sh`, 3 cold runs). Before, the tree as bootstrapped:
median 57.66 s, fixed point same (recorded as `20261217-112140-f1-before-occurs-fix`). After:
not measured. `full` cleans `build/compiler/build-kernel/bin/` (documented in
`compiler/CMakeLists.txt`), so the filtered `full` above removed the bootstrapped `eco` the script
needs; the after number needs the re-bootstrap.

**Unverified, owed to the master.**
- The native compiler itself: re-bootstrap (`cmake --build build --target bootstrap`), then
  `cmake --build build --target native-compile-errors` (expect 224/224) and the native
  `eco-elm-tests` (`test/scripts/run-eco-elm-tests.py --only Compiler,heavy-1,heavy-7`, then the full
  run: expect only the 19 JS-host failures of 30). HoleyAliasLocalRecTest is in the `Compiler` chunk.
- `bootstrap-jvm` (both fixes change shared MLIR) and the self-build after the re-bootstrap:
  `local-dev/bench-history/bin/selfbuild.sh <label>`, compared with 57.66 s above.
- No unfiltered `full`, `full-jvm` or `build-validate` was run: the argument reordering touches every
  call that passes a global function together with other arguments.
- Part 6 of `plans/eco-0.3.0-elm-explorations.md` is updated with the causes but not marked fixed:
  the items are about the native compiler, whose gate needs the re-bootstrap.

### F1/F2 confirmation (master, 2026-12-17)

- Re-bootstrap (user's go): passed, native fixed point (Stage 8c) matching, 11 min 46 s.
- `native-compile-errors` (native `eco`): 224/224.
- `eco-elm-tests` (native): 22,669 tests, 22,650 passed, 19 failed (exactly the JS-host tests), 0
  crashed; before the fixes 30 failed and 8 crashed.
- Self-build cost (devbox-xeon6: Intel Xeon 6521P, 24 CPUs, container; `selfbuild.sh --force`,
  host load 10.2 at the start, 2.3 at the end): median 57.54 s (spread 0.93 s) against 57.66 s
  before the fix: -0.2 %, flat.

### F3 (2026-12-17)

**Facts established first.**
- eco's JS output wrapped too: `big : Float; big = 9223372036854775808` compiled to
  `var $author$project$Main$big = -9223372036854775808;` with the native `eco` and with Stage 1, and
  `18446744073709551616` to `0`; a `number`-typed top-level the same. Stock Elm 0.19.1
  (`build/toolchain/bin/elm`) gives the same JS. The JVM wrapped as well. Part 6's "JS keeps the
  value" was wrong and is corrected there.
- Where the value was lost: `Parse.Number` reads the digits modulo 2^64 (`Data.Int64.fromLiteral`)
  and keeps the text in `Src.Int Int String`; canonicalization dropped the text
  (`Src.Int int _ -> Can.Int int`); `TOpt.Int Region Int Meta` carried only the wrapped Int; both
  mono engines lowered a literal whose type classified to `MFloat` as `LFloat (toFloat v)`
  (`Solver/Translate.translateDispatch`, `Subst/Specialize`), the JS path printed the Int.
- How a `number` literal reaches `MFloat`: its TOpt meta type stays the `number` variable;
  `classifyAs`/`applySubstFV` resolve it per specialisation, so `poly = 2^63` used at both types
  gets an `MFloat` and an `MInt` copy; a residual CNumber is lowered as `LInt` and closed to `MInt`
  by Prune (MONO_028).
- Stage 1 rejected any literal needing more than 53 significant bits at parse time
  (`NumberInexactOnHost`), at either type. Its fast path (`n <= 2^53`) also took the decimal
  `9007199254740993` as 2^53 silently, because the JS accumulator rounds to 2^53.

**Tests first** (all failed for the right reason before the fix):
- `test/elm-conformance/src/LargeIntLiteralAtFloatTest.elm` (native, JS, JVM; 10 CHECK lines:
  annotated 2^63, 2^64, hex all ones, 2^53+3, 2^63+1025; `number` top-levels as Float; inline;
  negated; a `let`-bound `number`). Before: native and JVM compile-fail `INEXACT INTEGER` (Stage 1),
  JS the same.
- `test/elm/src/LargeIntLiteralIntAndFloatTest.elm` (native, JVM): `number` top-levels used at both
  types. Before: `poly at Float: "-9223372036854776000"`, `hex at Float: "-1"`, `2^64 at Float: "0"`.
- Unit: `compiler/tests/Data/Int64Test.elm` (+23: `fromLiteralNearest`, `literalToFloat` incl. ties
  and Infinity), `compiler/tests/Compiler/Parse/NumberTest.elm` (+5, `expressionNumber`; the D1 pins
  untouched), `compiler/tests/Compiler/Monomorphize/LargeIntLiteralAtFloatTest.elm` (both engines),
  `compiler/tests/Compiler/LocalOpt/Erased/LargeIntLiteralTest.elm` (JS path, 7 cases).

**Built.**
- `Data/Int64.elm`: `literalToFloat` (exact digits in 24-bit limbs, rounded once on the bits, ties to
  even, Infinity beyond range; same on both hosts, reads hex) and `fromLiteralNearest`.
- `Parse/Number.elm`: `expressionNumber`, used by `Parse/Expression.elm`, accepts a literal the host
  cannot hold, with the nearest double as its Int; patterns keep `number` and its error. The fast
  path is now `n < 2^53` (fixes the silent 2^53 + 1 above).
- `IR/Canonical.elm`: `Int Int (Maybe WideInt)`, `WideInt = { float, intExact }`,
  `intLiteralAsFloat`, `intLiteralIsExact`, `inexactIntLiteralMessage`, codec (the Can expression
  codec now writes the Int as `int64`, as TOpt does). `Canonicalize/Expression.wideInt` sets it from
  the text for a literal of more than 15 decimal / 13 hex digits (the test is on the text: 2^64 + 4096
  wraps to the small Int 4096; the first version tested the Int and the native E2E caught it).
- `IR/Typed/Optimized.elm`: `Int Region Int (Maybe Can.WideInt) Meta`, codec;
  `typedGraphFormatVersion` 8 -> 9 and `V.compiler` 0.3.0 -> 0.3.1 (ECOT_003's rule: a failed package
  `typed-artifacts.dat` decode is silently an empty graph). Caches now live under
  `~/.eco/0.3.1` and `eco-stuff/0.3.1`; `Version_Build.userFacing` stays 0.3.0.
- Every TOpt pass that rebuilds `TOpt.Int` passes the field on (NormalizeLambdaBoundaries,
  InlineSimplify, AssignMVarIds, Fresh); no pass builds a new Int literal from arithmetic.
- Both mono engines: `MFloat` -> `LFloat (Can.intLiteralAsFloat v wide)`; otherwise `LInt v` as before,
  or a crash `INEXACT INTEGER ... line L, column C` when `intExact` is False (only Stage 1, only an
  `Int` use of a >53-bit literal, MLIR output).
- JS (erased) path: the constraint generator records each wide literal's variable even with
  recording off (`NodeIds.recordWideIntLiteral`, `IO.NodeIdState.wideIntLiterals`,
  `Constrain.Erased.Module.constrainWithWideInts`); `Compile.typeCheck` reads which are solved to `Int`
  (`Type.isIntVariable`, through aliases) and passes the set to the erased optimizer as a read-only
  tracker environment (`LocalOpt.Erased.Names.Env`, `runWith`, `isWideIntAtInt`), which emits
  `Opt.Int` for those and `Opt.Float` of the exact value for the rest. `Compile.typeCheck` is exposed
  for the unit test.
- Docs: `design_docs/elm-divergence.md` 1 ("Integer literals of 2^63 or more") and a summary row;
  `design_docs/invariants.csv` MONO_038 (new), ECOT_003 amended; module docs (Number, Int64,
  Canonical, TOpt, Names, NodeIds, IO, Parse.Error).

**Deviations and decisions to confirm.**
- **JS and `number`-typed definitions (needs the user's confirmation).** JS output has one value per
  definition, so D1 and "a `number`-typed top-level used as Float prints the exact double on JS"
  conflict for a definition used at both types. Implemented: in JS a wide literal is its wrapped Int
  only where the type checker solves its type to `Int`; where it stays a `number` variable
  (polymorphic definitions, and literals nothing fixes such as `Debug.log "x" 9223372036854775808`)
  it is the exact value. So in JS a `number`-typed definition used at `Int`, and an unconstrained
  wide literal, are the exact value, while native and JVM give the wrapped Int there (MONO_028
  defaulting). Recorded in elm-divergence.md 1. The alternative (wrap unless the type is `Float`)
  would fail the series' own requirement for the `number` case on JS.
- `V.compiler` bumped to 0.3.1 (not only the format byte), as ECOT_003 requires.
- `compiler/tests/Compiler/Type/Constrain/GoldenConstraintTest.elm`: `access-update-accessor`
  re-recorded (197418878, 2964110639) -> (392308890, 3613733724). Its constraint carries the record
  update's fields as `Can` expressions (`RecordUpdateKeys`), and `Int 2` now prints `Int 2 Nothing`;
  it is the only corpus entry whose output holds a canonical expression, and no other entry moved.
- `test/jvm/manifest.tsv` regenerated (`jvm_corpus.py manifest`): adds the two F3 programs and also
  F1/F2's five programs, which were missing from it.

**Results (Stage 1; devbox).**
- `elm-tests`: 918/0 and 22,709/0 (22,672 + 37 new). (Two earlier runs: one compile error in the new
  test, one with the golden fingerprint and two Float `Expect.equal` refusals, all fixed.)
- Native E2E (`build/test/test --filter LargeIntLiteral`, after wiping the new `0.3.1` per-test
  caches and the `.mlir` cache): 2/2. JS (`run-js-e2e.js --project elm-conformance --filter
  LargeIntLiteral`): 1/1. JVM (`run-jvm-e2e.js --suite elm,elm-conformance --filter
  LargeIntLiteral`): 2/2.
- Regression, native filtered: `Number` 100/100, `Literal` 14/14, `Int64` 1/1, `Hex` 3/3 (incl.
  HexLiteralNegativeI64Test), `Float` 133/133.
- `check-jvm`: exit 0 (kernel ABI 77/77, classfile 82/0, dialect 35/0, lowering 45/0, self-tests,
  fixtures 243/243).
- `check-folder-cycles.py` (plain and `--merge`): 0 cycles.
- No `full` was run (so `build/compiler/build-kernel/bin/eco` is untouched). The package
  artifacts (`*artifacts.dat`) under `~/.eco/0.3.1`, first built by an intermediate compiler, were
  deleted at the end, so the next run rebuilds them with the final one.

**Unverified, owed.**
- The native `eco` and the JVM-built compiler carry the fix only after `bootstrap` /
  `bootstrap-jvm` (MLIR of the compiler itself: Can/TOpt shapes change; the compiler source has no
  wide literal, so its output values should not change).
- The Stage 1 `INEXACT INTEGER` crash at an `Int` use has no automated test (a crash cannot be
  caught in elm-test); checked only by reading.
- The unfiltered gates (`full`, `full-jvm`, eco-test-compat): the version bump moves every cache to
  `0.3.1`, so the first runs rebuild every package from scratch (network needed; seed the cache
  with one compile first because of the deferred package-cache race).

### F3 decisions and version (master, 2026-12-17)

- User decision: `V.compiler` stays 0.3.0 (0.3.0 is unreleased). F3's bump to 0.3.1 is reverted;
  `typedGraphFormatVersion` 9 stays. Every 0.3.0 cache was cleared instead: all `eco-stuff/0.3.0`
  (and the agent's `0.3.1`) directories under /work and /tmp, `~/.eco/0.3.1`, and the package
  artefacts (`*.dat`) under `~/.eco/0.3.0/packages` (sources kept). ECOT_003 amended to record the
  rule. References to 0.3.1 in the F3 notes above are superseded by this.
- User decision: F3's JS rule for a large literal whose type stays a `number` variable (exact value
  unless the type checker solved it to `Int`; native and JVM wrap there) is kept, as recorded in
  `design_docs/elm-divergence.md` §1.

### F4 (2026-12-17)

**Re-run before any change.** `TEST_FILTER`-style native run of `TestHtmlEvent` (after wiping
`build/test/elm-explorations/eco-stuff`): 3/3, 2 XFAIL. The mixed test still asserted in
`spliceArgsForSaturatedCall` ("cannot un-box null/embedded HPointer"), and the primitive test aborted
on a boxed Int. F1/F2's lambda-set changes did not change the behaviour.

**Diagnosis.**
- *Solver engine (the default):* in the Msg spec the single-tagger eta lambda was `(value, i64) ->
  value`, so `a` was Int at the custom-message site. The Int spec had both lambdas on i64.
- *Subst engine:* correct. The Msg spec is all `value`; in the Int spec the single-tagger lambda is
  `(value, value) -> i64` and the multi-tagger lambda is `(value, i64) -> i64`.
- *LSS off* changes nothing. Neither the shared-lambda-id class nor the `mono.validate` arrow check
  is involved.
- *Cause:*
  - In `taggedEventDecoder`'s number spec, instantiating the callees' schemes
    (`Store.loadTypeIsolated`, a fresh `Translate.instantiate`) minted Points for
    `taggerFunction`'s and `eventDecoder`'s own annotation variables and recorded them in `revMemo`.
    The item then unified them with `number`.
  - After the item, `Engine.harvestSuperTableExcept` wrote them into the run-global super table as
    `number`. It excluded only the item's own global's annotation variables.
  - Every later spec that leaves them erased (demand `MVar _ CEcoValue`) read them back as `CNumber`
    (`Store.residualWithTaintC`), and `Prune` closed that to `MInt` (MONO_028).
  - Hence `taggerFunction : Tagger -> (Int -> Msg)` at the custom site, `(_ -> Int)` merged into
    `(Int -> Int)`, and `eventDecoder : Handler(_)` became `Handler(Int)`.
- *What is legitimate:* in the multi-tagger case `a = msg` is Elm's own typing (monomorphic
  recursion in an annotated body; stock Elm 0.19.1 rejects polymorphic recursion), so `a` is Int
  there in the Int spec.

**Fix (solver engine only; the subst engine was already right).**
- `compiler/src/Compiler/Monomorphize/Solver/Store.elm`:
  - `LoadCtx` gains `isolatedVarPoints : Maybe BitSet`: `Nothing` for a shared load, the item's set
    for an isolated load.
  - `recordVarC` adds each Point minted by an isolated load.
  - `writeBackIsolated` writes the set back.
- `compiler/src/Compiler/Monomorphize/Solver/Engine.elm`:
  - `ItemAux.isolatedVarPoints` holds the set; it is emptied per item and restored as the other
    store-scoped fields are.
  - `harvestSuperTableExcept` skips those Points as well as the annotation variables.
- `compiler/tests/Compiler/Monomorphize/Solver/StoreHelpers.elm`: the test helper's `LoadCtx` gains
  the field (`Nothing`).
- MONO_028 in `design_docs/invariants.csv` now records the rule: the run-global super table keeps
  only numbers that hold in every spec. Isolated-load Points are left out.

**Test (failing first).** `compiler/tests/Compiler/Monomorphize/KernelFreeTypeVariableTest.elm`:
- *Fixture:* Inert's structure (`taggerFunction`, `eventDecoder`, `taggedEventDecoder`, kernels of
  the same types) used at `42` and at a custom `Click`.
- *Checks:* the live specs of `eventDecoder` and `taggerFunction` under the solver engine, the
  subst engine, EngineDiff, and the solver engine with LSS off.
- *Before the fix:* 1 passed (subst) and 3 failed. The solver and LSS-off runs gave
  `Tagger -> (Int -> Msg)` and no erased specs; EngineDiff reported a mismatch at the
  `taggerFunction` node (`_kv0:V0 ecovalue` against `_kv0:I`).
- *After the fix:* 4/4.

**What the mixed test does now.**
- *Native* (filtered E2E, and an AOT build of the same program):
  - `mixed message / custom message: ["pass"]` is printed.
  - The run then aborts with `FATAL: a boxed Int was created`, in `Elm_Kernel_Json_run` →
    `applyDecoderCallback` → `eco_apply_closure_eval` → `spliceArgsForSaturatedCall`. That is F5
    (B1 in the D2 analysis), as expected.
  - The specialisation assertion is gone. The MLIR now matches the subst engine's.
- *JVM:* both checks pass (a direct lowering and run, then the filtered JVM E2E).
- *JS:* passes.

**Test-file changes.**
- `TestHtmlEventMixedMsgTest.elm`: `-- SKIP-JVM:` removed. `-- XFAIL-NATIVE:` reworded to the F5 box;
  it stays until F5.
- The Part 6 entry in `plans/eco-0.3.0-elm-explorations.md` and plan 05's problem 2 record the
  cause. Neither is struck through, because the test still fails natively.

**Gates (each run once, after wiping `build/test/*/eco-stuff`).**
- `elm-tests`: 918 + 22,713 passed, 0 failed (22,709 + the 4 new tests). The first run stopped at
  compile time on `StoreHelpers.elm` (the new `LoadCtx` field); fixed and re-run.
- Native filtered E2E (`build/test/test --filter …`), all 0 failed:

  | Filter | Passed |
  |---|---|
  | TestHtmlEvent | 3/3 (2 XFAIL) |
  | LambdaSet | 4/4 |
  | Kernel | 59/59 |
  | Poly | 25/25 |
  | Mono | 21/21 |
  | Erase | 14/14 |
  | Number | 100/100 |
  | Html | 15/15 (2 XFAIL) |
  | Debug | 29/29 |
  | elm-explorations/ | 52/52 (4 XFAIL) |
  | elm-core/ | 117/117 |
  | elm-json/ | 38/38 |

- `check-jvm`: green (fixtures 243/243, every self-test 0 failures).
- JVM E2E `--suite elm-explorations,eco-elm-explorations --filter TestHtmlEvent`: 2/2 with the
  mixed test skipped, then 3/3 after removing `-- SKIP-JVM:`.
- JS E2E `--filter TestHtmlEvent`: 3/3.
- `check-folder-cycles.py`: 0 and 0 (with `--merge`). `check-test-pipeline-production.sh`: ok.

**Pre-existing, not caused by F4 and not fixed.**
- EngineDiff on the whole pinned program mismatches at N77 (`batchDistribute` against a Thunk
  constructor): node numbering order. It is identical before and after the fix; the unit fixture's
  EngineDiff agrees.
- `--text-mlir` output of this program fails AOT with "redefinition of SSA value" (region-local name
  shadowing in the text printer). It fails the same way before the fix; bytecode MLIR is fine.

**Unverified.**
- The native `eco` (`build/compiler/build-kernel/bin/eco`) still has the old monomorphizer until the
  master re-bootstraps.
- Full `full`, `full-jvm` and `bootstrap` were not run, per the rules. Compile-time effect of the
  extra BitSet per item was not measured.

### F6 (2026-12-17)

**Built.** Scalar CAF memoization per DS5, natively and on the JVM.
- *Elm codegen* (`compiler/src/Compiler/GenerateMlir/Functions.elm`):
  - `cafMemoQualifies` now takes the spec id. An `!eco.value` thunk qualifies as before.
  - A thunk whose ABI result is `i64`, `f64` or `i32` (Int, Float, Char) qualifies only when all
    of these hold: `cafMemo.scalars` is on; the body contains a `MonoCall` (`makesCall`, via
    `Mono.Traverse.foldExprAccFirst`); and the spec is not in `arity0BySpec`. That excludes literals,
    and CGEN_082 constant thunks, whose references compute the body in place.
  - `cafSlotName` gives such a thunk the slot `__eco_cafs$<thunk>`, not `__eco_caf$`.
  - `generateDefine`'s `cafEligible : Bool` became `cafSpec : Maybe SpecId`; ports pass `Nothing`.
  - A scalar slot's `eco.global` hands back the context from before it, so it does not advance the
    op-id counter. Why: see "Measurements" below.
- *Config* (`compiler/src/Compiler/Config.elm`): `cafMemo.scalars : Bool`, default `True`, in the
  decoder, and the hash token `cafs=1` when it is on with `enabled`. Documented in `docs/options.md`.
- *Native lowering* (`runtime/src/codegen/Passes/EcoToLLVMGlobals.cpp`, `EcoToLLVM.cpp`,
  `EcoToLLVMInternal.h`):
  - New functions: `isScalarCafType`, `isScalarCafGlobalName`, `materializeScalarCafFlags` and
    `installScalarCafMemoGuard`.
  - The value slot is the lowered `eco.global`, an internal i64. The f64 is bitcast to i64; the i32
    is zero-extended, then truncated back.
  - Before the parallel epilogue, a serial step makes an internal i8 flag `__eco_cafs_init$<thunk>`
    for each scalar CAF.
  - The guard tests the flag. A hit loads the slot and converts it back. Each return stores the bits,
    then sets the flag to 1. Nothing calls `eco_caf_promote` and no pointer barrier is involved.
    `eco_caf_promote` is now declared only when a pointer CAF exists.
  - `rewriteCafCallSitesFast` handles scalar call sites: it tests the flag in an `scf.if` and, on a
    hit, converts the slot's bits back.
  - `createGlobalRootInitFunction` skips both scalar prefixes.
  - No file under `runtime/src/allocator/` changed (`eco_caf_promote` is untouched), so the TLA
    canary was not needed.
- *JVM* (`runtime/src/codegen/jvm/JvmSymbols.{h,cpp}`, `EcoToJvmModule.cpp`,
  `EcoToJvmFunction.cpp`):
  - A thunk returning i64, f64 or i32 with `eco.caf_memo` or a `__eco_cafs$` slot gets these fields:
    `FuncSym.caf_scalar`; a private static field `<method>~caf` of type J, D or I; and a private
    static boolean `<method>~cafset`.
  - The method returns the field when the flag is set. Each return stores the value (pushed twice,
    not `dup`ed, since a long or double takes two slots) and then sets the flag.
  - It is an error if the slot prefix does not match the thunk's result kind. The symbol map prints
    `cafset=`. `test/jvm/jvm_corpus.py` knows the new prefix.
- *Invariants:* CGEN_068 (scalar rule, the qualification conditions, the scalar guard and fast path,
  new pins), HEAP_035 (the scalar prefixes are never roots) and JVM_CGEN_006 (the primitive field
  and the flag) amended. Same semicolon count per row.
- *Docs:* a note under DS5 in `design_docs/caf-memoization-design.md`. Part 6 of
  `plans/eco-0.3.0-elm-explorations.md` is struck through.

**Deviations from the plan.**
- Char is `i32` at the ABI in today's tree (`Compiler.IR.Mono.Abi.ecoChar`), not `i16` as the plan
  and DS5 say. The guard and fast path accept i64, f64 and i32.
- The plan says "a distinct slot prefix plus an initialized-flag global". The slot is still declared
  by the Elm backend, as an `eco.global`, which the JVM symbol map also reads. The flag is not in the
  MLIR: the native lowering makes it, and the JVM makes its own boolean field.
- The scalar slot does not advance the op-id counter. Without that, every later fresh name (lambdas,
  `_tail_*`) shifts by one per memoized scalar. Neither MLIR writer reads an op's id (elm-mlir's
  `MlirOp` docs). `!eco.value` slots are unchanged and still advance it.
- `local-dev/bench-eco-wrap.sh` (git-ignored) still pointed at `system-kernel-cpp` and
  `experimental-kernel-cpp`, which were renamed on Dec 16, and could not build the benchmarks; it
  is corrected. The same kind of fix F1 made to `selfbuild.sh`.

**Tests first** (each seen failing for the right reason with the pre-change build: Stage 1 from
13:12, test binary 11:32, eco-jvmc 12:21):
- `test/elm/src/TopLevel{Float,Int,Char}ComputedOnceTest.elm`:
  - Each program's value is computed by a user function that logs `computing <name>`, then used
    three times. The uses are chained, so they log in order on every backend.
  - Each has 4 CHECK lines (`CHECK:` the log line, then `CHECK-NEXT:` for the three uses).
  - The expected output was taken from stock `elm make` plus node; `test/elm` is not a JS-E2E project.
  - Before the fix all 3 failed natively, with the log line before every use. The pre-change MLIR
    showed three `eco.call`s of the thunk, whose body calls the logging function, so neither CGEN_082
    nor the inliner removes the call. After the fix the thunks carry `eco.caf_memo` and a `__eco_cafs$`
    slot, and main still makes the three calls.
- `test/codegen/caf_memo_scalar.mlir`: i64 (returning 0), f64 and i32 thunks, called 3, 2 and 2 times.
  - It checks the guard shape (flag test, bitcast or zext/trunc, store order, the hit block), the
    caller fast path, the flag globals, and that nothing is registered as a root or promoted. The JIT
    output must show each marker once.
  - Before the fix the old lowering rejected it ("eco.caf_memo on a non-thunk or non-!eco.value
    function").
- `test/jvm/lowering/caf-scalar.mlir`, the same on the JVM, with a `MAP:` line. Before the fix the old
  eco-jvmc rejected it ("not a () -> !eco.value thunk").
- `compiler/tests/Compiler/GenerateMlir/FunctionsScalarCafTest.elm` (2 tests):
  - Under `Config.default`, `total = count 5` and `ratio = toFloat (count 3)` get `__eco_cafs$`
    slots; `lit = 7` and `folded = 2 * 3` get none; the memoized thunks are exactly total, ratio and
    testValue.
  - With `cafMemo.scalars = False`, no `__eco_cafs$` slot is emitted.
- Manifests: rows for both fixtures in `test/jvm/fixtures-manifest.tsv`; `test/jvm/manifest.tsv`
  regenerated (`jvm_corpus.py manifest`, +3 rows).

**Gates (devbox-xeon6).**
- `elm-tests`, run 3 times:
  - First run: 918/0 and 22,714/1. The one failure was the new test's own expectation, which missed
    that `testValue` is memoized too.
  - Second run, after fixing the expectation: 918/0 and 22,715/0.
  - Third run, after the op-id change: 918/0 and 22,715/0 (22,713 + 2).
- `TEST_FILTER=codegen` `check` (static checks, the build, all codegen fixtures): 517/0.
  `build/test/test --filter caf_memo`: 6/6.
- Native filtered E2E on the final compiler, after `rm -rf build/test/*/eco-stuff`, all 0 failed:

  | Filter | Passed |
  |---|---|
  | ComputedOnce | 3 |
  | caf | 7 |
  | Const | 21 |
  | TopLevel | 8 |
  | Thunk | 9 |
  | Global | 4 |
  | Float | 134 |
  | Char | 75 |
  | Int | 169 |
  | Number | 100 |
  | Debug | 29 |
  | elm-core/ | 117 |

- Run on the first version only, which differed only in the op-id counter: Bitwise 9, Math 10 and
  elm-json/ 38, all passed.
- `eco-jvm` (no work left), then `check-jvm`, run separately: green. Lowering fixtures 46/46 (with
  caf-scalar), fixtures 244/244 (with caf_memo_scalar), and the kernel ABI, classfile, dialect and
  self-tests all 0 failures.
- JVM E2E: `--suite elm --filter ComputedOnceTest` gave 3/3. Then on the final compiler,
  `--tier e2e --filter TopLevel,Const,Thunk,Global,ComputedOnce,Float,Char,Number`: 321 passed,
  0 failed, 2 skipped (existing SKIP-JVM). All 321 were recompiled with the final Stage 1.
- No `full`, `full-jvm`, `bootstrap`, `build-validate` or TLA target was run, so
  `build/compiler/build-kernel/bin/eco` is the bootstrapped one, untouched.

**Measurements (devbox-xeon6: Intel Xeon 6521P, 24 CPUs, container).**
- *Self-build:*
  - Before: `selfbuild.sh --force`, session `20261217-132756-f6-before-scalar-caf`, median
    58.51 s (60.08, 58.51, 57.84; load 5.67 after the candidate build). The fixed point is DIFF, as
    expected: the bootstrapped `eco` predates F3 and F4.
  - After, `20261217-141636-f6-after-scalar-caf-2step`, median 57.58 s (59.58, 57.58, 57.05; load
    7.50 after the candidate builds): −0.93 s, **−1.6 %, flat**. Fixed point: same, so a compiler that
    itself memoizes scalar CAFs reproduces its builder's output exactly.
  - Why the after run was not `selfbuild.sh` itself: its candidate is the tree compiled by the
    bootstrapped `eco`, whose code generator predates F6, so the timed compiler would carry none of
    F6. A two-step variant of the script was used instead
    (`/tmp/claude-1000/s/352545104385/scratchpad/f6/selfbuild-2step.sh`, not in the tree). The
    bootstrapped `eco` builds candidate 1 from this tree; candidate 1 builds candidate 2; candidate 2
    is timed with the same `fe-loop-run.sh`, and candidate 1's output is the fixed point.
  - The two sessions also differ by F3 and F4 in the compiling compiler. The re-bootstrap's
    self-build is the definitive number.
- *Suite* (`examples/benchmarks`, `--skip-elm --skip-js --warmup 1 --runs 5`, native sizes, 230
  workloads, all `ok`, recorded under `local-dev/bench-history/suite/devbox-xeon6/`):
  - `20261217-133202-f6-before-scalar-caf`, load 0.78.
  - `20261217-135144-f6-after-scalar-caf`, load 6.70, the first version, relabelled as superseded:
    geomean +0.26 %, 16 workloads outside ±8 %.
  - `20261217-140217-f6-after2-scalar-caf`, load 0.37, the final version: geomean **+0.53 %**,
    median 0.0 %, total 24,890 → 25,105 ms (+0.9 %). 18 workloads are outside the ±8 % band, in both
    directions.
- **Flagged, ≥ 5 % on single workloads:**
  - Consistent across all five runs: `flatarray-bsearch-1m` +20 % (512–517 ms → 616–623 ms) and
    `traverse-hashed` +13 % (112–114 → 126–128).
  - Also over 10 %: `flatarray-foldl-boxed-acc` +23 % (34 → 42 ms), `flatarray-foldr-int` +15 %,
    `cb-array-filter-kernel` +14 %, `dict-union-small` +12 %, `lexer` +11 %, `seqdict-built-keys`
    +11 %.
  - Faster: `ki-string-to-int` −18 %, `sha256` −16 %, `list-prepend-append` −10 %.
- **Diagnosis of the flagged workloads: code partitioning, not the memoization.**
  - The whole benchmark program has two scalar CAFs (`UnicodeString.poolSize` and
    `Utf8Bytes.poolSize`, both `List.length` of a list). None of the slowed workloads uses them.
  - The first version also renamed later lambdas. With that fixed, the program's MLIR with
    `cafMemo.scalars` on and off (`--config`) differs by exactly the two stamps and their slots.
  - One diagnostic run each (not recorded; native binaries built by hand from both MLIRs):

    | Workload (ms) | off, split | on, split | off, one partition | on, one partition |
    |---|---|---|---|---|
    | flatarray-bsearch-1m | 517 | 613 | 534 | 513 |
    | traverse-hashed | 113 | 128 | 113 | 112 |
    | flatarray-foldl-boxed-acc | 34 | 36 | 36 | 33 |
    | dict-union-small | 333 | 321 | 316 | 310 |

    "One partition" means `ECO_SPLIT_MIN_FUNCS=1000000000`.
  - So the two extra guarded thunks change how the default split lowering assigns functions to
    partitions (EcoBackend `choosePartitionCountForCount`, EcoSplit). Code that does not use them
    lands differently and runs slower or faster.
  - This is a property of the partitioned build, not something F6 can remove: any comparable
    change to a program's function set can do the same. It is reported for the user and master to
    judge. A follow-up on EcoSplit's partitioning (keeping caller and callee clusters together)
    would address it; no plan was written.

**Unverified, owed.**
- The native `eco` and the JVM-built compiler memoize scalar CAFs only after `bootstrap` and
  `bootstrap-jvm`, both run by the master. The two-step self-build above already exercised a
  compiler built with the feature, and it reproduced its builder's output.
- The unfiltered `full`, `full-jvm` and `build-validate` gates were not run.
- How many scalar CAFs the compiler itself now memoizes was not counted.

### F5 (2026-12-17)

D2 option (c), as decided by the user: `taggerFunction` is a coercion kernel, and B4 is recorded as a
divergence with a pinned test.

**Where the mark lives: `Compiler.IR.Kernel.Abi`, not `Visibility` or `Intrinsics` (deviation from the
analysis's example).** `Abi` is the table of per-kernel calling facts (`suffixSelectingKernels`,
`boxedAbiKernels`, `debugArity`) that `TypedKernelValues` and code generation already read, and the
coercion is a calling fact. `Visibility` says which custom types a kernel builds or reads, for the
representation passes. `Intrinsics` rows are pure inline operations that constant folding and inlining
treat as arithmetic.

**Built.**
- `compiler/src/Compiler/IR/Kernel/Abi.elm`: `coercionKernels` (only `( "HtmlAsJson", "taggerFunction" )`)
  and `isCoercionKernel`, with the rule for membership in the doc comment: the first argument is the
  closure on every backend, and the one-argument call has no effect.
- `compiler/src/Compiler/PreMono/TypedKernelValues.elm`: `rewriteCall` first checks `isCoercionCall`. A
  direct `VarKernel` coercion kernel applied to exactly one argument is left as that call; it is not made
  `\_kv -> K tagger _kv`. A saturated call, the kernel used as a value (still eta-expanded) and a reference
  through a kernel alias (none exists; it would still be eta-expanded, which is correct and boxes) are
  unchanged. `Metrics` unchanged.
- `compiler/src/Compiler/GenerateMlir/Expr.elm`: `generateCall` first checks `coercionKernelClosure`. Such a
  call is generated by `generateCoercionKernelCall` as its argument's value, coerced to the call's ABI type
  (`!eco.value`), with no kernel call and no `eco.papExtend`. The rest of `generateCall` is now
  `generateCallByKind`, unchanged.
- Monomorphization needed no change: both engines translate an under-applied kernel call into a
  one-argument `MonoCall` (`kernelCallAtDeclaredArity` keeps calls with at most k arguments), and LSS
  makes the result's sets ⊤ (no `KernelSetFacts` row, `poisonCallBoundary`), so no fast dispatch assumes
  a lambda. EtaExpand does not expand `Inert.taggerFunction` (confirmed by the unit test's metrics and MLIR).
- JS: unaffected. Both passes run only in the typed (MLIR) pipeline, and JS's `_HtmlAsJson_taggerFunction`
  returns the function itself.
- JVM: the same MLIR, so nothing JVM-specific. `HtmlAsJson.taggerFunction` (two arguments) stays for the
  saturated form, natively and on the JVM.
- `design_docs/invariants.csv`: MONO_037 gains the explicit exception (coercion kernels, the conditions,
  the lowering, the membership rule) and its pins. REP_CLOSURE_003 gains one sentence: such a call is not
  rewritten, since its value is the real closure at its own kinds. No new row. The analysis asked for a
  new row only under option (a). Same semicolon count per row.

**Tests first.**
- `compiler/tests/Compiler/PreMono/CoercionKernelTest.elm` (8 tests), on Inert's structure as in F4's
  fixture:
  - the table;
  - TypedKernelValues metrics: the one-argument call is not rewritten, and the value use still is;
  - the MLIR has no `Elm_Kernel_HtmlAsJson_taggerFunction` under the solver engine, the substitution
    engine and EngineDiff (both engines agree);
  - a saturated call stays an `eco.call` of the kernel and builds no closure over it, under both engines.

  Before the fix (with only the table added): 4 failed for the right reason (`partials = 1`, 5 mentions
  of the kernel symbol under each engine), 4 passed.
- `test/elm-explorations/src/TestHtmlEventMapPrimitiveHandlerTest.elm` (B4; 2 CHECK lines):
  - `Html.map (\n -> n + 1)` over `stopPropagationOn ... (41, True)`, and `Html.map (\n -> n * 2)` over a
    `custom` record handler.
  - Natively: SIGSEGV (the tuple case). A probe of the record case alone (temporary, not kept) asserted
    in `spliceArgsForSaturatedCall` (the raw Int handed over as a pointer).
  - JS passes.
- `test/elm-explorations/src/TestHtmlEventMsgKindsTest.elm` (6 CHECK lines): Float -> Float -> String,
  Char, Int -> String -> custom, Int -> Float -> Int, Char -> Int, and a custom message in the same
  program. Before the fix: native abort ("a boxed Float was created"); JVM `ClassCastException` (Double
  to Long); JS passes. A Float result is compared as a String, because `Event.expect` refuses Floats (the
  first version failed in JS for that reason).
- `test/jvm/manifest.tsv` regenerated (`jvm_corpus.py manifest`, +2 rows).

**Deviation: B4 also fails on the JVM.** The analysis said that the JVM reads `Object` fields uniformly.
It does not:
- the tuple case throws a `ClassCastException` (`Tuple2JO` to `Tuple2OO`), before and after F5;
- the record case alone (probe) throws a `ClassCastException` (`RecordJO2` to `RecordO3`).

So the B4 test is `-- XFAIL-NATIVE:` plus `-- SKIP-JVM:` (the JVM runner has no XFAIL directive), not
"passing on the JVM". B4 is recorded as a native and JVM divergence in `design_docs/elm-divergence.md` 4.15
(with a summary row) and as an open defect in Part 6 of `plans/eco-0.3.0-elm-explorations.md`.

**After the fix (Stage 1).**
- Unit test 8/8.
- `TestHtmlEventPrimitiveMsgTest` and `TestHtmlEventMixedMsgTest` pass natively; their
  `-- XFAIL-NATIVE:` lines are removed and their doc comments updated.

**Gates (devbox-xeon6; each run once, after `rm -rf build/test/*/eco-stuff` on the final Stage 1).**
- `elm-tests`: 918/0 and 22,723/0 (22,715 + the 8 new).
- Native, `TEST_FILTER=<f> cmake --build build --target check`, all 0 failed:

  | Filter | Passed |
  |---|---|
  | TestHtml | 8 (1 XFAIL: B4) |
  | Html | 17 (1 XFAIL) |
  | Kernel | 59 |
  | Json | 51 |
  | Debug | 29 |
  | elm-explorations/ | 54 (3 XFAIL: B4 and the two runThunk tests) |

  `check` was used, not `full`, so `build/compiler/build-kernel/bin/eco` is still the bootstrapped one.
- `eco-jvm` (no work), then `check-jvm`: green (fixtures 244/244, every self-test 0 failures).
- JVM E2E:
  - `--suite elm-explorations,eco-elm-explorations --filter TestHtml`: 7/7, 1 skipped (B4).
  - `--suite elm-explorations`: 24/24, 1 skipped (B4).
  - `--suite eco-elm-explorations`: 28/28, 3 skipped (existing).
- JS E2E `--filter TestHtml`, all projects: 7/7, 1 skipped (the existing `MarkdownTestHtmlQueryTest`
  SKIP-JS).
- `check-folder-cycles.py`: 0 cycles, plain and with `--merge`.

**Bookkeeping.**
- Part 6 of `plans/eco-0.3.0-elm-explorations.md`: both `Test.Html.Event` entries are struck through
  ("fixed by ... F5", and F4 + F5 for the mixed one). The new B4 entry is open.
- Sub-plan 05 is set to `status: done`, `updated: 2026-12-17`, and its `remaining` is removed. Both of its
  Test.Html.Event problems are fixed. B4 is a user-accepted divergence, tracked in Part 6 and
  elm-divergence 4.15, as 05's D8 runThunk divergence is in 4.11, so it is not 05's remaining work.

**Unverified, owed.**
- The native `eco` and the JVM-built compiler carry the change only after `bootstrap` and `bootstrap-jvm`.
  The compiler's own source has no coercion-kernel call, so its output should not change.
- The unfiltered `full`, `full-jvm` and `build-validate` were not run.
- Not tested: a saturated `taggerFunction t v` that a later MonoOpt pass might rebuild from
  `(taggerFunction t) v`. It would be correct (the kernel applies the tagger) but would box a primitive.

### F7 (2026-12-17)

**Test first.** Harness: `test/scripts/js-kernel-overrides.test.js` (target
`run-js-kernel-override-tests`). The JS E2E runner compiles fixed projects with fixed flags and has no
place for `--kernel-package`; this file already compiles throwaway projects with Stage 1 in a private
`ECO_HOME`, passes extra flags, loads the JS and reads ports, and it is about what the JS backend emits for
kernel code. Its `compile` helper gained a `files` argument (extra project files). New tests "a kernel
application's own kernel module is linked into a development build" and "... --optimize build": a
kernel application (`--kernel-package eco/local-kernel-test`) with `src/Eco/Kernel/Probe.js` (one `F2`
function, importing `Elm.Kernel.Utils exposing (Tuple2)`) and `src/Probe.elm` calling it; `Main` sends
`Probe.scale 6 7` out through a port. The test checks `_Eco_Probe_scale` is emitted once and the port
gives `[43, "local kernel"]`. Before the fix both failed with
`Eco crash: Map.!: given key is not an element in the map` (/tmp/f7-test-before.txt).

**Fix.**
- `compiler/src/Builder/Build.elm`: `checkKernelExistsInDirs` already parsed the file with
  `Compiler.Parse.Kernel.fromByteString` (the function `Builder/Deps/Details.elm`'s `parseAndCrawlKernel`
  uses) and threw the result away. It now keeps the chunks: `SKernel (List Chunk.Chunk)` → `checkModule`
  returns `RKernelLocal chunks`. `RKernel` is gone (nothing produced it any more); the in-memory MVar
  codecs follow (`RKernelLocal` now tag 7, `SKernel` encodes its chunks). `gatherModule` collects the
  kernels and `ArtifactsData` gained `kernels : List ( ModuleName.Raw, List Chunk.Chunk )`.
- `compiler/src/Builder/Generate.elm`: `loadObjects` takes the kernels, and `finalizeObjects` adds each to
  the dependencies' graph with `GA.addOptKernel` (as `Details.addLocalOptGraph` does for a package's
  kernel). Only the JS path (`dev`, `debug`, `prod`) uses it; the MLIR/JVM path reads `modules` only.
- No serialized format changed (the kernel file is re-read and re-parsed on every build, as before; a
  kernel module never has a details entry), so `typedGraphFormatVersion` stays 9 and no cache clearing
  is needed.

**Deviation.** "Share the function `Details.elm` uses": the shared function is
`Compiler.Parse.Kernel.fromByteString`, which `Build.elm` already called, so nothing was copied or moved.
`Details` also crawls a kernel's Elm imports; `Build` does not (unchanged), so a local kernel that refers
to an Elm module of the project that no Elm module imports would still be missing from the graph. Not
exercised by any program; the usual shape (the kernel's caller is what imports it) works.

**Results.**
- New tests: 2/2 (were 0/2 with the crash). `run-js-kernel-override-tests`: 37/37.
- `elm-tests`: 918 + 22,723 passed, 0 failed.
- `run-compiler-io-tests`: 20/20.
- `run-js-e2e` `TEST_FILTER=Kernel,Tensor`: 18/18 (3 skipped, existing); `TEST_FILTER=Json,Bytes,Stream`:
  75/75 (2 skipped, existing).
- Native/JVM unchanged: the test program compiled to MLIR (`--optimize`, bytecode) with Stage 1 after the
  fix and with the pre-plan native `build/compiler/build-kernel/bin/eco` is byte-identical. The JVM
  backend lowers that same MLIR (`writeMonoMlirStreamingBytecode` then eco-jvmc); no jar was built
  (eco-jvmc is not built in `build/`, and the program's kernel has no JVM or C++ implementation, so
  neither a jar nor a native executable of it can link).
- `spikes/tensor-max/`: `eco make --kernel-package eco/tensor-max-spike ... --output=x.js` with Stage 1
  now succeeds (development mode; JS output refuses `--optimize --debug` together, and the program uses
  `Debug`); running it prints `MaxUnavailable "native only"` as the stub intends. Notes updated in
  plan 13 (deviation 6) and `plans/tensor-max.md` (Q8).
- `check`/`full` were not run (only the targets above), so the bootstrapped `eco` is untouched.

**Unverified, owed.** The native `eco` carries the fix only after the end-of-plan `bootstrap` (its own
JS output path has the same bug until then); the unfiltered gates were not run.

### End-of-work gates (master, 2026-12-17)

All run once, in order, on devbox-xeon6; logs were in the session scratchpad (`gates2/`).
- `full`: JIT E2E 3,584/0, plus the Stage 1 compat and script tests green. `eco-jvm`, `check-jvm`:
  green. `full-jvm`: JVM E2E 2,002/0 (13 skipped), stress 115/0, compat 18/18, tensor 6/6.
- `bootstrap` and `bootstrap-jvm`: fixed points (JVM M1 == M2, jar1 == jar2).
- `native-compile-errors` 224/224. eco-test compat 18/18 on native, JS and JVM.
- `build-validate`: check 3,585/0; pressure stress 115/0.
- `eco-elm-tests`: 22,720 tests, 22,695 passed, 25 failed, 0 crashed. The 19 known JS-host tests,
  plus 6 of F3's new tests that state the JS-hosted compiler's results (`Int64.fromLiteralNearest`
  of 2^53 + 1 and 2^63 - 1, three `Parse.Number.expressionNumber` cases, and the erased path's
  `over53`, which the 64-bit host keeps as an exact `Opt.Int` that JavaScript reads as the same
  double). Not behavioural defects; how to mark host-dependent tests is still the user's decision.
- Self-build: median 58.26 s (spread 1.41 s), against 57.58 s after F6 (+1.2 %), within tolerance.
- Afterwards (user decision, same day): the 25 host-dependent tests were deleted (`GoldenConstraintTest.elm`
  whole, 7 cases in `Data.Int64Test`, 4 in `Parse.NumberTest`, `over53` in the erased
  `LargeIntLiteralTest`). `elm-tests`: 918/0 and 22,698/0. `eco-elm-tests` was not re-run.

---
status: done
updated: 2026-12-10
---

# A kernel call passes the kernel's declared arity, no more

A kernel is a C++ function that takes a fixed number of parameters. Eco calls kernels as flat ABI
calls (`FlattenedExternal`, GOPT_015, GOPT_016). It reads that number from the kernel's
`MonoType`, flattened over all its stages (`Mono.decomposeFunctionType`,
`InlineSimplify.flatArrowArity`). The two agree only while the type is the kernel's declared
type. When a use instantiates a **result** type variable to a function, the flattened type
grows: `Debug.log : String -> a -> a` at `a = String -> String` flattens to three parameters,
but `Elm_Kernel_Debug_log` takes two. Every place that trusts the flattened count then
miscompiles.

## Symptoms

All with the default configuration, comparing native output with stock Elm under node. Turning
LSS off changes nothing.

| Program | Elm | eco native | Site |
|---|---|---|---|
| `Debug.log "fn" String.reverse "abc"` (also via `let f = Debug.log "fn" String.reverse`) | `"cba"` | `<function>`. One `eco.call @Elm_Kernel_Debug_log` with three operands, and the C++ ignores the third | 2 |
| `Debug.log "fn" (\a b -> a ++ b) "x" "y"` | `"xy"` | `<function>` | 2 |
| `Debug.log "fn" negate 3` | `-3` | Aborts: the `3` is boxed for a third parameter (REP_BOX_002) | 2 |
| `(Debug.log "fn") String.reverse (Debug.log "arg" "abc")` | `arg`, `fn`, `"cba"` | `arg`, `fn`, `<function>`. Correct with `inline.postMono` off | 3 |
| `String.foldl (\_ acc -> acc) String.reverse "x" "abc"` | `"cba"` | `<function>`: `"abc"` is computed, then dropped. Correct with `inline.postMono` off | 4, 5 |
| `Debug.todo "never" n` and `Debug.todo "never" n n` in two functions | compiles | Compiler crash: `Kernel signature mismatch for Elm_Kernel_Debug_todo` (CGEN_038) | 2 |
| `h : String -> Int -> Int; h = Debug.todo` beside `g : String -> String -> String; g = Debug.todo` | compiles | The same compiler crash | 1 |

`List.foldl`, `List.foldr` and `Array.foldl` in the same shape are correct, because they are Elm
functions, not kernels.

## Cause

`Translate` builds a kernel's `MonoType` from the reference's own type
(`deriveKernelAbiTypeKeeping`). For a kernel alias body (`log = Elm.Kernel.Debug.log`) that is the
declared type. `PreserveVars` then makes its type variables boxed `MVar`s, so the flattened count
is the declared one. A `VarDebug` has carried its type **at the use** since plans/eco-span-02 P7.
So has a `VarKernel` in kernel-package code, for which LocalOpt also records the use's type. For
these references the result variable may already be a function, and the count is then too high.

Five places act on that count:

1. **`TypedKernelValues.kernelRef`** (`TypedKernelValues.elm:566`) turns a `Debug.todo` value into
   a lambda only when its type has one arrow. At `String -> Int -> Int` the reference stays.
   `GlobalOptimize.ensureCallableForNode` (`:403`) then wraps it as a closure that calls the
   kernel with two arguments.
2. **`Translate.translateKernelCall`** (`Translate.elm:2867`) builds one `MonoCall` with every
   argument, however many there are.
3. **`InlineSimplify`'s merge.** It merges `(k a) b` into `k a b` while the total fits in
   `calleeArity` (`:3154`, `:4416`), which is `flatArrowArity` for a `MonoVarKernel`.
   `TypedDebugValues.flatten` turns `(Debug.log l) f x` into `(Debug.log l f) x`, and this merge
   undoes it. The merged call evaluates its arguments before calling the kernel, so it has Elm's
   order but the wrong value.
4. **`InlineSimplify.tryInlineCall`** (`:5197`). A spec with no parameters whose body is a bare
   kernel reference (the spec of an alias such as `String.foldl`), called with n arguments,
   becomes `MonoCall kernel args`, whatever n is.
5. **Code generation drops what does not fit.** The generic kernel path pairs arguments with the
   signature's parameters (`KernelAbi.callInstanceArgTypes`, `KernelAbi.elm:563`;
   `boxToMatchSignatureTyped`, `Expr.elm:1514`). An argument past the last parameter is dropped
   silently.

Other builders of kernel calls are safe:
- `AliasForward` forwards only a call that supplies exactly the alias's spine.
- Translate's kernel devirtualization (`DevirtKernel`, `:1668`) requires the arity `KernelFacts`
  registers.
- `forwardInChain` respects `calleeArity`, which becomes right with step 4.

## The rule (MONO_037)

The **declared arity** of a kernel is defined as follows:
- **A kernel with an alias:** the flattened arity of the type its alias declares, for example
  `log : String -> a -> a; log = Elm.Kernel.Debug.log` gives 2. This is the Elm-level count that
  its MLIR signature is derived from (KERN_006). `AliasForward` records the same number as a
  `ToKernel` spine, and `LssInfer.declaredArityOf` gives it for an alias. Across the shipped
  packages (`elm/*`, `elm-explorations/*`, and the repository's `eco/kernel`, `eco/system` and
  `eco/experimental` sources), 317 kernels have an annotated alias. The 69 with several aliases
  all agree.
- **`Debug.log`, `Debug.toString` and `Debug.todo`:** 2, 1 and 1. These are fixed by Elm's
  `Debug` API, which is the only thing a `VarDebug` can name.
- **A kernel with no alias:** the flattened arity of its reference's type with type variables kept
  (`PreserveVars`). Only kernel-package source refers to such a kernel. The rule holds there as
  long as the source does not instantiate the kernel's result variable to a function at a
  monomorphic use. This is a stated limitation: eco/kernel's `Crash.crash` and eco/experimental's
  `Dynamic.unsafeValue` are called from polymorphic wrappers, where the variable stays a variable.

> **KERNEL CALL ARITY** (solver engine). After monomorphization, a `MonoCall` whose callee is a
> `MonoVarKernel` passes at most as many arguments as the kernel's `MonoType` has parameters over
> all its stages. That count is the kernel's declared arity. This is MONO_012's rule for kernels,
> whose arity is not their type's.
>
> When a use instantiates a result type variable to a function, the part of the kernel's type
> after the declared parameters is a boxed variable (`MVar _ CEcoValue`). It crosses the ABI as
> `!eco.value` either way (REP_ABI_001). The call's own result type keeps the function type.
> Arguments past the declared arity are applied to the kernel call's result by an enclosing
> `MonoCall`, after every argument has been evaluated in source order.
>
> Established by `TypedKernelValues` and `Translate`, kept by `InlineSimplify`, and checked by
> code generation.

## Steps

1. **Test first.** Add `test/elm/src/KernelCallOverAppliedTest.elm` with every row of the table.
   The two `Debug.todo` rows go in branches that never run.
   - Add two rows that pin saturated kernel calls with a function result, which must not change:
     `Array.get` on an `Array (Int -> Int)`, and `Array.foldl` with a function accumulator.
   - Add `-- BOXES: 0` and a `Debug.log` of an `Int`.
   - Record the expected output from stock Elm under node.
   - Confirm the test fails natively. Today it fails at compile time.
2. **Declared arity in the monomorphizer.**
   - Add `LssInfer.kernelDeclaredArity : ( Name, Name, Name ) -> Engine.S -> Maybe Int`, backed by
     an index built once with the engine's environment, beside `nodesById`
     (`Monomorphize.elm:3630`). It maps every kernel-alias node (the shape `kernelAliasOf`
     matches) to the flattened arity of its body's type, following `TAlias`.
   - The `Debug` arities live by name in `Compiler.IR.Kernel.Abi`, beside `selectsByResult`. A
     unit test checks them against elm/core's `Debug` aliases.
   - When a kernel's aliases disagree, the index records the conflict. Translate crashes only when
     it needs that kernel's arity, naming both aliases. This way one bad library does not stop
     every build. A validation test over the shipped packages, like `FactsValidation`, asserts that
     there is no conflict.
3. **Pre-mono passes hand Translate the call whole.**
   - `TypedDebugValues.flatten` turns `(Debug.log l) x more…` into the flat call
     `Debug.log l x more…` and no longer builds an inner call. Translate then splits it and keeps
     the order (step 4). This also removes the inner call's `freshenArrows` added in the
     uncommitted arrow-id fix (`commit.txt`).
   - `TypedKernelValues.kernelRef` makes a `Debug.todo` value at any spine of 1 or more into
     `\s -> Debug.todo s`, with the rest of the type as the lambda's result. REP_CLOSURE_003
     already says `Debug.todo` values are made lambdas.
4. **Translate cuts the type and splits the call.** Let `k` be the declared arity. The following
   applies in `translateKernelCall`, and in the `DevirtKernel` path for consistency.
   - **Cut the type.** When the flattened arity of the kernel's derived `MonoType` exceeds `k`,
     the type is cut after its `k`th parameter. What follows becomes a fresh `CEcoValue` variable,
     like the others `KernelAbi.remapEcoVarsFresh` makes. The ABI does not change. Only call sites
     are cut. A kernel used as a value is an alias body, whose type is the declared one, except
     for a suffix-selecting kernel whose type is read back (`keepsReadBack`). None of those has a
     bare type-variable result. `checkKernelValueAbi` is unaffected.
   - **Split the call.** A call with n > k arguments becomes the kernel call of the first k,
     applied to the rest by an outer `MonoCall` that has the original result type and
     `Mono.defaultCallInfo`. Global optimization makes the outer call a generic apply. The inner
     call's result type is computed as for any kernel call of k arguments (`callResultType`), from
     the reference's `Can` type with its first k arrows removed, aliases unwrapped.
   - **Keep the order.** Elm evaluates every argument before the call. Without care, the split
     would evaluate the outer arguments after the kernel ran, which moves a `Debug.log`,
     `Debug.todo` or `Crash.crash` across another logging expression (OPT_DEBUG_ORDER_001,
     policy D-3). So when an argument past `k` could log or crash, every argument that could
     (anything but a literal, a variable, a global or kernel reference, or a lambda) is first
     bound to a fresh local, in order.
5. **InlineSimplify does not over-apply a kernel.** `tryInlineCall` declines to inline a bare
   kernel reference when the call passes more arguments than the kernel type's flattened arity.
   The call stays a call of the alias's spec and runs as a generic apply, as it does with the
   inliner off. The merge and `forwardInChain` need no change once step 4 makes the count right.
6. **Code generation checks; it does not decide anything new.**
   - A kernel call with more arguments than its type's flattened arity crashes, naming MONO_037.
     The check sits in the generic kernel branch of `generateSaturatedCallPlain` (`Expr.elm:4167`)
     and in `generateFlattenedPartialApplication` (`:2611`), before arguments are paired with
     parameters.
   - The partial-or-saturated dispatch is unchanged, and so is `isDebugLogCall`. A kernel call with
     exactly its declared arity and a function result still goes through
     `generateFlattenedPartialApplication`, whose `papExtend` saturates it. That is correct
     today, as `Array.get` on an array of functions shows.
7. **Invariants and docs.**
   - Add MONO_037 (CrossPhase, enforced; sources `TypedKernelValues`, `Translate`,
     `InlineSimplify.tryInlineCall`, `Expr`).
   - Extend KERN_006: the MLIR signature is derived from the kernel's Elm-level parameter count,
     its declared arity (MONO_037). The C++ export may differ from it (`Facts.elm:184`).
   - Replace MONO_009, which is stale in both engines: a Debug kernel's type is its use's type,
     with any remaining type variables as fresh `CEcoValue` variables, cut per MONO_037.
   - Add one sentence on the rule to `design_docs/theory/closures-and-calls.md`, among its kernel
     items.
8. **Gates.**
   - Run the new test, then `TEST_FILTER=Debug`, `TEST_FILTER=Kernel` and `TEST_FILTER=Array` E2E,
     and elm-tests.
   - Run the full gate on the user's go. Compare the self-build MLIR with a pre-fix copy. It
     should differ only at over-applied kernel calls, `Debug.todo` values and flattened
     `Debug.log` calls; any other difference gets investigated.

## Out of scope

- **Dispatch by arity.** Code generation could decide partial against saturated from the kernel
  type's arity rather than the result type. It would then call a saturated function-result kernel
  directly instead of through a saturating `papExtend`, and `isDebugLogCall` would go. That
  changes every such call (`Array.get` on functions, `JsArray.foldl` with a function accumulator,
  `Hash.value` of a function, `System.Crash.crash` at a function type), so it needs its own tests.
  Follow-up.
- **Checking "= declared arity" under `mono.validate`.** This would need the arity index carried
  into `MonoGraph`; today the equality holds by construction. Follow-up.
- **`MonoOpt.MemberArity`.** It gives a kernel member the flattened arity (CGEN_094: "kernels by
  their flattened type"). That writes a wrong, advisory stage hint, `_stage_hint = 4` on the
  over-applied `String.foldl`, which costs speed, not correctness. Follow-up.
- **The inliner's own order.** `InlineSimplify.betaReduce` and `tryInlineCall` already evaluate an
  inlined body before an over-applied call's extra arguments, for any function. This plan does
  not make that worse. The same branch of `betaReduce` labels its inner `let`s with the outer
  call's result type. Both are separate.
- **`tryInlineCall`'s refusal** of a kernel reference whose call result is a function. Unchanged.
- **The `subst` engine** (`Monomorphize.Subst`) is not the production engine and is not changed.
  Step 6's check also fires under it, where today it would miscompile silently.
- **`mono.validate`'s pre-mono arrow check** fails every program under the solver engine. Separate.

## Adversarial review (2026-12-10)

An independent review checked the first draft against the code. Its accepted findings, each
confirmed here by probe or by reading the code, changed the plan as follows:
- **`Debug.todo` values.** These were missed. Two of them at different types crash the compiler;
  now site 1 and step 3.
- **Order.** Cutting the type alone would stop the merge in site 3 and print `fn` before `arg`
  (D-3). `flatten` now hands Translate a flat call.
- **Un-aliased kernels** had no declared arity; now defined, with the limitation stated.
- **Dispatch by arity** was not needed for correctness and changed more than claimed, so it moved
  to out of scope. With it went the dependence of `Debug.log`'s dispatch on the index.
- **Smaller corrections:** the scope and enforcement of MONO_037, the KERN_006 wording, the MONO_009
  text, the alias counts, where the check sits, the binding rule, and crashing on alias conflicts
  only when the arity is needed.

The review found no breakage of REP_ABI_001, REP_BOX, CGEN_038, MONO_029, MONO_032 or GOPT_015/016
from the cut. The cut-off tail is always a function, so it is `!eco.value` either way. Lambda sets
at Debug calls are poisoned at the call boundary.

## Implementation notes (2026-12-10)

- The alias-arity validation is `test/scripts/check-kernel-alias-arity.py`, run by the `check` and
  `full` targets: it reads the alias annotations in the repository's eco packages and the package
  cache (329 aliased kernels, no disagreement) and compares `Abi.debugArity` with elm/core.
- Temporaries for ordered arguments are `$ka<N>`, from a run-wide counter in the engine state
  (`kernelArgCounter`).
- `flatten` no longer builds an inner call, so the `freshenArrows` it took (the arrow-id fix) is
  gone with it; `TypedDebugValuesTest`'s flatten test now checks the flat call.
- Results: `KernelCallOverAppliedTest` passes (BOXES 0); E2E Debug 27/27, Kernel 44/44, Array 69/69;
  elm-tests 22,535 + 918, 0 failed; probes K3-K18 all match stock Elm.
- Full gate + heap-validate GREEN 2026-12-10 (user go): full (JIT 3,425), elm-tests 22,535 + 918,
  bootstrap, AOT 1,643, JS 351 (16 skipped), overrides 33, stress 115; validate check 3,426 and
  stress 115, with only the validator's 6 fault-injection lines. No before/after self-build MLIR
  diff was taken (no baseline was saved); bootstrap passing covers the self-build.

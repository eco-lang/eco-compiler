---
status: not-started
updated: 2026-12-03
---

# eco.span 06: Kernels used as values reach their span ops

**Outline.** Series: `plans/eco-span-*.md`. Depends on the plans that give kernels span intrinsics or
templates: plan 03 (JsArray), plan 04 (String), plan 05 (List). Runs after them, and covers every family at
once.

## Problem

The span work turns a **saturated** call of a kernel with known types into eco ops: an emitted sequence
(`ArraySpan`, `StringSpan`) or a callback op that `EcoSpanTemplate` expands into a loop. A kernel **used as a
value** gets none of it. `Expr.generateVarKernel` / `instanceClosureResult` compile it to an `eco.papCreate`
naming the C++ kernel symbol, so every call through that closure reaches the kernel. A partial application of
a kernel (`String.startsWith "#"`) is a pap over the kernel in the same way.

Where it matters:

- **String:** the `String` functions are kernels exposed to users directly (`String.length =
  Elm.Kernel.String.length`), and passing them as values is everyday Elm: `List.map String.length`,
  `List.map String.toUpper`, `List.filter (String.startsWith "#")`, `List.map (String.map f)`.
- **List** (plan 05): the same for the `List` kernels it converts.
- **Callbacks of templates:** a kernel passed as a template's callback (`Array.map String.length arr`) is a
  kernel member of the callback's lambda set, which AbiCloning cannot stamp, so the template runs its unknown
  tier (a closure apply per element) instead of a direct call.
- **Not Array, not Bytes:** `Elm.JsArray` is not exposed and elm/core's `Array.elm` calls its kernels
  saturated; the Bytes kernels sit behind the Elm code of `Bytes.Encode` / `Bytes.Decode` (Bytes' own gap is a
  decoder unknown at the call site, a different problem).

## Idea

Eta-expand such a kernel into a lambda whose body is the saturated call, so the intrinsic or template applies
inside it. `Monomorphize/ResolveAccessorValues.elm` is the precedent: it turns a record accessor used as a value
into a fresh closure `\record -> record.field` with its own `AnonymousLambda` id.

- **A whole kernel used as a value** becomes a reference to one synthesized global per kernel instance (kernel
  and argument/result types), e.g. `String.length$eta = \s -> Elm.Kernel.String.length s`. It captures nothing,
  so it is a static closure: no allocation per use, one function shared by every site.
- **An under-saturated kernel call** let-binds the arguments it was given (keeping evaluation order and
  sharing) and becomes a closure capturing them: `\s -> Elm.Kernel.String.startsWith p s`.
- **Only kernels that gain:** an allow-list derived from what code generation would turn into ops at those
  types (`IR.Kernel.Intrinsics.kernelIntrinsicOn`, the template kernels of `AbiCloning.templateKernel`, the
  span emitters). Any other kernel keeps the direct `papCreate`; a wrapper around a plain kernel call would only
  add a call.
- **Placement:** beside `ResolveAccessorValues`, during specialization, so the new lambdas get lambda-set
  members before LSS inference and before AbiCloning stamps template callbacks. A wrapper is then an ordinary
  lambda: a template given it as callback calls it directly, and LLVM can inline its body (an inline
  `span.length`, say) into the loop.

## Scope

**In:** the pass; the allow-list (one table, shared with the intrinsic and template selection so it cannot drift);
the synthesized global per kernel instance; partial applications; the census; tests and benchmarks across the
String, List and Array-callback cases.

**Out:** kernels with no span intrinsic or template; the Bytes decoder-specialization problem.

## Phases (outline)

1. **Census.** Count kernel-value and under-saturated kernel sites by kernel over the compiler's self-build, the
   benchmark corpus and the E2E corpus, so the allow-list is ordered by what occurs.
2. **The pass.** Synthesized globals for whole kernels, closures for partial applications, the allow-list,
   lambda ids and LSS members; `KernelSetFacts` and LSS's kernel-member handling see fewer kernel members.
3. **Template callbacks.** Check that AbiCloning stamps a wrapper as a callback (`CallbackLambda` or
   `CallbackSpec`) and that the template calls it directly; extend if not.
4. **Tests.** `CHECK-MLIR` cases: `List.map String.length xs` has no `Elm_Kernel_String_length` and the wrapper
   body holds `eco.span.length`; `Array.map String.length` stamped as a direct callee; a partial application
   whose argument holds `Debug.log`, evaluated once and in order, recorded from node; function equality and
   `Debug.toString` of a wrapped kernel unchanged.
5. **Measure.** Workloads such as `List.map String.length` and `List.filter (String.startsWith p)` over a word
   list, `Array.map String.length`; binary size beside wall time; keep per kernel family only without regression.
6. **Docs and invariants.** A row for the rewrite and its allow-list; `design_docs/span-fusion.md` (kernels as
   values); notes in plans 03–05 that their "not saturated" limitation is lifted here.

## Risks

- **Code size:** one small function per wrapped kernel instance.
- **Evaluation order** of a partial application's arguments: the let-binding must come before the closure.
- **LSS interaction:** kernel members become lambda members; the solver's licences (`KernelSetFacts`) and any
  place that special-cases kernel members must still agree.

## Done when

- No allow-listed kernel is reached through a `papCreate` of its symbol in the census corpora.
- A wrapper passed to a template is called directly.
- Benchmarks show no regression; the gates are green.

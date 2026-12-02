---
status: not-started
updated: 2026-12-02
---

# eco.span 01b: Int, Float and Char always unboxed in containers and callbacks

**Outline.** Series: `plans/eco-span-*.md`. Design: `design_docs/span-fusion.md` §3.7. Independent of
plan 01, so the two can proceed in parallel. Plans 02–04 depend on it.

## Goal

Make two representation guarantees hold everywhere, check them, and let the runtime rely on them. The
span templates of plans 02–04 assume both: they emit one loop body per element width, no conversion
body, and no boxing at the callback.

- **G1, canonical element kinds.** Every list cell (`Cons`), list backing slot (`ListBacking`, through
  a `ConsChunk`) and JsArray slot (`ElmArray`) that holds an Int, Float or Char has that primitive's
  slot kind (01, 10 or 11). A kind-00 slot of these objects never holds a boxed `ElmInt`, `ElmFloat` or
  `ElmChar`.
- **G2, canonical closure kinds.** For every closure value of Elm type `T1 -> … -> R`, at every stage,
  each parameter and the result have the kind of their Elm type: i64, f64 or i32 for Int, Float or
  Char, and boxed for everything else, Bool included (REP_ABI_001).

The rule behind G1 needs no static type. Under MONO_028 no type variable is ever erased while holding
an Int, so a boxed `ElmInt` only ever has the static type Int. A kind-00 slot holding a primitive-tagged
object is therefore always a violation, whatever the container's element type. This is the rule that
HEAP_046 already applies to JsArray (F5a, `validateArrayKind`).

## Current state

**Where boxed primitives come from.** Compiled code never creates one in a container or a closure:
- construction kinds follow SSA types (REP_BOUNDARY_002);
- list literals take each head's kind from the static layout (HEAP_046, `Expr.generateList`);
- compiled lambdas are specialized at their types.

The sources are all **polymorphic kernels**. They have one boxed implementation shared by every
instantiation, and their type variables cross the ABI as `!eco.value` (REP_ABI_001,
`Compiler.Monomorphize.KernelAbi`). The compiler boxes an Int to pass it as an `a`
(`Expr.boxToEcoValue`), and from there:

1. **A kernel stores the `a` into a container.**
   - The main container kernels already avoid it:
     - the suffix-selecting kernels (`Compiler.IR.Kernel.Abi.suffixSelectingKernels`): `List.cons`,
       `JsArray.push`/`unsafeSet`/`initialize…`, `List.map2`–`map5`;
     - the escape-point rewrap in Json (`rewrapEscapingResult`);
     - the list and `keyValuePairs` builders, which derive the kind from the tag.
   - **JsArray is already canonical and checked.** HEAP_046 F5a: `arrayKindOf`, `convertToKind` and
     `arrayPushConverted` in `HeapHelpers.hpp`; `validateArrayKind` and `eco_array_check_kind` under
     `ECO_HEAP_VALIDATE`.
   - **Lists have no equivalent check.** `alloc::cons(head, tail, bool head_is_boxed)`
     (`HeapHelpers.hpp:596`) stores whatever it is given; 23 kernel call sites pass a boxed head.
     `ListChainWriter` (`:962`) and `listFromUnboxables` (`:1206`) likewise. Nothing shows that every
     producer has been found.
2. **A polymorphic kernel is used as a function value.**
   - `instanceClosureResult` (`Expr.elm:951`) creates an `eco.papCreate` that names the C++ kernel
     directly.
   - Its parameter and result kinds are the kernel ABI's, boxed for each type variable. So
     `List.map (Debug.log "x") ints` passes a closure that takes and returns a boxed `a`.
   - The `suffixSelectingKernels` docstring describes this case: no callback can supply the element
     kind "when its own result is boxed, as a polymorphic-result kernel's is".

**Where the runtime tolerates them.** Readers and apply paths absorb both sources:
- **List head reads.** `eco_cons_head_i64`/`_f64`/`_char` (`RuntimeExports.cpp:4688–4735`) unbox a
  kind-00 head.
- **Closure apply.** `eco_apply_closure_eval` delivers a primitive from a closure that returned boxed
  (`deliverPrimitiveFromBoxed`, about `RuntimeExports.cpp:2434`). It also converts each argument from
  the caller's kind to the slot's kind (REP_CLOSURE_002).
- **`DirectCall`.** `DirectCall::box`/`unbox` (`elm-kernel-cpp/src/DirectCall.hpp:129–143`).
- **Mixed-kind spines.** `ListOps`' `SpineShape.uniform` (`ListOps.cpp:14–39`) treats a spine as
  possibly mixed-kind.
- **List heads in JsArray kernels.** The JsArray `_Int`/`_Float`/`_Char` variants of
  `initializeFromList` unbox a boxed list head (HEAP_046).

**What stays allowed.** HEAP_046 lets kernel-internal structures keep primitives boxed, for example a
Task payload or a decoder result inside Json. That stays allowed, and the conversions where such a value
meets a closure or escapes stay in the kernels: the argument conversion in `eco_apply_closure_eval` and
`DirectCall::unbox` of a boxed argument. This plan narrows the clause: a `Cons`, `ListBacking` or
`ElmArray` that can reach compiled code is never kernel-internal.

## Decisions

- **D1. The check needs no static type.** The G1 rule above, sound by MONO_028, is the same rule
  `validateArrayKind` already applies to arrays.
- **D2. Fix producers statically where possible.**
  - **Static kind:** a kernel that knows its element kind takes it from a suffix or a `kind` argument,
    as `kernelListMapN`'s `wantedKind` already does.
  - **Tag-derived kind:** a polymorphic kernel that stores an `a` it received boxed uses a new
    `alloc::consConverted`, modelled on `arrayPushConverted`. It reads the tag of a non-constant kind-00
    head and stores a primitive raw. This costs one header load per such store, so it is used only in
    polymorphic list kernels, never where the element is known to be boxed (strings, records).
  - Copying kernels (`sortBy`, `append`, `reverse`) keep each slot's kind and need no change.
- **D3. A polymorphic kernel used as a function value gets a typed adapter.** The adapter is needed
  when the kernel instance's ABI types differ from `monoTypeToAbi` of the reference's own type. Two
  candidates:
  - **(a) Eta-expansion in the front end (recommended).** A bare kernel reference becomes an ordinary
    lambda whose body is the saturated call. The existing call path does the boxing and unboxing, and
    LSS sees a single lambda, so template sites get the direct-call tier.
  - **(b) An MLIR adapter function generated by `instanceClosureResult`,** which the `papCreate` then
    names instead of the kernel.

  Decide in P3. The choice is whichever keeps `MemberArity`'s kernel-function-value case and the
  kernel facts simpler; record why. Either way:
  - **Only bare references are adapted.** A partial application such as `Debug.log "x"` then extends
    the adapter's closure as usual, so the supplied arguments are evaluated exactly when they are today.
  - **The box moves, it is not removed.** The adapter still allocates, so it is not GC-free. Only
    polymorphic kernels such as `Debug.*`, `Task.succeed` and `Json.Decode.succeed` need one.
- **D4. Assert before deleting.** Each tolerance path first becomes an abort under `ECO_HEAP_VALIDATE`.
  Only after a green heap-validate gate is it removed from release code.
- **D5. Kernel-internal conversions stay.** Only the conversions that G1 and G2 make dead are removed;
  P5 lists them. Argument conversion for kernels that hold boxed values stays.

## Phases

### P0. Expose as tests first

- **E2E tests**, with expected output recorded from node (`test/eco-elm-conformance`). Each case has
  Int, Float and Char variants, and the results are read by compiled code (`List.sum`, `x :: _`
  patterns, `Array.get`):
  - `Debug.log` as the callback of `List.map`, `Array.map`, `List.foldl` and `List.indexedMap`;
  - `List.map Task.succeed` and `List.map Json.Decode.succeed`, with their results run;
  - one case per polymorphic list producer that the P1 census finds.
- These probably pass today, because the runtime tolerates boxed primitives. They pin behaviour before
  P5 removes the tolerance.

### P1. Census

- **Store-point checks** (validate builds). Add `validateListKind` checks to `alloc::cons`'s kind-00
  path, `ListChainWriter`, `listFromUnboxables` and the `ListBacking` writers. Each abort names the
  caller, by `__builtin_return_address` as `eco_cons_site_tally` does.
- **Evacuation check** (validate builds). Check the kind-00 slots of every `Cons`, `ListBacking` and
  `ElmArray` the collector copies, using the existing validate blocks in `NurserySpace.cpp`. This
  catches producers that the store checks miss, compiled code included. Decide in P1 whether this
  check stays permanently or only runs for the census.
- **Front-end report.** List every kernel function value whose kernel ABI differs from its type's ABI,
  grouped by kernel. The report runs on a normal build, so it covers the E2E corpus and the
  self-compile. There is no validator self-compile (user rule).
- **Record the results in this plan**: the producers found and the kernels that need adapters.

### P2. List producers

- Fix each producer from P1 with a static kind or `consConverted` (D2).
- `ListBacking` writers take the backing's kind from its first element and convert every later one,
  as arrays do (`arrayKindOf`), so a backing is uniform by construction.

### P3. Typed adapters

- **Implement D3**, after deciding between (a) and (b).
- **A compile-time check.** Make it an error (`Utils.Crash`) for a kernel `papCreate` to have parameter
  or result ABI types that differ from its type's ABI. G2 then holds by construction.
- **A `CHECK-MLIR` test** pinning the adapter for `Debug.log` over Int.
- **Count LSS member sets before and after.** If the adapters are lambdas, kernel members become lambda
  members, and the `MapTemplate` census should show the change.

### P4. Validate gate with the tolerance asserted

Under `ECO_HEAP_VALIDATE`, each of these tolerance paths now aborts:
- the kind-00 branch of `eco_cons_head_i64`/`_f64`/`_char`;
- `eco_apply_closure_eval` reaching `deliverPrimitiveFromBoxed` on a saturating call, where a closure
  returned boxed while the caller wanted a primitive;
- the JsArray `initializeFromList` variants unboxing a boxed list head;
- `SpineShape.uniform` coming out false on a list whose first element is primitive. Decide this one
  from the P1 census: if mixed spines only come from non-canonical producers, assert it; otherwise
  leave it.

Run the heap-validate gate (`build-validate` unit tests, E2E and GC-pressure stress).

### P5. Remove the tolerance

- **Remove each path asserted in P4 from release code.** The validate abort stays as the check.
  `eco_cons_head_*` become plain loads.
- **Keep** argument conversion in `eco_apply_closure_eval` and `DirectCall` for kernel callers holding
  boxed values (D5).
- **Benchmarks:** `ListMap`, `ListFold`, `KernelCallbacks`, `DirectCallKernels`, `HotLambda`. Expect
  them to be flat.

### P6. Invariants and docs

- **Amend HEAP_046:**
  - extend it to every `Cons`, `ListBacking` and `ConsChunk`, not just cells handed to compiled code;
  - state the type-free rule (D1) and the checks (P1, P4);
  - narrow the kernel-internal clause (D5).
- **Add REP_CLOSURE_003:** a closure's stage kinds equal the ABI of its Elm type; the adapters; the
  compile-time check.
- **Amend REP_CLOSURE_002:** argument conversion remains only for kernel callers holding boxed values.
- **Update the docs:**
  - `design_docs/theory/value-representation.md` and `closures-and-calls.md`;
  - `design_docs/theory/compiler/lambda-set-specialization.md`, if the adapters change member sets;
  - `design_docs/span-fusion.md` §3.7, marked as implemented.

## Tests and gate

- **Tests:** the P0 tests, the `CHECK-MLIR` adapter test, and the validate-build checks.
- **Full gate** at the end, then the heap-validate gate once (user rule).

## Risks

- **Hidden producers in eco/system kernels** (ports, Json, Bytes decode loops, the platform). The
  evacuation check catches the ones that survive a collection, and the store checks catch the rest on
  the tested paths. Producers on untested paths stay possible. This is why release code keeps no
  silent fallback, only the validate abort.
- **The cost of `consConverted`:** one header load per kind-00 store in polymorphic list kernels.
  Measure it on the P5 benchmarks.
- **Eta-expansion changes LSS sets.** Kernel members become lambdas. This is mostly a gain, but member
  counts and compile time need checking in P3.
- **Kernel-internal boxed values that escape by a path not yet known.** The P4 asserts surface them.

## Done when

- G1 and G2 hold and are checked: by validate aborts at the stores, at evacuation and on the retired
  tolerance paths, and by the compile-time check on kernel `papCreate`s.
- The tolerance paths in P5 are gone from release code.
- HEAP_046, REP_CLOSURE_002 and the new REP_CLOSURE_003 are updated.
- The full gate and the heap-validate gate are green.

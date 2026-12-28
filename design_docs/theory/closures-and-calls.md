# Closures and calls

Every Elm function value is a closure on the heap, and the closure's header says everything needed to apply it: how many arguments its current stage takes, how many it already holds, how each slot is stored, how its result comes back, and where to find a static descriptor with one uniform entry point. The runtime can therefore apply any closure to any number of arguments without knowing where the closure came from, and this generic apply is the default for every call through a function value. The compiler groups each closure's parameters into stages and records on every call what it could prove about the callee. Where it proved the callee is one specific closure, the back end calls the closure's body directly. Where it proved how many arguments the closure still needs, the back end calls a runtime entry for that exact case. Where it proved nothing, the call goes to generic apply. A saturating call with a proven arity and a generic call both pass first through a fast edge that checks the header and falls back when the check fails. Every faster path is one the compiler may decline, because generic apply is always correct.

## Generic apply is always correct

Elm functions are curried, and Eco applies a closure one stage at a time. A stage is the group of parameters a closure takes in one application, and [global-optimization.md](compiler/global-optimization.md) defines and chooses the stages. Staging changes how many intermediate closures are built on the way to a result, never the result itself.

That fact makes one rule possible. Whatever a call site knows about its callee, the closure carries enough to be applied correctly. Generic apply reads the closure's header, computes how many arguments the current stage still needs, and handles too few, exactly enough and too many from that alone. Too many means saturating this stage and then applying whatever closure the stage returns to the remaining arguments, so the call site never needs to know how the callee is staged.

Because generic apply is always correct, every faster path is an addition, never a requirement. Global optimization can leave a call through a join, a function parameter or an unknown callee generic, and the cost is only speed. The faster paths come in two sorts, which fail in different ways:

- A proven path trusts a fact the compiler recorded and checks nothing at run time. A wrong fact is a silent miscompile.
- A guarded path reads the closure's header, compares it with what the call site knows, and takes generic apply on any mismatch. It cannot miscompile when its precondition fails.

A fact the compiler cannot prove belongs on a guarded path, or nowhere.

## The closure object

A closure is a heap object whose fixed part answers every question generic apply asks. After the ordinary heap header comes one packed word. It holds the number of arguments already applied to this stage, the stage's arity, the kind of the stage's result, and a two-bit kind for each of the first 20 slots, saying whether the slot holds a boxed value or a raw Int, Float or Char. The next word points to the evaluator descriptor. Captured and applied values follow, one 8-byte slot each. Kinds for slots beyond the first 20 live in extension words at the end of the object, so a stage can take up to 2047 parameters while the common case reads only the packed word.

The descriptor is static data. It holds the address of a generic entry that takes its arguments as an array, the stage arity, the result kind, and a table of further entries indexed by argument count. Both structs, trimmed, from `runtime/src/allocator/Heap.hpp`:

```cpp
struct EvaluatorDesc {
    EvalFunction   generic;      // +0   the __closure_wrapper_* address
    ...
    unsigned char  result_kind;  // +17  ParamKind of the wrapper's compiled return
    unsigned short stage_arity;  // +18  P (<= CLOSURE_MAX_ARITY)
    ...
    void*          sat[];        // +24  sat[0..stage_arity] if stage_arity <= SAT_MAX_ARITY, else empty; sat[0] unused
};
...
typedef struct {
    Header header;           // header.size = allocated value slots + K
    u64 n_values   : 11;     // Applied arity: args already captured for this stage (0..2047).
    u64 max_values : 11;     // Stage arity: total args this evaluator expects (0..2047).
    u64 result_kind: 2;      // ParamKind: real C-ABI return kind of `evaluator`
    ...
    u64 unboxed    : 40;     // inline 2-bit kinds for params 0..19
    const EvaluatorDesc* evaluator;   // static descriptor, NOT a heap pointer
    Unboxable values[];      // [0 .. header.size - K) values, then K ext kind words
} Closure;
```

Notice that the remaining arity is `max_values - n_values`, read from the header alone. `evaluator` points to static data, never to code and never into the heap, so the collector never traces it. The slot kinds and the result kind are written once, when the closure is allocated, and they describe every parameter of the stage, whether it is already captured or still to come.

Slot kinds cover every parameter so that the runtime can convert at the boundary. When a closure is extended or saturated, the runtime converts each added argument from the caller's kind to the slot's declared kind. A caller that knows nothing about the callee's representation, such as a C++ kernel passing boxed values or a generic site passing a raw Int, still produces exactly the encoding the body expects. The alternative, merging the caller's kinds into the closure's kinds, lets a boxed argument land in a slot declared raw, and that slot then holds a pointer the collector cannot see.

The result kind lives on the header, not at the call site, because a call site often cannot know it. A site derives a result kind from its static type, and for a staged closure that type describes the inner function rather than the real return. Kernel callers have no static type at all. Reading the result kind from the header lets every entry point call the evaluator with the right return type, and lets kernels apply closures that return raw Ints or Floats with no change on their side.

How boxed values and the pointer word look in general is the subject of [value-representation.md](value-representation.md). For closures, the rule to keep is that Bool is boxed in every slot and at every closure boundary. Only Int, Float and Char are stored raw.

## What the compiler emits

Global optimization regroups every closure's type so that its first stage is exactly the closure's own parameters, then records on every call through a function value one of three call kinds. With known segmentation, the callee's remaining arity and the arities of its later stages are known. With segmentation unknown, the callee's parameter representations are known but not its staging. With generic apply, nothing about the callee is trusted. Where lambda-set analysis proves the callee value is one specific closure instance, global optimization also stamps the call with that instance's fast entry and the layout of its captures, and for closure values a stamp takes precedence over the call kind. [global-optimization.md](compiler/global-optimization.md) explains how these facts are proved, and [lambda-set-specialization.md](compiler/lambda-set-specialization.md) how Eco knows which functions can reach a call.

For each closure with captures, MLIR generation emits one function, `name$cap`, whose parameters are the captures followed by the stage's parameters, all typed. Captures become ordinary typed parameters so that a proven call is a plain typed call that LLVM can inline. No generic clone that takes the closure itself is emitted. Closure creation names `$cap` as its function, and when it also carries a fast-evaluator attribute that attribute must name the same symbol, which the verifier checks. A closure with no captures produces a single function that plays the role of `$cap`.

The descriptor's generic entry is a wrapper the back end generates, `__closure_wrapper_typed_<$cap>`. It loads each slot of an argument array at its declared kind and calls `$cap`. Every closure's evaluator wraps `$cap`, with one wrapper per target and result kind, and these wrappers do all the dispatch between differently typed closures. Lambdas are typed end to end, so captured and applied Ints, Floats and Chars flow raw and there are no wrapper functions in MLIR. A uniform boxed calling convention with a generated partial-application wrapper per closure is the rejected alternative. The back-end wrapper remains only because the runtime's uniform entry takes an array.

Three dialect operations carry closures. `eco.papCreate` creates one: it names the target, the stage arity, the captures and their kinds, and the `$cap` when there are captures. `eco.papCreateGroup` creates a set of mutually recursive closures together. Every application of a function value is an `eco.papExtend`, and the front end never emits an indirect call; the dialect's indirect call exists only for hand-written MLIR. An application takes one of two forms:

- A typed application carries the remaining arity the compiler proved for the closure it applies. If the arguments it passes equal that number the call saturates the stage, and otherwise it builds a partial application. A stamped call also carries the fast entry and the capture layout.
- A generic application carries no arity, only its call kind. The two generic kinds differ only in the front end. A segmentation-unknown call boxes its arguments to the callee's known parameter representations. A generic-apply call passes Int, Float and Char raw and converts only Bool to its boxed constant, which allocates nothing.

A call with known stages is emitted as a sequence of applications, one batch of arguments per stage. Only the last batch carries the call's result kind, because every earlier stage returns a closure, and that closure is always boxed.

## Lowering a call

The lowering of `eco.papExtend` in `EcoToLLVMClosures.cpp` turns each kind of fact into a different call, and what it checks at run time follows from how much the compiler proved.

| What the compiler proved | What the call becomes | What is checked at run time |
|---|---|---|
| The callee is one instance, and the call saturates it (stamped) | Load the captures at the stamped types and call `$cap` directly | Nothing |
| The remaining arity, and the call saturates the stage | An argument array with a per-argument layout, passed to `eco_closure_call_saturated` (or its `_eval` form for a raw result), behind a fast edge | The fast edge's guards; the arity only in debug builds |
| The remaining arity, and the call does not saturate | `eco_pap_extend_l` | Only that the arguments do not overflow the stage |
| Only the parameter representations, or nothing | One typed 64-bit argument buffer and a layout, passed to `eco_apply_closure_eval` with the desired result kind, behind a fast edge | Everything, from the header |

The two generic kinds lower identically. The buffer's pointer slots are registered as a root range for the call for two reasons. Converting an argument to a slot's kind inside the runtime can box it, and boxing can collect. And on an over-saturated call the trailing arguments wait in the buffer while the first stage's evaluator runs, and that evaluator can allocate anything. The lowering adds no boxing: it passes raw values with a layout, and the runtime is the one place that boxes them. That keeps the IR free of allocations that exist only to box arguments, and a codegen test pins it.

Calls to `$cap`, from stamped sites, fast-edge entries and wrappers, get a second improvement in the back end. A prepass inlines small `$cap` bodies into their callers, and its timing is what correctness depends on. It runs before statepoint rewriting and then removes its inlining marks, because the pipelines after statepoint rewriting would otherwise inline bodies that by then hold statepoints, and that breaks how moved pointers are relocated. Inlining a body that can call the collector is sound only while the conversions between pointers and integers are kept from being folded until statepoint rewriting. With those barriers switched off, the prepass inlines only bodies that never call the collector.

The fast edge is the guarded path for calls the compiler could not stamp. A generic site knows how many arguments it passes but not how many captures the callee holds, so it cannot call `$cap`. It can call an entry whose signature depends only on what the site knows: the argument count N, the argument kinds and the result kind. Those are the `sat[]` entries in the descriptor, `__closure_sat_<target>_n<N>`, each of which loads the captures in place and calls the typed target with the arguments in registers. The lowering brackets each saturated or generic sequence with markers, and `expandSatMarkers` in `EcoBackend.cpp` turns each bracket into a branch. It reads the packed word and checks that the closure needs exactly N more arguments, that its stage arity is at most 20 so the packed word describes every slot, that its result kind matches the site's, and that the kinds of its remaining slots equal the site's argument kinds. It then checks that `sat[N]` is not null. If every check passes, the call goes to the entry with raw arguments in registers, and skips the argument array, its root range and the runtime's argument splicing. Any failure takes the unchanged generic sequence. The kinds check is what makes passing raw arguments sound.

The fast edge is safe whichever way it goes wrong. Which entries a function gets depends on the function alone: one for each N from 1 to 8 and up to its stage arity, less the captures it always has if it is a lambda (CGEN_122). Whether any site can use an entry is not asked, because the answer depends on the whole program, and an edit in one module would then change the closures of another. A missing entry leaves `sat[N]` null and the site takes the generic sequence, and a spare entry only wastes space. Most entries are never used; they cost about half a percent of a program's code. The branch is built at LLVM-IR level because an application can sit inside a single-block region of structured control flow, and closure lowering runs before that control flow becomes branches. Entries stop at stage arity 16, which avoids an LLVM code-selection failure on wide statepoint signatures. An entry whose return type is not the canonical type for its result kind is declined, because the branch's merge would receive a value of the wrong type.

The fast edge can also carry arms, guarded direct calls that the JIT adds when it lowers a hot unit again (CGEN_113). Tier-0 code that may tier records at each fast edge which descriptors reach it, in a small table of four descriptors and their counts (CGEN_112). When the unit tiers, each descriptor that took a clear share of the site's calls becomes an arm, at most two per site. After the fast edge's checks and before it loads `sat[N]`, an arm compares the closure's descriptor with its own and, on a match, calls that descriptor's `sat[N]` entry directly. The back end may then inline the entry and its target at that arm only, before statepoint rewriting, as the `$cap` prepass does. The arm needs no proof that its target is right: the indirect call it replaces would have loaded exactly that entry from that descriptor and called it with the same arguments, so a wrong or stale arm costs one compare and the closure goes on down the unchanged fast edge. Arms are never removed or re-tiered at run time. They are on by default in `eco-run` and exist only at JIT tier 1: tier-0 code and executables carry none. `ECO_RUN_TIER_PROFILE=off` turns off the profile and so the arms, and `ECO_SAT_ARMS=0` drops the arms alone. The compiler's lambda sets could have supplied arms too, but generic calls almost never go to small complete sets, so that source was not built.

Two generic applies in a row would normally be fused into one by `EcoPAPSimplify`, and a fused apply that passes more arguments than the closure's stage takes cannot take the fast edge, because its N is wrong for every closure. Global optimization therefore gives a generic call a stage hint, the first-stage arity all members of its callee's lambda set agree on, and code generation writes it as `_stage_hint` on the extend. By default a set keeps its member only when there is one (`mono.lss.maxSetSize` is 1), so a callee that can be one of several functions gets no hint: who else reaches a call would otherwise be a fact about the whole program. A call that passes more arguments than the hint is split there into an extend of the first h arguments and an extend of the rest on its result, and the fusion pattern does not fuse past a hint. All the arguments are evaluated before either extend, as before. The hint is used only to shape calls that are still guarded, so a wrong hint costs a runtime call, never correctness (CGEN_094). Hints stop at 8 arguments, the widest site the fast edge serves, since splitting a wider call would only add a runtime call.

Creating a closure is lowered in two ways. A closure with no captures and a stage arity of at most 20 is interned as one permanent object per wrapper, since a closure that is never mutated can be shared by every execution instead of allocated by each. Any other closure is allocated, by an inline nursery bump or by `eco_alloc_closure_k`. The lowering stores the packed word as one constant, the descriptor address, the captures and the extension words, then fills in captures of the closure itself.

Mutually recursive closures are allocated as one group, because each sibling needs the others' addresses as captures before they exist. The group is allocated in one region, and the captures between siblings are written once every address is known. This needs no write barrier, because the siblings are in the same generation and none of them is visible to the program yet.

## Applying a closure at run time

The runtime's generic apply, `eco_apply_closure_eval` in `RuntimeExports.cpp`, decides everything from the closure's own header. In pseudocode, leaving out rooting, statistics and the null case:

```
apply(closure, args[0..n), argKinds, desiredKind):
    remaining = closure.max_values - closure.n_values
    if n == 0:          return closure
    if n < remaining:   return pap_extend_l(closure, args, argKinds)   -- copies, converts to slot kinds
    if n == remaining:
        buf = closure.values[0..n_values) ++ convert(args, argKinds -> closure slot kinds)
        r   = closure.evaluator.generic(buf) cast by closure.result_kind
        return convert(r, closure.result_kind -> desiredKind)
    -- over-application
    next = closure_call_saturated(closure, args[0..remaining))        -- boxed result: a closure
    return apply(next, args[remaining..n), argKinds[remaining..n), desiredKind)
```

Notice that the over-application branch needs nothing from the caller about how `next` is staged. The saturated branch converts the arguments into the slots' declared kinds. It boxes a raw result where the caller asked for a boxed one, but never unboxes: every closure has the kinds of its Elm types (REP_CLOSURE_003), so a boxed result where the caller wants an Int, Float or Char is a defect and aborts.

Extension, `eco_pap_extend_l`, never mutates a closure. It allocates a fresh closure with room for the applied slots only, copies the existing captures and extension words, converts each added argument to its slot's kind, and shares the descriptor. Conversion can box, and boxing can collect, so it happens before the fresh closure is allocated, while only the old closure and the arguments need rooting. Because extension copies, a closure is never written after it is built: a zero-capture closure can be an interned singleton, and every closure stays valid as a published object, the rule the collector rests on.

An extended closure holds only the slots applied so far, because a partial application needs nothing more, and the collector traces exactly the first `n_values` slots of a closure, by their kinds. Scanning by count rather than by object size is also why the nursery's to-space needs no zeroing. How closures are traced is part of [garbage-collector.md](runtime/garbage-collector.md).

The other entries are thin layers over generic apply: shims for callers that pass only boxed arguments or want a boxed result, the saturated-only entries that typed lowering uses (in the table above), and the allocation entries. A C++ kernel or runtime routine applies a closure with each argument in its own kind and takes the result in the closure's own kind: through `DirectCall` for a closure called once per element, through `eco_apply_closure_eval` with a kind layout, or through `Elm::Platform::callClosureK` (`runtime/src/platform/ClosureCall.hpp`), which the platform uses for `init`, `update`, `subscriptions`, flags, every manager's taggers and custom streams. A runtime-built closure that receives a raw value is made with that parameter kind (`alloc::setClosureParamKind`), and one that returns a raw value with that result kind and an evaluator declared with the matching C return type (`kindedEvaluator`); `composeTaggers` builds `\x -> f (g x)` that way (PLAT_MSG_001). It boxes an argument only when the closure's slot is boxed, the closure's own ABI, and a result only for a caller whose contract is an HPointer (REP_BOX_001, plans/primitive-boxing-elimination.md; no program boxes one at all, REP_BOX_002). The boxed-only shim `eco_apply_closure` remains for callers whose values are all boxed. A kernel builds a closure around a raw C++ function with `eco_alloc_closure_fn`, which interns a descriptor for it, and never reads the closure layout itself ([elm-kernel.md](kernels/elm-kernel.md)). Keeping closure application in one runtime routine means the list, string and array kernels cannot drift apart in how they read kinds and build arguments.

## On the JVM

The JVM backend ([jvm-backend.md](backend/jvm-backend.md), contract `design_docs/jvm-backend/closures-and-calls.md`) keeps the same rule, generic apply is always correct, in the JVM's own terms. A closure is an instance of a class generated for its target, the shape `javac` gives a lambda: final, its captures in typed fields of an abstract class per capture layout, its methods forwarding to the target's static method (JVM_CLOSURE_001, JVM_CLOSURE_002). The header's questions are answered by the abstract base `eco.runtime.Closure`: `arity` is the stage's remaining arity and `resultKind` the stage's result kind, as in the packed word. In place of the descriptor's generic entry and `sat[]` table, the base declares virtual entries: boxed `call1` to `call4` and `sat`, and typed `call_<sig>` for every one- and two-argument signature (78), with up to 32 more per program on a generated subclass. Their base implementations are generic apply, boxing and converting by kind, so any closure answers any entry correctly and a generated class overrides only its own stage's entries (JVM_CLOSURE_003). A call site therefore needs no guard for arity or kinds: a mismatch falls into the base, which is the JVM's counterpart of the fast edge's fallback, decided by the virtual call itself.

The compiler's facts are used as natively. A call whose closure the lowering traces to its creation is a direct `invokestatic` of the target, and the closure is not built (JVM_CLOSURE_005). A stamp is read as what it proves: AbiCloning stamps the representative of a layout group, so a stamped site casts the closure to its capture-layout class, reads the captures by position and calls the stamped evaluator, as the native site reads the slots by position and calls the representative (JVM_CLOSURE_006). A partial application of a known target with a primitive involved is a typed class; every other one is a generic `Pap` that holds boxed values and forwards typed entries to its function (JVM_CLOSURE_004). Kernels call the entry of the kinds they hold and read `resultKind` where they need a result kind, the role `callClosureK` and `setClosureParamKind` play natively (JVM_CLOSURE_007).

Where the JVM still boxes, it is because a typed form does not exist there: a stage of more than eight parameters, an under-application through a typed entry (the generic `Pap` holds boxed values), and a kernel applying a callback of three or more arguments at once. These are the only causes the JVM's box census allows (JVM_TEST_005).

## What the design relies on

These are the facts the parts above assume of each other, and nothing at run time checks most of them:

- A typed application's remaining arity is the closure's true remaining arity. A saturated typed call checks it only in debug builds, and a partial one aborts only if it overflows the stage.
- A stamp names the instance the value really is. A stamped call reads no header.
- The packed word and the descriptor layout agree bit for bit across `Heap.hpp`, the packing helper, the fast-edge guard and the interning key. The guard reaches the `sat` table at a fixed offset of 24 bytes.
- Every closure has the kinds of its Elm type: an Int, Float or Char parameter or result is raw, everything else boxed (REP_CLOSURE_003). Compiled lambdas are specialized at their types, except where monomorphization erases a type variable, so the runtime still converts results. A polymorphic kernel used as a function value, whose one implementation takes its type variables boxed, is made a lambda around a saturated call before monomorphization (`Compiler.PreMono.TypedKernelValues`), unless its typed variants already fix its ABI; both monomorphization engines crash on a kernel value reference that would break the rule. A kernel call passes no more than the kernel's declared arity, the spine of its alias's annotation (MONO_037): when a use makes the kernel's result a function, as `Debug.log "f" String.reverse "abc"` does, monomorphization cuts the kernel's type after that arity and applies the returned function to the remaining arguments in an outer call, after every argument has been evaluated.
- Every compiled closure's stage arity equals its descriptor's stage arity. The empty `sat[]` above arity 20 depends on it, and validating builds assert it during extension.
- Each evaluator descriptor has one address in a program, so an arm's compare of descriptor addresses names exactly one `sat[]` entry. A duplicated descriptor would only make arms miss, never call the wrong entry, because the arm calls the entry of the descriptor it compared equal.
- The kinds the wrapper decodes match the kinds on the header, because both come from the same target signature. The kind derivation aborts rather than default to boxed.
- Code that fills value slots publishes `n_values` with no safepoint between setting the count and filling the slots, because the collector traces exactly that many. The generic field-store helpers must never be used on a closure.

## Examples of changes that fit the theory

- Widening the closure arity limit. The packed word and the descriptor grow, extension words carry the extra kinds, and every reader goes through the shared kind accessors. Each optimization declines the arities it cannot serve, such as the fast edge above 16 or 20 and interning above 20, and generic apply serves the rest.
- A further guarded fast path. The fast edge is the model: read the header, compare it with what the site knows, call a specialized entry on a match, and fall through to the unchanged generic sequence otherwise. A path built this way cannot miscompile when its precondition is missed.
- A further raw result path. The result kind is on the header, so a path that returns raw values can arrive in steps, first in the wrappers and then at saturated sites, without changing what any call means.
- A kernel that builds closures. It allocates through `eco_alloc_closure_fn` with its result kind, which interns a descriptor with an empty `sat[]`, and it applies closures through `eco_apply_closure`. No compiler change is needed.
- A further proven call shape. Global optimization adds a stamp or a call fact, MLIR generation emits a typed application with the matching attributes, and the lowering turns it into a direct call. Every site the proof does not cover keeps generic apply. The fast stamp for partial applications of a global has this shape.

## Examples of changes that would break the theory

- Mutating a closure when extending it, or writing a capture after allocation. That breaks interned zero-capture closures, the published-object rule and tracing by `n_values`. Allocate a fresh closure, as `eco_pap_extend_l` does.
- Emitting a remaining arity or a stamp from a type or a guess. Neither is checked at run time, so a wrong claim corrupts silently. Emit a generic application, or add a guarded fast edge.
- Deciding the result kind or the slot kinds at the call site. That breaks kernel callers and staged closures. Read them from the header, and convert at the runtime boundary.
- Boxing arguments in the IR before a generic apply. Pass raw values with a layout and let the runtime convert.
- Storing a raw function address in the evaluator slot. Every runtime path reads that slot as a descriptor. A closure around a bare function gets its own descriptor.
- Calling the evaluator slot as if it were a function taking the closure and its arguments. The slot holds a descriptor, so the call would jump into data. Route calls that need the whole closure through the descriptor's generic entry or a `sat[]` entry.
- Packing the closure word by hand or reading kind bits directly. Use `packClosureWord`, `closureSlotKind` and `ClosureKinds`, and change every reader of the layout together.
- Adding a `sat[]` entry whose return type is not the canonical type for its result kind. The fast edge's merge would receive a value of the wrong type. Keep declining that case.

## References

Related documents: [eco.md](../../THEORY.md) (parent), [global-optimization.md](compiler/global-optimization.md), [lambda-set-specialization.md](compiler/lambda-set-specialization.md), [mlir-generation.md](compiler/mlir-generation.md), [eco-dialect.md](backend/eco-dialect.md), [lowering-passes.md](backend/lowering-passes.md), [value-representation.md](value-representation.md), [kernels.md](kernels/kernels.md), [elm-kernel.md](kernels/elm-kernel.md), [garbage-collector.md](runtime/garbage-collector.md), [jvm-backend.md](backend/jvm-backend.md) (the JVM's closures).

Code:

- `runtime/src/allocator/Heap.hpp`: `Closure`, `EvaluatorDesc`, `EvalParamLayout`, `ClosureKinds` and the closure constants.
- `runtime/src/allocator/RuntimeExports.cpp`, section "Closure Operations": `eco_apply_closure_eval`, `invokeSaturatedTyped`, `spliceArgsForSaturatedCall`, `eco_pap_extend_l`, `eco_closure_call_saturated`, `eco_alloc_closure_k`, `eco_intern_closure0`, `eco_alloc_closure_group_l` and `ecoDescForKernelEvaluator`.
- `runtime/src/allocator/RuntimeExports.h`: the C entry points and their contracts.
- `runtime/src/codegen/Passes/EcoToLLVMClosures.cpp`: `getOrCreateWrapper`, `PapCreateOpLowering`, `PapExtendOpLowering` (`lowerGenericApply`, `lowerSegmentationUnknown` and the typed arms), `emitFastClosureCall`, `emitInlineClosureCall`, `getOrCreateEvalDesc`, `getOrCreateEvalDescForFunc` and `getOrCreateSatEntry`.
- `runtime/src/codegen/EcoBackend.cpp`: `expandSatMarkers` (with its arms), `runCapInlinePrepass` and `inlineArmCalls`.
- `runtime/src/codegen/EcoProfile.cpp` and `runtime/src/jit/EcoUnitProfile.cpp`: the site counters, the arm rule and `applyUnitFeedback`.
- `runtime/src/allocator/NurserySpace.cpp`: closure tracing at `Tag_Closure`.
- `compiler/src/Compiler/GenerateMlir/Functions.elm`: `generateClosureFuncWithClones` and `generateGenericCloneFunc`. `Lambdas.elm` does the same for nested lambdas.
- `compiler/src/Compiler/GenerateMlir/Expr.elm`: `generateCall`, `generateGenericApply`, `generateUnknownSegmentationCall`, `generateFastDispatchCall`, `applyByStages` and `generateClosure`.
- `runtime/src/codegen/dialect/Ops.td`: `eco.papCreate`, `eco.papCreateGroup`, `eco.papExtend` and `eco.project.closure`.

Invariants (`design_docs/invariants.csv`):

- GOPT_003, GOPT_016: staging preserves meaning; unprovable calls stay generic.
- CGEN_052: a typed application's remaining arity is proven. CGEN_080: a stamp takes precedence over the call kind for closure values. CGEN_057: a kernel in closure position gets a back-end wrapper.
- CGEN_059, CGEN_060: no boxing allocations in the IR for generic calls.
- CGEN_112, CGEN_113: the tier-0 target profile and the fast edge's arms at JIT tier 1 (on by default in `eco-run`).
- LSS_017, LSS_018, LSS_036: stamps only on provable single instances (AbiCloning's verbatim-copy license and fingerprint fence, `compiler/src/Compiler/MonoOpt/AbiCloning.elm`).
- RUNTIME_CLOSURE_004: over-application recurses through `eco_apply_closure_eval`.
- REP_CLOSURE_001, FORBID_CLOSURE_001: only Int, Float and Char are raw in closures; Bool is boxed. REP_CLOSURE_002: arguments are converted to declared slot kinds.
- HEAP_033: interned zero-capture closures. HEAP_034: closures are traced to `n_values`. HEAP_078: the 2047-parameter layout and every reader of it. HEAP_SNAPSHOT_001: published objects are never written.

Rows that disagree with the code (trust the code):

- CGEN_058 names `eco_apply_closure` and CGEN_059 names `eco_apply_closure_typed` as the generic lowering. Both generic kinds call `eco_apply_closure_eval`, as CGEN_060 says, and partial calls use `eco_pap_extend_l` with a layout.
- RUNTIME_CLOSURE_004 places the over-application chain in `eco_apply_closure`. It is in `eco_apply_closure_eval`.
- HEAP_033's main text gives a different packed-word layout. Its amendment and the code use HEAP_078's 11/11/2/40 layout.

Comments that disagree with the code:

- The comment above `expandSatMarkers`: "25 slots" where the guard uses 20.
- `Heap.hpp`'s `EvalParamLayout` comment: a capability bit on a closure flags field that does not exist.
- `RuntimeExports.h`: `eco_alloc_closure_k`'s evaluator parameter is documented as a function pointer though it is a descriptor.
- `generateGenericApply`'s doc comment in `Expr.elm`: says all arguments are boxed; only Bool is.

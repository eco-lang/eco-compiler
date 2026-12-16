# JVM backend: closures and calls

How Elm functions, function values and calls are represented on the JVM, the call-site forms the
lowering emits, the closure contract kernels rely on, kernel twins, and the research behind them.
Related: [README.md](README.md), [lowering.md](lowering.md) (symbol map, kernel binding),
[values-and-shapes.md](values-and-shapes.md) (boxing policy, box census),
[strings-bytes-lists.md](strings-bytes-lists.md) (templates), [kernels-and-platform.md](kernels-and-platform.md).
Native semantics: `design_docs/theory/closures-and-calls.md`, `eco_apply_closure_eval`.

Code: `runtime/jvm/src/eco/runtime/{Closure,Pap,ApplyArgs}.java`,
`runtime/src/codegen/jvm/EcoToJvmClosures.{h,cpp}` (classes, site plans),
`runtime/src/codegen/jvm/EcoToJvmCall.cpp` (calls, creations, sites),
`runtime/src/codegen/jvm/dialect/JvmPeephole.cpp` (twin selection), `runtime/jvm/tools/KernelTwins.java`.

## 1. Summary of the decisions

1. An Elm function is a public static method; a known callee is called with `invokestatic`.
2. A closure is an instance of a subclass of the abstract `eco.runtime.Closure` (JVM_CLOSURE_001):
   `Closure` ← `eco/program/Fn` ← `eco/program/fn/caps/Caps<RLE>` (one per capture layout) ← a final
   class per target; capture-free and wide target classes and typed PAP classes extend `Fn`; the
   generic `Pap` and kernel closures extend `Closure`. No `MethodHandle`, `invokedynamic` or
   reflection creates or applies a closure.
3. Application is through virtual entries, unguarded (boxed `call1..call4`, `sat`, typed
   `call_<sig>`), whose base implementations are generic apply, so any closure answers any entry
   (JVM_CLOSURE_003). Typed entries: the runtime set R (78) on `Closure`, at most 32 per program on `Fn`.
4. Captures are typed fields, self is `this`, capture-free closures are shared (JVM_CLOSURE_002);
   partial application keeps primitives raw where the target is known (JVM_CLOSURE_004).
5. Compiler proofs become direct calls (JVM_CLOSURE_005); a stamp proves the capture layout, not the
   class (JVM_CLOSURE_006).
6. Kernels call the typed entry of the kinds they hold (JVM_CLOSURE_007); kernel twins cancel a box
   or unbox across a kernel call (JVM_KERN_005).

## 2. Functions and direct calls

### 2.1 Functions become static methods

The symbol map gives every `func.func` its class (`eco/program/P0`, `P1`, ...), its method name (the
MLIR symbol, escaped) and a descriptor derived from its MLIR type alone (JVM_CGEN_001, JVM_REP_001):
Int `long`, Float `double`, Char `int` code point, `i1` `int`, everything else `Object`. Closure
classes, CAF fields and the main class resolve callees only through it ([lowering.md](lowering.md)).

### 2.2 Direct calls

`eco.call` always names its callee in compiler output: one `invokestatic`, after checking operand and
result types against the declaration (a mismatch is an error naming both signatures; native makes no
such check). An indirect `eco.call` (fixtures only) must have `remaining_arity` equal to its new
arguments and one result, and is lowered as a saturating `eco.papExtend` (§8).

### 2.3 Wide functions

A function whose parameters need more than 255 JVM slots (JVMS 4.3.3; `long`/`double` take two) takes
one `Object[]`: callers box every argument and the body unboxes at each use (JVM_CGEN_004). Its closure
class follows §6.8. A kernel over 255 slots is a lowering error.

### 2.4 Tail calls and loops

The JVM has no tail calls and compiler output needs none: tail recursion arrives as `scf.while`, a
backward branch, and `musttail` is never emitted. Fixture-only `eco.joinpoint`/`eco.jump` keep their
native meaning. Non-tail recursion, through closures included, uses the Java stack of the program's
large-stack thread (JVM_SCHED_001); over-application never deepens it per stage (§4.3).

### 2.5 Calls to kernels

A kernel binds by the kernel binding table to a public static Java method (JVM_KERN_001). A primitive
passed to an `Object` parameter is boxed, an `Object` result used raw unboxed, unless a twin cancels
the pair (§14). A closure argument is passed as `Object` and applied through the entries (§11).

## 3. What the compiler states at creation and call sites

The phase-4 call-site research (RC-callsites) catalogued what the eco MLIR proves at each closure op.
(Its note that the JVM profile turns the array/String templates and hash intrinsics off is out of
date; see [README.md](README.md).)

### 3.1 `eco.papCreate` and `eco.papCreateGroup`

`papCreate` states its target, `arity` (captures plus stage: the target's parameter count),
`num_captured`, capture `slot_kinds`, `_result_kind` and `self_capture_indices`, all proven. Targets are
`$cap` lambdas, capture-less lambdas, specializations used as values, or kernels. Uncaptured parameter
kinds are the target's own parameter types (FORBID_CLOSURE_002): the target's signature is the
closure's typed ABI. `papCreateGroup` (rare) adds `capture_counts` and `cross_edges`
`(producer, consumer, slot)` and needs two-phase construction on the JVM (§6.7).

### 3.2 The forms of `eco.papExtend`

| Form | Recognised by | Proven |
|---|---|---|
| stamped-sat | `remaining_arity == #args`, `_fast_evaluator` + `_capture_abi`, optional `_pap_prefix` | an evaluator valid for the capture layout (trusted, unchecked at run time) |
| typed-sat | `remaining_arity == #args`, no stamp | saturation, kinds |
| typed-partial(-flat) | `#args < remaining_arity` (flat: a global or kernel at its flattened arity) | under-application, kinds |
| `segmentation_unknown`, `generic_apply` | no `remaining_arity` | only the site's static kinds |

Stamped sites are the large majority. `remaining_arity` comes from the producer's own closure, never
from the type. `_stage_hint` is advisory (CGEN_094) and never read by the JVM lowering. Stamped ops
carry no `_result_kind`, so result kinds come from SSA types.

### 3.3 Arity, kinds, result and callee identity

Arity is proven at typed sites only; a use-site arrow grouping is not the closure's staging, and a
kernel closure's one stage is its flattened arity. Kinds: by REP_CLOSURE_003 a closure has its Elm
type's kinds at every stage, so when the stage takes exactly the site's N arguments, argument and
result kinds match the slots. Exceptions (erased type variables, never observed; kernel staging;
runtime-built closures; generic over-application) differ only in arity, which the base entries
handle. Callee identity: stamped sites name the code, nearly every typed-sat and typed-partial closure
traces to a `papCreate` in the same function, generic sites carry none.

### 3.4 `eco.project.closure`, `eco.call` and list templates

`eco.project.closure` reads a capture slot of a list template's callback so the template can pass the
captures to its `callee` (an AbiCloning stamp). `eco.call` always has a callee. A template without
`callee` applies its callback generically.

### 3.5 Lambda sets

Only stamps and `_stage_hint` survive to code generation. Multi-member sets are very rare at call
sites and a member is not a class (one member may have several instances), so defunctionalised
dispatch would buy almost nothing. Generic sites are mostly closures read out of data.

### 3.6 The kernel boundary

Kernel variant suffixes (`map_Int`) describe container elements, never callback kinds. Kernels in
closure position (`Bytes.read_*`, `Bytes.decodeFailure`, `VirtualDom.node`) are created at their
flattened arity; polymorphic kernels become lambdas (`TypedKernelValues`).

### 3.7 Proposed compiler additions, not adopted

RC proposed advisory attributes (`_sig_exact`, uncapped `_stage_hint`, `_stage_arities`,
`_lset_instances`, `_elm_stages`, `_callback_sigs`). None is implemented: the base-class design makes
unguarded typed calls correct without them, and kernels read `Closure.resultKind` instead (§11.2).

## 4. The base class `eco.runtime.Closure`

### 4.1 Members generated code may reference

| Member | Semantics |
|---|---|
| `arity`, `resultKind` (`public final I`) | stage arity ≥ 1; result kind 0 O, 1 J, 2 D, 3 C |
| `<init>(I)V`, `<init>(II)V` | arity (below 1 throws) and result kind (default boxed) |
| `call1`..`call4` | apply to N boxed arguments |
| `sat([Object)Object` | the stage with exactly `arity` boxed arguments; reads the array only; base: `call<arity>` up to 4, else `AbstractMethodError` |
| `call_<sig>` | apply to raw arguments (§5) |
| `sat_<x>_<y>`, `sat_<x1><x2>_<y>` | typed tails (§5.3) |
| `pap([Object)Closure` | under-application: `Pap.of(this, held)`; overridden only by `Pap` |
| `heldCount`, `heldValue(i)` | arguments held by partial application; base 0 |
| `resultJ/D/C(Object)` | unbox a boxed result with the defect check (§4.4) |
| `apply(Object, [Object)`, `concat` | generic apply of any count; array join for wide classes |
| `TYPED_ENTRIES` | R's signatures in declaration order |
| `toString`, `equals`, `hashCode` | final: `<function>`, identity |

### 4.2 Arity and result kind

Captures never count in `arity`. `resultKind` is the native header's result kind: generated and typed
PAP classes pass their target's, a `Pap` its function's, `Closure.compose(f, g)` f's when f takes one
argument, kernel closures what they state, else boxed.

### 4.3 Boxed entries and generic apply

```
call1(a)        r == 1: sat({a})                                   r > 1: pap({a})
call2(a,b)      r == 1: call1(a).call1(b)     r == 2: sat({a,b})   r > 2: pap(...)
call3(a,b,c)    r == 1: call1(a).call2(b,c)   r == 2: call2(a,b).call1(c)   r == 3: sat   r > 3: pap
call4(...)      r < 4: the stage, then the rest on its result      r == 4: sat   r > 4: pap
```

The saturating stage is the subclass's own `call<r>`, with no array. `Closure.apply(f, args)` loops
over stages: fewer arguments than `arity` build a `Pap` of a copy; otherwise the stage runs through
`call<arity>` or `sat` and the loop continues on the result, cast to `Closure`. This is
`eco_apply_closure_eval`, decided from the closure alone. Over-application nests at most N-1 calls in
`call<N>` and never recurses per stage.

**Rule for every concrete class**: override `call<N>` when the stage arity N ≤ 4, else `sat` (the
base pair calls each other, so overriding neither overflows the stack); a typed override and the
boxed entry of its arity give the same answer after conversion.

### 4.4 Result conversion and the canonical-kind defect

A caller wanting a raw result from a boxed entry uses `Closure.resultJ/D/C`, never `Rt.unboxInt`: a
value of another class throws `IllegalStateException("eco: canonical-kind defect (REP_CLOSURE_003)
...")`, native's `boxedPrimitiveResultDefect`. Bool is `Boolean.TRUE/FALSE` at every boundary.

### 4.5 Equality, printing, hashing

`Structural.equal` is true only for the identical closure (eco's divergence), `Printer` prints
`<function>`, `ValueHash` mixes the closure tag; all test `instanceof Closure`. A shared `INSTANCE` is
identical to itself, as a native interned closure is; identity across targets is never merged.

### 4.6 Stack depth

An entry is a few-byte forwarder: recursion through a closure costs one extra frame per level
interpreted and none compiled, close to direct recursion (phase 3's design was several times
shallower).

## 5. Typed entries

### 5.1 Signatures

Parameter letters, `_`, result letter: O `Object` (Bool always, REP_CLOSURE_001), J `long`, D
`double`, C `int`. `call_JO_D` is `(JLjava/lang/Object;)D`. All-O signatures have no typed entry:
`call<N>` is exact for them.

### 5.2 The runtime set R

Every one-argument (15) and two-argument (63) signature but the all-O ones, 78, declared on `Closure`
(`runtimeSet()` in EcoToJvmClosures.cpp lists the same). It grew by need: the one-argument callbacks
of `map`/`sortBy`/taggers/`String.map`; the fold shape `xy_y` and indexed shape `Jx_y` for every
element and accumulator kind; `OJ_O` for the `Bytes` decoders; the rest of `Ox_y` so a `Pap` holding
one value can forward every one-argument entry; the rest of `xy_O` for the platform's `update`; then
the remainder, so that R is simply "every signature of one or two arguments". Each base body boxes,
calls the boxed entry and converts; a two-argument entry on a one-argument stage applies the stages
one at a time through their typed entries, and an O-result entry that under-applies builds a `Pap`.
Cost: one vtable slot per entry per loaded closure class.

### 5.3 Typed tails

`sat_<x>_<y>` and `sat_<x1><x2>_<y>` (78) take the leading arguments boxed in an array and the last
one or two raw. Base: box (through `wideJ/D/C` above eight parameters), concatenate, `sat`, convert.
Every generated class of stage ≥ 3 overrides its own two; a `Pap` uses them (§7.1).

### 5.4 The program set P and `eco/program/Fn`

At most 32 signatures (`MaxProgramEntries`) of 2 to 8 arguments (`MaxProgramEntryArity`), with a J,
D or C letter, not in R, called through the entry choice by some site of the module; ranked by that
site count, ties by text: a function of the module. `eco/program/Fn` (abstract, always emitted) has
`<init>(II)V` and per S in P an instance `call_S` and a static `boxed_S` (receiver first, the guarded
site's slow path). Their default for N ≤ 4 applies a shorter stage k through `<k letters>_O` and the
rest on its result, else boxes into `call<N>`; for 5 to 8, `Closure.apply`. A class whose stage has
signature S overrides `call_S`. P is guarded because runtime and kernel closures are not program
classes.

## 6. Generated closure classes

### 6.1 Name and key

One class per key (target, `num_captured`, self slots, sibling slots), named `eco/program/fn/<escaped
symbol>`; a target's later keys get `~v1`, `~v2`. Names over 200 bytes are cut to 180 plus
`~n<symbol index>` (injective: escaped names never contain `~` then a lower-case letter). A kernel
target keeps its symbol (`eco/program/fn/Elm_Kernel_Bytes_read_u32`).

### 6.2 Capture-layout classes

**Why.** A stamp names the representative of an AbiCloning layout group (LSS_017, LSS_018, LSS_036):
members share capture types and code, and natively the site reads captures by position. The closure
arriving may be another member, of another class. The first implementation cast to the target's class
and failed with `ClassCastException` (one lambda's instance reaching a site stamped with another).
So the layout, not the class, is proven (JVM_CLOSURE_006).

`eco/program/fn/caps/Caps<RLE>` (letters O J D C, Z for `i1`), abstract, extends `Fn`, one per distinct
layout of non-wide targets with captures. Fields `c<i>` at their JVM types, `public final` except where
some member has a self or sibling slot (written after construction). Constructor
`protected (II<slots>)V`: arity and result kind to `Fn`, then the fields.

### 6.3 The target class

Final, superclass its layout class (`Fn` without captures or when wide); no interfaces, debug
attributes, capture fields of its own (but a wide class's `cs`) or `equals`/`hashCode`/`toString`. Its constructor takes the captures that are
neither self nor sibling slots, passes stage arity, result kind and every slot (`null` for self and
sibling) to the layout constructor, then stores `this` into self slots.

### 6.4 Shared instance

No captures, no self index, stage arity ≤ 20 (`MaxSharedArity`), not wide: `public static final
INSTANCE` set in `<clinit>`, and creation is `getstatic`, as native interning (HEAP_033).

### 6.5 Methods

"Captures" = `aload_0` at a self slot, else `getfield c<i>`. With target `T`, `n` captures, stage `m`:

| Method | When | Body |
|---|---|---|
| `call<m>` | m ≤ 4 | captures; arguments unboxed by `T`'s kinds (`Rt.unbox*`); `invokestatic T`; result boxed |
| `call_<sig>` | m ≤ 4, sig in R ∪ P, not all O | captures; raw arguments (`i1` unboxed from O); `invokestatic T`; `i1` result boxed |
| `sat` | m > 4 | captures; arguments from the array, unboxed; call; box |
| `call_<sig>` | 5 ≤ m ≤ 8, sig in P | as the typed entry |
| typed tails | m ≥ 3, tail letters not all O | leading arguments from the array, last one or two raw |

Everything else reaches the base.

### 6.6 Self capture

A self slot holds `this` in the layout field, so another group member reading by position finds the
closure; the class's own forwarders pass `aload_0`. No `INSTANCE`; never elided.

### 6.7 Groups

Each `papCreateGroup` sibling has its own class with non-final sibling fields. The lowering allocates
every sibling, then writes each cross edge (`checkcast Caps; putfield c<slot>`). Write-before-publish:
no sibling is stored, passed or returned before the last write; later publication to another thread
goes through the event loop's synchronised hand-off. These and self slots are the only writes after a
constructor. A wide sibling is an error.

### 6.8 Wide targets

Over 255 parameter slots: captures boxed in one field `cs` (`Object[]`, self slots written after
allocation); only `sat` is overridden, passing `concat(cs, args)` to the target. No `INSTANCE`,
typed entry or typed PAP; every entry reaches `sat` through the base.

### 6.9 Kernel targets

A kernel in closure position is a target like any other: no captures, its flattened arity and the
declaration's kinds, forwarding to the kernel method; its typed entry is the flattened signature
(`OOJ_O`). Applying it one Elm argument at a time goes through the base entries and `Pap`.

## 7. Partial application

### 7.1 The generic `Pap`

`final class Pap { Closure fn; Object[] held; }`: arity `fn.arity - held.length`, result kind fn's,
`fn` never a `Pap` (flattened), `held` boxed and never written; built only by the base `pap`.
Saturating `call<k>` calls `fn.call<held+k>` up to four, else `fn.sat`. Its typed entries that
saturate it forward with nothing boxed when `fn` overrides the callee: one held value and one argument
to `fn.call_<h><x>_<y>`; more held values to `fn.sat_<x>_<y>`; two arguments to `fn.sat_<x1><x2>_<y>`.
A boxed value is passed as the kind its class names (`Long` J, `Double` D, `ElmChar` C): sound since
an Int never flows through an erased parameter (MONO_028) and kinds are canonical. A typed entry that
under-applies boxes each raw argument once (`holdJ/D/C`, census U1).

### 7.2 Typed PAP classes

`<K>~p<k>` (K neither wide nor a group sibling), final, extends `Fn`: typed fields for all `n + k`
flat slots (a self slot as `Object` holding the original closure), the remaining stage's entries as in
§6.5, `heldCount` = k, `heldValue` boxing a held field. Built at a typed-partial site traced (§8.1) to
one `papCreate` of K when a held argument, remaining parameter or the result is J, D or C (a
primitive remaining parameter or result would box on every call through a `Pap`). Classes exist only
for pairs some site builds; every other under-application builds a `Pap` through the base.

## 8. Call sites

### 8.1 Tracing a closure to its creation

Through definitions only: a `papCreate` result, or typed partial `papExtend`s of it, never a block
argument, so every value named dominates the site (`traceDef`).

### 8.2 The entry choice

Signature S from the site's SSA kinds (`i1` arguments boxed with `Rt.boxBool`, an `i1` result
converted with `Rt.unboxBool`):

| Case | Emit |
|---|---|
| N > 4 and S not in P, or N = 0 | boxed `Object[]`, `Closure.apply`, `resultJ/D/C` |
| S all O | `checkcast Closure; invokevirtual call<N>` |
| S in R | `checkcast Closure`, raw arguments, `invokevirtual call_S` |
| S in P | `instanceof Fn` ? `Fn.call_S` : `invokestatic Fn.boxed_S` |
| otherwise | boxed arguments, `call<N>`, `resultJ/D/C` |

### 8.3 Site forms

`ClosurePlan::planSite`, in this order:

| Form | When | Emit |
|---|---|---|
| DirectOver | traced, more arguments than the target's remaining stage, not wide | `invokestatic` target with its share, then the entry choice on the result |
| Direct | typed saturating (or indirect `eco.call`), traced | `invokestatic` target with captures, held and site arguments; no closure read |
| StampedBare | stamped, no captures | `invokestatic _fast_evaluator` |
| Stamped | stamped, no `_pap_prefix`, a class has the layout | `checkcast Caps<layout>`, every `getfield c<i>`, `invokestatic`, unguarded |
| StampedPap | `_pap_prefix` k and `K~p<k>` exists | `instanceof K~p<k>` → fields and `invokestatic`; else the entry choice |
| TypedPap | typed partial, traced, qualifying | `new K~p<k>` |
| Entry | all else, generic forms included | the entry choice |

A stamped layout with no class (dead code) or a wide evaluator takes the entry choice. A list template
with a known callee is an inline loop of `invokestatic` (JVM_LIST_002). Direct calls change no
observable order: creating a closure has no effect.

### 8.4 Over-application

The compiler emits a call spanning stages as a chain of ops (one per stage, or a stamped first stage
plus a generic rest), each lowered by its own row; over-application inside a generic op is resolved by
the base entries or `Closure.apply` at run time; a traced one is `DirectOver`.

### 8.5 Where calls still box

Only where no typed form exists, each an allow-listed census cause (JVM_TEST_005,
[values-and-shapes.md](values-and-shapes.md)): wide functions' arguments (W1); stages over 8
parameters, or 5 to 8 outside P (W3); raw arguments held by a `Pap` (U1); kernel callbacks of three or
more arguments (K3). Also a site signature in neither R nor P boxes into `call<N>`, a kernel `Object`
parameter without a twin is boxed, and Bool is always boxed.

## 9. Creation

| Case | Emit |
|---|---|
| no use reads it (direct template callbacks, traced Direct/DirectOver/TypedPap sites or projections, elided partial applications) and no self index | nothing (an elidable typed partial application likewise) |
| shared instance | `getstatic K.INSTANCE` |
| otherwise | `new K` with the non-self captures at their kinds |
| wide | `new K` with an `Object[]` of boxed captures, then self slots into `cs` |
| `papCreateGroup` | §6.7 |

## 10. `eco.project.closure`

`ClosurePlan::planProject`: **Traced** to the creation, the slot's SSA value, no read. **Lambda**
(the template's callee has a class with that many captures, or is a `$cap`): `checkcast
Caps<layout>; getfield c<index>` (wide: `cs[index]`). **Held** (a capture-free global partially
applied): an `instanceof` test and field read per typed PAP class of the callee, then
`Closure.heldValue(index)` and `resultJ/D/C`, right for any generic `Pap` because the callee has no
captures.

## 11. Kernels and closures

### 11.1 Creating closures in kernels

Kernels subclass `Closure.Of1..Of4` (optionally with a result kind), and override a typed entry when
they take or return raw values (native `setClosureParamKind`/`kindedEvaluator`). `Closure.compose` is
`\x -> f (g x)` (native `composeTaggers`); `KSlot.compose` is the platform's tagger composition that
runs each step in its own kinds. `ofFn1..3` remain for tests.

### 11.2 Calling closures from kernels

A kernel casts its callback to `Closure` once and calls the entry of the kinds it holds: `String.map`
`call_C_C`, Char predicates `call_C_O`, folds by element kind and accumulator class (a `Long`
accumulator carried raw, boxed once at the end), JsArray callbacks by array kind, `Bytes.decode`
`call_OJ_O`. Where it lacks the result kind (taggers, `sortBy` keys, `map`) it reads
`Closure.resultKind` when the stage takes exactly its arguments and calls
`call_<args>_<resultKind>`; every one-argument signature is in R. No choice can be wrong, and nothing
inspects a closure's class or fields. `CallbackKindsTest` checks each kernel with matching,
mismatched and boxed-only callbacks.

### 11.3 Callbacks of three or more arguments

Beyond R's two arguments (`Json.map3..8`, `mapN` stages of three or more) a kernel passes one
`Object[]`, boxing primitives only through `ApplyArgs.boxJ/D/C` (census K3). The recorded removal
route is typed entries of three or more arguments.

## 12. History: the phase 1-3 design and its removal

Phases 1-3 had one closure class: `Closure.create(MethodHandle, arity, captures)` built a
`HandleClosure` over a generated `~entry(Object[])Object` stub, `patchSelf` wired self and sibling
captures, `eco.project.closure` read `Closure.applied`, application used static `apply1..4`, `~clo`
methods interned capture-free closures, and kernels in closure position had a `<pkg>K` entry class.
Phase 4 deleted all of these. The only `MethodHandle`s generated code still makes are `Main`'s handle
to `@main` and the shape registrations. `test/jvm/selftest/runtime/ClosureTest.java` now tests generic apply
over classes shaped as generated ones.

## 13. Why this design: research on JVM closures

The phase-4 closure research (RA-jvm-closures) asked how Eco should use what the JVM provides. Answer: emit, ahead of
time, the class `javac` lambdas become at run time, and dispatch through an abstract base class.

### 13.1 What javac and LambdaMetafactory produce

`javac` moves a lambda body into a private static method (captures first) and emits an
`invokedynamic` to `LambdaMetafactory`, which spins a hidden final class: captures as final typed
fields, one method forwarding to the static method, one shared instance when nothing is captured.
Java has no generic apply, partial application or currying, and primitive specialisation only through
specialised interfaces. Records are wrong for functions: structural `equals`/`toString`.

### 13.2 What HotSpot optimises and what defeats it

Receiver-type profiles inline mono- and bimorphic virtual calls; megamorphic sites use vtable or
(slower) itable stubs and inline nothing. Profiles belong to the bytecode, so dispatch inside a shared
helper (a kernel, a generic apply) is megamorphic in any real program: typed dispatch must be at the
site in generated code, or the kernel expanded there (list templates). Escape analysis removes a
closure created and applied at once when it is a plain class. A `MethodHandle` folds only as a JIT
constant; a handle in a field goes through LambdaForm code shared by every handle of its form, never
inlined: phase 3's cost, plus its argument array and boxes.

### 13.3 The lowerings compared

| | Closure as | Finding |
|---|---|---|
| L0 | phase-3 handle + argument array | slow, allocates per call, shallow recursion |
| L1 | AOT class implementing typed interfaces | fast monomorphic; guard plus itable; slow default-method fallbacks |
| L1s | L1 plus typed PAP classes | helps under-application |
| L2 | `invokedynamic` lambdas | L1's steady state; worst start-up; no base class, no self/group capture without a cell; non-deterministic names |
| L3 | bound `MethodHandle`s | worst once many handles exist |
| L4 | AOT class extending a base with virtual entries | best or equal everywhere; no guard; base gives every fallback |
| L5 | defunctionalised by lambda set | needs sets the compiler does not export |
| L6 | class per shape with a `tableswitch` | fewest classes, never inlines the target; a size fallback |

Under-application is where a class per target helps least; typed PAPs and virtual boxed entries
recover most of it. Boxed `Boolean` results cost nothing measurable against raw `boolean`, so Bool
stays boxed.

### 13.4 Start-up and size

Classes load lazily, so a class per target costs per target created. An `invokedynamic` site costs
more at start-up and gains nothing later: start-up, determinism and the missing base class and
self/group capture decided against it (adding it to the class writer would have been contained).
AppCDS or a JDK AOT cache makes AOT classes cheap to load; neither is shipped yet. Classes are kept
small (no debug attributes, short names, inherited bridges) to limit jar growth.

### 13.5 Eco's constraints per lowering

L4 meets them all: generic apply for any closure and count, identity equality and `<function>`
printing, self capture and groups, arity up to 2,047 and the 255-slot limit, interned zero-capture
closures, determinism with nothing spun, cheap typed kernel calls, no new class-file features, and
stack depth near direct calls.

### 13.6 Changes from RA's recommended design

1. P's entries are guarded (runtime and kernel closures can reach any site); R's are not.
2. `arity` is a field, not a virtual method.
3. `sat` is concrete in the base, so small classes need only `call<N>` and one typed entry.
4. R is every one- and two-argument signature, not a small sketch.
5. Typed PAPs are built at the site, not by an overridden `pap()`; a primitive remaining parameter or
   result qualifies.
6. `heldCount`/`heldValue` serve `eco.project.closure` on partial applications.
7. Kernel helpers are `Of1..Of4`; `Fn1..Fn3` remain for `ofFn*`.
8. Added in implementation: capture-layout classes (§6.2) and `resultKind` (§11.2).

### 13.7 Validation

RA's harness re-run on the implemented runtime confirmed it: no argument arrays or boxes at closure
calls, known closures inlined, megamorphic sites only slightly dearer, and one-at-a-time
under-application through generic `Pap`s still the slowest pattern. `ClosureClassesTest` calls every
entry on every kind of closure (`test/jvm/selftest/eco/program/fn/support/`) with mismatched arities and kinds.

## 14. Kernel twins

### 14.1 Purpose

Where generated code boxes a primitive only for a kernel's `Object` parameter, or unboxes an `Object`
result only to use it raw, a kernel may offer a twin with those positions primitive; `jvm-peephole`
retargets the call (JVM_KERN_005, JVM_DIALECT_006). Box/unbox cancellation, not a second convention.

### 14.2 Naming

The twin of public static kernel method `m` is `m$<P>_<R>` in the same class, one letter per
parameter and result, describing the whole twin descriptor: `String.foldl(OOO)O` →
`foldl$OJO_J(Ljava/lang/Object;JLjava/lang/Object;)J`. `$` occurs in no public kernel name, so twins
cannot collide with variant suffixes or the reserved-word escape; the lowering builds names
mechanically; the letters match the closure entries. Rules (checked by the generator): one public
static original of that arity in the class; each differing position O in the original, J/D/C in the
twin; at least one differs.

### 14.3 Semantics

One implementation (one delegates to the other). For every input whose changed positions hold boxes
of the twin's kinds, the twin returns the original's result unboxed with the same effects and
exceptions in the same order. Selection only ever asks a twin about such inputs, so it needs no check.

### 14.4 The table

`KernelTwins.java` (ClassFile API, run by the pinned JDK) scans `eco/kernel/` classes and writes a
sorted, deterministic TSV (`# eco kernel twins v1: owner name descriptor twin_name twin_descriptor`),
exiting 1 with nothing written on a malformed twin.

### 14.5 Selection

At `invokestatic O.m D` with rows: argument i is cancellable to K when made by `Rt.boxInt/boxFloat/
boxChar` of K (a box with other uses stays for them: boxes have no observable identity); the result
is cancellable when its only use is `Rt.unbox*` or `Closure.result*` of K. Among rows whose changed
positions are all cancellable, the most changed positions win, ties by twin name; boxes and unbox go.

### 14.6 Chains

An argument is also cancellable when it is the single-use result of another kernel call with a twin
returning K, to depth 4: `Array.foldl`'s inner `JsArray.foldl` feeds the outer accumulator, both
become `foldl$OJO_J` with the value raw between them.

### 14.7 The Debug.log rule

A two-operand `eco.dbg` of an `!eco.value` whose type id names the Primitive Int, Float or Char is
lowered as an unbox and `Rt.dbg2J/D/C`. The unbox becomes the kernel result's only use, so its result
twin is chosen (`FNV.value$O_J`, `String.foldl$OJO_J`). Sound: the type id is the value's own type and
kinds are canonical.

### 14.8 The twins

| Owner | Originals | Twins |
|---|---|---|
| `eco/kernel/elm/String`, `eco/kernel/elm/JsArray` | `foldl(OOO)O`, `foldr(OOO)O` | `$OJO_J`, `$ODO_D`, `$OCO_C` |
| `eco/kernel/elm/JsArray` | `unsafeGet_Int(JO)O` | `$JO_J`, `$JO_D`, `$JO_C` |
| `eco/kernel/system/FNV` | `hash(O)J` | `$J_J`, `$D_J`, `$C_J` |
| `eco/kernel/system/FNV` | `value(O)O` | `$O_J`, `$O_D`, `$O_C` |

21 in all. A fold twin with a primitive accumulator calls the callback's typed fold entry (in R).

### 14.9 How the table reaches the lowering

The `jvm-runtime` rule puts the table in the runtime jar as `META-INF/eco/kernel-twins.tsv` (copy:
`build/jvm/kernel-twins.tsv`) with fixed timestamps. `eco-jvmc` reads `--kernel-twins F` (TSV, jar, or
`none`), else the `--bundle-runtime` jar's table, so a program is lowered with the twins of the
runtime it ships; a malformed table is an error naming the line. `run-jvm-e2e.js` stamps the table's
hash into each jar (`--no-kernel-twins` lowers without); `jvm-check-kernel-abi.sh` checks every row;
`KernelTwinsTest` compares every twin with its original.

## 15. Tests and invariants

Invariants: JVM_CLOSURE_001 to 007, JVM_KERN_005, JVM_CGEN_001, JVM_CGEN_004, JVM_REP_001,
JVM_DIALECT_006, JVM_LIST_002, JVM_TEST_005; native REP_CLOSURE_001/003, HEAP_033, MONO_028,
LSS_017/018/036, CGEN_094. Self-tests: `test/jvm/selftest/eco/runtime/ClosureClassesTest.java`,
`test/jvm/selftest/runtime/ClosureTest.java`, `test/jvm/selftest/kernel/CallbackKindsTest.java`,
`test/jvm/selftest/kernel/KernelTwinsTest.java`. Lowering fixtures: `test/jvm/lowering/closure-sites.mlir`
(every site form and creation of §8-§9, run), `closures.mlir`, `closure-layout-stamp.mlir`,
`wide-stages.mlir`, `kernel-twins.mlir` (with and without twins, same output); dialect fixtures
`test/jvm/dialect/closure-sites.mlir`, `kernel-twins.mlir`.

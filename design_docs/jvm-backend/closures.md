# JVM closures: the runtime contract

Status: contract for sub-plan 03 (plans/jvm-phase4-03-closure-lowering.md), written by sub-plan 02
(plans/jvm-phase4-02-closure-runtime.md), 2026-12-13; revised by sub-plan 03 (capture-layout classes, §4.2;
traced sites, §5.2, §6, §7). The runtime half (§2, §5, §10, §11) is
implemented in `jvm/runtime/src/eco/runtime/{Closure,Pap}.java`; every kernel is on it. The generated
half (§3.2, §4-§8) is `runtime/src/codegen/jvm/EcoToJvmClosures.{h,cpp}` and `EcoToJvmCall.cpp`; the
transitional members of §12 are deleted.
Decisions: master plan G1–G8, G13 (plans/jvm-phase4-00-master.md). Research:
research4/RA-jvm-closures.md (the "L4" design this implements), RC-callsites.md (what the compiler
proves at each site), RB-boxing.md §4d (the kernels' callback kinds). Semantics: the native design,
design_docs/theory/closures-and-calls.md, and `eco_apply_closure_eval` (RuntimeExports.cpp,
"Closure Operations").

This file says what generated code may reference, what a generated closure class looks like (precise
enough to emit as bytecode), what each call site emits, and what the runtime guarantees to kernels.
The hand-written classes in `jvm/test/eco/program/fn/support/` follow it and
`jvm/test/eco/runtime/ClosureClassesTest.java` tests them.

## 1. Summary of the decisions

1. **A closure is an instance of a subclass of the abstract `eco.runtime.Closure`** (G1): a class
   generated per closure target (§4), a typed PAP class (§5.2), the runtime's generic `eco.runtime.Pap`
   (§5.1) or a kernel's closure class (§11). The generated hierarchy: `Closure` ← `eco/program/Fn` (§3.2)
   ← `eco/program/fn/caps/Caps<RLE>` (abstract, one per capture layout, §4.2) ← target classes with
   captures; `Fn` ← target classes without captures or wide, typed PAP classes.
2. **`arity` is the stage arity still needed** (native `max_values - n_values`), a `public final int`
   field of the base. Captures do not count: a generated class's arity is its target's parameter count
   minus its captures; a partial application's is its function's arity minus the values it holds.
3. **Virtual entries, unguarded** (G2): boxed `call1..call4`, typed `call_<sig>`, and `sat(Object[])`.
   The base implementations are generic apply with slot-kind conversion, so every closure answers every
   entry correctly; a class overrides the entries of its own stage. Dispatch to the override is the
   guard; any mismatch (arity, kinds, a PAP, an erased type variable) lands in the base implementation.
4. **Entry names** use the kind letters of shapes.md: O boxed (Bool always), J Int `long`, D Float
   `double`, C Char `int` (code point). `call_<params>_<result>`, e.g. `call_JO_D(JLjava/lang/Object;)D`.
   All-O signatures have no typed entry: `callN` is exact for them.
5. **Two typed entry sets** (G3): the runtime's fixed set R (78 signatures, every one- and two-argument
   signature that is not all O, §3.1; 43 when sub-plan 02 wrote this, completed in the sub-plan 08 round), declared on
   `Closure`; and per program up to 32 more (P, §3.2) on a generated `eco/program/Fn extends Closure`
   that every generated closure class of the program extends. R entries are called unguarded; P entries
   behind one `instanceof eco/program/Fn` (runtime and kernel closures are not program classes).
6. **One class per closure target** in package `eco/program/fn/`, named from the MLIR symbol (§4.1),
   extending the abstract class of its **capture layout** `eco/program/fn/caps/Caps<RLE>` (§4.2), which
   holds the captures `c<i>` at their JVM types (a self slot holds `this`, group siblings are non-final
   fields written before publication); `static final INSTANCE` for a shareable zero-capture closure
   (which extends `Fn` directly); the array convention above 255 parameter slots. A stamp proves the
   capture layout, not the class (§6), so stamped sites read captures by position from the layout class.
7. **Partial application** (G5): a typed PAP class `<class>~p<k>` with typed fields when the target is
   known and anything about the PAP is primitive (§5.2); otherwise the generic `Pap`, which the base
   entries build on under-application.
8. **Over-application** is a loop in `Closure.apply` and at most four nested entry calls in `callN`;
   never a recursion per stage.
9. **Equality is identity, printing is `<function>`**, as today: `equals`/`hashCode`/`toString` are final
   on the base; `Structural`, `Printer` and `ValueHash` treat every subclass as they treated `Closure`.

## 2. `eco.runtime.Closure` (implemented)

`public abstract class eco/runtime/Closure`. Members generated code may reference:

| Member | Descriptor | Semantics |
|---|---|---|
| `arity` | `public final I` | the arguments the current stage still takes, at least 1 |
| `<init>` | `protected (I)V`, `protected (II)V` | the stage arity (throws `IllegalArgumentException` below 1), and the result kind (§3.1; `(I)V`: `KIND_BOXED`) |
| `resultKind` | `public final I` | the kind the stage returns when exactly saturated: 0 O, 1 J, 2 D, 3 C (§3.1) |
| `sat` | `public ([Ljava/lang/Object;)Ljava/lang/Object;` | call the stage with exactly `arity` boxed arguments; reads the array only (never keeps or writes it). Base: `call<arity>` for arity 1..4, else `AbstractMethodError` |
| `sat_<x>_<y>` (15), `sat_<x1><x2>_<y>` (63): every non-all-O signature | `public ([Ljava/lang/Object;<x...>)<y>` | the typed tails: the stage with its leading arguments boxed in the array and the last one or two raw, the result raw. Base: box the raw ones, concatenate, `sat`, convert the result (§5.1) |
| `call1`..`call4` | `public (Ljava/lang/Object;×N)Ljava/lang/Object;` | apply to N boxed arguments. Base: see below |
| `call_<sig>` | per §3 | apply to raw arguments. Base: box each J/D/C argument (`Rt.boxInt/boxFloat/boxChar`), call `call<N>`, convert the result by `resultJ/D/C` (O: as is) |
| `pap` | `protected ([Ljava/lang/Object;)Leco/runtime/Closure;` | under-application: `Pap.of(this, held)`; the array is kept. Overridden only by `Pap` |
| `heldCount` | `public ()I` | arguments applied by partial application (captures excluded). Base 0 |
| `heldValue` | `public (I)Ljava/lang/Object;` | held argument `i`, boxed. Base: `IndexOutOfBoundsException` |
| `resultJ`, `resultD`, `resultC` | `public static (Ljava/lang/Object;)J` / `D` / `I` | unbox a boxed result for a caller that wants it raw; a value of another class throws `IllegalStateException("eco: canonical-kind defect (REP_CLOSURE_003): ...")`, the defect native aborts on (`boxedPrimitiveResultDefect`) |
| `apply` | `public static (Ljava/lang/Object;[Ljava/lang/Object;)Ljava/lang/Object;` | generic apply of any number of boxed arguments (below); reads the array only |
| `concat` | `public static ([Ljava/lang/Object;[Ljava/lang/Object;)[Ljava/lang/Object;` | a fresh array: the first then the second (wide classes, §4.7) |
| `TYPED_ENTRIES` | `public static final Ljava/util/List;` | R's signatures, in declaration order |
| `toString`, `equals`, `hashCode` | final | `"<function>"`, identity, `System.identityHashCode` |

Base boxed entries (generic apply restricted to N arguments; `r` = `arity`):

```
call1(a)          r == 1: sat({a})                    r > 1: pap({a})
call2(a,b)        r == 1: ((Closure) call1(a)).call1(b)
                  r == 2: sat({a,b})                  r > 2: pap({a,b})
call3(a,b,c)      r == 1: ((Closure) call1(a)).call2(b,c)      r == 2: ((Closure) call2(a,b)).call1(c)
                  r == 3: sat({a,b,c})                r > 3: pap(...)
call4(a,b,c,d)    r == 1: call1(a).call3(b,c,d)   r == 2: call2(a,b).call2(c,d)   r == 3: call3(a,b,c).call1(d)
                  r == 4: sat(...)                    r > 4: pap(...)
```

The saturating stage is always `this.call<r>`: the subclass's own override, no array. Over-application
casts the stage's result to `Closure` (`ClassCastException` if it is not a function, as today).

`Closure.apply(f, args)`: `(Closure) f`; no arguments give `f`; then, in a loop over stages: fewer
arguments left than `arity` → `pap(copy of the rest)`; otherwise call the stage with the next `arity`
arguments through `call<arity>` (arity ≤ 4) or `sat` (the caller's array itself when it is exactly the
stage, else a copy of the slice), and continue with the result, cast to `Closure`, until no arguments
are left. This is `eco_apply_closure_eval`: decided from the closure alone; arguments are converted to
the slots' declared kinds by the class's boxed entry (it unboxes each by its own kind, §4.4); the result
is boxed by the class and converted to what the caller asked by the caller (`resultJ/D/C`).

**Rule for every concrete closure class**: override `call<N>` when its stage arity N is at most 4, or
`sat` (mandatory above 4). The base `sat` calls `call<N>` and the base `call<N>` calls `sat` when
`arity == N`, so a class that overrides neither recurses until the stack overflows. A class that
overrides a typed entry also overrides the boxed entry of its arity, and both give the same answer
after conversion.

## 3. Typed entries

A **signature** is the parameter letters, `_`, the result letter: `JO_D` takes a `long` and an
`Object` and returns a `double`. Parameter types O `Ljava/lang/Object;`, J `J`, D `D`, C `I`; return
type likewise. Bool is O everywhere (REP_CLOSURE_001). A signature whose letters are all O has no typed
entry. Arity ≤ 4 only.

### 3.1 The runtime set R (declared on `Closure`; `Closure.TYPED_ENTRIES`)

| Group | Signatures | Why |
|---|---|---|
| every one-argument signature (15) | `O_J O_D O_C J_O J_J J_D J_C D_O D_J D_D D_C C_O C_J C_D C_C` | the callbacks of `map`/`initialize`/`sortBy`/taggers over every element kind (JsArray by kind after sub-plan 06: source kind × result kind), `String.map` (C_C), `filter`/`any`/`all` over Chars (C_O), `Json.wrap_X` (X_O), `Time.now` (J_O); RC's commonest generic one-argument signatures (`J_L`, `J_J`, `C_L`, `D_L`) |
| fold shape `xy_y` (15) | `OJ_J OD_D OC_C JO_O JJ_J JD_D JC_C DO_O DJ_J DD_D DC_C CO_O CJ_J CD_D CC_C` | `foldl`/`foldr` over every element kind with every accumulator kind (`List`, `JsArray`, `String.foldl` = `CO_O`; native `eco.*.foldl` with `result_kind`) |
| indexed shape `Jx_y` (12 more) | `JO_J JO_D JO_C JJ_O JJ_D JJ_C JD_O JD_J JD_C JC_O JC_J JC_D` | `indexedMap` (`J a -> X`) over every element and result kind; with the fold shape, every `J?_?` |
| `OJ_O` | `OJ_O` | the `Bytes` decoders (`Bytes -> offset -> (offset, a)`) and the commonest primitive generic signature in the compiler (RC `LJ_L`, 3,656 sites) |
| the rest of `Ox_y` (11, sub-plan 08 round) | `OJ_D OJ_C OD_O OD_J OD_C OC_O OC_J OC_D OO_J OO_D OO_C` | a generic `Pap` holding one value forwards every one-argument typed entry to its function's `O<x>_<y>` (§5.1) |
| the rest of `xy_O` (6, sub-plan 08 round) | `DJ_O DD_O DC_O CJ_O CD_O CC_O` | with `JJ_O JD_O JC_O JO_O DO_O CO_O OJ_O OD_O OC_O`, every primitive-carrying two-argument signature returning a boxed value: the platform's `update : msg -> model -> (model, Cmd)` with each in its kind (PLAT_MSG_001) |
| the rest (18, sub-plan 08 round) | `DO_J DO_D DO_C DJ_D DJ_C DD_J DD_C DC_J DC_D CO_J CO_D CO_C CJ_D CJ_C CD_J CD_C CC_J CC_D` | completes the two-argument signatures (coordinator's ruling): `map2`-style kernels with any primitive result have a typed entry, and the contract is "R is every signature of one or two arguments but the all-boxed ones" |

78 entries: all 15 one-argument and all 63 two-argument signatures that are not all O (`call1`/`call2`
are those). Every entry has a base body on `Closure` (box, call the boxed entry, convert; the
two-argument ones first split a stage of one, §2, and an O-result one under-applies a larger stage into
a `Pap`, U1). Generated classes still override only their own stage's signature. Cost: one vtable slot
per entry in every loaded closure class (8 bytes; the 18 added: 144 bytes a class), nothing per
instance; a megamorphic call site costs the same with any vtable size. COST-78 (measured below at the
change).

**Result kind.** `public final int resultKind` (`Closure.KIND_BOXED` 0, `KIND_INT` 1, `KIND_FLOAT` 2,
`KIND_CHAR` 3: the letters O, J, D, C; Bool is O) is the kind of the value the closure returns when its
current stage is exactly saturated, as its own typed entry returns it — the native header's result
kind (closures-and-calls.md). Set by the constructor `protected Closure(int arity, int resultKind)`:
generated classes pass their target's result kind (typed PAP classes too: the remaining stage ends the
target's), a generic `Pap` its function's, `Closure.compose(f, g)` f's when f's stage takes one
argument, kernel closures what they state (`Of1..Of4(int resultKind)`), anything else `KIND_BOXED`. A
kernel holding an argument but not knowing the result's kind (a tagger) reads it and calls
`call_<argument letters>_<result letter>`: every one-argument signature is in R, so every tagger call
has a typed entry, which the class overrides when its stage has that signature.

**Base typed entries** (sub-plan 08 round): a two-argument entry on a closure whose stage takes one
argument applies the stages one at a time through their typed entries (`call_<x>_O`, then
`call_<y>_<r>` on the result), so nothing is boxed when those are overridden.

### 3.2 The program set P (generated `eco/program/Fn`)

`eco-jvmc` chooses at most **32** signatures S with: arity 2..8; at least one J/D/C letter; S not in R;
some call site of the module calls it (a closure whose stage has S overrides it; any other closure
reaches `Fn`'s default). Rank: the
number of call sites of the module that would call `call_S` under §6 (typed-sat untraceable, generic,
typed partial without a typed PAP, stamped fallbacks), descending; ties by the signature text, ASCII
ascending; a signature no site calls is not taken. Deterministic for a module.

`public abstract class eco/program/Fn extends eco/runtime/Closure` (`ACC_PUBLIC | ACC_ABSTRACT |
ACC_SUPER`), always emitted, even with an empty P:

| Member | Descriptor | Body |
|---|---|---|
| `<init>` | `protected (II)V` | `aload_0; iload_1; iload_2; invokespecial eco/runtime/Closure.<init>(II)V; return` (stage arity, result kind) |
| `call_S` (per S in P) | `public (<params>)<result>` | N ≤ 4: switch on `this.arity`: for a stage of k < N, apply the first k arguments through the entry choice of `<letters 0..k>_O` and the rest, on the result, through that of `<letters k..N>_<r>` (typed entries where they exist: nothing boxed when overridden); otherwise box each J/D/C parameter (`Rt.boxInt/boxFloat/boxChar`), `invokevirtual eco/runtime/Closure.call<N>`, result by `Closure.resultJ/D/C`. N of 5..8: box into an `Object[]`, `Closure.apply`, `resultJ/D/C` |
| `boxed_S` (per S in P) | `public static (Ljava/lang/Object;<params>)<result>` | the same with the first parameter as the receiver and the parameters from local 1: the slow path of a guarded site |

A class whose stage of 1..8 parameters has a signature in P overrides `call_S` (stages of 5..8: besides
`sat`); a site of 5..8 arguments whose signature is in P calls the guarded `Fn.call_S` instead of
`Closure.apply`.

Hand-written instance: `jvm/test/eco/program/fn/support/Fn.java` (P = {`JJJ_J`, `OOJ_O`}).

## 4. Generated target classes

### 4.1 Name and key

One class per **key** (target symbol, `num_captured`, `self_capture_indices`, sibling slots). Nearly
every target has one key; the first key of a target in module order gets the plain name, later keys
`~v1`, `~v2`, … in module order.

Name: `eco/program/fn/<S>` with `<S>` = `sanitizeMethodName(symbol)` (JvmSymbols.h: the MLIR symbol
with `~` and `. ; [ / < >` escaped as `~XX`), so it is injective and deterministic. A kernel target uses
its MLIR symbol (`eco/program/fn/Elm_Kernel_Bytes_read_u32`). When `<S>` is longer than 200 bytes it is
cut to its first 180 bytes plus `~n<index>`, the target's position in the symbol map (escaped names
never contain `~` followed by a lower-case letter, so this stays injective).

Below: `T` is the target (owner class `O`, method `M`, descriptor `DESC`, parameter kinds
`p[0..n+m)`, result kind `r`), `n` its captures, `m` = stage arity, `K` the class.

### 4.2 Capture-layout classes and the class

**Why.** A stamp (`_fast_evaluator` + `_capture_abi`, and a template's `callee`) names the
*representative* of an AbiCloning layout group (AbiCloning.elm, "layout groups"; LSS_017/018/036):
every instance of the group has the representative's capture types and the same code (equal
fingerprints), so natively the site reads the captures *by position* and calls the representative.
The closure that arrives may be another instance, under another symbol (found by sub-plan 03:
`eco-system/WebSocketUrlTest`, `lambda_594$cap` reaching a site stamped `lambda_611$cap`). So the proven
fact is the capture layout, and the JVM class that carries it is the layout's, not the target's.

**Layout class** `eco/program/fn/caps/Caps<RLE>` (one per distinct capture layout of the program's
non-wide targets with captures; letters O J D C, and Z for an i1 capture; `<RLE>` as shapes.md),
`ACC_PUBLIC | ACC_ABSTRACT | ACC_SUPER`, superclass `eco/program/Fn`. Fields `c<i>` for **every**
captured slot at its JVM type (O `Ljava/lang/Object;`, J `J`, D `D`, C and Z `I`): `public final`,
except `public` non-final where some target of the layout has a self index or a sibling slot there
(those are written after the constructor). Constructor `protected <init>(I<every slot>)V`: `aload_0;
iload_1; invokespecial eco/program/Fn.<init>(I)V`, then `putfield c<i>` from each parameter. The package
`caps/` cannot clash with a target class (an escaped symbol never contains `/`).

**Target class** `ACC_PUBLIC | ACC_FINAL | ACC_SUPER`, superclass its layout class (`eco/program/Fn`
when it has no captures or is wide), no interfaces, no debug attributes, no `equals`/`hashCode`/`toString`,
no capture fields of its own. `INSTANCE` (§4.3).

**Constructor** `public <init>(<types of the captures that are neither self nor sibling slots, in index
order>)V`: `aload_0; push m; <each slot: its parameter, or aconst_null for a self or sibling slot>;
invokespecial Caps.<init>`, then for each self index `aload_0; aload_0; putfield Caps.c<i>`; `return`.
(Without captures: `invokespecial eco/program/Fn.<init>(I)V`.)

### 4.3 Shared instance

When `n == 0`, no self index and `m <= 20` (native interning, HEAP_033, and today's `~clo` rule):
`public static final K INSTANCE`, set in `<clinit>` (`new K; dup; invokespecial <init>()V; putstatic
INSTANCE; return`). `eco.papCreate` is then `getstatic K.INSTANCE`. Otherwise every create allocates.

### 4.4 Methods

| Method | When | Body |
|---|---|---|
| `call<m>` `(Ljava/lang/Object;×m)Ljava/lang/Object;` | `m <= 4` | captures; then for argument j (local j+1): `aload`, unbox by `p[n+j]`: J `invokestatic eco/runtime/Rt.unboxInt(Ljava/lang/Object;)J`, D `unboxFloat(...)D`, C `unboxChar(...)I`, i1 `unboxBool(...)I`, O nothing; `invokestatic O.M DESC`; box by `r`: J `Rt.boxInt(J)Ljava/lang/Object;`, D `boxFloat`, C `boxChar`, i1 `boxBool(I)`, O nothing; `areturn` |
| `call_<sig>` | `m <= 4`, sig(K) in R ∪ P and not all O | captures; then each parameter loaded at its JVM type (an i1 parameter is letter O: `aload` then `Rt.unboxBool`); `invokestatic O.M DESC`; an i1 result is letter O: `Rt.boxBool`; `xreturn` |
| `sat` `([Ljava/lang/Object;)Ljava/lang/Object;` | `m > 4` | captures; for argument j: `aload_1; push j; aaload`, unbox by `p[n+j]`; `invokestatic O.M DESC`; box by `r`; `areturn` |
| `call_<sig>` | `5 <= m <= 8`, sig(K) in P | as the typed entry above |
| `sat_<x>_<y>` `([Ljava/lang/Object;<x>)<y>`, `sat_<x1><x2>_<y>` `([Ljava/lang/Object;<x1><x2>)<y>` (the typed tails) | `m >= 3`, the `x`s = letters of the last one or two of `p[n..n+m)`, `y` = letter of `r`, not all O | captures; the leading arguments from the array, unboxed by kind; the last one or two raw (i1: `Rt.unboxBool`); `invokestatic O.M DESC`; an i1 result `Rt.boxBool`; `xreturn`. Called by a generic `Pap` its typed entry saturates (§5.1) |

"Captures" = for `i` in `0..n-1`: self index `aload_0`; otherwise `aload_0; getfield Caps.c<i> <desc>`.
`sig(K)` = letters of `p[n..n+m)` (i1 → O) `_` letter of `r` (i1 → O). Nothing else is overridden:
other arities and kinds go to the base (§2). A target of more than 4 stage parameters is called only
through `sat` and `Closure.apply`.

### 4.5 Self capture

`self_capture_indices` slots hold `this` in the layout class's field (written by the constructor after
the super call), so that another member of the layout group reading the slot by position finds the
closure; the class's own forwarders pass `aload_0`. A self-capturing class never has an `INSTANCE`.

### 4.6 Groups (`eco.papCreateGroup`)

Sibling `s` gets its own class (key with its sibling slots `capture_counts[s]..num_captured[s]-1`). Its
own captures (`capture_counts[s]` operands) are constructor parameters; the sibling slots are non-final
public fields of its layout class. Lowering: allocate every sibling (`new K_s; dup; <own captures>;
invokespecial`), keep each in its result local, then for each cross edge `(producer, consumer, slot)`:
`<consumer>; checkcast Caps_consumer; <producer>; putfield Caps_consumer.c<slot> Ljava/lang/Object;`. **Write-before-publish**: no sibling is
stored, passed or returned between its allocation and the last field write of the group op; the group's
results are used only after the op, so nothing can observe a null sibling field. Later publication to
another thread goes through a synchronising hand-off (the event loop's queues), which orders the writes
(JMM happens-before), as for final fields.

### 4.7 Wide targets (the array convention)

A target whose parameters take more than 255 JVM slots (`FuncSym::wide`, descriptor
`([Ljava/lang/Object;)R`) gets a class that keeps its captures boxed: when `n > 0`, one field
`public final cs [Ljava/lang/Object;` and the constructor `([Ljava/lang/Object;)V` (the captures boxed
in order, self and sibling slots null); when `n == 0`, no field and `()V`. It overrides only `sat`:
`n == 0`: `aload_1; invokestatic O.M DESC; <box r>; areturn` (a wide body reads its array and never
writes it); `n > 0`: `aload_0; getfield cs; aload_1; invokestatic eco/runtime/Closure.concat(...)`,
then the same. A self index or sibling slot is written into `cs` after allocation and before
publication (`getfield cs; push i; <value>; aastore`). Stage arity is at least 128, so there is never an
`INSTANCE`, a boxed or typed entry, or a typed PAP. Hand-written: `Sum300` (300 parameters),
`Sum2047` (2,047 with three captures).

### 4.8 Kernel targets

A kernel in closure position (`eco.papCreate` naming an `is_kernel` symbol; RC §4: `Bytes.read_*`,
`decodeFailure`, `VirtualDom.node`) gets a class like any target: no captures, stage arity = the
declaration's parameter count (the flattened arity the create's `arity` states), `p`/`r` from the
declaration, forwarding to the kernel's static method (`eco/kernel/elm/Bytes.read_u32(Ljava/lang/Object;
Ljava/lang/Object;J)Ljava/lang/Object;`). Its typed entry is the flattened signature (`OOJ_O`); a site
that sees the Elm grouping (`Bool -> Bytes -> Int -> …` applied one at a time) reaches it through the
base entries and `Pap`. Hand-written: `ReadU32`, `ReadU8`. The `~k~…~entry` and `<pkg>K` class of today
disappear.

## 5. Partial application

### 5.1 The generic `eco.runtime.Pap` (implemented)

`public final class Pap extends Closure { public final Closure fn; public final Object[] held; }`:
`arity = fn.arity - held.length`; `fn` is never a `Pap` (a PAP of a PAP is flattened); `held` holds
boxed values and is never written. Saturating `call<k>` with `held.length + k <= 4` calls
`fn.call<held.length + k>(held..., args...)` (the target class's own entry, no array); otherwise
`fn.sat(concat)`. `sat` concatenates. `resultKind` is `fn`'s. Every typed entry of R (generated,
78) whose arguments saturate the `Pap` forwards, with nothing boxed when the target overrides the callee:
- one argument, one held value: `fn.call_<h><x>_<y>(held[0], a)` (every two-argument signature is in R);
- one argument, more held: `fn.sat_<x>_<y>(held, a)`; two arguments: `fn.sat_<x1><x2>_<y>(held, a, b)`,
  the typed tails (declared on `Closure` for every non-all-O signature of one and two raw arguments,
  base: box the raw ones — through `wideJ/D/C` for a stage wider than eight, W3 — concatenate, `sat`;
  each generated class of stage three or more overrides its own two, §4.4);
- a boxed value (a held one, or an O argument) goes as the kind its class names (`Long` J, `Double` D,
  `ElmChar` C, else O): an Int never flows through an erased parameter (MONO_028), so the target's
  parameter for a `Long` is J (kinds are canonical, D4).
Typed entries that do not saturate it are the base ones (box, `call<k>`, U1). `heldCount` =
`fn.heldCount() + held.length`; `heldValue(i)` reads `fn`'s first, then `held`. `pap` concatenates.
Built only by the base `pap`, i.e. by any entry or `Closure.apply` under-applying a closure.

### 5.2 Typed PAP classes (generated)

For a target class `K` (not wide, not a group sibling) and `k` held arguments: class
`eco/program/fn/<K's name>~p<k>`, `ACC_PUBLIC | ACC_FINAL | ACC_SUPER`, superclass `eco/program/Fn`.

- Fields `public final c<i>` for **every** flat slot `i < n + k`: captures at their kinds, a self index
  as `Ljava/lang/Object;` holding the original closure (the target's body needs the closure, not the
  PAP), held arguments at the kinds `p[n..n+k)`.
- Constructor `public <init>(<all n+k fields in order>)V`: `super(m - k)` (through `Fn.<init>(I)V`),
  then every `putfield`.
- `call<m-k>` (when `m - k <= 4`), `call_<sig>` for the remaining signature (when in R ∪ P and not all
  O), `sat` (when `m - k > 4`): exactly §4.4's bodies with "captures" = `getfield c<0..n+k)` in order.
- `heldCount()I`: `push k; ireturn`. `heldValue(I)Ljava/lang/Object;`: `tableswitch` on `i` over
  `0..k-1`: `aload_0; getfield c<n+i>; <box by kind>; areturn`; default `new
  java/lang/IndexOutOfBoundsException; dup; iload_1; invokespecial <init>(I)V; athrow`.

Hand-written: `Add3_p1`. **When built** (G5, refined): at a typed-partial or typed-partial-flat
`eco.papExtend` whose closure operand traces to one `eco.papCreate` of `K`'s key in the same function
— by definitions only: the papCreate's result, or the result of typed partial `eco.papExtend`s of it
(`remaining_arity` above their argument count), never through a block argument, so every value the
trace names dominates the site; `k` counts their arguments and the site's — when any held argument,
remaining parameter or the result is J/D/C: `new K~p<k>; dup; <the papCreate's capture operands, its result for self indices>; <the
partial applications' arguments>; <the extend's arguments>; invokespecial <init>`. The class exists only for the `(K, k)` pairs some site
builds (or some stamp names, §6), sorted by name. Every other under-application uses the entries
(§6), whose base builds a `Pap`. (G5 says "a primitive among the held values"; a primitive remaining
parameter or result also boxes on every later call through a generic `Pap`, so it qualifies too.)
Sub-plan 03 may additionally build `K~p<k1+k2>` from a `K~p<k1>` made in the same function by reading
its fields; it need not.

## 6. Call sites (`eco.papExtend`, indirect `eco.call`)

**Entry choice** for N arguments with SSA kinds (i64 J, f64 D, i32 C, i1 → `Rt.boxBool` then O,
anything else O) and the result's SSA kind (same letters; an i1 result is taken as O and converted with
`Rt.unboxBool`), signature `S`:

| Case | Emit |
|---|---|
| N > 4 | `<closure>; <Object[] of the arguments, J/D/C boxed by Rt.box*>; invokestatic Closure.apply`, then `resultJ/D/C` for a primitive result |
| S all O | `<closure>; checkcast eco/runtime/Closure; <args>; invokevirtual Closure.call<N>` |
| S in R | `<closure>; checkcast eco/runtime/Closure; <raw args>; invokevirtual Closure.call_S` |
| S in P | `<closure>; dup; instanceof eco/program/Fn; ifeq L1; checkcast eco/program/Fn; <raw args>; invokevirtual eco/program/Fn.call_S; goto L2; L1: <raw args>; invokestatic eco/program/Fn.boxed_S; L2:` |
| otherwise | `<closure>; checkcast eco/runtime/Closure; <args, J/D/C boxed by Rt.box*>; invokevirtual Closure.call<N>`; `resultJ/D/C` for a primitive result |

**By form** (RC §1.3 and §6):

| Form | Emit |
|---|---|
| stamped-sat, no `_pap_prefix`, no captures | `invokestatic _fast_evaluator` with the arguments: the closure is not read |
| stamped-sat, no `_pap_prefix` | the closure is an instance of **some class of the stamp's capture layout** (§4.2: `_capture_abi` = the evaluator's leading parameters): `<closure>; checkcast Caps<layout>; getfield Caps.c<i>` for every slot (a self slot's field holds the closure), the arguments, `invokestatic _fast_evaluator`, unguarded. If no class has that layout (the stamped code is never created: dead code) or the evaluator is wide: the entry choice |
| stamped-sat with `_pap_prefix` k | when `K~p<k>` exists (the closure in a local): `instanceof K~p<k>; ifeq L1; checkcast; getfield c<0..n+k)`; arguments; `invokestatic` the target; `goto L2; L1:` the entry choice; `L2:`. Otherwise the entry choice. (The value may be a generic `Pap` built by a base entry) |
| saturating typed site (typed-sat, stamped or an indirect `eco.call`) traced to a papCreate | `invokestatic` the creation's target with the papCreate's capture operands (its result for self indices), the arguments of the typed partial `eco.papExtend`s between (§5.2's trace) and the site's arguments: no closure read (G4). A papCreate or partial application left with no other reader is not emitted. Tried before the stamped rows |
| typed-sat, untraceable | the entry choice (unguarded for R: the arity is proven) |
| typed-partial, typed-partial-flat | traced as in §5.2 and qualifying: `new K~p<k>`; otherwise the entry choice (result O: the base builds a `Pap`) |
| `segmentation_unknown`, `generic_apply` | the entry choice by the op's own kinds; the base handles every arity relation |
| over-application traced to a papCreate (`DirectOver`) | the closure traced by definitions to its creation, whose stage (the target's parameters less captures and held arguments) takes fewer than the site's arguments: `invokestatic` the target with the captures, held arguments and that many of ours, then the entry choice for the rest on its result (a closure) |
| over-application chains | each op by its own row (RC: the compiler emits one op per stage or the hinted split) |
| list template with `callee` | unchanged (direct calls); without `callee`: `ListOps` (kernel boxed entries) |

The result of an entry is the site's SSA type: `call_S` already returns it; `call<N>` returns
`Object`, converted with `Closure.resultJ/D/C` (never `Rt.unboxInt`: the defect message matters).
`_stage_hint`, `_call_kind` and `remaining_arity` (outside the rows above) need no code.

## 7. Creation (`eco.papCreate`)

| Case | Emit |
|---|---|
| no use reads it: direct template callbacks, traced saturating sites, traced typed PAPs, traced `eco.project.closure`s, partial applications that are themselves not emitted (and no self index) | nothing (also a partial application in that position) |
| shared instance (§4.3) | `getstatic K.INSTANCE LK;` |
| otherwise | `new K; dup; <capture operands at their kinds, in index order, skipping self indices>; invokespecial K.<init>` |
| wide (§4.7) | `new K; dup; <Object[] of the captures, boxed, null at self slots>; invokespecial <init>([Ljava/lang/Object;)V`, then each self slot: `getfield cs; push i; <result>; aastore` |
| `eco.papCreateGroup` | §4.6 |

## 8. `eco.project.closure`

It reads flat slot `index` of the callback of a list template, before the template's loop (Functions.elm
`projectCaptures`); the same SSA value is the template's `callback` and the template names the
`callee`. Let `T` be that callee:

- The callback traces to its papCreate in the same function (§5.2's trace): the slot's SSA value (a
  capture operand or a partial application's argument), converted to the result type; no read.
- `T` has a class with `n` captures, or is a `$cap` lambda, and the template passes `n` captures (a
  lambda, `CallbackLambda`): the value is an instance of a class of `T`'s capture layout (the stamp
  proves the layout, §4.2): `checkcast Caps<layout>; getfield c<index>` (wide: `checkcast K; getfield cs;
  push index; aaload` and unbox by the result type).
- `T` is a global with no captures and the template passes `k` captures (`CallbackPap`: `T` partially
  applied to `k` bound arguments): `dup; instanceof K~p<k>; ifeq L1; checkcast K~p<k>; getfield
  c<index>; goto L2; L1: checkcast eco/runtime/Closure; push index; invokevirtual
  Closure.heldValue(I)Ljava/lang/Object;` and unbox by the result type (`resultJ/D/C`); `L2:`. Without
  the class `K~p<k>` only the slow path. `heldValue` is right for a generic `Pap` over `T`'s class and
  over a typed PAP, because `T` has no captures.

## 9. Equality, printing, hashing

Unchanged: `Structural.equal` is true for the identical object and false for two distinct closures
(`Tag_Closure`, eco's divergence), inside containers too; `Structural.heapTag` 11; `Printer` prints
`<function>` for any `Closure`; `ValueHash` mixes `TAG_CLOSURE`. All key on `instanceof Closure`,
which every closure class is. A shared `INSTANCE` is identical to itself, as a native interned
closure is; a create that allocates gives a distinct object, as natively.

## 10. The runtime's own behaviour

- `Closure.apply` and `call<N>` decide under-, exact and over-application from the closure alone.
- Slot kinds: a boxed entry unboxes each argument by the target's parameter kind (a wrong class is a
  `ClassCastException`, as today's `~entry`); a typed entry's base boxes by the entry's kinds and calls
  the boxed entry; the result is boxed by the class and unboxed by the caller's kind with the defect
  check. Bool is `Boolean.TRUE/FALSE` at every boundary.
- Over-application never deepens the stack per stage: `apply` loops; `call<N>` nests at most N-1 calls.
- Recursion through a closure costs one extra frame per level when interpreted (the forwarder), none
  once compiled (`ClosureClassesTest`, 1 MB stack: direct 7,866–12,304 cold / 59,007 warm; closure
  class 4,964–5,521 / 59,007; `HandleClosure` 1,387–1,418 / 11,798).

## 11. Kernel API (implemented)

**Creating**: subclass `Closure.Of1`..`Of4` (stage arity 1..4, the boxed entry abstract), usually
anonymously: `new Closure.Of1() { @Override public Object call1(Object v) { … } }`. A kernel closure
that takes or returns a raw value also overrides the matching typed entry (and keeps `call<N>`
consistent): the role native's `setClosureParamKind`/`kindedEvaluator` play. `Closure.compose(f, g)`
is `\x -> f (g x)` (native `composeTaggers`), used by every manager's tagger `map`.
`Closure.ofFn1..3(lambda)` remain for tests (one wrapper class per arity, no `MethodHandle`).

**Calling**: `((Closure) f).call1(x)` … `call4`, with boxed values; `Closure.apply(f, Object[])` for
any count. Sub-plan 04 moves the typed kernels to `call_<sig>` with the kinds they hold (any choice is
correct through the base).

Sites migrated in this sub-plan: every `Closure.apply1..3`/`ofFn1` in `eco.runtime.ListOps` and the
kernels (`elm/{List,String,JsArray,Json,Regex,Parser,Bytes,Time,VirtualDom}`, `elm/json/Decoders`,
`elm/http/{HttpKernel,HttpManager}`, `elm/time/TimeManager`, `platform/{Effects,EventLoop,Flags,Ports,
TaskManager}`, `eco/{System,HttpServer,Terminal}`, `io/{net/SocketManager,ws/WsManager,fs/FileSystemManager,
proc/ChildJobs,proc/ChildProcessManager,stream/StreamTable}`). No kernel references `MethodHandle` for a
callback.

## 12. The transitional members (deleted by sub-plan 03)

Generated code of phases 1-3 created closures with `Closure.create(MethodHandle, arity, captures)`
(a `HandleClosure` over a generated `~entry(Object[])Object` stub), wired self and sibling captures
with `Closure.patchSelf`, read `eco.project.closure` from `getfield Closure.applied`, and applied
through the static `Closure.apply1..4`; capture-free closures were interned by generated `~clo`
methods. Sub-plan 03 deleted `HandleClosure`, `create`, `patchSelf`, `applied`, `ENTRY_TYPE`,
`remainingArity`, `rt::EntryDesc`, `emitClosureEntry`, `FuncSym::{needs_entry, entry_owner,
entry_method, intern*}` and the kernel entry class `<pkg>K`. The static `apply1..4` stay as
conveniences for kernels and tests. `jvm/test/runtime/ClosureTest.java` now exercises the generic
apply over closure classes shaped as generated ones.

## 13. Changes from RA's recommended design

1. **Program entries are guarded.** RA called `eco.program.Fn`'s entries unguarded. Runtime and kernel
   closures (`Pap`, `Of1`, `compose`, `HandleClosure`) are not program classes and can reach any site,
   so a `checkcast eco/program/Fn` could fail. R's entries (on `Closure`) stay unguarded; P's get one
   `instanceof` of a class (a fixed-depth supertype check) with a static slow path.
2. **`arity` is a field, not a virtual method**: a `getfield` in the base's switch instead of a call.
3. **`sat` is concrete** in the base (forwarding to `call<N>` up to 4), so a generated class of stage
   arity ≤ 4 needs only `call<N>` and its typed entry: smaller classes.
4. **R is bigger than RA's sketch (43, not ~10; 78 since the sub-plan 08 round)**: every one-argument signature and the fold and indexed
   shapes, so typed kernels over arrays of any kind (sub-plan 06) need no further runtime change; then
   every two-argument signature, so a generic `Pap` and two-argument kernels always have a typed entry (§3.1).
5. **Typed PAPs are built at the site**, not through an overridden `pap()`: the site knows the target
   and the kinds; the runtime's `pap` only ever builds the generic `Pap`. A primitive remaining parameter
   or result qualifies a typed PAP too (§5.2).
6. **`heldCount`/`heldValue`** were added for `eco.project.closure` on partial applications (§8).
7. **Kernel helper classes are `Of1..Of4`**: `Closure.Fn1..Fn3` stay the functional interfaces the
   self-tests use with `ofFn*`.

## 14. Measurements (sub-plan 02)

RA's harness and patterns re-run against the real runtime (`/tmp/jvm4/p02/bench`: RA-method/bench plus
`RTg`/`Q*`/`Pollute2`; generic paths polluted with eight classes; 3 forks, median; ns per closure call /
bytes per call; every variant of a row returns the same checksum). L0 = RA's copy of the old runtime;
H = today's generated code on the new runtime (`HandleClosure`, static `apply1..`); R = generated-style
classes per this contract (the P1/P9 list cell, 24 B, is in every row).

| Pattern | L0 (before) | H (transitional) | R (this contract) |
|---|---|---|---|
| P1 map `Int -> Int`, POLL 1 / 2 / 8 | 16.3/96, 16.4/96, 16.7/95 | 12.3/80, 12.6/80, 12.6/79 | 3.44/24, 3.45/24, 3.95/24 |
| P3 `((f a) b) c` | 35.7/222 | 34.2/206 | 24.6/166 (two generic `Pap`s) |
| P3 `(f a b) c` | 26.6/174 | 24.0/158 | 1.30/0 |
| P3 `f a b c` (program entry, guarded) | 17.3/110 | 11.9/86 | 1.21/0 |
| P3 `adder k x` (hinted split) | 28.9/150 | 18.8/126 | 1.20/0 |
| P4 kernel foldl, POLL 1 (poly / typed) | 12.1/80 | 8.0/56 | 1.64/16 / 1.13/0 |
| P4 kernel foldl, POLL 8 (poly / typed) | 12.8/79 | 8.1/55 | 3.51/31 / 1.61/0 |
| P5 handlers in records, POLL 1 / 8 | 14.6/72, 15.4/71 | 10.9/56, 11.6/55 | 0.69/0, 2.24/0 |
| P6 self capture / group | 19.9/86, 21.1/89 | 16.4/62, 17.3/65 | 1.91/0, 0.85/1 |
| P7 `(adder i) j` | 10.5/86 | 6.8/70 | 1.19/0 |
| P8 sortWith (poly / typed `long[]`) | 22.4/51 | 14.8/27 | 5.46/3 / 2.95/2 |
| P9 filter, Bool result, POLL 1 / 8 | 13.8/62, 14.0/60 | 9.8/46, 9.8/44 | 2.55/6, 3.36/4 |

Megamorphic sites (POLL 8) cost 0.5–1.6 ns more than monomorphic ones (P1 3.44 → 3.95, P5 0.69 →
2.24, P4 typed 1.13 → 1.61), matching RA's L4 (3.90 → 4.29, 0.55 → 2.24, 1.13 → 1.62). The
transitional path is faster than before everywhere (one argument array instead of two). The phase-3
micro-benchmarks (research3/RA-method, same jars with the old and the new runtime classes, alternating
runs, median wall time): BenchRecordFold 5.24 s old / 5.45 s new (7 runs each, spread 4.3–5.8 s),
BenchListInt 1.90 / 1.74 s, BenchDictInt 3.30 / 3.33 s: within noise.

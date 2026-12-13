# RA: aligning Eco's JVM closures with what the JVM provides

Date: 2026-12-12. JDK 27.0.1.1 (Temurin, the toolchain archive unpacked privately), Linux x86-64,
12 cores shared with other jobs (load average 8–10 throughout, so absolute times carry roughly ±10%
noise; every comparison below is between runs made under the same load, median of 3 forks).
Everything here can be re-run from `RA-method/run-all.sh`.

## The answer

**Yes — align with what `javac` lambdas become at run time, but generate those classes ahead of time
instead of letting `LambdaMetafactory` spin them.** At run time a Java lambda is nothing more than a
final class implementing a functional interface, with the captures as typed final fields and one
method that forwards to a static method (dumped proxy, Part 1 (e)). That shape is what HotSpot is tuned
for: type-profiled inlining at each call site, escape analysis of the closure object, no boxing for
primitive signatures. Eco's compiler can emit exactly that class per closure target. The measurements
say:

* **Steady state: the class shape wins everything, and how the class came to exist does not matter.**
  AOT-generated classes (L1/L4) and `invokedynamic`/LambdaMetafactory classes (L2) run at the same speed
  on every pattern (P1: 3.94 vs 3.93 ns; P7: 1.42 vs 1.67 ns). Against today's design (L0) they are
  4–30× faster per call and allocate nothing at the call boundary where L0 allocates 50–110 bytes per
  call (P1 17.3 → 3.9 ns, 96 → 24 B, of which 24 B is the list cell every variant builds).
* **`MethodHandle`s in fields are the wrong mechanism.** A handle that is not a JIT constant is invoked
  through its LambdaForm's shared code, which C2 cannot inline (`invokeBasic … failed to inline: receiver
  not constant`); once a program has many handles of the same form that shared code is megamorphic and
  even an exactly typed `invokeExact` costs 68–90 ns (L3, P1), worse than today. Today's L0 pays the same
  barrier plus the argument array and boxing.
* **Start-up is the one cost of a class per target.** Loading an AOT closure class from a jar costs
  ~45 µs (10,000 classes: 540 ms in-process), against ~12 µs for today's `ldc MethodHandle` per target and
  ~115 µs for an indy lambda site. A real compile of `HashTypedTest` with today's compiler jar creates
  closures of **7,417 distinct targets** (of 18,754 in the jar) in a 6.4 s run, so a class per target
  would add ≈0.33 s (≈5%) cold, ≈0.08 s with an AppCDS archive and ≈0.01–0.03 s with a JDK 25+ AOT cache
  (`-XX:AOTCacheOutput`), where AOT classes cost ~1.5 µs each. LambdaMetafactory is strictly worse at
  start-up (1.6–2.5× the AOT class cost without an AOT cache) and gains nothing later.
* My prior (AOT classes implementing typed interfaces; LMF adds start-up and non-determinism; MHs in
  fields are not constant-folded) holds, with one refinement the numbers forced: **the dispatch target
  should be an abstract base class with virtual entries, not interfaces alone** (L4). Virtual entries let
  the base class implement every fallback (generic apply, kind conversion) so call sites need no guard,
  vtable dispatch beats itable dispatch at megamorphic sites, and the boxed/generic paths kernels use are
  2–3× faster than interface default methods (P4 poly 3.5 vs 8.2 ns, P8 5.6 vs 12.2 ns, P3 partial
  application 13.7 vs 26.7 ns).

The recommended design is in the last section.
## Part 1: how Java compiles closures, and what HotSpot does with them

Sources: `RA-method/part1/Lambdas.java`; full `javap -v -p -c` output in `RA-method/part1/Lambdas.javap.txt`,
trimmed excerpts in `RA-method/part1/javap-evidence.txt`. JDK 27.0.1.1 (Temurin), private copy of the
toolchain archive.

### (a)-(b) Lambdas and method references: an `invokedynamic` plus a private static method

javac never emits a class for a lambda. It moves the body into a private synthetic method of the
enclosing class, with the captured values as leading parameters, and puts one `invokedynamic` at the
creation site whose bootstrap is `LambdaMetafactory.metafactory`:

```
static LongUnaryOperator capLong(long);            // return x -> x + k;
   0: lload_0
   1: invokedynamic #11,  0   // InvokeDynamic #1:applyAsLong:(J)Ljava/util/function/LongUnaryOperator;
   6: areturn
private static long lambda$capLong$0(long, long);  // (k, x) -> x + k : captures first, then parameters

BootstrapMethods:
  1: REF_invokeStatic LambdaMetafactory.metafactory:(Lookup;String;MethodType;MethodType;MethodHandle;MethodType)CallSite
     Method arguments:  (J)J   REF_invokeStatic Lambdas.lambda$capLong$0:(JJ)J   (J)J
```

The indy's own descriptor is the capture list → interface type (`(J)LongUnaryOperator`); the three
static arguments are the erased SAM type, the implementation method handle and the instantiated SAM
type. The same shape holds for every case tried:

| construct | creation site | implementation |
|---|---|---|
| non-capturing `x -> x + 1` | `invokedynamic ()LongUnaryOperator` | `lambda$nonCapturing$0(J)J` |
| capturing long/double/int/Object | `invokedynamic (J)…`, `(D)…`, `(I)…`, `(String)…` | captures become leading typed params, raw |
| capturing `this` | `aload_0; invokedynamic (LLambdas;)…` | private **instance** method, `REF_invokeVirtual` |
| `Supplier<Long>` of a captured long | `invokedynamic (J)Supplier` | `lambda$…(J)Ljava/lang/Long;` — javac boxes in the body (`Long.valueOf`) |
| `BiFunction<Long,Long,Long>` | | body takes and returns `Long`, unboxes with `longValue()` |
| static method ref `Lambdas::addK` | `invokedynamic ()LongBinaryOperator` | no synthetic method: `REF_invokeStatic Lambdas.addK` |
| bound ref `l::inst` | `Objects.requireNonNull(l)` then `invokedynamic (LLambdas;)…` | `REF_invokeVirtual Lambdas.inst` |
| unbound ref `Lambdas::hashOf` as `ToLongFunction<Lambdas>` | `invokedynamic ()ToLongFunction` | SAM `(Object)J`, instantiated `(LLambdas;)J`: the proxy casts |

Primitive specialisation exists only through the interface: `LongUnaryOperator` gives a raw `long →
long` path end to end, `Function<Long,Long>` boxes at both ends. There is no generic "apply with any
number of arguments", no partial application and no currying: a Java functional value has exactly one
abstract method with a fixed arity, and over/under-application is the programmer's job.

### (c)-(d) Anonymous classes and hand-written closure classes

An anonymous class is an ordinary class file `Lambdas$1` with a `final long val$k` field; JDK 27 javac
stores the captured field **before** `super()` (early field initialisation). A hand-written
`final class AddK implements LongUnaryOperator { final long k; … }` is the same thing with a name. A
record gives the same layout but also `toString/hashCode/equals` via `invokedynamic ObjectMethods` —
structural equality and printing are exactly what an Elm function value must not have, so records are
the wrong vehicle.

### (e) What LambdaMetafactory produces at run time

Dumped with `-Djdk.invoke.LambdaMetafactory.dumpProxyClassFiles=true`:

```
final class Lambdas$$Lambda implements java.util.function.LongUnaryOperator {   // hidden class
  private final long arg$1;
  private Lambdas$$Lambda(long);                    // putfield arg$1; Object.<init>
  public long applyAsLong(long);                    // aload_0; getfield arg$1; lload_1;
                                                    // invokestatic Lambdas.lambda$capLong$0:(JJ)J; lreturn
}
final class Lambdas$$Lambda implements java.util.function.LongUnaryOperator {   // non-capturing
  private Lambdas$$Lambda();
  public long applyAsLong(long);                    // lload_1; invokestatic lambda$nonCapturing$0; lreturn
}
```

So at run time a lambda **is** a final class implementing the interface, captures as private final
typed fields, one method that forwards to a static method. That is byte for byte the "AOT closure
class" (d) — except that it is spun on first execution of each site, defined as a hidden class
(`isHidden()=true`, name `Lambdas$$Lambda/0x…` differs per run), and linked through a call site:
capturing sites link to the private constructor (a fresh object per evaluation; `capLong(1) ==
capLong(1)` is false), non-capturing sites to a `ConstantCallSite` returning one eagerly created
instance (`nonCapturing() == nonCapturing()` is true). With
`-Djdk.internal.lambda.disableEagerInitialization=true` (the GraalVM/CDS mode) the singleton moves into
a `private static final LAMBDA_INSTANCE$` field initialised in `<clinit>` — still a singleton.
Hidden-class instance `final` fields are trusted by the JIT (as are records'), ordinary classes' are
not (`TrustFinalNonStaticFields` is still an experimental flag, default false, in 27); that matters
only when the closure object itself is a compile-time constant, which for Eco is only an interned
zero-capture closure loaded from a `static final` — and then the exact class is known anyway.

### (f) MethodHandles and other `java.lang.invoke` facilities

See the PM table in Part 2. Summary: `invokeExact` is fast only when the handle is a JIT constant
(`static final`, or reached from one through trusted finals); a handle loaded from an ordinary object
(Eco's `Closure.entry` today) is invoked through its LambdaForm's shared compiled code, whose internal
call is profiled across every handle of that form and is never inlined. `insertArguments`/`bindTo`
allocate a new bound handle (BoundMethodHandle species) per partial application; `asSpreader` adds an
array; `invokeWithArguments` is an interpreter-speed path (hundreds of ns). `MutableCallSite` +
`dynamicInvoker()` in a `static final` is constant-folded with deoptimisation on `setTarget` — a
hand-written inline cache works, but only per **static** call site, not per closure value. JDK 27 has
`java.lang.LazyConstant` (preview; the successor of JDK 25's `StableValue`), which gives constant
folding of lazily computed `static final`-like values — useful for interned singletons at most, not for
closure dispatch. `java.lang.runtime.ObjectMethods` is the record `toString/equals/hashCode` bootstrap:
irrelevant (and undesirable) for function values. `MethodHandles.Lookup.defineHiddenClass` is what LMF
uses; generating closure classes with it at run time would be L2 without javac.

## What HotSpot (C2, JDK 27) optimises, and what defeats it

Flags as printed by `-XX:+PrintFlagsFinal` on this JDK, and decisions as printed by `-XX:+PrintInlining`
(`RA-method/results-jit.txt`):

* **Type-profiled inlining of virtual and interface calls.** Each `invokevirtual`/`invokeinterface`
  bytecode keeps a receiver-type profile of `TypeProfileWidth=2` rows. One type seen: C2 inlines it
  behind a class check (`Tg$A_t0::call inline (hot) … TypeProfile (310000/310000 counts) = Tg$A_t0`
  at the `map1` site). Two types: both inlined (`UseBimorphicInlining`). One type ≥
  `TypeProfileMajorReceiverPercent=90`%: that one inlined, a real call for the rest. Otherwise the site
  is **megamorphic**: a vtable stub (`invokevirtual`: load klass, load vtable slot, jump) or an itable
  stub (`invokeinterface`: also scans the receiver's itable for the interface), and nothing behind it
  is inlined (`Fns$Fn1_J_J::call failed to inline: virtual call`, `K::call_J_J failed to inline: virtual
  call` at P1 poll 8). Class-hierarchy analysis inlines without a profile when only one subclass is
  loaded. Measured cost of a megamorphic call over an inlined one: ~0.4 ns (vtable) to ~0.8 ns (itable)
  per call in P1; in P5 (8 classes, no other work) 2.24 ns (L4) and 3.49 ns (L1) against 0.55 ns inlined.
* **Profiles belong to the bytecode, not to the caller.** A call site inside a shared helper (a kernel
  such as `foldl`, the generic `apply`, a static "guard helper") has one profile for all its callers.
  In a real program it is megamorphic, and inlining the helper into a caller does not help: C2 reuses the
  helper's polluted profile. This is why the benchmark harness first runs every lowering's generic path
  with eight closure classes (`Pollute.java`): without that, partial application looked free (P3 L4 sub 2
  at 0 bytes) and with it — the realistic case — it costs 13.7 ns and 102 bytes. Consequences for Eco:
  (1) the typed dispatch must be emitted **at the call site in generated code**, never behind a shared
  helper; (2) kernel callback sites are megamorphic in any real program and only fast if the dispatch
  itself is cheap (a vtable call to a typed entry), or if the kernel is expanded at the call site (as
  `EcoToJvmList.cpp` already does for list templates with a known callee).
* **Inlining limits.** `MaxInlineSize=35` bytes for callees that are not hot, `FreqInlineSize=325` for
  hot ones, `InlineSmallCode=2500` bytes of already compiled code, `MaxInlineLevel=15`,
  `MaxRecursiveInlineLevel=1`, `MaxNodeLimit=80000`; methods over 8,000 bytecode bytes are never
  compiled while `DontCompileHugeMethods` is on (Eco already runs the compiler with
  `-XX:-DontCompileHugeMethods`). A closure class's entry is a 5–15 byte forwarder to the static body, so
  it is always inlinable; the body itself is inlined when it fits the limits, exactly as for javac lambdas.
  What defeats inlining: megamorphic profiles, `MethodHandle::invokeBasic` on a non-constant receiver,
  bodies over 325 bytes, recursion past level 1, and a dispatch switch too large to inline (L6 below).
* **Escape analysis and scalar replacement.** C2 removes an allocation that does not escape the compiled
  unit after inlining. A closure created and immediately applied (P7, `(adder i) j` in a loop) costs
  nothing in L1/L2/L4 (0 bytes/call, 1.41 ns vs 1.46 ns for the direct call), and a PAP built and
  saturated at a monomorphic site disappears too. In L0 the closure, its `Object[]` and the boxes all
  escape into `MethodHandle::invokeBasic` (86 bytes/call). C2 has no partial escape analysis, so an object
  that escapes on any path is allocated on all paths. `Long.valueOf`/`longValue` pairs are eliminated
  (`EliminateAutoBox`) only when both ends are in one compilation unit.
* **`MethodHandle` constant folding.** `invokeExact` on a `static final` handle is fully inlined (PM
  sfinal 1.91 ns = direct 1.89 ns), as is a `MutableCallSite.dynamicInvoker()` held in a `static final`
  (1.84 ns, deoptimised on `setTarget`). A handle loaded from an ordinary object is not a constant: in a
  JVM that has seen few handles it costs 4.4 ns (PM field), and once many handles share a LambdaForm (any
  real program, P1 L3 after pollution) 68–90 ns, because the LambdaForm's compiled code dispatches
  through a polluted profile. Instance `final` fields are trusted only in records, hidden classes and some
  JDK classes; `-XX:+TrustFinalNonStaticFields` is still experimental and off in 27, and would not help
  anyway because the closure object itself is not a constant. `java.lang.LazyConstant` (preview in 27,
  the successor of 25's `StableValue`) folds lazily computed constants; it has no role in closure
  dispatch.

## Part 2: Eco's closure patterns, measured

### The lowerings

| | what a closure is | typed call site | generic apply |
|---|---|---|---|
| **L0** today | `eco.runtime.Closure { MethodHandle entry; int arity; Object[] applied }` (copied as `C0`) | none: `Closure.apply1..` with boxed arguments in a fresh `Object[]` | `Closure.apply` loop |
| **L1** AOT class + typed interfaces | one generated class per target, `implements Fns.Fn1_J_J` (kind letters J=Int long, D=Float, C=Char int, O=boxed); captures typed final fields; every typed interface extends `Fn` and supplies `arity()`/`satN` as default methods | `f instanceof Fn1_J_J g ? g.call(x) : (Long) Rt1.apply1(f, x)` | `Rt1.apply` loop over `arity()`/`satN`; generic `Pap` |
| **L1s** | L1 plus the target class overrides `pap()` to return generated typed PAP classes | as L1 | as L1 |
| **L2** indy | same interfaces, closures are javac lambdas (`invokedynamic` + LambdaMetafactory, hidden classes) | as L1 | as L1 |
| **L3** MethodHandle | `MC { final MethodHandle h /* exact type, captures bound by insertArguments */ }` | `h.type() == T_J_J ? (long) h.invokeExact(x) : generic` | `invokeWithArguments`; PAP by `insertArguments` |
| **L4** abstract base class | one generated class per target `extends K`; `K` has virtual boxed `call1..call3` and typed `call_J_J`, `call_JJ_J`, `call_J_O`, … whose base implementations are the generic path with kind conversion; the target overrides the entries matching its signature | `((K) f).call_J_J(x)` — no guard | `Rt4.apply` loop; generic `Pap` |
| **L5** defunctionalised | L1 classes; the site knows the lambda set | `if (f instanceof A_t0 c) t0(c.k, x) else if … else generic` | |
| **L6** class per shape | one class per (stage signature, capture layout) with an `int id`; the typed entry is a 300-case `tableswitch` | as L4 | as L4 |
| **D** | no closure: the direct static call a stamped call or an inline list template emits | | |

Sources: `RA-method/bench/` (`C0`, `Fn`/`Fns`/`Rt1`, `K`/`Rt4`, `MC`; targets generated by
`gen_targets.py`, `gen_switch.py`). Each configuration runs in its own JVM (`-Xms1g -Xmx1g`, G1): 2.5 s
warm-up, 8 timed rounds of 300 ms, 3 forks; ns/call is the median over forks of each fork's median
round; bytes/call from `ThreadMXBean.getThreadAllocatedBytes`. POLL is the number of distinct closure
classes reaching the measured site (1, 2, 8). Every variant of a configuration returns the same checksum
(`check` column in `results-summary.md`).

### Results (ns per closure call / bytes allocated per call)

**P1/P2 — HOF over `List Int` applying `f : Int -> Int` (captures a long); the output list cell (24 B)
is in every row.**

| POLL | D | L0 today | L1 AOT+iface | L2 indy | L3 MH | L4 base class | L5 defunc. | L6 switch |
|---|---|---|---|---|---|---|---|---|
| 1 (known lambda) | 3.77 / 24 | 17.30 / 96 | 3.94 / 24 | 3.93 / 24 | 90.9 / 55 | 3.90 / 24 | 3.85 / 24 | 4.53 / 24 |
| 2 | | 17.55 / 96 | 3.92 / 24 | 3.93 / 24 | 83.3 / 55 | 3.91 / 24 | 3.83 / 24 | 4.54 / 24 |
| 8 (P2, unknown origin) | | 17.71 / 95 | 4.65 / 24 | 4.66 / 24 | 83.9 / 55 | 4.29 / 24 | 3.88 / 24 | 4.50 / 24 |

**P3 — partial application of `add3 : Int -> Int -> Int -> Int` through a function value.**

| sub-pattern | D | L0 | L1 | L1s (typed PAPs) | L2 | L3 | L4 |
|---|---|---|---|---|---|---|---|
| `((f a) b) c` | 1.55 / 0 | 40.6 / 222 | 66.9 / 222 | 21.1 / 134 | 52.3 / 222 | 64.6 / 430 | 32.7 / 206 |
| `(f a b) c` | 1.35 / 0 | 28.8 / 174 | 26.7 / 166 | 13.7 / 102 | 29.8 / 166 | 71.0 / 430 | 13.7 / 102 |
| `f a b c` (saturated) | 1.33 / 0 | 17.8 / 110 | 1.32 / 0 | 1.46 / 0 | 1.35 / 0 | 4.68 / 0 | 0.69 / 0 |
| `adder k x` (over-application, stage hint 1) | 1.31 / 0 | 28.8 / 150 | 1.29 / 0 | 1.43 / 0 | 1.32 / 0 | 43.0 / 224 | 0.70 / 0 |

Under-application is the one place a class per target does not help by itself: the generic PAP holds a
boxed prefix and saturation re-enters the target through its boxed entry. Typed PAP classes (L1s) halve
it; L4's virtual boxed entries get the same for `(f a b) c` without extra classes.

**P4 — kernel `foldl` callback `f : Int -> Int -> Int` (zero captures), 1000 elements.**

| POLL | D | L0 | L1 poly | L1 typed | L2 poly | L2 typed | L3 typed | L4 poly | L4 typed |
|---|---|---|---|---|---|---|---|---|---|
| 1 | 1.13 / 0 | 12.40 / 80 | 5.43 / 32 | 1.13 / 0 | 5.43 / 32 | 1.13 / 0 | 1.68 / 0 | 1.65 / 16 | 1.13 / 0 |
| 8 | | 12.72 / 79 | 8.19 / 31 | 1.91 / 0 | 8.26 / 31 | 1.93 / 0 | 1.84 / 0 | 3.52 / 31 | 1.62 / 0 |

"poly" is today's `ListOps.foldl` shape (boxed head and accumulator, generic apply of two arguments);
"typed" is a `foldl_Int` kernel variant (L1/L2: one `instanceof Fn2_JJ_J` per kernel call, then a typed
loop; L4: `call_JJ_J` with no check at all).

**P5 — 1000 records `{ handler : Int -> Int, v : Int }` built once, handlers applied.**

| POLL | L0 | L1 | L2 | L3 | L4 | L5 | L6 |
|---|---|---|---|---|---|---|---|
| 1 | 14.45 / 72 | 0.56 / 0 | 0.55 / 0 | 12.45 / 0 | 0.55 / 0 | 0.53 / 0 | 1.76 / 0 |
| 2 | 14.60 / 72 | 0.72 / 0 | 0.72 / 0 | 12.66 / 0 | 0.90 / 0 | 0.54 / 0 | 1.84 / 0 |
| 8 | 15.73 / 71 | 3.49 / 0 | 3.54 / 0 | 11.54 / 0 | 2.24 / 0 | 1.70 / 0 | 2.58 / 0 |

**P6 — recursion through a closure (depth 100), P7 — curried function in a loop, P8 — `sortWith`
comparator (merge sort, 1000 elements), P9 — `filter` predicate with a Bool result.**

| pattern | D | L0 | L1 | L2 | L3 | L4 | other |
|---|---|---|---|---|---|---|---|
| P6 self-capturing `go` | 2.25 / 0 | 26.0 / 86 | 1.95 / 0.2 | | | 1.96 / 0.2 | |
| P6 mutual pair (group) | 0.40 / 0 | 23.8 / 89 | 0.85 / 0.5 | | | 0.83 / 0.5 | |
| P7 `(adder i) j` | 1.46 / 0 | 10.66 / 86 | 1.42 / 0 | 1.67 / 0 | 35.4 / 166 | 1.41 / 0 | |
| P8 poly kernel (boxed elements) | | 23.3 / 51 | 12.2 / 2.8 | | | 5.56 / 2.8 | |
| P8 `sortWith_Int` kernel (long[]) | 2.57 / 1.8 | | 3.02 / 1.8 | | | 2.80 / 1.8 | |
| P9 POLL 1 | 2.56 / 5.7 | 14.36 / 62 | 2.54 / 5.7 | 2.54 | 69.5 / 37 | 2.54 / 5.7 | L4z (raw boolean) 2.54, L5 2.54 |
| P9 POLL 8 | | 13.79 / 60 | 4.20 / 3.6 | 4.10 | 67.8 / 35 | 3.20 / 3.6 | L4z 3.22, L5 2.88 |

P6 self capture is `this` in L1/L4 (no field); the group is two classes with one non-final field each,
written after both are allocated (as `papCreateGroup` does). Bool results: returning the boxed
`Boolean.TRUE/FALSE` constants costs nothing measurable against a raw `boolean` (L4 vs L4z), so keeping
Bool boxed at closure boundaries (REP_CLOSURE_001) costs nothing on the JVM either.

**Part 1(f) — MethodHandle paths (no pollution, 1000 calls of `x + k`; `RA-method/results-extra-summary.md`).**

| path | POLL 1 | POLL 8 |
|---|---|---|
| direct static call | 1.89 / 0 | 1.90 / 0 |
| `invokeExact` on `static final` handle | 1.91 / 0 | 1.91 / 0 |
| `MutableCallSite.dynamicInvoker()` in `static final` | 1.84 / 0 | 1.81 / 0 |
| typed interface call (L1 shape) | 2.42 / 0 | 2.72 / 0 |
| `invokeExact` on a handle in an instance field | 4.39 / 0 | 4.35 / 0 |
| `(Object[])Object` spreader (Eco today's entry shape) | 7.44 / 48 | 7.43 / 48 |
| `insertArguments` per call + invoke (PAP by MH) | 31.8 / 152 | 32.0 / 160 |
| `invokeWithArguments` | 54.8 / 248 | 55.7 / 248 |

The field-handle figure is the best case: in P1/P5/P9, where the JVM has also seen the other lowerings'
handles, the same `invokeExact` costs 12–90 ns.

### Per-lowering properties

| | L0 today | L1 AOT + iface | L2 indy | L3 MH | L4 base class | L6 class per shape |
|---|---|---|---|---|---|---|
| inlined at a monomorphic site | no (`invokeBasic`, receiver not constant) | yes | yes | no | yes | no (switch > 325 B) |
| megamorphic site | MH dispatch + array + boxes | guard + itable stub | guard + itable stub | LambdaForm, polluted | vtable stub, no guard | vtable + tableswitch |
| closure escape analysed away (P7) | no (86 B) | yes | yes | no (166 B) | yes | n/a |
| classes | 1 | 1 per target | 1 hidden per site, at run time | 1 + LambdaForms/species | 1 per target | 1 per shape (159 in the compiler) |
| bytecode per call site (beyond operands) | ~13 B (box, `invokestatic`, `checkcast`, unbox) | ~30 B and two stack-map frames (`instanceof`, branch, `invokeinterface`, generic arm) | ~30 B | ~40 B | 6 B (`checkcast`, `invokevirtual`) | 6 B |
| bytes per closure target | one `~entry` method (49–100 B of code) | class of ~250 B (`-g:none`), ~350 B in the jar | ~0 in the jar (synthetic method) + spun class | none | class of ~450–700 B (boxed bridge, `satN`) | one switch case |
| first-call cost per target | ~12 µs (`ldc MethodHandle`) | ~45 µs (class load from jar) | ~115 µs (spin + define + link) | `insertArguments` species | ~45 µs | ~0 |
| under-application | copy `Object[]` | generic `Pap` (or typed PAP classes) | generic `Pap` | `insertArguments` | generic `Pap`, virtual entries | generic `Pap` |
| over-application | loop in `apply` | loop; or split by stage hint | same | loop | loop; or split by stage hint | same |
| unknown arity | `apply(Object[])` | `Rt1.apply` | same | `invokeWithArguments` | `Rt4.apply` / `callN` | same |
| site passes raw long, slot boxed | n/a (all boxed) | guard fails → generic, which boxes | same | type check fails → generic | base `call_J_J` boxes, calls the target's boxed `call1` | same |
| raw/boxed result mismatch | n/a | generic unboxes | same | generic | base entry converts | same |

### Stack depth (constraint 10)

Non-tail recursion through a closure until `StackOverflowError`, `-Xss1m` (`StackDepth.java`):

| | direct | L0 today | L1 | L4 |
|---|---|---|---|---|
| cold (interpreted) | 11,357 | 1,172 | 4,906 | 11,140 |
| warm (compiled) | 13,117 | 4,308 | 59,023 | 11,805 |

Today every closure call adds `apply` + the LambdaForm frames + `~entry` to the stack, so recursion
through closures is 3–10× shallower than direct recursion. A virtual entry on a closure class costs one
frame (L4 matches direct); the interface default-method path adds a few when cold. All the generic
applies keep the over-application loop, so the number of stages does not deepen the stack.

## Start-up at Eco's scale

`RA-method/startup/`: N distinct closure targets, each created once and called once, in a fresh JVM;
"in-main" is the time for all N first calls. Variants: direct static calls (baseline); Eco today
(`ldc MethodHandle` of an `(Object[])Object` entry + `Closure.create` + `apply1`, class files generated
with the ClassFile API exactly as `EcoToJvmCall.cpp` emits them); one AOT class per target in the jar;
one javac lambda (indy) per target. Modes: plain (the JDK's default CDS only), AppCDS (dynamic archive
from a training run), AOT cache (`-XX:AOTCacheOutput`, JDK 25+). Median of 5 runs, ms
(`results-startup.md` has all N).

| N | mode | direct | Eco today | AOT class | indy |
|---|---|---|---|---|---|
| 1,000 | plain | 1.9 | 21.0 | 137.9 | 262.2 |
| 10,000 | plain | 21.2 | 124.6 | 540.3 | 1,146.5 |
| 20,000 | plain | 56.4 | 295.4 | 895.3 | 1,456.0 |
| 10,000 | AppCDS | 4.5 | 78.3 | 107.3 | 538.2 |
| 20,000 | AppCDS | 16.4 | 184.9 | 124.7 | 686.2 |
| 10,000 | AOT cache | 2.4 | 88.3 | 15.9 | 17.7 |
| 20,000 | AOT cache | 4.3 | 194.3 | 30.9 | 31.7 |

* Per target, cold: today ~12 µs, AOT class ~45 µs (verification is ~10% of it:
  `-XX:-BytecodeVerificationRemote` saved 40 of 385 ms at N=10,000), indy ~75–115 µs. With AppCDS an AOT
  class costs ~6–11 µs, with the AOT cache ~1.5 µs, and both caches leave today's `ldc MethodHandle` cost
  (~9 µs) mostly in place.
* `-Djdk.internal.lambda.disableEagerInitialization=true` made no measurable difference (770 vs 800 ms at
  N=10,000 in the same session); it only moves non-capturing singletons into a `static final` (the GraalVM/CDS mode).
* Classes load lazily, so the cost is per target *created*, not per target in the jar. Instrumenting
  `Closure.create` in today's compiler jar (`count-closure-targets.sh`) while it compiles
  `test/eco-system/src/HashTypedTest.elm`: **7,417 distinct targets**, 10.7 million closure creations and
  24 million applications in a 6.3–6.5 s run that loads 3,853 classes today. A class per target adds
  ≈0.33 s cold, ≈0.08 s with AppCDS, ≈0.012 s with an AOT cache — and the run then saves the argument
  arrays and boxing of 24 million applications.
* Jar size: a minimal closure class is ~250 B and ~350 B as a jar entry; 18,754 targets would add
  ~6.5–9 MB to the 18.4 MB jar, less the `~entry` methods that disappear. That is the most visible cost
  and the main reason to keep the classes small (no debug attributes, short names, `satN`/boxed bridges
  inherited where possible).
* L6 (one class per shape, 159 classes for the whole compiler) removes the class-loading cost but runs
  0.2–1.2 ns slower per call and never inlines the target, so a known lambda (P1 POLL 1, P5 POLL 1:
  1.76 vs 0.55 ns) loses most of the benefit. Keep it as the fallback if class count ever matters more
  than speed (e.g. a size-optimised profile).
* GraalVM native-image / CDS: AOT classes are ordinary classes — fully archived, reachable by static
  analysis, no reflection or run-time definition. Lambdas work in native-image (build-time spinning) and
  in the AOT cache, but not as well as plain classes in AppCDS (538 vs 107 ms). Handles in fields (L0,
  L3) are the worst case for native-image, where a non-constant `invokeExact` is not compiled to a direct
  call.

## Part 3: Eco's constraints, checked per lowering

| constraint | L0 today | L1 AOT + iface | L2 indy | L3 MH | L4 base class (recommended) |
|---|---|---|---|---|---|
| 1 generic apply for any closure, any count | yes | yes (interface defaults) | yes, but only through interface defaults: an LMF class can implement interfaces, never extend a base class | yes, `invokeWithArguments` | yes, in the base class |
| 2 `==` / `Debug.toString` / structural walks | `instanceof Closure` | `instanceof Fn`; toString must be checked before printing | proxy `toString` prints `X$$Lambda/0x…`: every printer must special-case `Fn` | yes | final `toString` "<function>", identity `equals`/`hashCode` in the base |
| 3 self capture / groups | `patchSelf` into `Object[]` | self = `this`; group fields non-final, written before publication | **no**: captures are constructor arguments of a class Eco cannot see; needs a mutable cell captured instead (an extra object and load) | bind a cell | self = `this`; group fields non-final, written before publication |
| 4 arity to 2,047, 255 parameter slots | `Object[]` | typed entries only for small arities; wider: `satN(Object[])`; constructors with > ~250 capture slots need `Object[]` captures | LMF limited by the 255-slot method type: wide closures need a fallback | 255-slot limit on handles | same as L1 |
| 5 interned zero-capture closures | `~clo()` static field | `static final INSTANCE` in the class | automatic (constant call site) | static field | `static final INSTANCE` |
| 6 determinism, no run-time code generation | deterministic; MH linkage at run time | deterministic, nothing spun | hidden class names and order vary per run; spun at first call | LambdaForms/species spun at run time | deterministic, nothing spun |
| 7 kernels call typed, create cheaply | `apply1..4`, `ofFn1..3` | `instanceof` + typed call; Java lambdas target the interfaces directly | same | `invokeExact` with type check | virtual `callN` and typed `call_*` with no check; kernel closures are anonymous subclasses (AOT, no spinning) or `ofFn*` wrappers |
| 8 `WideClosureArity2047Test`, 300-arity closures | yes | via `satN(Object[])` | fallback class needed | fallback needed | via `satN(Object[])` |
| 9 class-file writer | as today | needs class emission with fields, constructors, instance methods (shapes classes already do this) | additionally `CONSTANT_InvokeDynamic` (tag 18), a `BootstrapMethods` class attribute, the `invokedynamic` instruction and a dialect op | nothing new | same as L1 |
| 10 stack depth | 3–10× shallower than direct | ≈ direct when compiled | ≈ L1 | deep LambdaForm frames | ≈ direct |

Adding `invokedynamic` would be a contained change (a constant-pool tag, one class attribute, one
5-byte instruction whose stack effect comes from its descriptor, and a `jvm.invokedynamic` op carrying
the bootstrap and its static arguments). Nothing measured here needs it: LambdaMetafactory gives the
same steady state as AOT classes, costs more at start-up, and cannot express self/group capture or a
common base class.

## Recommended design

**One AOT-generated final class per closure target, extending an abstract base class whose virtual
entries carry both the typed fast paths and the always-correct generic fallback.** It is the javac
lambda proxy (Part 1 (e)) with a superclass instead of a bare interface, generated by `eco-jvmc` instead
of spun by LambdaMetafactory.

**Base class.** `eco.runtime.Closure` becomes `public abstract class Closure` (the name stays, so
`instanceof Closure` in structural equality, hashing and `Debug.toString` is unchanged):

```java
public abstract class Closure {
    public final int arity;                         // remaining arity of the current stage
    protected Closure(int arity) { this.arity = arity; }
    public abstract Object sat(Object[] a);         // exactly `arity` boxed args -> boxed result
    // Boxed entries, one per argument count. Base: Closure.apply(this, args) (under/exact/over).
    public Object call1(Object a) …  call2 … call3 … call4 …
    // Typed entries for the signatures in S. Base: box the raw arguments, callN, unbox/keep the result —
    // the "convert at the boundary by slot kind" rule, done by whichever side knows the kinds.
    public long   call_J_J(long a) { return (Long) call1(a); }
    public Object call_J_O(long a) { return call1(a); }
    public long   call_JJ_J(long a, long b) { return (Long) call2(a, b); } …
    public Closure pap(Object[] held) { return new Pap(this, held); }   // under-application
    public static Object apply(Object f, Object[] args) { … loop over stages, never recursion … }
    @Override public final String toString() { return "<function>"; }
    @Override public final boolean equals(Object o) { return this == o; }
    @Override public final int hashCode() { return System.identityHashCode(this); }
}
```

**Typed signature set S.** A signature is the stage's parameter kinds and result kind over J (Int,
`long`), D (Float, `double`), C (Char, `int`) and O (everything else, Bool included). The all-O
signatures need no typed entry: `callN` is already exact for them, and they are 73% of the compiler's
18,746 closure targets (kind census of the target methods in the current jar, captures included, 159
distinct signatures; `O_O`, `OO_O`, `OOO_O`, `OOOO_O` alone are 68%; the top 20 cover 94%).
S is the runtime's fixed set — every signature a typed kernel variant needs (`J_J`, `J_O`, `JJ_J`,
`JO_O`, `OJ_O`, `D_D`, `C_C`, `C_O`, `O_J`, `JJ_O` …) — plus, per program, up to ~32 more chosen by
`eco-jvmc` by the number of (site, target) pairs they serve, declared in a generated
`eco.program.Fn extends eco.runtime.Closure` that every program closure class extends. The bound keeps
vtables small (8 bytes per entry per loaded class: 32 entries × 7,417 classes ≈ 1.9 MB of metaspace);
a site whose signature is outside S uses `callN` with boxed arguments, which is still one virtual call
and no array.

**Closure class per target** (`<target>~C`, in the target's program class's package, no debug
attributes): `final`, extends `eco.program.Fn`; one field per capture at its kind (Bool boxed); a
constructor taking the captures; overrides `sat`, the boxed `callK` for its stage arity K ≤ 4 (unboxing
each argument by its own slot kind and boxing a raw result), and the typed entry for its signature when
it is in S. Each override is a few bytes that load the fields and `invokestatic` the existing typed
static method, so the `$cap` bodies, their direct calls and the stamps are untouched. Zero captures:
`static final <target>~C INSTANCE`, created when the class initialises (replaces `~clo()`; HEAP_033's
"permanent object per wrapper"). Self capture is `this` — no field, nothing to patch. A
`papCreateGroup` sibling capture is a non-final field written after every sibling is allocated and
before any escapes (`patchSelf`'s rule, CGEN invariants unchanged). Stage arity above 4: only `sat` and
generic apply. More than ~250 capture slots: the class keeps its captures in one `Object[]` field (the
wide case `WideClosureArity2047Test` exercises), so the constructor stays under the 255-slot limit.

**PAPs.** The generic `Pap extends Closure { final Closure fn; final Object[] held }` (remaining arity
`fn.arity - held.length`, applying it calls `fn.sat` with the concatenation; a PAP of a PAP flattens).
Where the compiler proves the target of an under-application (`papCreate` with arguments, a stamped
`papExtend`) and the site is hot or typed, `eco-jvmc` may emit a typed PAP class
`<target>~P<n>` implementing the remaining signature, and the target class overrides `pap` to return
it; L1s shows this halves the cost (40.6 → 21.1 ns, 222 → 134 B for one-at-a-time application). It is
an optimisation the compiler may decline, never a requirement.

**Call sites** (what `EcoToJvmCall.cpp` emits for `eco.papExtend`, by what the compiler proved):

| proved | emitted |
|---|---|
| stamped: one instance, saturating | `checkcast <target>~C`, `getfield` each capture, `invokestatic` the typed body (today's direct call; no virtual call) |
| remaining arity = N ≤ 4, saturating, signature in S | `checkcast Closure`, push raw arguments, `invokevirtual call_<sig>` |
| remaining arity = N ≤ 4, saturating, other signature | box the arguments the site holds raw, `invokevirtual callN`, unbox the result to the site's type |
| generic apply / segmentation unknown, N ≤ 4 | same `invokevirtual` as above: the base implementation is generic apply, so the site needs no guard and no arity check |
| N > 4, or not saturating | `Closure.apply(f, Object[])`; under-application through `pap` |
| over-application | split at the stage hint into successive `invokevirtual`s (already the native shape, CGEN_094); without a hint, `Closure.apply` loops |

No `instanceof` guards are needed: dispatch to the target's override **is** the guard, and every
mismatch (wrong arity, PAP, kind mismatch, erased-type-variable slot) lands in the base implementation,
which converts and takes generic apply — the native "guarded path" rule, implemented by the vtable.
The facts the compiler must supply are the ones it already supplies natively: the call kind, the
argument count, the site's argument and result kinds, and the stamp when there is one.

**Kernels.** Callback parameters stay `Object` in kernel signatures (the kernel ABI table and MLIR
declarations do not change) and are cast to `Closure` once per kernel call. Polymorphic kernels call
`f.call1/call2/call3` (boxed, no array: P4 poly 12.7 → 3.5 ns, P8 23.3 → 5.6 ns); typed variants
(`JsArray.map_Int`, a future `List.foldl_Int`) call `f.call_J_O`/`f.call_JJ_J` directly (P4 typed 1.6 ns,
P8 typed 2.8 ns, equal to a direct call when monomorphic). Kernels that create closures use anonymous
subclasses of small runtime helpers (`new Closure.Of1() { public Object call1(Object a) { … } }`): an AOT
class per kernel site, nothing spun. `ofFn1..3` can remain for convenience as one wrapper class per
arity. A runtime closure taking or returning raw values overrides the typed entry, which plays the role
of `setClosureParamKind`/`kindedEvaluator`.

**Start-up.** Ship the compiler with an AOT cache (`-XX:AOTCacheOutput` training on a representative
compile; JDK 25+) or at least an AppCDS archive: with it, a class per target is cheaper at start-up than
today's `ldc MethodHandle` (~1.5 vs ~9 µs per target). Without one it costs ≈5% of a mid-size compile.

## Risks

* **Jar size and class count.** ~18,700 classes and ~6.5–9 MB more jar for the compiler. Mitigations:
  minimal class bodies, short names, shared bridges; L6 (class per shape) as a size-optimised fallback.
* **Cold start without a CDS/AOT archive** (+≈0.3 s on a 6.4 s compile), and run-time first-call cost
  in short programs that create thousands of distinct closures.
* **Megamorphic kernel callbacks** remain ~1.5–3 ns virtual calls without inlining; only expansion at
  the call site (list templates with a known callee, which already exist) removes them. Typed PAPs and
  the choice of S are profile-sensitive tuning, not correctness.
* **Measurement limits.** No JMH; a loaded shared machine (±10%); micro-patterns in a 1 GB heap; the
  generic-path pollution is synthetic (eight classes per runtime, where a real program has thousands —
  megamorphic either way). The 7,417-target count comes from one program.
* **Correctness surface.** Captures written after allocation (groups) must stay before publication;
  every typed entry's base implementation must convert exactly as REP_CLOSURE_002 says; `sat` and the
  boxed `callK` of one class must agree with its typed entry. These are generated in one place
  (`eco-jvmc`), so a single test per signature kind covers them.

## Files

* `RA-method/part1/Lambdas.java`, `Lambdas.javap.txt`, `javap-evidence.txt` — Part 1.
* `RA-method/startup/` — `gen.py`, `GenMh.java` (Eco-today variant via the ClassFile API), `Clo.java`,
  `build.sh`, `run.py`; results in `results-startup.md`.
* `RA-method/bench/` — harness `Bench.java`, lowerings `C0` (L0), `Fn`/`Fns`/`Rt1` (L1/L2), `MC` (L3),
  `K`/`Rt4` (L4), `Sw` (L6, generated), patterns `P1`, `P3`–`P9`, `PM`, `Pollute`, `StackDepth`;
  `run_bench.sh`, `summarize.py`, `jit.sh`; results `results-raw.txt`, `results-summary.md`,
  `results-extra-*.{txt,md}`, `results-jit.txt`.
* `RA-method/count-closure-targets.sh` — distinct closure targets of a real compile;
  `RA-method/closure-kinds.py` — kind census of the closure targets in a compiled jar (`/tmp/jvm3/p03/m1.jar`).
* `RA-method/run-all.sh` — re-runs everything.

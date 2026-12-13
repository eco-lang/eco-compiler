# JVM kernel twins: the contract

Status: contract for sub-plan 07 (plans/jvm-phase4-07-kernel-twins.md), Java side written with
sub-plan 04 (2026-12-13). Decision G11 (plans/jvm-phase4-00-master.md): where generated code boxes a
primitive only to pass it to a kernel's `Object` parameter, or unboxes a kernel's `Object` result
only to use it raw, a kernel may offer a **twin**: the same kernel with those positions primitive.
A table generated from the kernel classes tells the lowering which twins exist; a `jvm` peephole
retargets the call. This is box/unbox cancellation across a call, not a second calling convention.

## 1. Naming

A twin of the public static kernel method `m` (owner `O`, descriptor `D`) is the public static method
of the same class

```
m$<P>_<R>
```

where `<P>` is one letter per parameter of the twin and `<R>` one letter for its result, with the
closure-signature letters of closures.md §3: `O` `Ljava/lang/Object;`, `J` `J` (Int), `D` `D`
(Float), `C` `I` (Char code point). The letters describe the **whole twin descriptor**, so the name
says which positions changed (those whose letter differs from `D`'s) and to which kind.

Examples: `String.foldl(OOO)O` → `foldl$OJO_J (Ljava/lang/Object;JLjava/lang/Object;)J`;
`JsArray.unsafeGet_Int(JO)O` → `unsafeGet_Int$JO_D (JLjava/lang/Object;)D`; `FNV.hash(O)J` →
`hash$C_J (I)J`.

Why this form:
- legal Java and JVM name; `$` appears in no public kernel method name (the generator checks), so it
  cannot collide with the typed-variant suffixes (`_Int`, `_Float`, `_Char`, `_typed_Int`, ...), which a
  twin keeps verbatim before the `$`, nor with the reserved-word escape (`new_` → `new_$...`);
- mechanical for the lowering: from `D` and the kinds it can cancel at the site it builds the name and
  the descriptor and looks them up; it never guesses;
- the same letters as the typed closure entries (`call_CJ_J`), so a twin's name reads like the
  callback entry it usually calls.

Rules on a twin (checked by the generator, §3): the original `m` exists in the same class, public
static, exactly one overload with the same parameter count; every position whose letter differs is
`O` in the original and `J`/`D`/`C` in the twin; at least one position differs; parameters and
results of the original that are already primitive keep their letter.

## 2. Semantics

1. **One implementation.** A twin and its original share their body: the boxed original delegates to
   the twin (unboxing a matching argument, boxing a primitive result) or the twin to the original.
   The self-test `jvm/test/kernel/KernelTwinsTest.java` compares every twin in the table with its
   original on shared inputs.
2. **Same result.** For every input the original accepts in which each changed argument position holds
   a box of the twin's kind (`Long`, `Double`, `ElmChar`) and (for a changed result) whose original
   result is a box of the twin's result kind, the twin returns the unboxed original result and has the
   same effects, in the same order. Exceptions are the same exceptions.
3. **Selection is safe by construction.** The lowering selects a twin only when the argument is a box
   of that kind made at the call site from a raw value of that kind, and the result twin only when the
   result's only use is an unbox of that kind (which in the original would throw on any other value).
   So a twin is never asked about an input outside rule 2, and needs no check of its own.

## 3. The table

Generated at build time from the compiled kernel classes by
`jvm/kernel/tools/KernelTwins.java` (a single-file Java program on the ClassFile API, run by the
pinned JDK's source launcher), target `jvm-kernel-twins` (depends on `jvm-runtime`):

```
java jvm/kernel/tools/KernelTwins.java build/jvm/eco-runtime.jar build/jvm/kernel-twins.tsv
```

`build/jvm/kernel-twins.tsv`, UTF-8, LF, tab-separated, one twin per line, sorted by (owner, name,
descriptor, twin name); lines starting with `#` are comments (the first states the format):

```
# eco kernel twins v1: owner name descriptor twin_name twin_descriptor
eco/kernel/elm/String	foldl	(Ljava/lang/Object;Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;	foldl$OJO_J	(Ljava/lang/Object;JLjava/lang/Object;)J
```

`owner` is the internal class name. The file is deterministic (same classes, same bytes); its hash
belongs in the jar-determinism story with the runtime jar's. The generator exits 1 (and writes
nothing) on a method named like a twin that breaks a rule of §1.

## 4. Selection (the `jvm` peephole, C++ owner)

At `invokestatic O.m D` with a row for `(O, m, D)`:
- the cancellable positions: argument i is cancellable to kind K when it is the result of
  `Rt.boxInt` (J) / `boxFloat` (D) / `boxChar` (C) (a box with other uses stays for them and the twin
  takes the raw value: a box has no observable identity, since no Elm operation and no runtime code
  compares boxed primitives by reference — `Structural`'s `a == b` is only a fast path to value
  equality); the result is
  cancellable to K when its only use is `Rt.unboxInt` / `unboxFloat` / `unboxChar` (or
  `Closure.resultJ/D/C`) of kind K;
- candidates: the rows of `(O, m, D)` whose changed positions are all cancellable, each to the twin's
  kind;
- choose the candidate with the most changed positions; ties by twin name (ASCII). None: no change;
- rewrite: drop the chosen boxes (pass the raw operand), call the twin, drop the unbox.
- **chains** (sub-plan 07): an argument is also cancellable to K when it is the result, used only
  here, of another kernel call that has a twin returning K whose own changed positions are
  cancellable (to a depth of 4): `Array.foldl` passes the inner `JsArray.foldl`'s result as the outer
  one's accumulator, and both become `foldl$OJO_J` with the value raw between them. The inner call's
  result is a box of K exactly when the outer's argument is (the same Elm accumulator type), so rule
  2 of §2 holds for both; the outer call's result still needs its unbox (or its own consumer chain).
- **Debug.log of a kernel result** (sub-plan 08 round; `Hashed.value`, `String.foldl`): the eco→jvm
  lowering of a two-operand `eco.dbg` whose value is `!eco.value` and whose type id names the Primitive
  Int, Float or Char in the module's `eco.type_table` unboxes the value and calls `Rt.dbg2J/D/C`. The
  unbox is then the result's only use, so the rule above selects the result twin
  (`FNV.value$O_J`, `String.foldl$OJO_J`). Sound because the type table is the program's own (the id
  is the value's Elm type, as the native printer reads it) and kinds are canonical (D4: an Int is
  always a `Long` when boxed), so the unbox cannot fail and prints the same text as `Rt.dbg2`. The
  lowering never guesses from anything else; a value already raw in SSA takes `dbg2J/D/C` directly.

## 5. The twins (Java side, sub-plan 04/07)

| Owner | Original | Twins | Census (E2E tier, before) |
|---|---|---|---|
| `eco/kernel/elm/String` | `foldl(OOO)O`, `foldr(OOO)O` | `$OJO_J`, `$ODO_D`, `$OCO_C` each | K1 `String.foldl` 7.09 M (static K1 135+4, K2 129+4) |
| `eco/kernel/eco/FNV` | `hash(O)J` | `hash$J_J`, `hash$D_J`, `hash$C_J` | K1 `FNV.hash` 3.16 M (static K1 128) |
| `eco/kernel/eco/FNV` | `value(O)O` | `value$O_J`, `value$O_D`, `value$O_C` | static K2 17; no run-time box (the Hashed holds its value boxed) |
| `eco/kernel/elm/JsArray` | `foldl(OOO)O`, `foldr(OOO)O` | `$OJO_J`, `$ODO_D`, `$OCO_C` each | K1 `JsArray.foldl/foldr` 10.3 K (static K1 116) |
| `eco/kernel/elm/JsArray` | `unsafeGet_Int(JO)O` | `unsafeGet_Int$JO_J`, `$JO_D`, `$JO_C` | `RJ JsArrays.get` 32.6 K E2E, 151 K compiler (static K2 78) |

A fold twin with a primitive accumulator calls the callback's typed fold entry (`call_CJ_J`,
`call_JJ_J`, `call_DD_D`, ...: closures.md §3.1, all in the runtime set R).

## 6. How the table reaches the lowering (sub-plan 07, C++ side)

- **In the runtime jar.** The `jvm-runtime` rule (`jvm/CMakeLists.txt`) compiles the classes, makes a
  first jar of them, runs `KernelTwins.java` on it into `classes/META-INF/eco/kernel-twins.tsv` (a copy
  goes to `build/jvm/kernel-twins.tsv`; target `jvm-kernel-twins` is an alias of `jvm-runtime`), and
  makes the final stored jar with fixed entry timestamps (`jar --date`): the same classes give the same
  jar, table included. A kernel source change rebuilds both.
- **eco-jvmc.** `--kernel-twins F` with F a `.tsv`, a jar holding the resource (a jar without it: no
  twins) or `none`; without the option, the `--bundle-runtime` jar's table when it has one, else no
  twins. So every host that bundles the runtime (`eco make --output=x.jar` in process, the JS and Java
  NativeDriver, the bootstrap's jar1/jar2/jar3) selects the twins of the runtime it ships, with no new
  option and no new file. A malformed table is an error naming the line.
- **Runners.** `run-jvm-e2e.js` reads the table from the runtime jar it runs against (else
  `build/jvm/kernel-twins.tsv`, else none), passes it to eco-jvmc and puts its sha256 into each jar's
  lowering stamp; `--no-kernel-twins` lowers without (A/B). `run-jvm-fixtures.js` and
  `test/jvm/lowering/run-lowering-tests.sh` pass their runtime jar; the latter also lowers and runs every
  program without twins and requires the same output. `jvm-box-census-static.py --kernel-twins`.
- **Checks.** `test/scripts/jvm-check-kernel-abi.sh` verifies every row's original and twin against
  the runtime jar's classes. Fixtures: `test/jvm/dialect/kernel-twins.mlir` (selection, hand-written
  table `kernel-twins-fixture.tsv`; compiler-shaped input with `kernel-twins-v1.tsv`, a copy of the real
  table), `test/jvm/lowering/kernel-twins.mlir` (runs with and without).

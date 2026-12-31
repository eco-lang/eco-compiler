# Where eco diverges from Elm 0.19.1

**Status: DRAFT.** Items marked *TODO* still need checking against the code or a decision.

eco aims to run Elm programs with the same results as the reference JavaScript compiler. In a
few places the reference behaviour is inconsistent, platform-dependent, or lets a value of one
type hold a value of another. In those places eco makes a deliberate choice instead of copying
JavaScript. This document lists every such choice, so they live in one place.

Three areas diverge so far:

1. **Int** is a real 64-bit two's-complement integer.
2. **Char** is exactly one Unicode code point, and its case mapping is the Unicode *simple* case
   mapping.
3. **Float** follows IEEE 754 consistently, including NaN, in every comparison path.

They share one principle:

> **Basic arithmetic is total.** Every `Basics` math function returns a value of its declared
> type for every input. It may return a *wrong answer* (wrapping, `x // 0 == 0`, NaN), but it
> never returns a value of a different type and never raises a runtime error.

Every divergence that a test shows lives in one E2E suite, `test/eco-divergence/`. Each test there
carries a `-- DIVERGENCE:` line saying how Elm behaves instead, and its CHECK lines are eco's
behaviour. Only the native harnesses run it; `test/scripts/run-elm-e2e.js`, which runs the
plain-Elm suites under stock Elm, leaves it out.
The other plain-Elm suites (`test/elm*`, including `test/elm-conformance` and
`test/elm-explorations`) hold only programs that behave the same under eco and Elm 0.19.1.
Divergences of the elm-explorations kernels (linear-algebra, webgl, test, markdown, benchmark) live
in `test/eco-divergence/` too: its `elm.json` lists those packages, and `eco/system` (a local
package) for HTML serialisation with `Html.Dom`.

---

## 1. Int: 64-bit, and never anything else

### Elm

Elm's `Int` is a JavaScript number, a double. This gives:

- **Int can hold non-integers.** `2 ^ -1` type-checks as `Int` and evaluates to `0.5`.
  This breaks the type system: the value is a Float at runtime.
- **Int can hold NaN and Infinity**, for example from `round (0/0)`, `floor (1/0)`, or
  `truncate` of a non-finite value. *TODO: list the minimal reproductions.*
- **Precision is 53 bits.** Above 2^53, integers are silently rounded.
- **`truncate` is 32-bit.** It compiles to `x | 0`, so `truncate 3e9 == -1294967296`, while
  `round`, `floor` and `ceiling` give the full 53-bit result.
- **Bitwise ops are 32-bit** (`Bitwise.and`, `shiftLeftBy`, and so on), while arithmetic is 53-bit.

### eco

- `Int` is `i64`, unboxed (see invariant REP_* on unboxed Int). Arithmetic wraps on overflow.
- `^` on Int is integer power. A negative exponent gives the truncation of the real result,
  never a fraction: `1 ^ e == 1`, `(-1) ^ e` is `-1` for odd `e` and `1` for even `e`, and every
  other base gives `0` (so `2 ^ -1 == 0` and `0 ^ -1 == 0`). This follows The Definition of
  Standard Elm, ruling A43; it is computed branch-free in `Elm::ecoIntPowNegative`
  (`runtime/src/allocator/IntArith.hpp`).
- `x // 0 == 0`, and `minInt // -1` wraps to `minInt` (CGEN_084, `elm-kernel/src/core/Basics.cpp`, `idiv`).
- `truncate`, `round`, `floor` and `ceiling` all return the full 64-bit result.
- Float → Int of NaN or ±Infinity, or of a value outside the i64 range: *TODO: decide the
  result.* Today `Basics::truncate` does `static_cast<long long>(std::trunc(x))`, which is
  undefined behaviour in C++ for those inputs. Suggested rule: NaN → 0, saturate to
  `minInt`/`maxInt`.
- Bitwise ops: *TODO: state whether they are 64-bit (likely) and note the difference from Elm's 32 bits.*

### Consequences for programs

Results agree with Elm for any integer that stays within ±2^31 (or ±2^53 for arithmetic).
Programs that rely on JS overflow behaviour, on 32-bit `truncate` used as a hash mix, or on
`Int` secretly holding a fraction will behave differently.

### `modBy 0` and `remainderBy 0`

Both are total and give `0`, in line with `x // 0 == 0` (decision D1 of
`plans/kernel-lib-bug-fixes.md`, CGEN_084). In Elm `modBy 0 x` crashes ("Cannot perform mod 0.
Division by zero error.") and `remainderBy 0 x` gives NaN in an Int. The inline lowering
(`eco.int.modby`, `eco.int.remainderby`) and the kernel fallbacks (`Basics.cpp`, `modBy`,
`remainderBy`) agree: a program that crashes in Elm gets a wrong answer in eco instead.
Pinned by `test/eco-divergence/src/ModByZeroKernelPathTest.elm` and `RemainderByZeroTest.elm`.

### Negative zero

eco's Int has one zero. Elm's Int is a JS number, so some integer results are `-0`:
`remainderBy 4 -4` and `modBy 4 -4` (JS `%` keeps the dividend's sign, and `modBy`'s sign fix-up
leaves a zero alone), `negate 0` and `0 * -1`. `-0` prints as `0` and `== 0` is `True`, so it shows
only through a Float: `1 / toFloat n` is `-Infinity` in Elm and `Infinity` in eco. Pinned by
`test/eco-divergence/src/IntNegativeZeroTest.elm`.

### Integer literals of 2^63 or more

An integer literal (written without `.` or an exponent) has type `number`, so it is an `Int` or a
`Float` depending on its use.

**Elm 0.19.1** reads the digits into a 64-bit Haskell `Int`, which wraps, and prints that value
into the JavaScript at either type: `9223372036854775808` used as a `Float` is
`-9223372036854775808` (checked 2026-12-17 with the toolchain's `elm` 0.19.1; `18446744073709551616`
is `0`).

**eco** (plans/eco-0.3.0-elm-exp-issue-fixes.md F3, decision D1):

- At type `Int` a literal is its digits modulo 2^64, read as two's complement, in decimal and
  hexadecimal, on every backend: `9223372036854775808` is `-9223372036854775808`,
  `0xFFFFFFFFFFFFFFFF` is `-1`, `18446744073709551616` is `0` (`compiler/src/Data/Int64.elm`;
  pinned by `compiler/tests/Compiler/Parse/NumberTest.elm` and
  `test/eco-divergence/src/HexLiteralNegativeI64Test.elm`).
- At type `Float` a literal is its exact value, however large, rounded once to the nearest Float
  (ties to even), natively, on the JVM and in JavaScript output: `9223372036854775808` is 2^63
  (`String.fromFloat` gives `"9223372036854776000"`), `0xFFFFFFFFFFFFFFFF` is 2^64 and
  `9007199254740995` is 2^53 + 4. The parser keeps the literal's text, canonicalization keeps what
  the `Int` loses (`Can.WideInt`, `Data.Int64.literalToFloat`), and the value is chosen where the
  literal's type is known.
- Natively and on the JVM that is at monomorphization, per specialisation (MONO_038): a
  `number`-typed definition used at both types is the wrapped Int in its `Int` specialisation and
  the exact value in its `Float` one, and a literal nothing fixes defaults to `Int` (MONO_028).
- JavaScript output has one value per definition, so it uses the type the type checker finds: the
  wrapped Int only where the literal's type is `Int`; otherwise its exact value, also where the
  type stays a `number` variable. So in JavaScript a `number`-typed definition used at `Int` is the
  exact value too, and `Debug.log "x" 9223372036854775808`, whose literal nothing fixes, prints
  `9223372036854776000` there and `-9223372036854775808` natively. (In JavaScript an `Int` beyond
  2^53 is inexact anyway.)
- The JavaScript-hosted compiler (Stage 1) cannot hold an `Int` that needs more than 53 significant
  bits. It accepts such a literal in an expression and gives it its exact value at `Float`; a use at
  `Int` stops monomorphization (native or JVM output) with `INEXACT INTEGER`, and JavaScript output
  gets the nearest double. In a pattern, which is always an `Int`, it is still the parse error
  `NumberInexactOnHost`. The native compiler holds every such literal exactly.

Pinned by `test/elm-conformance/src/LargeIntLiteralAtFloatTest.elm` (native, JVM, JavaScript),
`test/elm/src/LargeIntLiteralIntAndFloatTest.elm` (native, JVM: both types in one program), and the
unit tests `compiler/tests/Data/Int64Test.elm`,
`compiler/tests/Compiler/Monomorphize/LargeIntLiteralAtFloatTest.elm` (both engines) and
`compiler/tests/Compiler/LocalOpt/Erased/LargeIntLiteralTest.elm`.

---

## 2. Char: one code point, simple case mapping

### Elm

A `Char` is a JS string of one or two UTF-16 code units. `Char.toUpper` and `Char.toLower`
call `String.prototype.toUpperCase`/`toLowerCase`, which use the *full* Unicode case mapping.
That mapping can return **more than one code point**, for example `'ß'` → `"SS"` and `'ŉ'` →
`"ʼN"`. The result is still typed `Char`, so Elm has a Char that holds two characters. This
is another type-level hole of the same kind as `2 ^ -1`.

Case mapping also depends on the JS engine's Unicode version.

### eco

- A `Char` is exactly one Unicode scalar value (stored as a 32-bit code point).
- `Char.toUpper`, `Char.toLower`, `toLocaleUpper` and `toLocaleLower` use the Unicode **simple
  case mapping** (`UnicodeData.txt` fields 12–14). This is always one code point, and a
  character with no simple mapping maps to itself (`'ß'` → `'ß'`).
- The earlier table of 146 special cases, which tried to imitate multi-code-point results,
  is removed. *TODO: link the commit once reverted.*
- `String.toUpper`/`String.toLower` are not affected and keep full case mapping
  (`"ß"` → `"SS"`), because a String may change length. *TODO: confirm this is what the
  String kernel does.*
- The Unicode version is fixed by eco's tables, not by the host. *TODO: state the version.*

### Consequences

Only the roughly 100 code points whose full mapping is longer than one code point give
different results. For these, `Char.toUpper c` in eco equals what
`String.toUpper (String.fromChar c)` would give in Elm only when the latter has length 1.

---

## 3. Float: IEEE 754, consistently

### Elm's inconsistencies

Elm's Float follows IEEE 754 in some code paths and not in others. With `nan = 0/0`:

1. **A comparison's result depends on syntax.** Comparisons on values whose type is known to
   be a number compile to raw JS `<`, `>`, `==`, while others go through `_Utils_cmp` /
   `_Utils_eq`. Whether you write the operator directly, pass it as a function (`(<)`), or
   compare inside a polymorphic helper changes the answer for NaN. *TODO: give the minimal
   pair, literal vs non-literal.*
2. **`>` and `<` are not mirror images.** `_Utils_cmp` returns `LT` only when `a < b`, and
   otherwise returns `GT` unless the values are equal. So with NaN both `compare nan 1` and
   `compare 1 nan` are `GT`, and `a > b` is not the same as `b < a`.
3. **`compare` is not antisymmetric**, as a result of (2). `Dict`, `Set`, `List.sort` and
   `List.sortBy` assume a total order. With NaN keys, a `Dict` can lose entries, keep
   duplicates, or fail to find a key that is present. Sorts give an order that depends on the
   input order.
4. **`max` and `min` depend on argument order.** `max nan 1 == 1` but `max 1 nan == nan`
   (or the reverse, depending on how the `>` is written). *TODO: check the exact direction.*
5. **`NaN /= NaN`, but `(NaN, NaN) == (NaN, NaN)`.** Top-level `==` on Floats is JS `===`
   (IEEE: false for NaN), but structural equality in `_Utils_eqHelp` starts with an identity
   check (`x === y` on the *object*). So containers holding the same NaN object compare equal.
   The result depends on whether the two sides are the same heap object.

### eco

eco treats Float as IEEE 754 binary64 everywhere, and makes every comparison path agree:

- `==` and `/=` on Float follow IEEE: `nan == nan` is `False`, and `0.0 == -0.0` is `True`.
  This holds the same way at the top level and inside tuples, records, custom types, lists,
  `Dict`, and so on. Equality never takes a shortcut based on pointer identity for values that
  may contain a Float. *TODO: check `Utils.cpp` equality for an identity shortcut, and decide.*
- `<`, `<=`, `>`, `>=` follow IEEE: every comparison with NaN is `False`. This is the same
  whether the operator is applied directly, passed as a function, or used at a polymorphic
  type after monomorphization.
- `compare` must return an `Order`, so it cannot follow IEEE for NaN. *Proposed:* `compare`
  uses the IEEE 754 `totalOrder` predicate (−NaN < −∞ < … < −0 < +0 < … < +∞ < +NaN). That is
  antisymmetric and transitive, so `Dict`, `Set` and `sort` behave correctly with NaN keys.
  The cost is that `compare a b == EQ` and `a == b` can disagree for NaN and ±0.
  *TODO: decide; the current `compareUnboxableSlot` does `a.f < b.f ? -1 : 1` after an equality
  test, which copies Elm's asymmetry.*
- `max` and `min`: *Proposed:* NaN in either argument gives NaN (IEEE 754-2019
  `maximum`/`minimum`), so the result does not depend on argument order.
- `isNaN`, `isInfinite`, `sqrt`, `logBase`, `0/0` and so on behave as in C/IEEE. They give the
  same answers as JS, so nothing diverges there.

### NaN and constant extraction

The optimisation that lifts constant expressions to shared globals can turn two separately
built `(nan, nan)` values into one shared object. In Elm that changes the result of `==`,
because of the identity shortcut in item 5. Copying Elm exactly would mean the optimisation
changes program output.

eco's rule: **equality never depends on object identity**, so sharing a constant can never
change a result. Until the equality code is confirmed to follow that rule, constant
extraction stays disabled (it has never been switched on). *TODO: once the rule is
confirmed, add an E2E test (`(nan, nan) == (nan, nan)` is `False`, both shared and not).*

---

## 4. Other confirmed divergences

### 4.1 `==` on functions

Elm throws a runtime error ("Trying to use `(==)` on functions") unless the two operands are the
same function object. eco returns `True` for the same closure object and `False` otherwise
(`elm-kernel/src/core/Utils.cpp`, `eqHelp`, `Tag_Closure`), at any depth: functions nested in
records, custom types, `Maybe` and `Dict` values compare the same way. This is decided (D24 of
`plans/kernel-lib-bug-fixes.md`) and fits the total-functions principle, but a program that crashes
in Elm runs on in eco. The type checker does not reject it. Pinned by
`test/eco-divergence/src/FunctionEqualityFalseTest.elm`.

### 4.2 `Debug.*` under `--optimize`

Elm refuses to compile a program that uses `Debug` with `--optimize`. eco's native path accepts
it and keeps the output. `Debug.log` writes `label: value` into the program's output stream
(`design_docs/debug-log-ordering-policy.md`). Its ordering rules (D-1 and the rest) are a
guarantee specific to eco. *TODO: decide whether `--optimize` should also reject `Debug` on
the native path, for parity.*

### 4.3 `String.toInt` range

eco parses into 64 bits (`runtime/src/allocator/StringOps.hpp:1205`). Elm gives a JS number,
so values above 2^53 lose precision. *TODO: overflow behaviour (`Nothing`, or wrap?).*

### 4.4 Programs eco rejects that Elm compiles, and the reverse

Elm's rule is that a program which passes type checking and pattern-match checking compiles,
apart from `BAD MAIN` (a `main` of an unsupported type, or a recursive `main`), which Elm's
optimizer also reports. eco rejects some programs Elm compiles, and compiles one kind of program
Elm crashes on. Each rejection is reported as a condition of the program, not as a compiler bug
(`Builder.Reporting.Exit.isProgramCondition`). The programs are cases of the negative catalogue,
`compiler/tests/SourceIR/*FailsCases.elm`, which checks each title and stage
(`plans/sourceir-catalogue-test-logic.md`).

**Size limits, on every target.** Canonicalization rejects a function or lambda with more than
2047 parameters, a lambda whose parameters and captured variables exceed 2047 (HEAP_078,
`TOO MANY PARAMETERS`, `TOO MANY CAPTURED VARIABLES`), a constructor of more than 2040 fields and
a record of more than 2047 fields (HEAP_019, `TOO MANY FIELDS`). These are the runtime's heap
layouts (`Compiler.IR.Runtime.HeapLimits`); Elm has no such limits. (`LimitFailsCases`)

**Native backend only.** The native backend monomorphizes the whole program, making one copy of
each function per concrete type it is used at. Three kinds of program that Elm compiles fail
there, with the report titles shown; eco's JavaScript target compiles them as Elm does.

- *Polymorphic recursion* (`MONOMORPHIZATION ERROR`, "polymorphic recursion cannot be
  monomorphized"). A function that calls itself, through other functions, at a type that grows
  every turn would need infinitely many copies. Elm compiles it, and it runs, since every value
  is finite. Elm (and eco's type checker) allows it only through another annotated top-level
  function: inside its own body an annotated definition's name has exactly its annotated type,
  so a direct call of itself at another type is a `TYPE MISMATCH` in both. Example, which Elm
  compiles (`depth (Deeper 1 (Deeper [ 2 ] Nil))` is `2`):

  ```elm
  type Nested a
      = Nil
      | Deeper a (Nested (List a))

  depth : Nested a -> Int
  depth n =
      case n of
          Nil -> 0
          Deeper _ rest -> helper rest

  helper : Nested (List a) -> Int
  helper n =
      1 + depth n
  ```

  `depth` at `Nested Int` needs `helper` at `Nested (List Int)`, which needs `depth` there, then
  at `Nested (List (List Int))`, and so on. The solver rejects a program exactly when the set of
  copies has no end: when some type variable, followed from call to call around a cycle, comes
  back to itself inside a larger type (`Compiler.Monomorphize.Solver.PolymorphicRecursion`,
  MONO_055). Recursion at larger types that comes to an end compiles, however often a type grows,
  and so does a cycle that the program does not use, also one that only an unused local function
  leads to. A growing cycle in code that never runs still counts, and so does one that an unused
  `let` value leads to, since Elm works such a value out. The message names the functions of the cycle
  and the call at which the type grows. (`MonoFailsCases` "Polymorphic recursion",
  `test/eco-divergence/src/PolymorphicRecursion*`; the programs that end are
  `test/elm/src/PolymorphicRecursion*`)
- *A closure over the size limit after specialization* (`STAGE ARITY LIMIT`, HEAP_078). The
  limit above is checked again after monomorphization, where a captured polymorphic local
  function becomes one captured copy per type it is used at, so a closure within the limit in the
  source can exceed it. For example, 700 local identity functions each used at `Int`, `String`
  and `Float` inside one lambda give 2,100 captures. The report advises moving such functions to
  the top level. (`MonoFailsCases` "Closure stage limit")

**Ill-typed unannotated recursive groups, on every target.** Elm 0.19.1 accepts some ill-typed
groups of unannotated, mutually recursive functions; eco rejects them with `TYPE MISMATCH`.
Elm's constraint generation declares an earlier member's type variables inside a later
member's `let` constraint, which generalizes them, so a use of the earlier member inside the
group gets a fresh instance instead of sharing its type, against the Hindley-Milner rule for a
recursive group (members monomorphic within the group, generalized together afterwards). The
accepted programs are unsound. Example, which Elm compiles and whose output crashes
(`str.toUpperCase is not a function`):

```elm
f b =
    g b

g b =
    if b then
        let
            n =
                f False
        in
        Just (String.toUpper n)

    else
        Nothing

main =
    Html.text (Maybe.withDefault "" (f True))
```

`f`'s result is a `Maybe String`, which `g` then uses as a `String`. A well-typed group that
type-checks only if a member is used polymorphically inside its own group is rejected too; under
Hindley-Milner that needs a type annotation, and adding one makes the program compile.
(`TypeCheckFailsCases` "Unannotated recursive groups"; finding B3)

**The reverse: a program `elm make` crashes on.** In a module that exposes an unannotated
recursive group, Elm records annotations with too few quantified variables for every member
after the first, so another module that uses a later member crashes the compiler (`Map.!: given
key is not an element in the map`):

```elm
module A exposing (f, g)

f x =
    g x

g x =
    f x
```

A module using `A.g` crashes `elm make`; using `A.f` compiles. eco quantifies over every type
variable of each member's type and compiles both. (`compiler/tests/TestLogic/Type/CachedTypeInfoTest.elm`;
finding B1)

### 4.5 `Time.getZoneName` under a `TZ` that is not a zone id

Elm on node asks ICU for the zone, which names a `TZ` it cannot resolve oddly: a POSIX rule such
as `TZ=CET-1CEST,M3.5.0,M10.5.0/3` gives `Name "UTC"`, and a path such as
`TZ=:/usr/share/zoneinfo/Europe/Paris` gives `Name undefined`. eco (decision D30 of
`plans/kernel-lib-bug-fixes.md`) takes `TZ` as a `Name` only when it has the shape of an IANA id
or names a file under the zoneinfo directory, a path into that directory standing for the part
after `zoneinfo/`; otherwise it answers `Offset` with the current offset. So the two examples give
`Offset 60` (or `120` in summer) and `Name "Europe/Paris"`. (`TimeZoneNamePosixTzTest`,
`TimeZoneNamePathTzTest` in `test/elm-time`)

Timer delays follow Node: `Time.every` ticks at least 1 ms apart, and a NaN, infinite or
out-of-range (beyond 2^31 - 1 ms) delay of `Process.sleep` or `Time.every` is 1 ms. Unlike Node,
`Process.sleep 0` (and a negative delay) wakes at once rather than after 1 ms, so it stays a
yield. (`TimeEveryZeroIntervalTest`, `ProcessSleepNonFiniteTest`)

### 4.6 `Json.Decode.int` range

Elm reads every JSON number as a JS double, and `Json.Decode.int` accepts any number for which
`Number.isInteger` holds, of any size: `9223372036854775808` and `1e300` decode as `Ok` with a
double in the Int. eco accepts an integral number, written with a fraction or exponent or not
(`1.0`, `1e3`, `-0.0` give `1`, `1000`, `0`), only when it lies in the 64-bit range; any other
fails with `Expecting an INT`. This is decided (D24 of `plans/kernel-lib-bug-fixes.md`): eco's
Int cannot hold the value. `Json.Decode.float` and `Json.Decode.value` read such a number as the
same double as Elm. (`DecodeIntRangeTest` in `test/elm-json`; `JsonDecodeIntIntegralFloatTest`,
`JsonLargeUnsignedTest` in `test/elm-conformance`)

### 4.7 `elm/parser` integer literals beyond 64 bits

Elm's `Parser.int` and `Parser.number` accumulate the digits in a JS double, so a literal beyond
2^53 rounds (`0xFFFFFFFFFFFFFFFF` gives `Ok 18446744073709552000`). eco (decision D16 of
`plans/kernel-lib-bug-fixes.md`) keeps the low 64 bits of the value as a two's complement Int,
in every base: `0x7FFFFFFFFFFFFFFF` gives `Ok 9223372036854775807`, `0xFFFFFFFFFFFFFFFF` and 64
binary ones give `Ok -1`, `0x10000000000000000` gives `Ok 0`, and the decimal
`99999999999999999999` gives `Ok 7766279631452241919`. The kernel computes it unsigned
(`consumeBase`, `consumeBase16` in `elm-kernel/src/parser/ParserExports.cpp`), so the wrap is
well defined. A literal that fits in 64 bits reads as in Elm. (`ParserIntOverflowTest` in
`test/elm-parser`)

### 4.8 `elm/regex` case-insensitive matching

Both match a pattern over UTF-16 code units, as a JS regex without the `u` flag does (elm/regex
never passes it): `.` is one unit, so U+1F600 is two matches. With `caseInsensitive = True`, JS
compares the `toUpperCase` of each unit and never lets a non-ASCII unit match an ASCII one; eco's
engine (SRELL) uses Unicode simple case folding. They differ on a few characters: `s` matches
U+017F (long s), `k` matches U+212A (Kelvin sign) and `ß` matches U+1E9E in eco, and none of these
match in JS. (`RegexNonAsciiTest` in `test/elm-conformance`)

### 4.9 `==` on `Regex` values

Elm compares two values with `==` by walking their enumerable fields (`_Utils_eqHelp` in elm/core's
JS kernel). A `Regex` is a JS `RegExp`, which has none, so any two `Regex` values are equal in Elm,
whatever their patterns and flags: `Regex.fromString "a" == Regex.fromString "b"` and
`Regex.never == Regex.fromString "a"` are both `True` (read from the kernel source, not run on
node). eco interns compiled regexes by pattern and flags (decision D8 of
`plans/kernel-lib-bug-fixes.md`; `elm-kernel/src/regex/RegexExports.cpp`), so two `Regex`
values are equal exactly when they were built from the same pattern with the same `caseInsensitive`
and `multiline` options: equal patterns compare `True` as in Elm, different ones `False`. (The
interning is pinned by `regex-kernel/equal-pattern-and-flags-intern-to-one-id` in `test/kernel/RegexKernelTest.cpp`.)

### 4.10 Field order in `Debug.toString` of a kernel-built record

Elm's `_Debug_toAnsiString` prints a record's fields in the JavaScript object's insertion order.
Records that Elm code builds have their fields sorted by name, but a JS kernel may build one in any
order: elm-explorations/linear-algebra's `MJS.js` builds `Math.Vector4.toRecord`'s result as
`{ x, y, z, w }` and `Math.Matrix4.toRecord`'s column by column (`m11, m21, m31, m41, m12, ...`), and
Elm prints them in that order. eco lays out every record by field name (`computeRecordLayout`),
whoever builds it, and prints it in that order: `{ w = 4, x = 1, y = 2, z = 3 }`. The values are the
same; only the printed order differs. Pinned by `test/eco-divergence/src/LinearAlgebraRecordOrderTest.elm`.

### 4.11 A crash inside an elm-explorations/test test

elm-explorations/test's `Test.Runner` runs each test through `Elm.Kernel.Test.runThunk`, which in
JavaScript catches any exception and fails the test with "This test failed because it threw an
exception: \"<the exception's text>\"". Natively eco cannot catch (D8): `Debug.todo`, a runtime crash
or unbounded recursion inside a test ends the whole process, as it does anywhere else (exit 1 with
`Debug.todo: <msg>`, or SIGSEGV for the overflow). On the JVM `runThunk` catches them (ruling M1): a
crash fails the test with `Error: <msg>`, as in JavaScript; a stack overflow with node's
`RangeError: Maximum call stack size exceeded`; and `Debug.todo` with `Error: TODO: <msg>`, where
JavaScript's text also names the module and the region, which eco does not carry
(plans/eco-0.3.0-elm-explorations-05-test-kernels.md). Pinned by `test/eco-elm-explorations/src/`
`TestRunThunkTodoNativeTest.elm`, `TestRunThunkTodoCaughtTest.elm` and `TestRunThunkStackOverflowTest.elm`.

### 4.12 A crash inside a measured function of elm-explorations/benchmark

`Benchmark.LowLevel.sample n op` runs `op` n times inside a `try` in JavaScript: a `RangeError` (stack
overflow) fails the Task with `StackOverflow`, any other exception with `UnknownError <message>`, and the
benchmark ends as a `MeasurementError`. eco's kernels catch nothing, natively or on the JVM (its `ElmCrash`
is thrown only inside `Test.runThunk`, and a Task body never runs there): `sample` never fails, and a crash
in `op` (`Debug.todo`, a failed `case`) ends the program with the crash's own message and exit status 1, the
same on both backends. eco never builds `StackOverflow` or `UnknownError`; deep recursion in `op` behaves as
deep recursion anywhere else (5.9) (plans/eco-0.3.0-elm-explorations-06-benchmark-kernel.md, B3). Pinned by
`test/eco-divergence/src/BenchmarkCrashInThunkTest.elm`.

### 4.13 elm-explorations/markdown: a node tree from a CommonMark parser, not `marked`'s markup

`Markdown.toHtmlWith` in JavaScript is a virtual-dom widget: in a browser it renders the source with the
`marked` 0.3 bundled in the package and sets the result as its `div`'s `innerHTML`; `Html.Dom.htmlToString`
on the JS target writes only the empty `div` with the caller's attributes. Natively and on the JVM there is
no DOM and a node cannot hold raw markup (VDOM_005), so eco's kernel returns an ordinary virtual-dom tree,
`div` with the caller's facts and children built from a CommonMark parse (md4c natively, commonmark-java on
the JVM, both patched to agree; plans/eco-0.3.0-elm-explorations-07-markdown-kernel.md). The tree follows
marked's output shapes (newlines, list items, code classes, heading ids, table alignment, smartypants,
sanitize), so for most documents `htmlToString` prints marked's text; `test/scripts/marked-reference.js`
compares a case with marked. The differences, each pinned by a `test/eco-divergence/src/Markdown*Test.elm`
whose `-- DIVERGENCE:` line quotes marked's output:

- **Raw HTML is never markup.** With `sanitize = False` marked passes HTML blocks and inline HTML
  through; eco keeps them as text, which the writer escapes (`MarkdownRawHtmlTest`). With `sanitize = True`
  both escape it; an HTML block becomes a paragraph whose inline markdown is rendered, as in marked.
- **CommonMark, not marked's grammar.** Fences without `githubFlavored` (`MarkdownFencesWithoutGfmTest`),
  a multi-word fence info string (`MarkdownMultiWordFenceTest`), `***both***` nesting
  (`MarkdownStrongEmphasisTest`), block quotes separated by a blank line (`MarkdownAdjacentBlockquotesTest`),
  list looseness decided per list (`MarkdownMixedLooseListTest`), list item indentation
  (`MarkdownListIndentTest`), a backslash hard break (`MarkdownBackslashHardBreakTest`), a header-only table
  (`MarkdownHeaderOnlyTableTest`), and parentheses in a link destination
  (`MarkdownJavascriptLinkParensTest`).
- **No bare-URL autolinks.** marked's GFM mode links a bare URL; eco does not (`MarkdownBareUrlTest`).
- **Text, not source, in derived values.** A heading's `id` comes from its plain text
  (`MarkdownHeadingSlugTest`); an image's `alt` is its description's plain text (`MarkdownImageAltTest`);
  entity references are decoded into the text (`MarkdownEntityTest`).
- **Email autolinks are not mangled.** marked writes the address as random character references; eco
  writes a plain `mailto:` link (`MarkdownEmailAutolinkTest`).

`defaultHighlighting` has no effect, as in marked without highlight.js. On the JS target the package's own
kernel is used, unchanged (`test/eco-elm-explorations/src/MarkdownJsWidgetTest.elm`).

### 4.14 elm-explorations/webgl: WebGL never renders; `Texture.load` always fails

In a browser `WebGL.toHtml` / `toHtmlWith` is a virtual-dom widget that draws the entities into a live
`canvas` with a WebGL context, or shows an "Enable WebGL" link when there is none; `Texture.load` loads an
image. Natively and on the JVM there is no GPU and no DOM, so eco builds the values and renders nothing
(plans/eco-0.3.0-elm-explorations-08-webgl-kernel.md, decision D2):

- A `[glsl| |]` shader is an ordinary value: monomorphization turns it into a call of the kernel
  `Elm.Kernel.WebGL.shader` (before 0.3.0 the native build rejected every shader with
  `MONOMORPHIZATION ERROR`). Meshes, settings, options and entities are ordinary values too.
- `toHtml` is an empty `canvas` element with the caller's attributes: `Html.Dom.htmlToString` writes
  `<canvas width="400" height="300"></canvas>` (`test/eco-divergence/src/WebGLToHtmlCanvasTest.elm`). On
  the JS target the package's own kernel is used, and `htmlToString` writes the widget as a `div` with the
  attributes (`test/eco-elm-explorations/src/WebGLJsWidgetTest.elm`).
- `Texture.load` and `loadWith` fail with `LoadError` and do no IO; the program goes on. `Texture.size`
  cannot be reached, since no `Texture` exists. On node the package's JS kernel throws a `ReferenceError`
  (`Image` is undefined).
- `Debug.toString` or `==` of a `Shader` or an `Entity` sees eco's fields (the source and names, the
  entity's arguments), not the JavaScript objects Elm prints.

### 4.15 elm-explorations/test: `Html.map` of a primitive message over a tuple or record handler

`Test.Html.Event` decodes an event through `Test.Html.Internal.Inert.taggedEventDecoder`, which maps each
`Html.map` tagger over the handler with `Inert.mapHandler`: `Json.Decode.map f` for a `Normal` handler,
`Json.Decode.map (Tuple.mapFirst f)` for a `MayStopPropagation` / `MayPreventDefault` handler (from
`stopPropagationOn` / `preventDefaultOn`, a `( msg, Bool )` tuple), and a record lambda for a `Custom` handler
(from `Html.Events.custom`, `{ message, stopPropagation, preventDefault }`). The kernels make up the message
type there (`taggerFunction : Tagger -> (a -> msg)`), so `mapHandler` is compiled at an erased message
type: `Tuple.mapFirst` at the layout `tuple2:v:v`, the record lambda at `record:3:v:v:v`. The decoder,
though, built the tuple or record at its real type, `( Int, Bool )` with the Int unboxed. Compiled readers
use the static layout only (HEAP_046, MONO_029), so the Int is read as a pointer. In JavaScript every field
is a value and the test passes.

So `Html.map f` over a `stopPropagationOn`, `preventDefaultOn` or `custom` handler whose own message (the decoder's,
before the map) is an `Int`, `Float` or `Char` fails: natively a SIGSEGV (the tuple case) or an assertion in
`spliceArgsForSaturatedCall`, which is handed the raw Int as a closure argument (the record case); on the
JVM a `ClassCastException` (the tuple's shape class `Tuple2JO`, or the record's `RecordJO2`, cast to the
all-`Object` `Tuple2OO` / `RecordO3` the reader expects). A custom-type, `String` or other boxed message
works, as does `Html.Attributes.map` over the same handlers (HtmlAsJson's kernel composes those taggers
and reads each value's kind), and `Html.map` over an ordinary `on` / `onClick` handler of any message
type (the Json kernel applies the tagger itself, at the message's own kind; plans/eco-0.3.0-elm-exp-issue-fixes.md
F5). The real fix, forwarding `Inert.mapHandler` to HtmlAsJson's kind-aware mapping, needs a
package-definition-to-kernel override that eco does not have; it is an open defect (D2, plans/eco-0.3.0-elm-explorations.md
Part 6). Pinned by `test/elm-explorations/src/TestHtmlEventMapPrimitiveHandlerTest.elm` (`-- XFAIL-NATIVE:`,
`-- SKIP-JVM:`; it passes in JavaScript).

---

## 5. Suspected divergences (not yet checked)

### 5.1 `String.fromFloat` and `Debug.toString` on Float

eco uses its own `formatFloatShortest`. JS has specific rules: exponent form at `1e21` and
above and below `1e-7`, `-0` printed as `"0"`, `"NaN"`, `"Infinity"`, `"-Infinity"`. Any
difference shows directly in program output. *TODO: compare against JS
`Number.prototype.toString` on a fuzzed corpus.*

### 5.2 `String.toFloat` parsing

JS `Number()` accepts some odd forms (`"0x10"`, `"Infinity"`, `".5"`, `"5."`, `"1e5"`, and
surrounding whitespace). Elm's kernel filters some of these. eco's C++ parser almost certainly
differs at the edges. *TODO: build an accept/reject table for both.*

### 5.3 Regex engine

eco uses SRELL (`elm-kernel/src/regex/`). Elm uses the host JS engine. Both aim at
ECMAScript syntax and both match UTF-16 code units (§4.8 has the one known difference, in
case-insensitive matching), but they may differ on Unicode property escapes, lookbehind and
`\w`/`\b` with non-ASCII input. Elm's behaviour itself depends on the browser version.
*TODO: decide which ECMAScript edition eco promises.*

### 5.4 JSON

Checked: `Json.Encode.encode` writes the text `JSON.stringify` writes (numbers as
`Number.prototype.toString`, NaN and ±Infinity as `null`, lone surrogates as `\udxxx`, the indent
capped at 10), objects keep JavaScript's key order, and `Json.Decode.int` accepts `1.0`
(`test/elm-conformance/src/Json*Test.elm`). An Int above 2^53 is encoded exactly, not rounded
(§1), and `Json.Decode.int` is limited to the 64-bit range (§4.6). A lone-surrogate escape such as
`"\ud83d"` decodes, as `JSON.parse` decodes it, to a String holding that one unit
(`test/elm-conformance/src/JsonDecodeLoneSurrogateTest.elm`).

### 5.5 Bitwise width

Elm's `Bitwise` is 32-bit (`shiftRightZfBy` is a 32-bit logical shift, and results are
signed 32-bit). If eco is 64-bit, hash functions ported from JS (FNV, murmur, and those in
elm-community packages) give different results. *TODO: confirm eco's width. Consider making
`Bitwise` 32-bit to match Elm, since it is used almost only for hashing and bit tricks
written against 32 bits.*

### 5.6 `Random`

`elm/random` seeds are built from Int and Bitwise operations. Both are 64-bit in eco, so
`Random.step` gives different sequences for the same seed than Elm does: `shiftRightZfBy 0` does not
cut a state to 32 bits, and products above 2^53 are exact. Programs and tests that hard-code seeds
and expect Elm's numbers break (`test/eco-divergence/src/RandomStepTest.elm`). `Random.generate`
starts from the clock, so it has no fixed numbers to compare. Depends on 5.5.

### 5.7 Unicode version of `Char` predicates

`Char.isUpper`, `isLower`, `isAlpha` and the rest use eco's fixed tables. In Elm they follow
the host JS engine. Linked to the Unicode version pin in §2.

### 5.8 Lone surrogates in String

eco keeps UTF-16 index semantics for `String.length`, `slice` and so on
(`design_docs/utf8-string-encoding-investigation.md`), so these match Elm. Lone surrogates are
the documented caveat: *TODO: state what `String.toList`, `Char.toCode`, `String.reverse` and
UTF-8 encoding (Bytes, I/O) do with them, compared with JS.*

### 5.9 Stack depth

Elm overflows the JS stack on deep non-tail recursion, at around 10k frames depending on the
engine, with a catchable `RangeError`. eco runs on the native stack: the limit is different
(usually far larger) and overflow is a hard crash (SIGSEGV). Programs can work in one and fail
in the other. *TODO: decide whether eco should detect stack overflow and report a clean error.*

### 5.10 Scheduler, Task, Cmd and Sub ordering

The order in which eco's scheduler runs Tasks, Cmds, subscriptions and `Process.sleep`
callbacks may differ from Elm's JS scheduler. It matters only for programs that depend on
that order (Elm does not guarantee it), but ported code can quietly rely on it. *TODO: list
what eco guarantees.*

---

## 6. Summary table

| Behaviour | Elm 0.19.1 (JS) | eco |
|---|---|---|
| `2 ^ -1 : Int` | `0.5` (a Float in an Int) | `0` |
| Int range | 53-bit, silent rounding | 64-bit, wrapping |
| `truncate 3e9` | `-1294967296` (32-bit) | `3000000000` |
| `x // 0` | `0` | `0` |
| `modBy 0 x` / `remainderBy 0 x` | crash / NaN in an Int | `0` / `0` |
| `1 / toFloat (remainderBy 4 -4)` | `-Infinity` (the Int is `-0`) | `Infinity` |
| `round (0/0)` | NaN in an Int | *TODO* (proposed `0`) |
| `Char.toUpper 'ß'` | `"SS"` in a Char | `'ß'` |
| `nan == nan` | `False` | `False` |
| `(nan, nan) == (nan, nan)` | `True` if same object | `False` |
| `nan < 1`, `nan > 1` | depends on syntax | `False`, `False` |
| `compare nan 1` / `compare 1 nan` | `GT` / `GT` | *proposed* totalOrder: `GT` / `LT` |
| `max nan 1` vs `max 1 nan` | differ | both NaN (proposed) |
| Dict/Set/sort with NaN keys | broken | correct (with totalOrder) |
| `(\x -> x) == (\x -> x)` | runtime error | `False` |
| `Debug.log` with `--optimize` | compile error | allowed, output kept |
| `String.toInt "9007199254740993"` | rounded | exact |
| `9223372036854775808` used as a `Float` | `-9223372036854775808` (the literal wraps) | `9223372036854775808` (exact, rounded once); as an `Int`, `-9223372036854775808` in both (1) |
| `Json.Decode.int` on `9223372036854775808` / `1e300` | `Ok` (a double in an Int) | `Err` (outside 64 bits) |
| `Parser.number` on `0xFFFFFFFFFFFFFFFF` | `Ok 18446744073709552000` (rounded) | `Ok -1` (low 64 bits) |
| `Regex` case-insensitive `s` against U+017F | no match | match (Unicode case folding) |
| `Regex.fromString "a" == Regex.fromString "b"` | `True` (any two Regex are equal) | `False` (equal only for the same pattern and options) |
| `Debug.toString (Math.Vector4.toRecord v)` | `{ x = .., y = .., z = .., w = .. }` (the kernel's insertion order) | `{ w = .., x = .., y = .., z = .. }` (sorted by name) |
| `Debug.todo` or a crash inside an elm-explorations/test test | the test fails ("threw an exception") | native: the process ends; JVM: the test fails (`Error: TODO: <msg>` without module and region) |
| `Debug.todo` or a crash inside the function `Benchmark.LowLevel.sample` measures | the Task fails with `UnknownError` (`StackOverflow` for a `RangeError`) | the program ends (native and JVM) |
| `Markdown.toHtml` | a widget rendering `marked`'s markup into `innerHTML` (empty `div` in `htmlToString`) | native and JVM: a node tree from a CommonMark parse, raw HTML escaped (4.13) |
| `WebGL.toHtml` | a live WebGL canvas (an "Enable WebGL" link without a context) | native and JVM: an empty `canvas` with the attributes; `Texture.load` fails with `LoadError` (4.14) |
| `Html.map` of an `Int`, `Float` or `Char` message over a `stopPropagationOn`, `preventDefaultOn` or `custom` handler, in elm-explorations/test | works | native: SIGSEGV or an assertion; JVM: `ClassCastException` (4.15, open defect) |
| `Bitwise` width | 32-bit | *TODO* |
| `Random` sequences for a seed | reference | *TODO* (may differ) |
| Deep recursion | `RangeError` at ~10k frames | larger limit, SIGSEGV |
| Polymorphic recursion that needs infinitely many types | compiles and runs | native: `MONOMORPHIZATION ERROR`; JS target: compiles |
| Closure of over 2047 parameters and captures after specialization | compiles | native: `STAGE ARITY LIMIT` |
| Function, closure, record or constructor over the size limits in the source | compiles | `TOO MANY …` (every target) |
| Ill-typed unannotated recursive group | accepted, may crash at run time | `TYPE MISMATCH` |
| Later member of an exposed unannotated recursive group used from another module | compiler crash | compiles |
| `Time.getZoneName` with `TZ=CET-1CEST,…` / `TZ=:/usr/share/zoneinfo/Europe/Paris` | `Name "UTC"` / `Name undefined` | `Offset 60` (or `120`) / `Name "Europe/Paris"` |
| `Process.sleep 0` | wakes after 1 ms | wakes at once (a yield) |

## 7. Open items

- Float → Int conversion of NaN, Infinity and out-of-range values (currently C++ UB).
- `compare` on Float: totalOrder or not.
- Remove any identity shortcut in structural equality, then allow constant extraction.
- Add E2E tests for every row in the table above.
- Bitwise op width.
- Pin the Unicode version.
- `Debug` under `--optimize` on the native path.
- Every suspected item in §5: check it, then move it to §4 or delete it.
- Polymorphic recursion on the native backend: whether any of it could be compiled instead of
  rejected (for example by boxing the recursive calls).

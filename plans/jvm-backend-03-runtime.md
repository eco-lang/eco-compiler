---
status: done
updated: 2026-12-12
---

# JVM backend 03 — Java runtime core

Parent: [jvm-backend-00-master.md](jvm-backend-00-master.md) (decisions D4, D5, D8, D9).
Research: `design_docs/jvm-backend/lowering.md` §1; `design_docs/jvm-backend/kernels-and-platform.md` §1.4; theory
`value-representation.md`, `design_docs/jvm-backend/closures-and-calls.md`.

## Goal

The Java classes generated code and kernels stand on: value classes, closures and generic apply,
structural equality and comparison, the typed debug printer with its type table, crash handling
and the program entry. Package `eco.runtime`, under `jvm/runtime/src`.

## Interface the lowering targets

This list is the contract with sub-plan 05. Names and descriptors are fixed here; changing one
needs the master's agreement. All methods are `public static` unless a class is named as a value.

**Values** (all `final`, fields `public final`):
- `Empty` — `Empty.INSTANCE`.
- `NullCons` — `int tag`; `static NullCons of(int tag)` interned.
- `Cons` — `Object head; Object tail`.
- `Tuple2` — `Object a, b`; `Tuple3` — `Object a, b, c`.
- `Record` — `Object[] fields` (slot order as the compiler's layout: the projection index is the
  slot).
- `Custom` — `int tag; Object[] fields`.
- `ElmChar` — `int code`; `static ElmChar of(int)`. Boxed Int is `Long`, Float `Double`, Bool
  `Boolean.TRUE/FALSE`.
- `Closure` — see below.

**`eco.runtime.Rt`** (helpers the lowering calls with `invokestatic`):
- Construction: `cons(Object,Object)Cons`, `tuple2`, `tuple3`, `record(Object[])Object`
  (returns `Empty.INSTANCE` for length 0), `custom(int,Object[])Object` (never called with zero
  fields; asserts).
- Tags: `getTag(Object)I` with native numbering (Custom tag; `TRUE` 1; `FALSE` 0; `NullCons`
  index; `Empty` 0xFFFD).
- Boxing: `boxInt(J)Object`, `boxFloat(D)Object`, `boxChar(I)Object`, `boxBool(I)Object`,
  `unboxInt(Object)J`, `unboxFloat(Object)D`, `unboxChar(Object)I`, `unboxBool(Object)I`.
- Equality/order: `valueEq(Object,Object)I` (structural, R3 §6: identical reference → true even
  for NaN-holding objects; IEEE for Floats; Dict special case; functions compare false),
  `compare(Object,Object)Object` returning the Order constructor, `cmp3(Object,Object)I`.
- Arithmetic with Elm semantics that are not one JVM instruction: `intDiv`, `intModBy`,
  `intRemainderBy` (zero divisor → 0), `intPow`, `floatRound` (JS `Math.round`), `floatToInt*`
  as R1 §2.1, `floatCmpOrder`, `tan` as sin/cos, `charFromInt` (U+FFFD clamp), string intrinsics
  (`stringAppend`, `stringLength`, `stringFromInt`, `stringFromFloat`, `stringCmpOrder`,
  `stringCmp3`), `listAppend`. The exact list is whatever the census (sub-plan 02) shows; each
  has the eco op name in its Javadoc.
- `crash(Object msg)` → prints `Elm runtime error: <msg>` to stderr as native does and exits 1
  (R3 §3 "Crash").
- `dbg(Object[] values, long[] typeIds)V` — the `eco.dbg` op.

**`Closure`**: fields `MethodHandle entry` (type `(Object[])Object`), `int arity` (stage arity),
`Object[] applied` (length = applied count; never mutated after publication).
- `static Object create(MethodHandle entry, int arity, Object[] captured)`.
- `static Object apply(Object closure, Object[] args)` — the one generic apply:
  fewer than remaining → new closure with copied slots; exactly → call entry; more → saturate,
  then apply the result to the rest (R1 §8.4, design_docs/jvm-backend/closures-and-calls.md "Applying a closure").
  Convenience overloads `apply1..apply4` may exist but all route through the same logic.
- `static void patchSelf(Object closure, int slot, Object value)` — only for
  `self_capture_indices` and `papCreateGroup` wiring, before the closure escapes.
- Arguments and results cross `apply` boxed per D4 (`Long`, `Double`, `ElmChar`, `Boolean`). The
  generated generic entry unboxes to the typed method and boxes its result; kernels that build
  closures over Java lambdas use `Closure.ofFn1/2/3(...)`.

**`TypeTable`**: `static void register(...)` called once from the program's static initialiser
with the serialised `eco.type_table` (types, fields, ctors, func_args, strings, type_meta).
The serialised form is decided **in this phase** together with the printer and written into
`design_docs/jvm-backend/lowering.md §5`; sub-plan 05 emits exactly that. Prefer one
string constant (or a few, each under the 65,535-byte modified-UTF-8 limit) decoded at start-up
over thousands of bytecode instructions.

**`EcoMain`**: `static void run(MethodHandle programMain, String[] args)`: runs the generated
`main` on a thread with a large stack (configurable via system property `eco.stack.mb`, default
generous), flushes output, maps an uncaught `StackOverflowError` to a clear message and a
non-zero exit, and exits with the recorded exit code (default 0). For a worker `main` it hands
the returned program value to the platform (sub-plan 06); for a plain value it just returns.

## Work

1. Value classes and `Rt` construction/boxing/tag helpers.
2. `Closure` and generic apply, with a self-test covering under/exact/over-saturation, multi-stage
   closures, and a closure returning a closure.
3. Equality and comparison (R3 §6), including the Dict-node rule (reserved tag 0xFFFF compares
   by in-order entries) and Float/NaN rules; self-tests.
4. Float formatting (`JsNumber.toString(double)`: JavaScript `Number.prototype.toString`,
   shortest round-trip digits, exponent forms `1e+21`, `1e-7`); `String.fromInt`; self-tests
   against a table of known JS outputs (include the cases in R2 §8).
5. The typed printer for `eco.dbg` / `Debug.toString` following R3 §5 exactly: read the C++
   printer cited there and port its logic, including how it consults the type table for
   constructor names, record field names, Bool/Unit, Dict/Set/Array special cases, Char and
   String escaping, nested parenthesisation, `<function>`. Output goes to the same stream as
   native (stderr; the runner merges streams), with the same line format `label: value`.
6. `TypeTable` format and decoder.
7. `EcoMain`, `crash`, exit-code handling.
8. Self-tests under `jvm/test/` (plain `main`s, exit non-zero on failure), wired into
   `jvm-selftest`.

## Constraints

- Java 27, no third-party code, no reflection on generated classes beyond `MethodHandle`s.
- No `equals`/`hashCode` overrides that structural code could come to depend on by accident:
  equality goes through `Rt.valueEq`.
- Every Elm-semantic helper cites its eco op or C++ reference (file:line) in a comment.

## Done when

`cmake --build build --target jvm-selftest` passes with tests for apply, equality, compare,
Float printing and the printer over hand-built values and a hand-built type table; the interface
above exists with those names; `design_docs/jvm-backend/lowering.md §5` is written.

## Owner and files

One agent. Owns `jvm/runtime/src/**`, `jvm/test/runtime/**`,
`design_docs/jvm-backend/lowering.md §5`.

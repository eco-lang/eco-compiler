---
status: not-started
updated: 2026-12-14
---

# Type-specialised `==` (design note)

Written for plans/native-perf-gaps-from-jvm-study.md P9.4 step 2: after P9.4, `==` on ja-roundtrip's decoded
result still costs about 5.5 ns of a 57 ns iteration, so the plan asks for this note. It is design only; doing it
needs its own plan, because it adds an invariant and amends CGEN_076.

## Where the time goes now

Profile of ja-roundtrip at 1 M after P9.4 (`Ok (Just row) == Ok (Just row)`, the row the same object on both
sides; `benchmarks/native-perf-loop.md` P9.4):

| part | share of the run |
|---|---:|
| `Elm_Kernel_Utils_equal` + `equalRespectingConstants` + `Utils::equal` (the kernel boundary, the deferred-pair vector) | 4.7 % |
| `eqHelp` (lean Custom front, two levels) + `eqUnboxableSlot` | 5.0 % |

The walk is now short; what is left is the fixed cost of the generic entry, plus one out-of-line call per level.
The JVM branch's profile (`valueEqTypes`) attaches the operands' type to `==` and C2 then reduces it to a few
compares (jvm-perf-diff.md, section E).

## Design

1. **The type on the op.** The front end puts the operands' monomorphic type on `eco.value.eq` as a type id
   from the program's type graph (the same ids Dynamic and the typed printers use). An op without one keeps
   today's lowering.
2. **Per-type comparison functions.** For each type that reaches a typed `eco.value.eq`, codegen emits one
   function `__eco_eq_<type id>(a, b) -> i1`, read-only and gc-leaf, that compares like `eqHelp` does for that
   type:
   - a custom type: the word tests first (word equality, HEAP_086 word tags, HEAP_085 null words), then the
     constructor, then each field by its static kind: Int and Char by value, Float with `fcmp oeq` (a NaN is
     unequal to itself, as `eqUnboxableSlot` has it), a boxed field by its field type's function;
   - a record or tuple: the same, field by field;
   - a type whose equality is by content, not by shape, calls the generic kernel: String (its forms, the
     Empty constant against a zero-length String), Bytes, List (cells and chunk views), Dict, Set, SeqDict,
     Array, Json.Value and JSON views (HEAP_093), Hashed and its views (HEAP_091), opaque kernel types,
     and every type whose values can mix boxed and unboxed fields for one field (containers built by
     different paths: `eqUnboxableSlot`'s mixed-kinds arm).
3. **Stack safety.** `eqHelp` bounds its recursion at depth 100 and defers deeper pairs (UTILS-05). A
   generated function for a recursive type takes a depth argument and calls the generic kernel past the same
   bound, so the C stack stays bounded.
4. **The lowering.** CGEN_076's first two arms (word equality, then `ptr_ind`) stay; the third arm calls
   `__eco_eq_<type id>` instead of `Elm_Kernel_Utils_equal` when the op carries a type. Small functions are
   inlined by LLVM.

## Invariants

- A new CGEN row: a typed `eco.value.eq` lowers to its type's comparison function, which must be
  observationally identical to `Elm_Kernel_Utils_equal` on every pair of values of that type; which types are
  compared by shape and which go to the kernel is listed in that row.
- CGEN_076 amended: the expansion is three arms, the third being the type's function or the kernel.
- Unchanged: `Pure`/`Commutative` on the op (the functions read immutable heap values and have no effects), and
  the `gc-leaf-function` rules for the callee.

## Tests

- An E2E program comparing every shape above at its type (equal, unequal, NaN fields, Empty against a
  zero-length String, tagged and nullable words, mixed kinds), whose output must match the JS backend and the
  untyped lowering (`ECO_TYPED_EQ=0`).
- A depth test: a recursive type nested deeper than 100 levels, equal and unequal at the bottom.

## Payoff (estimate)

About 3-4 ns of ja-roundtrip's 57 ns (the kernel boundary plus the calls per level), and the same per `==` on
any custom value of a shape type. Worth doing only together with other `==`-heavy workloads; measure the
suite's equality workloads (seqdict-equality, string-eq-*, ctor-*) before deciding.

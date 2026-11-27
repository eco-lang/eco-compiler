---
status: not-started
updated: 2026-11-27
---

# `Hashed T` as an unboxed two-word value

Outline only (2026-11-27). Explored while pausing `plans/can-type-interning.md` at Phase 2. Sibling:
`plans/hashed-self-hashing-constructors.md`, which reaches the same goal by a different representation.

## 1. Motivation

A `Hashed a` (eco/system `Hash`, HEAP_089) is a separate 24-byte `Tag_Hashed` heap object: header, u32
hash, u32 reserved, value pointer. Every `Hash.hashed` allocates one, every `Hash.value` is a load
through it, and a structure of `Hashed` parts has two objects per node.

A hash-consing benchmark emulating TypeTable (`local-dev/hashed-bench`, 3M fresh type builds and
interns; seconds, median of 3):

| variant | build | intern | total |
|---|---:|---:|---:|
| B: hash in a plain `Int` field, Elm arithmetic | 0.98 | 1.50 | 2.48 |
| B2: hash in a plain `Int` field, `Hash.hash` of an all-Int tuple | 1.04 | 1.49 | 2.53 |
| C: `Hashed Node` (kernel `Hash.hashed`) | 1.49 | 1.60 | 3.09 |
| C': as C, inline hash chain for a statically known constructor | 1.34 | 1.59 | 2.93 |

What C' still pays over B2: ~0.17 s of generic walker hashing of list and `Maybe` fields, ~0.11 s
allocating the wrappers, ~0.09 s reading through them while interning. This plan removes the last two:
no wrapper is ever allocated where the type is concrete.

## 2. Idea

Treat `Hashed T`, for a concrete `T`, the way `Int` is treated: an unboxed value.

- **SSA:** a pair of the hash (i32 or i64) and the value (`!eco.value`), as a value aggregate.
- **`Hash.hashed x`:** computes the hash (C''s inline chain when the constructor is known, the
  walker otherwise) and produces the pair. No allocation.
- **`Hash.value h` / `Hash.hash h`:** pick a component.
- **Heap:** a constructor, record or tuple field of concrete type `Hashed T` is two slots, the hash
  word and the value (`FieldInfo` gains `slot` and `width`; offsets stay compile-time constants).
- **Boxing:** into a real `Tag_Hashed` only where a boxed value is required: kernel calls, list
  elements and other kernel-built containers, erased type variables (MONO_003), closure captures.
  MONO_029 already makes all views of a value agree on concrete versus erased, as for `Int`.
- **ABI:** a `Hashed T` parameter or result crosses as two values, through the existing `$psplit`
  (parameters) and `$sret` (multiple results) promotions.

## 3. Existing machinery to reuse

- Value-level aggregates for constructors: `eco.make.custom`, `eco.project.custom` on aggregates,
  `eco.to_heap` / `eco.from_heap` (`GenerateMlir/Expr.elm` `generateCustomCreateValue`, scalar split).
- `$sret` / `$psplit` promotions (`Ctx.SretInfo`, `Ctx.PsplitInfo`); the benchmark's `build` already
  returns `( T, Int )` as two registers.
- The typed hash chain (`hashPlanFor`, `hashNodeOps`; `HashHashed` loads a stored hash inline) and
  C' (`local-dev/hashed-bench/cprime-*.patch`).

## 4. Hash-word encoding in a flattened slot

The hash word is a kind-00 slot holding an embedded-constant word: `ptr_ind` set, the 32-bit hash in
the `ptr` bits (3-42), a marker in the `padding` bits (53-63, zero in every well-formed `HPointer`
today). Collectors skip it unchanged (constant words are never traced). The generic readers learn the
marker: the value walker mixes `kHashed` and the hash and skips the next slot (the v5 hash of a
`Hashed`, so `Hash.hash` does not depend on the representation); `Debug.toString` prints only the
value slot; `eqHelp` compares the two words (equal exactly when the hashes are) and then the values.
Audit C++ readers that test `constant`/`ptr_ind` without comparing whole words.

## 5. Outline of the work

1. **Representation decision in codegen:** `Types.monoTypeToAbi` / layouts give `Hashed T` (concrete)
   the pair form; erased positions stay boxed.
2. **Heap layout:** slot-indexed layouts (`slot`, `width`) for constructors, records and tuples;
   construction emits two operands per `Hashed` field; projections read both slots.
3. **Construction and projection without allocation:** `Hash.hashed` → pair; flattened slot write;
   projection → pair; `Hash.value`/`Hash.hash` → components.
4. **Boundaries:** box at kernel calls, closure captures, polymorphic and erased positions, list and
   other kernel-known containers (first version: no flattening inside Maybe, Result, List, Task, Json,
   Http types).
5. **ABI:** `$psplit` / `$sret` for `Hashed T` parameters and results.
6. **Runtime:** marker word; walker, `eqHelp`, `Debug.toString`.
7. **Invariants:** HEAP_089 (where `Tag_Hashed` objects come from, the flattened form), the
   `HPointer` description and FORBID_HEAP_001 (a fourth kind of constant word), REP_HEAP_001 and
   REP_ABI_001 (a two-word representation); layout consistency tests.
8. **Measure** on `local-dev/hashed-bench` (target: C at or below B2) and on a self-compile if
   `Can.Type` uses `Hashed`.

## 6. Risks and open questions

- Size: comparable to the constructor-representation plans; every place that assumes one SSA value per
  Elm value must handle the pair or box it.
- Re-boxing at boundaries could cost more than the wrapper saved if a hot path crosses one per node;
  count boxings in the benchmark before going further.
- Generic list and `Dict` field hashing (the remaining ~0.17 s) is not addressed here; it needs the
  inline chain to loop over such fields.
- The step-1.4 TypeTable looks each type up once, so a stored hash gains little there (A 2.59 s vs
  B 2.48 s in the benchmark); the payoff is in structures hashed or compared many times (hash-consing,
  `Kv` keys, `==` fast reject).

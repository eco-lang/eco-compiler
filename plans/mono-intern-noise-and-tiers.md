---
status: not-started
updated: 2026-11-27
---

# MonoType interner: drop ⊤ provenance codes, bucket by tier

Outline plan, 2026-11-27. It follows `plans/kv-stores-and-interning.md`, whose gate G5 failed (§11.4
"Outcome"), and takes the two small ideas from that review that need no `MonoType` representation change.

## 1. Problem

The hash-cons interner (`IR/Mono/Intern.elm`) compares entries with exact `==` but buckets them by
`Mono.specHashOf`, the hash of the coarser spec key. The 5.0 census (`kv-stores-and-interning.md` §2.5) found:

- 392,729 entries, scan cost (Σ bucket² / entries) **45.2**, largest bucket 1,986;
- of 1,907,106 same-bucket pairs, **1,622,311 differ only in an `MVar` id**, **154,962 only in a ⊤ provenance
  code**, 41,178 only `number` vs `Int`; about 89,000 are true weak-hash collisions;
- `hashCons` is about 3.5 % of a cold self-compile's samples (~2.5 s): the ceiling for this plan.

Equality has three tiers, each finer than the next: layout key ⊂ spec key ⊂ exact `==`. The interner uses the
middle tier's hash for the finest tier's equality, so every noise variant of one spec lands in one bucket.

## 2. Part A: drop ⊤ provenance codes from `MonoType`

`LTop Int` carries a provenance code (`tkPoison`, `tkWiden`, ...). The module doc says it is "for counting only":
the spec key, `annoHash`, `annoKeyEq`, `annoCovers` and `eqModuloTopLabel` ignore it; only `==` sees it.

- **A.0 Audit the readers.** About 96 `LTop` sites outside `Mono.elm`, in `Store`, `Engine`, `Translate`,
  `Monomorphize`, `Intern`, `MemberArity`, `AbiCloning`, `MapTemplate`, `Borrow/LssFacts` and
  `Builder/Generate`. Confirm each code read feeds only a report: `topKindLabel` in `Monomorphize.elm` ~1820
  (a position report) and `MemberArity.classify` (`SetTop label`). Any reader that steers codegen or a key
  stops the plan here.
- **A.1 Make `LTop` nullary** (`LTop` instead of `LTop Int`). `unionAnno`'s "keep the lower code" rule and
  `normalizeTopLabels` disappear; `topOfKind` becomes `LTop`.
- **A.2 Keep the reports.** Where a report needs provenance, record it where the ⊤ is minted, in a report-only
  tally gated on its report flag (the pattern Phase 2 of the KV plan used), keyed by what the report prints.
  Reports that cannot be rebuilt that way lose their provenance column; list them and ask first.
- **Output:** neutral by construction for the compiled program (the code never reached a key or codegen, per
  A.0). Check the self-compile out.mlir with `cmp`. Report text changes are expected and listed.
- **Expected effect:** 155 K pairs leave the interner's buckets; `==` on types gets cheaper; one constructor
  argument less per ⊤.

## 3. Part B: bucket the interner by tier

- **B.0 Census.** Repeat the 5.0 census after Part A: scan cost and the pair breakdown. If the scan cost has
  fallen enough that `hashCons` drops below ~2 % of samples, stop here.
- **B.1 Tiered table.** The interner becomes spec-hash → small bucket of spec-equal classes → the noise
  variants of each class. A lookup finds the class with `eqKeySpec`, then scans only that class's variants with
  `==`. Within a class every pair differs only in noise (`MVar` ids, `CNumber`), so the inner scan is short in
  the common case. Measure the variant-count distribution in B.0 to confirm that.
- **B.2 Optional noise hash.** If B.0 shows large classes (many `MVar` variants of one spec), add a noise
  discriminator for the inner scan: the list of `MVar` ids in preorder, compared as a list, or hashed with
  `Hash.hash` once per insert (hashing rules: no Elm arithmetic). Prefer the list compare unless it measures
  slower.
- **B.3 `widenSets` memo.** Its scan cost was 99.3 (largest bucket 3,344). Apply the same tiering, or key it by
  the interned input object once the inner scans are cheap.
- **Output:** sharing never affects correctness (`Intern.elm` module doc), so output is neutral; `cmp` the
  self-compile out.mlir and `diff -r` `eco-stuff`.

## 4. Measurement and gates

- `benchmarks/fe-opt-loop.md` run after A and after B, fixed-input A/B against the previous binary.
- Targeted tests per step: `tests/Compiler/IR` (Mono, Intern), `tests/Compiler/Monomorphize`,
  `tests/Compiler/MonoOpt`; full gate at plan end.
- Flag a wall regression of ~5 % or more.

## 5. Risks

- A.0 may find a ⊤ code that reaches output (a key, a staging decision); then Part A stops and Part B goes on
  alone.
- The tiered table adds a level of indirection to every probe; if most buckets already hold one class, B costs
  more than it saves. B.0 decides.
- `MonoType`'s packed hash and `mixHash` stay as the accepted exception to hashing rule 1; this plan neither
  removes nor extends them.

## 6. Out of scope

The layout + annotation-vector decomposition of `MonoType`, and `Can.Type` interning
(`plans/can-type-interning.md`).

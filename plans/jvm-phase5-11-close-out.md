---
status: done
updated: 2026-12-13
---

# JVM phase 5 — 11: close-out

Parent: [jvm-phase5-00-master.md](jvm-phase5-00-master.md).

1. Invariants: new `JVM_STR_*` rows (forms, Empty, thresholds, hash, literals, edges, no
   `java.lang.String` values), rows for uncons fusion, hash slots, array and string templates,
   equality split; rewrite JVM_REP rows that say String is `java.lang.String`; JVM_PROFILE_001.
2. Docs: `design_docs/jvm-backend/strings-bytes-lists.md §1` (new), `design_docs/jvm-backend/strings-bytes-lists.md §4`, `design_docs/jvm-backend/strings-bytes-lists.md §4`; theory
   `backend/jvm-backend.md` and the value-representation page; `docs/jvm-backend.md`,
   `docs/testing.md`; READMEs under `jvm/`.
3. `design_docs/jvm-backend/strings-bytes-lists.md §1.1`: an "after phase 5" section.
4. Front matter and "As built" notes on every `jvm-phase5-*` plan.
5. A list for the user: differences from native, anything not done, open decisions.

## As built (2026-12-13)

1. **Invariants** (`design_docs/invariants.csv`): 15 new rows in a phase-5 section, JVM_STR_001 to
   JVM_STR_009, JVM_HASH_001, JVM_HASH_002, JVM_ARRAY_001, JVM_EQ_001, JVM_EQ_002, JVM_PROFILE_002; six
   rows corrected: JVM_REP_002 (no zero-length `EStr`/`ERope`), JVM_REP_004 (caches written after
   construction), JVM_SHAPE_003 (the `$H` subclass), JVM_SHAPE_005 (constructor classes are not final),
   JVM_KERN_004 (the cached String hash, slots), JVM_PROFILE_001 (pointer to JVM_PROFILE_002). No existing
   row said an Elm String is a `java.lang.String`.
2. **Docs**: new `design_docs/jvm-backend/strings-bytes-lists.md §1`; `design_docs/jvm-backend/values-and-shapes.md §2` (phase 5 amendment, §5.2, §5.6, §7,
   §9); theory `backend/jvm-backend.md` (profile, representation table, immutability, shapes, new
   sections on Strings and on hashing, templates and equality, tests, bootstrap, examples, references),
   `value-representation.md`, `kernels/elm-kernel.md`, `verification/codegen-tests.md`;
   `docs/jvm-backend.md`, `docs/testing.md`; READMEs `runtime/src/codegen/jvm/`, `jvm/runtime/`,
   `jvm/kernel/`. `design_docs/jvm-backend/strings-bytes-lists.md §4` and `design_docs/jvm-backend/strings-bytes-lists.md §1.1` already had their phase-5 sections;
   `design_docs/jvm-backend/strings-bytes-lists.md §4` and the native-vs-JVM benchmark results (removed from design_docs/ on 2026-12-15; in git history) belong to the measuring agent.
   `examples/benchmarks/README.md` needed no change.
3. Front matter and "As built" notes on all twelve `jvm-phase5-*` plans.
4. The list for the user: differences from native, what is not done, open decisions (in the close-out's
   report).

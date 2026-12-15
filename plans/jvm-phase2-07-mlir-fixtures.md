---
status: done
updated: 2026-12-13
---

# JVM phase 2 — 07: `.mlir` fixture suites on the JVM

Parent: [jvm-phase2-00-master.md](jvm-phase2-00-master.md) (T-MLIR, E3). Needs 01. Research:
`design_docs/jvm-backend/lowering.md §6`, `design_docs/jvm-backend/lowering.md` §6.2, `design_docs/jvm-backend/lowering.md §6`.

## Goal

A runner and manifest that state, for each of the 517 `.mlir` files, whether it runs on the JVM
and passes, or why it cannot.

## Work

1. `test/jvm/fixtures-manifest.tsv`: one row per file — kind (A executable, B verifier-negative,
   C native IR shape, D other), JVM status (`run`, `out`), reason when out (native IR assertions,
   native representation, hand-written `llvm.*`, span/cursor model, native tool flags). Seed it
   from `design_docs/jvm-backend/lowering.md` §6.2; nothing is dropped silently.
2. `test/scripts/run-jvm-fixtures.js`: port of the lit-style RUN-line handling of
   `CodegenIsolatedTest::runFixture` restricted to the JIT lines, and the **ordered** FileCheck
   matcher (the E2E matcher is unordered). For kind A: `eco-jvmc`, run, match in order, exit
   status as lit. For kind B: `eco-jvmc` must exit non-zero and print the expected diagnostic.
   Self-test compares the matcher with the C++ on every fixture's own expected text.
3. Burn down kind A tier 1 (about 154 measured) and tier 2 (about 43) using sub-plan 01's
   additions; each remaining failure is a lowering bug to fix or a manifest reason to record,
   with evidence.
4. The 97 span/cursor fixtures stay `out` in this phase with that reason; say in the manifest
   summary what would be needed.
5. CMake target `jvm-fixtures` (not in `full`); `test/jvm/lowering` fixtures stay under
   `jvm-lowering-test`.

## Done when

`jvm-fixtures` passes for every `run` row; the manifest summary (counts per kind and reason) is
in `design_docs/jvm-backend/lowering.md §6`, which answers requirement 5.

## Owner and files

One agent: `test/scripts/run-jvm-fixtures.js`, `test/scripts/jvm-fixtures/**`,
`test/jvm/fixtures-manifest.tsv`, `design_docs/jvm-backend/lowering.md §6`; lowering fixes go
through sub-plan 01's owner.

## Outcome (2026-12-12)

Done. `jvm-fixtures`: 235/235 run rows pass (198 kind A, byte-identical to native `ecoc -emit=jit`
apart from its banner; 37 kind B); 287 rows out with reasons (97 span, 190 native by construction);
`--self-test` agrees with the C++ harness on all 522 files. No lowering item outstanding (`eco.hash`,
the one found, was lowered by 01). Details and numbers: `design_docs/jvm-backend/lowering.md §6`.


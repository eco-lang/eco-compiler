---
status: done
updated: 2026-12-13
---

# JVM phase 3 — 10: close-out

Parent: [jvm-phase3-00-master.md](jvm-phase3-00-master.md).

1. Invariants: reword JVM_CGEN_002/005/007 for the dialect; new rows for the two dialect forms,
   the 1:1 emitter rule, the in-module reference check, shape classes (one per layout, key
   format), the factory rule and the Long-only-at-Int rule (F7), the accessor rule (F8),
   registration and fallback (F9), the `layout` attribute and its switch; replace JVM_REP_004
   ("heap fields uniformly boxed").
2. Theory: `backend/jvm-backend.md` (pipeline, dialect, shapes), `value-representation.md` (a
   JVM column or section), `backend/eco-dialect.md` (the `layout` attribute),
   `verification/codegen-tests.md` (dialect fixtures).
3. Docs: `docs/jvm-backend.md` (`--emit` stages, shapes), `docs/options.md` (the switch),
   `runtime/src/codegen/jvm/README.md`, `jvm/runtime/README.md`.
4. Native regression: `elm-tests`, then `full` with `ECO_HOME` unset; then every JVM gate and
   `jvm-bootstrap` once on the final tree.
5. Plan front matter and as-built notes; `design_docs/jvm-backend/strings-bytes-lists.md §4` complete, including what is out of
   scope (closure calling convention, JsArray) with the measured numbers.

## As built (2026-12-13)

1. **Invariants** (`design_docs/invariants.csv`, no row reordered): reworded JVM_CGEN_002 (frames through
   the dialect: stack form's empty-stack rule, stackify's one type per local, CodeBuilder's prologue and
   uniform frames), JVM_CGEN_005 (method size: the measures now in `jvm-stackify`; 52,455-byte largest
   method; the 220,020-byte rejection), JVM_CGEN_007 (determinism, thread-count independent); corrected
   JVM_CGEN_001 (the constant-pool retry is gone), JVM_LIST_001 (ListOps only without a direct callee),
   JVM_TEST_004 (fixture directories incl. `test/jvm/dialect`, reasons, 553/243/310), JVM_BOOT_001
   (phase-3 evidence) and the source paths of every row that cited the deleted `JvmFunction.cpp`,
   `JvmOps*.cpp` or `JvmLowering.cpp` (JVM_REP_001/002/003, JVM_CLOSURE_001/002, JVM_CGEN_003/004/006/008,
   JVM_DBG_001, JVM_E8_001). New: JVM_CGEN_010 (one pipeline, streamed per class), JVM_DIALECT_001 (two
   forms and their verifiers), 002 (the 1:1 emitter), 003 (in-module references vs trusted externals), 004
   (`jvm.goto` typing), 005 (stackify's contract), 006 (peepholes), JVM_SHAPE_003 (one class per layout,
   keys, MAX_TYPED_ARITY, registration, fallback), JVM_SHAPE_004 (the accessor rule and the guard),
   JVM_LIST_002 (direct list templates). JVM_CGEN_009, JVM_REP_004, JVM_SHAPE_001/002 were checked and
   left as they are.
2. **Theory:** `backend/jvm-backend.md` (lowering rewritten: the pipeline, the dialect's two forms, heap
   shapes, closures, frames, limits; the representation table; examples; references),
   `value-representation.md` (a short "On the JVM" section), `backend/eco-dialect.md` (the `layout`
   attribute: not derivable from operand types, why carrying it is sound, its verifier),
   `verification/codegen-tests.md` (dialect and lowering fixtures, the manifest's 553 files),
   `verification/program-tests.md` (the corpus as the net under typed sites), `backend/backend.md` and
   `workflow/bootstrap.md` (one sentence each).
3. **Docs:** `docs/jvm-backend.md` (`--emit` stages with a worked example run on the final tools, heap
   objects, targets, fixture counts, source checks, limitations), `docs/build-targets.md`
   (`jvm-dialect-tool`, `jvm-dialect-test`), `docs/options.md` (already had `projectionLayouts`; checked),
   `design_docs/jvm-backend/README.md §2` (§2.1: the direct templates), `design_docs/jvm-backend/lowering.md §6` (a phase-3 note),
   `design_docs/jvm-backend/values-and-shapes.md §2` (two stale sentences), `runtime/src/codegen/jvm/README.md` (the "layout is ignored" sentence);
   `dialect/README.md` and `jvm/runtime/README.md` were current. One comment in a native header
   (`Passes/EcoCaseDispatch.h`) named the deleted `JvmFunction.cpp`; corrected after the native run.
4. **Native regression:** `elm-tests` passed (918 + 22,566); `full` with `ECO_HOME` unset passed the first
   time (no stale cache file to rename); then every JVM gate and `jvm-bootstrap` once on the final tree, all
   green (`design_docs/jvm-backend/README.md §6.3` §12).
5. **Plans and report:** front matter on all eleven `jvm-phase3-*.md`; the master's "As built" (F1–F12 and
   acceptance 1–7 with evidence); the report completed (§9 the numbers traced to their logs, §10 bridge
   identity and size, §11 out of scope with numbers, §12 the close-out run, §13 known gaps).

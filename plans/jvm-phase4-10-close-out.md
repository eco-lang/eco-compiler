---
status: done
updated: 2026-12-13
---

# JVM phase 4 — 10: close-out

Parent: [jvm-phase4-00-master.md](jvm-phase4-00-master.md).

1. Invariants: closures (G1–G6), typed entries and the base fallback, PAPs, kernel callbacks,
   fixed families, arrays by kind, kernel twins, the census and allow-list, BOXES enforcement;
   rewrite JVM_CLOSURE_001/002 and whatever else the phase made false.
2. Theory and docs: `backend/jvm-backend.md`, `design_docs/jvm-backend/closures-and-calls.md` (a JVM section),
   `value-representation.md`, `docs/jvm-backend.md`, the READMEs, `design_docs/jvm-backend/values-and-shapes.md §2`, `design_docs/jvm-backend/closures-and-calls.md`.
3. Native regression (`elm-tests`, `full` with `ECO_HOME` unset), then every JVM gate and
   `jvm-bootstrap` once on the final tree. Never beside a heavy JVM job.
4. Plan front matter and as-built notes; `design_docs/jvm-backend/strings-bytes-lists.md §4` complete with what remains boxed and
   why.

## As built (2026-12-13)

1. **Invariants** (`design_docs/invariants.csv`, no row reordered, 64 → 73 JVM rows). Rewritten: JVM_REP_005 (arrays by
   kind), JVM_CLOSURE_001 (a class per target; no MethodHandle/invokedynamic/reflection on the call path),
   JVM_CLOSURE_002 (typed captures, self, groups, INSTANCE), JVM_SHAPE_003 (4–125 generated, 1–3 fixed, type-table
   layouts), JVM_REP_001 (where boxes can still arise), JVM_CGEN_004 (wide closure classes). Corrected: JVM_REP_004,
   JVM_SHAPE_001, JVM_CGEN_001/005/007, JVM_DIALECT_006 (twins), JVM_LIST_001, JVM_KERN_001, JVM_DBG_001 (raw
   `dbg2J/D/C`), JVM_REP_008 (Json numbers and views unboxed), JVM_KERN_004 (typed arrays), JVM_PORT_001 (raw port
   payloads), JVM_TEST_004 (560 rows), JVM_BOOT_001 (phase-4 evidence). New: JVM_CLOSURE_003 (entries, base, R and P),
   004 (PAPs and `Pap` forwarding), 005 (direct calls, `DirectOver`), 006 (the stamp rule), 007 (kernels' typed
   callbacks, `resultKind`), JVM_SHAPE_005 (fixed small classes, typed factories, `SlotRow`), JVM_REP_009 (state
   holders), JVM_KERN_005 (kernel twins), JVM_TEST_005 (census, `-- BOXES:` on the JVM, the allow-list).
2. **Theory and docs**: `theory/backend/jvm-backend.md` (representation, shapes, closures and calls rewritten;
   kernels, census, examples, references, a documented-difference row), `design_docs/jvm-backend/closures-and-calls.md` (an "On the JVM"
   section), `value-representation.md` (its JVM section), `verification/codegen-tests.md`; `docs/jvm-backend.md`
   (heap and calls, "Counting boxes", targets, options, the worked example regenerated on the final tools),
   `docs/testing.md`, `docs/build-targets.md`; READMEs `jvm/`, `jvm/runtime/`, `jvm/kernel/`,
   `runtime/src/codegen/jvm/`, its `dialect/`, `jvm/tools/boxcensus/`; design docs `design_docs/jvm-backend/closures-and-calls.md` (R 78),
   `design_docs/jvm-backend/values-and-shapes.md §7` §5, `test/jvm/box-allowlist.md` (`RJ SlotRow` closed), `design_docs/jvm-backend/lowering.md §6`. THEORY.md needed no change.
3. **Native regression and gates**: all passed (report §7). 4. **Plans and report**: front matter on all eleven
   `jvm-phase4-*.md`, the master's as-built note, report §7.

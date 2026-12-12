---
status: not-started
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
5. Plan front matter and as-built notes; `phase3-report.md` complete, including what is out of
   scope (closure calling convention, JsArray) with the measured numbers.

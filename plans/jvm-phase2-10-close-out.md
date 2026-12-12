---
status: done
updated: 2026-12-13
---

# JVM phase 2 — 10: close-out

Parent: [jvm-phase2-00-master.md](jvm-phase2-00-master.md).

1. Invariants: `JVM_*` rows for E1–E12 as built (kernel prefix table, service-thread rule,
   holds, manager dispatch order, ports, errno mapping, bit-exact hashes, FFM use, documented
   non-faithful values, jar bundling and determinism, embedded profile equality, bootstrap fixed
   point), plus rows for each new compiler switch. Each cites code and the enforcing test.
2. Theory: update `design_docs/theory/backend/jvm-backend.md` (now an output kind; kernels;
   scheduler; fixtures; bootstrap), `kernels/*.md`, `verification/*.md`, `workflow/bootstrap.md`,
   THEORY.md's output kinds.
3. User docs: `docs/jvm-backend.md`, `docs/options.md` (`.jar`), `docs/build-targets.md`,
   `docs/bootstrap.md`.
4. Native regression: `elm-tests`, then `full` with `ECO_HOME` unset, each once; then all JVM
   gates once more on the final tree.
5. Front matter and "As built" notes on every `jvm-phase2-*` plan; update phase-1 plans 00 and
   08 (Part D now done).
6. A final list for the user: skips with reasons, documented differences from native, and
   anything not done.

## As built (2026-12-13)

Invariants (27 new JVM_* rows incl. JVM_BOOT_001, five corrected), theory (jvm-backend.md and the kernels,
verification and bootstrap pages, THEORY.md), user docs (jvm-backend.md, build-targets.md, testing.md,
options.md), plan front matter, and `design_docs/jvm-backend/phase2-report.md` with the close-out runs:
elm-tests 22,565 + 918; `full` (ECO_HOME unset) passed after moving 38 stale package typed artifacts aside;
JVM gates 1,913/0/6, 115/115, 235/235, jar driver 9/9, kernel ABI 77/83/134, `jvm-bootstrap` fixed point.

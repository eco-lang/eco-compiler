---
status: not-started
updated: 2026-12-13
---

# JVM phase 5 — 10: gates and measurement

Parent: [jvm-phase5-00-master.md](jvm-phase5-00-master.md) (targets).

1. All JVM gates on the final tree, each once: E2E (with `--strings-check`), stress, fixtures,
   self-tests, classfile/dialect/lowering suites, jar driver, kernel ABI, box census and
   `jvm-e2e-forbid`, thread-count determinism, bootstrap smoke, `jvm-bootstrap` fixed point.
2. Self-compile profile, same method as `self-compile-performance.md` (cold, front end only):
   wall, allocation, peak RSS, JFR phase split, top frames; against the phase-4 run and native.
3. Micro-benchmarks: T-LEX, hashing table (RC), array fold (RD), equality (RD), and the phase-3/4
   benchmark set for regressions.
4. Budgets: `--version`, hello-world, jar sizes.
5. Native: `elm-tests`, then `full` with `ECO_HOME` unset, each once, not beside a heavy JVM job.

## Done when

Every target is met or its miss is explained with numbers in the report.

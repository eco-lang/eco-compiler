---
status: done
updated: 2026-12-13
---

# JVM phase 5 — 10: gates and measurement

Parent: [jvm-phase5-00-master.md](jvm-phase5-00-master.md) (targets).

1. All JVM gates on the final tree, each once: E2E (with `--strings-check`), stress, fixtures,
   self-tests, classfile/dialect/lowering suites, jar driver, kernel ABI, box census and
   `jvm-e2e-forbid`, thread-count determinism, bootstrap smoke, `jvm-bootstrap` fixed point.
2. Self-compile profile, same method as `design_docs/jvm-backend/strings-bytes-lists.md §1.1` (cold, front end only):
   wall, allocation, peak RSS, JFR phase split, top frames; against the phase-4 run and native.
3. Micro-benchmarks: T-LEX, hashing table (RC), array fold (RD), equality (RD), and the phase-3/4
   benchmark set for regressions.
4. Budgets: `--version`, hello-world, jar sizes.
5. Native: `elm-tests`, then `full` with `ECO_HOME` unset, each once, not beside a heavy JVM job.

## Done when

Every target is met or its miss is explained with numbers in the report.

## As built (2026-12-13)

Two runs, both written up in `design_docs/jvm-backend/README.md §6.5`: the first run, whose findings led
to the fix round, typed equality and the final String changes, and the final re-gate run on the final tree.
Every JVM gate passed once on the final tree (§2), the native `elm-tests` and `full` passed (§7), and every
target is met (§8). The 229-workload benchmark suite was re-run (the native-vs-JVM benchmark results (removed from design_docs/ on 2026-12-15; in git history), "Final
tree").

Open items the run found: the append hash rule's cost on `string-search-affix-*` (§9.1), the short compare
fast-path regression (§9.2; repaired afterwards, §11), and the `Kv_getHelp` typed-equality miss (§9.3).

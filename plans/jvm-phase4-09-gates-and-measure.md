---
status: done
updated: 2026-12-13
---

# JVM phase 4 — 09: gates and measurement

Parent: [jvm-phase4-00-master.md](jvm-phase4-00-master.md) (acceptance 2–6).

1. Burn-down of every regression gate.
2. Census after: static (compiler, corpus), run time (compiler run, three benchmarks, E2E suite)
   against 01's baseline, by cause; the `-- BOXES:` tests; forbid mode over the E2E suite.
3. Benchmarks: RA's nine closure patterns on real generated code, the three phase-3 benchmarks,
   the compiler allocation profile, bootstrap stage times and memory.
4. Budgets (G7): jar size, class count, cold start, hello-world start-up, lowering time.

Done when `design_docs/jvm-backend/phase4-report.md` holds every number.

## As built (close-out, 2026-12-13)

Every number is in `design_docs/jvm-backend/phase4-report.md` §6 (tools frozen: eco-jvmc `36fc7136…`, runtime jar
`e1fd272c…`). The close-out re-ran the gates on the final tree after the native `full` run (report, "Close-out").

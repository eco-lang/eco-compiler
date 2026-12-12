---
status: not-started
updated: 2026-12-13
---

# JVM phase 3 — 09: gates and measurement

Parent: [jvm-phase3-00-master.md](jvm-phase3-00-master.md) (F7, F11, F12).

1. Burn-down: run every gate once per iteration, bucket failures by cause
   (`ClassCastException` at a typed site = a construction that bypassed the factory or a kind
   mismatch: find the constructing code and fix it at the root; never add a slow path without
   the master's ruling).
2. `jvm-bootstrap` fixed point; record stage times and peak memory against phase 2's
   (5:20 / 12.1 GiB for stage 2).
3. Benchmarks from `research3/RA-method/` (record fold, list of Int, Dict Int Int) and the
   compiler allocation profile, before and after, same machine and options; report time,
   allocated bytes by class, jar size, class count, start-up time of a hello-world jar.
4. Lowering time and memory of `eco-jvmc` on the compiler module, against phase 2's 4 s.

Done when every gate passes and `design_docs/jvm-backend/phase3-report.md` holds the numbers.

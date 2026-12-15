---
status: done
updated: 2026-12-13
---

# JVM phase 2 — 06: full E2E suite burn-down

Parent: [jvm-phase2-00-master.md](jvm-phase2-00-master.md) (T-E2E, E8). Needs 03; consumes 01,
02, 04, 05 as they land. Research: `design_docs/jvm-backend/README.md` §7.3 (native-only and native-flavoured tests).

## Loop (the master drives it)

1. After each package lands, run its suites once: `run-jvm-e2e.js --suite … --baseline …`,
   tee to `/tmp/jvm2/e2e/run-N.txt`.
2. Bucket failures by cause from `report.tsv` (lower, link, verify, output, exit, timeout,
   crash). One agent per bucket, owning the directory the cause lives in.
3. Review every fix: cause traced to the C++ reference; no test edits; no name-based special
   cases; phase-1 gates unaffected.
4. At the end: one full `--tier e2e` run from a clean lower, then `--tier stress`.

## Native-flavoured expectations

RB lists about 63 tests pinning native text or numbers. Default is to reproduce the native
value (errno text, hash numbers, warning text, `TZ` handling). For values with no JVM meaning
the master decides per class between a documented JVM value that still satisfies the directive
and `-- SKIP-JVM:`:
- candidates RB names as native by nature: `PortDirectBuildNoCfiTest`,
  `PortDirectBuildNamedTest`, `PortBytesLentTest`, `UdpBindNoReactorTest`; conditional:
  `HttpStreamFallbackBodyTest`. Each needs the agent's evidence before a skip is approved.
- GC report tests: decide after reading what they print.

## Done when

`--tier e2e`: every test PASS or approved SKIP; `--tier stress` passes; the report lists each
skip with its reason.

## As built (2026-12-13)

Done. Final whole-tier runs on a freshly built runtime jar: `run-jvm-e2e.js --tier e2e` 1,913 passed, 0 failed,
6 skipped; `--tier stress` 115/115. The skips: five approved `-- SKIP-JVM:` lines (eco-divergence
PortBytesLentTest, PortDirectBuildNamedTest, PortDirectBuildNoCfiTest; eco-system HashIdentityTest,
HashIdentityGenericTest) and one `-- JS-ONLY:` compile-error test (elm-compile-errors
PortProblemCharPayloadTest). Of the RB candidates, UdpBindNoReactorTest and HttpStreamFallbackBodyTest pass
and need no skip; the GC report tests pass with documented JVM values (JVM_E8_001). Kernel census: 373
declarations, 0 unresolved. Invariant JVM_TEST_002.

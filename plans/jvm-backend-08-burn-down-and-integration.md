---
status: done
updated: 2026-12-13
---

# JVM backend 08 — burn-down to green, invariants, docs, driver integration

Parent: [jvm-backend-00-master.md](jvm-backend-00-master.md). Needs: 05 M5, 06 steps 1–2, 07.

## Part A — burn-down to G1 green

A loop the master drives:

1. Run `jvm-e2e --gate G1` **once**, tee to `/tmp/jvm/e2e/run-N.txt`; read
   `build/test-jvm/report.tsv`.
2. Bucket failures by cause, not by test: `lower` (unsupported op / signature mismatch / limit),
   JVM verifier error, `NoSuchMethodError` (kernel ABI), wrong output (printer / arithmetic /
   string / equality / closure), crash, timeout, stack overflow.
3. Hand each bucket to one Opus agent with: the bucket's tests, two minimal reproductions, the
   owning directory (lowering | runtime | kernel | runner). Agents fix causes; they verify with
   `--filter` on their bucket only. Buckets in different directories run in parallel; one C++
   builder at a time.
4. The master reviews each diff: no weakened directives, no `SKIP-JVM` without agreement, no
   special-casing a test by name, no change to native code paths, semantics traced to the C++
   reference or an eco op definition.
5. Repeat until G1 is green. Then run the full G1 gate once more from a clean
   `build/test-jvm/` to prove it is not a cache artefact.

Rules: a test that cannot pass for a reason outside this pass's scope (for example a method
over 64 KB, or an op the profile cannot remove) is brought to the master with the evidence; the
choices are implement, or exclude in the manifest with a written reason. The final report
states the exclusions.

## Part B — G2 (stretch)

Only after G1: sub-plan 06 step 3 (Platform/Scheduler/Task), `__eco_register_ports` handling for
programs without ports, worker start-up in `EcoMain`, then the same burn-down loop with
`--gate G2`.

## Part C — invariants and theory

- Add `JVM_*` rows to `design_docs/invariants.csv` (format `id;phase;category;status;
  description;source`), at least: JVM_REP_001 (the D4 table), JVM_REP_002 (Empty singleton; no
  zero-length string/record/zero-field Custom beside it), JVM_REP_003 (Bool objects are only
  `Boolean.TRUE/FALSE`), JVM_REP_004 (heap fields uniformly boxed; layout attributes not read),
  JVM_CLOSURE_001 (all application through `Closure.apply`; closures immutable after
  publication), JVM_CGEN_001 (symbol map is the single source of every descriptor; call/callee
  mismatch is a lowering error), JVM_CGEN_002 (stack-map discipline: locals initialised at
  entry, empty stack at branch targets), JVM_CGEN_003 (unsupported op is an error, never
  skipped), JVM_KERN_001 (kernel binding rule and ABI check script), JVM_PROFILE_001 (the config
  profile and what it switches off), JVM_DBG_001 (printer output equals native). Each row cites
  the code and the test that enforces it.
- `design_docs/theory/backend/jvm-backend.md` in the style of its siblings (what, why, how the
  decisions follow from the theory, examples that fit / break), linked from `backend.md` and
  THEORY.md's parts list; a short section in `verification/program-tests.md`'s runner table.
- `docs/` user note: how to build and run a program on the JVM.

## Part D — driver integration

`eco make --output=x.jar`:
- `Terminal/Make.elm`: a new `Output` variant for `.jar` (R4 §1, option B) that selects the JVM
  profile for the build (so the settings hash differs from native) and hands the bytecode to the
  JVM lowering. Until the in-process hand-off exists, the JS-hosted compiler path may write the
  `.mlir` and invoke `eco-jvmc`; the native `eco` binary links the lowering behind the existing
  C interface pattern (new entry, weak stub, kernel registration: KernelSetFacts and Visibility
  rows as R4 notes). `.jar` must stop meaning "native executable named x.jar".
- The output jar either bundles `eco-runtime.jar`'s classes (preferred: one runnable jar) or
  names it in `Class-Path`; decide with the master when reached.
- Add `jvm-e2e` to `full` with the `_full_*` optional-suite pattern.
- This part edits the Elm compiler and the native driver: read `design_docs/invariants.csv`
  first, run `cmake --build build --target full` once at the end.

## Part E — close-out

Update `status`/`updated`/`remaining` in all nine plan files; demonstrate: the `jvm-e2e` run
output with counts, `java -version` of the pinned JDK, `javap -v` major version of a generated
class, and the native `check` result.

## Done when

Master plan "Acceptance" items 1–5 hold. Part D may be reported as `partial` with what remains
if the user prefers to review G1 first.

## As built (2026-12-12)

- **Part A (G1): done.** `jvm-e2e` 961/961 on JDK 27 (major 71, `-Xverify:all`); no exclusion beyond
  the manifest's written reasons, no `-- SKIP-JVM:`.
- **Part B (G2): done.** 78/78 workers without ports (`node test/scripts/run-jvm-e2e.js --gate G2`).
  Flags reach the kernel by type (`-Deco.flags` / `-Deco.flags.file`); `@__eco_register_ports` is
  lowered like any function; ports stay unsupported (link error).
- **Part C: done.** Rows SPAN_020 and JVM_REP_001..005, JVM_CLOSURE_001..002, JVM_CGEN_001..007,
  JVM_LIST_001, JVM_KERN_001, JVM_PROFILE_001, JVM_DBG_001, JVM_SCHED_001, JVM_TEST_001 in
  `design_docs/invariants.csv` (new banner "JVM BACKEND"); theory page
  `design_docs/theory/backend/jvm-backend.md` (linked from `backend.md` and `THEORY.md`, with the known
  unpinned differences from native); JVM runner in `verification/program-tests.md`; user guide
  `docs/jvm-backend.md` (linked from `Readme.md`; targets in `docs/build-targets.md`). Two small
  fixes found while checking the rows: `JvmLowering.cpp` listed `eco.flags_type`/`eco.flags_schema`
  inside a comment, so every program got a spurious "unknown function attribute" warning;
  `jvm-check-kernel-abi.sh` expected `Z` for `i1` and a `$` keyword escape, which the lowering does not
  produce (now `I` and no escape, as `JvmTypes`/`JvmSymbols` derive).
- **Part D: not done.** `eco make --output=x.jar` is still a native executable; `jvm-e2e` is not in
  `full`.
- **Part E (2026-12-12), native regression evidence** for the shared files the project changed:
  `elm-tests` passed (eco/system 918/918, compiler 22,535/22,535). `full` (with
  `ECO_HOME=/tmp/eco-home-work`): clean rebuild, static checks, eco-system core tests, the JIT E2E
  binary 3,440/3,440, the JS E2E 351/351 (16 skipped), then `run-compiler-io-tests` failed 1 of 11
  (`eco install with stdin at its end answers no and changes nothing`). That test isolates the package
  registry through `HOME` and only works with `ECO_HOME` unset; the private `ECO_HOME` holds a cached
  real `registry.dat`, so `zz/a` is "unknown". Run alone without `ECO_HOME` it passes; it is unrelated
  to the JVM files. `full` stopped there, so its last two steps were run separately: node addon tests
  and driver CLI checks both passed. After `full`, the JVM side was rebuilt: `jvm-selftest` (17
  self-tests, 0 failures), `jvm-classfile-test` 81/81, `jvm-lowering-test` 10/10, `jvm-e2e` G1 961/961,
  G2 78/78, kernel ABI check 77/77 (G1 census) and 83/83 (G2), runner `--self-test` 118/118.

## Part D, done in phase 2 (2026-12-13)

`eco make --output=x.jar` is an output kind (plans/jvm-phase2-08-driver.md, JVM_DRIVER_001): the embedded profile,
the lowering in every host, the runtime bundled into a self-contained jar. `jvm-e2e-full` and `run-jar-output-tests`
join `full` with `-DECO_FULL_JVM=ON` (off by default, the `_full_*` optional pattern). The remaining driver items
(a full-bootstrap `eco` check, the packaging rule) are tracked in the phase-2 driver plan.

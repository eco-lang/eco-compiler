---
status: done
updated: 2026-12-12
---

# JVM backend 07 — JVM E2E runner

Parent: [jvm-backend-00-master.md](jvm-backend-00-master.md). Needs: 01, 02 (manifest, profile),
a working `eco-jvmc` (05 M1). Research: `design_docs/jvm-backend/README.md` §7.1, §5.1; `design_docs/jvm-backend/README.md` §5.1;
theory `verification/program-tests.md`.

## Goal

`cmake --build build --target jvm-e2e`: for every test in `test/jvm/manifest.tsv` at the selected
gate, compile Elm → MLIR bytecode under the JVM profile, lower with `eco-jvmc`, run on the pinned
JDK 27, and match the program's own directives. A sibling of the JS runner, same corpus, same
directive meaning.

## Design

- `test/scripts/run-jvm-e2e.js` (Node, modelled on `run-js-e2e.js`; Node is already a build
  dependency). Options: `--gate G1|G2`, `--filter <substr>` (also `TEST_FILTER`), `--jobs N`
  (default 6), `--keep`, `--list`, `--report <file>`.
- **Stages per test**, each with its own failure class in the report:
  1. `compile` — as sub-plan 02's script: shadow tree `build/test-jvm/<suite>/`, private
     `ECO_HOME`, the profile; skipped when the `.mlir` is newer than the source *and* the profile
     and compiler are unchanged (key the cache on a hash of profile + compiler bundle mtime; the
     native harness's config-blind cache is a known trap).
  2. `lower` — `eco-jvmc x.mlir -o build/test-jvm/jars/<suite>/<Test>.jar`.
  3. `run` — `java -Xverify:all -cp eco-runtime.jar:<Test>.jar eco.program.Main`, stdin empty,
     60 s timeout, stdout+stderr captured together, exit code recorded.
  4. `match` — directives.
- **Directives.** Reimplement the output-directive subset with the semantics of
  `test/CheckPatterns.hpp` (R2 §1 lists every kind): `CHECK` (unordered substring, `{{regex}}`),
  `CHECK-NOT`, `CHECK-NEXT`, `CHECK-SAME`, `CHECK-DAG`/`CHECK-LABEL` (synonyms of `CHECK`),
  `EXIT:` (default expected exit 0), `STDIN:`. Directives that concern only native (`BOXES`,
  `XFAIL-BOXES`, TEXT-MLIR checks, native-only markers) are parsed and ignored. `XFAIL-NATIVE`
  does not apply to the JVM. Add `-- SKIP-JVM: <reason>` (reason mandatory) but **use it only
  with the master's agreement**; an unknown directive is a parse error, as in the C++ parser.
  Port the C++ parser's own unit expectations where practical so the two cannot drift silently;
  note in program-tests.md's terms that this is a second reader like the JS runner's.
- **Report.** One line per test (`PASS`/`FAIL <stage>: <first diagnostic line>`), a summary by
  stage, and a machine-readable `build/test-jvm/report.tsv` (suite, test, stage, class of
  failure, message) that sub-plan 08's bucketing reads. Exit non-zero on any failure.
- A JVM per test (fresh process, like the native runner). If wall time matters later, batch with
  an in-JVM driver using one class loader per test; not in this pass.
- **CMake.** Target `jvm-e2e` in `test/CMakeLists.txt` under `ECO_JVM_BACKEND`, depending on
  `eco-jvmc`, `jvm-runtime` and the JS compiler (`guida` target or whatever the JS runner
  depends on). Not added to `full`/`check` until G1 is green (sub-plan 08 does that, following
  the `_full_*` optional-suite pattern).

## Done when

- `jvm-e2e --filter AddTest` passes end to end.
- A full G1 run completes and writes the report, whatever the pass count.
- Directive-matching has its own small test (`node test/scripts/run-jvm-e2e.js --self-test`).

## Owner and files

One agent. Owns `test/scripts/run-jvm-e2e.js`, the `jvm-e2e` target lines in
`test/CMakeLists.txt`, `build/test-jvm/`.

## As built (2026-12-12)

Done. `cmake --build build --target jvm-e2e` runs G1: 961/961 pass;
`node test/scripts/run-jvm-e2e.js --gate G2` runs G2: 78/78 pass (the target has no gate option).

- Stages: `parse`, `compile` (through `test/scripts/jvm-compile-corpus.sh one <suite> <Test>`, keyed on
  the profile's hash and the compiler's mtime), `lower` (skipped when the jar is newer than the `.mlir`
  and made by the same `eco-jvmc`), `run`, `match`.
- Options beyond the design: `--compile-jobs`, `--timeout`, `--lower-timeout`, `--no-compile`,
  `--jvmc`, `--java`, `--runtime-jar`, `--java-opt` (repeatable), `--manifest`, `--build-dir`,
  `--repo-root`, `--verbose`.
- The directive reader is `test/scripts/jvm-e2e/directives.js` (JVM_TEST_001), checked by
  `--self-test` (`jvm-e2e/selftest.js`), which no target runs. `-- FLAGS:` reaches the program as a
  UTF-8 file named by `-Deco.flags.file`. `-- SKIP-JVM:` exists and no test uses it.
- Not in `full`/`check`; that is sub-plan 08 Part D.

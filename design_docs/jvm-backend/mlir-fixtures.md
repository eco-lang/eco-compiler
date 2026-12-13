# The `.mlir` fixture suites on the JVM

Sub-plan: `plans/jvm-phase2-07-mlir-fixtures.md` (requirement 5 of `plans/jvm-phase2-00-master.md`,
target T-MLIR). Research: `research2/RC-mlir-suites.md` and `research2/RC-mlir-tests.tsv`.
Manifest: `test/jvm/fixtures-manifest.tsv`. Runner: `test/scripts/run-jvm-fixtures.js`, CMake target
`jvm-fixtures`. All numbers below are from 2026-12-12: eco-jvmc and `eco-runtime.jar` built 16:30–16:31.

**Phase 3 update (2026-12-13).** The numbers below are phase 2's. Since then the manifest also covers
`test/jvm/dialect` (20 files, out as `dialect-runner`: run by `jvm-dialect-test`), `test/jvm/lowering`
has 18 files, and `test/codegen` gained the eight `project_layout_*` fixtures of the projection
`layout` attribute (one kind A, seven kind B). At the phase-3 close-out the manifest had 553 rows (560 at the phase-4 close-out: seven new JVM lowering
and dialect fixtures, all run by their own runners, so 317 out, 220 of them not span): 243 run and
pass (199 kind A, 44 kind B), 310 are out (97 span, 213 native by construction or run by the JVM's own
runners), and the self-test passes 4055/4055 checks (plans/jvm-phase3-10-close-out.md,
design_docs/jvm-backend/phase3-report.md §12).

## Answer: can the `.mlir` suites pass on the JVM?

**Yes, for every fixture that tests program behaviour without native memory.** Those are the
198 executable fixtures that need no native representation, plus the 37 verifier-negative
fixtures. All 235 pass on the JVM, and each of the 198 executable fixtures prints the same
bytes as native `ecoc -emit=jit` (ecoc's three banner lines aside).

The other 287 files cannot pass on the JVM, and each has its reason in the manifest:

- **Native by construction (190):**
  - Kind C, native IR shape (110).
  - Hand-written `llvm.*` (50).
  - Kind D: the JVM's own lowering fixtures (15), MAX graphs (2) and parse/print round trips (3).
  - Native layout and pointer bits (8).
  - Native `ecoc` flags (2).
- **Span model (97):** these depend on a JVM model of `!eco.span.cursor`, which the JVM backend
  leaves out with elm/bytes in this phase (see "Span fixtures" below).

Today no fixture is out because of a lowering bug or a missing op.

| Kind | Files | Run on the JVM | Pass | Out |
|---|---|---|---|---|
| A executable (a `-emit=jit` RUN line) | 355 | 198 | **198** | 157 |
| B verifier-negative | 37 | 37 | **37** | 0 |
| C native IR shape | 110 | 0 | – | 110 |
| D other | 20 | 0 | – | 20 |
| **Total** | **522** | **235** | **235** | **287** |

There are 522 files because `test/jvm/lowering` grew from 10 to 15 since the research count of
517. The fixture suites proper (`test/codegen`, 386 files, and `test/span-codegen`, 119 files)
are unchanged.

### Manifest by kind × status × reason

| Kind | Status | Reason | Files | Meaning |
|---|---|---|---|---|
| A | run | – | 198 | 187 pure-JIT fixtures, plus 11 `jit+ir` fixtures whose JIT line alone runs (the row's note names the IR lines that are not run) |
| A | out | span | 97 | 96 from span-codegen and `codegen/cse_pure_dedup.mlir`. They need `!eco.span.cursor` and the `eco.span.*` ops |
| A | out | llvm-dialect | 50 | Hand-written `llvm.func` evaluators and runtime C declarations (42 codegen, 8 span). They read raw heap words and call `eco_alloc_*`/`eco_*_gc`. eco-jvmc does not register the LLVM dialect |
| A | out | native-repr | 8 | `eco.allocate`, `eco.allocate_string` (6), `eco.is_constant` and `eco.constant.spare`. These test native object layout and embedded-constant pointer bits |
| A | out | native-flag | 2 | The JIT line passes `-forbid-primitive-boxes` (`not --crash`) or `--exe-reachability` |
| B | run | – | 37 | eco-jvmc must exit non-zero with the diagnostic named by the CHECK lines. The verifier is the shared `EcoDialect` code |
| C | out | native-ir | 86 | `-emit=mlir-eco/mlir-llvm/llvm` shape assertions |
| C | out | late-rejection | 16 | `not` fixtures that the verifier accepts but a native pass or the LLVM lowering rejects (forged cap-hoist / gc-free plans, RC ops, span-cursor-across-GC). Through eco-jvmc they would fail for an unrelated reason, so a non-zero-exit check would pass vacuously |
| C | out | native-probe | 8 | The `llvm_statepoint_struct_return_*` probes. They have no RUN line and must lower to LLVM |
| D | out | own-runner | 15 | `test/jvm/lowering`, run by `jvm-lowering-test` |
| D | out | parse-print | 3 | `-emit=mlir` round trips, which are backend-independent |
| D | out | not-eco | 2 | MAX graphs (`test/max`) |

Counts per research tier, for the run rows:

| Tier | Run | Pass |
|---|---|---|
| b1-pass | 154 | 154 |
| b1-divergence (`case_char_high_codepoints_jit`) | 1 | 1 |
| b2 | 43 | 43 |
| B | 37 | 37 |

The research predicted 154 + 43 + 1 = 198 executable fixtures for tiers 1 and 2. All 198 run
and pass. No later blocker appeared once the first blocker of each fixture was removed.

## How a fixture runs on the JVM

The runner ports the native harness: `CodegenIsolatedTest::runFixture` in
`test/codegen/CodegenIsolatedTest.hpp`, and `test/CheckPatterns.hpp`.

- **RUN lines.** `jvm-fixtures/runlines.js` is a line-by-line port of `parseRunLines`:
  `[not [--crash]] [env N=V…] %ecoc %s [-emit=M] [ARGS…] [2>&1] | %FileCheck %s [--check-prefix(es)=…]`.
  Anything else is an error, with the native message. A file with no RUN line gets the implicit
  `%ecoc %s` line. `// XFAIL:` (expected failure; an XPASS is an error) and `// UNSETENV:` (the
  names are removed from the child's environment) keep their native meaning.
- **Kind A.** The row lists the RUN lines it runs: every `-emit=jit` line with no native flag and no
  `--crash`. A `jit+ir` row runs only its JIT line(s); its note says which IR lines are skipped,
  and the self-test checks that the note is there. The steps are:
  1. Lower once: `eco-jvmc <file> -o fixture.jar`.
  2. Per line, run `java -Xverify:all -cp eco-runtime.jar:fixture.jar eco.program.Main`, with
     stdout and stderr on one file descriptor so the output keeps write order, as native `2>&1`
     does.
  3. Check the exit status as `runSubprocessTest` does: without `not` the exit must be 0; with
     `not` it must be non-zero and not a signal. The 4 crash fixtures exit 1 from `Rt.crash`.
  4. Check the output in **FileCheck order** against the line's prefixes.
- **Kind B.** eco-jvmc must exit non-zero, not by a signal, and its output must satisfy every RUN
  line's prefixes. No `java` run is involved. All 37 print the same diagnostic as `ecoc`: the
  verifier is shared, and eco-jvmc verifies after parsing.
- **Matcher.** `jvm-fixtures/checks.js` ports `extractCheckPatternsForPrefixes` and
  `verifyPatternsOrdered`:
  - Each directive must match at or after the end of the previous match.
  - A run of CHECK-DAGs matches in any order, without overlaps.
  - CHECK-LABEL blocks are matched first.
  - SAME/NEXT continuations apply to the first base match only.
  - CHECK-NOT must be absent from the whole output.
  - `{{re}}` is searched line by line, with `^` only at a line start.
  - The C++ diagnostics are reproduced word for word.

  Output and sources are handled as latin1 strings (one char per byte), as std::regex sees bytes.
  The E2E runner's matcher (`jvm-e2e/directives.js`) is the unordered CheckOrder of the Elm hosts,
  and only its `trimCheckPattern`/`buildCheckRegexStr` ports are reused here.
- **Agreement with the C++ (`--self-test`).** `jvm-fixtures/fixture-dump.cpp` is compiled with
  `c++` against the native code itself. `parseRunLines`, `unsetEnvNames`, `isExpectedFail` and
  `runsInProcess` are copied verbatim out of `CodegenIsolatedTest.hpp` at self-test time, because
  that header pulls in the JIT; `CheckPatterns.hpp` is included as is. For every one of the 522
  files, and for the 31 sources of the runner's unit cases, it must print the same records as the
  JS. The records are:
  - the parsed RUN lines;
  - each line's patterns;
  - the ordered verdict, diagnostic included, against several outputs:
    - the fixture text itself;
    - the empty output;
    - the patterns' own text, in order and reversed;
    - every output the last runner invocation saved (`build/test-jvm/fixtures/outputs/`: program
      output and eco-jvmc diagnostics), and two mutations of each (lines reversed, last line
      dropped).

  The 2026-12-12 run produced 8,234 records and 4,048 ordered verdicts (1,408 pass, 2,640 fail)
  with no difference. The self-test also checks the manifest:
  - one row per file, and every row has a file;
  - the `emits` column matches the file's RUN lines;
  - kind A holds exactly the codegen/span-codegen files that have a jit line;
  - a run row's lines fit its kind.

  So a new fixture fails the self-test until it is classified.

## Results (2026-12-12)

- `node test/scripts/run-jvm-fixtures.js`: **235/235 run rows pass** (198 kind A, 37 kind B), in
  about 7 s with 8 jobs.
- `node test/scripts/run-jvm-fixtures.js --include-out` also tries every out row of kinds A and B.
  All 157 out kind-A rows fail at eco-jvmc, for their recorded reason (span-cursor types, LLVM
  dialect, raw allocation ops), and the 2 native-flag rows have no runnable line.
- Oracle check: `ecoc <f> -emit=jit` was run on the 198 run rows (outputs in `/tmp/jvm2/p07/native`).
  With the three banner lines removed (`main() returned`, `Stack map`, `JIT execution completed`),
  **198/198 JVM outputs are byte-identical to native**.
- `node test/scripts/run-jvm-fixtures.js --self-test`: 3,868/3,868 checks pass, C++ comparison
  included.

The lowering gaps found by the research and its re-measurement are closed by sub-plan 01's
additions:
- untyped `eco.dbg`;
- `main` returning i64 or nothing;
- `func.return` and `func.call`;
- joinpoints;
- non-CAF globals;
- float and integer `arith`, `scf.for`, `eco.int.bitmap_index`;
- invalid-UTF-8 literals;
- the native `eco.case` rule (E3).

The last gap, `eco.hash` (`hash_inline_matches_runtime.mlir`), was reported by this sub-plan and
lowered at 16:30 on `ValueHash`.

## Span fixtures: what it would take

The 97 span fixtures build `!eco.span.cursor<bytes|string|array, elem>` values. The main ops are:
- `eco.span.alloc`, `cursor`, `read`/`write`;
- `read_scalar`/`write_scalar` with explicit endianness;
- `require`, `length`, `finish`, `extract`, `load`/`store`, `advance`, `view`, `copy`, `fill`;
- `read_char`/`write_char`;
- `eco.string.utf8_decode/encode/width`;
- the `eco.array.*` templates.

Running them would need:

1. **A JVM cursor representation.** A cursor is several JVM values (buffer, position, end): either a
   small final class, or several locals per SSA value. The second changes `SsaKind` and the local
   allocator.
2. **Buffers and the ops on them.**
   - Bytes: `byte[]`/`ElmBytes` with big- and little-endian scalar access (`VarHandle` byte-array
     views).
   - String: the runtime's String form, decoded and encoded as the native UTF-8 helpers do,
     U+FFFD rules included.
   - Array: `Object[]`.
3. **Native failure semantics.** `require` past the end, overflow and negative lengths must behave
   as natively (the bounds/require-fail fixtures pin the exact output).

The "across a forced collection" fixtures (for example `span_cursor_survives_minor_gc`) are among
the 8 span-codegen `llvm-dialect` rows anyway, because they call the GC through `llvm.call`. This is the
elm/bytes machinery that the JVM profile turns off (`spanIntrinsics=false`, `bytesFusion.*=false`;
`docs/jvm-backend.md`, "Out of scope"). It belongs with an elm/bytes-on-JVM decision, not with this
phase.

## Commands

```
cmake --build build --target jvm-fixtures              # the run rows; exit 1 on a failure
node test/scripts/run-jvm-fixtures.js -f joinpoint     # a subset
node test/scripts/run-jvm-fixtures.js --include-out    # also try the out rows (information only)
node test/scripts/run-jvm-fixtures.js --list           # selection + manifest summary
node test/scripts/run-jvm-fixtures.js --self-test      # parser/matcher vs the C++, manifest coverage
```

Reports go to `build/test-jvm/fixtures/report.tsv` for an unfiltered run, and to
`build/test-jvm/fixtures/runs/<time>-<pid>/` otherwise. A failing fixture's work directory, which
holds `lower.log`, `run-<n>.log`, `run.cmd` and `failure.txt`, is kept under the run directory.

# RC — Can the hand-written `.mlir` suites run on the JVM backend?

Research note, 2026-12-12. Question: can the repository's hand-written MLIR fixture suites run and pass on
`eco-jvmc` + the Java runtime, and what would it take? Everything below was measured on the built tools in
`/work/build` (no cmake, no native suite run). Per-file data: `RC-mlir-tests.tsv` (one row per `.mlir`,
517 rows). Method and scripts: §7 and `RC-method/`.

**Short answer.** Today 0 of 355 executable fixtures lower on the JVM: every one fails on the module shape
(`@main() -> i64`, `func.return`) or the untyped `eco.dbg` print form before reaching any real gap. With
four small, test-shape additions to the lowering (simulated here by a source rewrite plus a 10-line Java
shim) 157 lower, 157 run and **154 produce output byte-identical to native `ecoc -emit=jit`** (banner lines
aside). A second tier of modest op additions brings ~43 more within reach (≈197 of 355). 97 need a JVM span
model (the elm/bytes machinery, out of JVM scope), 8 need native representation, 52 are native by
construction. The 37 verifier-negative fixtures already "pass" through `eco-jvmc` with identical diagnostics.

---

## 1. Inventory

`find /work/test /work/runtime -name '*.mlir'` (and a repo-wide search outside `build/`) finds exactly four
directories; there are **no** BF-dialect `.mlir` tests and no `.mlir` under `runtime/`.

| Directory | Files | Harness | What "pass" means |
|---|---|---|---|
| `test/codegen/` | 386 | `test/test` binary, suite `codegen`, `CodegenIsolatedTest::runFixture` (`test/codegen/CodegenIsolatedTest.hpp:445-476`), each file in its own spawned child (`test/main.cpp:833`) | every `// RUN:` line passes (exit status as lit + its CHECK prefixes) |
| `test/span-codegen/` | 119 | same runner (`test/span-codegen/SpanCodegenTest.hpp:47-51` calls `runFixture`), child kind `span-codegen` (`test/main.cpp:836`) | same |
| `test/jvm/lowering/` | 10 | `test/jvm/lowering/run-lowering-tests.sh` (target `jvm-lowering-test`, `test/CMakeLists.txt:586`) with its own `// CHECK:` (exact lines) / `// EXIT:` / `// ERROR:` grammar (`run-lowering-tests.sh:4-10`) | already JVM fixtures |
| `test/max/` | 2 | `MaxSmokeTest.cpp:183` (MAX `mo`/`rmo` graph dialect, not eco) | not eco dialect; out of scope |

### 1.1 How a codegen / span-codegen fixture runs natively

- **RUN grammar** (`CodegenIsolatedTest.hpp:9-22`, parsed by `parseRunLines`, `:145`):
  `[not [--crash]] [env N=V...] %ecoc %s [-emit=MODE] [ARGS...] 2>&1 | %FileCheck %s [--check-prefix(es)=P,Q]`.
  Anything else is a hard error. Default emit is `mlir-llvm` (`:138`). Every RUN line runs; the fixture
  passes only if all pass.
- **Exit status** as lit (`runSubprocessTest`, `:386-432`): no `not` ⇒ exit 0; `not` ⇒ non-zero, not a
  signal; `not --crash` ⇒ a fatal signal.
- **Output** = stdout+stderr, checked by `test/CheckPatterns.hpp` in **FileCheck order**
  (`verifyPatternsOrdered`, `CheckPatterns.hpp:543-648`): `P` in order, `P-NOT` absent from the *whole*
  output, `P-DAG` runs, `P-LABEL` blocks, `P-SAME`/`P-NEXT` continuations; `{{re}}` spans are regexes;
  unknown variants are errors.
- **Stages**: `-emit=jit` lines with no `not`/env/args/`UNSETENV`, in a file without `eco.crash`, run
  **in-process** through `EcoRunner` on the region nursery (`runsInProcess`, `:351-356`; `runJITTest`,
  `:361-378`); all other lines run `ecoc` as a subprocess. `mlir` = parsed+verified module, `mlir-eco` =
  after eco→eco passes, `mlir-llvm` = LLVM dialect, `llvm` = LLVM IR.
- **Other directives**: `// UNSETENV: NAME` (13 uses), `// XFAIL:` (0 uses today; semantics = expected to
  fail, XPASS is an error, `:439-476`; the theory page's "skipped" wording is stale).
- **Directive census** (both suites): 519 RUN, 2098 `CHECK:`, 126 `CHECK-NEXT`, 108 `CHECK-NOT`, 28
  `CHECK-LABEL`, 16 `CHECK-SAME`, 12 `CHECK-DAG`, plus ~30 custom prefixes (`JIT` 76, `IR` 16, `LLVM`,
  `EXP`, `GUARD`, `FAST`, `PLAN`, `MARK`, `LE`/`BE`, …). RUN-line emit modes: codegen 248 `jit`, 51
  `mlir-llvm`, 50 `llvm`, 27 `mlir`, 15 `mlir-eco`, 6 default; span-codegen 107 `jit`, 7 `mlir-llvm`, 4
  `llvm`, 4 `mlir`. 60 files carry at least one `not` line; 19 have several RUN lines; 8 have none (the
  `llvm_statepoint_struct_return_*` probes: must parse and lower, exit 0).

### 1.2 Classification

Rule (applied mechanically to the RUN lines, then refined by measurement):

- **A — executable semantics**: at least one `-emit=jit` RUN line (with or without `not`). 14 of them also
  have IR-shape lines (`jit+ir`); on the JVM only their jit lines are meaningful.
- **B — negative verifier**: every RUN line is `not` and non-jit, **and** `ecoc --emit=mlir` (parse +
  verify only) rejects the file. Backend-independent.
- **C — native shape**: positive `mlir-eco`/`mlir-llvm`/`llvm`/default lines, the no-RUN statepoint probes,
  and the 16 `not` fixtures that `ecoc --emit=mlir` *accepts* (they are rejected by a native pass or by the
  LLVM lowering: forged cap-hoist / gc-free plans, `eco.incref/reset/free` rejected by RC elimination,
  span-cursor-across-GC rejections).
- **D — other**: `-emit=mlir` parse/print round trips (3), MAX graphs (2), the JVM's own lowering fixtures
  (10).

| Kind | codegen | span-codegen | jvm/lowering | max | Total |
|---|---|---|---|---|---|
| A executable | 248 | 107 | – | – | **355** (341 jit, 14 jit+ir) |
| B verifier-negative | 31 | 6 | – | – | **37** |
| C native shape | 104 | 6 | – | – | **110** (86 IR shape, 16 late rejections, 8 probes) |
| D other | 3 | – | 10 | 2 | **15** |
| Total | 386 | 119 | 10 | 2 | 517 |

## 2. Measurement

### 2.1 How native prints (what kind-A fixtures check)

`eco.dbg` (`Ops.td:504-526`) has two forms, lowered by `DbgOpLowering`
(`runtime/src/codegen/Passes/EcoToLLVMErrorDebug.cpp:81-166`):

- **Untyped** (no `arg_type_ids`; 352 of 355 kind-A files use it): **one call and one line per operand**,
  even for `eco.dbg %a, %b : i64, f64`. `i64` → `eco_dbg_print_int` = `[eco.dbg] %lld\n`; `f64` →
  `eco_dbg_print_float` = `[eco.dbg] ` + JS-style float text; `i32` (Char) → `eco_dbg_print_char` =
  `[eco.dbg] 'c'`; anything else (`!eco.value`) → `eco_dbg_print(&v,1)` = `[eco.dbg] ` + untyped
  `print_value` (`Ctor<n> …`, `{ f0 = … }`, lists, `<function>`, …)
  (`runtime/src/allocator/RuntimeExports.cpp:3798-3821`).
- **Typed** (`arg_type_ids` present): `eco_dbg_print_typed` (`RuntimeExports.cpp:3882-3895`): no prefix;
  two operands whose first is a String type print `label: value`, otherwise one line per operand, via the
  type table.
- All of it goes through `output_text`: the thread's capture stream in-process, else **stderr**
  (`RuntimeExports.cpp:107-113`). `eco.crash` prints `Elm runtime error: <msg>` to stderr and exits 1
  (`RuntimeExports.cpp:3184-3200`). `main`'s return value is never an exit status: the in-process runner
  ignores it; the `ecoc` subprocess prints `main() returned: N`, `Stack map: N bytes`, `JIT execution
  completed successfully` to stdout (`runtime/src/codegen/ecoc.cpp:468-477`), which no fixture checks.

JVM: only the typed form is lowered (`Rt.dbg`/`Rt.dbg2` → `Printer.dbgText`, `JvmOpsHeap.cpp:273-301`); the
untyped form is a hard error (`JvmOpsHeap.cpp:274-277`). But the Java printer already contains a port of the
untyped printer (`jvm/runtime/src/eco/runtime/Printer.java:274-440`, `Printer.toStringUntyped`, `:100`),
and `DebugOutput.write` goes to stderr like native (`DebugOutput.java:22-30`). Crash: `Rt.crash` prints the
same text and exits 1.

### 2.2 `eco-jvmc` today, on all 517 files (first error, bucketed)

Kind A (355): **0 lower.**

| n | First error |
|---|---|
| 153 | `eco.dbg without arg_type_ids (untyped Debug.log is not supported on the JVM)` |
| 95 | `value of type !eco.span.cursor<…> is not supported by the JVM backend` (`JvmFunction.cpp:34`) |
| 50 | `Dialect 'llvm' not found` (hand-written `llvm.func` evaluators / runtime declarations) |
| 12 | `unsupported op 'eco.joinpoint'` |
| 9 | `function body ends in an unexpected terminator ('func.return')` (`JvmFunction.cpp:643`) |
| 9 | `eco.global @x is not a CAF memo slot` (`JvmSymbols.cpp:111`) |
| 7+1+1+2 | `unsupported op 'arith.divf' / 'arith.mulf' / 'arith.addf' / 'arith.bitcast'` |
| 6 | `unsupported op 'func.call'` |
| 2+2 | `unsupported op 'eco.allocate' / 'eco.allocate_string'` |
| 2 | `unsupported op 'eco.string_literal'` (invalid UTF-8 literals) |
| 1 each | `eco.int.bitmap_index`, `eco.hash`, `eco.is_constant`, `eco.constant.spare` |

The first error hides the rest: 355/355 have a non-`!eco.value` `main` (the check at
`JvmLowering.cpp:161` would fire next), 351 use `func.return`, 352 untyped `eco.dbg`.

Kind B (37): all rejected, exit status 1, and **37/37 print the CHECK'd verifier diagnostic** (same
`EcoOps.cpp` verifier, parse with `verifyAfterParse`, `eco-jvmc.cpp:73-76`). Kind C (110): 3 lower
(`gcfree_plan_list_pos_view`, `list_cursor_escape_slot`, `list_cursor_fused_walk`), meaningless for the
JVM. Kind D: the 8 positive JVM fixtures lower, the 2 `// ERROR:` ones fail as designed; MAX graphs do not
parse (unregistered dialect).

### 2.3 With the tier-1 additions (simulated)

Each kind-A file was rewritten in `/tmp` (never in `/work`) to what the tier-1 lowering would accept:
untyped `eco.dbg` → per operand `eco.box` (if raw) + call of a 10-line Java shim
`eco.kernel.elm.RcShim.dbg(Object)` that writes `"[eco.dbg] " + Printer.toStringUntyped(v)` through
`DebugOutput.write` (`RC-method/RcShim.java`); `return`/`func.return` → `eco.return`; `func.call` →
`eco.call`; a `@main() -> !eco.value` wrapper around the original `main` (result discarded). Then
`eco-jvmc`, `java -Xverify:all`, the fixture's jit RUN lines matched by a Python port of
`verifyPatternsOrdered` (validated: it accepts the native `ecoc -emit=jit` output of all 157 fixtures
below), and a line-by-line diff against native `ecoc -emit=jit` output.

**N = 157 lower, M = 157 run (153 exit 0, 4 crash fixtures exit 1 as expected), K = 154 match**, and those
154 are **byte-identical to native** except native's three banner lines. The 3 non-matches:

- `box_assert_aborts.mlir` (`not --crash … -forbid-primitive-boxes`) and `reach_jit_rejected.mlir`
  (`not … --exe-reachability`) test native `ecoc` flags: inherently native.
- `case_char_high_codepoints_jit.mlir` — **a real semantic divergence**. For a two-region `eco.case`,
  native takes alternative 1 iff the scrutinee equals `tags[1]`, else alternative 0
  (`Passes/EcoControlFlowToSCF.cpp:270-300`, "the tested code point is the second tag"); the JVM takes
  region 0 iff it equals `tags[0]`, else region 1 (`JvmFunction.cpp:792-800`). They agree when the
  scrutinee matches one of the two tags (all compiler output, apparently: G1/G2 pass), and disagree
  otherwise (`is_grin(U+F800)`: native 0, JVM 1). Either the dialect documents which region is the
  default for a two-way case and one side changes, or the fixture is native-only; it should not be
  silently skipped.

## 3. Gap list for kind A

Counts are files whose *only* remaining blockers are the listed ones (static census of each file, after
tier 1; `jvm_blockers_after_tier1` column of the TSV).

### Tier 1 — module shape and printing (unlocks 154 measured, +1 after the case decision)

| Gap | Files needing it | Work | Faithful? |
|---|---|---|---|
| Untyped `eco.dbg` (per operand, `[eco.dbg] ` + untyped/primitive text) | 352 | small: new `Rt.dbgUntyped(Object)` (+ raw i64/f64/i32 overloads or box first) calling the existing `Printer.untyped`/`printPrimitive`; drop the error at `JvmOpsHeap.cpp:274-277` | yes (measured identical) |
| `@main` returning `i64`, `()` or nothing | 355 | small: relax `JvmLowering.cpp:157-162`; the main class's handle/`EcoMain.run` must accept and discard a non-object result | yes (native ignores it) |
| `func.return` as a function terminator | 351 | trivial: accept beside `eco.return` in `lowerReturn` (`JvmFunction.cpp:642`) | yes |
| `func.call` (direct) | 21 | trivial: same path as direct `eco.call` (`JvmOpsCall.cpp:55-141`) | yes |
| Two-way `eco.case` default region | 1 | decision, then one-line change on one side | n/a |

These are not compiler output (the profile never emits them), so they extend the accepted input beyond
JVM_CGEN_003's "compiler output" set; each still has one defined meaning, so accepting them does not
weaken the "never skip an op" rule.

### Tier 2 — modest op additions (≈43 files)

| Gap | Files | Semantics on the JVM | Difficulty |
|---|---|---|---|
| `eco.joinpoint` / `eco.jump` | 12 | body = label after storing the jump args into the joinpoint's param locals; `jump` = stores + `goto`; continuation after. Single-block bodies in all 12 (no `cf` blocks). Fits the uniform-frame discipline (empty stack at labels) | medium (~150 LOC in `JvmFunction.cpp`) |
| `eco.global` (non-CAF) + `eco.load_global` / `eco.store_global`, `eco.global @g = @init` with init order | 9 | private static `Object` field per global; initialisers run in module order before `main` (native `__eco_init_globals`) | small–medium |
| `arith.addf/subf/mulf/divf/negf/remsi/sitofp/bitcast`, `scf.for` | 18 | `dadd`…`dneg`, `lrem`, `l2d`, `Double.doubleToRawLongBits`/`longBitsToDouble` (NaN payloads preserved by raw bits), `scf.for` as a counted loop | trivial–small |
| `eco.int.bitmap_index` | 1 | `Long.bitCount(bitmap & (bit-1))` | trivial |
| `eco.string_literal` with invalid UTF-8 | 2 | decode with U+FFFD replacement exactly as native (`"\80"` → `"�"`) before `ldc` | small |
| `eco.hash` (inline primitive hash) | 1 | needs a bit-exact port of the runtime hash walker | medium; low value |

### Tier 3 — span / bytes (97 files: 96 span-codegen + `span_array_template`)

Every span fixture allocates `!eco.span.cursor<bytes|string|array, …>` values (`eco.span.alloc/cursor/
read/write/read_scalar/write_scalar/require/finish/extract/copy/load/store/view/advance`, `eco.string.utf8_*`,
`write_char/read_char`, plus `eco.array.*` templates in one). A JVM model is possible and mostly faithful
(cursor = (buffer, pos, end) in locals; bytes = `byte[]`/`ByteBuffer` with explicit endianness, string =
UTF-16 `char[]`/builder, array = `Object[]`), and the fixtures' round-trip oracles would carry over. But it
is the elm/bytes machinery the JVM backend explicitly leaves out (`docs/jvm-backend.md` "Out of scope";
profile `spanIntrinsics=false`), the type change touches `SsaKind`/locals (a cursor is several JVM
values), and the "across a forced collection" fixtures test native GC behaviour. Large; defer with the
rest of elm/bytes.

### Not faithful / never

| Group | Files | Why |
|---|---|---|
| Raw allocation `eco.allocate`, `eco.allocate_string` (incl. `dbg_all_values`) | 6 | allocates a sized uninitialised native object; no JVM meaning (could only be faked) |
| `eco.is_constant`, `eco.constant.spare` (`type_table_wrapper_nullable_print`) | 2 | test embedded-constant / spare-word pointer bits (REP_CONSTANT_003, nullable repr) |
| `llvm.*` in the fixture | 50 (42 codegen, 8 span) | hand-written LLVM evaluators read raw heap words (`eco_resolve_hptr`, offset 8), call `eco_alloc_int`, `eco_minor_gc`, `eco_major_gc`, `eco_gc_add_root` …; `eco-jvmc` does not even register the LLVM dialect. These are the only fixtures calling runtime C symbols directly |
| Native `ecoc` flags on the jit line | 2 | `-forbid-primitive-boxes`, `--exe-reachability` |

Ops on the task's checklist that kind-A fixtures do **not** need: indirect `eco.call` (only in C / llvm
fixtures; `JvmOpsCall.cpp:58`), `eco.crash`/`eco.expect` (already lowered; the 4 crash fixtures match),
`eco.safepoint` (C only), `musttail` (accepted and ignored; `musttail_call.mlir` matches because it is
shallow), value-word ops `tag_word/untag/is_word` (only in llvm-dialect fixtures), SSA aggregates
(`eco.make.record/cons`, C only), multi-result/sret functions (1 C fixture), RC placeholders (C/B only),
list chunk ops (C only). Kernel symbols: the only `Elm_Kernel_*` a kind-A fixture calls
(`Elm_Kernel_String_uncons`, `uncons_fusion_inline.mlir`) already binds and matches.

## 4. Estimate and recommendation

| Kind A (355) | Files | Share |
|---|---|---|
| (a) pass today | **0** | 0% |
| (b1) tier 1 (4 small additions), measured | **154** (+1 after the two-way-case decision) | 43% |
| (b2) tier 2 (joinpoint, globals, float arith, bitmap_index, invalid UTF-8, hash) | **43** (predicted from the static census, not run) | 12% |
| (b3) span model (elm/bytes scope) | 97 | 27% |
| (c) only with a native-representation model — not recommended | 8 | 2% |
| (d) never (llvm dialect, native flags) | 52 | 15% |

Plus kind B: 37/37 pass through `eco-jvmc` today. Kinds C (110) and D are not JVM tests.

**Recommended target: kind A tiers 1+2 (≈198 fixtures) plus the 37 B fixtures**, with every other file
listed in a manifest with its reason. Tier 1 is a day's work and gives the JVM backend a scalar /
heap / closure / string / list conformance check at a finer grain than the E2E gate; tier 2 is a few days
and is chosen per op (joinpoint and globals widen the lowering beyond compiler output and should be taken
only if the fixtures are wanted). Span waits for an elm/bytes decision.

Runner design:

- **A sibling of `run-jvm-e2e.js`**, e.g. `test/scripts/run-jvm-fixtures.js`, reusing its process
  runner, report/log layout and `--filter/--jobs/--keep` options, but with a new directive module
  `jvm-e2e/fixtures.js`: a port of `parseRunLines` (`CodegenIsolatedTest.hpp:145-225`, rejecting what it
  rejects) and of `verifyPatternsOrdered` (`CheckPatterns.hpp:543-648`). `jvm-e2e/directives.js` is the
  E2E `-- ` grammar with **unordered** matching (`directives.js:10, 252`), so it cannot be reused as is;
  the ordered matcher and prefix handling are new (the Python port used here is ~100 lines and accepted
  157/157 native outputs).
- **Semantics per RUN line**: only `-emit=jit` lines run on the JVM (`eco-jvmc` then `java -Xverify:all`);
  exit rules as lit (`not` ⇒ non-zero, here 1 from `Rt.crash`; `not --crash` has no JVM meaning ⇒
  manifest-excluded); check the line's prefixes against stdout+stderr. Non-jit lines of a `jit+ir` file
  are skipped *by manifest*, not silently. Kind B: run `eco-jvmc`, require exit 1 and the line's CHECKs
  (no java).
- **Manifest** `test/jvm/fixtures-manifest.tsv` (`suite, file, kind, jvm_status, reason`), generated
  once from this TSV and checked by `--self-test`: every `.mlir` in the two directories must have a row,
  so a new fixture fails the runner until classified; `jvm_status ∈ {run, verify-only, skip}` with a
  mandatory reason for skip (`native-shape`, `llvm-dialect`, `native-flag`, `span`, `native-repr`,
  `divergence:<doc>`). Alternatively an in-file `// SKIP-JVM: reason` like the E2E `-- SKIP-JVM:`; the
  manifest is preferred because the native harness rejects unknown directives only by prefix and the
  fixtures belong to the native suite.
- Target `jvm-fixtures`, outside `check`/`full`, like `jvm-e2e`. JVM start-up dominates (~0.3 s per
  fixture); ~235 fixtures at 6 jobs is well under a minute.

## 5. Kind B: does it need the JVM?

No. The verifier is the shared `EcoDialect` code linked into both `ecoc` and `eco-jvmc`, and the native
suite already runs these 37 files. Running them through `eco-jvmc` adds one real check: that `eco-jvmc`
verifies after parse, prints MLIR's diagnostics unchanged and exits non-zero — measured: 37/37 exit 1 and
satisfy their CHECK lines. That is worth keeping as a cheap smoke test (no java needed), but it is not
JVM-semantics coverage. The 16 other `not` fixtures (late, native-pass rejections) are **not** meaningful
through `eco-jvmc`: it rejects them for an unrelated reason (missing LLVM dialect, "unsupported op
`eco.incref`"), which would make a "non-zero exit" check pass vacuously — exclude them.

## 6. Findings worth acting on regardless

1. Two-way `eco.case` default-region disagreement between native SCF conversion and the JVM lowering
   (§2.3). Not hit by the E2E corpus; pinned only by `case_char_high_codepoints_jit.mlir`.
2. `design_docs/theory/verification/codegen-tests.md` says an `XFAIL:` file is skipped; the harness now runs
   it as an expected failure and reports XPASS (`CodegenIsolatedTest.hpp:439-476`).
3. Three D fixtures look misdeclared for a non-native reader (`@Elm_Kernel_String_length` declared without
   `is_kernel`; parse-print fixtures with `func.return`) — harmless natively.

## 7. Method and reproduction

Scratch under `/tmp/jvm2/rc/` (outputs, jars, run logs, native outputs); copies of the scripts in
`RC-method/`:

- `rc.py` — RUN-line parser, classifier, FileCheck-order matcher; runs `eco-jvmc` on all 517 files,
  `ecoc --emit=mlir` on the negative ones, java on whatever lowers → `results.json`.
- `census.py` — static op/shape census per file → `census.json` (feature sets used for the tier
  prediction).
- `shim.py` + `RcShim.java` — the tier-1 rewrite (needs `rcmatch.py` = `rc.py` up to `files=[]`; compile the
  shim with `build/toolchain/jdk/bin/javac -cp build/jvm/eco-runtime.jar`) → `shim.json`.
- `native.py` — `ecoc <f> -emit=jit` on the 157 lowered fixtures, matcher validation and diff → `native.json`.

TSV columns: `kind`, `subkind`, RUN emits (`!` = `not`), jit flags, `eco_jvmc_today` (first error or ok),
`shim_lower/exit/match`, `native_output_identical`, `jvm_blockers_after_tier1`, `jvm_tier` (`b1-pass`,
`b1-divergence`, `b2`, `b3-span`, `c-repr`, `d-llvm`, `d-native-flag`, `B-jvmc-same-diag`, `d-native`,
`backend-independent`, `own-runner`, `n/a`), note.

Caveats: tier-2 numbers are static predictions (a later blocker could appear once the first is removed);
the shim boxes raw operands before printing, which the real lowering need not do (the output is the same:
the untyped printer treats `Long`/`Double`/`ElmChar` as Int/Float/Char, `Printer.java:314-316`); untyped
`eco.dbg` of an `i1` operand did not occur.

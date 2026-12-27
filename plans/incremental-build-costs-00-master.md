---
status: partial
updated: 2026-12-27
remaining: "All nine parts are built (part 09 as FP1 to FP4). Every gate passes with the fixes in (Outcome, The gates run again): heap-validate check and stress, full, the bootstrap, run-jit-run-e2e, run-jit-run-e2e-tier and full-jvm. Owed: the user's decision on the pack (part 09, FP5 to FP9); part 08's static musl build."
---

# Incremental build costs: master plan

**Aim.** Remove the costs of an incremental front-end build that research on 2026-12-26 found to
be avoidable, and fix two faults that let a build reuse a stale module. The series follows
`incremental-front-end-00-master.md`, whose caches it measures and repairs. It adds no new cache
layer.

**What the research found.** After a small edit the compiler's self-build takes 28 to 31 s, and a
build with no edit 23.9 s. Most of that is not chunking or hashing:

| Part of a build after a small edit (`nl-e1`) | Time | |
|---|---|---|
| Whole-program passes that no cache skips (id assignment, representation, inlining, global optimization, merge, naming) | 14 to 16 s | M |
| State file: load, install, write | about 5.6 s | M |
| MLIR phase, fixed part: slices 2.2, lookup 0.6, descriptor pool 0.45, replay 0.34 | about 4.3 s | M |
| Modules compiled | about 2 s | M |
| Generating the units that changed | under 0.1 s | M |

M = measured, R = read from code, E = estimated, here and in every part. **Machine:** Intel Xeon
6521P, 24 CPUs, 15 GB RAM, in a container; single runs; the compiler's self-build to the bundle
with `--optimize`, and the 27 edits of `test/incremental/edits/MANIFEST.tsv`. Numbers from another
machine are not comparable with these.

Findings that shape the series:
- **Two wrong-build bugs** in the module layer (part 01). One needs only ordinary editing. Review
  of the plans found a third stale case there: `--kernel-package` is not recorded with the entries.
- **The incremental gate cannot see a stale module**: its "clean" build reuses the same `.ecot`
  files and `d.dat` (part 01, step SI2).
- **Solver indices in interfaces** cause 412 needless module compilations over the 27 edits
  (part 02).
- **Id assignment** costs 4.0 s and about 4 GB on every build because it discards the sharing of
  the type table (part 03).
- **Hashing is cheap.** The hash function is about 0.05 s of the 2.3 s that slices take. Time
  stamps cannot replace the slices: in 5 of the 27 edits a spec's slice changed although its
  module was not compiled.
- **Smaller output units lose.** With 32 specs to a bucket in place of 256, the MLIR phase of a
  build with no edit goes from 4.3 to 6.3 s (M). 23 of the 27 edits make at most 5 units again.
  `bucketSpecs` stays 256. The back end does not change this (see "Checked against the back end"
  below).

## The parts

| Part | File | What | Size | Saves |
|---|---|---|---|---|
| 01 | `incremental-build-costs-01-stale-importers.md` | A module is reused only against the interfaces it was compiled against; a killed build leaves nothing a later build trusts; the gate's clean build becomes clean | medium, `d.dat` format | correctness |
| 02 | `incremental-build-costs-02-interface-without-solver-indices.md` | The interface is built from the annotations before stamping, so an edit no importer can see compiles one module | four lines and tests | about 2 s typical, 17 s worst (M, prototype) |
| 03 | `incremental-build-costs-03-shared-types-in-id-assignment.md` | Id assignment rewrites a type without variables once per module | large | 3.5 to 4.5 s and about 4 GB on every build (M for the phase; the prototype's output was wrong in one unit) |
| 04 | `incremental-build-costs-04-state-file-sections.md` | The state file has a self-contained section per home module; an unchanged section is copied as bytes | medium, state file format | about 1.6 s after an edit; about 0.4 s slower with no edit (E) |
| 05 | `incremental-build-costs-05-layout-in-slices.md` | A guard on the layouts that code generation reads; then a type's digest stops covering the layouts of types it only contains | medium | about 2 s on `nl-e5` only (E) |
| 06 | `incremental-build-costs-06-per-name-dependencies.md` | An importer is compiled against, and depends on, only the names it asks an import for | large, `d.dat` format | about 17 s when a widely imported module's interface really changes (E) |
| 07 | `incremental-build-costs-07-content-hashed-sources.md` | Sources, `elm.json` and local packages are checked by content | medium, `d.dat` format | avoids full recompiles of 27 s; fixes missed changes |
| 08 | `incremental-build-costs-08-build-id-stamp.md` | The stamp uses the linker's build id | small | about 0.55 s on every build with the `eco` that CMake links, 328.7 MB (M); about 0.25 s with a compiler made by `eco make --output` (E) |
| 09 | `incremental-build-costs-09-fragment-pack-and-pool-cache.md` | Descriptor pool units are cached (FP1, FP2); no file time is set for units the manifest already names (FP3); then, if the numbers still call for it, an entry point's units go in one pack file | small (FP1 to FP3), medium (the pack) | pool about 0.36 s; FP3 about 0.3 s; the pack about 0.1 s more of lookup and most of the sweep's 0.1 to 0.4 s (E) |

Each part lists its own steps, checks, gates, risks and the decisions that are the user's.

## Order

```
01 ──► 02 ──► 07 ──► 06
03, 08, 09, 04, 05: independent of the chain and of each other.
04's and 03's gates use part 01's clean build (step SI2), so they come after it.
```

Recommended order of work: **01, 02, 03, 08, 09 (steps FP1 to FP4), 04, 07, 06, 09 (the pack, if
it is still wanted), 05.** The reasons:
- 01 first: it is the correctness fix, and its step SI2 gives every later part a gate that can see
  a stale module.
- 02 and 03 next: the two largest savings on ordinary edits. 02 is four lines.
- 08 and the first steps of 09 are small and stand alone. Whether to build the pack is decided
  after them, on measured numbers.
- 07 before 06: both change the entries of `d.dat`, and 06 is the larger and riskier change.
- 05 last: it helps one kind of edit. Its first two steps (the guard) check a claim that the
  cache already relies on, and may be done at any time.

**Formats, so that no number is used twice.**

| Format | Today | Changed by |
|---|---|---|
| `detailsFormatVersion` (`Builder/Deps/Details.elm`) | 1 | 01 → 2, 07 → 3, 06 → 4 |
| State file `formatVersion` (`Monomorphize/Solver/SpecState.elm`) | 1 | 04 → 2 |
| `Slices.cacheFormatVersion` | 1 | 09 and 05 each raise it by one, from its value at landing |
| `interfaceFormatVersion`, `typedGraphFormatVersion` | 1, 9 | none |

If the parts land in another order, the numbers follow the order of landing. The entry of a
module in `d.dat` is owned as follows: 01 owns the hashes of interfaces (`interface`, `imports`);
07 owns the source hash and what becomes of `path` and `time`; 06 changes only the value type of
`imports`.

## Rules for every part

1. **A bug is shown by a test first.** The test fails on today's code, or is marked as expected to
   fail, and is run to show it.
2. **Clean equals incremental.** A part that changes what is reused shows that the incremental
   output is byte-identical to a clean build of the same sources, for the base and all 27 edits.
   For a part that changes the reuse of modules (01, 02, 06, 07) a **clean build starts without
   `eco-stuff`**: `--no-cache` and `caches-off.json` still read the `.ecot` files and entries that
   are there. A cache hit replays the old bytes, so two cached builds prove nothing.
3. **Every build uses `--optimize`.**
4. **Timing.** Build, measure once, compare with the recorded baseline below; no alternating runs.
   A result names the machine, and is not written into `design_docs/`. On another machine, take
   the baseline again first.
5. **Gates.** `cmake --build build --target full`, the bootstrap and the heap-validate run are
   owed once at the end of each part and are started only on the user's go.

## Recorded baseline (M)

The tree of 2026-12-26, the machine above, one run each, from the caches of a build of the
unedited source. "Modules" is the number compiled; "units" the number of output units made again
(of 554).

| Edit | Wall s | Modules | Units | Edit | Wall s | Modules | Units |
|---|---|---|---|---|---|---|---|
| no edit | 23.91 | 0 | 0 | cold, empty caches | 102.54 | all | all |
| nl-e1 | 30.61 | 5 | 2 | nl-e2 | 30.02 | 5 | 3 |
| nl-e3 | 29.32 | 5 | 1 | nl-e4 | 27.52 | 5 | 5 |
| nl-e5 | 37.94 | 33 | 118 | nl-e6 | 28.42 | 5 | 3 |
| x12-e1 | 26.06 | 1 | 1 | x12-e2 | 29.14 | 5 | 1 |
| x12-e3 | 29.08 | 5 | 1 | x12-e4 | 50.43 | 24 | 140 |
| x12-e5 | 26.23 | 1 | 1 | x12-e6 | 42.72 | 152 | 0 |
| x12-e7 | 25.77 | 1 | 1 | x12-e8 | 27.01 | 2 | 1 |
| x12-e9 | 27.29 | 1 | 0 | x12-e10 | 31.60 | 19 | 1 |
| x13-e1 | 23.19 | 1 | 0 | x13-e2 | 26.04 | 1 | 1 |
| x13-e3 | 44.37 | 152 | 1 | x13-e4 | 40.77 | 21 | 14 |
| x13-e5 | 28.00 | 29 | 34 | x13-e6 | 26.06 | 3 | 2 |
| x13-e7 | 45.46 | 159 | 0 | x13-e8 | 26.21 | 1 | 1 |
| x13-e9 | 46.17 | 152 | 2 | x13-e10 | 25.63 | 1 | 3 |
| x13-e11 | 25.50 | 1 | 1 | | | | |

The compiler that made these was built from the tree by `eco make --output=<exe>` (138.6 MB, no
build id), not linked by CMake; part 08 explains the difference, which is about 0.4 s of each
build. Other builds ran on the machine during some of these, one large build at a time. The first three
edits (nl-e1 to nl-e3) show a cache lookup of 1.6 to 1.8 s where later ones show 0.6 s; the cause
is not known. Wall times of single runs vary by 1 to 2 s.

**Retaken on a clean build, with the back end (2026-12-26).** `benchmarks/incremental-build-baseline.md`
has the same machine's figures for the tree with part 06 of the front-end series in, the `eco` that
CMake links (328.7 MB) and `eco-run`, three runs each, the compiler started under the JIT with
`--version`. Use it as the baseline for no edit, `nl-e1` and the cold build; the table above stays
the baseline of the other 25 edits until they are retaken.

| | Front end | `eco-run` to `main` | Whole run |
|---|---|---|---|
| Cold, no `eco-stuff` | 100.0 to 102.1 s | 7.5 to 8.0 s | 108.3 to 110.2 s |
| No edit | 23.4 to 23.7 s | 1.31 to 1.36 s | 25.2 to 25.7 s |
| `nl-e1` | 28.3 to 29.0 s | 3.19 to 3.22 s | 31.7 to 32.4 s |

The front end is about nine tenths of the whole run in each row. In the three `nl-e1` runs the
cache lookup took 0.53 to 0.58 s, so the 1.6 s above was not repeated, and 30.61 s is about 2 s
high. The hash of the executable is about 0.55 s of "typed graph load" with this `eco`.

## Expected result

All estimates (E), from the parts' own numbers. They are sums of savings measured or estimated one
at a time, and savings do not always add.

| Build | Today (M) | After the series (E) | Mostly from |
|---|---|---|---|
| No edit | 23.9 s | about 19 to 20 s | 03, 08, 09 |
| A private edit in one module (`nl-e1`) | 28 to 29 s | about 21 to 22 s | 02, 03, 04 |
| An unused private function in a module that 151 modules import (`x12-e6`, `x13-e9`) | 43 to 46 s | about 21 to 23 s | 02, 03 |
| A new exposed function there (`x13-e3`) | 44 s | about 21 to 23 s | 06, 03 |
| A new constructor of a widely held type (`nl-e5`) | 38 s | about 22 to 24 s | 06, 05, 03 |
| A new field of a widely used record (`x12-e4`) | 50 s | about 43 to 45 s | 03, 04; its code really changes |
| The project folder moved, or `elm.json` touched | + 27 s | + 0 | 07 |
| Peak memory | 8.2 to 8.4 GB | about 4.5 to 5.5 GB | 03 |

And the three stale-module cases of part 01 can no longer happen, with a gate that would have
shown them.

## Outcome (2026-12-27)

All nine parts are built, part 09 as FP1 to FP4 only. Nothing is committed. Each part's file has an
"As built" section with its deviations and checks.

Measured once on an idle machine (Intel Xeon 6521P, 24 CPUs, 15 GB RAM, container), front end only,
with compilers made by `eco make --output` from the tree before the series and from the finished
tree. "Today (M)" above was taken with the `eco` that CMake links, so the row to compare with is
"before" here. Wall seconds; the tables and phases are in
`benchmarks/incremental-build-baseline.md`.

| Build | Before | Expected above | As built |
|---|---|---|---|
| Clean | 99.4 s, 10.5 GB | not estimated | 94.9 s, 6.2 GB |
| No edit | 23.1 s | about 19 to 20 s | 18.8 s |
| `nl-e1` | 27.7 s | about 21 to 22 s | 19.2 s |
| `x12-e6` | 42.1 s | about 21 to 23 s | 18.7 s |
| `x13-e3` | 44.2 s | about 21 to 23 s | 19.2 s |
| `x13-e7` | 44.4 s (indicative) | not estimated | 18.9 s |
| `nl-e5` | 39.5 s (indicative) | about 22 to 24 s | 19.9 s |
| `x12-e4` | 54.4 s (indicative) | about 43 to 45 s | 45.1 s |
| Project folder copied, or `elm.json` or a source touched | every module compiled | + 0 | no module compiled (part 07's own check) |
| Peak memory of an incremental build | 6.8 to 9.5 GB | about 4.5 to 5.5 GB | 2.3 to 3.4 GB |

Over the 27 corpus edits the modules compiled sum to 51, against 790 before. In the gate's own timing 23 of
the 27 edits build in 19.1 to 20.4 s; the others are `x13-e5` (21.2 s), `x12-e9` (23.0 s), `x13-e4`
(23.9 s) and `x12-e4` (43.2 s).

Checked with the compiler of the finished tree: `elm-tests` (23,881 passed, 0 failed);
`run-compiler-io-tests` (63 pass, 0 fail, 5 skipped for the JVM; run after part 06, before part
05); the targets `unit-cache`, `state-file` and `loop-check` (optimized, dev and on the compiler
itself); `check-incremental-build.py` three ways (`--edits all --state-file`, `--replay 20`,
`--edits all --unit-cache verify`), each "all as expected" with `ASKED fallback=0` in every build.

The output is also the same as before the series: for the clean build and each of the 27 edits, the
finished compiler's bundle of the frozen source has the bytes of the bundle that a clean build by
the compiler of before the series made (`local-dev/incremental-dev/self.sh`). Stage 1 builds from
the finished tree with stock `elm make`.

**The full gates (2026-12-27, on the user's go).** Each was run once on the finished tree.

| Gate | Result |
|---|---|
| `full` | Passes. JIT E2E 4,096 of 4,096; `eco-run` quick leg 158 of 158; JS E2E 399 of 399 (28 skipped); eco-test compat 18 of 18 native and 18 of 18 JS; Node addon, driver CLI, `eco-run` host tests and MAX smoke pass. |
| `bootstrap` | Passes. The fixed points of Stages 4b and 8c hold, Stage 9b builds `eco-2`, the incremental-build check passes with a build id, `eco-run-cli` 25 cases, 0 failed. |
| `run-jit-run-e2e` | Passes: 1,725 of 1,725, no start-up failure. |
| `full-jvm` | Passes. JVM E2E 2,024 of 2,024 (16 skipped), stress 115 of 115, the `.jar` tests 9 of 9, eco-test compat 18 of 18. |
| `run-jit-run-e2e-tier` | Fails. Five legs pass with 1,724 of 1,724 (`tier-all`, `tier-half`, `tier-drain`, `tier-default`, `tier-rtdyld`). The two legs under the tiny nursery, `tier-gc` and `tier-gc-caf0`, each fail the same 8 programs. |
| heap-validate (`build-validate`) | One unit test aborted the first run; with the test mended the whole test binary runs to its end, 4,096 of 4,097 (the failure is `eco-system/HashedViewTest`). Stress 114 of 115. No `[heap-validate]` line but those of the negative controls. |

`full` stopped the first time in its static checks: `check-filesystem-nothrow.sh` did not recognise
the error-code overload in `Hash.cpp` (`fileHashHex`, the branch that Linux does not compile). The
variable is now named `ec`. The bootstrap's first run was killed in Stage 5 when the machine ran
short of memory; Stage 5 costs what it did before the series (775 s before, 751 s and 818 s after,
peak 11.3 GiB).

**The failures are not the series'.** For each program that fails, the compiler of before the series
and the finished compiler write the same bytes of MLIR, and the program fails the same way with
either. The series' C++ changes are the build id stamp of part 08; they touch no collector, hash
slot or `Flate` code.

- `tier-gc`, `tier-gc-caf0`: `eco-system/HashedViewTest` (`lists`, one `False`),
  `eco-system/HashTypedTest` (`tuples`, one `False`) and `eco-system/FlateNativeTest` (`raw: failed`)
  give wrong results under the tiny nursery. They need no tiering:
  `ECO_HEAP_CONFIG=test/support/heap-tiny-nursery.json eco-run -O0 --tier=off <program>.mlir` shows
  each, every time.
- The four `eco-system/WebSocketHttp2*Test` programs have `CHECK-NOT: failed`. Under the tiny
  nursery the collector walks stacks, and the statistics then print
  `public unwinder lookups: 0 (failed 0)` (`GCStats::printStackWalkBlock`). The programs' own
  output is right.
- `elm-explorations/BenchmarkSampleShapeTest` compares two timings (`grows`), and under the tiny
  nursery with forced tiering the comparison is `False`.
- heap-validate: the unit test `JitStub: an 18-argument call through stub, lazy entry and resolver`
  aborted (`stack walk check at eco_jit_resolve (HEAP_101)`). This was a fault of the test, now
  mended ("The JitStub abort" below); `HashedViewTest` prints
  `afterGc: [False,True,True]`; lowering in parts prints "names undefined type descriptor"
  errors that lowering whole does not ("Part lowering in the validate tree" below); the stress program `EcoSystemWebSocket` failed once and
  passes alone. The validate tree had last run on 2026-12-17 and linked with GNU `ld`; it is now
  configured for `lld`, as the main tree is.

**The JitStub abort (2026-12-27).** The test makes JIT code with `EcoJIT` and a `StubBlock` and no
lazy engine, and it did not tell the stack walker where that code is, which `StackUnwind::JitCode`
requires of whoever makes JIT code and which `LazyEngine` start does (HEAP_101). In check mode
`eco_jit_resolve` walks the stack both ways on a thread that has a heap. The Fast cursor stepped the
resolver's frame with the private libunwind, arrived in `f`'s body, did not know it for JIT code and
ended with "no unwind information", while the unwinder cursor went on to the outermost frame. It
needs check mode (`ECO_GC_WALK_CHECK=1`, or the validate build) and the whole test binary, since
only an earlier test gives the main thread its heap: the test passed alone, and in `full`, where
check mode is off. No product code is at fault and none changed. `test/jit/JitStubTest.cpp` now
walks with a Fast cursor too, which fails without the ranges in any build, and registers the slab,
the stubs and the resolver as the engine does. After that the whole test binary passes 4,096 of
4,096 in the main tree with `ECO_GC_WALK_CHECK=1`, and in the validate tree fails only
`HashedViewTest`.

**The tiny-nursery failures (2026-12-27).** All eight are dealt with, and so is the validate tree's
`HashedViewTest`. None is a fault of the collector or of the hash code.

- `HashedViewTest`, `HashTypedTest` and `FlateNativeTest`, and `HashedViewTest` in the validate tree,
  had one cause, in the lowering. `String.toList`, and any String fold whose callback allocates a
  bounded number of bytes, such as `String.foldl (::) []`, read the String's old copy after a
  collection that ran inside the loop. The tests' own helper reads a hash out of a `Debug.toString`
  text with `String.toList`, so the hashes were right and the helper's parse was wrong. The loop
  holds a raw position in the String, which SpanToLLVM rebuilds from the String after each call
  that may collect (BFOPS_039). `expandStringDataMarkers` in `EcoBackend.cpp` then folded the
  rebuilt position back to the old one wherever the callee is gc-leaf. A function that capacity
  hoisting covers (CGEN_074) is gc-leaf, but its caller reserves its room before the call, and the
  slow path of that check, `eco_ensure_nursery_slow`, collects. The fold now stops at every call
  where a collection can run once the later steps have run (`callMayReachCollection`): a covered
  callee, and the gc-leaf markers `__eco_alloc_inline`, `__eco_value_eq`, `__eco_sat_begin` and
  `__eco_sat_end`. SPAN_009 records the rule. Native executables had the fault too. Under the
  default heap it does not show, because the String's old copy is seldom overwritten before the
  loop ends.
- `test/eco-mlir/src/StringFoldConsGcTest.elm` is the test for it: five lines, all `False` before
  the change under `test/support/heap-tiny-nursery.json` and all `True` after, at `-O0` and `-O2`.
- The cost, on this machine (Xeon 6521P): a native loop that only calls `String.toList` on a
  6,000-unit String, 180 million Chars, takes 0.61 s where it took 0.51 s. Such a loop now reads
  the String's data pointer again after each callback. Doing that only on the slow path of the
  check would win it back; not done.
- The four `WebSocketHttp2*Test` programs: the statistics line now reads
  `public unwinder lookups: N (M without unwind information)`, so `CHECK-NOT: failed` no longer
  matches it.
- `BenchmarkSampleShapeTest` is removed (the user's ruling): it compared two measured times.
- Checked with the gate's own runner on only these tests, both legs (`tier-gc`, `tier-gc-caf0`):
  the 21 `Hash*` tests, `FlateNativeTest`, the four `WebSocketHttp2*Test`, `StringFoldConsGcTest`,
  `StringTemplateGcTest` and `InlineAllocConsTest` all pass. `HashedViewTest` passes alone in the
  validate tree. The whole legs, `full`, the bootstrap and the validate tree have not been run again
  since the change.

**Part lowering in the validate tree (2026-12-27).** The "names undefined type descriptor" errors
were 34 for one program and 6,578 over the validate tree's E2E run. A build with
`ECO_HEAP_VALIDATE` verifies the module after `EcoPAPSimplify`
(`VerifyAfterPAPSimplifyPass`), and the verifier requires every type descriptor that an op names to
be in the module. A fragment of a program names descriptors of other fragments, so each such
fragment failed its early passes, and the loader then lowered the program whole, which is right but
is not what the tree was meant to test: `eco-run --verbose` said
`not lowered in parts: fragment ...: the early passes failed`. The main tree does not run that
pass, and shows the same with `ECO_VERIFY_AFTER_PAPSIMPLIFY=1`. This is part lowering
(`plans/incremental-front-end-06-back-end-chain.md`) meeting a check that only validate builds run,
not this series. Now `lowerProgramInParts` marks a fragment's module with `eco.program_fragment`
until its late passes have run, and in such a module the verifier accepts a descriptor symbol that
the module does not define (CGEN_114). The test is
`JitParts: type descriptors of other fragments` (`test/jit/JitPartsTest.cpp`), which failed with
"fragment 0: the early passes failed" before the change. After it the validate tree's `eco-run`
lowers `HashedViewTest` in 55 parts with no error, `ECO_RUN_LINK=verify` finds its 222 units the
same as lowered whole, and in the validate tree the `JitParts` tests (4), the tests with `Hash` in
their names (45) and `eco-mlir` (55) pass with no such line. The whole validate binary has not been
run again, and it now lowers in parts where it lowered whole before.

**The stress failure in the validate tree (2026-12-27).** `EcoSystemWebSocket` was not a flake of
timing. It was the String fold fault above. The WebSocket handshake reads a header with
`String.toList` (`WebSocket/Internal/Handshake.elm`); when a collection ran inside that loop the
server read a wrong header, answered 400, and the program printed `False`
(`HandshakeRefused 400` at the client, `HandshakeFailed` at the server). A validate build shows a
stale read at once, where the default heap seldom does. In the validate tree the program failed
alone 4 runs of 9 with the old `stress-test`; with the rebuilt one it passed 28 of 28; with only the
String fold change taken out again it failed 5 of 10, at the same connections each time (wave 3
near connection 360, wave 8 near 489, wave 13 near 97). No heartbeat timed out in any run. The test
needs no change. The validate tree's `stress-test` had not been rebuilt since the morning: every
target of that tree is to be rebuilt before its gates are run again.

**The gates run again (2026-12-27, evening).** With the fixes above in, and every target of the
validate tree rebuilt, each gate was run once, one after another:

- heap-validate tree (`build-validate`): `check` 4,098 passed, 0 failed (the whole binary, the
  JitStub test included); `stress` 115 of 115; no "undefined type descriptor" line.
- `full`: 4,097 and 158 passed, 0 failed; JS E2E 398 of 398; `eco-test` compat 18 of 18 natively
  and on JS.
- `bootstrap`: the JS and native fixed points hold, the incremental-build checks are as expected,
  `eco run` command line 25 of 25. Stage 5 holds 12.3 GiB under node: on this machine (15 GB) the
  harness stopped the first attempt for want of memory, 12 minutes into that stage, and the second
  passed.
- `run-jit-run-e2e`: 1,725 of 1,725. `run-jit-run-e2e-tier`: seven legs, 1,724 of 1,724 each, the
  two tiny-nursery legs included.
- `full-jvm`: E2E 2,024 of 2,024 (16 skipped), stress 115 of 115, `eco-test` compat 18 of 18.

Not verified at all: macOS, Windows, and the static musl release build (part 08).

**The baseline retaken (2026-12-27).** The measurement of "Recorded baseline (M)" was taken again
with `eco` and `eco-run` built by CMake from the finished tree, three runs of each row. The whole
run of `--version` under the JIT is 100.6 to 102.9 s cold (was 108.3 to 110.2), 20.7 to 20.9 s with
nothing changed (was 25.2 to 25.7) and 22.4 to 23.0 s after `nl-e1` (was 31.7 to 32.4). The front
end's peak memory is 2.3 to 2.4 GB warm (was 6.6 to 8.0 GB). `eco-run` is unchanged. In dev mode
the same three rows take 75.3 to 76.6 s, 15.7 to 15.9 s and 17.4 to 17.5 s. Tables:
`benchmarks/incremental-build-baseline.md`, "Retake after the series".

Open: the pack of part 09. With FP1 to FP4 in, what a pack could still save is about 0.25 s of a
build of about 19 s, so the recommendation is not to build it.

## How the plans were checked

Each plan was drafted from the research on its topic, then reviewed by a reader who had not seen
it, against the code and with small test projects. Every plan came back sound after corrections,
and the corrections are in. What the reviews changed most: the checks. Several tests would have
passed without testing anything, the corpus gate's module counts were invalid after the first
edit, and two baselines were of the wrong executable. No fix in this series has been built; the
prototypes of parts 02 and 03 are the only code that ran, and part 03's was wrong in one unit.

## Checked against the back end's lowering in parts (2026-12-26)

Part 06 of the front-end series (`incremental-front-end-06-back-end-chain.md`; CGEN_120, JITC_008)
landed after this series was written. `eco run` now lowers a bundle fragment by fragment and keeps
what each fragment lowered to, so that after an edit only the changed fragments are lowered again.
The series was read against it:

- **No step changes.** That work changed `runtime/src/codegen`, `runtime/src/jit`, their tests and
  docs, and no Elm source. The back end takes nothing from the front end but the bundle: it hashes
  each fragment's bytes itself, and the bundle's index hash, the front end's unit keys and its
  store are not in its keys. Its entries are in `eco-run`'s own cache directory, with a limit of
  their own. No part of this series changes the bytes of a bundle, so none changes what the back
  end finds. `eco make` never lowers in parts.
- **The back end pays for a fragment whose bytes changed**, not for a unit the front end generated
  again. So parts 05 and 09 save front-end time only, and rule 2 (the bytes of a clean build) is
  also what keeps the back end's entries right.
- **Smaller output units gain nothing there either.** By that part's own record (its E2 design,
  section 13a) an edit of the corpus lowers mostly 1 to 5 of 587 fragments again, and a fragment
  costs the back end up to three entries.
- **The front end is now most of the wait from an edit to `main`.** Measured on this machine
  (`benchmarks/incremental-build-baseline.md`): after `nl-e1` the front end takes 28.3 to 29.0 s
  and `eco-run` 3.2 s to `main`. What this series saves, and the 19 s it leaves, are now nine
  tenths of the wait.
- **The baseline stands.** It is of builds to the bundle, which run no code that changed. Only the
  size of the CMake-linked `eco` in part 08 is to be read again.
- **References.** Line numbers into `test/CMakeLists.txt` moved by one and are corrected in parts
  04, 05, 08 and 09. The invariant numbers this series proposes (BUILD_001, BUILD_002, ECOT_004,
  CANON_007) are still free; CGEN_119, CGEN_120 and JITC_008 are taken. CGEN_117 was amended and
  CGEN_114 and CGEN_118 were not, so the texts that parts 05, 08 and 09 quote still match.

## What the series leaves

About 19 s of a build stay, whatever the edit. The series does not touch:
- the whole-program passes after monomorphization (representation, inlining, global optimization,
  merge, prune, naming): about 10 s;
- loading and installing the state file, about 1.8 s and more, since every node is needed by those
  passes;
- computing the slice of all 45,580 specs, 2.2 s, of which a median of 2 change;
- loading every typed graph and assigning ids to the whole program, about 2 s after part 03.

Those need a change of design (passes that run on changed units and summaries, as
`incremental-front-end-06-back-end-chain.md` now does for the back end), not a repair. Not planned
here either: a compiler that stays in memory between builds, smaller output units, and a lock
between two builds of one project.

## Decisions that are the user's

Each is set out in its part with a recommendation.

| Part | Decision | Recommended | Decided (user, 2026-12-26) |
|---|---|---|---|
| 01 | After a killed build the next build compiles every module once (27 s for the compiler) | accept; refine if killed builds prove common | accepted |
| 03 | Modules compiled in this build go through the `.ecot` codec, so that they share types too | yes | yes |
| 04 | A build with no changed record may be about 0.4 s slower | yes | yes |
| 05 | Do the narrowing (LS3 to LS5) now, or only the guard (LS1, LS2) | the guard now, the rest last | the guard now, the rest last |
| 06 | Dependencies per name rather than on the exposed part; compile against the cut-down interface | yes to both | yes to both |
| 07 | Drop the stored source path, rather than store it relative | drop | drop |
| 09 | Whether to build the pack at all, after FP1 to FP4 are measured. With a pack, entry points stop sharing units and it keeps three generations | FP1 to FP4 first; the pack only if their numbers hold and entry points share little | FP1 to FP4 first; the pack is decided after they are measured |

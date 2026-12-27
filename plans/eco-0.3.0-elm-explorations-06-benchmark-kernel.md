---
status: done
updated: 2026-12-16
---

# eco 0.3.0 explorations 06: the benchmark kernel

Part of the series indexed in `plans/eco-0.3.0-elm-explorations.md`.

This is the outline's A2, under decision D4. It depends on 01 (the folder, the module list, the
JVM binding rows, the test projects and the kernel-wiring checklist in
`plans/eco-0.3.0-elm-explorations-01-kernel-folder-and-wiring.md`). Nothing in the series depends
on it. It is the smallest kernel of the series, so it is the best first user of 01's wiring:
landing it right after 01 proves every list and runner with two functions.

## Goal

`elm-explorations/benchmark` 1.0.2 compiles, links and runs natively and on the JVM:
`Benchmark.LowLevel.operation` and `sample` have native and Java kernels, a whole benchmark can be
stepped to completion with `Benchmark.step` / `Benchmark.done`, and the E2E tests run on every
backend.

## Current state

- The package is not in eco's cache (`~/.eco/0.2.0/packages/elm-explorations/` has only
  `linear-algebra` and `webgl`); it is in stock Elm's (`~/.elm/0.19.1/packages/elm-explorations/
  benchmark/1.0.2`). Its `elm.json` depends on `BrianHicks/elm-trend 2.1.2 <= v < 3.0.0`,
  `elm/browser`, `elm/core`, `elm/html`, `mdgriffith/style-elements 5.0.2 <= v < 6.0.0`
  (which needs `robinheghan/murmur3`). None of these has kernel code.
- The kernel, `src/Elm/Kernel/Benchmark.js`, has two functions. Its header imports
  `Elm.Kernel.Scheduler exposing (binding, succeed, fail)` and `Benchmark.LowLevel as BL exposing
  (StackOverflow, UnknownError)`.
  - `_Benchmark_operation(thunk)` returns `thunk`.
  - `_Benchmark_sample = F2(function(n, fn) { ... })` returns `__Scheduler_binding`: it reads
    `performance.now` (or `Date.now`), calls `fn()` n times, reads the clock again and succeeds
    with `end - start` (milliseconds). A thrown `RangeError` fails the task with `StackOverflow`,
    any other exception with `UnknownError error.message`.
- The Elm side, `src/Benchmark/LowLevel.elm`:
  - `type Operation = Operation` (a dummy, single nullary constructor);
  - `operation : (() -> a) -> Operation`, `operation fn = Elm.Kernel.Benchmark.operation fn`;
  - `type Error = StackOverflow | UnknownError String`;
  - `sample : Int -> Operation -> Task Error Float`, `sample n operation_ =
    Elm.Kernel.Benchmark.sample n operation_`;
  - `warmup` samples 10000 runs until 1000 ms are collected; `findSampleSize` grows the size
    until a sample takes `defaultMinimum` (1 ms).
- `Benchmark.step : Benchmark -> Task Never Benchmark` moves each benchmark through `Cold`,
  `Unsized`, `Pending`, then `Success samples trend` or `Failure error`, collecting
  `numBuckets * samplesPerBucket` = 25 * 5 = 125 samples; `Benchmark.done : Benchmark -> Bool`.
  `Benchmark.Runner` (the browser UI, on style-elements) is not needed to run a benchmark.
- `design_docs/elm_kernel_functions.csv` rows `Elm.Kernel.Benchmark.operation` and `.sample`:
  `C++ Export` `no`, `deny-all (not listed; package not installed)`.
- `Visibility.elm` lists no benchmark type. `scripts/check-kernel-opaque.py` will flag
  `( "elm-explorations/benchmark:Benchmark.LowLevel", "Operation" )` once the package is in
  `~/.eco` (a single-constructor type in a module that imports a kernel).
- **Crashes cannot be caught on either backend today.** Natively a crash ends the process
  (`eco_terminate_process`). On the JVM, `Debug.todo`, `eco.runtime.Rt.crash` and
  `eco.kernel.eco.Crash.crash*` end in `EcoMain.terminate(1)`, which calls
  `Runtime.getRuntime().halt`. Master ruling M1 lets plan 05 add `eco.runtime.ElmCrash`, but it
  is thrown only while a `runThunk` is active; a Task body runs later, in the scheduler, never
  inside `runThunk`. So neither backend can turn an exception in the thunk into `UnknownError`,
  and nothing in this plan changes with 05.
- Models in the tree:
  - a Task-returning kernel: `Elm::Platform::makeBinding<body>(captured)`
    (`runtime/src/platform/TaskBinding.hpp`), whose body returns a Task;
    `Elm_Kernel_Time_here` / `timeHereBody` (`elm-kernel/src/time/TimeExports.cpp` ~253-303).
    (`Elm_Kernel_Time_now` is not a model: it builds its callback with `allocClosureK` and
    `taskBinding` by hand, because it captures the `Posix` constructor closure.) A payload of
    exactly one Int, Float or Char uses `makeBindingRaw<body>(bits, kind)` instead; a payload of
    several values is a `tuple2`/`tuple3`/`record` (TaskBinding.hpp header comment);
  - succeeding with a Float: primitives are never boxed in a program
    (`ECO_FORBID_PRIMITIVE_BOXES` defaults to 1 in `runtime/src/allocator/BoxPolicy.hpp`,
    REP_BOX_002; `alloc::allocFloat` aborts). The Float travels in an unboxed slot:
    `Scheduler::instance().taskSucceedKind(alloc::unboxedFloat(x), 2)`, as
    `Elm_Kernel_Scheduler_succeed_Float` does (`elm-kernel/src/core/SchedulerExports.cpp:37`);
  - applying an Elm closure to unit: `Elm_Kernel_VirtualDom_lazyThunk`
    (`eco_apply_closure(thunk, &unit, 1)`, `elm-kernel/src/virtual-dom/VirtualDomExports.cpp`)
    and its Java twin `((Closure) thunk).call1(Empty.INSTANCE)`
    (`elm-kernel/jvm/src/eco/kernel/elm/VirtualDom.java`);
  - a JVM Task: `Tasks.sync(() -> Task.succeedD(x))` (`eco.runtime.platform.Tasks`, `Task`),
    as `eco.kernel.elm.Time.now` uses `Tasks.sync`.

## Design

- **B1 (D4). `operation` returns its argument.** Natively `Elm_Kernel_Benchmark_operation(HPtr
  thunk)` returns `thunk`; on the JVM `operation(Object thunk)` returns `thunk`. An `Operation`
  value is the closure, as in JS. Because `Operation` is a dummy type whose real values are
  closures, it is added to `kernelOwned` (its representation must never change, and a variable of
  that type must never be replaced by "the" constructor), to `opaqueTypes` and to
  `functionBearingTypes`.
- **B2 (D4). `sample n op` is a Binding Task.** Nothing runs when `sample` is called
  (KERNEL_TASK_IO_001). When the scheduler runs the task, the body reads the monotonic clock,
  applies `op` to unit n times (none if `n <= 0`, as the JS `for` loop), reads the clock again and
  succeeds with the elapsed time in milliseconds as a Float. Native clock:
  `std::chrono::steady_clock`, duration converted from nanoseconds (`count() / 1e6`). JVM:
  `System.nanoTime()`, `(t1 - t0) / 1e6`. The result of each application is discarded.
- **B3. No catching on either backend.** A crash in the thunk (`Debug.todo`, a failed
  `case`) ends the program natively and on the JVM, with the crash's own message, so the native
  and JVM outputs agree (JVM_KERN_002). `StackOverflow` and `UnknownError` are never built by eco.
  A stack overflow natively is whatever the runtime does for deep recursion elsewhere. This is a
  divergence from JS, recorded by a test in `test/eco-divergence`. Plan 05's JVM `ElmCrash`
  (ruling M1) does not change this: it is thrown only inside an active `runThunk`, and a
  `sample` body never runs inside one, so the JVM still halts and the outputs stay equal.
- **B4. Rooting.** The body roots the closure across the loop, because each application may
  allocate and move it; it re-reads the rooted pointer for every call. Nothing else is held.
- **B5. Compiler tables.** Both go in `inspectingKernels`, not `transparentKernels`: `operation`
  builds the kernel-owned `Operation` (its value is the closure), and `sample` reads an
  `Operation` and builds a `Task`. The precedent is `Scheduler.succeed`, which is
  `Inspects [Task]` (01 checklist 10). `operation`: `Inspects [ ( "elm-explorations/benchmark:Benchmark.LowLevel",
  "Operation" ) ]`; `sample`: `Inspects [ Operation, ( "elm/core:Platform", "Task" ) ]` (copy the
  exact `Task` key from the `Scheduler` entries). `Benchmark.LowLevel.Error` is not `kernelOwned`:
  no eco kernel builds it. No facts, license or types rows.

## Steps

Follow 01's kernel-wiring checklist; the module is `Benchmark`, the folder `benchmark`, the Java
package `eco.kernel.explorations.benchmark`.

1. **Module wiring.** Append `Benchmark` to `ECO_EXPLORATIONS_KERNEL_MODS`
   (`runtime/src/codegen/CMakeLists.txt`); add `elm_explorations_module(Benchmark
   src/benchmark/BenchmarkExports.cpp)` to `elm-explorations-kernel/CMakeLists.txt`; add the row
   `{"Elm_Kernel_", "eco/kernel/explorations/benchmark/", "", "", {"Benchmark"}}` before the
   `Elm_Kernel_` catch-all in `kernelBindingRules()` (`runtime/src/codegen/jvm/JvmSymbols.cpp`),
   its copies in the check tables (01 step 8), and a `// MAP:` case in
   `test/jvm/lowering/kernel-binding.mlir`.
2. **Declarations** in `elm-explorations-kernel/src/ExplorationsKernelExports.h`, section
   `Benchmark`:
   - `HPtr Elm_Kernel_Benchmark_operation(HPtr thunk);`
   - `HPtr Elm_Kernel_Benchmark_sample(int64_t n, HPtr operation);`
   (`sample` has no alias; it is called at its reference's type `Int -> Operation -> Task Error
   Float`, two parameters, the Int unboxed: MONO_037, REP_ABI_001.)
3. **`elm-explorations-kernel/src/benchmark/BenchmarkExports.cpp`.**
   - `operation`: return the argument.
   - `sample`: build the payload as `alloc::tuple2(alloc::unboxedInt(n), <the closure>, 0b01)`:
     field 0 is an unboxed Int slot (the mask bit; read it back with its kind, see
     `tupleFieldKind`, `runtime/src/allocator/HeapHelpers.hpp` ~1282). Never box `n`
     (REP_BOX_002). Return `Elm::Platform::makeBinding<sampleBody>(payload)`.
   - `sampleBody(HPointer captured)`: resolve the tuple; read `n` from the unboxed slot and the
     closure; root the closure (`Elm::StackRootGuard`); `auto t0 =
     std::chrono::steady_clock::now()`; loop `n` times, each time encoding unit and calling
     `eco_apply_closure(closure, &unit, 1)` with the rooted pointer (the closure's own
     `result_kind` governs the raw result, which is discarded); `t1`; return
     `Scheduler::instance().taskSucceedKind(alloc::unboxedFloat(ms), 2)`, as
     `Elm_Kernel_Scheduler_succeed_Float` does. No boxed Float anywhere: `alloc::allocFloat`
     aborts in a program under `ECO_FORBID_PRIMITIVE_BOXES` (default 1).
   - Header comment: what the kernel does, B2/B3 and why nothing is caught.
4. **Java twin**
   `elm-explorations-kernel/jvm/src/eco/kernel/explorations/benchmark/Benchmark.java`:
   `public static Object operation(Object thunk)` returns `thunk`;
   `public static Object sample(long n, Object operation)` returns
   `Tasks.sync(() -> { long t0 = System.nanoTime(); for (long i = 0; i < n; i++)
   ((Closure) operation).call1(Empty.INSTANCE); return Task.succeedD((System.nanoTime() - t0) /
   1e6); })`. Header comment naming `BenchmarkExports.cpp`.
5. **`compiler/src/Compiler/IR/Kernel/Visibility.elm`.**
   - `kernelOwned`: `( "elm-explorations/benchmark:Benchmark.LowLevel", "Operation" )` with the
     comment "BenchmarkExports.cpp returns the thunk itself as an Operation; Benchmark.java the
     same".
   - `opaqueTypes` and `functionBearingTypes`: the same pair (an `Operation` is a closure).
   - `inspectingKernels`: `operation` and `sample` with the types of B5, and the comment
     `-- Benchmark: elm-explorations-kernel/src/benchmark/BenchmarkExports.cpp`.
   - Run `python3 scripts/check-kernel-opaque.py` (after the package is in `~/.eco`, which the
     first build of the tests does) and make it pass.
6. **CSV.** In `design_docs/elm_kernel_functions.csv` set both rows: `C++ Export` `yes`,
   `Referenced From` `elm-explorations/benchmark`, `Visibility` `Inspects`, `Inspected Types`
   per B5, `C++ Body`
   `elm-explorations-kernel/src/benchmark/BenchmarkExports.cpp:<line>`, `Evidence`
   (operation: "Returns its argument; an Operation is the thunk closure"; sample: "Binding Task:
   applies the closure n times between two steady_clock reads and succeeds with the elapsed ms as
   an unboxed Float; builds only the Task").
7. **Tests** (below), with CHECK lines recorded from stock Elm.
8. **Divergence doc.** Add a short section to `design_docs/elm-divergence.md`: `Benchmark.LowLevel.sample`
   never fails natively or on the JVM; a crash in the measured function ends the program.

## Tests

In `test/elm-explorations` (all five runners: JIT, AOT, JVM, JS, stock Elm), recorded with
`node test/scripts/run-elm-e2e.js --project elm-explorations --record <Test>`:

1. **`BenchmarkSampleCountTest.elm`.** A `Platform.worker` whose `init` runs
   `LowLevel.sample 3 (LowLevel.operation (\_ -> Debug.log "tick" ()))` and then logs `"done"`.
   Before the first sample it logs `"start-3"`; after it, `"done-3"`; then it runs
   `sample 0` of the same operation and logs `"done-0"`. CHECK lines: `CHECK: start-3`,
   `CHECK-NEXT: tick`, `CHECK-NEXT: tick`, `CHECK-NEXT: tick`, `CHECK-NEXT: done-3`,
   `CHECK-NEXT: done-0`. CHECK-NOT cannot express "no fourth tick" (it is global:
   `test/CheckPatterns.hpp`, "must NOT appear anywhere", and `tick` does appear); the CHECK-NEXT
   chain pins both "exactly three" and "none for n = 0" deterministically.
2. **`BenchmarkSampleShapeTest.elm`.** `sample 0 op`, `sample 1000 op` and `sample 100000 op`
   for an op that does real work (`List.foldl (+) 0 (List.range 1 100)`), chained with
   `Task.andThen`, then logs: `zero: True` (`t0 >= 0`), `positive: True` (`t100000 > 0`),
   `grows: True` (`t100000 >= t1000`). Only these Booleans are printed (D4: timings are checked
   for their shape only). Removed on 2026-12-27 (the user's ruling): `grows` compares two measured
   times, and it failed under a tiny nursery with forced tiering.
3. **`BenchmarkRunToCompletionTest.elm`.** Builds
   `Benchmark.describe "suite" [ Benchmark.benchmark "sum" (\_ -> List.sum (List.range 1 10)),
   Benchmark.compare "cmp" "a" (\_ -> 1 + 1) "b" (\_ -> 2 * 1) ]`, loops `Benchmark.step` until
   `Benchmark.done`, then logs `done: True` and, from `Benchmark.Reporting.fromBenchmark`, each
   benchmark's name and a word for its status: `success` for `Success`, `analysis-error` for
   `Failure (AnalysisError _)`, `measurement-error` for `Failure (MeasurementError _)`, `other`
   otherwise. CHECK lines use `{{success|analysis-error}}` for the words (the trend fit depends on
   the timings) and `CHECK-NOT: measurement-error`. Estimate about 4 s per operation (warm-up
   collects 1000 ms of measured time, then 25 buckets x 5 samples sized for the target time), so
   about 12 s for the three operations; under the 60 s timeout, but measure it on the slowest
   runner (JIT) and shrink the suite to one `benchmark` if it is above 30 s.

In `test/eco-divergence` (JIT, AOT, JVM):

4. **`BenchmarkCrashInThunkTest.elm`.** `sample 1 (operation (\_ -> Debug.todo "boom"))`.
   `-- DIVERGENCE: Elm's sample catches the exception and fails the task with UnknownError;
   eco ends the program`; `-- CHECK: before`, `-- CHECK: Debug.todo: boom`, `-- CHECK-NOT: after`,
   `-- EXIT: 1` (the shape of `test/eco-divergence/src/DebugTodoPendingTimerTest.elm`).

## Gates

Targeted only; each test command once, output to a file.

1. `cmake --build build --target test eco-boot-native`.
2. `TEST_FILTER=Benchmark cmake --build build --target check 2>&1 | tee /tmp/test_output.txt`.
3. `ECO_AOT_PACKAGES="elm-explorations eco-divergence" TEST_FILTER=Benchmark cmake --build build
   --target run-aot-e2e 2>&1 | tee /tmp/aot_output.txt`.
4. `cmake --build build --target eco-jvm check-jvm`, then `TEST_FILTER=Benchmark cmake --build build
   --target jvm-e2e-full 2>&1 | tee /tmp/jvm_output.txt`.
5. `TEST_FILTER=Benchmark cmake --build build --target run-js-e2e 2>&1 | tee /tmp/js_output.txt`.
6. `node test/scripts/run-elm-e2e.js --project elm-explorations --filter Benchmark 2>&1 | tee
   /tmp/elm_output.txt`.
7. `python3 scripts/check-kernel-opaque.py` and `python3 scripts/explorations-kernel-inventory.py
   --allow-missing` (both Benchmark rows present natively and on the JVM, CSV `Inspects`).

## Unverified / risks

- **The dependencies compile under eco.** `mdgriffith/style-elements` 5.0.2 and
  `BrianHicks/elm-trend` 2.1.3 have not been compiled by eco's front end. Every program that
  depends on the benchmark package builds them.
- **Unboxed payload read-back.** Reading an unboxed Int slot of a tuple inside a binding body
  (`tupleFieldKind` and the raw read) was not traced to a kernel that already does it; if none
  exists, the payload can be a record with an unboxed Int field instead, as other kernels capture
  several values.
- **Timing noise.** `grows: True` (`t100000 >= t1000`) could fail under extreme scheduling noise or
  a collection in the small run only; the factor of 100 makes this unlikely. If it flakes, compare
  `n = 1000` against `n = 1000000`.
- **Deep recursion in the thunk** was not tried natively; B3 claims only that eco never builds
  `StackOverflow`, not what the runtime does on overflow.

## Review (2026-12-16)

Adversarial review against the tree; no code built or run.

Changed:
- Current state: the Task model is `Elm_Kernel_Time_here` / `timeHereBody`, not
  `Elm_Kernel_Time_now` (that one builds `allocClosureK` + `taskBinding` by hand). The text now
  names `makeBindingRaw` and the no-boxing rule.
- **Step 3 (critical): no boxed Float and no boxed Int.** `ECO_FORBID_PRIMITIVE_BOXES` defaults
  to 1 (`runtime/src/allocator/BoxPolicy.hpp`, REP_BOX_002). The step now succeeds with
  `taskSucceedKind(alloc::unboxedFloat(ms), 2)` (`SchedulerExports.cpp:37`) and captures `n`
  unboxed in a masked `tuple2`.
- B5, step 5, step 6 and gate 7: `Inspects`, not `Transparent`. `operation` builds the
  kernel-owned `Operation`; `sample` reads it and builds a `Task` (precedent:
  `Scheduler.succeed`).
- B3 and Current state now follow ruling M1. The JVM `ElmCrash` exists only inside `runThunk`,
  so `sample` still never catches. The PROBLEM references are gone.
- Test 1: the global `CHECK-NOT` is replaced by a `CHECK-NEXT` chain with markers.
- Test 3: runtime estimated at about 12 s, with a shrink rule.

Verified: `Benchmark.js` (header imports; `sample` calls `fn()` n times inside `try`),
`LowLevel.elm` (`sample` has no alias, so the arity is 2 from the reference type; MONO_037),
`Status`/`Reporting` shapes, the JVM `Tasks.sync` / `Task.succeedD` /
`Closure.call1(Empty.INSTANCE)`, `eco_apply_closure` using the closure's own `result_kind`, and the
`Debug.todo: boom` output shape (`DebugTodoPendingTimerTest.elm`).

Unverified: the unboxed tuple read-back in a binding body (risk above); whether benchmark's
dependencies compile under eco; the real test-3 runtime; native behaviour on deep recursion.

## Implementation notes (2026-12-16)

**Built.**
- `elm-explorations-kernel/src/benchmark/BenchmarkExports.cpp`: `Elm_Kernel_Benchmark_operation` returns
  its argument; `Elm_Kernel_Benchmark_sample(int64_t n, HPtr op)` builds the payload
  `alloc::tuple2(unboxedInt(n), op, 0b01)` and returns `makeBinding<sampleBody>(payload)`. `sampleBody`
  reads `n` (by `tupleFieldKind`) and the closure before any allocation, roots the closure
  (`StackRootGuard`), times n applications with `steady_clock` and returns
  `taskSucceedKind(unboxedFloat(ms), 2)`. Declarations in `ExplorationsKernelExports.h` (section
  Benchmark). The unboxed-tuple read-back risk did not materialise.
- `elm-explorations-kernel/jvm/src/eco/kernel/explorations/benchmark/Benchmark.java`: `operation`,
  `sample(long, Object)` with `Tasks.sync` / `System.nanoTime` / `Task.succeedD`.
- Wiring: `Benchmark` in `ECO_EXPLORATIONS_KERNEL_MODS`; `elm_explorations_module(Benchmark ...)` (no
  `ElmKernel_*` link: it calls only the runtime); the JVM row
  `{"Elm_Kernel_", "eco/kernel/explorations/benchmark/", "", "", {"Benchmark"}}` before the catch-all,
  mirrored in `jvm-check-kernel-abi.sh` and `jvm-e2e/report.js`; a `// MAP:` line and a call of
  `Elm_Kernel_Benchmark_sample` (`(JLjava/lang/Object;)Ljava/lang/Object;`) in
  `test/jvm/lowering/kernel-binding.mlir`; `test/jvm/manifest.tsv` regenerated (+4 rows, the new tests).
- `Visibility.elm`: `Operation` in `kernelOwned` and `functionBearingTypes`; `operation` is
  `Inspects [Operation]`, `sample` `Inspects [Operation, elm/core:Platform.Task]`.
- `design_docs/elm_kernel_functions.csv` (both rows), `design_docs/elm-divergence.md` (4.12 and a summary
  row), `LIBRARY_DEPENDENCIES.md` (the Benchmark row).
- Tests: `test/elm-explorations/src/BenchmarkSampleCountTest.elm`, `BenchmarkSampleShapeTest.elm`
  (removed on 2026-12-27), `BenchmarkRunToCompletionTest.elm` (CHECK lines recorded from stock Elm with `--record`), and
  `test/eco-divergence/src/BenchmarkCrashInThunkTest.elm`.

**Deviations.**
- **Step 3: `callClosureK`, not `eco_apply_closure`.** `eco_apply_closure` returns an HPointer, so a
  thunk whose result is an Int or Float (test 3's `\_ -> List.sum ...`) would be boxed for the return,
  which `ECO_FORBID_PRIMITIVE_BOXES` aborts (Test.runThunk refuses such a closure for the same reason).
  `Elm::Platform::callClosureK` (`runtime/src/platform/ClosureCall.hpp`) returns the result in the
  closure's own kind, which is discarded, so nothing is boxed.
- **Step 5: `opaqueTypes`** is `Set.union functionBearingTypes [...]`, so `Operation` is listed once, in
  `functionBearingTypes` (as webgl's `Shader`); it is opaque through the union.
- **CHECK lines.** `Debug.log` prints `tick: ()` and quoted strings, so test 1's chain is `start-3: ()`,
  `tick: ()`, ...; test 3's word pattern is `"{{success|analysis-error}}"` with the quotes.
- **Test 3 shrunk to one `benchmark`** (the plan's rule). With the plan's suite (a `benchmark` and a
  two-entry `compare`) it took about 37 s on the JIT (the GC report's run time) and 45 s under eco's JS
  target, 27 s under stock Elm: each operation costs a fixed amount of measured time whatever its speed.
  With one operation: JS 8.9 s, JVM 8.5 s, stock Elm 9.9 s, JIT well under 30 s (the whole filtered
  `check`, compile included, took 36 s).

**Gates (this container).**
1. `cmake --preset build` (new source) and `cmake --build build --target test eco-boot-native`: OK.
2. JIT: `TEST_FILTER=Benchmark` `full` (Visibility.elm changed, so `full`, M17; the test caches and the
   benchmark package's artifacts were wiped first): 4/4; after shrinking test 3, `check`: 4/4.
3. AOT (`ECO_AOT_PACKAGES="elm-explorations eco-divergence"`): 4/4 passed, 0 skipped.
4. `eco-jvm check-jvm`: OK (`jvm-check-kernel-table`: 4 elm-explorations modules in 3 rows, three copies
   agree; kernel-abi 77/77; `kernel-binding` PASS; fixtures 243/243). `jvm-e2e-full`
   (`TEST_FILTER=Benchmark`): 4/4, kernel census 13 declarations, 0 unresolved.
5. `run-js-e2e` (`TEST_FILTER=Benchmark`): 3/3.
6. `run-elm-e2e.js --project elm-explorations --filter Benchmark`: 3/3.
7. `check-kernel-opaque.py`: the benchmark line is gone; it still exits 1 on webgl's `Bigger`/`Smaller`
   (sub-plan 08's). Inventory `--allow-missing`: exit 0, benchmark 2 functions, 2 native, 2 JVM, CSV
   rows agree (`Inspects`). Also `check-kernel-homes.sh`, `check-kernel-c-symbols.sh`,
   `check-kernel-abi-bool.sh`, `check-root-bounded.py`, `check-scanner-names.py`: exit 0.

**Unverified.** Deep recursion inside a measured function (native or JVM); the `grows` check under heavy
load (it passed on every runner here); the Windows and macOS links; `eco-boot` (no `Debug` was added to
`compiler/src`, and Stage 1 rebuilt with stock Elm in the `full` run).

